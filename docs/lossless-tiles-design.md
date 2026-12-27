# Multitap Streaming lossless tiles (`tiles-v1`)

## Problem

H.264 (Constrained Baseline, 4:2:0) codes static desktop text and icons lossy.
Progressive refinement (`frame_encode_policy.hpp`) sharpens text, but 4:2:0
still smears ClearType colour fringes and small colourful icons. Goal: moving
content keeps the ordinary video; a region that stays static for a short time
is sent as lossless tiles composited over the decoded video, so a static desktop
becomes pixel-identical to the captured picture. A changed tile hands back to
video before the client shows the newer video frame.

## Why in band

Older relays accept only media kinds 1 (video) and 2 (audio) and drop the Host
channel on anything else (`validMediaEnvelope` in `server/src/relay.mjs`); the
track tunnel (`server/src/track-media.mjs`) and every client gate also require
strictly increasing PTS per track. Broker capabilities and `session.start` are
rebuilt from fixed fields. Therefore:

- tiles ride inside ordinary **kind-1, non-key** media packets, which every
  relay forwards unchanged;
- a tile packet uses `pts = T−1` before the video frame `T` of the same tick
  (the Host emits tiles only while the encoder has no pending input, so no
  older video PTS can follow);
- the opt-in rides in the client's ping nonce, which every relay and Host
  already passes through or answers;
- at most one tile packet per tick per output, adds at most every 50 ms; a
  drops-only packet is tiny.

## Negotiation

- A client whose native engine composites tiles sends its RTT pings as
  `lt1-<n>` instead of `<n>` (`NativeRemoteMedia(losslessTiles: true)`). Hosts
  without tiles just answer the ping; RTT matching is unchanged.
- Host: the worker sets `losslessRequested` when it sees such a ping (track
  sockets deliver pings to the worker); the Session0 service, which answers
  pings itself, forwards `{"type":"stream.lossless","protocol":"tiles-v1"}`
  over the private pipe. The flag lives for the session ID (kept across
  resizes).
- The Host never sends a tile packet without that opt-in. No broker field, no
  relay change.
