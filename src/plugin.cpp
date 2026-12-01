// VoiceGuard - Metamod:Source plugin that blocks the CS2 voice crash (see docs/ANALYSIS.md).
//
// Two hooks on CServerSideClient (vtable slots found at runtime, see vtable.h):
//   * SendNetMessage: rewrites every svc_PeerList so no player is audible over P2P. The crash
//     is sent player-to-player as p2p_Voice; clients only accept it from audible peers.
//   * ProcessVoiceData: voice a player sends to the server. A replica of the clients' voice
//     reorder queue drops anything that would make it grow past the limit (the client patch's
//     logic), plus what clients would reject anyway, before the server relays it.

#include "plugin.h"

#include "client_queue_model.h"
#include "config.h"
#include "engine_abi.h"
#include "peer_list.h"
#include "rate_limiter.h"
#include "verdict.h"
#include "voice_message.h"
#include "vtable.h"

#include <google/protobuf/message_lite.h>
#include <icvar.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

VoiceGuardPlugin g_VoiceGuard;
PLUGIN_EXPOSE(VoiceGuardPlugin, g_VoiceGuard);

using namespace voiceguard;

namespace {

constexpr int kMaxSlots = 128;
constexpr int kVoiceSlotSearchFirst = 20; // ProcessVoiceData is searched among these vtable slots
constexpr int kVoiceSlotSearchLast = 70;

IServerGameDLL *g_pServer = nullptr;
IServerGameClients *g_pGameClients = nullptr;
IVEngineServer *g_pEngine = nullptr;

// ---------------------------------------------------------------------------------------------
// Statistics (lock-free; read by vg_status)
// ---------------------------------------------------------------------------------------------

class CostMeter
{
public:
	void Add(std::chrono::nanoseconds elapsed)
	{
		const uint64_t ns = uint64_t(elapsed.count());
		m_Calls.fetch_add(1, std::memory_order_relaxed);
		m_TotalNs.fetch_add(ns, std::memory_order_relaxed);
		uint64_t max = m_MaxNs.load(std::memory_order_relaxed);
		while (ns > max && !m_MaxNs.compare_exchange_weak(max, ns, std::memory_order_relaxed))
		{
		}
	}

	std::string Describe() const
	{
		const uint64_t calls = m_Calls.load();
		if (calls == 0)
			return "no calls yet";
		char text[96];
		std::snprintf(text, sizeof(text), "avg %.2f us, max %.2f us over %llu calls", double(m_TotalNs.load()) / calls / 1000.0,
		              double(m_MaxNs.load()) / 1000.0, (unsigned long long)calls);
		return text;
	}

private:
	std::atomic<uint64_t> m_Calls{0};
	std::atomic<uint64_t> m_TotalNs{0};
	std::atomic<uint64_t> m_MaxNs{0};
};

class ScopedCost
{
public:
	explicit ScopedCost(CostMeter &meter) : m_Meter(meter), m_Start(std::chrono::steady_clock::now()) {}
	~ScopedCost() { m_Meter.Add(std::chrono::steady_clock::now() - m_Start); }

private:
	CostMeter &m_Meter;
	std::chrono::steady_clock::time_point m_Start;
};

struct Stats
{
	std::atomic<uint64_t> verdicts[kVerdictCount]{};
	std::atomic<uint64_t> wouldDrop{0};
	std::atomic<uint64_t> kicks{0};
	std::atomic<uint64_t> peerLists{0};
	std::atomic<uint64_t> peersSilenced{0};
	std::atomic<uint64_t> peerListsWithheld{0};
	CostMeter voiceCost;
	CostMeter peerListCost;
};

Stats g_Stats;

// ---------------------------------------------------------------------------------------------
// Per-player state (guarded by g_Lock)
// ---------------------------------------------------------------------------------------------

struct SenderState
{
	void *client = nullptr; // CServerSideClient that owns this slot
	ClientQueueModel queue;
	TokenBucket rate;
	std::vector<double> dropTimes;
	double lastLogTime = -1e9;
	uint32_t suppressedLogs = 0;
	bool kickQueued = false;

