# Adaptive streaming bitrate (`bitrate-adaptive-v1`)

With automatic bitrate ("자동", the default for new connections) the Host
follows what the path to the client carries instead of streaming at a fixed
rate. A fixed high rate would only build a queue on a slower path; a fixed low
rate wastes a fast one. The ceiling is the Host's advertised `maxBitrate`
(at most 100 Mbps); a session starts at 20 Mbps.

Wire fields are summarised in
[remote-session-protocol.md](remote-session-protocol.md#adaptive-bitrate).
Code: `apps/windows_host/src/bitrate_controller.hpp` (pure, clock-injected
logic), `bitrate_session.hpp` (glue in the Session0 service),
`server/src/stream-bitrate.mjs` (broker rules) and `StreamOptions.negotiated`
in `apps/windows_client/lib/models/stream_options.dart`.

## Where the signals are

The relay does not pass TCP backpressure from its client leg to the Host leg:
it buffers per client socket and ends the session when that buffer overflows
(`client_backpressure`). The Host's own send queue therefore sees only the
Host→relay leg, which is usually fast. The likely bottleneck (relay→client
Internet path, relay kernel buffers, a home router, a busy client) is visible
only end to end. So:

- **Receiver-measured one-way delay (primary, WSS path).** The client records,
  for each video packet, its 64-bit Host PTS and its local monotonic arrival
  time (taken when the Dart receive loop handles it, so client backlog counts
  too) and sends them every 100 ms as `stream.feedback`
  (`frames:[[pts,arrivalUs],…]` with at most 64 frames, received bytes and the
  interval). The relay validates it, adds its own unsent bytes toward the
  client (`relayQueuedBytes`) and forwards it to the Host.
- **Host send queue (local, immediate).** The service reports the queue depth
  and the oldest packet's age on every enqueue and after every WebSocket
  write, plus the bytes each completed write carried.
- RTT pings stay a display metric; the controller does not use them.

The Host maps each reported PTS to the time its packet entered the send queue,
so `arrival − enqueue` excludes capture and encode time (CPU encoding at 4K
takes tens of milliseconds and is not a network signal). A 10 s windowed
minimum of that value, allowed to rise by at most 2 ms/s (clock drift, route
change) so that a standing queue is not learned, is the baseline; the
remainder is queueing delay anywhere after the encoder. On UDP the baseline
follows a path that became longer at once (path-floor-v1, below).

## Controller

The controller runs in the Session0 service, which owns the broker socket. It
only publishes a target: `ServiceBridge` stores it and its pipe thread forwards
`{type:'stream.bitrate'}` to the interactive worker, never while a resize,
initial or track RPC is reading that pipe. The worker applies it to the live
encoder (no re-initialisation, no IDR) within the geometry floor and the
negotiated ceiling.

- **Burst-aware excess delay.** A virtual queue drains the bytes sent on a
  link 25 % faster than the target (plus measured audio): the delay our own
  burstiness explains (IDR, a page change and its refinement frames). The
  congestion signal is the *excess* over it, as the minimum over each feedback
  interval (a standing queue, CoDel-style), or the relay's queue converted to
  time beyond the virtual queue, whichever is larger.
- **Back off once per event, fast.** Overuse = excess > 30 ms on two
  consecutive intervals while it keeps growing (≥ 90 % of the previous
  interval), or one interval above 400 ms. Then target = min(0.85 × target,
  C × clamp(1 − excess/1 s, 0.4, 0.95) − audio), where C is the rate delivered
  over the last ~200 ms (at least half the ~500 ms rate, since a stall empties
  the former). No second cut while the queue shrinks by ≥ 15 % per interval;
  hold for clamp(excess, 0.3 s, 1 s).
- **Spurious-cut undo.** A link stall looks like a capacity drop for ~150 ms.
  If within 1 s the path delivers ≥ 1.1 × the previous send rate while the
  queue shrinks, the previous target is restored.
- **Application-limited cuts.** When video used < 70 % of the target over the
  last 0.5 s (typing, cursor, small updates), what the path delivered is only
  what was sent, not its capacity. A cut is then × 0.85 only (no C clamp, no
  congestion-rate memory), and if within 3 s the queue drains below 30 ms
  without growing, the target before the series is restored: a cut that cannot
  change what is sent did not cure the queue. A real bottleneck below the
  limited rate keeps cutting × 0.85 until video is no longer limited, then the
  ordinary C clamp applies. Without this, one delay spike during light activity
  on a test VM took the target from 52 Mbps to the geometry floor.
- **Overflow guard.** Host queue ≥ 48 packets or ≥ 4 MiB, its oldest packet
  150 ms older than the virtual queue explains, or the relay queue ≥ 4 MiB:
  target = min(½ × target, 0.8 × measured Host write rate − audio). While
  application-limited only the 4 MiB byte limit triggers it: a stalled write
  ages the queue and 100 audio packets/s reach 48 packets in ~0.4 s, but a
  lower target changes neither, and the write rate measured during a stall is
  no capacity. An adaptive session's Host queue holds 128 packets / 8 MiB
  (fixed sessions: 32 / 8 MiB); at 100 audio packets/s, 32 packets would be
  only ~0.2 s, which a 100 Mbps stream overflows before a rate change can act.
- **Probe gently, only with evidence.** After 0.5 s without congestion, with
  excess below the probe threshold and the encoder using ≥ 70 % of the target,
  increase the target by a factor of 1.03 per
  100 ms, or × 1.006 within [0.9, 1.15] × the last congestion rate (remembered
  for 30 s), never above 1.5 × the current use or the ceiling. A frame larger
  than four per-frame budgets (a page change) holds probing for its drain plus
  1.6 s, the refinement train: refinement bursts count neither as congestion
  (the virtual queue explains them) nor as probing evidence. An idle desktop
  (only changed pictures are encoded) neither raises nor lowers the rate.
- **Geometry floor.** Never below 0.04 bit per pixel-frame, clamped to
  2–20 Mbps (1080p60 5.0, 1440p60 8.8, 4K60 19.9 Mbps); see the encoder
  measurements below. For one picture the frame rate in it is the lowest the
  capture may pace at (next item): 1080p 2.5, 1440p 4.4, 4K 10 Mbps.
- **The frame rate follows the target** (`path_frame_rate.hpp`, one picture
  only). At a fixed frame rate the floor is a rate (16 Mbps for 2084×1340 at
  144 fps), and a path that carries less was sent that much all the same. Now,
  when a frame's share of the target falls under 0.04 bit per pixel, the
  capture paces at the highest of 240, 165, 144, 120, 90, 75, 60, 45 and 30
  frames a second whose frames get 0.05 or more, and goes back up, to the
  highest rate whose frames get 0.055, once that has held for two seconds. The
  encoder is told the paced rate (`Encoder::setFrameRate`): every encoder here
  budgets a frame as the target over the rate it was opened at, so untold it
  sends only paced/own of the target (`MultitapHostEncoderFrameRateTest`: x264,
  the MFT and NVENC opened at 60 and paced at 30 sent half; told, all of it in
  frames twice as large, with no IDR). That also holds when the Host's or the
  client's load lowers the capture rate. AMF and Quick Sync cannot be told: such
  a stream keeps its rate and its floor. The Host announces the lowest rate as
  `fpsFloor` in `stream.info`; `fpsTarget` in `stream.stats` is the paced
  rate. A stream whose target stays above its old floor is not changed. A path
  under the lowest rate's floor is beyond this rule.
- **The desktop's own rate** (`arrival_frame_rate.hpp`; one picture, an
  encoder that can be told). A stream is paced at what the client's screen
  shows, but many desktops deliver changed pictures slower than that for long
  stretches: a video or a game at 60 on a stream paced at 120, and a virtual
  GPU whose frame rate limiter holds each program at 60 a second whatever the
  display mode says (an NVIDIA P40-2Q gave a program that presents without
  waiting exactly 60.0 presents a second; a desktop of several windows gave at
  most 62 changed pictures in any second of thirteen minutes, with one run of
  eight at 118 a second among them). Told its pacing and given 60 frames, the
  encoder spent half its target while the picture moved (NVENC at 1920×1080,
  opened at 120 and given 60 a second: 9.4 of 20 Mbps and 3.8 of 8; told 60,
  18.6 and 7.6 in frames twice as large), and the probing rule above, which
  needs 70 % of the target used, never raised it. So the encoder is told the
  lowest of 60, 75, 90, 120, 144, 165 and 240 that holds what the stream has
  shown lately:
  - **What counts.** The changed pictures submitted in one busy second (45 or
    more) and any run of sixteen of them (a tenth above a rate is still that
    rate), and any run of four (closer together than four fifths of a rate's
    period is the next rate).
  - **Rising is at once**, with the picture that completes such a run: 60 to
    120 is followed with the fourth faster picture, 60 to 75 with about the
    eighth. Until then the encoder is handed frames faster than it budgets
    for: 22 ms of the target from 60 to 120, 27 ms to 75, 40 ms at most (60
    to 144). Every rise is such a burst over the budget, which is why the
    runs are short and the falls few.
  - **Falling waits.** What was seen is remembered with the next busy second
    that shows a rate under its pacing, and forgotten when three further such
    seconds have finished. Only they age it: a desktop that showed 120 and
    then stood still, or was typed on for an hour, is still budgeted for 120;
    one that then plays a video at 60 is budgeted for 60 after four seconds
    of it. And the told rate falls no more often than every ten such seconds
    (one fall may take three of them to finish), so a desktop that goes
    faster for a moment every few seconds stays at its pacing instead of
    being followed down and up each time.
  - **A second at the pacing shows nothing under it.** When the changed
    pictures of a second came as fast as the loop ticked (no standard rate
    under the slowest pacing in that second holds their count), the desktop
    may be able to do more. Such a second ages nothing and what it showed is
    carried to the next one under the pacing. So while the path's rule or the
    load paces a stream at 60, a desktop's 120 is not forgotten, and the
    pacing that comes back is not met with a budget for 60.
  - **Nothing before three such seconds.** A stream that has not had three
    busy seconds under its pacing, and one that delivers what it is paced at,
    is told its pacing.

  The closed loop (`udp_rate_loop_test.cpp`: 1920×1080 paced at 120, a
  desktop at 60 with a tenth of a second at 120 every 20 s, a 300 Mbps link):
  told its pacing, the target stays at its first 20 Mbps and 10.5 Mbps
  arrive; told the lowest rate that holds everything the stream ever showed,
  52.1 of 100 from the first faster moment on; told as above, 94.8 of 100,
  under the pacing for 80 % of the frames. A faster moment every 5 s leaves
  58.4 of 100. On a link an eighth wider than the target (45 Mbps, a target
  of 40 at most) the rises cost 202 datagrams in six minutes every 5 s, 127
  every 20 s and 69 every minute.

  The worker's own loop (`MultitapHostMediaStartProbe rate=60`, a virtual GPU
  held at 60, paced at 120, one window of noise): told 60 after 3.0 s, a
  frame 19.9 KB before and 40.5 KB after (8.6 and 16.8 of 20 Mbps). In the
  minute after that the told rate was under the pacing throughout, and three
  times a run of four read as 76 to 93 a second (ticks bunched after a late
  one): 75 for 3 to 5.5 s each, 12 s of the 60.

  The pacing, `fpsTarget` and the floor do not change. While an unchanged
  picture is refined, its frames are submitted no closer than nine tenths of
  the told rate's period, so the encoder is not handed more frames a second
  than it budgets for. The Host records what the rule gives as hostAction 200
  stage 254 (error = told | paced << 8 | most changed pictures a second << 16
  | fastest run of four << 24, each at most 255 and each of what is
  remembered at that moment): when the stream has shown its rate, and each
  time the rule's rate changes (a rate under the stream's own pacing, or
  none). The first sixteen of a stream are written as they happen, later ones
  no closer than five minutes. Fixed-bitrate streams and several pictures are
  not changed.
