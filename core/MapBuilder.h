//
// MapBuilder.h
//
// Turns zone geometry into EQ map file lines. Nothing in here touches game state, so it
// is safe to call from a worker thread.
//
// Output uses the same coordinate system as the stock EQ map files: x and y are the negated /loc
// x and y, z is height.
//

#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

struct MapPoint
{
	float x = 0.f;
	float y = 0.f;
	float z = 0.f;
};

struct MapLine
{
	MapPoint a;
	MapPoint b;
	uint8_t red = 0;
	uint8_t green = 0;
	uint8_t blue = 0;
};

struct MapOptions
{
	// Triangles whose slope is at most this many degrees from horizontal count as floor.
	float floorSlope = 50.f;

	// Slice wall triangles with horizontal planes every sliceStep units. Floor outlines alone
	// miss walls that aren't welded to their floors, which is common.
	bool wallSlices = true;
	float sliceStep = 15.f;

	// Only keep slices within sliceStep above a floor, so each wall gets one outline per level.
	// sliceFloorReach is how far (horizontally) a wall may stand from the edge of its floor.
	bool sliceNearFloorsOnly = true;
	float sliceFloorReach = 6.f;

	// Chains of connected lines shorter than this in total are dropped (small-object clutter).
	float minChainLength = 10.f;

	// Upper bound on lines per map; the longest chains are kept. 0 = no limit.
	int maxLines = 150000;

	// Max deviation allowed when simplifying chains of segments.
	float simplifyTolerance = 1.0f;

	// Leave out geometry hanging below the zone, cut off from it by an empty height gap of at
	// least belowZoneGap: flat planes under the whole zone, and leftover objects or rooms players
	// never reach. Only layers with at most belowZoneMaxShare of the zone's triangles count.
	bool dropBelowZone = true;
	float belowZoneGap = 500.f;
	float belowZoneMaxShare = 0.1f;

	// Only use geometry inside this box (map coordinates), and cut lines off at its sides.
	bool clipToBox = false;
	MapPoint boxMin, boxMax;
};

struct MapBuildStats
{
	int triangles = 0;
	int belowZoneTriangles = 0; // left out by dropBelowZone
	int outsideBoxTriangles = 0; // left out by clipToBox
	int floorTriangles = 0;
	int wallTriangles = 0;
	int rawSegments = 0;
	int lines = 0;
	int trimmedLines = 0; // dropped to stay under MaxLines
};

// Collidable zone triangles in map space: three vertices per triangle, plus the "up"
// component of each triangle's normal (1 = flat floor, 0 = vertical wall, -1 = ceiling).
struct ZoneMesh
{
	std::vector<MapPoint> verts;
	std::vector<float> up;

	int TriangleCount() const { return static_cast<int>(up.size()); }
};

bool LoadZoneMesh(const std::string& zoneShortName, const std::string& eqPath, ZoneMesh& mesh, std::string& error);

// One flag per triangle: 1 if it hangs below the zone (see MapOptions::dropBelowZone).
std::vector<uint8_t> FindGeometryBelowZone(const ZoneMesh& mesh, float gap, float maxShare);

bool BuildMapFromMesh(const ZoneMesh& mesh, const MapOptions& options, std::vector<MapLine>& outLines,
	MapBuildStats& stats, std::string& error, const std::atomic_bool* cancel = nullptr);

// LoadZoneMesh + BuildMapFromMesh
bool BuildZoneMap(const std::string& zoneShortName, const std::string& eqPath, const MapOptions& options,
	std::vector<MapLine>& outLines, MapBuildStats& stats, std::string& error,
	const std::atomic_bool* cancel = nullptr);

bool WriteMapFile(const std::string& path, const std::vector<MapLine>& lines, std::string& error);
