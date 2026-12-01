// Unit tests for the SDK-independent parts of VoiceGuard. Build with any C++17 compiler:
//   g++ -std=c++17 -Isrc tests/tests.cpp src/config.cpp src/voice_message.cpp src/client_queue_model.cpp src/peer_list.cpp
#include "client_queue_model.h"
#include "config.h"
#include "peer_list.h"
#include "rate_limiter.h"
#include "voice_message.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace voiceguard;

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                     \
	do                                                                  \
	{                                                                   \
		++g_checks;                                                     \
		if (!(cond))                                                    \
		{                                                               \
			std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
			++g_failures;                                               \
		}                                                               \
	} while (0)

struct Pb
{
	std::string b;
	Pb &Varint(uint64_t v)
	{
		while (v >= 0x80)
		{
			b.push_back(char(uint8_t(v) | 0x80));
			v >>= 7;
		}
		b.push_back(char(v));
		return *this;
	}
	Pb &Tag(uint32_t f, uint32_t wt) { return Varint((uint64_t(f) << 3) | wt); }
	Pb &U(uint32_t f, uint64_t v) { return Tag(f, 0).Varint(v); }
	Pb &Bytes(uint32_t f, const std::string &s)
	{
		Tag(f, 2).Varint(s.size());
		b += s;
		return *this;
	}
	Pb &Fixed64(uint32_t f, uint64_t v)
	{
		Tag(f, 1);
		for (int i = 0; i < 8; ++i)
			b.push_back(char(uint8_t(v >> (8 * i))));
		return *this;
	}
	Pb &Float(uint32_t f, float x)
	{
		Tag(f, 5);
		uint32_t u;
		std::memcpy(&u, &x, 4);
		for (int i = 0; i < 4; ++i)
			b.push_back(char(uint8_t(u >> (8 * i))));
		return *this;
	}
	Pb &Packed(uint32_t f, const std::vector<uint32_t> &vals)
	{
		Pb in;
		for (uint32_t v : vals)
			in.Varint(v);
		return Bytes(f, in.b);
	}
};

// A message as a legit CS2 client sends it (OPUS, 24 kHz).
std::string Voice(uint32_t section, int32_t seq, uint32_t len = 120, uint32_t packets = 2, uint32_t rate = 24000,
                  uint32_t format = 2)
{
	Pb a;
	a.U(1, format);
	a.Bytes(2, std::string(len, '\x42'));
	a.U(3, uint64_t(int64_t(seq)));
	a.U(4, section);
	a.U(5, rate);
	a.U(6, 4800);
	a.U(7, packets);
	std::vector<uint32_t> offs;
	for (uint32_t i = 0; i < packets; ++i)
		offs.push_back(i * (len / (packets ? packets : 1)));
	a.Packed(8, offs);
	a.Float(9, 0.3f);
	Pb m;
	m.Bytes(1, a.b);
	m.Fixed64(2, 76561198000000001ull);
	m.U(3, 1234);
	return m.b;
}

const char *Parse(const std::string &wire, VoiceInfo &info, const Config &cfg = Config{})
{
	return ParseVoiceMessage(reinterpret_cast<const uint8_t *>(wire.data()), wire.size(), cfg, info);
}

const char *Rejects(const std::string &wire)
{
	VoiceInfo info;
	if (const char *e = Parse(wire, info))
		return e;
	return ClientRejects(info);
}

