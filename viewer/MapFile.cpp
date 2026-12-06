//
// MapFile.cpp
//

#include "MapFile.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace {

// Splits "a, b, c" into trimmed fields.
std::vector<std::string> SplitFields(const std::string& text)
{
	std::vector<std::string> fields;
	std::stringstream ss(text);
	std::string field;

	while (std::getline(ss, field, ','))
	{
		size_t first = field.find_first_not_of(" \t\r");
		size_t last = field.find_last_not_of(" \t\r");
		fields.push_back(first == std::string::npos ? std::string() : field.substr(first, last - first + 1));
	}

	return fields;
}

uint8_t ToByte(const std::string& s)
{
	return static_cast<uint8_t>(std::clamp(std::atoi(s.c_str()), 0, 255));
}

void ReadOneFile(const fs::path& path, MapLayer& out)
{
	std::ifstream file(path);
	std::string line;

	while (std::getline(file, line))
	{
		if (line.size() < 2 || line[1] != ' ')
			continue;

		std::vector<std::string> f = SplitFields(line.substr(2));

		if (line[0] == 'L' && f.size() >= 9)
		{
			MapLine l;
			l.a = { std::strtof(f[0].c_str(), nullptr), std::strtof(f[1].c_str(), nullptr), std::strtof(f[2].c_str(), nullptr) };
			l.b = { std::strtof(f[3].c_str(), nullptr), std::strtof(f[4].c_str(), nullptr), std::strtof(f[5].c_str(), nullptr) };
			l.red = ToByte(f[6]);
			l.green = ToByte(f[7]);
			l.blue = ToByte(f[8]);
			out.lines.push_back(l);
		}
		else if (line[0] == 'P' && f.size() >= 8)
		{
			MapLabel p;
			p.pos = { std::strtof(f[0].c_str(), nullptr), std::strtof(f[1].c_str(), nullptr), std::strtof(f[2].c_str(), nullptr) };
			p.red = ToByte(f[3]);
			p.green = ToByte(f[4]);
			p.blue = ToByte(f[5]);

			// The label itself may contain commas.
			p.text = f[7];
			for (size_t i = 8; i < f.size(); ++i)
				p.text += "," + f[i];
			std::replace(p.text.begin(), p.text.end(), '_', ' ');

			out.labels.push_back(std::move(p));
		}
	}
}

} // namespace

size_t MapFileData::LineCount() const
{
	size_t count = 0;
	for (const MapLayer& layer : layers)
		count += layer.lines.size();
	return count;
}

size_t MapFileData::LabelCount() const
{
	size_t count = 0;
	for (const MapLayer& layer : layers)
		count += layer.labels.size();
	return count;
}

bool ReadMapFiles(const std::string& folder, const std::string& zone, MapFileData& out)
{
	out = {};
	std::error_code ec;

	for (int layer = 0; layer < MAP_LAYER_COUNT; ++layer)
	{
		fs::path path = fs::path(folder) / (layer == 0 ? zone + ".txt" : zone + "_" + std::to_string(layer) + ".txt");
		if (!fs::is_regular_file(path, ec))
			continue;

		ReadOneFile(path, out.layers[layer]);
		out.layers[layer].exists = true;
		++out.filesRead;
	}

	return out.filesRead > 0;
}

std::vector<std::string> ListMapFiles(const std::string& folder)
{
	std::vector<std::string> zones;
	std::error_code ec;

	for (const auto& entry : fs::directory_iterator(folder, ec))
	{
		if (!entry.is_regular_file(ec))
			continue;

		std::string ext = entry.path().extension().string();
		std::string stem = entry.path().stem().string();
		std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(tolower(c)); });
		std::transform(stem.begin(), stem.end(), stem.begin(), [](unsigned char c) { return static_cast<char>(tolower(c)); });
		if (ext != ".txt")
			continue;

		// zone_1.txt etc. are layers of zone.txt; zone_1.txt alone still counts as zone.
		if (stem.size() > 2 && stem[stem.size() - 2] == '_' && stem.back() >= '1' && stem.back() <= '3')
			stem.resize(stem.size() - 2);

		zones.push_back(stem);
	}

	std::sort(zones.begin(), zones.end());
	zones.erase(std::unique(zones.begin(), zones.end()), zones.end());
	return zones;
}
