//
// S3dZone.cpp
//
// Copyright (C) 2026 ChatWithThisName. Part of EQZoneMapper, licensed under the GNU GPL v3; see LICENSE.
// Adapted from EQEmu zone-utilities (GPL v2 or later) and MQ2Nav's mesh generator.
//
// Older zones: <zone>.s3d holds <zone>.wld (the zone mesh) and objects.wld (where objects are
// placed); <zone>_obj.s3d holds <zone>_obj.wld (the object models).
//
// A .wld file is a list of numbered "fragments". The ones used here:
//   0x36  mesh: vertices and polygons
//   0x2D  reference to a mesh
//   0x14  actor definition: a named object, made of meshes (via 0x2D) or a skeleton (via 0x11)
//   0x15  actor instance: an actor definition placed in the zone
//   0x11  reference to a skeleton
//   0x10  skeleton: a tree of bones, each optionally carrying a mesh
//   0x13  reference to a bone orientation
//   0x12  bone orientation (first frame of its track)
//
// Fragments refer to each other by 1-based index. Names are offsets into a string table that is
// stored lightly obfuscated.
//

#include "ZoneData.h"
#include "PfsArchive.h"

#include <unordered_map>

namespace fs = std::filesystem;

namespace zonedata {

namespace {

constexpr uint32_t WLD_MAGIC = 0x54503d02;
constexpr uint32_t WLD_VERSION_OLD = 0x00015500;

struct Fragment
{
	uint32_t type = 0;
	int32_t nameRef = 0;
	const char* data = nullptr;
	size_t size = 0;
};

class Wld
{
public:
	bool Load(PfsArchive& archive, const std::string& fileName)
	{
		if (!archive.Get(fileName, m_buffer))
			return false;

		Reader r(m_buffer);
		const uint32_t magic = r.Read<uint32_t>();
		const uint32_t version = r.Read<uint32_t>();
		const uint32_t fragmentCount = r.Read<uint32_t>();
		r.Skip(8);
		const uint32_t hashLength = r.Read<uint32_t>();
		r.Skip(4);

		if (!r.Ok() || magic != WLD_MAGIC || hashLength > m_buffer.size() - r.Pos())
			return false;

		m_old = version == WLD_VERSION_OLD;

		static constexpr uint8_t KEY[] = { 0x95, 0x3A, 0xC5, 0x2A, 0x95, 0x7A, 0x95, 0x6A };
		m_strings.assign(m_buffer.data() + r.Pos(), hashLength);
		for (size_t i = 0; i < m_strings.size(); ++i)
			m_strings[i] ^= KEY[i % 8];
		r.Skip(hashLength);

		m_fragments.reserve(fragmentCount);
		for (uint32_t i = 0; i < fragmentCount; ++i)
		{
			const uint32_t size = r.Read<uint32_t>();
			Fragment f;
			f.type = r.Read<uint32_t>();
			f.nameRef = r.Read<int32_t>();

			// size counts from the type field, so the body is size - 4 bytes after the name
			if (!r.Ok() || size < 4 || size - 4 > m_buffer.size() - r.Pos())
				return false;

			f.data = m_buffer.data() + r.Pos();
			f.size = size - 4;
			m_fragments.push_back(f);

			r.Skip(size - 4);
		}

		return true;
	}

	bool IsOld() const { return m_old; }
	size_t Count() const { return m_fragments.size(); }

	// 0-based
	const Fragment* At(int64_t index) const
	{
		return index >= 0 && index < static_cast<int64_t>(m_fragments.size()) ? &m_fragments[static_cast<size_t>(index)] : nullptr;
	}

	// Names are stored as negative offsets into the string table.
	std::string Name(int32_t ref) const
	{
		const int64_t offset = -static_cast<int64_t>(ref);
		if (offset < 0 || offset >= static_cast<int64_t>(m_strings.size()))
			return {};
		return m_strings.c_str() + offset;
	}

	// The 0-based fragment index a reference fragment (0x2D, 0x11, 0x13) points at.
	int64_t Target(const Fragment& f) const
	{
		Reader r(f.data, f.size);
		const int32_t ref = r.Read<int32_t>();
		return r.Ok() ? static_cast<int64_t>(ref) - 1 : -1;
	}

