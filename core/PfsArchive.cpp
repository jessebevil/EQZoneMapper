//
// PfsArchive.cpp
//
// Layout:
//   header      [dir offset u32]["PFS "]...
//   directory   [count u32] then per file [crc u32][offset u32][uncompressed size u32]
//   file data   a run of blocks, each [compressed size u32][uncompressed size u32][zlib data]
//
// Directory entries are identified only by the CRC of the file's name. The names themselves are
// stored as one more file (the entry with crc 0x61580ac9): [count u32] then [length u32][name\0].
//

#include "PfsArchive.h"
#include "Inflate.h"

#include <algorithm>
#include <cstring>
#include <share.h>

namespace {

constexpr uint32_t FILENAMES_CRC = 0x61580ac9;

// Sanity limits so a damaged archive can't make us allocate gigabytes.
constexpr uint32_t MAX_ENTRIES = 100000;
constexpr uint32_t MAX_FILE_SIZE = 512u << 20;

std::string ToLower(std::string s)
{
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(tolower(c)); });
	return s;
}

// CRC-32 (polynomial 0x04C11DB7, MSB first, no reflection, initial value 0) over the name and its
// terminating null, as the client computes it.
uint32_t NameCrc(const std::string& name)
{
	struct Table
	{
		uint32_t values[256];

		Table()
		{
			for (uint32_t i = 0; i < 256; ++i)
			{
				uint32_t crc = i << 24;
				for (int bit = 0; bit < 8; ++bit)
					crc = (crc & 0x80000000) ? (crc << 1) ^ 0x04C11DB7 : crc << 1;
				values[i] = crc;
			}
		}
	};
	static const Table table;

	uint32_t crc = 0;
	for (size_t i = 0; i <= name.size(); ++i) // includes the null
	{
		const uint8_t byte = i < name.size() ? static_cast<uint8_t>(name[i]) : 0;
		crc = (crc << 8) ^ table.values[((crc >> 24) ^ byte) & 0xff];
	}

	return crc;
}

} // namespace

PfsArchive::~PfsArchive()
{
	Close();
}

void PfsArchive::Close()
{
	if (m_file)
		fclose(m_file);

	m_file = nullptr;
	m_names.clear();
	m_entries.clear();
}

bool PfsArchive::ReadAt(int64_t offset, void* out, size_t size)
{
	return _fseeki64(m_file, offset, SEEK_SET) == 0 && fread(out, 1, size, m_file) == size;
}

bool PfsArchive::Open(const std::filesystem::path& path)
{
	Close();

	m_file = _wfsopen(path.c_str(), L"rb", _SH_DENYNO);
	if (!m_file)
		return false;

	uint32_t dirOffset = 0;
	char magic[4] = {};
	uint32_t count = 0;
	if (!ReadAt(0, &dirOffset, 4) || !ReadAt(4, magic, 4) || memcmp(magic, "PFS ", 4) != 0
		|| !ReadAt(dirOffset, &count, 4) || count > MAX_ENTRIES)
	{
		Close();
		return false;
	}

	std::vector<uint32_t> directory(static_cast<size_t>(count) * 3); // crc, offset, size
	if (count && !ReadAt(static_cast<int64_t>(dirOffset) + 4, directory.data(), directory.size() * 4))
	{
		Close();
		return false;
	}

	std::unordered_map<uint32_t, Entry> byCrc;
	std::vector<char> nameTable;
	bool haveNames = false;

	for (uint32_t i = 0; i < count; ++i)
	{
		const uint32_t crc = directory[i * 3];
		const Entry entry{ directory[i * 3 + 1], directory[i * 3 + 2] };

		if (crc == FILENAMES_CRC)
		{
			if (!ReadBlocks(entry.offset, entry.size, nameTable))
			{
				Close();
				return false;
			}
			haveNames = true;
		}
		else
		{
			byCrc.emplace(crc, entry);
		}
	}

	if (!haveNames)
	{
		Close();
		return false;
	}

	size_t pos = 0;
	auto readU32 = [&](uint32_t& value) {
		if (pos + 4 > nameTable.size())
			return false;
		memcpy(&value, &nameTable[pos], 4);
		pos += 4;
		return true;
	};

	uint32_t nameCount = 0;
	if (!readU32(nameCount))
	{
		Close();
		return false;
	}

	for (uint32_t i = 0; i < nameCount; ++i)
	{
		uint32_t length = 0;
		if (!readU32(length) || length == 0 || pos + length > nameTable.size())
		{
			Close();
			return false;
		}

		std::string name = ToLower(std::string(&nameTable[pos], length - 1));
		pos += length;

		auto it = byCrc.find(NameCrc(name));
		if (it == byCrc.end())
			continue;

		m_entries.emplace(name, it->second);
		m_names.push_back(std::move(name));
	}

	return true;
}

bool PfsArchive::ReadBlocks(uint32_t offset, uint32_t size, std::vector<char>& out)
{
	out.assign(size, 0);
	if (size > MAX_FILE_SIZE)
		return false;

	std::vector<uint8_t> block;
	int64_t position = offset;
	uint32_t inflated = 0;

	while (inflated < size)
	{
		uint32_t header[2] = {}; // compressed, uncompressed
		if (!ReadAt(position, header, sizeof(header)) || header[1] == 0 || header[1] > size - inflated
			|| header[0] > MAX_FILE_SIZE)
		{
			return false;
		}

		block.resize(header[0]);
		if (!ReadAt(position + 8, block.data(), block.size())
			|| !InflateZlib(block.data(), block.size(), reinterpret_cast<uint8_t*>(&out[inflated]), header[1]))
		{
			return false;
		}

		inflated += header[1];
		position += static_cast<int64_t>(header[0]) + 8;
	}

	return true;
}

bool PfsArchive::Exists(const std::string& name) const
{
	return m_entries.count(ToLower(name)) != 0;
}

bool PfsArchive::Get(const std::string& name, std::vector<char>& out)
{
	auto it = m_entries.find(ToLower(name));
	if (it == m_entries.end() || !m_file)
		return false;

	return ReadBlocks(it->second.offset, it->second.size, out);
}

std::vector<std::string> PfsArchive::FileNamesWithExtension(const std::string& extension) const
{
	const std::string ext = ToLower(extension);

	std::vector<std::string> result;
	for (const std::string& name : m_names)
	{
		if (name.size() > ext.size() && name.compare(name.size() - ext.size(), ext.size(), ext) == 0)
			result.push_back(name);
	}

	return result;
}
