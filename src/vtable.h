// Finding and patching engine vtables without SDK class layouts or byte signatures.
#pragma once

#include <string>

namespace voiceguard {

// Primary vtable of `className` in the loaded module `module` ("engine2" -> engine2.dll /
// libengine2.so), found through RTTI (MSVC Complete Object Locator / Itanium typeinfo).
// Returns the address of the first virtual function slot, or nullptr.
void **FindVTable(const char *module, const char *className, std::string &error);

// Same, matching the raw RTTI type name by prefix. Useful for templates such as
// CNetMessagePB<60, CSVCMsg_PeerList, ...> whose full mangled name may change.
void **FindVTableByRttiPrefix(const char *module, const char *msvcPrefix, const char *itaniumPrefix, std::string &error);

// CServerSideClient::ProcessVoiceData: the only slot in [first, last] whose function calls
// the voice broadcast (the function referencing "Sending voice from: %s - playerslot").
// Returns -1 unless exactly one slot matches; `info` explains the result.
int DetectProcessVoiceDataSlot(const char *module, void **vtable, int first, int last, std::string &info);

// CServerSideClient::SendNetMessage: the engine's peer-list builder calls
// client->SendNetMessage(&msg) and then destroys the message, writing `peerListMsgVTable`
// right after the call. Returns -1 unless all such call sites agree.
int DetectSendNetMessageSlot(const char *module, void **peerListMsgVTable, std::string &info);

// True if `address` is inside an executable section of `module`.
bool IsCodeInModule(const char *module, const void *address);

// Replaces one vtable entry and restores it on Uninstall().
class VTableHook
{
public:
	bool Install(void **vtable, int slot, void *detour, std::string &error);
	bool Uninstall(std::string &error);

	bool IsInstalled() const { return m_VTable != nullptr; }
	// False if another plugin hooked the same slot after us (we must not unload then).
	bool IsOutermost() const;
	int Slot() const { return m_Slot; }

	template <typename Fn>
	Fn Original() const { return reinterpret_cast<Fn>(m_Original); }

private:
	void **m_VTable = nullptr;
	int m_Slot = -1;
	void *m_Detour = nullptr;
	void *m_Original = nullptr;
};

} // namespace voiceguard
