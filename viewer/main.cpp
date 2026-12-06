//
// main.cpp : EQZoneMapper entry point. A plain Win32 window with an OpenGL 2 context,
// with ImGui drawn on top.
//
// Command line (all optional):
//   --zone <shortname>      load this zone on startup
//   --eqpath <folder>       EverQuest folder (saved for next time)
//   --save                  save the generated map once it is built
//   --screenshot <file.bmp> save a screenshot once the zone has loaded
//   --generate-missing [N]  generate maps for zones missing from maps\ZoneMapper (at most N)
//   --exit                  quit after --save / --screenshot / --generate-missing are done
//

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <GL/gl.h>

#include <imgui.h>
#include "imgui_impl_win32.h"
#include "imgui_impl_opengl2.h"

#include "Viewer.h"

#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

static int s_width = 1600;
static int s_height = 960;

static LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
	if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam))
		return true;

	switch (msg)
	{
	case WM_RBUTTONDOWN:
	case WM_MBUTTONDOWN:
		// Windows only gives keyboard focus on a left click; right/middle start mouse-look and
		// sliding, which want WASD straight away.
		SetFocus(hWnd);
		break;

	case WM_SIZE:
		if (wParam != SIZE_MINIMIZED)
		{
			s_width = LOWORD(lParam);
			s_height = HIWORD(lParam);
		}
		return 0;

	case WM_SYSCOMMAND:
		if ((wParam & 0xfff0) == SC_KEYMENU) // no ALT menu
			return 0;
		break;

	case WM_DESTROY:
		PostQuitMessage(0);
		return 0;
	}

	return DefWindowProcW(hWnd, msg, wParam, lParam);
}

static ViewerStartup ParseCommandLine()
{
	ViewerStartup startup;

	int argc = 0;
	LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	auto arg = [&](int i) { return std::filesystem::path(argv[i]).string(); };

	for (int i = 1; i < argc; ++i)
	{
		std::string a = arg(i);
		if (a == "--zone" && i + 1 < argc)
			startup.zone = arg(++i);
		else if (a == "--eqpath" && i + 1 < argc)
			startup.eqPath = arg(++i);
		else if (a == "--screenshot" && i + 1 < argc)
			startup.screenshotPath = arg(++i);
		else if (a == "--save")
			startup.saveMap = true;
		else if (a == "--exit")
			startup.exitWhenDone = true;
		else if (a == "--generate-missing")
		{
			startup.generateMissing = -1;
			if (i + 1 < argc && iswdigit(argv[i + 1][0]))
				startup.generateMissing = std::stoi(arg(++i));
		}
	}

	LocalFree(argv);
	return startup;
}