- Pause: while 마우스 잠금 holds the mouse, the client's pings say `lt0-<n>`
  (one at once at the hand-over and every periodic ping after it), and `lt1-`
  again at the release. The service forwards
  `{"type":"stream.lossless","protocol":"tiles-v1","on":false}` (latest wins in
  the worker's RPC backlog). A Host without pause support reads `lt0-` as a
  plain ping and keeps its tiles.

## Restart after a lost tile packet (tiles-resync-v1)

Over UDP (udp-media-v1) a loss that NACKs cannot repair, or a path switch,
drops every message until the next key frame, tile packets included. The next
tile packet then shows a sequence gap and poisons the client's compositor:
plain video from then on, while the Host still counts every tile present and
sends none again (field case 2026-11-20: one 1920×1080 output, eight
unrepaired losses, a still page with 4:2:0 colour bleed on every coloured
label).

- The Windows engines report `losslessPoisoned` (and `losslessRestarts`) in
  their stats. While it is true the session sends a ping of its own marked
  `lt1-mr<n>` (`lt1-r<n>` without moves): after 3 s, and while the tiles stay
  poisoned each wait doubles up to 60 s. Only an engine that takes a restart
  (`LosslessResyncMedia`) asks; Android's compositor does not.
- Session0 forwards `"resync":true` with the opt-in; the worker's RPC backlog
  keeps it when a later opt-in replaces the pending one (not when a pause does).
  The worker counts the requests per session.
- `Agent::stream` and `TrackSourcePipeline::lossless` start the tile source
  again when that count changes: a new source, whose first packet is number 1
  and which knows no tile on the client.
- The client compositor restarts on a packet numbered 1 when it is poisoned or
  has taken packets before: everything earlier is gone, the new source's tiles
  come as they settle. A GPU output uploads every add of the restarted source
  (`gpu::AcceptTiles`).
- A Host without it reads the plain opt-in and the client stays poisoned, as
  before. Stream statistics: `losslessResyncs`, `losslessRestarts`.

A lost packet that carried drops still shows an old tile over newer video until
the next tile packet arrives (which poisons, then restarts).

## Keeping the tiles through a loss (tiles-keep-v1)

A restart sends every tile again: the whole picture is plain 4:2:0 video until
the tiles settle, and a still page pays its full lossless size once more. Most
losses touch a few tiles (field case 2026-12-07: on a nearly still screen every
unrepaired loss was a tile packet, 17 restarts of the whole picture in one
session). A client that says so keeps every tile the lost packets did not touch.

- Opt-in: a `k` last in the ping mark (`lt1-k<n>`, `lt1-mk<n>`, `lt1-mrk<n>`;
  `LosslessKeepMedia`, the Windows engines). Session0 forwards `"keep":true`
  with the opt-in. A Host without it reads the other marks as before. Android
  and independent outputs (`TrackSourcePipeline`) do not use it.
- What was lost: the client delivers UDP messages in order, so after it gives
  message `lostId` up no later tile packet reaches its compositor until the
  answer. The Host's UDP sender notes the message ID of every tile packet as it
  leaves; a LOSS then names the sequence of the first tile packet with an ID
  from `lostId` on (one past the last sent when there is none; the packet after
  the last that stayed on WebSocket when none left on UDP). The session hears
  it right before the LOSS (`UdpMediaHooks::tilesLost`), the service adds
  `"tiles":N` to `stream.recover`, and the worker hands it to the tile source
  on the tick that answers the LOSS (`LosslessTileSource::lost`).
- The source remembers for every tile the last packet that named it (a drop, an
  add or a move over it). `lost(from)` counts every tile named from `from` on as
  absent, and the packet of that tick drops them on the client with the answer
  frame, which carries their pixels. They come back as they settle.
- That packet is `TSL2`: it says which packet it follows (`base` = `from - 1`),
  and its drops name every tile a packet after `base` touched. The client takes
  it when `base` is not ahead of the last packet it took, whatever it took after
  `base`. It is sent at once, even with nothing to drop, so the next plain
  packet finds no gap.
- The UDP receiver passes a `TSL2` packet on while it waits for the answer (a
  plain tile packet is dropped there as before), and the Host's send queue keeps
  it in front of the answer when the answer replaces what waited.
- The tick that answers a LOSS marks its own packet in any case, also when no
  tile packet was lost (a lost video frame while the picture changes): `TSL2`
  with the packet before it as its base. A plain packet on that tick never
  arrived, and its gap cost the client every tile. With nothing to send that
  tick sends no tile packet.
- Base 0 stands on nothing: the client forgets every tile first. The source
  sends that when `from` reaches back to the packet that last made the client
  forget everything (its first packet, a retirement), and as its first packet
  when it replaces an older source of the same session: for a client that keeps,
  a new source counts on from the last one's sequence, so a packet of an older
  source can never pass for one of the newer.
- Everything else falls back to the restart above: a `TSL2` packet that is lost
  while its answer arrives (the next plain packet shows the gap), a key frame
  wait without a LOSS, a path switch, a LOSS older than the 512 tile packets the
  sender remembers. A poisoned compositor ignores a `TSL2` packet unless its
  base is 0.
- Statistics: the client's `losslessRebases` (packets taken that named an older
  packet than the one before them); the Host's `rebases` (packets sent after a
  loss that named tile packets), `lostTiles` and `forgets` (packets that stood
  on nothing) in `stream.stats.lossless`.
- Synthetic measurement (`MultitapHostLosslessTilesTest`, a still 1920×1080
  picture, the packet of one small change lost): 6 tiles and 54 KB sent again
  and the picture exact with the answer, against 510 tiles, 6.6 MB and 252
  ticks for a restart.