	// The mesh (0x36) fragment `index` is, parsed once and shared.
	std::shared_ptr<Model> Mesh(int64_t index, std::string& name)
	{
		const Fragment* f = At(index);
		if (!f || f->type != 0x36)
			return nullptr;

		name = Name(f->nameRef);

		auto it = m_meshes.find(index);
		if (it != m_meshes.end())
			return it->second;

		std::shared_ptr<Model> model = ParseMesh(*f);
		m_meshes.emplace(index, model);
		return model;
	}

private:
	std::shared_ptr<Model> ParseMesh(const Fragment& f) const
	{
		Reader r(f.data, f.size);

		r.Skip(4 + 16); // flags, four fragment references
		const float cx = r.Read<float>(), cy = r.Read<float>(), cz = r.Read<float>();
		r.Skip(12 + 4 + 24); // params, max distance, bounding box

		const uint16_t vertexCount = r.Read<uint16_t>();
		const uint16_t texCoordCount = r.Read<uint16_t>();
		const uint16_t normalCount = r.Read<uint16_t>();
		const uint16_t colorCount = r.Read<uint16_t>();
		const uint16_t polygonCount = r.Read<uint16_t>();
		r.Skip(2 * 4); // size6, polygon/vertex texture counts, size9
		const int16_t scaleShift = r.Read<int16_t>();

		const float scale = 1.0f / static_cast<float>(1 << scaleShift);

		auto model = std::make_shared<Model>();
		model->verts.resize(vertexCount);
		for (Vec3& v : model->verts)
		{
			const int16_t x = r.Read<int16_t>(), y = r.Read<int16_t>(), z = r.Read<int16_t>();
			v = { cx + x * scale, cy + y * scale, cz + z * scale };
		}

		r.Skip(static_cast<size_t>(texCoordCount) * (m_old ? 4 : 8));
		r.Skip(static_cast<size_t>(normalCount) * 3);
		r.Skip(static_cast<size_t>(colorCount) * 4);

		model->polys.resize(polygonCount);
		for (Model::Poly& p : model->polys)
		{
			p.flags = r.Read<uint16_t>();
			const uint16_t a = r.Read<uint16_t>(), b = r.Read<uint16_t>(), c = r.Read<uint16_t>();
			p.v[0] = c; // stored with the opposite winding
			p.v[1] = b;
			p.v[2] = a;
		}

		if (!r.Ok())
			return nullptr;

		for (const Model::Poly& p : model->polys)
		{
			if (p.v[0] >= vertexCount || p.v[1] >= vertexCount || p.v[2] >= vertexCount)
				return nullptr;
		}

		return model;
	}

