//
// MapFile.h
//
// Reads EQ map files (stock, custom or generated): "L" lines and "P" labeled points.
//

#pragma once

#include "core/MapBuilder.h"

#include <array>
#include <string>
#include <vector>

constexpr int MAP_LAYER_COUNT = 4; // zone.txt, zone_1.txt, zone_2.txt, zone_3.txt

struct MapLabel
{
	MapPoint pos;
	uint8_t red = 0;
	uint8_t green = 0;
	uint8_t blue = 0;
	std::string text;
};

struct MapLayer
{
	bool exists = false;
	std::vector<MapLine> lines;
	std::vector<MapLabel> labels;
};

struct MapFileData
{
	std::array<MapLayer, MAP_LAYER_COUNT> layers;
	int filesRead = 0;

	size_t LineCount() const;
	size_t LabelCount() const;
};

// Reads <folder>\<zone>.txt plus the _1/_2/_3 layer files when present. Returns false if none exist.
bool ReadMapFiles(const std::string& folder, const std::string& zone, MapFileData& out);

// Zone names that have a base map file (<zone>.txt) in the folder, lower case.
std::vector<std::string> ListMapFiles(const std::string& folder);