- **Encoder limited.** If the encoder output (bursts and tiles excluded) stays
  above 1.5 × target for 2 s, cuts are futile: no further cut (overflow guard
  included), and the target follows output / 1.3 for at least 5 s.
- **Missing feedback.** No report for 2 s while video is sent: × 0.85 per
  second.

The worker applies a target through `Encoder::setBitrate` (x264: VBV maxrate,
buffer and CRF; Microsoft MFT: CBR mean bitrate; AMD AMF: CBR within the
H.264 level chosen at the encoder's start, so a higher target runs at that
level's limit, for example 50 Mbps at 1920x1080 60 fps) and
`FrameEncodePolicy::retarget(FrameRefinement::forCbr(…))`. Lossless tiles of
an automatic session use the part of the target that video leaves unused
(target − video of the last 0.5 s, at least 0.5 Mbps), so tiles and video
share one rate; fixed sessions keep the tiles' own `forBitrate` budget.
`stream.stats` adds `bitrateTarget`, `bitrateMode`, `bitrateMax` (worker) and
`networkDelayMs`, `deliveredKbps` (service).

## On the UDP path (`udp-media-v1`)

While media travels over UDP, `stream.feedback`, the broker channel's queue
and its write rate no longer describe it. On every path change the controller
drops its delay baseline, delivery and loss history (`pathChanged`) and is then
fed by the UDP leg (`native/windows_video/udp_media.hpp`):

- **Delay.** The round trip of a `TAIL` datagram, which skips the pacer; its
  rise above the windowed minimum is network queueing, with no virtual queue to
  subtract.
- **Loss.** Each `FEEDBACK` reports datagrams received and given up since the
  last one. Only what NACK could not repair counts. Over the last 300 ms (at
  least 30 datagrams), ≥ 1 % given up, or loss in three reports, cuts the
  target to (1 − loss) × 0.95 of the rate before the episode (at least
  0.3 ×). A single lossy report cuts at most 15 %: a blackout is not
  capacity. Loss that stays at the level a cut was made for is treated as the
  path's own (radio, outage): the rate is held, without probing, until the loss
  stops for 2 s or grows well beyond it. Any loss in the last second blocks
  probing.
- **The rate that lost is remembered.** A policer or a shallow queue gives no
  delay signal, so probing finds the limit only by loss, and each datagram given
  up costs a frame and a recovery. After a loss cut the target stays below 97 %
  of the rate that lost. A try above it comes after a wait: 2 s, doubled each
  time loss comes again within 10 % of the same rate, up to 32 s. The try climbs
  at the gentle step (0.6 % per 100 ms). A try that passes the limit by 5 %
  without loss makes the current rate the new limit and the next try immediate,
  so a better path is used within about half a minute. Five minutes without loss
  forget the limit. Field case 2026-11-20: a game on a local PC over a path that
  carried 35–45 Mbps; probing touched the limit about every 2.5 s, and after the
  30 s gentle window climbed to 69–79 Mbps, with bursts of 0.6 s freezes.
  Simulated on a 40 Mbps link for ten minutes: 245 loss episodes before, 17 after.
- **What arrived decides how far.** A datagram given up is reported 60–600 ms
  after it was lost, and all at once, so the loss share of a report says when to
  act but little about how far. The UDP leg therefore also passes, with every
  `FEEDBACK`, the wire bytes it sent since the last one and the bytes of what the
  client counted. Where that is known a cut goes to 0.95 × the share that
  arrived over the last two reports (at least 0.3 ×). Two reports in a row with
  under 80 % arrived are a path that carries less and are decided at once,
  without waiting for a second report of loss. Under 10 % arrived is an outage,
  which is no capacity: at most the 15 % of a single report, once.
- **The way back after a deep cut.** A cut to under 70 % of the rate before it
  is as likely a dip as a lasting change. Once the path is clear again (no loss
  for a second, no queue) the rate returns to half the old rate at once and on
  at 7.2 % per 100 ms up to 90 % of it. A cut on the way ends it, and none
  starts for ten seconds after one that failed.
- **The same limit again** means a loss within 10 % of the remembered rate,
  above or below. A loss far below it is another limit with the first wait.
  Before, the later cuts of one episode (each from a rate already cut) counted
  as repeats, doubled the wait and left the limit at the reduced rate.
- **A pause of the path is not capacity** (`path-pause-v1`). A report under
  60 % arrived, then a whole one (at least 80 %) with the round trip back
  within 15 ms of its floor, is a pause: the path stopped, held what it could
  and dropped the rest, and has room again. Loss reported within 800 ms of it
  while the round trip stays at its floor is the pause's: it is not cut for, not
  remembered as a limit, and does not stop probing. Field 2026-11-26/27: one
  Proxmox host's network card stopped 67–87 ms every 2.111 s in episodes of
  minutes, held about 256 datagrams and dropped the rest. Each pause took the
  single-report 15 % and probing gave back about 4 % before the next one, so a
  120 fps game went from 100 to about 45 Mbps and needed 30–60 s after the
  episode to come back. The pause costs its own frames whatever the rate.
  Simulated (`udp_rate_loop_test.cpp`, a minute of such pauses at 2084×1340,
  120 fps): with 256 KB held, 47 Mbps during the episode and 33–39 s back
  before, 100 Mbps throughout after; no more stalls or key frames. A path that
  carries less gives two short reports in a row and a congested queue a round
  trip that stays up: both are cut as before. A probe that overflows a shallow
  queue gives a short report too, but drops only its excess, so the short
  report must be under 60 % (at 80 % the 8 ms queue of the loop test was probed
  into again and again: 273 recoveries against 205; at 60 % 202). A card that
  holds only 64 KB went from 35 Mbps during the episode and 58 s back to 97-98
  Mbps and none. Each pause still loses a frame to a recovery (28 in the
  minute); with 256 KB held no picture gap reaches 100 ms, with 64 KB about 25
  gaps of 105 ms.
- **A pause longer than a report interval** (`path-pause-v2`). A wireless
  adapter that scans is off its channel for about half a second, and again a
  few seconds later. No report comes for that long; then the ones the client
  wrote meanwhile come at once. The first counts everything sent over the gap
  and at most one interval of it as arrived, with a round trip of about the
  pause; the others tell nothing. Field 2026-12-07: a viewing PC scanned every
  35 min 7 s and again 5 min 4 s later (its own scan counter in the same 30 s
  each time), two pauses of 0.5 s three seconds apart on every desktop it
  viewed. That first report alone took a stream that used its target to what
  a paused path had delivered (one interval with an overflow-sized queue), the
  burst behind it shifted the short report out of the two that are compared,
  so the loss reported 0.3 s later was not the pause's and became the
  remembered limit. Now: a report that follows 250 ms without one and shows
  under 60 % of what was sent over that time as arrived (or, where too little
  was sent to say, a round trip of half that time) ends a pause; it is left
  out of the delivered rate and of the two compared reports, the loss after it
  is the pause's, and its round trip, and that of the reports within 400 ms
  behind it, is no overflow-sized queue. Reports that tell nothing leave the
  two compared reports standing, and two short reports are compared across
  them for 400 ms. A queue that stands behind the pause is still cut when two
  reports in a row show it not shrinking, and reports lost on a working path
  leave the same hole but the next one shows what arrived. Simulated
  (`udp_rate_loop_test.cpp`, scan rows: a 1920×1080 stream at 60 fps and 60
  Mbps, two pauses of 0.5 s three seconds apart, ten phases): before, the
  target fell to 4 % (2.7 Mbps) in every row, stood at 7–16 % ten seconds
  later and was not back at nine tenths 37 s later; now 100 % throughout on a
  300 Mbps link, and on an 80 Mbps link a cut to 44–48 % for the queue the
  pause left, undone within 1–5 s. The existing rows: 20 % loss for 2 s back in
  6–12 s where it took 13–18 s; a pause followed by 2 s of 30 % loss keeps
  44–58 Mbps at +2 s where it had 27–45, with 3–4 stalls where it had 2.
- **The edge of the path** (`path-edge-v1`). A link that carries less than the
  stream would use is found by raising the rate into it, and each time that
  ended in loss. Traced in the loop test on a 30 Mbps link with a 40 ms queue
  under a 1920×1080 game at 120 fps: the gentle climb crosses the link, probing
  stops once the queue stands 10 ms deep, and the rate is then held where it is
  while the queue grows 3 ms a report. The delay cut comes at 30 ms, when the
  queue is all but full; the repairs of what it then drops come on top (37.8
  Mbps into the 30 Mbps link for one report), and one such push costs about 200
  datagrams and a picture gap of 110–150 ms. The cut is climbed back in 3 s and
  nothing of it is kept, so the next push follows. Now a queue that stands over
  reports in a row and has grown 2 ms since the first of them (the second
  report at the earliest; one that shrank by a tenth starts the measure
  again), within a second of a raise by probing, is that raise's own: the target steps back 6 % at once and
  comes back at the gentle step up to 5 % past the rate it left. "Stands" is
  10 ms or 0.6 of a frame's interval, whichever is more: a frame takes its own
  time through the narrowest link and the `TAIL` behind it waits for part of
  that, so at 30–60 fps on a narrow link the round trip reads 10–17 ms above
  its floor with no queue behind it. Not while the delay read is a pause's own,
  the encoder does not follow its target, or the stream uses less than 70 % of
  its target. No limit is kept from a step: tried in the same loop, a
  remembered limit sank under another flow's delay (a 300 Mbps link whose
  delay rose 25 ms every 3 s took a 100 Mbps stream to 31 in two minutes), and
  trims held under one kept the rate at a narrow link's after it had widened.
  Simulated (`udp_rate_loop_test.cpp`, "the edge of a link": three runs each,
  the counts of 60–180 s summed, a Host without the rule against this one):

  | link, stream | gaps ≥ 100 ms | gaps ≥ 50 ms | datagrams dropped | mean target (Mbps) | queue p95 (ms) |
  | --- | --- | --- | --- | --- | --- |
  | 30 Mbps, 1920×1080 at 120 | 33 → 2 | 172 → 20 | 7,933 → 666 | 27.4 → 28.3 | 34 → 24 |
  | 30 Mbps, 1264×760 at 144 | 27 → 0 | 153 → 16 | 8,793 → 184 | 27.5 → 28.4 | 35 → 25 |
  | 60 Mbps, 2084×1340 at 144 | 27 → 0 | 158 → 18 | 19,321 → 742 | 54.9 → 57.0 | 36 → 26 |
  | 12 Mbps, 1920×1080 at 60 | 38 → 12 | 175 → 77 | 6,691 → 2,010 | 10.8 → 11.0 | 33 → 29 |
  | 20 Mbps, 1920×1080 at 60 | 34 → 13 | 171 → 71 | 9,454 → 3,247 | 18.1 → 18.2 | 31 → 28 |
  | 12 Mbps, 2084×1340 (paced at 60–70) | 32 → 14 | 214 → 78 | 5,558 → 2,326 | 10.7 → 10.9 | 34 → 28 |
  | 8 Mbps, 2084×1340 (paced at 44) | 18 → 17 | 196 → 222 | 4,119 → 3,157 | 7.3 → 7.4 | 33 → 33 |
  | 42 Mbps, top 40, 1920×1080 at 120 | 2 → 2 | 12 → 12 | 667 → 667 | 39.8 → 39.8 | 22 → 21 |

  The gain is in the first three rows; at 60 fps a third of the gaps stay, and
  a link so narrow that the stream is paced at 44 gains nothing. On the 12 Mbps
  row of the larger picture the steadier target also keeps the frame rate rule
  at 60 fps, where it had moved between 60 and 75 (70 pictures a second on
  average before, 60 now). A link wider than the target's top is not touched. After a link widens again (60–25–60
  and 100–30–100 Mbps) the target is back at nine tenths as soon as before
  (4–19 s against 10–25 s). Beside another flow's delay on a link that carries
  all the stream asks for, the rate stays (56–57 of 60 Mbps, 100 of 100).
  The cost: beside such a delay that returns every 3 s, each of its ramps is
  one more step back while the rate climbs, and the way back after a link
  widened took 18–41 s where it took 11–20 s. Each stream writes its steps to
  the Host journal, one row a minute at most (hostAction 278,
  `path_edge_record.hpp`: the rate it left, the queue then, the steps since
  the last row). Simulated only; not seen on a real narrow path.
