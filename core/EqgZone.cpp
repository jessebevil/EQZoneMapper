//
// EqgZone.cpp
//
// Copyright (C) 2026 ChatWithThisName. Part of EQZoneMapper, licensed under the GNU GPL v3; see LICENSE.
// Adapted from EQEmu zone-utilities (GPL v2 or later) and MQ2Nav's mesh generator.
//
// Newer zones, stored in <zone>.eqg. There are two layouts:
//
//   "EQGZ"   a binary .zon listing models (.mod/.ter) and where they're placed. Terrain is one or
//            more .ter models already in world space.
//   "EQTZP"  a text .zon naming a <name>.dat that holds a height-map terrain split into tiles,
//            with objects placed on each tile, either singly or in groups from .tog files.
//            invw.dat adds invisible walls.
//
// The .zon is normally inside the archive, but can also sit next to it as <zone>.zon.
//

#include "ZoneData.h"
#include "PfsArchive.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <share.h>

namespace fs = std::filesystem;

namespace zonedata {

std::string ToLower(std::string s)
{
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(tolower(c)); });
	return s;
}

namespace {

bool ReadLooseFile(const fs::path& path, std::vector<char>& out)
{
	out.clear();

	std::error_code ec;
	const auto size = fs::file_size(path, ec);
	if (ec || size == 0 || size > (64u << 20))
		return false;

	FILE* f = _wfsopen(path.c_str(), L"rb", _SH_DENYNO);
	if (!f)
		return false;

	out.resize(static_cast<size_t>(size));
	const bool ok = fread(out.data(), 1, out.size(), f) == out.size();
	fclose(f);
	return ok;
}

bool StartsWith(const std::vector<char>& buffer, const char* magic)
{
	const size_t n = strlen(magic);
	return buffer.size() >= n && memcmp(buffer.data(), magic, n) == 0;
}

// Whitespace-separated tokens, for the text formats.
std::vector<std::string> Tokenize(const std::vector<char>& buffer)
{
	std::vector<std::string> tokens;
	std::string current;
	for (char c : buffer)
	{
		if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f')
		{
			if (!current.empty())
				tokens.push_back(std::move(current));
			current.clear();
		}
		else
		{
			current.push_back(c);
		}
	}

	if (!current.empty())
		tokens.push_back(std::move(current));
	return tokens;
}

float ToFloat(const std::string& s) { return strtof(s.c_str(), nullptr); }
int32_t ToInt(const std::string& s) { return static_cast<int32_t>(strtol(s.c_str(), nullptr, 10)); }

// A .mod/.ter model: header, string table, materials (skipped), vertices, triangles.
std::shared_ptr<Model> LoadModel(PfsArchive& archive, const std::string& fileName)
{
	std::vector<char> buffer;
	if (!archive.Get(fileName, buffer))
		return nullptr;

	Reader r(buffer);
	char magic[4];
	for (char& c : magic)
		c = r.Read<char>();
	const uint32_t version = r.Read<uint32_t>();
	const uint32_t stringsLength = r.Read<uint32_t>();
	const uint32_t materialCount = r.Read<uint32_t>();
	const uint32_t vertCount = r.Read<uint32_t>();
	const uint32_t triCount = r.Read<uint32_t>();

	if (!r.Ok() || memcmp(magic, "EQG", 3) != 0 || (magic[3] != 'M' && magic[3] != 'T'))
		return nullptr;

	if (magic[3] == 'M')
		r.Skip(4); // bone count

	r.Skip(stringsLength);

	for (uint32_t i = 0; i < materialCount && r.Ok(); ++i)
	{
		r.Skip(12); // index, name, shader
		const uint32_t propertyCount = r.Read<uint32_t>();
		r.Skip(static_cast<size_t>(propertyCount) * 12);
	}

	if (!r.Ok())
		return nullptr;

	const size_t vertexSize = version < 3 ? 32 : 44; // position first, then normal/color/uv
	auto model = std::make_shared<Model>();
	model->verts.resize(vertCount);
	for (Vec3& v : model->verts)
	{
		const size_t start = r.Pos();
		v.x = r.Read<float>();
		v.y = r.Read<float>();
		v.z = r.Read<float>();
		r.Seek(start);
		if (!r.Skip(vertexSize))
			return nullptr;
	}

	model->polys.resize(triCount);
	for (Model::Poly& p : model->polys)
	{
		p.v[0] = r.Read<uint32_t>();
		p.v[1] = r.Read<uint32_t>();
		p.v[2] = r.Read<uint32_t>();
		r.Skip(4); // material
		p.flags = r.Read<uint32_t>();
	}

	if (!r.Ok())
		return nullptr;

	for (const Model::Poly& p : model->polys)
	{
		if (p.v[0] >= vertCount || p.v[1] >= vertCount || p.v[2] >= vertCount)
			return nullptr;
	}

	return model;
}

// The zone's .zon file: the first (EQGZ) or only (EQTZP) one in the archive, else <zone>.zon.
enum class ZonKind { None, V1, V4 };

ZonKind FindZon(PfsArchive& archive, const fs::path& looseZon, std::vector<char>& zon)
{
	std::vector<std::string> names = archive.FileNamesWithExtension(".zon");
	std::sort(names.begin(), names.end());

	if (names.empty())
	{
		if (!ReadLooseFile(looseZon, zon))
			return ZonKind::None;
		return StartsWith(zon, "EQTZP") ? ZonKind::V4 : ZonKind::V1;
	}

	// An archive with a v4 .zon is a v4 zone, whatever else it holds; otherwise the last .zon
	// read is the one used.
	ZonKind kind = ZonKind::None;
	std::vector<char> buffer;
	for (const std::string& name : names)
	{
		if (!archive.Get(name, buffer))
			continue;

		if (StartsWith(buffer, "EQTZP"))
		{
			zon = std::move(buffer);
			return ZonKind::V4;
		}

		zon = buffer;
		kind = ZonKind::V1;
	}

	return kind;
}

// Height of the terrain at (x, y) within one quad, from its four corners.
float HeightWithinQuad(Vec3 p1, Vec3 p2, Vec3 p3, Vec3 p4, float x, float y)
{
	Vec3 a, b, c;

	float fAB = (y - p1.y) * (p2.x - p1.x) - (x - p1.x) * (p2.y - p1.y);
	float fBC = (y - p2.y) * (p3.x - p2.x) - (x - p2.x) * (p3.y - p2.y);
	float fCA = (y - p3.y) * (p1.x - p3.x) - (x - p3.x) * (p1.y - p3.y);
	if ((fAB * fBC >= 0) && (fBC * fCA >= 0))
	{
		a = p1;
		b = p2;
		c = p3;
	}

	fAB = (y - p1.y) * (p3.x - p1.x) - (x - p1.x) * (p3.y - p1.y);
	fBC = (y - p3.y) * (p4.x - p3.x) - (x - p3.x) * (p4.y - p3.y);
	fCA = (y - p4.y) * (p1.x - p4.x) - (x - p4.x) * (p1.y - p4.y);
	if ((fAB * fBC >= 0) && (fBC * fCA >= 0))
	{
		a = p1;
		b = p3;
		c = p4;
	}

	Vec3 n;
	n.x = (b.y - a.y) * (c.z - a.z) - (b.z - a.z) * (c.y - a.y);
	n.y = (b.z - a.z) * (c.x - a.x) - (b.x - a.x) * (c.z - a.z);
	n.z = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);

