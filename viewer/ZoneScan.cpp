//
// ZoneScan.cpp
//

#include "ZoneScan.h"

#include "core/PfsArchive.h"

#include <algorithm>
#include <filesystem>

namespace fs = std::filesystem;

namespace {

std::string ToLower(std::string s)
{
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(tolower(c)); });
	return s;
}

// Lower-case names of the files inside a .s3d/.eqg; opening an archive reads only its directory.
bool ReadArchiveFileNames(const fs::path& path, std::vector<std::string>& names)
{
	PfsArchive archive;
	if (!archive.Open(path))
		return false;

	names = archive.FileNames();
	return true;
}

} // namespace

std::vector<std::string> ScanZoneArchives(const std::string& eqPath, const std::atomic_bool* cancel)
{
	std::vector<std::string> zones;
	std::vector<std::string> names;
	std::error_code ec;

	for (const auto& entry : fs::directory_iterator(eqPath, ec))
	{
		if (cancel && *cancel)
			break;

		if (!entry.is_regular_file(ec))
			continue;

		const std::string ext = ToLower(entry.path().extension().string());
		const std::string stem = ToLower(entry.path().stem().string());
		bool isZone = false;

		if (ext == ".s3d")
		{
			if (ReadArchiveFileNames(entry.path(), names))
			{
				bool hasZoneWld = std::find(names.begin(), names.end(), stem + ".wld") != names.end();
				bool hasObjects = std::find(names.begin(), names.end(), "objects.wld") != names.end();
				isZone = hasZoneWld && hasObjects;
			}
		}
		else if (ext == ".eqg")
		{
			fs::path looseZon = entry.path();
			looseZon.replace_extension(".zon");

			if (fs::exists(looseZon, ec))
			{
				isZone = true;
			}
			else if (ReadArchiveFileNames(entry.path(), names))
			{
				isZone = std::any_of(names.begin(), names.end(),
					[](const std::string& name) { return name.size() > 4 && name.compare(name.size() - 4, 4, ".zon") == 0; });
			}
		}

		if (isZone)
			zones.push_back(stem);
	}

	std::sort(zones.begin(), zones.end());
	zones.erase(std::unique(zones.begin(), zones.end()), zones.end());
	return zones;
}
