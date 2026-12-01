#include "config.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace voiceguard {

namespace {

// Every setting, in config-file order. One list drives parsing, `vg_set` and `vg_config`.
#define VG_CONFIG_FIELDS(X) \
	X(enabled)              \
	X(log_only)             \
	X(block_p2p_voice)      \
	X(client_queue_limit)   \
	X(client_wait_time)     \
	X(client_wait_slack)    \
	X(client_reset_time)    \
	X(max_message_bytes)    \
	X(max_voice_bytes)      \
	X(msgs_per_sec)         \
	X(msgs_burst)           \
	X(kick_after_drops)     \
	X(kick_window_sec)      \
	X(log_interval_sec)     \
	X(debug)                \
	X(voice_index_override) \
	X(send_index_override)  \
	X(client_slot_offset)   \
	X(config_version)

std::string Trim(const std::string &s)
{
	const char *whitespace = " \t\r\n\"";
	const size_t first = s.find_first_not_of(whitespace);
	if (first == std::string::npos)
		return {};
	return s.substr(first, s.find_last_not_of(whitespace) - first + 1);
}

void Parse(bool &dst, const std::string &v) { dst = v == "1" || v == "true" || v == "yes" || v == "on"; }
void Parse(int &dst, const std::string &v) { dst = int(std::strtol(v.c_str(), nullptr, 0)); }
void Parse(uint32_t &dst, const std::string &v) { dst = uint32_t(std::strtoul(v.c_str(), nullptr, 0)); }
void Parse(double &dst, const std::string &v) { dst = std::strtod(v.c_str(), nullptr); }

std::string Format(bool v) { return v ? "1" : "0"; }
std::string Format(int v) { return std::to_string(v); }
std::string Format(uint32_t v) { return std::to_string(v); }
std::string Format(double v)
{
	char text[32];
	std::snprintf(text, sizeof(text), "%g", v);
	return text;
}

void Sanitize(Config &cfg)
{
	cfg.msgs_burst = std::max(cfg.msgs_burst, 1.0);
	cfg.client_queue_limit = std::max<uint32_t>(cfg.client_queue_limit, 1);
}

} // namespace

bool SetConfigValue(Config &cfg, const std::string &key, const std::string &value)
{
#define VG_SET(name)              \
	if (key == #name)             \
	{                             \
		Parse(cfg.name, value);   \
		Sanitize(cfg);            \
		return true;              \
	}
	VG_CONFIG_FIELDS(VG_SET)
#undef VG_SET

	if (key == "vtable_index_override") // 1.0 name of voice_index_override
	{
		Parse(cfg.voice_index_override, value);
		return true;
	}
	return false;
}

std::string DescribeConfig(const Config &cfg)
{
	std::string text;
#define VG_DESCRIBE(name)                                                                                  \
	{                                                                                                      \
		const std::string key = #name;                                                                     \
		text += key + std::string(key.size() < 24 ? 24 - key.size() : 1, ' ') + Format(cfg.name) + "\n"; \
	}
	VG_CONFIG_FIELDS(VG_DESCRIBE)
#undef VG_DESCRIBE
	return text;
}

void ParseConfig(const std::string &text, Config &cfg, std::string &warnings)
{
	cfg.config_version = 1; // files written before config_version existed
	std::istringstream in(text);
	std::string line;
	for (int lineNo = 1; std::getline(in, line); ++lineNo)
	{
		for (const char *comment : {"//", "#"})
		{
			const size_t pos = line.find(comment);
			if (pos != std::string::npos)
				line.erase(pos);
		}
		line = Trim(line);
		if (line.empty())
			continue;

		const size_t split = line.find_first_of(" \t=");
		if (split == std::string::npos)
		{
			warnings += "line " + std::to_string(lineNo) + ": missing value for '" + line + "'\n";
			continue;
		}
		const std::string key = Trim(line.substr(0, split));
		std::string value = Trim(line.substr(split + 1));
		if (!value.empty() && value[0] == '=')
			value = Trim(value.substr(1));

		if (!SetConfigValue(cfg, key, value))
			warnings += "line " + std::to_string(lineNo) + ": unknown key '" + key + "'\n";
	}

	if (cfg.config_version < kConfigVersion)
		warnings += "config_version " + std::to_string(cfg.config_version) + " is outdated (current: " +
		            std::to_string(kConfigVersion) + "); missing settings use their defaults. Compare with the "
		            "voiceguard.cfg shipped with this release.\n";
	Sanitize(cfg);
}

} // namespace voiceguard