- Open: a `TSL2` packet lost while its answer arrives. The receiver ends its
  wait with the answer and gives the packet before it up at once, without a
  LOSS, so the Host never hears of it. Two ways to close it:
  - The receiver holds the answer until the packet before it is repaired or
    given up, and asks again then. A packet of which no fragment came cannot be
    told from a dropped frame, so this needs a short blind hold.
  - The compositor, at a sequence gap, stops showing its tiles but keeps them,
    and the client says how far it got in its opt-in ping (a mark with its last
    sequence). The Host answers with `lost(that + 1)`: one based packet, and the
    tiles show again. This covers every gap, whatever made it, and holds no
    frame back; it needs the app and the Host both. Preferred.

## Retirement under a running client decoder

The client clears its tiles only with a new engine (epoch, topology, stream-size
change). Whenever tiles stop while the same decoder keeps running — the pause
above, or the capture rebuilt on a new mode of its output
(`capture_follow.hpp`, after which tiles never return in that stream) —
`losslessStreamTick` retires them: one packet that drops EVERY tile index,
due with that tick's video, which is submitted in any case (an IDR after a
follow). The source then knows nothing and keeps its sequence, so a resume
continues on the same decoder. A requested IDR while retired retires again; if
the first packet was lost in the send queue, the sequence gap makes the client
stop compositing tiles.

Independent outputs (tracks-v1, 모든 모니터) do the same per output: the pause
retires every output's tiles, and an output whose capture followed a mode change
retires its own for good while the other keeps them. A retired source frees its
BGRA mirror and previous picture (8.5 + 3.2 MB at 1912×1114) and allocates them
again on its first tick after a resume.

## Host pipeline (per output: `Agent::stream`, `TrackSourcePipeline::State`)

`losslessTick` (`apps/windows_host/src/lossless_tile_source.hpp`, shared by
both paths and the tests): `capture.frame()` → `policy.prepare(nv12, T)` → if
video is submitted, phases 1–3 run on a per-output helper thread **in parallel
with** `encoder.encode(T)` (outputs buffered) → send [tile packet, pts T−1]
then [video, pts T]. Without a submission the phases run inline; a drop then
forces one submission.

- Source of truth: the *composed BGRA at the remote's real (source)
  resolution* (`Capture::visitComposed`), cursor included when the cursor is
  drawn into the video. Unscaled: the WGC staging readback plus the cursor
  patch, exactly what became this tick's NV12. Scaled (encoder smaller than the
  viewport, see below): the unscaled WGC surface the downscaled picture was
  drawn from plus a source-resolution cursor canvas (`CursorComposer`). Scaled
  GDI capture has no unscaled view, so no tiles. The Host keeps a full BGRA
  mirror; change detection is exact (`memcmp` per tile row), so a BGRA change
  too small to show in NV12 is still detected.
- Dirty hint: no new WGC surface frame ⇒ only the previous/current cursor tiles
  can differ ⇒ a static desktop costs no comparison.
- Picture anchor: the NV12 the encoder gets decides as well, so a tile never
  shows other content than the video under it even if the BGRA view or its
  dirty hint were wrong. A tile whose part of the picture changed since the
  previous tick is dropped with that video frame and cannot settle while it
  keeps changing. Unscaled, a tile is added only if its BGRA converts
  (`bgraToNv12`, each 2×2 block on its own) to exactly the picture's bytes
  there. Downscaled, "its part" is the picture pixels whose area-average source
  box lies inside the tile (2 px further in), and a tile is added only if its
  last picture change came with a change of its own BGRA. Unscaled, a picture
  change without a BGRA change, or a refused add, is counted in
  `stream.stats.lossless.mismatches` (cumulative per source; 0 when capture is
  consistent).
- Grid: 64×64 tiles (edge tiles partial), index u16 row-major.
- Phase 1 (before the video decision): compare only tiles the client currently
  shows losslessly. Changed ⇒ *drop*, mirror updated. Drops force a video
  submission on this tick, so a drop always accompanies a decoded frame.
