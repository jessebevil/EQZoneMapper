//
// Viewer.cpp
//

#include "Viewer.h"
#include "ZoneScan.h"

#include <windows.h>
#include <shobjidl.h>
#include <GL/gl.h>

#include <imgui.h>


#include <algorithm>
#include <cfloat>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>

namespace fs = std::filesystem;

namespace {

constexpr const char* MAP_FOLDER_NAME = "ZoneMapper";
constexpr const char* SETTINGS_SECTION = "Settings"; // map generation options
constexpr const char* BOX_SECTION = "ZoneBoxes";     // per-zone box to generate inside
constexpr const char* VIEWER_SECTION = "Viewer";
constexpr float FOV_DEGREES = 50.f;

const Vec3 DEFAULT_BACKGROUND{ 0.f, 0.f, 0.f };

std::string ExeDirectory()
{
	char path[MAX_PATH] = {};
	GetModuleFileNameA(nullptr, path, MAX_PATH);
	return fs::path(path).parent_path().string();
}

std::string ReadIni(const std::string& file, const char* section, const char* key, const std::string& def)
{
	char buffer[1024] = {};
	GetPrivateProfileStringA(section, key, def.c_str(), buffer, sizeof(buffer), file.c_str());
	return buffer;
}

float ReadIniFloat(const std::string& file, const char* section, const char* key, float def)
{
	std::string value = ReadIni(file, section, key, "");
	char* end = nullptr;
	float f = std::strtof(value.c_str(), &end);
	return (value.empty() || end == value.c_str()) ? def : f;
}

int ReadIniInt(const std::string& file, const char* section, const char* key, int def)
{
	return static_cast<int>(ReadIniFloat(file, section, key, static_cast<float>(def)));
}

bool ReadIniBool(const std::string& file, const char* section, const char* key, bool def)
{
	std::string value = ReadIni(file, section, key, "");
	if (value.empty())
		return def;
	return value == "1" || _stricmp(value.c_str(), "true") == 0 || _stricmp(value.c_str(), "on") == 0;
}

Vec3 ReadIniColor(const std::string& file, const char* section, const char* key, const Vec3& def)
{
	Vec3 c;
	std::string value = ReadIni(file, section, key, "");
	if (sscanf_s(value.c_str(), "%f,%f,%f", &c.x, &c.y, &c.z) != 3)
		return def;
	return Clamp(c, 0.f, 1.f);
}

void WriteIni(const std::string& file, const char* section, const char* key, const std::string& value)
{
	WritePrivateProfileStringA(section, key, value.c_str(), file.c_str());
}

std::string ColorToString(const Vec3& c)
{
	char text[64];
	sprintf_s(text, "%.3f,%.3f,%.3f", c.x, c.y, c.z);
	return text;
}

std::string ToLower(std::string s)
{
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(tolower(c)); });
	return s;
}

bool ContainsNoCase(const std::string& haystack, const char* needle)
{
	return needle[0] == 0 || ToLower(haystack).find(ToLower(needle)) != std::string::npos;
}

ImU32 ToImColor(const Vec3& c, float alpha = 1.f)
{
	return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, alpha));
}

std::string PickFolder(const std::string& initial)
{
	std::string result;
	IFileOpenDialog* dialog = nullptr;

	if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dialog))))
	{
		DWORD options = 0;
		dialog->GetOptions(&options);
		dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_PATHMUSTEXIST);
		dialog->SetTitle(L"Select your EverQuest folder");

		IShellItem* folder = nullptr;
		std::wstring winitial = fs::path(initial).wstring();
		if (!initial.empty() && SUCCEEDED(SHCreateItemFromParsingName(winitial.c_str(), nullptr, IID_PPV_ARGS(&folder))))
		{
			dialog->SetFolder(folder);
			folder->Release();
		}

		if (SUCCEEDED(dialog->Show(nullptr)))
		{
			IShellItem* item = nullptr;
			if (SUCCEEDED(dialog->GetResult(&item)))
			{
				PWSTR path = nullptr;
				if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
				{
					result = fs::path(path).string();
					CoTaskMemFree(path);
				}
				item->Release();
			}
		}

		dialog->Release();
	}

	return result;
}

// Same scheme as MeshGenerator's Zones.ini: [Expansion] sections of "Long Name=shortname".
std::vector<std::pair<std::string, std::vector<std::pair<std::string, std::string>>>> ReadZonesIni(const std::string& path)
{
	std::vector<std::pair<std::string, std::vector<std::pair<std::string, std::string>>>> groups;
	std::ifstream file(path);
	std::string line;

	while (std::getline(file, line))
	{
		if (!line.empty() && line.back() == '\r')
			line.pop_back();

		if (line.size() > 2 && line.front() == '[' && line.back() == ']')
		{
			groups.emplace_back(line.substr(1, line.size() - 2), std::vector<std::pair<std::string, std::string>>{});
		}
		else if (size_t eq = line.find('='); eq != std::string::npos && !groups.empty())
		{
			groups.back().second.emplace_back(line.substr(eq + 1), line.substr(0, eq));
		}
	}

	return groups;
}

} // namespace

//============================================================================

Viewer::Viewer(const ViewerStartup& startup)
	: m_startup(startup)
{
	LoadSettings();

	if (!m_startup.eqPath.empty())
		m_eqPath = m_startup.eqPath;
	strncpy_s(m_eqPathEdit, m_eqPath.c_str(), _TRUNCATE);

	RefreshMapFolders();
	RefreshZoneList();
	StartZoneScan();
	SaveViewerSettings();

	// Saving a generated map needs one (not saved, so it doesn't change the user's setting).
	if (m_startup.saveMap)
		m_showGenerated = true;

	if (!m_startup.zone.empty())
		SelectZone(ToLower(m_startup.zone));
	else
		SetStatus(m_eqPath.empty() ? "Select your EverQuest folder to begin." : "Pick a zone.");
}

Viewer::~Viewer()
{
	if (m_boxDirty)
		SaveZoneBox();

	StopBatch();

	m_scanCancel = true;
	if (m_scanJob.valid())
		m_scanJob.wait();

	if (m_job.valid())
		m_job.wait();
}

//----------------------------------------------------------------------------
// settings

std::string Viewer::ConfigPath() const
{
	// Kept next to the program, so it travels with it.
	return (fs::path(ExeDirectory()) / "config" / "EQZoneMapper.ini").string();
}

void Viewer::LoadSettings()
{
	const std::string ini = ConfigPath();

	m_eqPath = ReadIni(ini, VIEWER_SECTION, "EverQuestPath", "");
	m_autoRebuild = ReadIniBool(ini, VIEWER_SECTION, "AutoRebuild", m_autoRebuild);
	m_showMapFile = ReadIniBool(ini, VIEWER_SECTION, "ShowMapFile", m_showMapFile);
	m_mapFileColors = ReadIniBool(ini, VIEWER_SECTION, "MapFileColors", m_mapFileColors);
	m_autoContrast = ReadIniBool(ini, VIEWER_SECTION, "AutoContrast", m_autoContrast);
	m_mapTint = ReadIniColor(ini, VIEWER_SECTION, "MapLineColor", m_mapTint);
	m_showLabels = ReadIniBool(ini, VIEWER_SECTION, "ShowLabels", m_showLabels);
	m_showGenerated = ReadIniBool(ini, VIEWER_SECTION, "ShowGenerated", m_showGenerated);
	m_showGeometry = ReadIniBool(ini, VIEWER_SECTION, "ShowGeometry", m_showGeometry);
	m_cullBackFaces = ReadIniBool(ini, VIEWER_SECTION, "SeeInside", m_cullBackFaces);
	m_linesOnTop = ReadIniBool(ini, VIEWER_SECTION, "LinesThroughGeometry", m_linesOnTop);
	m_background = ReadIniColor(ini, VIEWER_SECTION, "Background", m_background);

	std::string layers = ReadIni(ini, VIEWER_SECTION, "MapLayers", "");
	for (int i = 0; i < MAP_LAYER_COUNT && i < static_cast<int>(layers.size()); ++i)
		m_mapLayerVisible[i] = layers[i] != '0';

	m_options.floorSlope = ReadIniFloat(ini, SETTINGS_SECTION, "FloorSlope", m_options.floorSlope);
	m_options.wallSlices = ReadIniBool(ini, SETTINGS_SECTION, "WallSlices", m_options.wallSlices);
	m_options.sliceStep = ReadIniFloat(ini, SETTINGS_SECTION, "SliceStep", m_options.sliceStep);
	m_options.sliceNearFloorsOnly = ReadIniBool(ini, SETTINGS_SECTION, "SliceNearFloorsOnly", m_options.sliceNearFloorsOnly);
	m_options.sliceFloorReach = ReadIniFloat(ini, SETTINGS_SECTION, "SliceFloorReach", m_options.sliceFloorReach);
	m_options.minChainLength = ReadIniFloat(ini, SETTINGS_SECTION, "MinChainLength", m_options.minChainLength);
	m_options.maxLines = ReadIniInt(ini, SETTINGS_SECTION, "MaxLines", m_options.maxLines);
	m_options.simplifyTolerance = ReadIniFloat(ini, SETTINGS_SECTION, "SimplifyTolerance", m_options.simplifyTolerance);
	m_options.dropBelowZone = ReadIniBool(ini, SETTINGS_SECTION, "DropBelowZone", m_options.dropBelowZone);
	m_options.belowZoneGap = ReadIniFloat(ini, SETTINGS_SECTION, "BelowZoneGap", m_options.belowZoneGap);
	m_options.belowZoneMaxShare = ReadIniFloat(ini, SETTINGS_SECTION, "BelowZoneMaxShare", m_options.belowZoneMaxShare);
}