	const float len = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
	n.x /= len;
	n.y /= len;
	n.z /= len;

	return (((n.x) * (x - a.x) + (n.y) * (y - a.y)) / -n.z) + a.z;
}

struct TerrainOptions
{
	std::string name;
	int32_t minLng = 0, minLat = 0;
	float unitsPerVert = 0.f;
	uint32_t quadsPerTile = 0;
};

bool ParseV4Zon(const std::vector<char>& zon, TerrainOptions& opts)
{
	const std::vector<std::string> tokens = Tokenize(zon);
	if (tokens.empty() || tokens[0] != "EQTZP")
		return false;

	for (size_t i = 1; i + 1 < tokens.size(); ++i)
	{
		const std::string& token = tokens[i];
		if (token == "*NAME")
			opts.name = tokens[++i];
		else if (token == "*MINLNG")
			opts.minLng = ToInt(tokens[++i]);
		else if (token == "*MINLAT")
			opts.minLat = ToInt(tokens[++i]);
		else if (token == "*UNITSPERVERT")
			opts.unitsPerVert = ToFloat(tokens[++i]);
		else if (token == "*QUADSPERTILE")
			opts.quadsPerTile = static_cast<uint32_t>(ToInt(tokens[++i]));
	}

	return opts.quadsPerTile > 0 && opts.quadsPerTile <= 1024;
}

