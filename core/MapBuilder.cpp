//
// MapBuilder.cpp
//
// Line extraction works in two passes over the zone's collidable triangles:
//
//  1. Floor outlines: every edge of a floor triangle that isn't shared with another floor
//     triangle. These trace where floors meet walls, ledges and cliff edges, at their true Z.
//  2. Wall slices: wall triangles cut with horizontal planes every SliceStep units. This
//     catches walls that aren't welded to their floor and gives tall walls several outlines,
//     which height-filtering map viewers (MQNearby) can show per floor.
//
// The resulting segments are chained into polylines and simplified to keep the files small.
//

#include "MapBuilder.h"
#include "ZoneGeometry.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace fs = std::filesystem;

namespace {

// Endpoints are snapped to this grid so shared vertices and duplicate segments line up.
constexpr float WELD_GRID = 0.01f;

// Number of distinct elevation colors.
constexpr int COLOR_BANDS = 10;

struct GridKey
{
	int32_t x, y, z;

	bool operator==(const GridKey&) const = default;
};

struct GridKeyHash
{
	size_t operator()(const GridKey& k) const noexcept
	{
		uint64_t h = (static_cast<uint64_t>(static_cast<uint32_t>(k.x)) * 73856093ull)
			^ (static_cast<uint64_t>(static_cast<uint32_t>(k.y)) * 19349663ull)
			^ (static_cast<uint64_t>(static_cast<uint32_t>(k.z)) * 83492791ull);
		return static_cast<size_t>(h ^ (h >> 32));
	}
};

class PointWelder
{
public:
	uint32_t Add(const MapPoint& p)
	{
		GridKey key{
			static_cast<int32_t>(std::lround(p.x / WELD_GRID)),
			static_cast<int32_t>(std::lround(p.y / WELD_GRID)),
			static_cast<int32_t>(std::lround(p.z / WELD_GRID)),
		};

		auto [iter, inserted] = m_lookup.try_emplace(key, static_cast<uint32_t>(m_points.size()));
		if (inserted)
		{
			m_points.push_back(MapPoint{ key.x * WELD_GRID, key.y * WELD_GRID, key.z * WELD_GRID });
		}

		return iter->second;
	}