void Viewer::SaveViewerSettings()
{
	const std::string ini = ConfigPath();
	std::error_code ec;
	fs::create_directories(fs::path(ini).parent_path(), ec);

	std::string layers;
	for (bool visible : m_mapLayerVisible)
		layers += visible ? '1' : '0';

	WriteIni(ini, VIEWER_SECTION, "EverQuestPath", m_eqPath);
	WriteIni(ini, VIEWER_SECTION, "AutoRebuild", m_autoRebuild ? "1" : "0");
	WriteIni(ini, VIEWER_SECTION, "ShowMapFile", m_showMapFile ? "1" : "0");
	WriteIni(ini, VIEWER_SECTION, "MapFolder", m_mapFolders.empty() ? "" : m_mapFolders[m_mapFolder]);
	WriteIni(ini, VIEWER_SECTION, "MapLayers", layers);
	WriteIni(ini, VIEWER_SECTION, "MapFileColors", m_mapFileColors ? "1" : "0");
	WriteIni(ini, VIEWER_SECTION, "AutoContrast", m_autoContrast ? "1" : "0");
	WriteIni(ini, VIEWER_SECTION, "MapLineColor", ColorToString(m_mapTint));
	WriteIni(ini, VIEWER_SECTION, "ShowLabels", m_showLabels ? "1" : "0");
	WriteIni(ini, VIEWER_SECTION, "ShowGenerated", m_showGenerated ? "1" : "0");
	WriteIni(ini, VIEWER_SECTION, "ShowGeometry", m_showGeometry ? "1" : "0");
	WriteIni(ini, VIEWER_SECTION, "SeeInside", m_cullBackFaces ? "1" : "0");
	WriteIni(ini, VIEWER_SECTION, "LinesThroughGeometry", m_linesOnTop ? "1" : "0");
	WriteIni(ini, VIEWER_SECTION, "Background", ColorToString(m_background));
}

void Viewer::SaveMapOptionsAsDefaults()
{
	const std::string ini = ConfigPath();
	std::error_code ec;
	fs::create_directories(fs::path(ini).parent_path(), ec);

	WriteIni(ini, SETTINGS_SECTION, "FloorSlope", std::to_string(m_options.floorSlope));
	WriteIni(ini, SETTINGS_SECTION, "WallSlices", m_options.wallSlices ? "1" : "0");
	WriteIni(ini, SETTINGS_SECTION, "SliceStep", std::to_string(m_options.sliceStep));
	WriteIni(ini, SETTINGS_SECTION, "SliceNearFloorsOnly", m_options.sliceNearFloorsOnly ? "1" : "0");
	WriteIni(ini, SETTINGS_SECTION, "SliceFloorReach", std::to_string(m_options.sliceFloorReach));
	WriteIni(ini, SETTINGS_SECTION, "MinChainLength", std::to_string(m_options.minChainLength));
	WriteIni(ini, SETTINGS_SECTION, "MaxLines", std::to_string(m_options.maxLines));
	WriteIni(ini, SETTINGS_SECTION, "SimplifyTolerance", std::to_string(m_options.simplifyTolerance));
	WriteIni(ini, SETTINGS_SECTION, "DropBelowZone", m_options.dropBelowZone ? "1" : "0");
	WriteIni(ini, SETTINGS_SECTION, "BelowZoneGap", std::to_string(m_options.belowZoneGap));
	WriteIni(ini, SETTINGS_SECTION, "BelowZoneMaxShare", std::to_string(m_options.belowZoneMaxShare));

	SetStatus("Saved these settings as the defaults.");
}

// Boxes are per zone: "<zone>=minX maxX minY maxY minZ maxZ" in map coordinates.
bool Viewer::ReadZoneBox(const std::string& zone, MapPoint& lo, MapPoint& hi) const
{
	const std::string value = ReadIni(ConfigPath(), BOX_SECTION, zone.c_str(), "");
	return sscanf_s(value.c_str(), "%f %f %f %f %f %f", &lo.x, &hi.x, &lo.y, &hi.y, &lo.z, &hi.z) == 6;
}

void Viewer::SaveZoneBox()
{
	m_boxDirty = false;
	if (m_zone.empty())
		return;

	const std::string ini = ConfigPath();
	std::error_code ec;
	fs::create_directories(fs::path(ini).parent_path(), ec);

	if (!m_options.clipToBox)
	{
		WritePrivateProfileStringA(BOX_SECTION, m_zone.c_str(), nullptr, ini.c_str()); // removes it
		return;
	}

	char value[160];
	sprintf_s(value, "%.1f %.1f %.1f %.1f %.1f %.1f", m_options.boxMin.x, m_options.boxMax.x, m_options.boxMin.y,
		m_options.boxMax.y, m_options.boxMin.z, m_options.boxMax.z);
	WriteIni(ini, BOX_SECTION, m_zone.c_str(), value);
}

//----------------------------------------------------------------------------
// zones and map folders

bool Viewer::HasZoneGeometry(const std::string& zone) const
{
	if (m_eqPath.empty() || zone.empty())
		return false;

	std::error_code ec;
	fs::path base = fs::path(m_eqPath) / zone;
	return fs::exists(fs::path(base).replace_extension(".eqg"), ec)
		|| fs::exists(fs::path(base).replace_extension(".s3d"), ec);
}

std::string Viewer::MapFolderPath() const
{
	fs::path folder = fs::path(m_eqPath) / "maps";
	if (!m_mapFolders.empty() && !m_mapFolders[m_mapFolder].empty())
		folder /= m_mapFolders[m_mapFolder];
	return folder.string();
}

std::string Viewer::GeneratedMapFolder() const
{
	return (fs::path(m_eqPath) / "maps" / MAP_FOLDER_NAME).string();
}

void Viewer::RefreshMapFolders()
{
	// Keep the current selection (or the saved one on startup) by name.
	std::string selected = m_mapFolders.empty()
		? ReadIni(ConfigPath(), VIEWER_SECTION, "MapFolder", "")
		: m_mapFolders[m_mapFolder];

	m_mapFolders.clear();
	m_mapFolders.push_back("");

	std::error_code ec;
	for (const auto& entry : fs::directory_iterator(fs::path(m_eqPath) / "maps", ec))
	{
		if (entry.is_directory(ec))
			m_mapFolders.push_back(entry.path().filename().string());
	}

	auto iter = std::find(m_mapFolders.begin(), m_mapFolders.end(), selected);
	m_mapFolder = iter == m_mapFolders.end() ? 0 : static_cast<int>(iter - m_mapFolders.begin());
}

void Viewer::StartZoneScan()
{
	m_scanCancel = true;
	if (m_scanJob.valid())
		m_scanJob.wait();

	m_scannedZones.clear();
	if (m_eqPath.empty())
		return;

	m_scanCancel = false;
	m_scanJob = std::async(std::launch::async, [eqPath = m_eqPath, cancel = &m_scanCancel]() {
		return ScanZoneArchives(eqPath, cancel);
	});
}

