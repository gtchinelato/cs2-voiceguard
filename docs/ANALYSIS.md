# Analysis

Notes from reverse-engineering CS2 build 1.42.0.1 (14201): client `engine2.dll`
(SHA-256 `c525a3f56b3eb6be6de5efaeb4fed753c11689cc60cf7eb3bfa6e38730611c74`) and the matching
Linux `libengine2.so`. Addresses are RVAs.

## Crash signature

Consistent across three minidumps of crashed clients:

| Property | Value |
|---|---|
| Exception | `0xC00000FD` STACK_OVERFLOW in `__chkstk` (`engine2+0x4AE8F7`) |
| Frame | `engine2+0x1F0140` (timed queue flush) ← `engine2+0x1EF270` (queue insert) |
| Caller of `0x1EF270` | **`client.dll+0xB40943`**, the P2P voice handler (not the server-voice handler at `0xB41608`) |
| Queue size | 120,749 / 120,657 / 120,597 entries → `alloca(4 × n)` ≈ 482 KB on a 512 KB thread stack |
| Sender stream | `section = 1`, random `sequence_bytes`, 24-byte payload per entry |

## Client: voice reorder queue (`engine2`)

`ISoundService` vfunc 23 (`0x1EF270`) receives `(sender key, slot, packet info, data, len, ...)`.
Per sender it keeps `{section (+0x08), last seq (+0x0C), expected seq (+0x10), last time (+0x18),
pending entries (+0x48, 0x48 bytes each)}`.

- `alloca(4 × pending)` on **every** call (also in `0x1F0140` and `0x1EFE50`). This is the overflow.
- `seq == expected` → played immediately, `expected = seq + len`.
- `seq > expected` → inserted into a vector sorted by `(section, seq)` (unsigned).
- `seq < expected`, or an older section → dropped, unless the sender was silent for 10 s.
- Newer section → entries of older sections are played; `expected = 0`.
- `0x1F0140` plays entries older than `voice_sequence_maximum_wait_time` (default 0.5 s)
  **starting at the front and stopping at the first entry that is not old enough**. Random or
  decreasing sequence numbers keep a fresh entry at the front, so the queue never drains.

Legitimate CS2 clients start a new section on every packet with `sequence_bytes = 0`, so normal
voice never queues anything.

## Client: who may feed the queue

- `client.dll` server-voice handler (`"sounds/ServerVoice.vsnd"`): `CSVCMsg_VoiceData` relayed by
  the server. It rejects anything with a `sample_rate` outside {8000, 16000, 24000, 44100, 48000,
  96000}, a format other than STEAM/OPUS, or (OPUS) `num_packets > 4`,
  `num_packets > #packet_offsets`, `num_packets >= len(voice_data)`, or offsets not ascending or
  past the data.
- `client.dll` `0xB40750`, the P2P handler for `CP2P_Voice` received directly from another player
  over Steam networking (`C_ServerPeerGroup`). It looks the sender's SteamID up in the peer list
  and **only accepts the packet if the peer is flagged audible**. It then builds the same packet
  info (`0xB33E60`) and calls the same queue.

Voice is always sent through the server as well. Both paths use the sender's SteamID as the key
and are deduplicated by `(section, seq)`, so P2P is only a redundant copy.

## Server

- `CServerSideClient::ProcessVoiceData`: vtable slot 37 (Windows) / 39 (Linux). It copies
  `CMsgVoiceAudio` verbatim (`Clear` + `MergeFrom`) into the `CSVCMsg_VoiceData` it broadcasts
  (`0xB24B0`, the function that references `"Sending voice from: %s - playerslot"`).
- Peer list builder `0xA3700` (Linux `0x4FC8xx`). For every receiver and peer it fills
  `CMsgServerPeer { player_slot, steamid, they_hear_you = receiver.IsHearingClient(peer),
  you_hear_them = peer.IsHearingClient(receiver), is_listenserver_host }` and sends it with
  `receiver->SendNetMessage(msg, BUF_RELIABLE)`: vtable slot 15 (Windows) / 16 (Linux).
- `CNetMessage` vtable: `[dtor]`, `AsProto()` (returns `this + 0x30`), `AsProto2()`,
  `GetNetMessage()`, `CopyConstruct()`, `GetMessageId()` (22 = `clc_VoiceData`, 60 = `svc_PeerList`).
  `CServerSideClient + 0x48` is the player slot.

The real `CServerSideClient` vtable has one more virtual than the s2sdk header declares, which is
why the plugin detects slots from engine code instead of using `&CServerSideClientBase::...`.