	const MapPoint& operator[](uint32_t index) const { return m_points[index]; }
	uint32_t size() const { return static_cast<uint32_t>(m_points.size()); }

private:
	std::vector<MapPoint> m_points;
	std::unordered_map<GridKey, uint32_t, GridKeyHash> m_lookup;
};

inline uint64_t EdgeKey(uint32_t a, uint32_t b)
{
	if (a > b)
		std::swap(a, b);
	return (static_cast<uint64_t>(a) << 32) | b;
}

inline bool IsCancelled(const std::atomic_bool* cancel)
{
	return cancel && cancel->load(std::memory_order_relaxed);
}

inline bool IsFinite(const MapPoint& p)
{
	return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}

inline float Distance(const MapPoint& a, const MapPoint& b)
{
	float dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z;
	return std::sqrt(dx * dx + dy * dy + dz * dz);
}

float DistanceToSegment(const MapPoint& p, const MapPoint& a, const MapPoint& b)
{
	float abx = b.x - a.x, aby = b.y - a.y, abz = b.z - a.z;
	float len2 = abx * abx + aby * aby + abz * abz;
	if (len2 < 1e-12f)
		return Distance(p, a);

	float t = ((p.x - a.x) * abx + (p.y - a.y) * aby + (p.z - a.z) * abz) / len2;
	t = std::clamp(t, 0.f, 1.f);

	return Distance(p, MapPoint{ a.x + abx * t, a.y + aby * t, a.z + abz * t });
}

// Cuts a triangle with the planes z = k * step. A vertex exactly on a plane counts as above
// it, so an edge lying on a plane is emitted once, by the triangle that hangs below it.
bool TriangleOverlapsBox(const MapPoint (&p)[3], const MapPoint& lo, const MapPoint& hi)
{
	return std::max({ p[0].x, p[1].x, p[2].x }) >= lo.x && std::min({ p[0].x, p[1].x, p[2].x }) <= hi.x
		&& std::max({ p[0].y, p[1].y, p[2].y }) >= lo.y && std::min({ p[0].y, p[1].y, p[2].y }) <= hi.y
		&& std::max({ p[0].z, p[1].z, p[2].z }) >= lo.z && std::min({ p[0].z, p[1].z, p[2].z }) <= hi.z;
}

// Cuts segment a-b down to the part inside the box. False if none of it is inside.
bool ClipSegmentToBox(MapPoint& a, MapPoint& b, const MapPoint& lo, const MapPoint& hi)
{
	const float start[3] = { a.x, a.y, a.z };
	const float delta[3] = { b.x - a.x, b.y - a.y, b.z - a.z };
	const float boxLo[3] = { lo.x, lo.y, lo.z };
	const float boxHi[3] = { hi.x, hi.y, hi.z };

	float t0 = 0.f, t1 = 1.f;
	for (int axis = 0; axis < 3; ++axis)
	{
		if (delta[axis] == 0.f)
		{
			if (start[axis] < boxLo[axis] || start[axis] > boxHi[axis])
				return false;
			continue;
		}

		float tLo = (boxLo[axis] - start[axis]) / delta[axis];
		float tHi = (boxHi[axis] - start[axis]) / delta[axis];
		if (tLo > tHi)
			std::swap(tLo, tHi);
		t0 = std::max(t0, tLo);
		t1 = std::min(t1, tHi);
		if (t0 > t1)
			return false;
	}

	const MapPoint from = a;
	a = { from.x + delta[0] * t0, from.y + delta[1] * t0, from.z + delta[2] * t0 };
	b = { from.x + delta[0] * t1, from.y + delta[1] * t1, from.z + delta[2] * t1 };
	return true;
}

void SliceTriangle(const MapPoint (&p)[3], float step, std::vector<std::pair<MapPoint, MapPoint>>& out)
{
	float zMin = std::min({ p[0].z, p[1].z, p[2].z });
	float zMax = std::max({ p[0].z, p[1].z, p[2].z });

	int first = static_cast<int>(std::ceil(zMin / step));
	int last = static_cast<int>(std::floor(zMax / step));

	for (int k = first; k <= last; ++k)
	{
		float h = k * step;
		MapPoint hits[2];
		int hitCount = 0;

		for (int e = 0; e < 3 && hitCount < 2; ++e)
		{
			const MapPoint& a = p[e];
			const MapPoint& b = p[(e + 1) % 3];
			float da = a.z - h;
			float db = b.z - h;

			if ((da < 0.f) != (db < 0.f))
			{
				float t = da / (da - db);
				hits[hitCount++] = MapPoint{ a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, h };
			}
		}

		if (hitCount == 2)
			out.emplace_back(hits[0], hits[1]);
	}
}

// 2D grid over the floor triangles, used to ask "is there a floor just below this point?"
class FloorGrid
{
public:
	void Add(const MapPoint (&p)[3])
	{
		Triangle tri{ { p[0], p[1], p[2] } };
		tri.minX = std::min({ p[0].x, p[1].x, p[2].x });
		tri.maxX = std::max({ p[0].x, p[1].x, p[2].x });
		tri.minY = std::min({ p[0].y, p[1].y, p[2].y });
		tri.maxY = std::max({ p[0].y, p[1].y, p[2].y });

		const uint32_t index = static_cast<uint32_t>(m_tris.size());
		m_tris.push_back(tri);

		const int x0 = Cell(tri.minX), x1 = Cell(tri.maxX);
		const int y0 = Cell(tri.minY), y1 = Cell(tri.maxY);

		// Huge triangles (flat terrain tiles) would fill thousands of cells; check those always.
		if (static_cast<int64_t>(x1 - x0 + 1) * (y1 - y0 + 1) > MAX_CELLS_PER_TRIANGLE)
		{
			m_bigTris.push_back(index);
			return;
		}

		for (int x = x0; x <= x1; ++x)
		{
			for (int y = y0; y <= y1; ++y)
				m_cells[CellKey(x, y)].push_back(index);
		}
	}