void Viewer::PollZoneScan()
{
	if (!m_scanJob.valid() || m_scanJob.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
		return;

	m_scannedZones = m_scanJob.get();
	RefreshZoneList();
}

void Viewer::RefreshZoneList()
{
	m_zoneGroups.clear();
	m_zonesMissingFiles = 0;
	m_missingCount = -1;
	m_zoneSources.clear();

	if (m_eqPath.empty())
		return;

	std::vector<std::string> mapFiles = ListMapFiles(MapFolderPath());
	std::set<std::string> withMapFile(mapFiles.begin(), mapFiles.end());
	std::set<std::string> listed;

	auto group = [&](const std::string& name) -> std::vector<ZoneEntry>& {
		for (auto& [groupName, entries] : m_zoneGroups)
		{
			if (groupName == name)
				return entries;
		}
		return m_zoneGroups.emplace_back(name, std::vector<ZoneEntry>{}).second;
	};

	// Adds a zone the first time any source mentions it. Zones with neither geometry nor a map
	// file in the selected folder aren't shown.
	auto add = [&](const std::string& groupName, const std::string& shortName, const std::string& longName) {
		ZoneEntry entry{ ToLower(shortName), longName.empty() ? ToLower(shortName) : longName };
		if (!listed.insert(entry.shortName).second)
			return;

		entry.hasGeometry = HasZoneGeometry(entry.shortName);
		entry.hasMapFile = withMapFile.count(entry.shortName) > 0;

		if (entry.hasGeometry || entry.hasMapFile)
			group(groupName).push_back(std::move(entry));
		else
			++m_zonesMissingFiles;
	};

	// 1. Zones.ini next to the program, if there is one (e.g. MQ2Nav's): zones grouped by expansion.
	auto zonesIni = ReadZonesIni((fs::path(ExeDirectory()) / "Zones.ini").string());
	for (auto& [expansion, zones] : zonesIni)
	{
		for (auto& [shortName, longName] : zones)
			add(expansion, shortName, longName);
	}
	if (!zonesIni.empty())
		m_zoneSources.push_back("Zones.ini");

	// 2. Zone archives found in the EverQuest folder that Zones.ini doesn't list. Without a
	//    Zones.ini, this is the whole list.
	const std::string scanGroup = zonesIni.empty() ? "Zones in EverQuest folder" : "Other zones in EverQuest folder";
	for (const std::string& zone : m_scannedZones)
		add(scanGroup, zone, "");
	if (!m_scannedZones.empty())
		m_zoneSources.push_back("folder scan");

	// Map files that aren't zones at all: custom maps.
	std::string folderName = m_mapFolders[m_mapFolder].empty() ? "maps" : m_mapFolders[m_mapFolder];
	for (const std::string& zone : mapFiles)
		add("Other map files in " + folderName, zone, "");

	for (auto& [groupName, entries] : m_zoneGroups)
	{
		if (groupName.rfind("Other", 0) == 0 || groupName == scanGroup)
		{
			std::sort(entries.begin(), entries.end(),
				[](const ZoneEntry& a, const ZoneEntry& b) { return a.shortName < b.shortName; });
		}
	}
}

//----------------------------------------------------------------------------
// zone selection and jobs

void Viewer::SetStatus(std::string text, bool error)
{
	m_status = std::move(text);
	m_statusIsError = error;
}

void Viewer::SelectZone(const std::string& zone)
{
	if (m_boxDirty)
		SaveZoneBox();

	m_zone = zone;
	m_options.clipToBox = ReadZoneBox(zone, m_options.boxMin, m_options.boxMax);
	m_mesh.reset();
	m_meshBelowZone.clear();
	m_lines.clear();
	m_stats = {};
	m_meshError.clear();
	m_meshListDirty = true;
	m_linesListDirty = true;

	LoadMapFile();
	UpdateZRange();
	m_frameRequested = true;

	if (m_mapFile.filesRead > 0)
	{
		char text[256];
		sprintf_s(text, "%s: %d lines, %d labels", zone.c_str(),
			static_cast<int>(m_mapFile.LineCount()), static_cast<int>(m_mapFile.LabelCount()));
		SetStatus(text);
	}
	else
	{
		SetStatus("No map file for " + zone + " in " + MapFolderPath(), !WantsMesh());
	}

	if (WantsMesh())
		EnsureMeshLoaded();
}

void Viewer::EnsureMeshLoaded()
{
	if (m_zone.empty() || m_mesh || !m_meshError.empty())
		return;

	if (m_job.valid() && m_jobIsLoad && m_jobZone == m_zone)
		return;

	if (!HasZoneGeometry(m_zone))
	{
		m_meshError = "No .eqg/.s3d files for " + m_zone + " in the EverQuest folder.";
		SetStatus(m_meshError, true);
		return;
	}

	StartLoad(m_zone);
}

void Viewer::StartLoad(const std::string& zone)
{
	if (m_job.valid())
	{
		m_pendingLoad = zone;
		return;
	}

	m_jobIsLoad = true;
	m_jobZone = zone;
	m_rebuildPending = false; // the load builds with the current options
	m_jobStart = std::chrono::steady_clock::now();

	m_job = std::async(std::launch::async, [zone, eqPath = m_eqPath, options = m_options]() {
		BuildResult result;
		result.zone = zone;
		auto start = std::chrono::steady_clock::now();

		auto mesh = std::make_shared<ZoneMesh>();
		if (!LoadZoneMesh(zone, eqPath, *mesh, result.error))
			return result;

		result.mesh = mesh;
		if (options.dropBelowZone)
			result.belowZone = FindGeometryBelowZone(*mesh, options.belowZoneGap, options.belowZoneMaxShare);
		result.ok = BuildMapFromMesh(*mesh, options, result.lines, result.stats, result.error);
		result.seconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();
		return result;
	});
}

void Viewer::StartRebuild()
{
	if (!m_mesh)
		return;

	if (m_job.valid())
	{
		m_rebuildPending = true;
		return;
	}

	m_jobIsLoad = false;
	m_jobZone = m_zone;
	m_jobStart = std::chrono::steady_clock::now();

	m_job = std::async(std::launch::async, [zone = m_zone, mesh = m_mesh, options = m_options]() {
		BuildResult result;
		result.zone = zone;
		auto start = std::chrono::steady_clock::now();
		if (options.dropBelowZone)
			result.belowZone = FindGeometryBelowZone(*mesh, options.belowZoneGap, options.belowZoneMaxShare);
		result.ok = BuildMapFromMesh(*mesh, options, result.lines, result.stats, result.error);
		result.seconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();
		return result;
	});
}

void Viewer::PollJob()
{
	if (!m_job.valid() || m_job.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
		return;

	BuildResult result = m_job.get();

	// Results for a zone that's no longer selected are dropped.
	if (result.zone == m_zone)
	{
		if (m_jobIsLoad && !result.mesh)
		{
			m_meshError = "Couldn't load " + result.zone + ": " + result.error;
			SetStatus(m_meshError, true);
		}
		else if (m_jobIsLoad || m_mesh)
		{
			if (m_jobIsLoad)
			{
				m_mesh = result.mesh;
				m_meshBelowZone = std::move(result.belowZone);
				m_meshListDirty = true;

				m_meshLo = { FLT_MAX, FLT_MAX, FLT_MAX };
				m_meshHi = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
				for (const MapPoint& p : m_mesh->verts)
				{
					m_meshLo = { std::min(m_meshLo.x, p.x), std::min(m_meshLo.y, p.y), std::min(m_meshLo.z, p.z) };
					m_meshHi = { std::max(m_meshHi.x, p.x), std::max(m_meshHi.y, p.y), std::max(m_meshHi.z, p.z) };
				}

				// Only reframe if there was no map file to frame on already.
				bool hadView = m_mapFile.filesRead > 0;
				UpdateZRange();
				if (!hadView)
					m_frameRequested = true;
			}
			else if (result.belowZone != m_meshBelowZone)
			{
				// Different geometry left out: redraw it, and the height range changes with it.
				m_meshBelowZone = std::move(result.belowZone);
				m_meshListDirty = true;
				UpdateZRange();
			}

			m_lines = std::move(result.lines);
			m_stats = result.stats;
			m_buildSeconds = result.seconds;
			m_linesListDirty = true;

			if (result.ok)
			{
				char text[256];
				char below[128] = "";
				if (m_stats.belowZoneTriangles > 0 && m_stats.outsideBoxTriangles > 0)
					sprintf_s(below, " (%d below the zone and %d outside the box left out)", m_stats.belowZoneTriangles,
						m_stats.outsideBoxTriangles);
				else if (m_stats.belowZoneTriangles > 0)
					sprintf_s(below, " (%d below the zone left out)", m_stats.belowZoneTriangles);
				else if (m_stats.outsideBoxTriangles > 0)
					sprintf_s(below, " (%d outside the box left out)", m_stats.outsideBoxTriangles);
				sprintf_s(text, "%s: generated %d lines from %d triangles%s in %.2fs%s", m_zone.c_str(), m_stats.lines,
					m_stats.triangles, below, m_buildSeconds, m_stats.trimmedLines > 0 ? " (hit Max lines)" : "");
				SetStatus(text);
			}
			else
			{
				SetStatus(m_zone + ": " + result.error, true);
			}
		}
	}

	if (!m_pendingLoad.empty())
	{
		std::string zone = std::move(m_pendingLoad);
		m_pendingLoad.clear();
		if (zone == m_zone && !m_mesh)
			StartLoad(zone);
	}
	else if (m_rebuildPending)
	{
		m_rebuildPending = false;
		StartRebuild();
	}
}

void Viewer::LoadMapFile()
{
	m_mapFile = {};
	m_mapListsDirty = true;

	if (!m_zone.empty() && !m_eqPath.empty())
		ReadMapFiles(MapFolderPath(), m_zone, m_mapFile);
}

bool Viewer::SaveGeneratedMap()
{
	if (m_zone.empty() || m_lines.empty())
		return false;

	std::string error;
	fs::path path = fs::path(GeneratedMapFolder()) / (m_zone + ".txt");
	if (!WriteMapFile(path.string(), m_lines, error))
	{
		SetStatus("Save failed: " + error, true);
		return false;
	}

	SetStatus("Saved " + path.string());
	m_missingCount = -1;

	// The ZoneMapper folder may be new, and may be the one being shown.
	RefreshMapFolders();
	if (m_mapFolders[m_mapFolder] == MAP_FOLDER_NAME)
	{
		RefreshZoneList();
		LoadMapFile();
	}

	return true;
}

//----------------------------------------------------------------------------
// generate missing maps

std::vector<std::string> Viewer::FindMissingMaps() const
{
	std::vector<std::string> missing;
	std::set<std::string> seen;
	std::error_code ec;
	const fs::path folder = GeneratedMapFolder();

	for (const auto& [group, zones] : m_zoneGroups)
	{
		for (const ZoneEntry& zone : zones)
		{
			if (!zone.hasGeometry || !seen.insert(zone.shortName).second)
				continue;

			if (!fs::exists(folder / (zone.shortName + ".txt"), ec))
				missing.push_back(zone.shortName);
		}
	}

	return missing;
}

void Viewer::StartBatch(int limit)
{
	if (m_batchRunning)
		return;
	if (m_batchThread.joinable())
		m_batchThread.join();

	std::vector<std::string> zones = FindMissingMaps();
	if (limit > 0 && static_cast<int>(zones.size()) > limit)
		zones.resize(limit);

	if (zones.empty())
	{
		SetStatus("Every zone already has a map in maps\\ZoneMapper.");
		if (m_startup.generateMissing != 0 && m_startup.exitWhenDone)
			m_quit = true;
		return;
	}

	// Each zone gets its own box, if it has one, not the selected zone's.
	if (m_boxDirty)
		SaveZoneBox();
	std::map<std::string, std::pair<MapPoint, MapPoint>> boxes;
	for (const std::string& zone : zones)
	{
		MapPoint lo, hi;
		if (ReadZoneBox(zone, lo, hi))
			boxes[zone] = { lo, hi };
	}

	m_batchTotal = static_cast<int>(zones.size());
	m_batchDone = 0;
	m_batchFailed = 0;
	m_batchCancel = false;
	{
		std::scoped_lock lock(m_batchMutex);
		m_batchCurrent.clear();
		m_batchErrors.clear();
	}
	m_batchRunning = true;
	m_batchWasRunning = true;

	m_batchThread = std::thread([this, zones = std::move(zones), eqPath = m_eqPath, settings = m_options,
		boxes = std::move(boxes), folder = fs::path(GeneratedMapFolder())]() {
		for (const std::string& zone : zones)
		{
			if (m_batchCancel)
				break;

			{
				std::scoped_lock lock(m_batchMutex);
				m_batchCurrent = zone;
			}

			MapOptions options = settings;
			auto box = boxes.find(zone);
			options.clipToBox = box != boxes.end();
			if (options.clipToBox)
			{
				options.boxMin = box->second.first;
				options.boxMax = box->second.second;
			}

			std::vector<MapLine> lines;
			MapBuildStats stats;
			std::string error;
			bool ok = false;

			try
			{
				ok = BuildZoneMap(zone, eqPath, options, lines, stats, error, &m_batchCancel);
				if (ok)
					ok = WriteMapFile((folder / (zone + ".txt")).string(), lines, error);
			}
			catch (const std::exception& e)
			{
				error = e.what();
			}

			if (m_batchCancel)
				break;

			if (!ok)
			{
				++m_batchFailed;
				std::scoped_lock lock(m_batchMutex);
				m_batchErrors.push_back(zone + ": " + error);
			}

			++m_batchDone;
		}

		m_batchRunning = false;
	});
}

void Viewer::StopBatch()
{
	m_batchCancel = true;
	if (m_batchThread.joinable())
		m_batchThread.join();
}

void Viewer::PollBatch()
{
	if (!m_batchWasRunning || m_batchRunning)
		return;

	// The batch just finished.
	m_batchWasRunning = false;
	if (m_batchThread.joinable())
		m_batchThread.join();

	const int done = m_batchDone, failed = m_batchFailed;
	char text[256];
	sprintf_s(text, "%s: generated %d of %d missing maps", m_batchCancel ? "Stopped" : "Done", done - failed, m_batchTotal);
	std::string status = text;
	if (failed > 0)
		status += ", " + std::to_string(failed) + " failed (hover the button for details)";
	SetStatus(status + ".", failed > 0);

	// New files may have appeared in the folder being shown.
	RefreshMapFolders();
	RefreshZoneList();
	LoadMapFile();

	if (m_startup.generateMissing != 0 && m_startup.exitWhenDone)
		m_quit = true;
}

void Viewer::DrawMissingMaps()
{
	ImGui::SeparatorText("Missing maps");

	if (m_batchRunning)
	{
		std::string current;
		{
			std::scoped_lock lock(m_batchMutex);
			current = m_batchCurrent;
		}

		const int done = m_batchDone;
		char overlay[128];
		sprintf_s(overlay, "%d / %d  %s", done, m_batchTotal, current.c_str());
		ImGui::ProgressBar(m_batchTotal > 0 ? static_cast<float>(done) / m_batchTotal : 0.f, ImVec2(-80.f, 0.f), overlay);
		ImGui::SameLine();
		if (ImGui::Button("Cancel", ImVec2(-1.f, 0.f)))
			m_batchCancel = true;
		return;
	}

	if (m_missingCount < 0)
		m_missingCount = static_cast<int>(FindMissingMaps().size());

	char label[96];
	sprintf_s(label, "Generate missing maps (%d)", m_missingCount);
	ImGui::BeginDisabled(m_missingCount == 0);
	if (ImGui::Button(label, ImVec2(-1.f, 0.f)))
		StartBatch();
	ImGui::EndDisabled();

	std::scoped_lock lock(m_batchMutex);
	if (!m_batchErrors.empty())
	{
		if (ImGui::BeginItemTooltip())
		{
			ImGui::TextUnformatted("Last run's failures:");
			for (const std::string& error : m_batchErrors)
				ImGui::BulletText("%s", error.c_str());
			ImGui::EndTooltip();
		}
	}
	else
	{
		ImGui::SetItemTooltip("Builds a map, with the generation settings, for every zone in your\n"
			"install that has no map in maps\\ZoneMapper yet. Runs in the background.");
	}
}

//----------------------------------------------------------------------------
// UI

bool Viewer::Frame(int width, int height)
{
	PollJob();
	PollBatch();
	PollZoneScan();

	// --zone automation: once the startup zone has finished loading, save and/or screenshot.
	// --generate-missing: start once the zone list is complete (the folder scan adds zones).
	if (m_startup.generateMissing != 0 && !m_startupBatchStarted && !m_scanJob.valid())
	{
		m_startupBatchStarted = true;
		StartBatch(m_startup.generateMissing);
	}

	if (!m_startup.zone.empty() && m_screenshotState == ScreenshotState::None && !m_job.valid() && !m_scanJob.valid()
		&& m_pendingLoad.empty() && m_zone == ToLower(m_startup.zone))
	{
		if (m_startup.saveMap)
		{
			SaveGeneratedMap();
			m_startup.saveMap = false;
		}

		if (!m_startup.screenshotPath.empty())
			m_screenshotState = ScreenshotState::Waiting;
		else
		{
			m_screenshotState = ScreenshotState::Done;
			if (m_startup.exitWhenDone)
				m_quit = true;
		}
	}

	if (m_screenshotState == ScreenshotState::Waiting && ++m_framesSinceReady >= 5)
		m_screenshotState = ScreenshotState::Capture;

	m_viewX = std::min(static_cast<int>(PanelWidth()), std::max(width - 1, 0));
	m_viewWidth = std::max(width - m_viewX, 1);
	m_viewHeight = std::max(height, 1);

	if (m_frameRequested)
	{
		FrameView();
		m_frameRequested = false;
	}

	HandleCameraInput(width, height);
	Render(width, height);

	DrawSidePanel();
	DrawOverlay(width, height);

	return !m_quit;
}

void Viewer::ScreenshotTaken(bool ok)
{
	m_screenshotState = ScreenshotState::Done;
	SetStatus(ok ? "Saved screenshot " + m_startup.screenshotPath : "Screenshot failed", !ok);
	if (m_startup.exitWhenDone)
		m_quit = true;
}

float Viewer::PanelWidth() const
{
	return 370.f * ImGui::GetStyle().FontScaleDpi;
}

void Viewer::DrawSidePanel()
{
	const ImGuiViewport* viewport = ImGui::GetMainViewport();
	const float panelWidth = PanelWidth();

	ImGui::SetNextWindowPos(viewport->WorkPos);
	ImGui::SetNextWindowSize(ImVec2(panelWidth, viewport->WorkSize.y));
	ImGui::Begin("EQZoneMapper", nullptr, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);

	ImGui::SeparatorText("EverQuest folder");
	ImGui::SetNextItemWidth(-80.f);
	bool apply = ImGui::InputText("##eqpath", m_eqPathEdit, sizeof(m_eqPathEdit), ImGuiInputTextFlags_EnterReturnsTrue);
	ImGui::SameLine();
	if (ImGui::Button("Browse..."))
	{
		std::string picked = PickFolder(m_eqPathEdit);
		if (!picked.empty())
		{
			strncpy_s(m_eqPathEdit, picked.c_str(), _TRUNCATE);
			apply = true;
		}
	}
	if (apply)
	{
		m_eqPath = m_eqPathEdit;
		RefreshMapFolders();
		RefreshZoneList();
		StartZoneScan();
		SaveViewerSettings();
		SetStatus(m_zoneGroups.empty() ? "No zones or maps found in that folder." : "Pick a zone.", m_zoneGroups.empty());
	}

	DrawZonePicker();
	DrawLayers();
	DrawGeneration();
	DrawMissingMaps();
	DrawView();

	ImGui::End();
}

void Viewer::DrawZonePicker()
{
	ImGui::SeparatorText("Zone");

	ImGui::SetNextItemWidth(-1.f);
	ImGui::InputTextWithHint("##filter", "Filter zones...", m_zoneFilter, sizeof(m_zoneFilter));

	ImGui::BeginChild("##zones", ImVec2(0, 200.f * ImGui::GetStyle().FontScaleDpi), ImGuiChildFlags_Borders);
	for (const auto& [group, zones] : m_zoneGroups)
	{
		std::vector<const ZoneEntry*> visible;
		for (const ZoneEntry& zone : zones)
		{
			if (ContainsNoCase(zone.longName, m_zoneFilter) || ContainsNoCase(zone.shortName, m_zoneFilter))
				visible.push_back(&zone);
		}

		if (visible.empty())
			continue;

		if (m_zoneFilter[0])
			ImGui::SetNextItemOpen(true);

		if (ImGui::TreeNode(group.c_str()))
		{
			for (const ZoneEntry* zone : visible)
			{
				std::string label = zone->longName == zone->shortName ? zone->shortName : zone->longName + " (" + zone->shortName + ")";
				if (!zone->hasGeometry)
					label += "  [map only]";

				// Dim zones the selected map folder has no file for.
				const bool dim = m_showMapFile && !zone->hasMapFile;
				if (dim)
					ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
				if (ImGui::Selectable(label.c_str(), zone->shortName == m_zone))
					SelectZone(zone->shortName);
				if (dim)
					ImGui::PopStyleColor();
			}
			ImGui::TreePop();
		}
	}
	ImGui::EndChild();

	if (m_scanJob.valid())
		ImGui::TextDisabled("Scanning the EverQuest folder for zones...");
	else
	{
		std::string sources;
		for (const std::string& source : m_zoneSources)
			sources += (sources.empty() ? "" : ", ") + source;
		ImGui::TextDisabled("Zones from: %s", sources.empty() ? "nothing yet" : sources.c_str());
	}
	ImGui::SetItemTooltip(
		"Zones.ini: optional zone list next to the program, grouped by expansion\n"
		"folder scan: zone files found in your EverQuest folder");
	if (m_showMapFile)
		ImGui::TextDisabled("Dimmed: no map file in the selected folder.");

	ImGui::SetNextItemWidth(-80.f);
	bool open = ImGui::InputTextWithHint("##manual", "Any zone or map name", m_zoneManual, sizeof(m_zoneManual), ImGuiInputTextFlags_EnterReturnsTrue);
	ImGui::SameLine();
	open |= ImGui::Button("Open", ImVec2(-1.f, 0.f));
	if (open && m_zoneManual[0])
		SelectZone(ToLower(m_zoneManual));
}

void Viewer::DrawLayers()
{
	ImGui::SeparatorText("Show");

	// Map file
	if (ImGui::Checkbox("Map file", &m_showMapFile))
	{
		RefreshZoneList();
		SaveViewerSettings();
	}

	ImGui::BeginDisabled(!m_showMapFile);
	ImGui::Indent();

	ImGui::SetNextItemWidth(-1.f);
	const char* preview = m_mapFolders[m_mapFolder].empty() ? "maps (stock)" : m_mapFolders[m_mapFolder].c_str();
	if (ImGui::BeginCombo("##mapfolder", preview))
	{
		for (int i = 0; i < static_cast<int>(m_mapFolders.size()); ++i)
		{
			const char* name = m_mapFolders[i].empty() ? "maps (stock)" : m_mapFolders[i].c_str();
			if (ImGui::Selectable(name, i == m_mapFolder))
			{
				m_mapFolder = i;
				RefreshZoneList();
				LoadMapFile();
				UpdateZRange();
				if (!m_mesh)
					m_frameRequested = true;
				SaveViewerSettings();
			}
		}
		ImGui::EndCombo();
	}

	if (!m_zone.empty())
	{
		if (m_mapFile.filesRead > 0)
			ImGui::TextDisabled("%d lines, %d labels", static_cast<int>(m_mapFile.LineCount()), static_cast<int>(m_mapFile.LabelCount()));
		else
			ImGui::TextDisabled("No map file for %s here.", m_zone.c_str());
	}

	ImGui::TextUnformatted("Layers");
	for (int i = 0; i < MAP_LAYER_COUNT; ++i)
	{
		ImGui::SameLine();
		char label[32];
		if (i == 0)
			sprintf_s(label, "Base##layer0");
		else
			sprintf_s(label, "_%d##layer%d", i, i);

		ImGui::BeginDisabled(!m_mapFile.layers[i].exists);
		if (ImGui::Checkbox(label, &m_mapLayerVisible[i]))
			SaveViewerSettings();
		ImGui::EndDisabled();
	}

	if (ImGui::Checkbox("File colors", &m_mapFileColors))
	{
		m_mapListsDirty = true;
		SaveViewerSettings();
	}
	ImGui::SetItemTooltip("Use the colors stored in the map file, or one color for every line.");
	ImGui::SameLine();
	ImGui::BeginDisabled(m_mapFileColors);
	if (ImGui::ColorEdit3("##maptint", m_mapTint.data(), ImGuiColorEditFlags_NoInputs))
	{
		m_mapListsDirty = true;
		SaveViewerSettings();
	}
	ImGui::EndDisabled();
	ImGui::SameLine();
	if (ImGui::Checkbox("Labels", &m_showLabels))
		SaveViewerSettings();

	if (ImGui::Checkbox("Auto-contrast", &m_autoContrast))
	{
		BackgroundChanged();
		SaveViewerSettings();
	}
	ImGui::SetItemTooltip("Draw lines and labels whose color is too close to the background in gray instead.");

	ImGui::Unindent();
	ImGui::EndDisabled();

	// Generated map
	if (ImGui::Checkbox("Generated map", &m_showGenerated))
	{
		SaveViewerSettings();
		if (m_showGenerated)
			EnsureMeshLoaded();
	}
	ImGui::SameLine();
	if (ImGui::Checkbox("Height colors", &m_generatedHeightColors))
		m_linesListDirty = true;

	// Zone geometry
	if (ImGui::Checkbox("Zone geometry", &m_showGeometry))
	{
		SaveViewerSettings();
		if (m_showGeometry)
			EnsureMeshLoaded();
	}
	ImGui::SameLine();
	if (ImGui::Checkbox("See inside", &m_cullBackFaces))
		SaveViewerSettings();
	ImGui::SetItemTooltip("Hide surfaces facing away from the camera, so you can look into rooms and caves from outside.");

	if (ImGui::Checkbox("Lines through geometry", &m_linesOnTop))
		SaveViewerSettings();
}

void Viewer::DrawGeneration()
{
	if (!ImGui::CollapsingHeader("Map generation"))
		return;

	if (!m_meshError.empty())
		ImGui::TextColored(ImVec4(1.f, 0.45f, 0.4f, 1.f), "%s", m_meshError.c_str());
	else if (!m_mesh && !m_zone.empty() && !WantsMesh())
		ImGui::TextWrapped("Turn on Generated map or Zone geometry to load %s's geometry.", m_zone.c_str());

	bool changed = false;
	changed |= ImGui::SliderFloat("Floor slope", &m_options.floorSlope, 10.f, 80.f, "%.0f deg");
	ImGui::SetItemTooltip("Surfaces flatter than this count as floor. Floor edges become map lines.");

	changed |= ImGui::Checkbox("Wall slices", &m_options.wallSlices);
	ImGui::SetItemTooltip("Cut walls horizontally every slice step. Catches walls not joined to their floor.");

	ImGui::BeginDisabled(!m_options.wallSlices);
	changed |= ImGui::SliderFloat("Slice step", &m_options.sliceStep, 5.f, 200.f, "%.0f");
	ImGui::SetItemTooltip("Height between wall slices.");
	changed |= ImGui::Checkbox("Only just above floors", &m_options.sliceNearFloorsOnly);
	ImGui::SetItemTooltip("Keep one slice per wall per floor level instead of rings all the way up.");
	ImGui::BeginDisabled(!m_options.sliceNearFloorsOnly);
	changed |= ImGui::SliderFloat("Floor reach", &m_options.sliceFloorReach, 0.f, 20.f, "%.1f");
	ImGui::SetItemTooltip("How far a wall may stand from the edge of its floor.");
	ImGui::EndDisabled();
	ImGui::EndDisabled();

	changed |= ImGui::SliderFloat("Min line length", &m_options.minChainLength, 0.f, 50.f, "%.1f");
	ImGui::SetItemTooltip("Connected runs of lines shorter than this are dropped (clutter).");
	changed |= ImGui::SliderFloat("Simplify", &m_options.simplifyTolerance, 0.f, 5.f, "%.2f");
	ImGui::SetItemTooltip("How far a simplified line may stray from the geometry.");
	changed |= ImGui::SliderInt("Max lines", &m_options.maxLines, 0, 300000);
	ImGui::SetItemTooltip("Cap per map; the longest runs are kept. 0 = no cap.");

	changed |= ImGui::Checkbox("Leave out geometry below the zone", &m_options.dropBelowZone);
	ImGui::SetItemTooltip("Leave out flat planes under the whole zone and leftover objects or rooms hanging\n"
		"below it, cut off from the zone by an empty height gap.");
	ImGui::BeginDisabled(!m_options.dropBelowZone);
	changed |= ImGui::SliderFloat("Gap below zone", &m_options.belowZoneGap, 100.f, 2000.f, "%.0f");
	ImGui::SetItemTooltip("How tall an empty gap has to be to cut geometry off from the zone.");
	float sharePercent = m_options.belowZoneMaxShare * 100.f;
	if (ImGui::SliderFloat("Max size below", &sharePercent, 0.f, 50.f, "%.0f%%"))
	{
		m_options.belowZoneMaxShare = sharePercent / 100.f;
		changed = true;
	}
	ImGui::SetItemTooltip("Only leave out geometry with at most this share of the zone's triangles,\n"
		"so real lower levels (mines, undercities) stay.");
	ImGui::EndDisabled();

	// The box is kept per zone, not with the settings above.
	ImGui::BeginDisabled(!m_mesh);
	if (ImGui::Checkbox("Only inside a box (this zone)", &m_options.clipToBox))
	{
		if (m_options.clipToBox && m_mesh && !ReadZoneBox(m_zone, m_options.boxMin, m_options.boxMax))
		{
			m_options.boxMin = m_meshLo;
			m_options.boxMax = m_meshHi;
		}
		m_boxDirty = true;
		changed = true;
	}
	ImGui::SetItemTooltip("Map only what's inside a box you size, shown in yellow. Remembered for this zone,\n"
		"and used by Generate missing maps. North is up on the map, as in game.");
	if (m_options.clipToBox && m_mesh)
	{
		const float speed = std::max({ m_meshHi.x - m_meshLo.x, m_meshHi.y - m_meshLo.y, m_meshHi.z - m_meshLo.z }) / 1000.f;
		bool boxChanged = false;

		// One slider per side, each kept from crossing its opposite. Map x grows eastward and
		// map y southward, so west and north are the smaller values.
		auto side = [&](const char* label, float* value, float lo, float hi) {
			boxChanged |= ImGui::DragFloat(label, value, speed, lo, hi, "%.0f", ImGuiSliderFlags_AlwaysClamp);
			ImGui::SetItemTooltip("Drag to move this side of the box, or double-click to type a value.");
		};
		MapPoint& lo = m_options.boxMin;
		MapPoint& hi = m_options.boxMax;
		side("North side", &lo.y, m_meshLo.y, hi.y);
		side("South side", &hi.y, lo.y, m_meshHi.y);
		side("West side", &lo.x, m_meshLo.x, hi.x);
		side("East side", &hi.x, lo.x, m_meshHi.x);
		side("Top", &hi.z, lo.z, m_meshHi.z);
		side("Bottom", &lo.z, m_meshLo.z, hi.z);
		if (ImGui::Button("Reset box to the whole zone"))
		{
			m_options.boxMin = m_meshLo;
			m_options.boxMax = m_meshHi;
			boxChanged = true;
		}

		if (boxChanged)
		{
			m_boxDirty = true;
			changed = true;
		}
	}
	ImGui::EndDisabled();

	// Saved once you let go, not on every step of a drag.
	if (m_boxDirty && !ImGui::IsAnyItemActive())
		SaveZoneBox();

	if (changed && m_autoRebuild)
		StartRebuild();

	if (ImGui::Checkbox("Rebuild as I change settings", &m_autoRebuild))
		SaveViewerSettings();

	ImGui::BeginDisabled(!m_mesh);
	if (ImGui::Button("Rebuild"))
		StartRebuild();
	ImGui::SameLine();
	if (ImGui::Button("Defaults"))
	{
		MapOptions defaults;
		defaults.clipToBox = m_options.clipToBox; // the zone's box isn't a setting
		defaults.boxMin = m_options.boxMin;
		defaults.boxMax = m_options.boxMax;
		m_options = defaults;
		StartRebuild();
	}
	ImGui::EndDisabled();
	ImGui::SameLine();
	if (ImGui::Button("Save as defaults"))
		SaveMapOptionsAsDefaults();
	ImGui::SetItemTooltip("Use these settings every time the viewer starts, and for Generate missing maps.");

	ImGui::BeginDisabled(m_lines.empty() || m_job.valid());
	std::string saveLabel = m_zone.empty() ? std::string("Save generated map") : "Save to maps\\ZoneMapper\\" + m_zone + ".txt";
	if (ImGui::Button(saveLabel.c_str(), ImVec2(-1.f, 0.f)))
		SaveGeneratedMap();
	ImGui::EndDisabled();
}

void Viewer::DrawView()
{
	ImGui::SeparatorText("View");

	// Full picker: click the swatch for a color wheel, or edit the RGB values directly.
	ImGui::SetNextItemWidth(-90.f * ImGui::GetStyle().FontScaleDpi);
	if (ImGui::ColorEdit3("##background", m_background.data(), ImGuiColorEditFlags_PickerHueWheel))
	{
		BackgroundChanged();
		SaveViewerSettings();
	}
	ImGui::SameLine();
	if (ImGui::Button("Black", ImVec2(-1.f, 0.f)))
	{
		m_background = DEFAULT_BACKGROUND;
		BackgroundChanged();
		SaveViewerSettings();
	}
	ImGui::SetItemTooltip("Reset the background to black.");
	ImGui::TextDisabled("Background color");

	ImGui::Checkbox("Height filter", &m_heightFilter);
	ImGui::BeginDisabled(!m_heightFilter);
	ImGui::SetNextItemWidth(-1.f);
	float speed = std::max(0.5f, (m_zMax - m_zMin) / 500.f);
	ImGui::DragFloatRange2("##zfilter", &m_filterMin, &m_filterMax, speed, m_zMin, m_zMax, "Min Z %.0f", "Max Z %.0f");
	ImGui::EndDisabled();

	ImGui::SliderFloat("Line width", &m_lineWidth, 1.f, 4.f, "%.1f");

	if (ImGui::Button("Frame (F)"))
		FrameView();
	ImGui::SameLine();
	if (ImGui::Button("Look down (T)"))
		LookStraightDown();

	ImGui::SliderFloat("Move speed", &m_moveSpeed, 5.f, 10000.f, "%.0f", ImGuiSliderFlags_Logarithmic);

	ImGui::Spacing();
	ImGui::TextDisabled("Right/left drag: look around");
	ImGui::TextDisabled("W/S or wheel: fly where you look");
	ImGui::TextDisabled("A/D: strafe   Q/E: down/up");
	ImGui::TextDisabled("Middle drag: slide   Shift/Ctrl: fast/slow");
}

void Viewer::DrawOverlay(int width, int height)
{
	ImDrawList* draw = ImGui::GetBackgroundDrawList();
	const Vec4 viewport = Viewport();

	// Labels from the map file, projected into the view.
	if (m_showMapFile && m_showLabels)
	{
		for (int layer = 0; layer < MAP_LAYER_COUNT; ++layer)
		{
			if (!m_mapLayerVisible[layer])
				continue;

			for (const MapLabel& label : m_mapFile.layers[layer].labels)
			{
				if (m_heightFilter && (label.pos.z < m_filterMin || label.pos.z > m_filterMax))
					continue;

				Vec3 r = ToRender(label.pos);
				if ((m_proj * m_view * Vec4(r, 1.f)).w <= 0.f)
					continue;

				Vec3 screen = Project(r, m_view, m_proj, viewport);
				if (screen.x < m_viewX || screen.y < 0.f || screen.x > width || screen.y > height)
					continue;

				Vec3 color = Contrast(m_mapFileColors ? Vec3(label.red, label.green, label.blue) / 255.f : m_mapTint);
				ImVec2 pos(screen.x, height - screen.y);
				ImVec2 textPos(pos.x + 5.f, pos.y - ImGui::GetFontSize() * 0.5f);
				ImVec2 textSize = ImGui::CalcTextSize(label.text.c_str());

				draw->AddRectFilled(ImVec2(textPos.x - 2.f, textPos.y - 1.f), ImVec2(textPos.x + textSize.x + 2.f, textPos.y + textSize.y + 1.f),
					ToImColor(m_background, 0.75f), 2.f);
				draw->AddCircleFilled(pos, 3.f, ToImColor(color));
				draw->AddText(textPos, ToImColor(color), label.text.c_str());
			}
		}
	}

	// Status and cursor location, bottom right of the 3D view.
	const ImGuiViewport* vp = ImGui::GetMainViewport();
	ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - 10.f, vp->WorkPos.y + vp->WorkSize.y - 10.f), 0, ImVec2(1.f, 1.f));
	ImGui::SetNextWindowBgAlpha(0.7f);
	ImGui::Begin("##status", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings);

	if (m_job.valid())
	{
		float seconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - m_jobStart).count();
		ImGui::Text("%s %s... %.1fs", m_jobIsLoad ? "Loading geometry for" : "Generating", m_jobZone.c_str(), seconds);
	}
	else if (!m_status.empty())
	{
		ImGui::TextColored(m_statusIsError ? ImVec4(1.f, 0.45f, 0.4f, 1.f) : ImVec4(0.8f, 0.9f, 0.8f, 1.f), "%s", m_status.c_str());
	}

	if (m_cursorValid)
	{
		// /loc prints Y, X, Z; map coordinates are the negated game X/Y.
		ImGui::Text("Cursor  /loc %.1f, %.1f, %.1f%s", -m_cursorMap.x, -m_cursorMap.y, m_cursorMap.z,
			m_cursorOnSurface ? "" : "  (at view height)");
	}

	ImGui::End();
}