- Phase 2: one packet = drops (applied by the client at decoded pts ≥ T) plus
  adds. Adds need: encoder idle (no pending input), first IDR sent, ≥ 50 ms
  since the last add packet, the tile unchanged for 200 ms (`settleUs`), and a
  token bucket. Its rate is read every tick (`LosslessSettings::
  targetBytesPerSecond`): a fixed-rate session uses the video target
  (`forBitrate`); an automatic-bitrate session uses the part of the target that
  video left unused, at least 0.5 Mbps. Burst = a quarter second of the rate.
  Quiet ticks: packet ≤ 256 KiB, 3 ms encode budget. Ticks whose content
  changed (video encoded in parallel): ≤ 32 KiB, 1 ms, so static regions still
  become lossless while another region moves. An add re-verifies the tile
  against the current composed frame before encoding.
- Phase 3 (after the video was queued): compare the remaining dirty tiles to
  keep settle timing; no effect on this tick's video latency.
- Cursor: tiles carry the same composed pixels as the video, so a still cursor
  is exact and a moved cursor's old and new tiles are dropped with the video
  frame that moves it. Never erased or duplicated.

## Wire format (payload of a kind-1, non-key media packet)

```
0  'T''S''L''1'   (H.264 Annex-B payloads start with 0x00)
4  u16 width, u16 height          (source size; = decoder size except in a scaled stream)
8  u32 sequence                   (1, 2, 3… per encoder; a gap poisons the client)
12 u64 dropPts                    (= pts of the video frame that follows)
20 u16 dropCount, u16 addCount
24 u16 drop indices[dropCount]
   adds: {u16 index, u8 codec=1, u8 0, u32 size, size bytes}
```

`'T''S''L''2'` (tiles-keep-v1, only to a client that asked) is the same with one
more field, `24 u32 base`, and the drop indices from byte 28.

Little endian. Tile codec `TQ1` (own implementation: QOI-style byte ops plus a
copy-from-above run; RGB only, alpha = 255 like decoded video). Header-only, no
new dependency (`native/windows_video/lossless_tiles.hpp`, shared by Host and
client, C++17).

## Client compositor (`lossless::Compositor`)

- One per decoder (`RemoteEngine`, and each track in `RemoteTrackDecoder`); a
  new epoch, topology or resize creates a new engine, so everything is cleared.
- Full-frame RGBA lossless layer plus per-tile `present` and `dropAtPts`.
- Tile packet: record drops (pending until a decoded frame with pts ≥
  `dropPts`) and decode adds into the layer. The next decoded frame shows the
  added tiles; when none comes within one picture time they are republished (a
  copy of the latest published frame plus the added tiles), so lossless content
  appears without a new video frame ("Tiles and their picture" below).
- Decoded video frame: apply due drops, then write every present tile over it
  before publication. A stale tile is therefore never composited on the video
  frame that carries its change, nor on any later frame.
- A malformed payload, size mismatch or sequence gap poisons the compositor: no
  tile is composited (plain video), never a stale tile, until the Host's
  restarted source arrives (tiles-resync-v1, above). A `TSL2` packet is the next
  one when its base is not ahead of the last packet taken and its own number is
  (tiles-keep-v1, above). WebSocket media is ordered
  and lossless within an epoch; UDP media is not (a loss NACKs cannot repair
  drops messages until the next key frame), so gaps do occur there.
- Scaled stream (single output only): the first tile packet declares the
  source size, never smaller than the video and bounded by the wire, stride and
  memory checks. While any tile is present every published frame is source
  size: present tiles exact, the rest bilinear-upscaled from the decoded video
  (`native/windows_video/rgba_upscale.hpp`, SSE2, bit-exact to its scalar
  definition). With no tile present the video-size frame is published as
  before. The view sizes its box from `sourceWidth/sourceHeight` and lets
  Flutter scale whatever texture size it gets, so no Dart change is needed.
  Tracks are never scaled (the compositor refuses a different size there).

## Android client

