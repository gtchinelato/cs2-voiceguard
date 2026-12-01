// Engine facts the plugin relies on, verified on the current build (Windows engine2.dll and
// Linux libengine2.so; see docs/ANALYSIS.md). Nothing here depends on the SDK's class layouts.
#pragma once

namespace voiceguard {

// Mirror of the engine's CNetMessage vtable: [destructor], AsProto() (returns the protobuf
// object, this + 0x30), AsProto2(), GetNetMessage(), CopyConstruct(), GetMessageId().
// Only used to call into engine objects; never instantiated.
class CNetMessageAbi
{
public:
	virtual ~CNetMessageAbi() = 0;
	virtual void *AsProto() const = 0;
	virtual void *AsProto2() const = 0;
	virtual void *GetNetMessage() const = 0;
	virtual void *CopyConstruct(const void *other) const = 0;
	virtual int GetMessageId() const = 0;
};

constexpr int kMsgClcVoiceData = 22;
constexpr int kMsgSvcPeerList = 60;

// CServerSideClient vtable slots, used if auto-detection fails.
#ifdef _WIN32
constexpr int kVerifiedProcessVoiceDataSlot = 37;
constexpr int kVerifiedSendNetMessageSlot = 15;
#else
constexpr int kVerifiedProcessVoiceDataSlot = 39;
constexpr int kVerifiedSendNetMessageSlot = 16;
#endif

// RTTI names of CNetMessagePB<60, CSVCMsg_PeerList, ...> (prefixes; the template arguments
// after the message class may change).
constexpr const char *kPeerListMsgRttiMsvc = ".?AV?$CNetMessagePB@$0DM@VCSVCMsg_PeerList@@";
constexpr const char *kPeerListMsgRttiItanium = "13CNetMessagePBILi60E16CSVCMsg_PeerList";

// Detours replace member functions; on x64 (MSVC and SysV) `this` is the first argument.
using ProcessVoiceDataFn = bool (*)(void *client, const CNetMessageAbi *msg);
using SendNetMessageFn = bool (*)(void *client, const CNetMessageAbi *msg, int bufferType);

} // namespace voiceguard