//----------------------------------------------------------------------------
// camera

void Viewer::HandleCameraInput(int width, int height)
{
	ImGuiIO& io = ImGui::GetIO();

	const float yaw = Radians(m_yaw);
	const Vec3 forward = CameraForward();
	const Vec3 right(std::sin(yaw), -std::cos(yaw), 0.f);
	const Vec3 up = Cross(right, forward);

	// Look around: hold the right (or, for now, left) button and move the mouse. Only starts
	// when the click lands in the 3D view, but keeps going if the mouse wanders over the panel.
	const bool overView = !io.WantCaptureMouse;

	// Any click in the 3D view takes keyboard focus away from the panel (e.g. the zone filter
	// box), so WASD reaches the camera.
	if (overView && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right)
		|| ImGui::IsMouseClicked(ImGuiMouseButton_Middle)))
	{
		ImGui::SetWindowFocus(nullptr);
	}

	if (overView && (ImGui::IsMouseClicked(ImGuiMouseButton_Right) || ImGui::IsMouseClicked(ImGuiMouseButton_Left)))
		m_looking = true;
	if (!ImGui::IsMouseDown(ImGuiMouseButton_Right) && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
		m_looking = false;

	if (m_looking)
	{
		m_yaw -= io.MouseDelta.x * 0.2f;
		m_pitch = std::clamp(m_pitch - io.MouseDelta.y * 0.2f, -89.5f, 89.5f);
	}

	// Slide the view with the middle button.
	if (overView && ImGui::IsMouseClicked(ImGuiMouseButton_Middle))
		m_sliding = true;
	if (!ImGui::IsMouseDown(ImGuiMouseButton_Middle))
		m_sliding = false;

	if (m_sliding)
	{
		const float scale = m_moveSpeed * 0.002f;
		m_eye -= right * io.MouseDelta.x * scale;
		m_eye += up * io.MouseDelta.y * scale;
	}

	// Wheel: move forward/back along the view direction.
	if (overView && io.MouseWheel != 0.f)
		m_eye += forward * io.MouseWheel * m_moveSpeed * 0.25f;

	// While mouse-looking the keys always fly the camera, whatever had focus before.
	if (!io.WantCaptureKeyboard || m_looking || m_sliding)
	{
		float speed = m_moveSpeed * io.DeltaTime;
		if (io.KeyShift) speed *= 4.f;
		if (io.KeyCtrl) speed *= 0.25f;

		// Forward/back follow the camera, including up and down.
		if (ImGui::IsKeyDown(ImGuiKey_W) || ImGui::IsKeyDown(ImGuiKey_UpArrow)) m_eye += forward * speed;
		if (ImGui::IsKeyDown(ImGuiKey_S) || ImGui::IsKeyDown(ImGuiKey_DownArrow)) m_eye -= forward * speed;
		if (ImGui::IsKeyDown(ImGuiKey_D) || ImGui::IsKeyDown(ImGuiKey_RightArrow)) m_eye += right * speed;
		if (ImGui::IsKeyDown(ImGuiKey_A) || ImGui::IsKeyDown(ImGuiKey_LeftArrow)) m_eye -= right * speed;
		if (ImGui::IsKeyDown(ImGuiKey_E)) m_eye.z += speed;
		if (ImGui::IsKeyDown(ImGuiKey_Q)) m_eye.z -= speed;
		if (ImGui::IsKeyPressed(ImGuiKey_F, false)) FrameView();
		if (ImGui::IsKeyPressed(ImGuiKey_T, false)) LookStraightDown();
	}
}