- MediaCodec decodes into a Surface, so there is no CPU frame to write tiles
  into. `AndroidTileRenderer` sits between the decoder and the Flutter
  texture: the decoder renders into the renderer's own SurfaceTexture, and
  each latched frame is drawn into the texture's Surface by one GLES 2 pass
  (video, or the tile's exact pixels where the tile mask says present). Tile
  pixels and the mask go to the GPU only when tiles arrive or change.
- `LosslessTiles.kt` is a line-for-line Kotlin port of the TQ1 decoder and
  the compositor's state (no RGBA layer: the GPU texture is the layer). No
  NDK in the APK. `LosslessTilesTest` decodes payloads made by the C++
  `PayloadBuilder` and compares present tiles and composed pixels with the
  C++ `Compositor` (`apps/windows_client/test/native/lossless_tiles_vectors.cpp`
  writes the fixture, unscaled and scaled-capable compositors over a smaller,
  equal and larger video).
- Drops apply by the latched frame's pts: since Android 6 a rendered output
  buffer carries its presentation time as the SurfaceTexture timestamp.
  `LosslessFrameOrder` checks it against the frames the pacer rendered; any
  other value poisons the tiles (plain video).
- Republish: adds with no video frame behind them (none received and not yet
  latched within 16 ms, three checks) redraw the latched picture with them,
  only when the pacer lets one more frame go to Flutter.
- Each start (and each output of tracks-v1) has its own renderer and
  compositor. A start whose video is the source size draws at that size. A
  downscaled single start (`LosslessOutput`) draws at the source size it
  announced: the Flutter texture's buffers take that size, the video is
  upscaled bilinearly by the GPU (pixel centres aligned) and present tiles are
  exact. Its compositor is scaled-capable; tiles of any other size than the
  renderer draws poison it. The scaled output must fit the memory reserve
  (`AvcStreamSizes.memoryBudget`, with the decoder's own estimate, 16 bytes
  per source pixel for the tile texture and the texture's buffers) and
  `GL_MAX_TEXTURE_SIZE` / `GL_MAX_VIEWPORT_DIMS`; otherwise, for a downscaled
  output of tracks-v1, or without a usable GL context, the start renders
  directly as before. Stats `losslessComposite` says which: the session opts
  in (`lt1-`) only while it is true and pauses (`lt0-`) after an opt-in when
  it turns false. Stats `losslessTexture*` give a source-size texture's
  size; the view keeps the picture's place and input mapping (normalized,
  source coordinates) and only chooses its filter by the texture's real
  pixels.

## Scaled video

The Host encodes a viewport at its own size unless it exceeds the negotiated
codec/decoder limits or the Host's encode budget (`stream_encode_size.hpp`,
`stream_size.hpp`); only then is it downscaled, aspect kept. Tiles support
scaled video so that a static region is pixel-identical at the remote's real
resolution even then.

Measured at a 2948×1112 viewport (`MultitapHostLosslessTilesScaledTest`, 60 Hz,
12 Mbps, Microsoft MFT encoder), video downscaled to 1920×724 versus encoded at
full size:

| | 1920×724 video | | 2948×1112 video | |
|---|---|---|---|---|
| | original | **+ tiles** | original | + tiles |
| desktop static: end PSNR / to pixel-identical | 23.6 dB | **∞ / 300 ms** | 30.1 dB | ∞ / 300 ms |
| page switch static | 19.0 dB | **∞ / 550 ms** | 26.0 dB | ∞ / 550 ms |
| full scroll (moving) | 18.6 dB | 18.6 dB | 25.1 dB | 25.1 dB |
| pane scrolls, rest static: static column exact while moving | no | **yes** | no | yes |
| video bytes desktop / page / pane-scroll phases | 342 K / 703 K / 4.55 M | same | 666 K / 1.51 M / 5.22 M | same |
| tile bytes desktop / page / final settle | — | 399 K / 869 K / 758 K | — | same |
| Host encode CPU per motion frame | 2.45 ms | 2.68 ms | 4.64 ms | 5.09 ms |
| Host encode CPU, whole 13 s run | 964 ms | 1005 ms | 2149 ms | 2301 ms |
| Host tile phases, whole run (parallel to encode) | — | 627 ms | — | 691 ms |
| client compose per decoded frame with tiles | — | ≈ 3.8–4.1 ms (upscale) | — | ≈ 2.4 ms |