class V4Loader
{
public:
	V4Loader(PfsArchive& archive, const TerrainOptions& opts, Zone& out)
		: m_archive(archive), m_opts(opts), m_out(out) {}

	bool ParseZoneDat()
	{
		std::vector<char> buffer;
		if (!m_archive.Get(m_opts.name + ".dat", buffer))
			return false;

		Reader r(buffer);
		const uint32_t datFlags = r.Read<uint32_t>();
		r.Skip(8);
		r.ReadString(); // base texture
		const uint32_t tileCount = r.Read<uint32_t>();

		const uint32_t qpt = m_opts.quadsPerTile;
		const float upv = m_opts.unitsPerVert;
		const uint32_t vertCount = (qpt + 1) * (qpt + 1);
		const uint32_t quadCount = qpt * qpt;

		const float zoneMinX = static_cast<float>(m_opts.minLat) * static_cast<float>(qpt) * upv;
		const float zoneMinY = static_cast<float>(m_opts.minLng) * static_cast<float>(qpt) * upv;

		m_out.quadsPerTile = qpt;
		m_out.unitsPerVertex = upv;

		for (uint32_t t = 0; t < tileCount && r.Ok(); ++t)
		{
			const int32_t tileLng = r.Read<int32_t>();
			const int32_t tileLat = r.Read<int32_t>();
			r.Skip(4);

			const float tileStartY = zoneMinY + static_cast<float>(tileLng - 100000 - m_opts.minLng) * upv * static_cast<float>(qpt);
			const float tileStartX = zoneMinX + static_cast<float>(tileLat - 100000 - m_opts.minLat) * upv * static_cast<float>(qpt);

			TerrainTile tile;
			tile.x = tileStartX;
			tile.y = tileStartY;
			tile.heights.resize(vertCount);
			tile.quadFlags.resize(quadCount);

			bool flat = true;
			for (uint32_t j = 0; j < vertCount; ++j)
			{
				tile.heights[j] = r.Read<float>();
				if (j > 0 && tile.heights[j] != tile.heights[0])
					flat = false;
			}

			r.Skip(static_cast<size_t>(vertCount) * 8); // two colors per vertex

			for (uint32_t j = 0; j < quadCount; ++j)
			{
				tile.quadFlags[j] = r.Read<uint8_t>();
				if (tile.quadFlags[j] & 0x01)
					flat = false;
			}
			tile.flat = flat;

			r.Skip(4); // base water level
			const int32_t unknown = r.Read<int32_t>();
			if (unknown > 0)
			{
				if (r.Read<int8_t>() > 0)
					r.Skip(16);
				r.Skip(4);
			}

			const uint32_t layerCount = r.Read<uint32_t>();
			if (layerCount > 0)
			{
				r.ReadString(); // base material
				for (uint32_t layer = 1; layer < layerCount && r.Ok(); ++layer)
				{
					r.ReadString(); // material
					const uint32_t maskSize = r.Read<uint32_t>();
					r.Skip(static_cast<size_t>(maskSize) * maskSize);
				}
			}

			const uint32_t singleCount = r.Read<uint32_t>();
			for (uint32_t j = 0; j < singleCount && r.Ok(); ++j)
			{
				const std::string model = ToLower(r.ReadString());
				r.ReadString();
				r.Skip(8); // longitude, latitude
				const Vec3 pos = ReadVec3(r);
				const Vec3 rot = ReadVec3(r);
				const Vec3 scale = ReadVec3(r);
				r.Skip(1);
				if (datFlags & 2)
					r.Skip(4);

				if (!r.Ok())
					break;

				LoadModelOnce(model);

				PlacementGroup group;
				group.position = pos;
				group.tileOrigin = { tileStartY, tileStartX, TerrainHeight(tile, pos.x, pos.y) };
				group.placements.push_back({ model, {}, RadiansOf(rot), scale });
				m_out.groups.push_back(std::move(group));
			}

			const uint32_t areaCount = r.Read<uint32_t>();
			for (uint32_t j = 0; j < areaCount && r.Ok(); ++j)
			{
				r.ReadString();
				r.Skip(4);
				r.ReadString();
				r.Skip(8 + 12 * 4); // longitude, latitude, position, rotation, scale, size
			}

			const uint32_t lightCount = r.Read<uint32_t>();
			for (uint32_t j = 0; j < lightCount && r.Ok(); ++j)
			{
				r.ReadString();
				r.ReadString();
				r.Skip(1 + 8 + 10 * 4); // flag, longitude, latitude, position, rotation, scale, radius
			}

			const uint32_t togCount = r.Read<uint32_t>();
			for (uint32_t j = 0; j < togCount && r.Ok(); ++j)
			{
				const std::string togName = r.ReadString();
				r.Skip(8); // longitude, latitude
				const Vec3 pos = ReadVec3(r);
				const Vec3 rot = ReadVec3(r);
				const Vec3 scale = ReadVec3(r);
				const float zAdjust = r.Read<float>();

				if (r.Ok())
					AddTog(togName, { pos.x, pos.y, pos.z + (scale.z * zAdjust) }, rot, scale, { tileStartY, tileStartX, 0.f });
			}

			if (r.Ok())
				m_out.tiles.push_back(std::move(tile));
		}

		return r.Ok();
	}

