//
// PfsArchive.h
//
// Read-only access to EverQuest's PFS archives (.s3d, .eqg). Opening reads just the directory
// and the file-name table; each file is decompressed when it's asked for.
//

#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

class PfsArchive
{
public:
	PfsArchive() = default;
	~PfsArchive();

	PfsArchive(const PfsArchive&) = delete;
	PfsArchive& operator=(const PfsArchive&) = delete;

	bool Open(const std::filesystem::path& path);
	void Close();

	// Names are matched case-insensitively.
	bool Exists(const std::string& name) const;
	bool Get(const std::string& name, std::vector<char>& out);

	// Lower-case names of every file in the archive.
	const std::vector<std::string>& FileNames() const { return m_names; }

	// Names ending in `extension` (e.g. ".zon").
	std::vector<std::string> FileNamesWithExtension(const std::string& extension) const;

private:
	struct Entry
	{
		uint32_t offset;
		uint32_t size; // uncompressed
	};

	bool ReadAt(int64_t offset, void* out, size_t size);
	bool ReadBlocks(uint32_t offset, uint32_t size, std::vector<char>& out);

	FILE* m_file = nullptr;
	std::vector<std::string> m_names;
	std::unordered_map<std::string, Entry> m_entries; // by lower-case name
};