With scaled support, static content is pixel-identical either way and the tile
bytes are the same. Encoding at full size buys moving-content quality
(≈ +6.5 dB) for ≈ 2× Host encode CPU and ≈ 2× static video bytes; the scaled
path moves cost to the client (a CPU upscale of ≈ 4 ms per frame at 2948×1112
while tiles are present).

## Measured (synthetic pixels)

`MultitapHostLosslessTilesEncoderTest`: 1920×1080, 60 Hz synthetic clock,
12 Mbps, Microsoft MFT encoder with refinement, client `RemoteDecoder` and
compositor; a GDI-rendered desktop (icons, ClearType labels, a dense coloured
text window) and a text page; WGC-like dirty hints. One run on a busy test VM;
timings vary.

| Scene | Time to pixel-identical | End RGB PSNR original → tiles | Video submits / bytes (original = tiles) | Tile bytes | Host tile CPU |
|---|---|---|---|---|---|
| desktop static 3 s | 250 ms | 29.56 dB → ∞ | 23 / 485,597 | 278,986 | 7.5 ms |
| page switch, static 3 s | 300 ms | 26.01 dB → ∞ | 45 / 1,034,310 | 515,731 | 9.1 ms |
| scroll 3 s (every tick) | — (moving) | 26.0 → 26.8 dB | 180 / 4,953,974 | 696 | 246 ms |
| map pan 3 s (rest of window static) | — | 30.7 → 34.6 dB | 180 / 4,488,157 | 153,580 | 293 ms |
| typing (glyph every 150 ms) | between quiet glyphs | 29.5 dB → ∞ | 40 / 247,860 | 131,167 | 36 ms |
| cursor moving 2 s | — | 29.5 → 75.2 dB | 120 / 147,778 | 33,915 | 232 ms |
| cursor stopped | 200 ms | 29.54 dB → ∞ | 4 / 3,789 | 479 | 3.6 ms |

- Video submissions and bytes are identical to the pipeline without tiles in
  every scene; the encoder never held an input.
- The tile phases lengthened the video path by 6.1 ms in total over 592 frames
  (max 1.8 ms, on motion ticks that also encode adds); encoder wall time rose
  9.6 % from CPU sharing with the helper. The motion-scene CPU above is mostly
  the exact BGRA comparison of lossless tiles (≈ 1.3–1.9 ms per changed 1080p
  tick, off the video path).
- Client: compositing 0.38 ms mean / 1.7 ms max per decoded 1080p frame.
- `RemoteEngine`: pixel-identical texture 250 ms after start and after a page
  change (720p), 350 ms for a 1440×810 source from 960×540 video. Two tracks
  (real clock): both outputs pixel-identical 264 ms after the opt-in, 231 ms
  after a change; no tile packet without opt-in; per-track PTS strictly
  increasing.

`stream.stats.lossless` (single output) and the native `lossless*` counters
report what a real session does.

## Moves: text stays exact while it scrolls (design, 2026-11-18)

Owner decision 2026-11-18 (docs/user-decisions.md): text must stay sharp while the
screen scrolls. Today a scroll changes every tile of the pane on every tick, so
all of them are dropped and the pane is plain video until it stops (scroll scene
above: 26.0 -> 26.8 dB, exactShare 0.00).

Idea: a scroll does not change the content, it moves it. The client already has
the pane in its lossless layer, so the Host sends "these rows moved by dy" and
only the newly exposed strip as pixels.

- **Detection (Host, built):** `ScrollDetector` (`apps/windows_host/src/scroll_detect.hpp`)
  compares the previous composed BGRA (the mirror) with the current one inside the
  changed area. 32-column bands vote for one vertical offset from row signatures.
  The detector finds exact runs of rows by `memcmp` at that offset. A sample
  outside these runs can narrow the initial vote, so the detector checks adjacent
  bands against every row of the final runs, then resolves the last few columns
  one pixel at a time. A move replayed
  on the previous frame plus the strip from the current frame equals the current
  frame inside the rectangle (the test asserts this for every case). Edges need
  not lie on the tile grid. Cost about 3 ms for a full 1080p frame on the test VM,
  on the helper thread.
