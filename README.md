![Build](https://img.shields.io/github/actions/workflow/status/gtchinelato/cs2-voiceguard/build.yml?branch=main) ![Release](https://img.shields.io/github/v/release/gtchinelato/cs2-voiceguard?cacheSeconds=3600) ![License](https://img.shields.io/github/license/gtchinelato/cs2-voiceguard?cacheSeconds=3600) ![Downloads](https://img.shields.io/github/downloads/gtchinelato/cs2-voiceguard/total?cacheSeconds=3600)

# VoiceGuard (1.1.0)

A Metamod:Source plugin for Counter-Strike 2 servers that blocks the **voice-chat crash exploit**,
which floods other players' voice playback queue until their game crashes with a stack overflow.

It is fully server-side: players don't install anything, and it runs alongside CounterStrikeSharp
and other Metamod plugins.

# Features
- **Blocks the P2P voice channel the crash is sent through.** Every `svc_PeerList` is rewritten so
  clients reject `p2p_Voice` from other players. Normal voice chat is unaffected because it is
  always relayed by the server as well.
- **Filters voice relayed by the server** with a replica of each client's reorder queue, dropping
  anything that would make it grow past a safe limit.
- Drops voice that clients would discard anyway (invalid sample rate or format, inconsistent
  packet offsets, corrupt protobuf), with a per-player rate limit and an optional kick.
- **No signatures or SDK class layouts.** Hook slots are detected from engine code at load time,
  and the plugin disables itself with a console error instead of misbehaving if a game update
  changes them.
- Negligible overhead; per-call cost is shown by `vg_status`.
- Linux and Windows.

# Requirements
- [Metamod:Source](https://www.sourcemm.net/downloads.php?branch=dev) 2.x

# Install
1. Install Metamod:Source.
2. Download the zip for your platform from the [latest release](https://github.com/gtchinelato/cs2-voiceguard/releases/latest).
3. Extract the `addons` folder into your server's `game/csgo/` directory.
4. Edit the config to your liking: `addons/voiceguard/voiceguard.cfg`.
5. Restart the server. The console should show:
   ```
   [VoiceGuard] hooked CServerSideClient::ProcessVoiceData (slot 39): voice filter active.
   [VoiceGuard] hooked CServerSideClient::SendNetMessage (slot 16): P2P voice guard active.
   ```

> **Note:** load the plugin at server start. The peer list is sent when a player connects, so
> players who joined before the plugin was loaded stay unprotected until they reconnect.

# Config
Located at `addons/voiceguard/voiceguard.cfg`. Reload it after editing with `vg_reload`.

```
enabled                 1       // master switch
log_only                0       // 1 = only log what would be dropped, never drop

block_p2p_voice         1       // clear the P2P hearing flags in svc_PeerList (the main protection)

client_queue_limit      128     // drop server-relayed voice that would grow a client's queue past this
client_wait_time        0.5     // clients' voice_sequence_maximum_wait_time
client_wait_slack       0.25    // safety margin added to client_wait_time
client_reset_time       10      // seconds of silence after which clients accept "old" packets again

max_message_bytes       32768   // hard limit for a voice message
max_voice_bytes         16384   // hard limit for its audio payload

msgs_per_sec            128     // per-player voice message rate limit
msgs_burst              128

kick_after_drops        0       // kick after N dropped messages within kick_window_sec (0 = never)
kick_window_sec         10

log_interval_sec        5       // at most one drop line per player per interval
debug                   0       // print every voice message (never on a live server)

voice_index_override    -1      // engine layout overrides; leave at -1 unless the console asks
send_index_override     -1
client_slot_offset      0x48

config_version          2       // do not change
```

# Commands
| Command | Description |
|---|---|
| `vg_status` | Hook state, voice and P2P guard counters, per-call cost |
| `vg_config` | Prints the active settings |
| `vg_set <key> <value>` | Changes a setting **on the fly**. Not saved: reset by `vg_reload` or a restart |
| `vg_reload` | Reloads `voiceguard.cfg` |

# How it works
The exploit sends crafted `p2p_Voice` messages straight to other players over Steam P2P. Each one
lands in the victim's per-sender voice reorder queue in `engine2`, with sequence numbers chosen so
the queue never drains, until a per-call `alloca` proportional to its size overflows the stack.
Clients only accept P2P voice from peers the server marks as audible, which is what VoiceGuard
switches off. The full analysis is in [docs/ANALYSIS.md](docs/ANALYSIS.md).

# Troubleshooting after a CS2 update
| Console message | Action |
|---|---|
| `slot N received message M instead of clc_VoiceData` | The voice filter disabled itself. Set `voice_index_override` or update the plugin. |
| `SendNetMessage: detection failed` | The verified slot is used. Check that `peers silenced` in `vg_status` increases when players connect; otherwise set `send_index_override`. |
| `RTTI for CServerSideClient not found` | The engine changed; the plugin needs an update. |

# Building
Every push is built by [GitHub Actions](.github/workflows/build.yml): Linux in the Steam Runtime
*sniper* SDK container that CS2 servers target, and Windows with MSVC. Bumping `VG_VERSION` in
`src/plugin.h` on `main` publishes a release.

Locally you need [AMBuild](https://github.com/alliedmodders/ambuild),
[metamod-source](https://github.com/alliedmodders/metamod-source) (with submodules) and
[s2sdk](https://github.com/alliedmodders/s2sdk) (branch `cs2`, cloned as `hl2sdk-cs2`):

```bash
mkdir build && cd build
python3 ../configure.py --enable-optimize --sdks cs2 --targets x86_64 \
  --mms_path ../../deps/mmsource --hl2sdk-root ../../deps \
  --hl2sdk-manifests ../../deps/mmsource/hl2sdk-manifests
ambuild
```

On Windows, `scripts\build-windows.cmd` does the same (`VG_DEPS` = dependency folder). Unit tests
need no SDK:

```bash
g++ -std=c++17 -Isrc -o vg_tests tests/tests.cpp \
  src/config.cpp src/voice_message.cpp src/client_queue_model.cpp src/peer_list.cpp && ./vg_tests
```

# Credits
- [Metamod:Source](https://www.sourcemm.net/), [s2sdk](https://github.com/alliedmodders/s2sdk) and [AMBuild](https://github.com/alliedmodders/ambuild) by AlliedModders

# License
[MIT](LICENSE)