void TestParserAndClientChecks()
{
	VoiceInfo info;
	CHECK(Parse(Voice(3, 960, 100, 2), info) == nullptr);
	CHECK(info.has_audio && info.section_number == 3 && info.sequence_bytes == 960 && info.voice_bytes == 100);
	CHECK(info.num_packets == 2 && info.offset_count == 2 && info.sample_rate == 24000 && info.format == 2);
	CHECK(ClientRejects(info) == nullptr);

	CHECK(Rejects(Voice(1, 0, 100, 4)) == nullptr);           // 4 packets is the client maximum
	CHECK(Rejects(Voice(1, 0, 100, 5)) != nullptr);           // > 4
	CHECK(Rejects(Voice(1, 0, 4, 4)) != nullptr);             // num_packets >= voice size
	CHECK(Rejects(Voice(1, 0, 100, 1, 44100)) == nullptr);
	CHECK(Rejects(Voice(1, 0, 100, 1, 22050)) != nullptr);    // sample rate not whitelisted
	CHECK(Rejects(Voice(1, 0, 100, 1, 0)) != nullptr);        // missing sample rate
	CHECK(Rejects(Voice(1, 0, 100, 1, 24000, 1)) != nullptr); // ENGINE format is not played
	CHECK(Rejects(Voice(1, 0, 100, 0, 24000, 0)) == nullptr); // STEAM format

	{ // offsets beyond data / descending
		Pb a;
		a.U(1, 2).Bytes(2, std::string(50, 'x')).U(5, 24000).U(7, 2).Packed(8, {0, 60});
		Pb m;
		m.Bytes(1, a.b);
		CHECK(Rejects(m.b) != nullptr);
		Pb a2;
		a2.U(1, 2).Bytes(2, std::string(50, 'x')).U(5, 24000).U(7, 2).Packed(8, {30, 10});
		Pb m2;
		m2.Bytes(1, a2.b);
		CHECK(Rejects(m2.b) != nullptr);
		Pb a3; // unpacked offsets are accepted
		a3.U(1, 2).Bytes(2, std::string(50, 'x')).U(5, 24000).U(7, 2).U(8, 0).U(8, 25);
		Pb m3;
		m3.Bytes(1, a3.b);
		CHECK(Rejects(m3.b) == nullptr);
	}
	{ // truncated / garbage
		std::string w = Voice(1, 0);
		w.resize(w.size() / 2); // cut inside the audio sub-message
		CHECK(Parse(w, info) != nullptr);
		std::string junk(100, '\xFF');
		CHECK(Parse(junk, info) != nullptr);
	}
	{ // voice data over the hard limit
		CHECK(Parse(Voice(1, 0, 20000, 1), info) != nullptr);
	}
	{ // no audio
		Pb m;
		m.Fixed64(2, 1);
		CHECK(Parse(m.b, info) == nullptr && !info.has_audio);
	}
}

Config Cfg()
{
	Config c;
	c.client_queue_limit = 128;
	c.client_wait_time = 0.5;
	c.client_wait_slack = 0.25;
	return c;
}

void TestLegitStreams()
{
	const Config cfg = Cfg();
	const char *why;

	{ // contiguous talk spurts, new section each spurt: never queued, never dropped
		ClientQueueModel m;
		double t = 100.0;
		int forwarded = 0, total = 0;
		for (uint32_t section = 1; section <= 5; ++section)
		{
			uint32_t seq = 0;
			for (int i = 0; i < 200; ++i, t += 0.02, ++total)
			{
				uint32_t len = 80 + (i % 7) * 10;
				if (m.Process(section, seq, len, t, cfg, &why) == Verdict::Forward)
					++forwarded;
				seq += len;
				CHECK(m.QueueSize() == 0);
			}
			t += 2.0; // silence between spurts
		}
		CHECK(forwarded == total);
	}
	{ // packet loss creates gaps: client queues until the wait time, but nothing is dropped
		ClientQueueModel m;
		double t = 100.0;
		uint32_t seq = 0;
		size_t maxQueue = 0;
		int dropped = 0;
		for (int i = 0; i < 2000; ++i, t += 0.02)
		{
			uint32_t len = 100;
			bool lost = (i % 37) == 5; // ~3% loss client->server
			if (!lost && m.Process(7, seq, len, t, cfg, &why) != Verdict::Forward)
				++dropped;
			seq += len;
			maxQueue = std::max(maxQueue, m.QueueSize());
		}
		CHECK(dropped == 0);
		CHECK(maxQueue <= 45); // ~ (0.5 + 0.25 s) * 50 msg/s
		std::printf("  legit with 3%% loss: max modelled client queue %zu, dropped %d\n", maxQueue, dropped);
	}
	{ // first packet of a sender with a huge section/sequence (client starts at 0/0): accepted
		ClientQueueModel m;
		CHECK(m.Process(123456, 99999, 100, 50.0, cfg, &why) == Verdict::Forward);
		CHECK(m.Process(123456, 100099, 100, 50.02, cfg, &why) == Verdict::Forward);
	}
	{ // section going back is accepted after 10 s of silence (client does the same)
		ClientQueueModel m;
		CHECK(m.Process(10, 0, 100, 10.0, cfg, &why) == Verdict::Forward);
		CHECK(m.Process(9, 0, 100, 11.0, cfg, &why) == Verdict::DropStale);
		CHECK(m.Process(9, 0, 100, 21.5, cfg, &why) == Verdict::Forward);
	}
}