	// True if a floor lies between `below` units under p and `above` units over it, within
	// `reach` units horizontally.
	bool HasFloorNear(const MapPoint& p, float below, float above, float reach) const
	{
		auto test = [&](uint32_t index) {
			float z;
			return SampleHeight(m_tris[index], p, reach, z) && p.z - z <= below && z - p.z <= above;
		};

		const int cx = Cell(p.x), cy = Cell(p.y);
		for (int dx = -1; dx <= 1; ++dx)
		{
			for (int dy = -1; dy <= 1; ++dy)
			{
				auto iter = m_cells.find(CellKey(cx + dx, cy + dy));
				if (iter != m_cells.end() && std::any_of(iter->second.begin(), iter->second.end(), test))
					return true;
			}
		}

		return std::any_of(m_bigTris.begin(), m_bigTris.end(), test);
	}

private:
	static constexpr float CELL_SIZE = 32.f;
	static constexpr int MAX_CELLS_PER_TRIANGLE = 1024;

	struct Triangle
	{
		MapPoint p[3];
		float minX, maxX, minY, maxY;
	};

	static int Cell(float v) { return static_cast<int>(std::floor(v / CELL_SIZE)); }
	static uint64_t CellKey(int x, int y) { return (static_cast<uint64_t>(static_cast<uint32_t>(x)) << 32) | static_cast<uint32_t>(y); }

	// Height of the triangle under p, or at the nearest point of its outline if p is outside
	// it but within reach (walls often stand just past the edge of their floor).
	static bool SampleHeight(const Triangle& tri, const MapPoint& p, float reach, float& z)
	{
		if (p.x < tri.minX - reach || p.x > tri.maxX + reach || p.y < tri.minY - reach || p.y > tri.maxY + reach)
			return false;

		const MapPoint& a = tri.p[0];
		const MapPoint& b = tri.p[1];
		const MapPoint& c = tri.p[2];

		float d = (b.y - c.y) * (a.x - c.x) + (c.x - b.x) * (a.y - c.y);
		if (std::abs(d) < 1e-6f)
			return false;

		float l1 = ((b.y - c.y) * (p.x - c.x) + (c.x - b.x) * (p.y - c.y)) / d;
		float l2 = ((c.y - a.y) * (p.x - c.x) + (a.x - c.x) * (p.y - c.y)) / d;
		float l3 = 1.f - l1 - l2;

		if (l1 >= 0.f && l2 >= 0.f && l3 >= 0.f)
		{
			z = l1 * a.z + l2 * b.z + l3 * c.z;
			return true;
		}

		float bestDist2 = reach * reach;
		bool found = false;

		for (int e = 0; e < 3; ++e)
		{
			const MapPoint& u = tri.p[e];
			const MapPoint& v = tri.p[(e + 1) % 3];
			float ex = v.x - u.x, ey = v.y - u.y;
			float len2 = ex * ex + ey * ey;
			float t = len2 > 1e-12f ? std::clamp(((p.x - u.x) * ex + (p.y - u.y) * ey) / len2, 0.f, 1.f) : 0.f;
			float qx = u.x + ex * t - p.x, qy = u.y + ey * t - p.y;
			float dist2 = qx * qx + qy * qy;

			if (dist2 <= bestDist2)
			{
				bestDist2 = dist2;
				z = u.z + (v.z - u.z) * t;
				found = true;
			}
		}

		return found;
	}