- **A path that becomes longer (path-floor-v1).** Another route, a VPN, or a
  phone that leaves a wireless network adds tens of milliseconds at once. With
  a baseline that rises 2 ms a second that reads as a queue for half a minute,
  and every cut finds it still standing. While a queue of ours stands the link
  is full, and what arrives is what the link carries, whatever is sent. So a
  delay that stays within 12 % (5 to 40 ms) over three half seconds in a row,
  without loss, with nine tenths arrived, while in one of them 1.25 times as
  much arrived a second as in another, is the path's own. The baseline goes there
  at once, and the cuts made for it are given back: whole for a stream that
  does not use its target, as after a dip for the others. A shorter path shows
  at once, as before. The Host journal gets one row a minute at most
  (hostAction 287, `path_edge_record.hpp`: the target, by how much the path
  grew, the times since the last row, and how much the delay varies).
- **A delay that varies by itself (path-noise-v1).** On a phone's radio or a
  busy wireless network the round trip goes up and down with nothing queued.
  A queue only shrinks as fast as the link outruns what is sent, so a fall of
  the delay while nothing was lowered for 0.6 s and two round trips is not
  ours. The fourth largest such fall of the last four seconds (10 to 60 ms;
  less counts as none) is added to what counts as a standing queue, and the
  step back at the edge of a path reads the least of the last four reports.
  Simulated (`udp_rate_loop_test.cpp`, "a path that becomes longer" and "a
  delay that varies"; a Host without both rules against this one):

  | link, stream | mean target (Mbps) |
  | --- | --- |
  | 300 Mbps, game at 120, 80 ms more | 23.8 → 100 |
  | 60 Mbps, game, 80 ms more | 18.3 → 55.3 |
  | 100 Mbps, office work, 80 ms more | 4.9 → 29.8 (a page in 346 ms instead of 1,586) |
  | 60 Mbps, game, delay varying by 40 ms | 9.0 → 53.7 |
  | 300 Mbps, game at 120, delay varying by 40 ms | 25.6 → 100 |
  | 20 Mbps, game, delay varying by 40 ms | 6.6 → 18.2 |
  | 60 → 25 Mbps, a queue of one second (ours) | 22.6 → 22.7 |
  | 60 Mbps, no variation | 54.7 → 54.7 |

  The cost: a link that is full and varies keeps a queue of 20 to 40 ms where
  it had nearly none, and drops a datagram now and then, as every stream at
  the limit of its link does.
- **Backlog.** Video refused by the UDP pacer triggers the overflow guard,
  unless the reports say the path has room (no loss for a second, no standing
  queue): then the queue is the stream's own burst and the rate stays.
- **Office work (office-rate-v1).** A desktop at work rests, then sends a page
  at once. Such a stream never uses 0.7 of its target for half a second, so it
  was never probed up again after a fall. In the field (2026-12-12 to 12-19)
  8 of 125 streams fell under 6 Mbps and none came back, one for 48 minutes at
  the floor of the rate. Five things changed for a stream that does not use
  0.8 of its target over two seconds (a game or a video keeps the rules above):
  - A page that arrived whole and faster than the target, with two timed
    reports after it without a queue or a loss, raises the target to 0.9 of
    what it showed, not past the rate that last lost.
  - A standing queue lowers the rate by one step (0.85), not to what arrived
    in the last 200 ms, which is next to nothing when a page has just begun.
    The step is given back when the queue drains by itself.
  - The time a report waited on the Host itself (its sending thread did not
    run) is not counted as a queue on the path.
  - Bursts leave at three times the target. When one comes short and is lost
    or leaves a queue, the pace of the next ones goes to what arrived, at
    least 1.25 times the target, and is raised again by 1.15 after clean ones.
  - A lossless tile packet is a tenth of a second of the target at most (32 to
    256 KB) and the tile bucket a quarter (64 to 256 KB). One packet of 256 KB
    had filled the pacer's whole queue below 7 Mbps.

  Simulated (`udp_rate_loop_test.cpp`, office work at 1712×1292, five runs of
  120 s, a Host 1.1.81 → this version; the page is the time until the client
  has every tile of it):

  | path | target, 60–120 s (Mbps) | page, middle (ms) | datagrams dropped |
  | --- | --- | --- | --- |
  | 100 Mbps | 24.2 → 30.2 | 220 → 220 | 0 → 0 |
  | 100 Mbps, from the floor | 3.0 → 31.3 | 1,683 → 226 | 0 → 0 |
  | 100 Mbps, 80 ms of jitter, scrolling | 3.1 → 27.7 | 1,768 → 364 | 0 → 0 |
  | 30 Mbps | 17.0 → 23.1 | 309 → 299 | 5,968 → 1,341 |
  | 12 Mbps | 2.9 → 9.9 | 1,670 → 507 | 8,646 → 6,542 |
  | 5 Mbps | 2.7 → 4.0 | 4,255 → 1,331 | 40,044 → 11,143 |

  The tables above for games and the edge of a link do not move. Each stream
  writes what the rules did to the Host journal, one row a minute at most
  (hostAction 283, `office_rate_record.hpp`). Simulated only so far: which
  event started each fall in the field is not proven.

These three rules come from `udp_rate_loop_test.cpp`, which runs the real
Sender, Receiver and controller in one loop over a modelled link, and from the
field on 2026-11-23 (a 144 fps game; the target fell 78.7 → 25 → 8.3 Mbps and
stayed at its floor for two minutes on a path that carried 45–58 Mbps right
after). Five 120 s runs of a game, the released 1.2.1 against this version: a
link that halves for 40 s, 35.6 s stalled and 78 s on WebSocket against 1.7 s
and none; a link at an eighth, 159 s and 293 s against 12.7 s and none; a
1.5 s outage, 155 s and 150 s against 8.6 s and none; a 0.3 s dip every six
seconds, 11 Mbps arrived (the rate never came back) against 43 Mbps. A dip
itself still freezes the picture for about its length. The UDP leg also tries
a key frame again, twice, before it leaves for WebSocket when datagrams arrive
but no picture is made whole (`udp_media_path.hpp`). A UDP path that carries
nothing either way under a client whose network works is told from a network
that is away by the client's `ping` (`path-pause-v3`, `udp_path_pause.hpp`).
Simulated (the "UDP dead" rows, ten phases of the client's second): a Host
that did not read the ping stayed on the dead path for the whole outage in
every run; now the stream is on WebSocket 1.4–2.3 s after UDP stops, and an
outage of 1.2 s stays on UDP. Independent outputs read the same ping on the
track tunnel for each output's leg; the broker's `udp.tracks.lease` says only
that the broker is there.

A path whose way back alone is late is not a dead one (`return-late-v1`,
`udp_return_late.hpp`; the rule is in `remote-session-protocol.md`). Field
2026-12-19: for twenty minutes one desktop heard its client 0.7 to 3 s late
while its pictures arrived on time; the Host left UDP six times, and all 30
stalls of 1 to 2.8 s fell in the minutes on WebSocket, whose TCP waited for
acknowledgements that were as late. Simulated (the "way to the Host late" rows,
five runs of ten minutes, the client's datagrams held for 0.7 to 2.2 s every few
seconds): Host 1.1.82 left 20 times and spent 1,891 s on WebSocket; now once,
for 0.7 s. UDP that dies for good in such a stretch is left after 5 to 6 s, not
1.5 to 2.5 s.

### UDP changes under test (2026-12-12)

- The threshold for raising the rate is normally 10 ms. When UDP runs
  at the requested 50–100 fps, probing pauses at 5 ms of excess. A 60 fps
  picture takes 16.7 ms and the next report is 100 ms away. Waiting for a
  clearer path leaves room for bursts between reports. Pacing below the
  requested rate keeps the 10 ms threshold so the frame rate can recover.
  The 6% step back still requires the original evidence of queue growth.
- The first timed interval starts at the first feedback on the new path.
  The initial packet counts can corroborate an overload only on the next
  report. Both reports need an RTT, at least 30,000 bytes sent and a delivery
  share in [10%, 50%). The second must also cover at least 30 datagrams,
  have confirmed loss, and meet the normal timing rules. Only its share
  sizes the cut. A path switch discards the hint and pending delay undo.
- A confirmed reduction invalidates an older pending undo. When loss
  recurs at a similar fraction after a cut, two consecutive short reports,
  at least 20 ms of excess RTT and recent delivery below 80% of the
  reduced target allow another cut. The normal hold interval still applies.

Run `MultitapHostUdpRateLoopTest --quality` for a CSV covering six simulated
links, ten seeds each. The first picture is the first complete UDP key frame
after path confirmation. This model excludes WebSocket video delivery,
decoding and display. See the [comparison](status/log-2026-12.md#udp-20261212).

## Independent outputs (`bitrate-adaptive-tracks-v1`)

Two monitors (tracks-v1, the client's 모든 모니터) used a fixed total rate: an
automatic choice became a fixed 20 Mbps, 10 Mbps per 1080p output, which broke
up under motion; a manual 100 Mbps overloaded the path when a whole picture
changed (a map street view: 23.5 Mbps received, the round trip at 615 ms).

The same controller now runs for them. Its pieces sit where independent outputs
put their media: the Host's track tunnel (Session0, `track_tunnel.hpp`), not
the broker channel.

- **Owner.** `TrackBitrateSession` (`apps/windows_host/src/track_bitrate.hpp`)
  in the service, beside the tunnel. It sees every worker packet before it is
  queued (tunnel or UDP: TVT1 header, video, tile or other), the tunnel's queue
  after each enqueue and each completed write, and the client's
  `stream.feedback`, which the broker sends to the track tunnel for such a
  session. A packet is named by its pts and the topology's low 16 bits on both
  sides. The tunnel holds 128 packets / 8 MiB in every session of independent
  outputs; a full queue ends its connection as lost (`tracks-resume-v1` dials
  it again, every output restarts at an IDR) instead of the whole stream.
- **Floor.** The sum of the outputs' own floors (each encoder's limit holds at
  its own geometry): two 1080p60 outputs 10 Mbps, 4K60 + 1080p60 24.9 Mbps.
- **UDP legs.** Each output's leg reports its own round trip, datagrams and
  the bytes that arrived of those it sent. The legs share one path, and the
  controller's UDP rules read one stream of reports, so the reports of one
  round (every leg once; a leg that reports again first ends it) are added up
  and given as one, with the longest round trip. The rules of "What arrived
  decides how far" above then hold for two monitors as for one.
- **Shares.** Each output keeps its part of the target by area. What an output
  leaves unused (its part beyond 1.25 x its rate of the last 0.5 s) goes to an
  output that uses its own part (at least 80 % of it), split again every
  250 ms and after every target change. One output moving and one still: the
  moving one gets nearly the whole target, and the controller sees enough use
  to probe (an even split kept a moving output at half and never probed). Both
  moving or both still: their parts. A still output that starts moving is at
  most 1.5 x the target for one split.
- **Apply.** The service sends `stream.tracks.bitrate`
  (`{sessionId, topologyEpoch, tracks:[{id, bitrate}]}`) to the worker when the
  shares changed by 5 % or a new topology came, once no track transaction reads
  the pipe. Each output applies its share on its own thread: `Encoder::setBitrate`
  (no IDR) and `FrameEncodePolicy::retarget`. Its tiles take what its video
  leaves of its share, as for one output.
- **UDP** (`udp-tracks-v1`). Each output's leg paces at its share. The
  controller reads the legs' round trips and losses only while every output is
  on UDP; otherwise the arrival feedback describes the tunnel.
- **Statistics.** `stream.tracks.stats` of such a session adds the target,
  the ceiling, `networkDelayMs`, `deliveredKbps` and each output's
  `bitrateTarget`; the broker accepts them only there. The client shows
  "자동 · 지금 N Mbps".

`MultitapHostTrackBitrateTest` (simulated link, two 1080p60 outputs, client
feedback every 100 ms): on 200 Mbps with one output moving the target rose to
the 100 Mbps ceiling and the moving output got all of it; on 30 Mbps with both
moving it settled at 27 Mbps with a p95 delay of 67 ms and even shares; a
second output that starts moving got its part back. Simulated only: no relay,
no encoder, no client; not yet seen in a real two-monitor session.

## Encoder measurements (Microsoft MFT, `MultitapHostEncoderBitrateTest`)

These measurements on the Microsoft software H.264 MFT (the fallback encoder)
explain the geometry floor. `CODECAPI_AVEncCommonMeanBitRate` was changed on
the running encoder; no re-initialisation, no IDR, every frame decoded by the
client's `RemoteDecoder`. 1080p60 detailed motion:

| change | frames to settle (10-frame mean ±20 %) | 2nd-half rate | first frame / budget |
|---|---|---|---|
| start 20 M | 1 | 20.7 M | IDR 7.2 |
| 20 → 8 M | 3 | 8.02 M | 2.5 |
| 8 → 60 M | 8 (QP ramps over ~10 frames) | 61.6 M | 0.13 |
| 60 → 100 M | 0 | 96.9 M | 0.8 |
| 100 → 12 M | 2 | 12.2 M | 7.7 (one frame at the old QP) |

4K60 detailed motion 60 → 19.9 (floor) → 100 → 30 Mbps: 100 M settled in 5
frames at 95.8 M, 36.8 dB. A 4K60 MFT *started* at 8 Mbps (text scroll, a
3.2 MB IDR = 161 budgets), or lowered to 10–14 Mbps under detailed motion,
entered a state of ~130–155 Mbps output at ~13–15 dB that a later 100 Mbps
target did not repair; 0.04 bit per pixel-frame recovered in every case. At
1080p a 2 Mbps start degraded but recovered at 60 Mbps.

A whole-page text change at 4K coded by the MFT is a ~4.9 MB P frame at both
20 and 100 Mbps, above the 4 MiB media packet bound. x264's VBV keeps every
frame far below it ([x264-encoder.md](x264-encoder.md)).

## Controller on a simulated link (`MultitapHostBitrateControllerTest`)

CBR encoder with the measured rate lag, 1.5 Mbps PCM audio, Host queue, FIFO
relay→client bottleneck with 20 ms propagation, client feedback every 100 ms
on a drifting clock (+40 ppm), 5 ms target delivery:

| scenario | target | delay p50 / p95 / max | cuts | queues |
|---|---|---|---|---|
| fixed 30 Mbps path, 15–60 s | mean 27.8 (of 28.5 video) | 21 / 65 / 77 ms | 12 | no overflow |
| 200 Mbps path | 20 → 100 (ceiling); ≥ 95 by 25 s, mean 89.5 over 0–40 s | 10 / 11 / 32 ms | 0 | – |
| 60 → 12 Mbps at 20 s | ≤ 10.5 by 21.5 s, mean 10.0 | max 1.33 s, p95 < 150 ms again by 23 s | 7 | no overflow |
| 12 → 60 Mbps at 40 s | 54+ by 55 s | 17 / 62 ms | – | – |
| 50 Mbps, 150 ms stall every 4 s + 0.2 % 120 ms spikes | mean 36.7 | p95 154 ms (the stalls) | 17 in 45 s | no overflow |
| page switch every 4 s on 40 Mbps | constant 20 (held) | p95 247 ms (the 1.3 MB frames) | 0 | – |
| page switch every 4 s on 12 Mbps | ≤ 12, then held | – | – | no overflow |
| 60 s idle after motion | constant | – | 0 | – |
| feedback stops | × 0.85/s | – | – | – |
| Host uplink 1 G → 40 Mbps at 100 M | mean 31.5 | p95 70 ms, max 467 ms | 10 | no Host overflow (128) |
| encoder floor 6 M on a 4 Mbps link (720p30) | holds ~4.6, no spiral | (the path cannot carry it) | 0 after detection | relay overflow, as expected |
| 4K60 on a 10 Mbps link | never below the 19.9 M floor | (cannot fit) | – | – |
| 200 Mbps, light updates after motion, 150 ms link stall every 4 s | held at 100 | max 134 ms | 0 | – |
| 200 Mbps, light updates, 300 ms Host write stall every 4 s | held at 100 | p95 378 ms (the stalls) | 0 | no Host overflow |
| 3.2 Mbps link, light updates 720p30, 20–40 s | 17 (light is not throttled) | 28 / 38 / 42 ms | 0 | no overflow |

These are simulations. Linux/Node socket buffering hides part of the relay
queue from `bufferedAmount`, and the client's arrival time includes its own
event-loop jitter.

## Negotiation and compatibility

| Peer | Field | Rule |
|---|---|---|
| Host → broker capability | `bitrateProtocol:"bitrate-adaptive-v1"`, `maxBitrate` (20–100 M); `bitrateTracksHostProtocol:"bitrate-adaptive-tracks-v1"` | Both or neither; a malformed value is omitted (the desktop stays fixed-rate) and never invalidates other capabilities. The tracks marker counts only with a valid pair; the broker shows clients `bitrateTracksProtocol` instead (an older broker drops the Host field). |
| Client → broker options | `bitrateMode:"auto"\|"fixed"`; `bitrate` ≤ `maxBitrate` | Auto: `bitrate` is the ceiling. Only for an advertising Host; otherwise 400 `invalid_stream_options` for a fixed rate above 20 M and 409 `stream_bitrate_unavailable` for auto, before any session exists. Independent outputs (tracks-v1): auto only for a Host with `bitrate-adaptive-tracks-v1` (else 400 `invalid_stream_options`). |
| Broker → client | capability in the desktop list; the connect response adds `bitrateProtocol` when auto is granted | The client sends only `StreamOptions.negotiated()` options. |
| Broker → Host `session.start` | auto: `bitrate` = min(20 M, ceiling), `bitrateMode:"auto"`, `bitrateMax` | Hosts without the capability never receive these. |
| Client → relay → Host | `stream.feedback` | Only in a session that negotiated auto; any other session ends with `invalid_input`. |
| Host → client `stream.stats` | `bitrateTarget`, `bitrateMode`, `bitrateMax`, `networkDelayMs`, `deliveredKbps` | Extra fields; older brokers and clients pass or ignore them. |

| client choice \ Host | without `bitrate-adaptive-v1` | with `bitrate-adaptive-v1` |
|---|---|---|
| 자동 (default) | fixed 20 Mbps | auto, start 20 Mbps, ceiling `maxBitrate` |
| 절약 | fixed 8 Mbps | auto, start and ceiling 8 Mbps |
| 직접 설정 | fixed 4–20 Mbps | fixed 4 Mbps–`maxBitrate` |
| two independent outputs | fixed ≤ 20 Mbps | fixed ≤ `maxBitrate` (자동 → fixed 20 Mbps, 절약 → 8); with `bitrate-adaptive-tracks-v1`: auto, start 20 Mbps, ceiling `maxBitrate` (절약: both 8 Mbps) |

절약 is the automatic rate under a ceiling of the user's
(`StreamOptions.bitrateCap`, sent as `bitrate`), not a fixed 8 Mbps: it is
the choice for a slow line, and a fixed rate does not follow a line that
carries less, nor does one picture at a fixed rate run over UDP (two outputs
do). Where the frame rate's floor is higher than 8 Mbps (4K), the rate stays
at 8.