	void Reset() { *this = SenderState{}; }
};

std::mutex g_Lock;
Config g_Config;
SenderState g_Senders[kMaxSlots];
std::vector<int> g_PendingKicks;
std::string g_VoiceWire; // serialization buffer; a global, not thread_local, so the plugin can be unloaded

// ---------------------------------------------------------------------------------------------
// Hooks
// ---------------------------------------------------------------------------------------------

void **g_pClientVTable = nullptr;
VTableHook g_VoiceHook;
VTableHook g_SendHook;
std::atomic<bool> g_bVoiceHookBroken{false};

std::mutex g_PeerListLock;
std::string g_PeerListWire, g_PeerListSilenced; // guarded by g_PeerListLock

double Now()
{
	return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

Config CurrentConfig()
{
	std::lock_guard<std::mutex> lock(g_Lock);
	return g_Config;
}

void LoadConfig()
{
	const std::string path = std::string(g_SMAPI->GetBaseDir()) + "/addons/voiceguard/voiceguard.cfg";
	Config cfg;
	std::ifstream file(path, std::ios::binary);
	if (file)
	{
		std::stringstream text;
		text << file.rdbuf();
		std::string warnings;
		ParseConfig(text.str(), cfg, warnings);
		if (!warnings.empty())
			META_CONPRINTF("[VoiceGuard] warnings in %s:\n%s", path.c_str(), warnings.c_str());
	}
	else
	{
		META_CONPRINTF("[VoiceGuard] %s not found; using defaults.\n", path.c_str());
	}

	std::lock_guard<std::mutex> lock(g_Lock);
	g_Config = cfg;
}

// ---------------------------------------------------------------------------------------------
// Voice sent to the server (ProcessVoiceData)
// ---------------------------------------------------------------------------------------------

int SlotOf(void *client, const Config &cfg)
{
	if (cfg.client_slot_offset < 0 || cfg.client_slot_offset > 0x1000)
		return -1;
	const int slot = *reinterpret_cast<const int *>(static_cast<const uint8_t *>(client) + cfg.client_slot_offset);
	return slot >= 0 && slot < kMaxSlots ? slot : -1;
}

Verdict Classify(SenderState &sender, const VoiceInfo &info, const Config &cfg, double now, const char **reason)
{
	if (!info.has_audio)
	{
		*reason = "no audio";
		return Verdict::DropClientRejects;
	}
	if (const char *rejection = ClientRejects(info))
	{
		*reason = rejection;
		return Verdict::DropClientRejects;
	}
	if (!sender.rate.CanTake(1.0, cfg.msgs_per_sec, cfg.msgs_burst, now))
	{
		*reason = "message rate";
		return Verdict::DropFlood;
	}

	const uint32_t seq = uint32_t(info.sequence_bytes);
	if (!cfg.log_only)
		return sender.queue.Process(info.section_number, seq, info.voice_bytes, now, cfg, reason);

	// log_only: take the verdict from a copy, then advance the real model as if the message
	// was forwarded, because in log_only mode it really is.
	ClientQueueModel probe = sender.queue;
	const Verdict verdict = probe.Process(info.section_number, seq, info.voice_bytes, now, cfg, reason);
	Config unlimited = cfg;
	unlimited.client_queue_limit = UINT32_MAX;
	const char *ignored;
	sender.queue.Process(info.section_number, seq, info.voice_bytes, now, unlimited, &ignored);
	return verdict;
}

void LogDrop(SenderState &sender, int slot, Verdict verdict, const char *reason, const VoiceInfo &info, const Config &cfg,
             double now)
{
	if (now - sender.lastLogTime < cfg.log_interval_sec)
	{
		++sender.suppressedLogs;
		return;
	}
	META_CONPRINTF("[VoiceGuard] %s voice from slot %d: %s (%s) [section=%u seq=%d len=%u format=%d rate=%u "
	               "packets=%u queue=%zu] (+%u similar)\n",
	               cfg.log_only ? "WOULD DROP" : "dropped", slot, VerdictName(verdict), reason, info.section_number,
	               info.sequence_bytes, info.voice_bytes, info.format, info.sample_rate, info.num_packets,
	               sender.queue.QueueSize(), sender.suppressedLogs);
	sender.lastLogTime = now;
	sender.suppressedLogs = 0;
}

void CountTowardsKick(SenderState &sender, int slot, Verdict verdict, const Config &cfg, double now)
{
	if (cfg.kick_after_drops == 0 || verdict == Verdict::DropStale || sender.kickQueued)
		return;

	sender.dropTimes.push_back(now);
	const auto expired = [&](double t) { return now - t > cfg.kick_window_sec; };
	sender.dropTimes.erase(std::remove_if(sender.dropTimes.begin(), sender.dropTimes.end(), expired),
	                       sender.dropTimes.end());
	if (sender.dropTimes.size() >= cfg.kick_after_drops)
	{
		sender.kickQueued = true;
		g_PendingKicks.push_back(slot); // executed in GameFrame, never inside the message handler
	}
}

// Returns true if the message must be dropped (never relayed).
bool ShouldDropVoice(void *client, const CNetMessageAbi *msg)
{
	std::lock_guard<std::mutex> lock(g_Lock);
	const Config &cfg = g_Config;
	if (!cfg.enabled)
		return false;

	const int slot = SlotOf(client, cfg);
	if (slot < 0)
		return false;
	SenderState &sender = g_Senders[slot];
	if (sender.client != client)
	{
		sender.Reset(); // a new player took this slot
		sender.client = client;
	}

	// Read the message through the game's own protobuf object, so the SDK's generated classes
	// never have to match the game's layout.
	const auto *proto = static_cast<const google::protobuf::MessageLite *>(msg->AsProto());
	g_VoiceWire.clear();
	if (!proto || !proto->SerializePartialToString(&g_VoiceWire))
		return false;

	const double now = Now();
	VoiceInfo info;
	const char *reason = ParseVoiceMessage(reinterpret_cast<const uint8_t *>(g_VoiceWire.data()), g_VoiceWire.size(), cfg, info);
	const Verdict verdict = reason ? Verdict::DropMalformed : Classify(sender, info, cfg, now, &reason);

	if (cfg.debug)
		META_CONPRINTF("[VoiceGuard] slot %d section=%u seq=%d len=%u format=%d rate=%u packets=%u offsets=%u -> %s %s "
		               "(queue=%zu)\n",
		               slot, info.section_number, info.sequence_bytes, info.voice_bytes, info.format, info.sample_rate,
		               info.num_packets, info.offset_count, VerdictName(verdict), reason, sender.queue.QueueSize());

	if (verdict == Verdict::Forward)
	{
		sender.rate.Take(1.0);
		++g_Stats.verdicts[size_t(verdict)];
		return false;
	}

	LogDrop(sender, slot, verdict, reason, info, cfg, now);
	if (cfg.log_only)
	{
		sender.rate.Take(1.0);
		++g_Stats.wouldDrop;
		return false;
	}

	++g_Stats.verdicts[size_t(verdict)];
	CountTowardsKick(sender, slot, verdict, cfg, now);
	return true;
}

bool Detour_ProcessVoiceData(void *client, const CNetMessageAbi *msg)
{
	if (!g_bVoiceHookBroken.load(std::memory_order_relaxed))
	{
		// Every handler in this vtable receives a CNetMessage, so the id tells whether we are
		// on the right slot. If not, switch ourselves off instead of misbehaving.
		const int id = msg ? msg->GetMessageId() : -1;
		if (id != kMsgClcVoiceData)
		{
			if (!g_bVoiceHookBroken.exchange(true))
				META_CONPRINTF("[VoiceGuard] ERROR: slot %d received message %d instead of clc_VoiceData (%d); voice "
				               "filter disabled. Set voice_index_override and reload the plugin.\n",
				               g_VoiceHook.Slot(), id, kMsgClcVoiceData);
		}
		else
		{
			ScopedCost cost(g_Stats.voiceCost);
			if (ShouldDropVoice(client, msg))
				return true; // swallowed: never relayed to other players
		}
	}
	return g_VoiceHook.Original<ProcessVoiceDataFn>()(client, msg);
}

// ---------------------------------------------------------------------------------------------
// Peer list sent to each player (SendNetMessage)
// ---------------------------------------------------------------------------------------------

// Clears P2P audibility in an outgoing svc_PeerList, in place. Returns false if that failed.
bool SilencePeerListMessage(const CNetMessageAbi *msg)
{
	auto *proto = static_cast<google::protobuf::MessageLite *>(msg->AsProto());
	if (!proto)
		return false;

	std::lock_guard<std::mutex> lock(g_PeerListLock);
	g_PeerListWire.clear();
	if (!proto->SerializePartialToString(&g_PeerListWire))
		return false;

	PeerListStats peers;
	if (!SilencePeerList(reinterpret_cast<const uint8_t *>(g_PeerListWire.data()), g_PeerListWire.size(),
	                     g_PeerListSilenced, peers))
		return false;
	++g_Stats.peerLists;
	if (peers.audible == 0)
		return true;

	if (!proto->ParsePartialFromString(g_PeerListSilenced))
		return false;

	// Double-check on the game's own object.
	g_PeerListWire.clear();
	if (!proto->SerializePartialToString(&g_PeerListWire) ||
	    CountAudiblePeers(reinterpret_cast<const uint8_t *>(g_PeerListWire.data()), g_PeerListWire.size()) != 0)
		return false;

	g_Stats.peersSilenced += uint64_t(peers.audible);
	return true;
}

bool Detour_SendNetMessage(void *client, const CNetMessageAbi *msg, int bufferType)
{
	if (msg && msg->GetMessageId() == kMsgSvcPeerList)
	{
		const Config cfg = CurrentConfig();
		if (cfg.enabled && cfg.block_p2p_voice)
		{
			ScopedCost cost(g_Stats.peerListCost);
			if (!SilencePeerListMessage(msg))
			{
				// Fail safe: no peer list (no P2P voice at all) is better than an audible one.
				if (g_Stats.peerListsWithheld++ == 0)
					META_CONPRINTF("[VoiceGuard] WARNING: could not rewrite svc_PeerList; withholding it.\n");
				return true;
			}
		}
	}
	return g_SendHook.Original<SendNetMessageFn>()(client, msg, bufferType);
}

// ---------------------------------------------------------------------------------------------
// Installation
// ---------------------------------------------------------------------------------------------

// Picks the slot to hook: the config override, else the detected slot, else the verified one.
int ChooseSlot(const char *function, int override, int detected, const std::string &detectionInfo, int verified)
{
	if (override >= 0)
	{
		META_CONPRINTF("[VoiceGuard] %s: using configured slot %d\n", function, override);
		return override;
	}
	if (detected >= 0)
	{
		META_CONPRINTF("[VoiceGuard] %s: detected %s%s\n", function, detectionInfo.c_str(),
		               detected != verified ? " (differs from the verified slot; game updated?)" : "");
		return detected;
	}
	META_CONPRINTF("[VoiceGuard] %s: detection failed (%s); using verified slot %d\n", function, detectionInfo.c_str(),
	               verified);
	return verified;
}

bool InstallVoiceHook(const Config &cfg, std::string &error)
{
	std::string info;
	const int detected =
		DetectProcessVoiceDataSlot("engine2", g_pClientVTable, kVoiceSlotSearchFirst, kVoiceSlotSearchLast, info);
	const int slot =
		ChooseSlot("ProcessVoiceData", cfg.voice_index_override, detected, info, kVerifiedProcessVoiceDataSlot);

	if (!IsCodeInModule("engine2", g_pClientVTable[slot]))
		META_CONPRINTF("[VoiceGuard] note: slot %d is already hooked by another plugin; chaining.\n", slot);
	if (!g_VoiceHook.Install(g_pClientVTable, slot, reinterpret_cast<void *>(&Detour_ProcessVoiceData), error))
		return false;
	META_CONPRINTF("[VoiceGuard] hooked CServerSideClient::ProcessVoiceData (slot %d): voice filter active.\n", slot);
	return true;
}

// The P2P guard is independent of the voice filter: failing here only logs.
void InstallSendHook(const Config &cfg)
{
	std::string error, info;
	void **peerListVTable = FindVTableByRttiPrefix("engine2", kPeerListMsgRttiMsvc, kPeerListMsgRttiItanium, error);
	const int detected = peerListVTable ? DetectSendNetMessageSlot("engine2", peerListVTable, info) : -1;
	const int slot = ChooseSlot("SendNetMessage", cfg.send_index_override, detected, error + info,
	                            kVerifiedSendNetMessageSlot);

	if (slot == g_VoiceHook.Slot())
	{
		META_CONPRINTF("[VoiceGuard] ERROR: SendNetMessage and ProcessVoiceData resolved to the same slot; P2P guard "
		               "not installed.\n");
		return;
	}
	if (!g_SendHook.Install(g_pClientVTable, slot, reinterpret_cast<void *>(&Detour_SendNetMessage), error))
	{
		META_CONPRINTF("[VoiceGuard] ERROR: could not hook SendNetMessage (%s); P2P guard not installed.\n", error.c_str());
		return;
	}
	META_CONPRINTF("[VoiceGuard] hooked CServerSideClient::SendNetMessage (slot %d): P2P voice guard active.\n", slot);
}

bool InstallHooks(char *error, size_t maxlen)
{
	std::string message;
	g_pClientVTable = FindVTable("engine2", "CServerSideClient", message);
	if (!g_pClientVTable || !InstallVoiceHook(CurrentConfig(), message))
	{
		std::snprintf(error, maxlen, "VoiceGuard: %s", message.c_str());
		return false;
	}
	InstallSendHook(CurrentConfig());
	return true;
}

bool RemoveHooks(char *error, size_t maxlen)
{
	if (!g_VoiceHook.IsOutermost() || !g_SendHook.IsOutermost())
	{
		std::snprintf(error, maxlen, "VoiceGuard: another plugin hooked the same functions after us; unload it first.");
		return false;
	}
	std::string message;
	if (!g_SendHook.Uninstall(message) || !g_VoiceHook.Uninstall(message))
	{
		std::snprintf(error, maxlen, "VoiceGuard: %s", message.c_str());
		return false;
	}
	return true;
}

} // namespace

// ---------------------------------------------------------------------------------------------
// Console commands
// ---------------------------------------------------------------------------------------------

CON_COMMAND_F(vg_status, "VoiceGuard: show counters", FCVAR_NONE)
{
	const Config cfg = CurrentConfig();
	const auto count = [](Verdict v) { return (unsigned long long)g_Stats.verdicts[size_t(v)].load(); };

	META_CONPRINTF("[VoiceGuard] %s | voice filter: %s (slot %d) | forwarded %llu | dropped: queue-attack %llu, stale %llu, "
	               "rejected-by-client %llu, malformed %llu, flood %llu | would-drop %llu | kicks %llu\n",
	               !cfg.enabled ? "DISABLED" : cfg.log_only ? "LOG-ONLY" : "ENABLED",
	               !g_VoiceHook.IsInstalled() ? "NOT INSTALLED" : g_bVoiceHookBroken ? "BROKEN" : "ok", g_VoiceHook.Slot(),
	               count(Verdict::Forward), count(Verdict::DropQueueFull), count(Verdict::DropStale),
	               count(Verdict::DropClientRejects), count(Verdict::DropMalformed), count(Verdict::DropFlood),
	               (unsigned long long)g_Stats.wouldDrop.load(), (unsigned long long)g_Stats.kicks.load());
	META_CONPRINTF("[VoiceGuard] P2P guard: %s (slot %d) | peer lists %llu | peers silenced %llu | withheld %llu\n",
	               !g_SendHook.IsInstalled() ? "NOT INSTALLED" : cfg.enabled && cfg.block_p2p_voice ? "ON" : "OFF",
	               g_SendHook.Slot(), (unsigned long long)g_Stats.peerLists.load(),
	               (unsigned long long)g_Stats.peersSilenced.load(), (unsigned long long)g_Stats.peerListsWithheld.load());
	META_CONPRINTF("[VoiceGuard] cost: voice filter %s | peer list rewrite %s\n", g_Stats.voiceCost.Describe().c_str(),
	               g_Stats.peerListCost.Describe().c_str());

	std::lock_guard<std::mutex> lock(g_Lock);
	for (int slot = 0; slot < kMaxSlots; ++slot)
		if (g_Senders[slot].client && g_Senders[slot].queue.QueueSize() > 0)
			META_CONPRINTF("[VoiceGuard]   slot %d: modelled client queue %zu\n", slot, g_Senders[slot].queue.QueueSize());
}

CON_COMMAND_F(vg_reload, "VoiceGuard: reload addons/voiceguard/voiceguard.cfg", FCVAR_NONE)
{
	LoadConfig();
	META_CONPRINTF("[VoiceGuard] config reloaded (slot overrides apply on plugin reload; toggling block_p2p_voice "
	               "applies to players who connect afterwards).\n");
}

CON_COMMAND_F(vg_set, "VoiceGuard: change a setting until the next reload/restart: vg_set <key> <value>", FCVAR_NONE)
{
	if (args.ArgC() != 3)
	{
		META_CONPRINTF("Usage: vg_set <key> <value>   (not saved; see vg_config for the keys)\n");
		return;
	}
	std::lock_guard<std::mutex> lock(g_Lock);
	if (!SetConfigValue(g_Config, args.Arg(1), args.Arg(2)))
	{
		META_CONPRINTF("[VoiceGuard] unknown setting '%s'\n", args.Arg(1));
		return;
	}
	META_CONPRINTF("[VoiceGuard] %s set to %s (not saved to voiceguard.cfg)\n", args.Arg(1), args.Arg(2));
}

CON_COMMAND_F(vg_config, "VoiceGuard: print the active settings", FCVAR_NONE)
{
	META_CONPRINTF("[VoiceGuard] active settings:\n%s", DescribeConfig(CurrentConfig()).c_str());
}

// ---------------------------------------------------------------------------------------------
// Plugin
// ---------------------------------------------------------------------------------------------

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4355) // KHook stores `this` for later calls; it is not used during construction
#endif
VoiceGuardPlugin::VoiceGuardPlugin()
	: m_GameFrame(&IServerGameDLL::GameFrame, this, nullptr, &VoiceGuardPlugin::Hook_GameFrame),
	  m_ClientDisconnect(&IServerGameClients::ClientDisconnect, this, nullptr, &VoiceGuardPlugin::Hook_ClientDisconnect)
{
}
#ifdef _MSC_VER
#pragma warning(pop)
#endif