Vec3 Viewer::CameraForward() const
{
	const float yaw = Radians(m_yaw), pitch = Radians(m_pitch);
	return { std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw), std::sin(pitch) };
}

void Viewer::LookStraightDown()
{
	// North up on screen, like the in-game map.
	m_yaw = 90.f;
	m_pitch = -89.5f;
}

bool Viewer::ComputeBounds(Vec3& lo, Vec3& hi) const
{
	lo = Vec3(FLT_MAX);
	hi = Vec3(-FLT_MAX);

	auto add = [&](const MapPoint& p) {
		Vec3 r = ToRender(p);
		lo = Min(lo, r);
		hi = Max(hi, r);
	};

	if (m_mesh)
	{
		for (size_t i = 0; i < m_mesh->verts.size(); ++i)
		{
			if (m_meshBelowZone.empty() || !m_meshBelowZone[i / 3])
				add(m_mesh->verts[i]);
		}
	}

	for (const MapLine& line : m_lines)
	{
		add(line.a);
		add(line.b);
	}

	for (const MapLayer& layer : m_mapFile.layers)
	{
		for (const MapLine& line : layer.lines)
		{
			add(line.a);
			add(line.b);
		}
		for (const MapLabel& label : layer.labels)
			add(label.pos);
	}

	return lo.x <= hi.x;
}