- **Host pipeline (built, `LosslessSettings::moves`, off until a client asks):**
  in `beforeEncode`, before `compare`. The detector reads the changed box of the
  frame where it lies (no copy when it is one surface). What it returns is cut to
  the longest run of tile rows the client shows losslessly across the pane; the
  Host encodes differences in rectangles of at most 64 x 64. The move and
  corrections inside the overlap (e.g. the highlight under the pointer) must
  fit both the token bucket and `movePacketBytes`. The newly exposed strip
  comes last. If it doesn't fit, the Host omits the entire strip when at least
  half of the pane overlaps. With less overlap it cancels the move.
  The Host shifts its mirror and applies the encoded corrections. For a
  partial move it checks all affected tiles even outside capture dirty hints.
  A tile that differs from the current BGRA or the encoder's picture goes
  back to video. Both compositors shift rows before retiring these drops at
  the same presentation timestamp. This uses the existing tiles-v2 packet.
  - **Rows that are not lossless** (dropped by an earlier fling, or never added):
    while the pane scrolls by at most a tile per tick they come back with the
    tick's video, in whole tile rows, nearest the lossless rows first, as far as
    the bucket allows after a reserve for the next moves. A partial row would be
    dropped on the next tick, so a row that does not fit is taken back.
  - **Something else moves** (a video, a map): after two misses the detector is
    asked less and less often (every 2, 4, ... 30 ticks) until the picture rests
    for six ticks.
  - **Detector:** a scroll that goes on in the same pane votes with four of its
    bands and every third row (0.4 ms at 1080p instead of 2.2 ms for a first look);
    rows that moved together but are parted by at most 96 other rows stay one
    rectangle when each part has rows that really changed.
  - **Measured** (`MultitapHostLosslessTilesEncoderTest --moves`, 1920 x 1080, 4 px
    per tick with a 296 px jump back every 75 ticks): ticks of the scroll that are
    pixel-identical 0 % -> 87 % (the rest are the two jumps and the rows coming
    back after them), the last tick exact, video bytes unchanged, tile bytes
    696 -> 1.70 MB in three seconds, 178 moves, 2 not sent, no tile that differs
    from the encoder's picture, no stale pixel. Tile work beyond the encode
    (it runs beside it) 41 -> 252 ms in total, at most 2.6 ms on a tick. A map
    pan costs 364 -> 384 ms of tile work in 180 ticks. Without `--moves` every
    number equals the release. `MultitapHostLosslessTilesTest` holds the rules:
    every tick of a 60-step scroll with a tinted line and a creeping thumb is
    exact, a page down inside the budget is exact at once, one beyond it is video,
    and the pane is exact again while it still scrolls.
  - **Real screen** (`MultitapHostLosslessTilesTest --screen 720 moves`, 2026-11-18, a test VM at
    1280 x 800, Edge scrolling a Korean and English page with a sticky header, a
    fixed tinted bar and gradient blocks: reading speed, wheel steps, a fling):
    of 574 ticks on which the picture changed 520 were pixel-identical on the
    client, against 0 of 583 without moves; 522 moves, 51 not sent (the fling),
    935 tiles came back while scrolling, no stale pixel on any tick, tile bytes
    4.5 MB against 3.2 MB in 12 s. The probe reads the screen with BitBlt, so it
    says nothing about the capture path or a real session.
- **Opt-in (built):** the client's ping nonce `lt1-m<n>`; a Host without moves
  reads the tiles-v1 opt-in in it. The Host's `stream.stats` lossless block gains
  `moves` (scrolls sent as a move), which the apps report as `losslessMoves`.
- **Wire (built):** the `TSL1` magic stays (many places recognise it). Two new add
  codecs inside it: 2 = move {x, y, width, height, dy}, 3 = rectangle pixels
  {x, y, width, height, TQ1 bytes}. Both apply with the packet's `dropPts`, like
  drops: on the decoded frame that carries the scrolled picture, never earlier.
  An older client would poison on an unknown codec, so the Host sends them only
  to a client that asked (`lt1-m`).