// Writes the back buffer to a 24-bit .bmp.
static bool SaveScreenshot(const std::string& path, int width, int height)
{
	if (width <= 0 || height <= 0)
		return false;

	const int rowSize = (width * 3 + 3) & ~3;
	std::vector<unsigned char> pixels(static_cast<size_t>(rowSize) * height);

	glReadBuffer(GL_BACK);
	glPixelStorei(GL_PACK_ALIGNMENT, 4);
	glReadPixels(0, 0, width, height, GL_BGR_EXT, GL_UNSIGNED_BYTE, pixels.data());

	BITMAPFILEHEADER file = {};
	BITMAPINFOHEADER info = {};
	info.biSize = sizeof(info);
	info.biWidth = width;
	info.biHeight = height; // bottom-up, same as glReadPixels
	info.biPlanes = 1;
	info.biBitCount = 24;
	info.biCompression = BI_RGB;
	info.biSizeImage = static_cast<DWORD>(pixels.size());
	file.bfType = 0x4D42;
	file.bfOffBits = sizeof(file) + sizeof(info);
	file.bfSize = file.bfOffBits + info.biSizeImage;

	FILE* out = nullptr;
	if (fopen_s(&out, path.c_str(), "wb") != 0 || !out)
		return false;

	bool ok = fwrite(&file, sizeof(file), 1, out) == 1
		&& fwrite(&info, sizeof(info), 1, out) == 1
		&& fwrite(pixels.data(), pixels.size(), 1, out) == 1;
	ok = (fclose(out) == 0) && ok;
	return ok;
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int showCommand)
{
	CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
	ImGui_ImplWin32_EnableDpiAwareness();

	ViewerStartup startup = ParseCommandLine();

	WNDCLASSEXW wc = { sizeof(wc), CS_OWNDC, WndProc, 0, 0, instance, LoadIconW(nullptr, IDI_APPLICATION),
		LoadCursorW(nullptr, IDC_ARROW), nullptr, nullptr, L"EQZoneMapper", nullptr };
	RegisterClassExW(&wc);

	HWND hwnd = CreateWindowW(wc.lpszClassName, L"EQZoneMapper", WS_OVERLAPPEDWINDOW,
		CW_USEDEFAULT, CW_USEDEFAULT, s_width, s_height, nullptr, nullptr, instance, nullptr);

	HDC hdc = GetDC(hwnd);
	PIXELFORMATDESCRIPTOR pfd = {};
	pfd.nSize = sizeof(pfd);
	pfd.nVersion = 1;
	pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
	pfd.iPixelType = PFD_TYPE_RGBA;
	pfd.cColorBits = 32;
	pfd.cDepthBits = 24;
	pfd.cStencilBits = 8;
	pfd.iLayerType = PFD_MAIN_PLANE;

	int format = ChoosePixelFormat(hdc, &pfd);
	if (!format || !SetPixelFormat(hdc, format, &pfd))
	{
		MessageBoxW(hwnd, L"Couldn't set an OpenGL pixel format.", L"EQZoneMapper", MB_ICONERROR);
		return 1;
	}

	HGLRC glContext = wglCreateContext(hdc);
	if (!glContext || !wglMakeCurrent(hdc, glContext))
	{
		MessageBoxW(hwnd, L"Couldn't create an OpenGL context.", L"EQZoneMapper", MB_ICONERROR);
		return 1;
	}

	ShowWindow(hwnd, showCommand);
	UpdateWindow(hwnd);

	IMGUI_CHECKVERSION();
	ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
	io.IniFilename = nullptr; // layout is fixed; settings live in EQZoneMapper.ini

	ImGui::StyleColorsDark();
	const float dpiScale = ImGui_ImplWin32_GetDpiScaleForHwnd(hwnd);
	ImGui::GetStyle().ScaleAllSizes(dpiScale);
	ImGui::GetStyle().FontScaleDpi = dpiScale;

	ImGui_ImplWin32_InitForOpenGL(hwnd);
	ImGui_ImplOpenGL2_Init();

	{
		auto viewer = std::make_unique<Viewer>(startup);
		bool running = true;

		while (running)
		{
			MSG msg;
			while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
			{
				TranslateMessage(&msg);
				DispatchMessageW(&msg);
				if (msg.message == WM_QUIT)
					running = false;
			}
			if (!running)
				break;

			if (IsIconic(hwnd))
			{
				Sleep(20);
				continue;
			}

			ImGui_ImplOpenGL2_NewFrame();
			ImGui_ImplWin32_NewFrame();
			ImGui::NewFrame();

			if (!viewer->Frame(s_width, s_height))
				running = false;

			ImGui::Render();
			glViewport(0, 0, s_width, s_height);
			ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());

			if (viewer->WantsScreenshot())
				viewer->ScreenshotTaken(SaveScreenshot(viewer->ScreenshotPath(), s_width, s_height));

			SwapBuffers(hdc);
		}
	}

	ImGui_ImplOpenGL2_Shutdown();
	ImGui_ImplWin32_Shutdown();
	ImGui::DestroyContext();

	wglMakeCurrent(nullptr, nullptr);
	wglDeleteContext(glContext);
	ReleaseDC(hwnd, hdc);
	DestroyWindow(hwnd);
	UnregisterClassW(wc.lpszClassName, instance);
	CoUninitialize();

	return 0;
}
