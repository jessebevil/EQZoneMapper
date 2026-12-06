//
// Viewer.h
//
// EQZoneMapper viewer: shows EQ map files (stock, custom or generated) in 3D, optionally with the
// zone's geometry and a freshly generated map, and generates/saves maps with adjustable settings.
//

#pragma once

#include "core/MapBuilder.h"
#include "core/Math.h"
#include "MapFile.h"

#include <array>
#include <chrono>
#include <atomic>
#include <future>
#include <mutex>
#include <thread>
#include <memory>
#include <string>
#include <vector>

struct ViewerStartup
{
	std::string zone;           // zone to open on startup
	std::string eqPath;         // overrides the saved EverQuest folder
	bool saveMap = false;       // save the generated map once built
	std::string screenshotPath; // write a .bmp of the window once everything has loaded
	bool exitWhenDone = false;
	int generateMissing = 0;    // start "generate missing maps" on startup; >0 limits the count, -1 = all
};

class Viewer
{
public:
	explicit Viewer(const ViewerStartup& startup);
	~Viewer();

	// One frame of UI and 3D rendering. Returns false when the viewer wants to quit.
	bool Frame(int width, int height);

	// True once the window should capture a screenshot after this frame is rendered.
	bool WantsScreenshot() const { return m_screenshotState == ScreenshotState::Capture; }
	const std::string& ScreenshotPath() const { return m_startup.screenshotPath; }
	void ScreenshotTaken(bool ok);

private:
	enum class ScreenshotState { None, Waiting, Capture, Done };

	struct ZoneEntry
	{
		std::string shortName;
		std::string longName;
		bool hasGeometry = false;
		bool hasMapFile = false;
	};

	struct BuildResult
	{
		bool ok = false;
		std::string error;
		std::string zone;
		std::shared_ptr<const ZoneMesh> mesh;
		std::vector<uint8_t> belowZone; // per mesh triangle; empty if not leaving any out
		std::vector<MapLine> lines;
		MapBuildStats stats;
		float seconds = 0.f;
	};

	// settings
	void LoadSettings();
	void SaveViewerSettings();
	void SaveMapOptionsAsDefaults();
	std::string ConfigPath() const;
	bool ReadZoneBox(const std::string& zone, MapPoint& lo, MapPoint& hi) const; // false if the zone has none
	void SaveZoneBox();

	// zones and map folders
	void RefreshMapFolders();
	void RefreshZoneList();
	void StartZoneScan();
	void PollZoneScan();
	bool HasZoneGeometry(const std::string& zone) const;
	std::string MapFolderPath() const;
	std::string GeneratedMapFolder() const;

	// zone selection and jobs
	void SelectZone(const std::string& zone);
	bool WantsMesh() const { return m_showGeometry || m_showGenerated; }
	void EnsureMeshLoaded();
	void StartLoad(const std::string& zone);
	void StartRebuild();
	void PollJob();
	void LoadMapFile();
	bool SaveGeneratedMap();

	// generate missing maps (background batch)
	std::vector<std::string> FindMissingMaps() const;
	void StartBatch(int limit = -1);
	void StopBatch();
	void PollBatch();

	// UI
	void DrawSidePanel();
	void DrawZonePicker();
	void DrawLayers();
	void DrawGeneration();
	void DrawMissingMaps();
	void DrawView();
	void DrawOverlay(int width, int height);
	void SetStatus(std::string text, bool error = false);

	// rendering
	void HandleCameraInput(int width, int height);
	Vec3 CameraForward() const;
	void LookStraightDown();
	bool ComputeBounds(Vec3& lo, Vec3& hi) const; // render space
	void FrameView();
	void UpdateZRange();
	void Render(int width, int height);
	void UpdateCursor(int width, int height);
	void RebuildMeshList();
	void RebuildLineList(unsigned int& list, const std::vector<MapLine>& lines, bool useLineColors, const Vec3& tint);
	Vec3 ToRender(const MapPoint& p) const { return { p.x, -p.y, p.z }; }
	Vec3 Contrast(const Vec3& color) const;
	void BackgroundChanged();

	ViewerStartup m_startup;

	// settings
	std::string m_eqPath;
	char m_eqPathEdit[512] = {};
	MapOptions m_options;
	bool m_autoRebuild = true;