void TestAttacks()
{
	const char *why;

	{ // Same section, sequence ahead of expected and decreasing: the newest entry is always at
	  // the front of the client queue, so it is never drained.
		Config unlimited = Cfg();
		unlimited.client_queue_limit = 0xFFFFFFFFu;
		ClientQueueModel vulnerable;
		ClientQueueModel guarded;
		const Config cfg = Cfg();
		double t = 100.0;
		int queueDrops = 0;
		for (int i = 0; i < 20000; ++i, t += 0.001)
		{
			uint32_t seq = 2000000000u - uint32_t(i) * 10u;
			vulnerable.Process(1, seq, 5, t, unlimited, &why);
			if (guarded.Process(1, seq, 5, t, cfg, &why) != Verdict::Forward)
				++queueDrops;
		}
		std::printf("  attack (20000 msgs): unguarded client queue %zu, guarded %zu, dropped %d\n", vulnerable.QueueSize(),
		            guarded.QueueSize(), queueDrops);
		CHECK(vulnerable.QueueSize() == 20000); // reproduces the bug: grows without bound
		CHECK(guarded.QueueSize() <= cfg.client_queue_limit);
		CHECK(queueDrops > 19000);
	}
	{ // random keys in the same section
		ClientQueueModel m;
		const Config cfg = Cfg();
		uint32_t x = 12345;
		size_t maxQ = 0;
		for (int i = 0; i < 50000; ++i)
		{
			x = x * 1103515245u + 12345u;
			m.Process(1, x | 1u, 3, 100.0 + i * 0.0005, cfg, &why);
			maxQ = std::max(maxQ, m.QueueSize());
		}
		CHECK(maxQ <= cfg.client_queue_limit);
	}
	{ // gaps with increasing keys at a very high rate: bounded by the limit too
		ClientQueueModel m;
		const Config cfg = Cfg();
		size_t maxQ = 0;
		for (int i = 0; i < 50000; ++i)
		{
			m.Process(1, 1000u + uint32_t(i) * 100u, 10, 100.0 + i * 0.0001, cfg, &why);
			maxQ = std::max(maxQ, m.QueueSize());
		}
		CHECK(maxQ <= cfg.client_queue_limit);
	}
	{ // section games: alternating/wrapping sections cannot grow the queue past the limit
		ClientQueueModel m;
		const Config cfg = Cfg();
		size_t maxQ = 0;
		for (int i = 0; i < 50000; ++i)
		{
			uint32_t section = (i % 3 == 0) ? 0x80000000u + uint32_t(i) : uint32_t(i);
			m.Process(section, 0xFFFFFF00u - uint32_t(i), 10, 100.0 + i * 0.0001, cfg, &why);
			maxQ = std::max(maxQ, m.QueueSize());
		}
		CHECK(maxQ <= cfg.client_queue_limit);
	}
	{ // wrap-around of sequence + length (32-bit like the client)
		ClientQueueModel m;
		const Config cfg = Cfg();
		CHECK(m.Process(1, 0xFFFFFFF0u, 0x20, 100.0, cfg, &why) == Verdict::Forward);
		CHECK(m.Process(1, 0x10u, 0x20, 100.01, cfg, &why) == Verdict::Forward); // client's expected wrapped to 0x10
	}
	{ // duplicates are never forwarded twice into the queue
		ClientQueueModel m;
		const Config cfg = Cfg();
		CHECK(m.Process(1, 0, 10, 100.0, cfg, &why) == Verdict::Forward);
		CHECK(m.Process(1, 500, 10, 100.01, cfg, &why) == Verdict::Forward);  // gap -> queued
		CHECK(m.Process(1, 500, 10, 100.02, cfg, &why) == Verdict::DropStale); // same key
		CHECK(m.Process(1, 5, 10, 100.03, cfg, &why) == Verdict::DropStale);   // before expected
	}
}

