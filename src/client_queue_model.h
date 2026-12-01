#pragma once

#include "config.h"
#include "verdict.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace voiceguard {

// Server-side replica of one client's per-sender voice reorder queue (engine2 0x1EF270 insert,
// 0x1F0140 timed flush, 0x1EFE50 play; see docs/ANALYSIS.md). It tells whether forwarding a
// message would push the receivers' queue past Config::client_queue_limit, the condition that
// ends in the stack overflow.
class ClientQueueModel
{
public:
	// Decides what to do with a message that clients would otherwise accept. Only when the
	// verdict is Verdict::Forward is the model updated, exactly as a client would update it.
	Verdict Process(uint32_t section, uint32_t seq, uint32_t len, double now, const Config &cfg, const char **reason);

	size_t QueueSize() const { return m_Queue.size(); }
	void Reset() { *this = ClientQueueModel{}; }

private:
	struct Entry
	{
		uint32_t section;
		uint32_t seq;
		uint32_t len;
		double time;
	};

	static bool KeyLess(const Entry &a, const Entry &b)
	{
		return a.section != b.section ? a.section < b.section : a.seq < b.seq;
	}

	void PlayFront(size_t count);   // plays the first `count` entries (0x1EFE50)
	void Flush(double olderThan);   // plays entries from the front while they are old enough (0x1F0140)

	bool m_HasStream = false;
	uint32_t m_Section = 0;  // stream + 0x08
	uint32_t m_LastSeq = 0;  // stream + 0x0C
	uint32_t m_Expected = 0; // stream + 0x10
	double m_LastTime = 0.0; // stream + 0x18
	std::vector<Entry> m_Queue; // sorted by (section, seq), unsigned
};

} // namespace voiceguard