void Viewer::FrameView()
{
	Vec3 lo, hi;
	if (!ComputeBounds(lo, hi))
		return;

	const Vec3 center = (lo + hi) * 0.5f;
	m_focusZ = center.z;
	m_sceneSize = std::max({ hi.x - lo.x, hi.y - lo.y, hi.z - lo.z, 50.f });
	m_moveSpeed = std::clamp(m_sceneSize * 0.25f, 20.f, 5000.f);

	// Map files on their own read best from above, like the in-game map; geometry reads
	// best at an angle. Either way north is up.
	m_yaw = 90.f;
	m_pitch = m_showGeometry ? -60.f : -89.5f;

	// Back away from the center until the footprint fills the view area, with a margin.
	const float aspect = static_cast<float>(m_viewWidth) / m_viewHeight;
	const float halfHeight = std::max({ (hi.y - lo.y) * 0.5f, (hi.x - lo.x) * 0.5f / aspect, 25.f });
	const float distance = halfHeight / std::tan(Radians(FOV_DEGREES) * 0.5f) * 1.1f + (hi.z - lo.z) * 0.5f;
	m_eye = center - CameraForward() * distance;
}

void Viewer::UpdateZRange()
{
	Vec3 lo, hi;
	if (!ComputeBounds(lo, hi))
		lo = hi = Vec3(0.f);

	m_zMin = lo.z;
	m_zMax = hi.z;
	m_filterMin = m_zMin;
	m_filterMax = m_zMax;
}