	void ParseInvisibleWalls()
	{
		std::vector<char> buffer;
		if (!m_archive.Get("invw.dat", buffer))
			return;

		Reader r(buffer);
		const uint32_t count = r.Read<uint32_t>();
		for (uint32_t i = 0; i < count && r.Ok(); ++i)
		{
			r.ReadString(); // name
			r.Skip(4);      // flags
			const uint32_t vertCount = r.Read<uint32_t>();

			std::vector<Vec3> verts;
			for (uint32_t j = 0; j < vertCount && r.Ok(); ++j)
				verts.push_back(ReadVec3(r));

			if (!r.Ok())
				break;

			// Each segment becomes a two-sided quad reaching 1000 units up.
			for (size_t j = 0; j + 1 < verts.size(); ++j)
			{
				const Vec3 v1 = verts[j], v2 = verts[j + 1];
				const Vec3 v3{ v1.x, v1.y, v1.z + 1000.0f };
				const Vec3 v4{ v2.x, v2.y, v2.z + 1000.0f };

				for (const Vec3& v : { v2, v1, v3, v3, v4, v2, v3, v1, v2, v2, v4, v3 })
					m_out.faces.push_back(v);
			}
		}
	}

private:
	static Vec3 ReadVec3(Reader& r)
	{
		const float x = r.Read<float>(), y = r.Read<float>(), z = r.Read<float>();
		return { x, y, z };
	}

	static Vec3 RadiansOf(const Vec3& degrees) { return { Radians(degrees.x), Radians(degrees.y), Radians(degrees.z) }; }

	void LoadModelOnce(const std::string& name)
	{
		if (m_out.models.count(name))
			return;

		std::shared_ptr<Model> model = LoadModel(m_archive, name + ".mod");
		if (!model)
			model = LoadModel(m_archive, name);
		if (!model)
			model = std::make_shared<Model>();

		m_out.models.emplace(name, model);
	}

