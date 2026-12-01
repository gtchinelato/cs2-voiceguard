#pragma once

#include "config.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace voiceguard {

// The CMsgVoiceAudio fields of a CCLCMsg_VoiceData (netmessages.proto):
//   CCLCMsg_VoiceData { CMsgVoiceAudio audio = 1; fixed64 xuid = 2; uint32 tick = 3; }
//   CMsgVoiceAudio    { VoiceDataFormat_t format = 1; bytes voice_data = 2; int32 sequence_bytes = 3;
//                       uint32 section_number = 4; uint32 sample_rate = 5;
//                       uint32 uncompressed_sample_offset = 6; uint32 num_packets = 7;
//                       repeated uint32 packet_offsets = 8; float voice_level = 9; }
struct VoiceInfo
{
	static constexpr size_t kMaxStoredOffsets = 64;

	uint32_t total_bytes = 0;
	bool has_audio = false;

	int32_t format = 0; // VOICEDATA_FORMAT_STEAM by default
	uint32_t voice_bytes = 0;
	int32_t sequence_bytes = 0;
	uint32_t section_number = 0;
	uint32_t sample_rate = 0;
	uint32_t uncompressed_sample_offset = 0;
	uint32_t num_packets = 0;
	std::vector<uint32_t> packet_offsets; // the first kMaxStoredOffsets values
	uint32_t offset_count = 0;            // the real number of offsets
};

// Parses a serialized CCLCMsg_VoiceData. Returns nullptr on success, otherwise the reason.
const char *ParseVoiceMessage(const uint8_t *data, size_t size, const Config &cfg, VoiceInfo &out);

// The checks client.dll applies before voice reaches its playback queue (see docs/ANALYSIS.md).
// Returns nullptr if clients would accept the message, otherwise the reason they would not.
const char *ClientRejects(const VoiceInfo &info);

} // namespace voiceguard