	// zone list
	std::vector<std::pair<std::string, std::vector<ZoneEntry>>> m_zoneGroups;
	int m_zonesMissingFiles = 0;
	std::vector<std::string> m_zoneSources;   // where the zone list came from, for display
	std::future<std::vector<std::string>> m_scanJob;
	std::atomic_bool m_scanCancel{ false };
	std::vector<std::string> m_scannedZones;  // zone archives found in the EverQuest folder
	char m_zoneFilter[64] = {};
	char m_zoneManual[64] = {};

	// current zone
	std::string m_zone;
	std::shared_ptr<const ZoneMesh> m_mesh; // geometry of m_zone, once loaded
	std::vector<uint8_t> m_meshBelowZone;   // triangles of m_mesh left out as below the zone
	MapPoint m_meshLo, m_meshHi;            // extent of all of m_mesh
	bool m_boxDirty = false;                // m_options' box changed since it was saved
	std::vector<MapLine> m_lines;           // generated map of m_zone
	MapBuildStats m_stats;
	float m_buildSeconds = 0.f;
	std::string m_meshError;                // why m_zone's geometry couldn't be loaded

	// map file layer
	std::vector<std::string> m_mapFolders; // "" = stock maps folder
	int m_mapFolder = 0;
	MapFileData m_mapFile;

	// background job
	std::future<BuildResult> m_job;
	bool m_jobIsLoad = false;
	std::string m_jobZone;
	std::string m_pendingLoad;  // zone to load once the current job finishes
	bool m_rebuildPending = false;
	std::chrono::steady_clock::time_point m_jobStart;

	// layers
	bool m_showMapFile = true;
	std::array<bool, MAP_LAYER_COUNT> m_mapLayerVisible = { true, true, true, true };
	bool m_mapFileColors = true;
	bool m_autoContrast = true; // redraw lines too close to the background color
	Vec3 m_mapTint{ 1.f, 0.35f, 0.85f };
	bool m_showLabels = true;
	bool m_showGenerated = false;
	bool m_generatedHeightColors = true;
	bool m_showGeometry = false;
	bool m_cullBackFaces = true; // see into rooms from outside
	bool m_linesOnTop = false;

	// view
	Vec3 m_background{ 0.f, 0.f, 0.f };
	bool m_heightFilter = false;
	float m_zMin = 0.f, m_zMax = 0.f;
	float m_filterMin = 0.f, m_filterMax = 0.f;
	float m_lineWidth = 1.5f;

	unsigned int m_meshList = 0;
	unsigned int m_linesList = 0;
	std::array<unsigned int, MAP_LAYER_COUNT> m_mapLists = {};
	bool m_meshListDirty = false;
	bool m_linesListDirty = false;
	bool m_mapListsDirty = false;

	// fly camera (render space: map X, -map Y, Z). Yaw 90 faces north; negative pitch looks down.
	Vec3 m_eye{ 0.f, 0.f, 1000.f };
	float m_yaw = 90.f;
	float m_pitch = -60.f;
	float m_moveSpeed = 300.f; // units per second
	float m_sceneSize = 2000.f;
	float m_focusZ = 0.f;      // height of the cursor plane when nothing is under the cursor
	bool m_looking = false;
	bool m_sliding = false;
	Mat4 m_view;
	Mat4 m_proj;

	// 3D view area, right of the side panel (window pixels)
	int m_viewX = 0;
	int m_viewWidth = 1;
	int m_viewHeight = 1;
	bool m_frameRequested = false; // frame once the view size is known
	Vec4 Viewport() const { return { static_cast<float>(m_viewX), 0.f, static_cast<float>(m_viewWidth), static_cast<float>(m_viewHeight) }; }
	float PanelWidth() const;

	// cursor readout
	bool m_cursorValid = false;
	bool m_cursorOnSurface = false;
	Vec3 m_cursorMap{ 0.f };

	std::string m_status;
	bool m_statusIsError = false;

	// generate missing maps
	std::thread m_batchThread;
	std::atomic_bool m_batchRunning{ false };
	std::atomic_bool m_batchCancel{ false };
	std::atomic_int m_batchDone{ 0 };
	std::atomic_int m_batchFailed{ 0 };
	int m_batchTotal = 0;
	std::mutex m_batchMutex;          // guards the two below
	std::string m_batchCurrent;
	std::vector<std::string> m_batchErrors;
	int m_missingCount = -1;          // cached; -1 = not counted yet
	bool m_batchWasRunning = false;
	bool m_startupBatchStarted = false;

	ScreenshotState m_screenshotState = ScreenshotState::None;
	int m_framesSinceReady = 0;
	bool m_quit = false;
};