bool VoiceGuardPlugin::Load(PluginId id, ISmmAPI *ismm, char *error, size_t maxlen, bool late)
{
	PLUGIN_SAVEVARS();

	ICvar *cvar = nullptr;
	GET_V_IFACE_CURRENT(GetEngineFactory, g_pEngine, IVEngineServer, INTERFACEVERSION_VENGINESERVER);
	GET_V_IFACE_CURRENT(GetEngineFactory, cvar, ICvar, CVAR_INTERFACE_VERSION);
	GET_V_IFACE_ANY(GetServerFactory, g_pServer, IServerGameDLL, INTERFACEVERSION_SERVERGAMEDLL);
	GET_V_IFACE_ANY(GetServerFactory, g_pGameClients, IServerGameClients, INTERFACEVERSION_SERVERGAMECLIENTS);

	g_SMAPI->AddListener(this, this);
	LoadConfig();
	if (!InstallHooks(error, maxlen))
		return false;

	m_GameFrame.Add(g_pServer);
	m_ClientDisconnect.Add(g_pGameClients);

	g_pCVar = cvar;
	META_CONVAR_REGISTER(FCVAR_RELEASE | FCVAR_GAMEDLL);

	if (late)
		META_CONPRINTF("[VoiceGuard] loaded while the server is running: players already connected keep the old "
		               "peer list until they reconnect.\n");
	META_CONPRINTF("[VoiceGuard] %s loaded.\n", VG_VERSION);
	return true;
}

