#include "voice_message.h"

#include "protobuf_wire.h"

#include <algorithm>

namespace voiceguard {

namespace {

enum AudioField : uint32_t
{
	kFormat = 1,
	kVoiceData = 2,
	kSequenceBytes = 3,
	kSectionNumber = 4,
	kSampleRate = 5,
	kUncompressedSampleOffset = 6,
	kNumPackets = 7,
	kPacketOffsets = 8,
};

constexpr uint32_t kVoiceDataFieldAudio = 1; // CCLCMsg_VoiceData.audio

constexpr int32_t kFormatSteam = 0;
constexpr int32_t kFormatOpus = 2;
constexpr uint32_t kMaxOpusPacketsPerMessage = 4;

void AddOffset(VoiceInfo &out, uint64_t value)
{
	if (out.packet_offsets.size() < VoiceInfo::kMaxStoredOffsets)
		out.packet_offsets.push_back(uint32_t(value));
	++out.offset_count;
}

// Protobuf semantics: the last value wins for singular scalar fields.
const char *ParseAudio(const uint8_t *data, size_t size, const Config &cfg, VoiceInfo &out)
{
	wire::Reader reader(data, size);
	while (!reader.AtEnd())
	{
		uint32_t field, type;
		if (!reader.ReadTag(field, type))
			return "audio: bad tag";

		if (type == wire::kVarint)
		{
			uint64_t v;
			if (!reader.ReadVarint(v))
				return "audio: bad varint";
			switch (field)
			{
			case kFormat: out.format = int32_t(uint32_t(v)); break;
			case kSequenceBytes: out.sequence_bytes = int32_t(uint32_t(v)); break;
			case kSectionNumber: out.section_number = uint32_t(v); break;
			case kSampleRate: out.sample_rate = uint32_t(v); break;
			case kUncompressedSampleOffset: out.uncompressed_sample_offset = uint32_t(v); break;
			case kNumPackets: out.num_packets = uint32_t(v); break;
			case kPacketOffsets: AddOffset(out, v); break; // unpacked encoding
			default: break;                                // unknown field
			}
			continue;
		}

		if (type == wire::kLengthDelimited && (field == kVoiceData || field == kPacketOffsets))
		{
			const uint8_t *bytes;
			size_t length;
			if (!reader.ReadBytes(bytes, length))
				return "audio: bad length-delimited field";

			if (field == kVoiceData)
			{
				if (length > cfg.max_voice_bytes)
					return "audio: voice_data too large";
				out.voice_bytes = uint32_t(length);
				continue;
			}

			wire::Reader packed(bytes, length); // packed packet_offsets
			while (!packed.AtEnd())
			{
				uint64_t v;
				if (!packed.ReadVarint(v))
					return "audio: bad packet_offsets";
				AddOffset(out, v);
			}
			continue;
		}

		if (!reader.Skip(type))
			return "audio: bad field";
	}
	return nullptr;
}

} // namespace

const char *ParseVoiceMessage(const uint8_t *data, size_t size, const Config &cfg, VoiceInfo &out)
{
	out = VoiceInfo{};
	out.total_bytes = uint32_t(std::min<size_t>(size, UINT32_MAX));
	if (size > cfg.max_message_bytes)
		return "message too large";

	wire::Reader reader(data, size);
	while (!reader.AtEnd())
	{
		uint32_t field, type;
		if (!reader.ReadTag(field, type))
			return "bad tag";

		if (field == kVoiceDataFieldAudio && type == wire::kLengthDelimited)
		{
			const uint8_t *audio;
			size_t length;
			if (!reader.ReadBytes(audio, length))
				return "bad audio";
			out.has_audio = true;
			if (const char *error = ParseAudio(audio, length, cfg, out))
				return error;
			continue;
		}

		if (!reader.Skip(type))
			return "bad field";
	}
	return nullptr;
}

const char *ClientRejects(const VoiceInfo &info)
{
	switch (info.sample_rate)
	{
	case 8000: case 16000: case 24000: case 44100: case 48000: case 96000: break;
	default: return "sample_rate not accepted by clients";
	}

	if (info.format == kFormatSteam)
		return nullptr;
	if (info.format != kFormatOpus)
		return "format not accepted by clients";

	const uint32_t packets = info.num_packets;
	if (packets > info.offset_count)
		return "num_packets > packet_offsets";
	if (packets >= info.voice_bytes)
		return "num_packets >= voice_data size";
	if (packets > kMaxOpusPacketsPerMessage)
		return "num_packets > 4";

	uint32_t previous = 0;
	for (uint32_t i = 0; i < packets; ++i)
	{
		const uint32_t offset = info.packet_offsets[i];
		if (offset < previous)
			return "packet_offsets not ascending";
		if (offset > info.voice_bytes)
			return "packet_offset beyond voice_data";
		previous = offset;
	}
	return nullptr;
}

} // namespace voiceguard