//----------------------------------------------------------------------------
// rendering

Vec3 Viewer::Contrast(const Vec3& color) const
{
	if (!m_autoContrast || Distance(color, m_background) >= 0.35f)
		return color;

	// Too close to the background: light gray on dark backgrounds, dark gray on light ones.
	const float luminance = Dot(m_background, Vec3(0.299f, 0.587f, 0.114f));
	return luminance < 0.5f ? Vec3(0.85f) : Vec3(0.15f);
}

void Viewer::BackgroundChanged()
{
	// Line colors depend on the background through auto-contrast.
	m_mapListsDirty = true;
	m_linesListDirty = true;
}

void Viewer::RebuildMeshList()
{
	if (!m_meshList)
		m_meshList = glGenLists(1);

	std::vector<float> positions;
	std::vector<unsigned char> colors;

	if (m_mesh)
	{
		const size_t triCount = m_mesh->up.size();
		positions.reserve(triCount * 9);
		colors.reserve(triCount * 9);

		const Vec3 light = Normalize(Vec3(0.4f, 0.3f, 0.85f));
		const float floorCos = std::cos(Radians(m_options.floorSlope));

		for (size_t t = 0; t < triCount; ++t)
		{
			if (!m_meshBelowZone.empty() && m_meshBelowZone[t])
				continue;

			Vec3 v[3];
			for (int i = 0; i < 3; ++i)
				v[i] = ToRender(m_mesh->verts[t * 3 + i]);

			Vec3 n = Cross(v[1] - v[0], v[2] - v[0]);
			float len = Length(n);
			float shade = len > 0.f ? 0.35f + 0.65f * std::abs(Dot(n / len, light)) : 0.5f;

			const float up = m_mesh->up[t];
			Vec3 base = up >= floorCos ? Vec3(0.42f, 0.48f, 0.42f)
				: up > -floorCos ? Vec3(0.40f, 0.40f, 0.46f)
				: Vec3(0.28f, 0.26f, 0.30f);
			Vec3 c = Clamp(base * shade, 0.f, 1.f) * 255.f;

			for (int i = 0; i < 3; ++i)
			{
				positions.insert(positions.end(), { v[i].x, v[i].y, v[i].z });
				colors.insert(colors.end(), { static_cast<unsigned char>(c.x), static_cast<unsigned char>(c.y), static_cast<unsigned char>(c.z) });
			}
		}
	}

	glNewList(m_meshList, GL_COMPILE);
	if (!positions.empty())
	{
		glEnableClientState(GL_VERTEX_ARRAY);
		glEnableClientState(GL_COLOR_ARRAY);
		glVertexPointer(3, GL_FLOAT, 0, positions.data());
		glColorPointer(3, GL_UNSIGNED_BYTE, 0, colors.data());
		glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(positions.size() / 3));
		glDisableClientState(GL_COLOR_ARRAY);
		glDisableClientState(GL_VERTEX_ARRAY);
	}
	glEndList();
}

