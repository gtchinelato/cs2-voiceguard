#pragma once

#include <cstdint>
#include <string>

namespace voiceguard {

// Bump when keys are added, renamed or change meaning; older files produce a warning.
constexpr int kConfigVersion = 2;

// Settings from addons/voiceguard/voiceguard.cfg. Defaults are the recommended values.
struct Config
{
	bool enabled = true;
	bool log_only = false; // never drop, only log what would be dropped

	// P2P voice (the actual crash vector): clear they_hear_you/you_hear_them in svc_PeerList.
	bool block_p2p_voice = true;

	// Server-side replica of the clients' voice reorder queue.
	uint32_t client_queue_limit = 128; // the client patch uses 256; stay well below it
	double client_wait_time = 0.5;     // voice_sequence_maximum_wait_time default
	double client_wait_slack = 0.25;   // extra margin: the model drains later than a real client
	double client_reset_time = 10.0;   // clients accept "old" packets after 10 s of silence

	// Hard limits.
	uint32_t max_message_bytes = 32768;
	uint32_t max_voice_bytes = 16384;

	// Per-player flood limit (token bucket).
	double msgs_per_sec = 128.0;
	double msgs_burst = 128.0;

	// Punishment (0 = never kick).
	uint32_t kick_after_drops = 0; // kick after N drops within kick_window_sec (stale drops don't count)
	double kick_window_sec = 10.0;

	// Logging.
	double log_interval_sec = 5.0; // at most one drop line per player per interval
	bool debug = false;            // print every voice message

	// Engine layout overrides; only needed if auto-detection fails after a CS2 update.
	int voice_index_override = -1; // CServerSideClient::ProcessVoiceData vtable slot
	int send_index_override = -1;  // CServerSideClient::SendNetMessage vtable slot
	int client_slot_offset = 0x48; // CServerSideClient::m_nClientSlot

	int config_version = kConfigVersion;
};

// Parses "key value" lines (also "key = value"; // and # start comments) into `cfg`.
// Problems (unknown keys, missing values, outdated version) are appended to `warnings`.
void ParseConfig(const std::string &text, Config &cfg, std::string &warnings);

// Sets one setting by name. Returns false if the key does not exist.
bool SetConfigValue(Config &cfg, const std::string &key, const std::string &value);

// One "key value" line per setting, in the same format as the config file.
std::string DescribeConfig(const Config &cfg);

} // namespace voiceguard
