//
// ZoneScan.h
//
// Finds zones by looking at the archives in the EverQuest folder, for zones that no zone list
// knows about. Only each archive's file-name table is read, so scanning thousands is quick.
//

#pragma once

#include <atomic>
#include <string>
#include <vector>

// Short names (lower case) of zones whose geometry archives are in the folder:
//  - <zone>.s3d containing <zone>.wld and objects.wld
//  - <zone>.eqg containing a .zon file, or with a loose <zone>.zon beside it
std::vector<std::string> ScanZoneArchives(const std::string& eqPath, const std::atomic_bool* cancel = nullptr);