void Viewer::RebuildLineList(unsigned int& list, const std::vector<MapLine>& lines, bool useLineColors, const Vec3& tint)
{
	if (!list)
		list = glGenLists(1);

	std::vector<float> positions;
	std::vector<unsigned char> colors;
	positions.reserve(lines.size() * 6);
	colors.reserve(lines.size() * 6);

	for (const MapLine& line : lines)
	{
		Vec3 a = ToRender(line.a), b = ToRender(line.b);
		positions.insert(positions.end(), { a.x, a.y, a.z, b.x, b.y, b.z });

		Vec3 color = Contrast(useLineColors ? Vec3(line.red, line.green, line.blue) / 255.f : tint);
		unsigned char r = static_cast<unsigned char>(color.x * 255.f + 0.5f);
		unsigned char g = static_cast<unsigned char>(color.y * 255.f + 0.5f);
		unsigned char bl = static_cast<unsigned char>(color.z * 255.f + 0.5f);
		colors.insert(colors.end(), { r, g, bl, r, g, bl });
	}

	glNewList(list, GL_COMPILE);
	if (!positions.empty())
	{
		glEnableClientState(GL_VERTEX_ARRAY);
		glEnableClientState(GL_COLOR_ARRAY);
		glVertexPointer(3, GL_FLOAT, 0, positions.data());
		glColorPointer(3, GL_UNSIGNED_BYTE, 0, colors.data());
		glDrawArrays(GL_LINES, 0, static_cast<GLsizei>(positions.size() / 3));
		glDisableClientState(GL_COLOR_ARRAY);
		glDisableClientState(GL_VERTEX_ARRAY);
	}
	glEndList();
}

void Viewer::Render(int width, int height)
{
	if (m_meshListDirty)
	{
		RebuildMeshList();
		m_meshListDirty = false;
	}
	if (m_linesListDirty)
	{
		RebuildLineList(m_linesList, m_lines, m_generatedHeightColors, Vec3(0.95f, 0.85f, 0.3f));
		m_linesListDirty = false;
	}
	if (m_mapListsDirty)
	{
		for (int i = 0; i < MAP_LAYER_COUNT; ++i)
			RebuildLineList(m_mapLists[i], m_mapFile.layers[i].lines, m_mapFileColors, m_mapTint);
		m_mapListsDirty = false;
	}

	glViewport(0, 0, width, height);
	glClearColor(m_background.x, m_background.y, m_background.z, 1.f);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

	if (width <= 0 || height <= 0)
		return;

	glViewport(m_viewX, 0, m_viewWidth, m_viewHeight);

	const float nearPlane = std::clamp(m_sceneSize * 0.0005f, 0.5f, 10.f);
	const float farPlane = m_sceneSize * 6.f + 5000.f;
	m_proj = Perspective(Radians(FOV_DEGREES), static_cast<float>(m_viewWidth) / m_viewHeight, nearPlane, farPlane);
	m_view = LookAt(m_eye, m_eye + CameraForward(), Vec3(0.f, 0.f, 1.f));

	glMatrixMode(GL_PROJECTION);
	glLoadMatrixf(m_proj.data());
	glMatrixMode(GL_MODELVIEW);
	glLoadMatrixf(m_view.data());

	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_LEQUAL);
	glDisable(GL_CULL_FACE);
	glDisable(GL_LIGHTING);
	glDisable(GL_TEXTURE_2D);
	glDisable(GL_BLEND);

	if (m_heightFilter)
	{
		const double lower[4] = { 0.0, 0.0, 1.0, -static_cast<double>(m_filterMin) };
		const double upper[4] = { 0.0, 0.0, -1.0, static_cast<double>(m_filterMax) };
		glClipPlane(GL_CLIP_PLANE0, lower);
		glClipPlane(GL_CLIP_PLANE1, upper);
		glEnable(GL_CLIP_PLANE0);
		glEnable(GL_CLIP_PLANE1);
	}

	if (m_showGeometry && m_mesh && m_meshList)
	{
		// Zone triangles wind counter-clockwise seen from their front (floors face up, walls
		// face into rooms), so culling back faces lets you see inside from outside.
		if (m_cullBackFaces)
		{
			glFrontFace(GL_CCW);
			glCullFace(GL_BACK);
			glEnable(GL_CULL_FACE);
		}

		// Only what's inside the box: its height sides tighten the height filter's planes, and
		// planes 2-5 take the other four (render y is the negated map y).
		const bool box = m_options.clipToBox;
		if (box)
		{
			const MapPoint& lo = m_options.boxMin;
			const MapPoint& hi = m_options.boxMax;
			const double zLo = m_heightFilter ? std::max(lo.z, m_filterMin) : lo.z;
			const double zHi = m_heightFilter ? std::min(hi.z, m_filterMax) : hi.z;
			const double planes[6][4] = {
				{ 0.0, 0.0, 1.0, -zLo },
				{ 0.0, 0.0, -1.0, zHi },
				{ 1.0, 0.0, 0.0, -static_cast<double>(lo.x) },
				{ -1.0, 0.0, 0.0, static_cast<double>(hi.x) },
				{ 0.0, 1.0, 0.0, static_cast<double>(hi.y) },
				{ 0.0, -1.0, 0.0, -static_cast<double>(lo.y) },
			};
			for (int i = 0; i < 6; ++i)
			{
				glClipPlane(GL_CLIP_PLANE0 + i, planes[i]);
				glEnable(GL_CLIP_PLANE0 + i);
			}
		}

		// Push the surfaces back slightly so lines lying on them stay visible.
		glEnable(GL_POLYGON_OFFSET_FILL);
		glPolygonOffset(1.f, 2.f);
		glCallList(m_meshList);
		glDisable(GL_POLYGON_OFFSET_FILL);
		glDisable(GL_CULL_FACE);

		if (box)
		{
			for (int i = 2; i < 6; ++i)
				glDisable(GL_CLIP_PLANE0 + i);

			// Back to just the height filter for the lines.
			if (m_heightFilter)
			{
				const double lower[4] = { 0.0, 0.0, 1.0, -static_cast<double>(m_filterMin) };
				const double upper[4] = { 0.0, 0.0, -1.0, static_cast<double>(m_filterMax) };
				glClipPlane(GL_CLIP_PLANE0, lower);
				glClipPlane(GL_CLIP_PLANE1, upper);
			}
			else
			{
				glDisable(GL_CLIP_PLANE0);
				glDisable(GL_CLIP_PLANE1);
			}
		}
	}

	if (m_linesOnTop)
		glDepthFunc(GL_ALWAYS);

	glLineWidth(m_lineWidth);
	if (m_showMapFile)
	{
		for (int i = 0; i < MAP_LAYER_COUNT; ++i)
		{
			if (m_mapLayerVisible[i] && m_mapLists[i])
				glCallList(m_mapLists[i]);
		}
	}
	if (m_showGenerated && m_linesList)
		glCallList(m_linesList);
	glLineWidth(1.f);
	glDepthFunc(GL_LEQUAL);

	UpdateCursor(width, height);

	glDisable(GL_CLIP_PLANE0);
	glDisable(GL_CLIP_PLANE1);

	// The box being generated inside, always on top.
	if (m_options.clipToBox && m_mesh && WantsMesh())
	{
		const MapPoint& lo = m_options.boxMin;
		const MapPoint& hi = m_options.boxMax;
		Vec3 c[8];
		for (int i = 0; i < 8; ++i)
			c[i] = ToRender({ (i & 1) ? hi.x : lo.x, (i & 2) ? hi.y : lo.y, (i & 4) ? hi.z : lo.z });

		static constexpr int EDGES[12][2] = { { 0, 1 }, { 2, 3 }, { 4, 5 }, { 6, 7 }, { 0, 2 }, { 1, 3 },
			{ 4, 6 }, { 5, 7 }, { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 } };

		glDepthFunc(GL_ALWAYS);
		glLineWidth(2.f);
		glColor3f(1.f, 0.85f, 0.1f);
		glBegin(GL_LINES);
		for (const auto& [a, b] : EDGES)
		{
			glVertex3f(c[a].x, c[a].y, c[a].z);
			glVertex3f(c[b].x, c[b].y, c[b].z);
		}
		glEnd();
		glLineWidth(1.f);
		glDepthFunc(GL_LEQUAL);
	}

	glDisable(GL_DEPTH_TEST);
}

void Viewer::UpdateCursor(int width, int height)
{
	m_cursorValid = false;

	ImGuiIO& io = ImGui::GetIO();
	if (io.WantCaptureMouse || io.MousePos.x < m_viewX || io.MousePos.y < 0.f || io.MousePos.x >= width || io.MousePos.y >= height)
		return;

	const Vec4 viewport = Viewport();
	const float mx = io.MousePos.x + 0.5f;
	const float my = height - io.MousePos.y - 0.5f;

	// Something drawn under the cursor: use its depth.
	float depth = 1.f;
	glReadPixels(static_cast<int>(mx), static_cast<int>(my), 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &depth);
	if (depth < 1.f)
	{
		Vec3 r = Unproject(Vec3(mx, my, depth), m_view, m_proj, viewport);
		m_cursorMap = Vec3(r.x, -r.y, r.z);
		m_cursorValid = true;
		m_cursorOnSurface = true;
		return;
	}

	// Otherwise intersect with a horizontal plane through the middle of the zone (useful for
	// map files, where the cursor is rarely exactly on a line).
	Vec3 nearPoint = Unproject(Vec3(mx, my, 0.f), m_view, m_proj, viewport);
	Vec3 farPoint = Unproject(Vec3(mx, my, 1.f), m_view, m_proj, viewport);
	Vec3 dir = farPoint - nearPoint;
	if (std::abs(dir.z) < 1e-6f)
		return;

	float t = (m_focusZ - nearPoint.z) / dir.z;
	if (t < 0.f)
		return;

	Vec3 r = nearPoint + dir * t;
	m_cursorMap = Vec3(r.x, -r.y, r.z);
	m_cursorValid = true;
	m_cursorOnSurface = false;
}
