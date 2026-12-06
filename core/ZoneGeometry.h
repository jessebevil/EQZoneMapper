//
// ZoneGeometry.h
//
// Loads the triangles of a zone that can be collided with (floors, walls, placed objects) from
// the client's files: <zone>.eqg, or <zone>.s3d and <zone>_obj.s3d.
//

#pragma once

#include "Math.h"

#include <string>
#include <vector>

// Three points per triangle, in map space: x and y are the negated /loc x and y, z is height.
bool LoadZoneTriangles(const std::string& zoneShortName, const std::string& eqPath, std::vector<Vec3>& triangles,
	std::string& error);
