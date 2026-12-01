// Minimal protobuf wire-format reader/writer.
//
// The plugin never uses the SDK's generated message classes: it asks the game's own message
// object to serialize itself and inspects the bytes, so it keeps working when the SDK's .proto
// files lag behind the game.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace voiceguard::wire {

enum WireType : uint32_t
{
	kVarint = 0,
	kFixed64 = 1,
	kLengthDelimited = 2,
	kFixed32 = 5,
};

class Reader
{
public:
	Reader(const uint8_t *data, size_t size) : m_Pos(data), m_End(data + size) {}

	bool AtEnd() const { return m_Pos >= m_End; }
	const uint8_t *Position() const { return m_Pos; }

	bool ReadVarint(uint64_t &value)
	{
		value = 0;
		for (int shift = 0; shift < 64; shift += 7)
		{
			if (m_Pos >= m_End)
				return false;
			const uint8_t byte = *m_Pos++;
			value |= uint64_t(byte & 0x7F) << shift;
			if (!(byte & 0x80))
				return true;
		}
		return false;
	}

	bool ReadTag(uint32_t &field, uint32_t &type)
	{
		uint64_t key;
		if (!ReadVarint(key))
			return false;
		field = uint32_t(key >> 3);
		type = uint32_t(key & 7);
		return field != 0;
	}

	bool ReadBytes(const uint8_t *&data, size_t &size)
	{
		uint64_t length;
		if (!ReadVarint(length) || length > uint64_t(m_End - m_Pos))
			return false;
		data = m_Pos;
		size = size_t(length);
		m_Pos += length;
		return true;
	}

	bool Skip(uint32_t type)
	{
		uint64_t ignored;
		const uint8_t *data;
		size_t size;
		switch (type)
		{
		case kVarint:
			return ReadVarint(ignored);
		case kFixed64:
			return Advance(8);
		case kFixed32:
			return Advance(4);
		case kLengthDelimited:
			return ReadBytes(data, size);
		default:
			return false; // groups are deprecated and never used by these messages
		}
	}

private:
	bool Advance(size_t n)
	{
		if (size_t(m_End - m_Pos) < n)
			return false;
		m_Pos += n;
		return true;
	}

	const uint8_t *m_Pos;
	const uint8_t *m_End;
};

inline void WriteVarint(std::string &out, uint64_t value)
{
	while (value >= 0x80)
	{
		out.push_back(char(uint8_t(value) | 0x80));
		value >>= 7;
	}
	out.push_back(char(value));
}

inline void WriteTag(std::string &out, uint32_t field, WireType type)
{
	WriteVarint(out, (uint64_t(field) << 3) | type);
}

} // namespace voiceguard::wire
