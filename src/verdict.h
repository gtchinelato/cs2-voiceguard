#pragma once

#include <cstddef>

namespace voiceguard {

// What happens to a voice message a player sent to the server.
enum class Verdict
{
	Forward,
	DropMalformed,     // not valid protobuf, or over a hard size limit
	DropClientRejects, // every client would discard it anyway
	DropStale,         // every client would discard it anyway (old section / already played)
	DropQueueFull,     // would grow the clients' reorder queue past the limit: the attack pattern
	DropFlood,         // rate limit

	Count
};

constexpr size_t kVerdictCount = size_t(Verdict::Count);

inline const char *VerdictName(Verdict v)
{
	switch (v)
	{
	case Verdict::Forward: return "forward";
	case Verdict::DropMalformed: return "malformed";
	case Verdict::DropClientRejects: return "rejected-by-client";
	case Verdict::DropStale: return "stale";
	case Verdict::DropQueueFull: return "queue-attack";
	case Verdict::DropFlood: return "flood";
	case Verdict::Count: break;
	}
	return "?";
}

} // namespace voiceguard
