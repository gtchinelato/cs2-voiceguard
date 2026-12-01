#pragma once

#include <ISmmPlugin.h>
#include <engine2/isource2server.h>
#include <engine2/ivengineserver2.h>

#define VG_NAME "VoiceGuard"
#define VG_VERSION "1.1.0"

class VoiceGuardPlugin : public ISmmPlugin, public IMetamodListener
{
public:
	VoiceGuardPlugin();

	bool Load(PluginId id, ISmmAPI *ismm, char *error, size_t maxlen, bool late) override;
	bool Unload(char *error, size_t maxlen) override;

	const char *GetAuthor() override { return "gtchinelato"; }
	const char *GetName() override { return VG_NAME; }
	const char *GetDescription() override { return "Blocks the CS2 voice crash (P2P voice + server-relayed voice)"; }
	const char *GetURL() override { return "https://github.com/gtchinelato/cs2-voiceguard"; }
	const char *GetLicense() override { return "MIT"; }
	const char *GetVersion() override { return VG_VERSION; }
	const char *GetDate() override { return __DATE__; }
	const char *GetLogTag() override { return "VOICEGUARD"; }

private:
	KHook::Return<void> Hook_GameFrame(IServerGameDLL *, bool simulating, bool firstTick, bool lastTick);
	KHook::Return<void> Hook_ClientDisconnect(IServerGameClients *, CPlayerSlot slot, ENetworkDisconnectionReason reason,
	                                          const char *name, uint64 xuid, const char *networkId);

	KHook::Virtual<IServerGameDLL, void, bool, bool, bool> m_GameFrame;
	KHook::Virtual<IServerGameClients, void, CPlayerSlot, ENetworkDisconnectionReason, const char *, uint64, const char *>
		m_ClientDisconnect;
};

extern VoiceGuardPlugin g_VoiceGuard;

PLUGIN_GLOBALVARS();