	std::vector<Triangle> m_tris;
	std::vector<uint32_t> m_bigTris;
	std::unordered_map<uint64_t, std::vector<uint32_t>> m_cells;
};

// Douglas-Peucker over a chain of welded point indices.
void SimplifyChain(const std::vector<uint32_t>& chain, const PointWelder& points, float tolerance,
	std::vector<uint32_t>& out)
{
	out.clear();
	const size_t count = chain.size();
	if (count <= 2 || tolerance <= 0.f)
	{
		out = chain;
		return;
	}

	std::vector<char> keep(count, 0);
	keep[0] = keep[count - 1] = 1;

	std::vector<std::pair<size_t, size_t>> stack;
	stack.emplace_back(0, count - 1);

	while (!stack.empty())
	{
		auto [first, last] = stack.back();
		stack.pop_back();

		if (last <= first + 1)
			continue;

		const MapPoint& a = points[chain[first]];
		const MapPoint& b = points[chain[last]];
		float maxDist = 0.f;
		size_t maxIndex = first;

		for (size_t i = first + 1; i < last; ++i)
		{
			float d = DistanceToSegment(points[chain[i]], a, b);
			if (d > maxDist)
			{
				maxDist = d;
				maxIndex = i;
			}
		}

		if (maxDist > tolerance)
		{
			keep[maxIndex] = 1;
			stack.emplace_back(first, maxIndex);
			stack.emplace_back(maxIndex, last);
		}
	}

	for (size_t i = 0; i < count; ++i)
	{
		if (keep[i])
			out.push_back(chain[i]);
	}
}

// Blue (low) -> green -> red (high)
void ColorByElevation(std::vector<MapLine>& lines)
{
	if (lines.empty())
		return;

	float zMin = FLT_MAX, zMax = -FLT_MAX;
	for (const MapLine& line : lines)
	{
		zMin = std::min({ zMin, line.a.z, line.b.z });
		zMax = std::max({ zMax, line.a.z, line.b.z });
	}

	const float range = std::max(zMax - zMin, 1.f);

	for (MapLine& line : lines)
	{
		float t = ((line.a.z + line.b.z) * 0.5f - zMin) / range;
		int band = std::clamp(static_cast<int>(t * COLOR_BANDS), 0, COLOR_BANDS - 1);
		float bt = static_cast<float>(band) / (COLOR_BANDS - 1);

		auto lerp = [](float x, float y, float f) { return static_cast<uint8_t>(x + (y - x) * f + 0.5f); };

		if (bt < 0.5f)
		{
			float f = bt * 2.f;
			line.red = lerp(30, 30, f);
			line.green = lerp(80, 190, f);
			line.blue = lerp(255, 60, f);
		}
		else
		{
			float f = (bt - 0.5f) * 2.f;
			line.red = lerp(30, 235, f);
			line.green = lerp(190, 50, f);
			line.blue = lerp(60, 40, f);
		}
	}
}

} // namespace

bool LoadZoneMesh(const std::string& zoneShortName, const std::string& eqPath, ZoneMesh& mesh, std::string& error)
{
	mesh = {};

	std::vector<Vec3> triangles;
	if (!LoadZoneTriangles(zoneShortName, eqPath, triangles, error))
		return false;

	mesh.verts.reserve(triangles.size());
	mesh.up.reserve(triangles.size() / 3);

	for (size_t t = 0; t + 2 < triangles.size(); t += 3)
	{
		const MapPoint p[3] = {
			{ triangles[t].x, triangles[t].y, triangles[t].z },
			{ triangles[t + 1].x, triangles[t + 1].y, triangles[t + 1].z },
			{ triangles[t + 2].x, triangles[t + 2].y, triangles[t + 2].z },
		};

		if (!IsFinite(p[0]) || !IsFinite(p[1]) || !IsFinite(p[2]))
			continue;

		mesh.verts.insert(mesh.verts.end(), std::begin(p), std::end(p));

		// Vertical component of the unit normal; positive faces up. Map space is mirrored (x and y
		// swapped relative to a right-handed frame), so this is the negated z of e0 x e1.
		const float e0x = p[1].x - p[0].x, e0y = p[1].y - p[0].y, e0z = p[1].z - p[0].z;
		const float e1x = p[2].x - p[0].x, e1y = p[2].y - p[0].y, e1z = p[2].z - p[0].z;

		const float nx = e0y * e1z - e0z * e1y;
		const float up = e0y * e1x - e0x * e1y;
		const float nz = e0z * e1x - e0x * e1z;

		const float length = sqrtf(nx * nx + up * up + nz * nz);
		mesh.up.push_back(length > 0 ? up * (1.0f / length) : up);
	}

	if (mesh.up.empty())
	{
		error = "zone has no collidable geometry";
		return false;
	}

	return true;
}