	// Ground height under a point placed on `tile`, relative to the tile's corner.
	float TerrainHeight(const TerrainTile& tile, float x, float y) const
	{
		const uint32_t qpt = m_opts.quadsPerTile;
		const float upv = m_opts.unitsPerVert;
		const float tileSize = upv * static_cast<float>(qpt);

		auto wrap = [&](float v) {
			if (v < 0)
				return v + static_cast<float>(-static_cast<int>(v / tileSize) + 1) * tileSize;
			return std::fmod(v, tileSize);
		};

		const float adjustedX = wrap(x);
		const float adjustedY = wrap(y);

		const int row = static_cast<int>(adjustedY / upv);
		const int column = static_cast<int>(adjustedX / upv);
		const int quad = static_cast<int>(row * qpt + column);

		const int64_t first = static_cast<int64_t>(quad) + row;
		if (first < 0 || first + qpt + 2 >= static_cast<int64_t>(tile.heights.size()))
			return 0.f;

		const size_t i1 = static_cast<size_t>(first);
		const float z1 = tile.heights[i1];
		const float z2 = tile.heights[i1 + qpt + 1];
		const float z3 = tile.heights[i1 + qpt + 2];
		const float z4 = tile.heights[i1 + 1];

		const Vec3 p1(row * upv, (quad % qpt) * upv, z1);
		const Vec3 p2(p1.x + upv, p1.y, z2);
		const Vec3 p3(p1.x + upv, p1.y + upv, z3);
		const Vec3 p4(p1.x, p1.y + upv, z4);

		return HeightWithinQuad(p1, p2, p3, p4, adjustedY, adjustedX);
	}

	// A .tog file: a group of objects, as "*BEGIN_OBJECT *NAME x *POSITION x y z ... *END_OBJECT".
	void AddTog(const std::string& name, const Vec3& pos, const Vec3& rot, const Vec3& scale, const Vec3& tileOrigin)
	{
		std::vector<char> buffer;
		if (!m_archive.Get(name + ".tog", buffer))
			return;

		// Objects are shared until the end, as a property that follows *END_OBJECT still
		// changes the object just added.
		std::vector<std::shared_ptr<Placement>> placements;
		std::shared_ptr<Placement> current;

		const std::vector<std::string> tokens = Tokenize(buffer);
		for (size_t k = 0; k < tokens.size(); ++k)
		{
			const std::string& token = tokens[k];
			if (token == "*BEGIN_OBJECT")
			{
				current = std::make_shared<Placement>();
			}
			else if (!current)
			{
				continue;
			}
			else if (token == "*NAME" && k + 1 < tokens.size())
			{
				current->model = ToLower(tokens[++k]);
				LoadModelOnce(current->model);
			}
			else if (token == "*POSITION" && k + 3 < tokens.size())
			{
				current->position = { ToFloat(tokens[k + 1]), ToFloat(tokens[k + 2]), ToFloat(tokens[k + 3]) };
				k += 3;
			}
			else if (token == "*ROTATION" && k + 3 < tokens.size())
			{
				current->rotation = RadiansOf({ ToFloat(tokens[k + 1]), ToFloat(tokens[k + 2]), ToFloat(tokens[k + 3]) });
				k += 3;
			}
			else if (token == "*SCALE" && k + 1 < tokens.size())
			{
				current->scale = Vec3(ToFloat(tokens[++k]));
			}
			else if (token == "*END_OBJECT")
			{
				placements.push_back(current);
			}
		}

		PlacementGroup group;
		group.tileOrigin = tileOrigin;
		group.position = pos;
		group.rotation = RadiansOf(rot);
		group.scale = scale;
		for (const auto& p : placements)
			group.placements.push_back(*p);

		m_out.groups.push_back(std::move(group));
	}

	PfsArchive& m_archive;
	const TerrainOptions& m_opts;
	Zone& m_out;
};

} // namespace