	std::vector<char> m_buffer;
	std::string m_strings;
	std::vector<Fragment> m_fragments;
	std::unordered_map<int64_t, std::shared_ptr<Model>> m_meshes;
	bool m_old = false;
};

struct Bone
{
	std::shared_ptr<Model> model;
	std::string modelName;
	bool hasOrientation = false;
	int16_t rotateDenom = 0, rotateX = 0, rotateY = 0, rotateZ = 0;
	int16_t shiftDenom = 0, shiftX = 0, shiftY = 0, shiftZ = 0;
	std::vector<size_t> children;
};

std::vector<Bone> ParseSkeleton(Wld& wld, const Fragment& f)
{
	std::vector<Bone> bones;

	Reader r(f.data, f.size);
	const uint32_t flags = r.Read<uint32_t>();
	const uint32_t boneCount = r.Read<uint32_t>();
	r.Skip(4); // polygon animation reference
	if (flags & 1)
		r.Skip(12);
	if (flags & 2)
		r.Skip(4);

	if (!r.Ok() || boneCount > 10000)
		return {};

	bones.resize(boneCount);
	std::vector<std::pair<size_t, int32_t>> tree;

	for (uint32_t i = 0; i < boneCount; ++i)
	{
		r.Skip(4 + 4); // name, flags
		const int32_t orientationRef = r.Read<int32_t>();
		const int32_t meshRef = r.Read<int32_t>();
		const uint32_t childCount = r.Read<uint32_t>();
		if (!r.Ok() || childCount > boneCount)
			return {};

		Bone& bone = bones[i];
		const Fragment* meshRefFrag = meshRef > 0 ? wld.At(meshRef - 1) : nullptr;
		if (meshRefFrag && meshRefFrag->type == 0x2D)
		{
			bone.model = wld.Mesh(wld.Target(*meshRefFrag), bone.modelName);

			const Fragment* orientationRefFrag = orientationRef != 0 ? wld.At(orientationRef - 1) : nullptr;
			if (orientationRefFrag && orientationRefFrag->type == 0x13)
			{
				const Fragment* orientation = wld.At(wld.Target(*orientationRefFrag));
				if (orientation && orientation->type == 0x12)
				{
					Reader o(orientation->data, orientation->size);
					o.Skip(8); // flags, frame count
					bone.rotateDenom = o.Read<int16_t>();
					bone.rotateX = o.Read<int16_t>();
					bone.rotateY = o.Read<int16_t>();
					bone.rotateZ = o.Read<int16_t>();
					bone.shiftX = o.Read<int16_t>();
					bone.shiftY = o.Read<int16_t>();
					bone.shiftZ = o.Read<int16_t>();
					bone.shiftDenom = o.Read<int16_t>();
					bone.hasOrientation = o.Ok();
				}
			}
		}

		for (uint32_t c = 0; c < childCount; ++c)
			tree.emplace_back(i, r.Read<int32_t>());
	}

	if (!r.Ok())
		return {};

	for (const auto& [parent, child] : tree)
	{
		if (child >= 0 && static_cast<size_t>(child) < bones.size())
			bones[parent].children.push_back(child);
	}

	return bones;
}

void RotateVertex(Vec3& v, float rx, float ry, float rz)
{
	Vec3 nv = v;

	nv.y = (std::cos(rx) * v.y) - (std::sin(rx) * v.z);
	nv.z = (std::sin(rx) * v.y) + (std::cos(rx) * v.z);
	v = nv;

	nv.x = (std::cos(ry) * v.x) + (std::sin(ry) * v.z);
	nv.z = -(std::sin(ry) * v.x) + (std::cos(ry) * v.z);
	v = nv;

	nv.x = (std::cos(rz) * v.x) - (std::sin(rz) * v.y);
	nv.y = (std::sin(rz) * v.x) + (std::cos(rz) * v.y);
	v = nv;
}

// Places every bone's mesh, accumulating offsets and rotations down the tree.
void PlaceBones(const std::vector<Bone>& bones, size_t index, const Vec3& parentPos, const Vec3& parentRot,
	const Vec3& scale, Zone& out, int depth = 0)
{
	if (depth > 256)
		return; // malformed (cyclic) skeleton

	const Bone& bone = bones[index];

	Vec3 offset, rot;
	if (bone.hasOrientation)
	{
		if (bone.shiftDenom != 0)
		{
			offset.x = static_cast<float>(bone.shiftX) / static_cast<float>(bone.shiftDenom);
			offset.y = static_cast<float>(bone.shiftY) / static_cast<float>(bone.shiftDenom);
			offset.z = static_cast<float>(bone.shiftZ) / static_cast<float>(bone.shiftDenom);
		}

		if (bone.rotateDenom != 0)
		{
			rot.x = static_cast<float>(bone.rotateX) / static_cast<float>(bone.rotateDenom) * 3.14159f / 180.0f;
			rot.y = static_cast<float>(bone.rotateY) / static_cast<float>(bone.rotateDenom) * 3.14159f / 180.0f;
			rot.z = static_cast<float>(bone.rotateZ) / static_cast<float>(bone.rotateDenom) * 3.14159f / 180.0f;
		}
	}

	Vec3 pos = offset;
	RotateVertex(pos, parentRot.x, parentRot.y, parentRot.z);
	pos += parentPos;
	rot += parentRot;

	if (bone.model)
	{
		out.models.emplace(bone.modelName, bone.model);
		out.placements.push_back({ bone.modelName, pos, rot, scale });
	}

	for (size_t child : bone.children)
		PlaceBones(bones, child, pos, rot, scale, out, depth + 1);
}

} // namespace

bool LoadS3D(const fs::path& folder, const std::string& zone, Zone& out)
{
	PfsArchive zoneArchive, objectArchive;
	Wld zoneWld, placementWld, objectWld;

	if (!zoneArchive.Open(folder / (zone + ".s3d"))
		|| !zoneWld.Load(zoneArchive, zone + ".wld")
		|| !placementWld.Load(zoneArchive, "objects.wld")
		|| !objectArchive.Open(folder / (zone + "_obj.s3d"))
		|| !objectWld.Load(objectArchive, zone + "_obj.wld"))
	{
		return false;
	}

	// Zone mesh: everything except invisible polygons can be collided with.
	for (size_t i = 0; i < zoneWld.Count(); ++i)
	{
		std::string name;
		std::shared_ptr<Model> mesh = zoneWld.Mesh(i, name);
		if (!mesh)
			continue;

		for (const Model::Poly& poly : mesh->polys)
		{
			if (poly.flags == POLY_INVISIBLE)
				continue;

			for (uint32_t v : poly.v)
				out.faces.push_back(mesh->verts[v]);
		}
	}

	// Actor definitions by name (the first one wins if a name repeats).
	std::unordered_map<std::string, size_t> actors;
	for (size_t i = 0; i < objectWld.Count(); ++i)
	{
		const Fragment* f = objectWld.At(i);
		if (f->type == 0x14)
			actors.emplace(objectWld.Name(f->nameRef), i);
	}

	struct Instance
	{
		Vec3 position, rotationDegrees, scale;
	};
	std::vector<std::pair<Instance, std::pair<std::shared_ptr<Model>, std::string>>> meshInstances;
	std::vector<std::pair<Instance, size_t>> skeletonInstances; // skeleton fragment index

	for (size_t i = 0; i < placementWld.Count(); ++i)
	{
		const Fragment* f = placementWld.At(i);
		if (f->type != 0x15)
			continue;

		Reader r(f->data, f->size);
		const int32_t actorRef = r.Read<int32_t>();
		r.Skip(8); // flags, sphere reference
		const float x = r.Read<float>(), y = r.Read<float>(), z = r.Read<float>();
		const float rotZ = r.Read<float>(), rotY = r.Read<float>(), rotX = r.Read<float>();
		r.Skip(4);
		const float scaleY = r.Read<float>(), scaleX = r.Read<float>();
		if (!r.Ok() || actorRef > 0)
			continue;

		auto actor = actors.find(placementWld.Name(actorRef));
		if (actor == actors.end())
			continue;

		Instance instance;
		instance.position = { x, y, z };
		// rotations are stored as 1/512ths of a circle
		instance.rotationDegrees = { rotX / 512.f * 360.f, rotY / 512.f * 360.f, rotZ / 512.f * 360.f };
		instance.scale = { scaleX, scaleY, scaleY };

		// 0x14: flags, name, entry count, reference count, ...; then the references
		const Fragment& def = *objectWld.At(actor->second);
		Reader d(def.data, def.size);
		const uint32_t defFlags = d.Read<uint32_t>();
		d.Skip(4);
		const uint32_t entryCount = d.Read<uint32_t>();
		const uint32_t refCount = d.Read<uint32_t>();
		d.Skip(4);
		if (defFlags & 1)
			d.Skip(4);
		if (defFlags & 2)
			d.Skip(4);
		for (uint32_t e = 0; e < entryCount && d.Ok(); ++e)
			d.Skip(static_cast<size_t>(d.Read<uint32_t>()) * 8);

		for (uint32_t m = 0; m < refCount; ++m)
		{
			const uint32_t ref = d.Read<uint32_t>();
			if (!d.Ok())
				break;

			const Fragment* target = objectWld.At(static_cast<int64_t>(ref) - 1);
			if (!target)
				continue;

			if (target->type == 0x2D)
			{
				std::string name;
				if (auto mesh = objectWld.Mesh(objectWld.Target(*target), name))
					meshInstances.push_back({ instance, { mesh, name } });
			}
			else if (target->type == 0x11)
			{
				skeletonInstances.push_back({ instance, static_cast<size_t>(objectWld.Target(*target)) });
			}
		}
	}

	for (const auto& [instance, mesh] : meshInstances)
	{
		out.models.emplace(mesh.second, mesh.first);

		// The y rotation is stored the other way round in .s3d files.
		out.placements.push_back({ mesh.second, instance.position,
			{ instance.rotationDegrees.x * 3.14159f / 180.0f, -(instance.rotationDegrees.y * 3.14159f / 180.0f),
				instance.rotationDegrees.z * 3.14159f / 180.0f },
			instance.scale });
	}

	for (const auto& [instance, skeletonIndex] : skeletonInstances)
	{
		const Fragment* f = objectWld.At(skeletonIndex);
		if (!f || f->type != 0x10)
			continue;

		std::vector<Bone> bones = ParseSkeleton(objectWld, *f);
		if (bones.empty())
			continue;

		const Vec3 rot{ instance.rotationDegrees.x * 3.14159f / 180.0f, instance.rotationDegrees.y * 3.14159f / 180.0f,
			instance.rotationDegrees.z * 3.14159f / 180.0f };
		PlaceBones(bones, 0, instance.position, rot, instance.scale, out);
	}

	return true;
}

} // namespace zonedata