std::vector<uint8_t> FindGeometryBelowZone(const ZoneMesh& mesh, float gap, float maxShare)
{
	const size_t triCount = mesh.up.size();
	std::vector<uint8_t> below(triCount, 0);
	if (triCount == 0 || gap <= 0.f)
		return below;

	// Split the triangles into layers wherever no triangle spans `gap` units of height.
	std::vector<float> low(triCount), high(triCount);
	std::vector<uint32_t> order(triCount);
	for (size_t t = 0; t < triCount; ++t)
	{
		const MapPoint* p = &mesh.verts[t * 3];
		low[t] = std::min({ p[0].z, p[1].z, p[2].z });
		high[t] = std::max({ p[0].z, p[1].z, p[2].z });
		order[t] = static_cast<uint32_t>(t);
	}
	std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return low[a] < low[b]; });

	struct Layer
	{
		size_t first, count; // into `order`
	};
	std::vector<Layer> layers;
	float top = -FLT_MAX;
	for (size_t i = 0; i < triCount; ++i)
	{
		const uint32_t t = order[i];
		if (layers.empty() || low[t] > top + gap)
			layers.push_back({ i, 0 });
		++layers.back().count;
		top = std::max(top, high[t]);
	}

	// The zone is the layer with the most triangles; small layers under it are left out.
	const size_t zone = static_cast<size_t>(std::max_element(layers.begin(), layers.end(),
		[](const Layer& a, const Layer& b) { return a.count < b.count; }) - layers.begin());

	for (size_t l = 0; l < zone; ++l)
	{
		if (layers[l].count > maxShare * layers[zone].count)
			continue;

		for (size_t i = layers[l].first; i < layers[l].first + layers[l].count; ++i)
			below[order[i]] = 1;
	}

	return below;
}

bool BuildZoneMap(const std::string& zoneShortName, const std::string& eqPath, const MapOptions& options,
	std::vector<MapLine>& outLines, MapBuildStats& stats, std::string& error,
	const std::atomic_bool* cancel)
{
	outLines.clear();
	stats = {};

	ZoneMesh mesh;
	if (!LoadZoneMesh(zoneShortName, eqPath, mesh, error))
		return false;

	if (IsCancelled(cancel))
	{
		error = "cancelled";
		return false;
	}

	return BuildMapFromMesh(mesh, options, outLines, stats, error, cancel);
}

