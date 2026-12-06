//
// Inflate.cpp
//
// A straightforward deflate decoder: stored, fixed-Huffman and dynamic-Huffman blocks, decoding
// Huffman codes one bit at a time against canonical code counts. Archive blocks are at most a
// few KB, so simplicity wins over table-driven speed here.
//

#include "Inflate.h"

#include <cstring>

namespace {

constexpr int MAX_BITS = 15;       // longest Huffman code
constexpr int MAX_LITLEN = 288;    // literal/length symbols
constexpr int MAX_DIST = 30;       // distance symbols
constexpr int FIXED_LITLEN = 288;

// Canonical Huffman code: how many codes there are of each length, and the symbols ordered by code.
struct Huffman
{
	uint16_t count[MAX_BITS + 1];
	uint16_t symbol[MAX_LITLEN];
};

class Decoder
{
public:
	Decoder(const uint8_t* in, size_t inSize, uint8_t* out, size_t outSize)
		: m_in(in), m_inSize(inSize), m_out(out), m_outSize(outSize) {}

	bool Run()
	{
		bool last = false;
		while (!last)
		{
			int header = 0;
			if (!Bits(1, header))
				return false;
			last = header != 0;

			int type = 0;
			if (!Bits(2, type))
				return false;

			bool ok = false;
			switch (type)
			{
			case 0: ok = Stored(); break;
			case 1: ok = Fixed(); break;
			case 2: ok = Dynamic(); break;
			default: return false;
			}

			if (!ok)
				return false;
		}

		return true;
	}

private:
	bool Bits(int need, int& value)
	{
		long v = m_bitBuf;
		while (m_bitCount < need)
		{
			if (m_inPos >= m_inSize)
				return false;
			v |= static_cast<long>(m_in[m_inPos++]) << m_bitCount;
			m_bitCount += 8;
		}

		m_bitBuf = static_cast<int>(v >> need);
		m_bitCount -= need;
		value = static_cast<int>(v & ((1L << need) - 1));
		return true;
	}

	bool Put(uint8_t byte)
	{
		if (m_outPos >= m_outSize)
			return false;
		m_out[m_outPos++] = byte;
		return true;
	}

	bool Stored()
	{
		// discard the rest of the current byte
		m_bitBuf = 0;
		m_bitCount = 0;

		if (m_inPos + 4 > m_inSize)
			return false;

		const unsigned len = m_in[m_inPos] | (m_in[m_inPos + 1] << 8);
		const unsigned nlen = m_in[m_inPos + 2] | (m_in[m_inPos + 3] << 8);
		m_inPos += 4;

		if (len != (~nlen & 0xffff) || m_inPos + len > m_inSize || m_outPos + len > m_outSize)
			return false;

		memcpy(m_out + m_outPos, m_in + m_inPos, len);
		m_inPos += len;
		m_outPos += len;
		return true;
	}

	// Reads one symbol, walking the code one bit at a time (codes are stored bit-reversed).
	bool Decode(const Huffman& h, int& symbol)
	{
		int code = 0, first = 0, index = 0;
		for (int len = 1; len <= MAX_BITS; ++len)
		{
			int bit = 0;
			if (!Bits(1, bit))
				return false;

			code |= bit;
			const int count = h.count[len];
			if (code - count < first)
			{
				symbol = h.symbol[index + (code - first)];
				return true;
			}

			index += count;
			first += count;
			first <<= 1;
			code <<= 1;
		}

		return false; // ran out of code lengths
	}

	// Builds a canonical code from per-symbol code lengths. Incomplete codes are allowed (deflate
	// permits a single distance code); over-subscribed ones are rejected.
	static bool Build(Huffman& h, const uint8_t* lengths, int n)
	{
		memset(h.count, 0, sizeof(h.count));
		for (int s = 0; s < n; ++s)
			h.count[lengths[s]]++;

		if (h.count[0] == n)
			return true; // no codes at all

		int left = 1;
		for (int len = 1; len <= MAX_BITS; ++len)
		{
			left <<= 1;
			left -= h.count[len];
			if (left < 0)
				return false;
		}

		uint16_t offsets[MAX_BITS + 1];
		offsets[1] = 0;
		for (int len = 1; len < MAX_BITS; ++len)
			offsets[len + 1] = offsets[len] + h.count[len];

		for (int s = 0; s < n; ++s)
		{
			if (lengths[s] != 0)
				h.symbol[offsets[lengths[s]]++] = static_cast<uint16_t>(s);
		}

		return true;
	}