bool VoiceGuardPlugin::Unload(char *error, size_t maxlen)
{
	if (!RemoveHooks(error, maxlen))
		return false;
	m_GameFrame.Remove(g_pServer);
	m_ClientDisconnect.Remove(g_pGameClients);
	return true;
}

KHook::Return<void> VoiceGuardPlugin::Hook_GameFrame(IServerGameDLL *, bool, bool, bool)
{
	std::vector<int> kicks;
	{
		std::lock_guard<std::mutex> lock(g_Lock);
		if (g_PendingKicks.empty())
			return {KHook::Action::Ignore};
		kicks.swap(g_PendingKicks);
	}
	for (int slot : kicks)
	{
		{
			std::lock_guard<std::mutex> lock(g_Lock);
			if (!g_Senders[slot].kickQueued)
				continue; // the player already left
		}
		META_CONPRINTF("[VoiceGuard] kicking slot %d for malicious voice data\n", slot);
		g_pEngine->DisconnectClient(CPlayerSlot(slot), NETWORK_DISCONNECT_KICKED, "VoiceGuard: invalid voice data");
		++g_Stats.kicks;
	}
	return {KHook::Action::Ignore};
}

KHook::Return<void> VoiceGuardPlugin::Hook_ClientDisconnect(IServerGameClients *, CPlayerSlot slot,
                                                            ENetworkDisconnectionReason, const char *, uint64,
                                                            const char *)
{
	const int index = slot.Get();
	if (index >= 0 && index < kMaxSlots)
	{
		std::lock_guard<std::mutex> lock(g_Lock);
		g_Senders[index].Reset();
	}
	return {KHook::Action::Ignore};
}