void TestPeerList()
{
	// CSVCMsg_PeerList with 3 peers as engine2 0xA3700 builds them
	auto peer = [](int32_t slot, uint64_t steamid, bool theyHear, bool youHear, bool host) {
		Pb p;
		p.U(1, uint64_t(int64_t(slot)));
		p.Fixed64(2, steamid);
		p.U(4, theyHear ? 1 : 0);
		p.U(5, youHear ? 1 : 0);
		p.U(6, host ? 1 : 0);
		return p.b;
	};
	Pb list;
	list.Bytes(1, peer(0, 76561198000000002ull, true, true, false));
	list.Bytes(1, peer(1, 76561198000000004ull, true, false, true));
	list.Bytes(1, peer(2, 76561198000000003ull, false, false, false));

	const auto *data = reinterpret_cast<const uint8_t *>(list.b.data());
	CHECK(CountAudiblePeers(data, list.b.size()) == 2);

	std::string out;
	PeerListStats stats;
	CHECK(SilencePeerList(data, list.b.size(), out, stats));
	CHECK(stats.peers == 3 && stats.audible == 2);
	CHECK(CountAudiblePeers(reinterpret_cast<const uint8_t *>(out.data()), out.size()) == 0);

	// everything else is preserved: slot, steamid and is_listenserver_host of peer #2
	Pb p2;
	p2.U(1, 1).Fixed64(2, 76561198000000004ull).U(6, 1).U(4, 0).U(5, 0);
	CHECK(out.find(p2.b) != std::string::npos);

	// idempotent
	std::string out2;
	CHECK(SilencePeerList(reinterpret_cast<const uint8_t *>(out.data()), out.size(), out2, stats));
	CHECK(stats.audible == 0 && out2 == out);

	// garbage is rejected (the plugin then refuses to send the list)
	std::string junk(40, '\xFF');
	CHECK(!SilencePeerList(reinterpret_cast<const uint8_t *>(junk.data()), junk.size(), out, stats));

	// empty list
	CHECK(SilencePeerList(nullptr, 0, out, stats) && stats.peers == 0 && out.empty());
}

void TestRealLegitPattern()
{
	// Captured from a real CS2 client on 2026-12-01: every packet starts a new section with
	// sequence_bytes = 0 (~80 msg/s). Nothing may be dropped or queued.
	const Config cfg = Cfg();
	const char *why;
	ClientQueueModel m;
	int dropped = 0;
	for (uint32_t i = 0; i < 400; ++i)
		if (m.Process(2871 + i, 0, 54 + (i % 30), 100.0 + i * 0.0125, cfg, &why) != Verdict::Forward)
			++dropped;
	CHECK(dropped == 0);
	CHECK(m.QueueSize() == 0);
}

void TestTokenBucketAndConfig()
{
	TokenBucket tb;
	int passed = 0;
	for (int i = 0; i < 1000; ++i)
	{
		if (tb.CanTake(1, 100, 200, i * 0.001))
		{
			tb.Take(1);
			++passed;
		}
	}
	CHECK(passed >= 290 && passed <= 302);

	Config c;
	std::string warn;
	ParseConfig("enabled 0\nlog_only = 1 // c\nclient_queue_limit 64\n# x\nfoo 1\nclient_slot_offset 0x50\n", c, warn);
	CHECK(!c.enabled && c.log_only && c.client_queue_limit == 64 && c.client_slot_offset == 0x50);
	CHECK(warn.find("foo") != std::string::npos);

	Config legacy;
	ParseConfig("vtable_index_override 41\nsend_index_override 17\n", legacy, warn); // 1.0 key name
	CHECK(legacy.voice_index_override == 41 && legacy.send_index_override == 17);
}


void TestShippedConfig()
{
	// The config file shipped in the package must parse cleanly and match the built-in defaults.
	std::ifstream file("configs/voiceguard.cfg");
	CHECK(file.good());
	std::stringstream text;
	text << file.rdbuf();
	Config shipped;
	std::string warnings;
	ParseConfig(text.str(), shipped, warnings);
	CHECK(warnings.empty());
	CHECK(DescribeConfig(shipped) == DescribeConfig(Config{}));

	// vg_set / vg_config
	Config cfg;
	CHECK(SetConfigValue(cfg, "block_p2p_voice", "0") && !cfg.block_p2p_voice);
	CHECK(!SetConfigValue(cfg, "no_such_key", "1"));
	CHECK(DescribeConfig(cfg).find("block_p2p_voice         0") != std::string::npos);
}
} // namespace

int main()
{
	TestParserAndClientChecks();
	TestLegitStreams();
	TestAttacks();
	TestPeerList();
	TestRealLegitPattern();
	TestTokenBucketAndConfig();
	TestShippedConfig();
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