bool LoadEQG(const fs::path& folder, const std::string& zone, Zone& out)
{
	PfsArchive archive;
	if (!archive.Open(folder / (zone + ".eqg")))
		return false;

	std::vector<char> zon;
	if (FindZon(archive, folder / (zone + ".zon"), zon) != ZonKind::V1)
		return false;

	// header: "EQGZ", version, string table length, model/object/region/light counts
	Reader r(zon);
	char magic[4];
	for (char& c : magic)
		c = r.Read<char>();
	const uint32_t version = r.Read<uint32_t>();
	const uint32_t stringsLength = r.Read<uint32_t>();
	const uint32_t modelCount = r.Read<uint32_t>();
	const uint32_t objectCount = r.Read<uint32_t>();
	const uint32_t regionCount = r.Read<uint32_t>();
	const uint32_t lightCount = r.Read<uint32_t>();

	if (!r.Ok() || memcmp(magic, "EQGZ", 4) != 0)
		return false;

	const size_t strings = r.Pos();
	r.Skip(stringsLength);

	std::vector<std::string> modelNames;
	std::vector<std::shared_ptr<Model>> models;
	for (uint32_t i = 0; i < modelCount && r.Ok(); ++i)
	{
		std::string name = r.StringAt(strings + r.Read<uint32_t>());
		std::replace(name.begin(), name.end(), ')', '_');

		std::shared_ptr<Model> model = LoadModel(archive, name);
		models.push_back(model ? model : std::make_shared<Model>());
		modelNames.push_back(std::move(name));
	}

	struct Object
	{
		std::string name, model;
		Vec3 position, rotationDegrees;
		float scale;
	};
	std::vector<Object> objects;

	constexpr float RAD_TO_DEG = 180.0f / 3.14159f;
	for (uint32_t i = 0; i < objectCount && r.Ok(); ++i)
	{
		const int32_t id = r.Read<int32_t>();
		const uint32_t nameOffset = r.Read<uint32_t>();
		const float x = r.Read<float>(), y = r.Read<float>(), z = r.Read<float>();
		const float rx = r.Read<float>(), ry = r.Read<float>(), rz = r.Read<float>();
		const float scale = r.Read<float>();

		if (version > 1)
			r.Skip(static_cast<size_t>(r.Read<uint32_t>()) * 4);

		Object o;
		o.name = r.StringAt(strings + nameOffset);
		if (id >= 0 && id < static_cast<int32_t>(modelNames.size()))
			o.model = modelNames[id];
		o.position = { x, y, z };
		o.rotationDegrees = { rz * RAD_TO_DEG, ry * RAD_TO_DEG, rx * RAD_TO_DEG };
		o.scale = scale;
		objects.push_back(std::move(o));
	}

	// Regions and lights aren't used, but must be present for the file to be valid.
	r.Skip(static_cast<size_t>(regionCount) * 40);
	r.Skip(static_cast<size_t>(lightCount) * 32);
	if (!r.Ok())
		return false;

	for (const Object& o : objects)
	{
		auto it = std::find(modelNames.begin(), modelNames.end(), o.model);
		if (it == modelNames.end())
			continue;
		const std::shared_ptr<Model>& model = models[it - modelNames.begin()];

		const bool terrain = o.name.compare(0, 3, "TER") == 0
			|| (o.model.size() >= 4 && o.model.compare(o.model.size() - 4, 4, ".ter") == 0);

		if (terrain)
		{
			// Terrain is already in world space.
			for (const Model::Poly& poly : model->polys)
			{
				if (poly.flags & POLY_NO_COLLIDE)
					continue;

				for (uint32_t v : poly.v)
					out.faces.push_back(model->verts[v]);
			}
			continue;
		}

		if (o.model == "OBJ_BlockerA.MOD")
			continue; // blocks movement only; not part of the scenery

		out.models.emplace(o.model, model);
		out.placements.push_back({ o.model, o.position,
			{ o.rotationDegrees.x * 3.14159f / 180.0f, o.rotationDegrees.y * 3.14159f / 180.0f, o.rotationDegrees.z * 3.14159f / 180.0f },
			Vec3(o.scale) });
	}

	return true;
}

bool LoadEQGv4(const fs::path& folder, const std::string& zone, Zone& out)
{
	PfsArchive archive;
	if (!archive.Open(folder / (zone + ".eqg")))
		return false;

	std::vector<char> zon;
	TerrainOptions opts;
	if (FindZon(archive, folder / (zone + ".zon"), zon) != ZonKind::V4 || !ParseV4Zon(zon, opts))
		return false;

	V4Loader loader(archive, opts, out);
	if (!loader.ParseZoneDat())
		return false;

	loader.ParseInvisibleWalls();
	return true;
}

} // namespace zonedata