	bool Codes(const Huffman& litlen, const Huffman& dist)
	{
		static constexpr uint16_t LENGTH_BASE[29] = {
			3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
			35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
		static constexpr uint8_t LENGTH_EXTRA[29] = {
			0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
			3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
		static constexpr uint16_t DIST_BASE[30] = {
			1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
			257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
		static constexpr uint8_t DIST_EXTRA[30] = {
			0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
			7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

		for (;;)
		{
			int symbol = 0;
			if (!Decode(litlen, symbol))
				return false;

			if (symbol < 256)
			{
				if (!Put(static_cast<uint8_t>(symbol)))
					return false;
				continue;
			}

			if (symbol == 256)
				return true; // end of block

			symbol -= 257;
			if (symbol >= 29)
				return false;

			int extra = 0;
			if (!Bits(LENGTH_EXTRA[symbol], extra))
				return false;
			const size_t length = LENGTH_BASE[symbol] + extra;

			if (!Decode(dist, symbol) || symbol >= 30)
				return false;
			if (!Bits(DIST_EXTRA[symbol], extra))
				return false;
			const size_t distance = DIST_BASE[symbol] + extra;

			if (distance > m_outPos || m_outPos + length > m_outSize)
				return false;

			// byte by byte: the source may overlap what's being written
			for (size_t i = 0; i < length; ++i, ++m_outPos)
				m_out[m_outPos] = m_out[m_outPos - distance];
		}
	}

	bool Fixed()
	{
		struct FixedCodes
		{
			Huffman litlen, dist;

			FixedCodes()
			{
				uint8_t lengths[FIXED_LITLEN];
				int s = 0;
				for (; s < 144; ++s) lengths[s] = 8;
				for (; s < 256; ++s) lengths[s] = 9;
				for (; s < 280; ++s) lengths[s] = 7;
				for (; s < FIXED_LITLEN; ++s) lengths[s] = 8;
				Build(litlen, lengths, FIXED_LITLEN);

				for (s = 0; s < MAX_DIST; ++s)
					lengths[s] = 5;
				Build(dist, lengths, MAX_DIST);
			}
		};

		static const FixedCodes codes; // thread-safe one-time init
		return Codes(codes.litlen, codes.dist);
	}

	bool Dynamic()
	{
		static constexpr uint8_t ORDER[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };

		int nlen = 0, ndist = 0, ncode = 0;
		if (!Bits(5, nlen) || !Bits(5, ndist) || !Bits(4, ncode))
			return false;
		nlen += 257;
		ndist += 1;
		ncode += 4;

		if (nlen > 286 || ndist > MAX_DIST)
			return false;

		uint8_t lengths[MAX_LITLEN + MAX_DIST] = {};
		for (int i = 0; i < ncode; ++i)
		{
			int len = 0;
			if (!Bits(3, len))
				return false;
			lengths[ORDER[i]] = static_cast<uint8_t>(len);
		}

		Huffman codeLengths;
		if (!Build(codeLengths, lengths, 19))
			return false;

		// literal/length and distance code lengths, run-length coded with the code above
		int index = 0;
		while (index < nlen + ndist)
		{
			int symbol = 0;
			if (!Decode(codeLengths, symbol))
				return false;

			if (symbol < 16)
			{
				lengths[index++] = static_cast<uint8_t>(symbol);
				continue;
			}

			uint8_t value = 0;
			int repeat = 0;
			if (symbol == 16)
			{
				if (index == 0 || !Bits(2, repeat))
					return false;
				value = lengths[index - 1];
				repeat += 3;
			}
			else if (symbol == 17)
			{
				if (!Bits(3, repeat))
					return false;
				repeat += 3;
			}
			else
			{
				if (!Bits(7, repeat))
					return false;
				repeat += 11;
			}

			if (index + repeat > nlen + ndist)
				return false;
			while (repeat--)
				lengths[index++] = value;
		}

		if (lengths[256] == 0)
			return false; // no end-of-block code

		Huffman litlen, dist;
		if (!Build(litlen, lengths, nlen) || !Build(dist, lengths + nlen, ndist))
			return false;

		return Codes(litlen, dist);
	}

	const uint8_t* m_in;
	size_t m_inSize;
	size_t m_inPos = 0;

	uint8_t* m_out;
	size_t m_outSize;
	size_t m_outPos = 0;

	int m_bitBuf = 0;
	int m_bitCount = 0;
};

} // namespace

bool InflateZlib(const uint8_t* in, size_t inSize, uint8_t* out, size_t outSize)
{
	// 2-byte zlib header: deflate method, no preset dictionary, valid check bits
	if (inSize < 2)
		return false;

	const unsigned cmf = in[0], flg = in[1];
	if ((cmf & 0x0f) != 8 || (cmf >> 4) > 7 || (flg & 0x20) != 0 || ((cmf << 8) | flg) % 31 != 0)
		return false;

	// The trailing Adler-32 checksum isn't checked; corrupt data almost always fails to decode anyway.
	Decoder decoder(in + 2, inSize - 2, out, outSize);
	return decoder.Run();
}
