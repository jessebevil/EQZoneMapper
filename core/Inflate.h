//
// Inflate.h
//
// Decompresses a zlib stream (RFC 1950 wrapper around RFC 1951 deflate data), which is how
// EverQuest's .s3d/.eqg archives store each block. Decompression only.
//

#pragma once

#include <cstddef>
#include <cstdint>

// Inflates `in` into the `outSize` bytes at `out`. Returns false if the data is corrupt or would
// decompress to more than `outSize` bytes. Bytes past the end of the decompressed data are left as
// they were.
bool InflateZlib(const uint8_t* in, size_t inSize, uint8_t* out, size_t outSize);