bool BuildMapFromMesh(const ZoneMesh& mesh, const MapOptions& options, std::vector<MapLine>& outLines,
	MapBuildStats& stats, std::string& error, const std::atomic_bool* cancel)
{
	outLines.clear();
	stats = {};

	const int triCount = mesh.TriangleCount();
	stats.triangles = triCount;

	const float floorCos = std::cos(std::clamp(options.floorSlope, 1.f, 89.f) * 3.14159265f / 180.f);
	const bool slice = options.wallSlices && options.sliceStep > 0.f;
	const bool sliceNearFloors = slice && options.sliceNearFloorsOnly;

	std::vector<uint8_t> below;
	if (options.dropBelowZone)
		below = FindGeometryBelowZone(mesh, options.belowZoneGap, options.belowZoneMaxShare);

	PointWelder points;
	FloorGrid floorGrid;
	std::unordered_map<uint64_t, uint32_t> floorEdgeCounts;
	std::vector<std::pair<MapPoint, MapPoint>> slices;

	for (int t = 0; t < triCount; ++t)
	{
		if ((t & 0xffff) == 0 && IsCancelled(cancel))
		{
			error = "cancelled";
			return false;
		}

		if (!below.empty() && below[t])
		{
			++stats.belowZoneTriangles;
			continue;
		}

		const MapPoint* tp = &mesh.verts[static_cast<size_t>(t) * 3];
		MapPoint p[3] = { tp[0], tp[1], tp[2] };
		const float up = mesh.up[t];

		// Triangles reaching into the box are kept whole; their lines are cut at the box below.
		if (options.clipToBox && !TriangleOverlapsBox(p, options.boxMin, options.boxMax))
		{
			++stats.outsideBoxTriangles;
			continue;
		}

		if (up >= floorCos)
		{
			++stats.floorTriangles;

			if (sliceNearFloors)
				floorGrid.Add(p);

			uint32_t w[3] = { points.Add(p[0]), points.Add(p[1]), points.Add(p[2]) };
			if (w[0] == w[1] || w[1] == w[2] || w[0] == w[2])
				continue;

			for (int e = 0; e < 3; ++e)
				++floorEdgeCounts[EdgeKey(w[e], w[(e + 1) % 3])];
		}
		else if (up > -floorCos)
		{
			++stats.wallTriangles;

			if (slice)
				SliceTriangle(p, options.sliceStep, slices);
		}
		// else: ceiling, ignored
	}

	// Collect unique segments as welded point pairs.
	std::unordered_set<uint64_t> segmentKeys;
	segmentKeys.reserve(floorEdgeCounts.size() / 4 + slices.size());

	for (const auto& [key, count] : floorEdgeCounts)
	{
		if (count == 1)
			segmentKeys.insert(key);
	}
	floorEdgeCounts.clear();

	for (size_t i = 0; i < slices.size(); ++i)
	{
		if ((i & 0xffff) == 0 && IsCancelled(cancel))
		{
			error = "cancelled";
			return false;
		}

		const auto& [a, b] = slices[i];

		// Keep only the band of slices in the first SliceStep above a floor: one outline per
		// wall per level, instead of rings all the way up every tree trunk and hillside.
		if (sliceNearFloors)
		{
			MapPoint mid{ (a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f, a.z };
			if (!floorGrid.HasFloorNear(mid, options.sliceStep, 0.5f, options.sliceFloorReach))
				continue;
		}

		uint32_t wa = points.Add(a);
		uint32_t wb = points.Add(b);
		if (wa != wb)
			segmentKeys.insert(EdgeKey(wa, wb));
	}
	slices.clear();

	if (options.clipToBox)
	{
		std::unordered_set<uint64_t> clipped;
		clipped.reserve(segmentKeys.size());
		for (uint64_t key : segmentKeys)
		{
			MapPoint a = points[static_cast<uint32_t>(key >> 32)];
			MapPoint b = points[static_cast<uint32_t>(key & 0xffffffffu)];
			if (!ClipSegmentToBox(a, b, options.boxMin, options.boxMax))
				continue;

			uint32_t wa = points.Add(a);
			uint32_t wb = points.Add(b);
			if (wa != wb)
				clipped.insert(EdgeKey(wa, wb));
		}
		segmentKeys = std::move(clipped);
	}

	stats.rawSegments = static_cast<int>(segmentKeys.size());

	if (IsCancelled(cancel))
	{
		error = "cancelled";
		return false;
	}

	// Build point -> segment adjacency (CSR layout).
	const uint32_t segCount = static_cast<uint32_t>(segmentKeys.size());
	const uint32_t pointCount = points.size();

	std::vector<uint32_t> segA, segB;
	segA.reserve(segCount);
	segB.reserve(segCount);
	for (uint64_t key : segmentKeys)
	{
		segA.push_back(static_cast<uint32_t>(key >> 32));
		segB.push_back(static_cast<uint32_t>(key & 0xffffffffu));
	}
	segmentKeys.clear();

	std::vector<uint32_t> offsets(pointCount + 1, 0);
	for (uint32_t s = 0; s < segCount; ++s)
	{
		++offsets[segA[s] + 1];
		++offsets[segB[s] + 1];
	}
	for (uint32_t i = 0; i < pointCount; ++i)
		offsets[i + 1] += offsets[i];

	std::vector<uint32_t> adjacency(offsets[pointCount]);
	{
		std::vector<uint32_t> fill(offsets.begin(), offsets.end() - 1);
		for (uint32_t s = 0; s < segCount; ++s)
		{
			adjacency[fill[segA[s]]++] = s;
			adjacency[fill[segB[s]]++] = s;
		}
	}

	std::vector<char> used(segCount, 0);

	auto otherEnd = [&](uint32_t seg, uint32_t pt) { return segA[seg] == pt ? segB[seg] : segA[seg]; };

	// Chains only continue through points where exactly two segments meet.
	auto nextSegment = [&](uint32_t pt, uint32_t fromSeg) -> int64_t {
		if (offsets[pt + 1] - offsets[pt] != 2)
			return -1;
		uint32_t s0 = adjacency[offsets[pt]];
		uint32_t s1 = adjacency[offsets[pt] + 1];
		uint32_t next = (s0 == fromSeg) ? s1 : s0;
		return used[next] ? -1 : static_cast<int64_t>(next);
	};

	// Lines are collected per chain so the longest chains can be kept if MaxLines is exceeded.
	struct ChainRange
	{
		float length;
		size_t first;
		size_t count;
	};
	std::vector<ChainRange> chains;
	std::vector<MapLine> chainLines;

	std::vector<uint32_t> forward, backward, chain, simplified;

	for (uint32_t s = 0; s < segCount; ++s)
	{
		if (used[s])
			continue;

		if ((s & 0xffff) == 0 && IsCancelled(cancel))
		{
			error = "cancelled";
			return false;
		}

		used[s] = 1;

		forward.assign({ segA[s], segB[s] });
		uint32_t cur = segB[s];
		uint32_t curSeg = s;
		for (int64_t next; (next = nextSegment(cur, curSeg)) >= 0; )
		{
			curSeg = static_cast<uint32_t>(next);
			used[curSeg] = 1;
			cur = otherEnd(curSeg, cur);
			forward.push_back(cur);
		}

		backward.clear();
		cur = segA[s];
		curSeg = s;
		for (int64_t next; (next = nextSegment(cur, curSeg)) >= 0; )
		{
			curSeg = static_cast<uint32_t>(next);
			used[curSeg] = 1;
			cur = otherEnd(curSeg, cur);
			backward.push_back(cur);
		}

		chain.assign(backward.rbegin(), backward.rend());
		chain.insert(chain.end(), forward.begin(), forward.end());

		float length = 0.f;
		for (size_t i = 1; i < chain.size(); ++i)
			length += Distance(points[chain[i - 1]], points[chain[i]]);
		if (length < options.minChainLength)
			continue;

		SimplifyChain(chain, points, options.simplifyTolerance, simplified);

		chains.push_back(ChainRange{ length, chainLines.size(), simplified.size() - 1 });
		for (size_t i = 1; i < simplified.size(); ++i)
		{
			MapLine line;
			line.a = points[simplified[i - 1]];
			line.b = points[simplified[i]];
			chainLines.push_back(line);
		}
	}

	if (options.maxLines > 0 && chainLines.size() > static_cast<size_t>(options.maxLines))
	{
		std::sort(chains.begin(), chains.end(),
			[](const ChainRange& a, const ChainRange& b) { return a.length > b.length; });

		for (const ChainRange& range : chains)
		{
			if (outLines.size() + range.count > static_cast<size_t>(options.maxLines))
				continue;

			outLines.insert(outLines.end(), chainLines.begin() + range.first, chainLines.begin() + range.first + range.count);
		}

		stats.trimmedLines = static_cast<int>(chainLines.size() - outLines.size());
	}
	else
	{
		outLines = std::move(chainLines);
	}

	ColorByElevation(outLines);
	stats.lines = static_cast<int>(outLines.size());

	if (outLines.empty())
	{
		error = "no lines were produced";
		return false;
	}

	return true;
}

bool WriteMapFile(const std::string& path, const std::vector<MapLine>& lines, std::string& error)
{
	std::error_code ec;
	fs::path target(path);
	if (target.has_parent_path())
		fs::create_directories(target.parent_path(), ec);
	if (ec)
	{
		error = "could not create folder " + target.parent_path().string() + ": " + ec.message();
		return false;
	}

	// Write to a temp file and swap it in, so a map viewer never reads a partial file.
	fs::path temp = target;
	temp += ".tmp";

	FILE* file = nullptr;
	if (fopen_s(&file, temp.string().c_str(), "w") != 0 || !file)
	{
		error = "could not open " + temp.string() + " for writing";
		return false;
	}

	setvbuf(file, nullptr, _IOFBF, 1 << 16);

	bool ok = true;
	for (const MapLine& line : lines)
	{
		if (fprintf(file, "L %.4f, %.4f, %.4f,  %.4f, %.4f, %.4f,  %d, %d, %d\n",
			line.a.x, line.a.y, line.a.z, line.b.x, line.b.y, line.b.z,
			line.red, line.green, line.blue) < 0)
		{
			ok = false;
			break;
		}
	}

	if (fclose(file) != 0)
		ok = false;

	if (!ok)
	{
		fs::remove(temp, ec);
		error = "failed writing " + temp.string();
		return false;
	}

	fs::rename(temp, target, ec);
	if (ec)
	{
		error = "could not replace " + target.string() + ": " + ec.message();
		fs::remove(temp, ec);
		return false;
	}

	return true;
}
