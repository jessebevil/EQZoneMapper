//
// ZoneData.h
//
// What the format readers pull out of a zone's files, before it is assembled into triangles
// (ZoneGeometry.cpp). Positions are in the zone files' own world coordinates.
//
// Only what map generation needs is read: geometry that can be collided with, and where models
// are placed. Textures, lighting, water and regions are skipped.
//

#pragma once

#include "Math.h"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace zonedata {

// Polygon flags shared by .s3d and .eqg models.
constexpr uint32_t POLY_NO_COLLIDE = 0x01;
constexpr uint32_t POLY_INVISIBLE = 0x10;

struct Model
{
	struct Poly
	{
		uint32_t v[3];
		uint32_t flags;
	};

	std::vector<Vec3> verts;
	std::vector<Poly> polys;
};

struct Placement
{
	std::string model;
	Vec3 position;
	Vec3 rotation; // radians
	Vec3 scale{ 1.f, 1.f, 1.f };
};

// Placements positioned relative to a group transform (newer .eqg zones).
struct PlacementGroup
{
	Vec3 tileOrigin;
	Vec3 position;
	Vec3 rotation; // radians
	Vec3 scale{ 1.f, 1.f, 1.f };
	std::vector<Placement> placements;
};

// One square of height-map terrain (newer .eqg zones).
struct TerrainTile
{
	float x = 0.f, y = 0.f;
	bool flat = false;
	std::vector<float> heights;     // (quads + 1)^2
	std::vector<uint8_t> quadFlags; // quads^2; bit 0 = hole
};

struct Zone
{
	// Collidable triangles, three points each.
	std::vector<Vec3> faces;

	uint32_t quadsPerTile = 0;
	float unitsPerVertex = 0.f;
	std::vector<TerrainTile> tiles;

	std::map<std::string, std::shared_ptr<Model>> models; // by name
	std::vector<Placement> placements;
	std::vector<PlacementGroup> groups;
};

// Each returns false if the zone isn't stored in that format (or its files are damaged).
// `folder` is the EverQuest folder and `zone` the zone's short name.
bool LoadS3D(const std::filesystem::path& folder, const std::string& zone, Zone& out);
bool LoadEQG(const std::filesystem::path& folder, const std::string& zone, Zone& out);   // .zon "EQGZ"
bool LoadEQGv4(const std::filesystem::path& folder, const std::string& zone, Zone& out); // .zon "EQTZP" + terrain

// Small helpers shared by the readers.
class Reader
{
public:
	Reader(const char* data, size_t size, size_t pos = 0) : m_data(data), m_size(size), m_pos(pos) {}
	explicit Reader(const std::vector<char>& buffer) : Reader(buffer.data(), buffer.size()) {}

	size_t Pos() const { return m_pos; }
	void Seek(size_t pos) { m_pos = pos; }
	bool Skip(size_t bytes)
	{
		if (bytes > m_size - m_pos)
			return Fail();
		m_pos += bytes;
		return true;
	}

	bool Ok() const { return m_ok; }

	template <typename T>
	T Read()
	{
		T value{};
		if (sizeof(T) > m_size - m_pos)
		{
			Fail();
			return value;
		}

		memcpy(&value, m_data + m_pos, sizeof(T));
		m_pos += sizeof(T);
		return value;
	}

	// Null-terminated string.
	std::string ReadString()
	{
		const size_t start = m_pos;
		while (m_pos < m_size && m_data[m_pos] != 0)
			++m_pos;

		if (m_pos >= m_size)
		{
			Fail();
			return {};
		}

		return std::string(m_data + start, m_data + m_pos++);
	}

	// Null-terminated string at an absolute offset, without moving.
	std::string StringAt(size_t offset) const
	{
		if (offset >= m_size)
			return {};

		size_t end = offset;
		while (end < m_size && m_data[end] != 0)
			++end;
		return std::string(m_data + offset, m_data + end);
	}

private:
	bool Fail()
	{
		m_ok = false;
		m_pos = m_size;
		return false;
	}

	const char* m_data;
	size_t m_size;
	size_t m_pos;
	bool m_ok = true;
};

std::string ToLower(std::string s);

} // namespace zonedata