- **Windows client (built):** `lossless::Compositor` queues the two ops with the
  drops, shifts rows of `layer_` in place and decodes the strip when a decoded
  frame reaches `dropPts`; the GPU overlay uploads the tiles they touched again,
  one upload per run of tiles in a row (`gpu::UploadMovedTiles`; WARP smoke test).
- **Android (built):** the Kotlin compositor keeps the pixels of every tile when
  its engine takes moves (one RGBA layer of the source size), applies the queue at
  the latch that maps to `dropPts` and sends the touched tiles to the tile texture
  again with the existing upload, one call per run of tiles in a row. Checked
  against vectors from the shared C++ (`lossless_moves_vectors.txt`). A copy
  inside the GL texture (FBO + `glCopyTexSubImage2D`) would spare the upload; it
  waits for a measurement on a device.
- **Not measured yet:** a real session (capture path, relay, a real GPU, a
  phone); the upload cost per scrolled frame on the clients.

## Tiles and their picture

The Host sends a tick's tile packet (pts T-1) right before its picture (pts T), per output. The two-monitor engine (`RemoteTrackEngine`, one lane per output) used to put every tile packet on a copy of the newest picture at once: a full-picture copy and two GPU waits per tick besides the decode, two publications for one picture. Field records of 2026-11-18 (Windows app 1.1.27) showed what that cost: decoded count twice the encoded count, the lane's queue of 8 full in 52 of 146 half-minute windows (never with one monitor), the relay reader waiting, GPU load two to three times higher.

Since Windows app 1.1.28 a lane holds new tiles for one picture time (`Options::tile_hold_ms`, 16 ms at 60 a second): the next decoded picture of the output carries them; when none comes they are shown alone, several waiting packets as one publication. `track_lanes_smoke` checks it on the CPU and the WARP path; its `--tile-benchmark` on a test VM (WARP, one 1080p output, a tile packet before each picture): publications 479 to 240, lane time per tick 23.6 to 15.5 ms, full-lane offers 403 to 0. Not yet in two-monitor records: Host stage times and stall events (the tracks statistics carry rates only).

The one-monitor engine (`RemoteEngine`) used to wait only for a picture that was queued already, and the picture follows its tiles by some milliseconds: on the hardware path the records show about 90 more publications for every 100 encoded pictures and not one more picture on the screen. It holds new tiles in the same way now (`Options::tile_hold_ms`, the same rule). `lossless_engine_smoke` checks it on the CPU path, WARP and a real card (`tileHold`) and compares it with the order before (`changingPane`: 1920x1080, 120 ticks, 12 new tiles and their picture 4 ms later): publications 240 to 120, worker time per tick 3.0 to 2.5 ms on the CPU path, 7.7 to 6.1 ms on WARP, 2.3 ms either way on an NVIDIA card. Flutter's redraw of the window for every publication is not in these times. In the records: `republishedFrames` and `presentReplaced` fall. What it costs: a small change appears with its tick's picture and no longer the few milliseconds before it, and tiles without a picture (a screen that came to rest) one picture time later.

## Limits

- Photographic content compresses poorly in TQ1 (≈ 3–4 B/px); the token bucket
  bounds the rate, so such screens take seconds to settle.
- Scaled streams cost the client a CPU upscale of the non-lossless area on
  every decoded frame while tiles are present; AVX2 or a GPU overlay could
  reduce it. Flutter's own scaling of the plain video-size frame and the CPU
  bilinear differ slightly in filtering.
- Change detection compares every lossless tile on each tick with a new
  surface frame; WGC dirty regions could reduce that CPU. GDI fallback capture
  has no dirty hint: a full comparison every tick.
- If an add packet were lost, the Host would wrongly believe the tile present:
  harmless (the video shows), never stale.
- BGRA changes too small to show in NV12 force one small extra video frame.
