#include "client_queue_model.h"

#include <algorithm>

namespace voiceguard {

void ClientQueueModel::PlayFront(size_t count)
{
	if (count == 0)
		return;

	// The stream state follows the last entry played.
	const Entry &last = m_Queue[count - 1];
	if (last.section > m_Section || (last.section == m_Section && last.seq > m_LastSeq))
	{
		m_Section = last.section;
		m_LastSeq = last.seq;
		m_Expected = last.seq + last.len;
	}
	m_Queue.erase(m_Queue.begin(), m_Queue.begin() + ptrdiff_t(count));
}

void ClientQueueModel::Flush(double olderThan)
{
	size_t count = 0;
	while (count < m_Queue.size() && m_Queue[count].time <= olderThan)
		++count;
	PlayFront(count);
}

Verdict ClientQueueModel::Process(uint32_t section, uint32_t seq, uint32_t len, double now, const Config &cfg,
                                  const char **reason)
{
	*reason = "";

	// A client creates a zeroed stream for a new sender, so a first packet behaves like one
	// arriving after a long silence.
	const bool silent = !m_HasStream || (now - m_LastTime) >= cfg.client_reset_time;
	const int32_t sectionDelta = int32_t(section - m_Section); // signed, like the client

	// 1) Decide without touching the state.
	size_t playedBySectionChange = 0; // a newer section first plays every entry of older sections
	uint32_t expected = m_Expected;
	if (sectionDelta < 0)
	{
		if (!silent)
		{
			*reason = "older section";
			return Verdict::DropStale;
		}
	}
	else if (sectionDelta > 0)
	{
		while (playedBySectionChange < m_Queue.size() && m_Queue[playedBySectionChange].section < section)
			++playedBySectionChange;
		expected = 0;
	}
	else if (seq < expected && !silent)
	{
		*reason = "sequence already played";
		return Verdict::DropStale;
	}

	const Entry entry{section, seq, len, now};
	const bool playsImmediately = seq == expected || cfg.client_wait_time <= 0.0;
	if (!playsImmediately)
	{
		const auto remaining = m_Queue.begin() + ptrdiff_t(playedBySectionChange);
		const auto it = std::lower_bound(remaining, m_Queue.end(), entry, KeyLess);
		if (it != m_Queue.end() && it->section == section && it->seq == seq)
		{
			*reason = "duplicate sequence";
			return Verdict::DropStale;
		}
		if (m_Queue.size() - playedBySectionChange >= cfg.client_queue_limit)
		{
			*reason = "client reorder queue full";
			return Verdict::DropQueueFull;
		}
	}

	// 2) The message will be forwarded: apply exactly what a client does with it.
	if (sectionDelta > 0)
	{
		PlayFront(playedBySectionChange);
		m_LastSeq = 0;
		m_Expected = 0;
	}
	m_Section = section;
	m_HasStream = true;
	m_LastTime = now;

	if (playsImmediately)
	{
		m_LastSeq = seq;
		m_Expected = seq + len; // 32-bit wrap-around, like the client
	}
	else
	{
		m_Queue.insert(std::lower_bound(m_Queue.begin(), m_Queue.end(), entry, KeyLess), entry);
	}

	// Clients flush entries older than client_wait_time; the model waits longer so it never
	// under-estimates their queue.
	Flush(now - (cfg.client_wait_time + cfg.client_wait_slack));
	return Verdict::Forward;
}

} // namespace voiceguard
