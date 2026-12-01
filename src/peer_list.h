#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace voiceguard {

// svc_PeerList (netmessages.proto):
//   CSVCMsg_PeerList { repeated CMsgServerPeer peer = 1; }
//   CMsgServerPeer   { int32 player_slot = 1; fixed64 steamid = 2; CMsgIPCAddress ipc = 3;
//                      bool they_hear_you = 4; bool you_hear_them = 5; bool is_listenserver_host = 6; }
//
// Clients only accept p2p_Voice from peers flagged audible here, so clearing the two flags
// closes the P2P voice channel the crash is sent through (see docs/ANALYSIS.md).

struct PeerListStats
{
	int peers = 0;   // peers in the list
	int audible = 0; // peers that had they_hear_you or you_hear_them set
};

// Writes to `out` a copy of the serialized peer list with they_hear_you and you_hear_them
// set to false for every peer; every other field is kept. Returns false if `data` is not a
// valid serialized CSVCMsg_PeerList.
bool SilencePeerList(const uint8_t *data, size_t size, std::string &out, PeerListStats &stats);

// Counts the peers that are still audible over P2P. Returns -1 if `data` is not valid.
int CountAudiblePeers(const uint8_t *data, size_t size);

} // namespace voiceguard
