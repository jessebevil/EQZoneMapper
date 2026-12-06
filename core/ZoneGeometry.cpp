//
// ZoneGeometry.cpp
//
// Copyright (C) 2026 ChatWithThisName. Part of EQZoneMapper, licensed under the GNU GPL v3; see LICENSE.
// Adapted from EQEmu zone-utilities (GPL v2 or later) and MQ2Nav's mesh generator.
//
// Assembles a zone's triangles from what the format readers found: terrain tiles, the zone's own
// collidable faces, then every placed model.
//
// The zone files' world coordinates have x and y swapped relative to /loc, so a world point
// (x, y, z) is map point (-y, -x, z). Terrain tiles are laid out in /loc order already.
//

#include "ZoneGeometry.h"
#include "ZoneData.h"

namespace fs = std::filesystem;
using namespace zonedata;

namespace {

Vec3 WorldToMap(const Vec3& v) { return { -v.y, -v.x, v.z }; }

// Objects placed absurdly far away are leftovers in the zone files; skip them.
bool IsStrayPlacement(const Placement& p)
{
	return p.position.z < -30000 || p.position.x > 15000 || p.position.y > 15000 || p.position.z > 15000;
}

Mat4 PlacementMatrix(const Vec3& position, const Vec3& scale, const Vec3& rotation)
{
	Mat4 m = Translate(Mat4(), position);
	m = Scale(m, scale);
	m *= RotationFromEuler(rotation);
	return m;
}

void AddModel(const Model& model, const Mat4& transform, std::vector<Vec3>& out)
{
	for (const Model::Poly& poly : model.polys)
	{
		if (poly.flags & (POLY_NO_COLLIDE | POLY_INVISIBLE))
			continue;

		for (uint32_t v : poly.v)
			out.push_back(WorldToMap(transform.TransformPoint(model.verts[v])));
	}
}

void AddTerrain(const Zone& zone, std::vector<Vec3>& out)
{
	const uint32_t qpt = zone.quadsPerTile;
	const float upv = zone.unitsPerVertex;
	const uint32_t quadCount = qpt * qpt;

	// Two triangles per quad, corners in the order (x,y) (x+d,y) (x+d,y+d) (x,y+d).
	auto addQuad = [&](float x, float y, float d, float z1, float z2, float z3, float z4) {
		const Vec3 c[4] = { { -x, -y, z1 }, { -(x + d), -y, z2 }, { -(x + d), -(y + d), z3 }, { -x, -(y + d), z4 } };
		for (int i : { 0, 2, 1, 2, 0, 3 })
			out.push_back(c[i]);
	};

	for (const TerrainTile& tile : zone.tiles)
	{
		if (tile.flat)
		{
			const float z = tile.heights[0];
			addQuad(tile.x, tile.y, qpt * upv, z, z, z, z);
			continue;
		}

		int row = -1;
		for (uint32_t quad = 0; quad < quadCount; ++quad)
		{
			if (quad % qpt == 0)
				++row;

			if (tile.quadFlags[quad] & 0x01)
				continue; // hole

			const float x = tile.x + (row * upv);
			const float y = tile.y + (quad % qpt) * upv;

			addQuad(x, y, upv,
				tile.heights[quad + row],
				tile.heights[quad + row + qpt + 1],
				tile.heights[quad + row + qpt + 2],
				tile.heights[quad + row + 1]);
		}
	}
}

} // namespace

bool LoadZoneTriangles(const std::string& zoneShortName, const std::string& eqPath, std::vector<Vec3>& triangles,
	std::string& error)
{
	triangles.clear();

	const fs::path folder = fs::path(eqPath);
	Zone zone;

	const bool loaded = LoadEQG(folder, zoneShortName, zone)
		|| LoadEQGv4(folder, zoneShortName, (zone = {}))
		|| LoadS3D(folder, zoneShortName, (zone = {}));

	if (!loaded)
	{
		error = "could not load zone geometry (no matching .eqg/.s3d?)";
		return false;
	}

	AddTerrain(zone, triangles);

	for (const Vec3& v : zone.faces)
		triangles.push_back(WorldToMap(v));

	for (const Placement& p : zone.placements)
	{
		auto model = zone.models.find(p.model);
		if (model == zone.models.end() || IsStrayPlacement(p))
			continue;

		AddModel(*model->second, PlacementMatrix(p.position, p.scale, p.rotation), triangles);
	}

	for (const PlacementGroup& group : zone.groups)
	{
		Mat4 groupMatrix = Translate(Mat4(), group.tileOrigin);
		groupMatrix = Translate(groupMatrix, group.position);
		groupMatrix = Scale(groupMatrix, group.scale);
		groupMatrix *= RotationFromEuler(group.rotation);

		for (const Placement& p : group.placements)
		{
			auto model = zone.models.find(p.model);
			if (model == zone.models.end())
				continue;

			AddModel(*model->second, groupMatrix * PlacementMatrix(p.position, p.scale, p.rotation), triangles);
		}
	}

	return true;
}
