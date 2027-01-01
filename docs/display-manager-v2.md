# Display manager v2

While a client streams, the Windows desktop consists of exactly the
Multitap-owned virtual outputs, one per client monitor, each at the size of the
client window. Every other display (the Proxmox console, a vGPU head, a
physical monitor) is off for the stream and comes back when it ends. Display
manager v2 is the Host code that makes this change and undoes it. It runs with
the native display provider (`drivers/display_bridge/`); see
[native-display-recovery.md](native-display-recovery.md) for how the provider's
own outputs survive service restarts.

The rules:

- One state file remembers how Windows looked before the stream changed it.
- Start, resize, count change and stop verify the result from a fresh Windows
  display query. A failure restores the saved state and the Host carries on;
  nothing latches.
- Leftover state never blocks the service or a new stream. The service
  restores it in the background when it can.
- Positions of other displays are not identity. Windows re-lays out the other
  outputs whenever an owned output is recreated, and v2 does not model its
  placement algorithm.

Code: `apps/windows_host/src/display_v2.hpp` (planners, verification, state
codec, `DisplaySessionV2`), `display_v2_rpc.hpp` (private worker/service
messages, configuration switch, v1 migration), `display_v2_tracks.hpp`
(independent outputs), and the glue in `service.hpp`. The tests use an
in-memory Windows/SDK model (`apps/windows_host/tests/display-v2-world.hpp`).

## Who does what

The Session 0 service owns the native provider. It changes the size or count
of the owned outputs on request and publishes the resulting targets. The
interactive worker in the signed-in console session reads and changes the
Windows display configuration (QueryDisplayConfig / SetDisplayConfig), checks
that capture can bind the owned outputs, and asks the service for size changes
over the private worker pipe:

| Message | Purpose |
|---|---|
| `worker.v2.display.size` | one output's size |
| `worker.v2.display.sizes` | both outputs in one SDK reconfiguration |
| `worker.v2.display.count` | owned output count 1 or 2 (display operations; 1 for a stream that was opened while Windows was locked) |
| `worker.v2.start`, `worker.v2.tracks.start` | start a single-output or independent-outputs stream |
| `worker.v2.restore` | the service's background recovery |
| `worker.v2.state` | the state file, for a worker that is not an administrator (below) |

None of these leave the Host; the broker and client wire is described in
[remote-session-protocol.md](remote-session-protocol.md).

Windows changes are made only while the worker runs in the unlocked
interactive console session. In a locked or foreign session v2 changes
nothing, not even the SDK size, and leaves the state file for later. Until then
the service takes the owned outputs away, so that the machine's own displays
show the lock screen ("Locked or signed out", below).

## Which Windows user

The worker runs as the user signed in at the console: an administrator's
linked full token when the account has one, otherwise that user's own token.
It is never SYSTEM and never another account.

The worker of any signed-in console
user may act (`workerDisplayAuthority`), because nothing it does needs more
(the state file lives in a folder only SYSTEM and Administrators can open, so
the service keeps it for a worker that is not an administrator's):

| Step | Who does it | Needs an administrator? |
|---|---|---|
| Read and change Windows' display configuration (`QueryDisplayConfig`, `SetDisplayConfig`: validate, apply, `SDC_ALLOW_CHANGES`, topology-only; `SDC_SAVE_TO_DATABASE` only for a restore that leaves owned outputs off beside another display) | worker, in its own session | No. The documentation names one access condition, `ERROR_ACCESS_DENIED`: "The caller does not have access to the console session ... does not have access to the current desktop or is running on a remote session" (learn.microsoft.com, `nf-winuser-setdisplayconfig`, read 2026-11-10). No privilege is listed there or for `ChangeDisplaySettingsEx`. |
| Create, remove and size the owned virtual outputs | service (SDK calls to the driver) | The service is SYSTEM; the worker never talks to the driver. |
| Keep the state file | service for a worker that is not an administrator; an administrator's worker opens it itself as before | The folder stays SYSTEM and Administrators only. |
| Read the lease the service publishes, the provider marker | worker | No: `ProgramData\Multitap\Host` is readable by Users. |
| Capture the desktop, inject input | worker | No, for the user's own windows. See the limits. |

What still requires an administrator's worker, and answers
`administrator_required` otherwise: the older transaction model (v1) and the
older display helper (they open administrator-only files and device settings
from the worker), the mode catalog, encoder settings, and
the administrator's record reset in Host settings. The console preparation's
worker also stays an administrator's; other sessions use the console park
([console-display-mode.md](console-display-mode.md)).

### The state file over the pipe

`display_v2_state_rpc.hpp`. Four requests, each `{type: "worker.v2.state",
nonce, op}` plus the fields of its operation, answered with
`worker.v2.state.result {nonce, ok, sha256, state}`:

| `op` | Fields | Accepted when |
|---|---|---|
| `load` | none | always for an admitted worker; returns the state or that none exists |
| `save` | `expected`, `state` | the session is unlocked; `expected` is the SHA-256 of the file as it is now (`null` = no file); `state` parses and re-encodes to the same bytes, is at most 48 KiB, and names the owned outputs the service holds now or the ones in the file |
| `remove` | `expected` | the session is unlocked and `expected` matches the file |
| `discard` | none | the service itself cannot read or parse the file |

A worker is admitted only on the pipe of the one v2 operation the service is
running (a stream it started, the background recovery, an applied count
change), and only while the Windows session the service started that worker in
is the console's active session. A request that is not exactly one of the four
shapes gets no answer and ends that operation, like a malformed size request.

### Threat notes

The worker runs as the signed-in user, so that user can make any request the
worker can (same account, same integrity level). The bar is that a standard
user gains nothing they could not do sitting at the console.

- **No file access.** No path, file name or handle is in any request. The
  service reads and writes one fixed file. `load` never returns the file's
  bytes as they are: only a state that parsed, re-encoded. A file that is not
  a state (or was swapped for something else) is refused and can only be
  discarded, which moves it aside inside the protected folder.
- **What a saved state can do.** It is a Windows display configuration plus
  the owned outputs' ids and sizes. Whoever restores it (this user's worker,
  or later an administrator's) passes it to `SetDisplayConfig` and asks the
  service for the owned sizes it names, which the service validates as for any
  size request. Changing the display layout, resolution or which display is
  on is something a standard user can already do in Windows Settings, for the
  whole machine. The service never treats the content as anything else.
- **Replacing someone else's state.** `save` and `remove` name the exact file
  they replace, so a delayed or repeated request cannot overwrite a newer
  state. A user can still remove or replace the state while their own
  operation runs; what is lost is the pre-stream display layout of the
  machine, not anyone's data, and they could change that layout directly.
- **Another person's stream.** The state carries the label of the stream that
  wrote it. `load` replaces it with the constant `restricted`; the file keeps
  it for administrators' diagnostics.
- **Another session.** A worker of a session that is not the console's active
  one (disconnected by fast user switching, RDP) is refused everything; a
  locked console session can read but not write. Each pipe has one instance,
  first-instance only, opened by the exact process the service created
  (`UserWorker`), so no other process of that user or another user is on it.
- **Flooding.** Requests are bounded to one 64 KiB packet and are served only
  while the service's own operation reads that pipe.
- **Unchanged.** The secure-desktop helper (`secure_desktop_*.hpp`) is not
  touched: an unprivileged worker gets no SYSTEM capture or input beyond what
  the service already gates. No Windows policy or security setting changes.

### Limits for a standard user

- **Elevated windows.** If a standard user starts a program with an
  administrator's credentials (a UAC credential prompt), that window belongs
  to a higher integrity level than the worker. Windows does not deliver the
  worker's input to it, so the input of such a stream goes through the SYSTEM
  injector ([system-input.md](system-input.md)). An administrator's worker has
  the linked full token.
- **A stop while the service is stopping.** An administrator's worker restores
  from a protected receipt even then. Another user's worker cannot; the state
  stays and the next service start's recovery restores it.
- **Other session features.** Shared folders, USB, printing, the clipboard,
  sound, the preview picture and Host settings for a standard user are in
  [standard-user-devices.md](standard-user-devices.md).

## State file

`C:\ProgramData\Multitap\Host\private\display-v2.state`, inside the Host's
protected machine folder (SYSTEM and Administrators only). It is JSON with
schema `multitap-display-v2`, version 1:

- `session`: the operation that wrote it;
- `owned`: the owned outputs at that moment (public id `0`/`1`, adapter LUID,
  target id, size);
- `console`: the identified Proxmox console output, or `null`;
- `paths`, `modes`: the exact active `DISPLAYCONFIG_PATH_INFO` and
  `DISPLAYCONFIG_MODE_INFO` structures, hex encoded;
- `off`: the displays (adapter LUID, target id) that were connected but off at
  that moment, at most 64. Missing in the Console's restore point and in files
  written by older Hosts;
- `came`: `paths` and `modes` of the displays that a restore which did not
  succeed knew to have come during the stream (below). Missing otherwise.

Writes go to a temporary file and replace the old one atomically. A file that
cannot be parsed, or that does not re-encode to the same bytes, is moved aside
as `display-v2.state.bad` and ignored. A restore whose read of the file fails
(another program holding it at that moment) keeps the file and fails with
stage 3; the next automatic attempt reads it again, and after six unsuccessful
attempts it is moved aside like a stale state. Outputs of an older Multitap
virtual display driver that the Host has positively identified as retired are
never saved or restored.

A new stream keeps an older unrestored state as the true original. A state
from an earlier boot is the exception (see below): it is replaced by the
current configuration.

## Console identification

Adapter numbers and display names are not identity. The Proxmox console output
is identified only from a proof the broker supplies (the VM's machine UUID and
its Proxmox display model, currently only standard VGA without a primary
passthrough GPU: `server/src/stream-console-profile.mjs`) matched against the
exact display adapter (`native_stream_console_identity.hpp`). Without a proof, or with an ambiguous
match, no console is identified. The console is switched off for the stream
either way; identification adds two things: Windows re-activating the console
during a change is recognised and undone, and a restore that cannot put the
exact saved configuration back still brings the console up alone, so the VM is
never left without a usable display.

## Start (one output)

1. Refuse an unsupported size before anything changes (the provider's mode
   limits).
2. Save the state file unless an older unrestored one exists.
3. If output `0` is not at the requested size, ask the service to change it.
   The SDK recreates the target; v2 waits up to 5 s for Windows to list it.
4. Apply a configuration that contains only the owned output, at (0,0) and
   therefore primary, at the requested size. Every other display is left out
   of the supplied configuration, which switches it off. The plan is validated
   first, applied with `SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_VIRTUAL_MODE_AWARE`,
   and retried once with `SDC_ALLOW_CHANGES`.
5. Settled means: the owned output is active exactly once at the requested size
   at the origin, the identified console is inactive and nothing overlaps the
   owned output. Windows may still apply a layout of its own after a monitor
   arrival, so v2 re-plans from a fresh query up to five times.
6. Capture must then bind exactly that output (bounded 2.5 s; two readings that
   show Windows' layout changed again end that wait sooner). A failed binding
   re-runs the change from fresh state: at least three rounds, and more until
   7.5 s have passed since the first change was made.

Any failure restores the saved state.

The start does not depend on how the displays stand at rest: output `0` may be
off (standby), or on beside a PC's monitor and not primary. The Host advertises
`startPrimaryProtocol:'start-primary-v1'` wherever this start runs (display
manager v2 with the native display selected), and the broker then admits a
physical PC's initial viewport without requiring `0` to be primary at rest
([remote-session-protocol.md](remote-session-protocol.md#initial-viewport-epoch-v1)).

## Resize

The client debounces window changes (650 ms) and sends one at a time. A resize
does not take a new snapshot: SDK size, then the same plan and verification as
a start. A failure restores the saved state and the stream ends
(`stream.resize.failed`). The Windows client then reconnects once at the
current window size.

## Independent outputs (모든 모니터 사용)

A `tracks-v1` stream names exactly the owned outputs; the output count is a
separate earlier step (next section). A group that does not match is refused
with nothing changed.

- When both outputs change size they change in one SDK reconfiguration, so
  Windows reacts to one set of target recreations.
- Output `0` is primary at the origin. Output `1` keeps the client's requested
  offset from it (left, right, above or below); an overlapping request is
  refused.
- Every other display is off, as for one output.
- Verification checks both owned places exactly; then capture must bind one
  source per output (bounded 2.5 s).

A failed group resize restores the saved state and reports
`stream.tracks.resize.failed`. As a last resort the Host can instead put the
stream's previous group back in place and report
`stream.tracks.resize.restored`; the session then continues at the previous
sizes.

## While the stream runs (layout-keep-v1)

Windows can lay its displays out again by itself: a moment after a change was
confirmed, or when a monitor is switched on, off or plugged in. The stream's
output is off then, or it lies beside a display that came on. Code:
`layout_keep.hpp`, `ownedOutputsPlace` in `capture_follow.hpp`,
`DisplaySessionV2::reapply`.

The capture thread checks the monitors every 100 ms. What it finds decides:

| The stream's outputs | What happens |
|---|---|
| in their place, alone | nothing (an application's own display mode is followed as before) |
| one is off, none is the primary, or another display lies over one | the layout the last change had verified is put back by the same plan and proof, each output on the display source it had, and the capture is made again |
| in their place, with another display on beside them | that display is switched off again, without a new capture |

A put-back makes no SDK call and writes no state file. A failure ends nothing
by itself: the capture waits 8 s for its outputs as it did before. Three failed
put-backs in a row, or twenty in a minute, and it waits without asking again.
Of the time Windows takes, up to 4 s are added to those 8 s, so that the wait
ends before the service's own limit of 15 s without video. A display beside the
outputs takes nothing from the picture: it is asked off once, for 1 s, and when it
stays on or comes back three times in ten minutes it is left on for ten minutes.
Under a UAC prompt the desktop cannot be changed; the layout is put back once
the desktop returned.

A display that comes on during a stream goes off with the others here, and is given
back when the stream ends ("A display that comes during a stream" below).

## Output count 1 ↔ 2

`host.display.configure` changes how many owned outputs exist, outside a
stream. It is a persistent user choice, not a temporary stream layout:

1. Save the state file unless an older unrestored one exists. A request for the
   current count changes nothing.
2. Ask the service for the new count. Output `1` is added at output `0`'s size
   or removed; output `0` is never touched.
   At rest (no owned output on, another display on) the rest of the change is
   `countAtRest`: the plan is the configuration before the change with the
   owned outputs off, applied with `SDC_SAVE_TO_DATABASE` (without it if
   refused); settled means every owned target present and off and every other
   display at its previous mode and place. Steps 3 and 4 below are for owned
   outputs that were on; the last look of step 4 is for both.
3. Plan: output `0` at the origin, output `1` directly to its right. Every
   display that was active before the change, the console included, is
   supplied again with its previous modes and placed to the right of the owned
   outputs. Displays that were inactive before stay inactive, so a console that
   Windows switched on while a target appeared or disappeared is off again. A
   count change never switches off a display the user had on.
4. Settled means the owned outputs are at their sizes and places, no departed
   owned target is still active, and every other display has its previous
   active state, mode size, refresh rate, rotation and pixel format. Up to
   three re-plans. Then capture must list exactly the owned outputs with
   output `0` primary (at rest: list none of them).
   When that look fails, Windows may have laid its displays out once more
   after they had settled: the change is settled and looked at again, three
   looks in all, before it counts as failed.
5. On success the snapshot this operation created is deleted: the new layout
   is Windows' current configuration and the baseline of the next stream
   (its stop leaves owned outputs beside another display off: step 2 of "Stop,
   failure and recovery"). On failure the previous count is put back first,
   then the snapshot is restored.

The service applies the requested count only while the operation is current
(applied, not cancelled, before its deadline, unlocked console). Putting the
previous count back after a failure is always allowed. The change gets the
operation's remaining time minus 15 s; each private call is bounded to 5 s and
the restore to 10 s, so the whole operation fits in the 30 s result wait.

One stream sets the count itself (`startAlone`): one that was opened while Windows was
locked ([lock-stream-v1](remote-session-protocol.md#lock-screen-in-the-stream-lock-stream-v1)).
An app sets one output before it starts such a stream, which Windows refuses while it is
locked, and with two in the lease a stream of `0` alone is never verified. After the
unlock the worker changes the count to one and then prepares the display. The service
grants it that, and only the count 1, while it has told that stream's worker to prepare its
display and that session's Windows is unlocked.

## Stop, failure and recovery

Restore runs on stream stop, on any failed change, and from the service's
background recovery. With no state file there is nothing to do.

1. Put active owned outputs back to their saved Windows CCD source sizes;
   the SDK's cached target size can differ. For an output that was inactive,
   use its saved SDK size. This also applies to state files written by older
   Hosts. Put both outputs back in one SDK call when
   possible; best effort) and wait up to 3 s for Windows to list them.
2. Apply the saved active paths of the other displays with their saved modes.
   An owned output never stays on beside them: a PC's monitor or a VM's own
   display (console, vGPU head) is not extended by an invisible screen. That
   holds for one made for the stream or by a count change and for one that
   was already on at snapshot time (left on by an earlier Host). Where an
   owned output leaves a gap, the displays to the right of the origin close
   it; where it was primary, the others slide so that the top-left one is at
   the origin. Only when nothing else would be active (a VM without a display
   of its own) do owned outputs come back: those saved active at their saved
   positions, mapped by public id to the current SDK targets (target ids
   change when the SDK recreates them), else the current ones appended to the
   right. A count is kept either way: both outputs still exist, off. A plan
   that leaves owned outputs off beside another display is applied with
   `SDC_SAVE_TO_DATABASE` (on the apply, never the validation), so Windows
   remembers that layout like the user's '1에만 표시'; otherwise it extends
   onto an owned output again the next time one is plugged (the SDK size here,
   a restart; seen on a VM 2026-11-15). If Windows refuses the save, the same
   layout is applied without it. The CCD wrapper (`nativeCcdWireConfigure`)
   compares the validation's flags with the apply's without
   `SDC_SAVE_TO_DATABASE`; counting it refused every saving apply before Host
   1.1.19, so no layout was saved until then.
3. Verify that every expected target is active, owned outputs that came back
   have their saved sizes and positions (including which owned output was
   primary), other displays have their saved modes, and the console is active
   if it was before. Then delete the state file.
4. If the exact restore fails and the console was active in the saved state,
   activate the identified console on its own (saved modes, then a
   topology-only `SDC_TOPOLOGY_SUPPLIED` request) and delete the state file.
5. Otherwise keep the state file for the background recovery.

**A display that comes during a stream.** Somebody switches a monitor on or
plugs it in while a stream runs, or the driver of the machine's card is
updated, which gives every monitor on it a new identity. The state file cannot
name such a display, and the stream switches it off at its next change like
every other one. Each start, resize and put-back therefore notes the displays
it finds on (`DisplaySessionV2::see`), and the restore adds what has come and is
still connected to the saved configuration (`displayV2Arrivals`): at the place
Windows gave it beside a saved display, or, where that does not fit, to the
right of the others.

- When Windows itself had shown just these displays together, in their saved sizes,
  they come back in its arrangement, about its main display (a notebook in its
  dock: the monitor there), and Windows remembers it. A layout with a place
  chosen here is applied without `SDC_SAVE_TO_DATABASE`: it would take the place
  of one the person has arranged.
- If Windows does not bring them all back together, the saved configuration is
  restored alone, and is not remembered either: what came is off in it.
- A display that the state lists as `off` is not new: it goes off again, except
  when no other display would be on.
- A restore that does not succeed (a stream that ended locked) notes what came
  in the state file (`came`), beside the saved configuration, which stays as it
  is: the next attempt's worker has not seen the stream. A worker that is not an
  administrator's cannot write the file while the session is locked. The service
  knows of the display all the same (stage 263), and at a lock Windows shows it
  again by itself ("Locked or signed out", below). A worker that dies leaves no
  notes: a monitor that is off by then stays off until the next lock.
- The worker tells the service of each such display once, when a change of the
  stream finds it on (hostAction 200, stage 263).
- A saved display whose adapter is gone does not hold the restore back when
  another display has come: its monitor is that other one under a new identity.
  An identified console still does.

A stream's stop counts as clean once its worker has exited. A state file left
by a failed restore belongs to the background recovery and does not hold back
the broker's cleanup or the next stream.

**Background recovery.** While a state file exists and no stream, console
preparation, display operation or other recovery is running, and the console
session is unlocked, the service starts a worker that runs `worker.v2.restore`
once. The signed-in user need not be an administrator, nor the user whose
stream left the state: a stream that ended with its session (sign-out) is
restored at the next sign-in of anyone. Attempts back off from 5 s, doubling to 60 s; unlock and logon reset the
backoff. A stream start that finds a recovery running is refused for that
moment with `host_maintenance`.

**Locked or signed out.** A stream that ends because Windows was locked, or
because its user signed out, leaves its layout in force: the owned outputs
alone. A PC's own monitor would be dark at the lock screen, where the person has
to sign in. While there is another display to show it and nobody is at an
unlocked console session, the service therefore stops its SDK controller as it
does for a console without an administrator (the console park in
[console-display-mode.md](console-display-mode.md)): the owned outputs leave and
Windows falls back to the machine's own displays. When somebody unlocks or signs
in, the outputs come back first, and the background recovery restores the state
after them.

- Another display is one that the state file names as on, or one that came during
  the stream: noted in the file (`came`), or told by the stream's worker. A PC
  whose only monitor was off when the stream began has no other sign of it.

- Only a layout that a stream of this service run left. After a start of the
  service or of Windows, the displays that are on are the ones Windows chose
  without the owned outputs.
- A state that names an identified Proxmox console is left as it is: nobody sits
  in front of it, and opening the Console takes the outputs away by itself.
- Outputs that are busy are asked for again every second. Outputs that could not
  be let go of in order recover by themselves, and nothing more is tried before
  somebody unlocks or signs in.
- Record: hostAction 215, stage 3 taken away or not (`cause` 1 nobody signed in,
  2 locked; `error` 1 the SDK owner refused, or failed with `changed`), stage 4
  called back.

**Removing the Host.** A state that still waits when the Host is uninstalled
(Windows locked, its user signed out) keeps nothing back: no service is left to
restore it. The cleanup (`host_removal.hpp`) takes away the owned outputs' device,
its driver package, the certificate and then the state file, and Windows shows
the machine's own displays as it keeps them without ours. hostAction 285 says
so with `recovery`. Hosts up to 1.1.124 removed nothing in that case (285
`error` 7).

**Restarts.** Adapter LUIDs are valid for one boot. Before restoring, v2 checks
that every adapter and console target the state names still exists and that no
saved target is now an owned output. Displays that are on and that the state
does not name have come since (above) and stay on. Anything unresolved is not
restored, so a stale state can never turn into a configuration that switches off
the display Windows uses now. A state whose named adapters are all gone was
saved before a Windows restart: the next start replaces it, and the background
recovery leaves the displays that are on as they are and deletes it. A state
with a gone adapter is retried instead when nothing has come in its place, or
when it names an identified console; after six unsuccessful attempts the worker
is told to discard it.
A display that was listed, off, when the restore began and that Windows
switches on in reaction to the restore's own SDK size change is switched off
again when a recorded display stays on beside it; without one (the console not
identified) it is refused as an unrecorded display.

**v1 leftovers.** On its first recovery pass the service moves the files of the
older transaction model (`native-stream-profile.json`,
`native-stream-launch.json`, `native-stream-retirement.json`,
`native-stream-expired-console.json`, `native-stream-viewport-commit.json`,
`native-stream-reclaim.json`) into `private\display-v1-archive\<stamp>\`. If
the v1 profile still had the console switched off, its pre-stream topology
becomes the v2 state, so the ordinary recovery brings the console back.

## At rest (standby)

Without a stream, owned outputs are not an invisible screen beside a PC's
monitor or a VM's own display (console, vGPU head).

- **Standby.** Every owned target is present and available but off while
  another display is on in the console session. The at-rest readers (the
  service's probe, Host settings, `--diagnostics`) report it as `standby`
  (`nativeDisplayStatus(true)`, `nativeStandbyMonitors`). The outputs are the
  lease sizes in the place a stream gives them (Start, Independent outputs):
  `0` primary at the origin, `1` right of `0` (top-aligned); no device name,
  nothing captures them. `0` must be primary: the server admits an initial
  viewport on a PC (and on any Host without the console profile) only when the
  advertised `0` is primary (`initialViewportSupported`).
- **Ready to stream.** `DisplayState::streamable()` is ready (on) or standby.
  The Host offers streaming, the virtual display, viewport provisioning,
  monitor control and the profile and track capabilities from it. Admission
  reads the lease only, and the v2 start switches the outputs on before
  anything reads their geometry; capture and every stream-path check keep
  `ready()` (on).
- **The probe on a new lease.** It used to switch the outputs on
  (`worker.native.activate`, `activateNativeTopology`), which extended the
  desktop again after every SDK size change and restart. Under v2 it first
  asks the rest step (`planDisplayV2Rest`, `applyDisplayV2Rest`): with another
  display on, owned outputs that are on go off (the other displays as they
  are, gaps closed, `SDC_SAVE_TO_DATABASE` on the apply, without it if
  refused); owned outputs already off are left alone. Only a fresh probe that
  shows standby counts; anything else, and a VM without a display of its own,
  falls back to switching the outputs on as before. Standby verifies the lease
  generation like an activation (`activationVerified`).
- **A count change at rest** (Output count; `countAtRest`) changes the SDK
  count only: the outputs stay off, every other display keeps its mode and
  place (the primary included) and the layout is saved. The worker's prepare
  probe knows standby (`workerDisplayProbe(true)` under v2); a strict probe
  refused every count at rest with `display_control_unavailable`, so a client
  connecting with another count than the Host's (a fresh Host has 2) could not
  connect (Host 1.1.17-1.1.18). The result is standby with the new count.
- **Owned outputs on again at rest** (a monitor waking or plugged back, a dock,
  Win+P, the activation fallback) with the same lease: every read-only probe
  (`worker.probe`, `workerDisplayProbeAtRest`) that finds an owned output on,
  or the owned outputs not matching the lease (clone, one of two on), beside
  another display runs the same rest step. The service never probes during a
  stream or a display operation. Before Host 1.1.19 only a new lease did, so an
  output Windows switched on stayed on with `0` not primary and a PC refused
  every connection (`initial_viewport_unavailable`) until the Host restarted.

## Private call robustness

- Session packets that reach the worker while it waits for an SDK reply
  (`stream.lossless`, `ping`, `stream.tracks.ready`, `stream.bitrate`,
  `stream.resize`, `stream.tracks.resize`, `display.scale`) are queued (at most
  256; only the newest `stream.lossless`) and handled after the change.
  Anything else still ends the call.
- A reply that carries another call's nonce (a timed-out earlier call) is
  skipped.
- A refused or lost SDK reply is asked again up to twice; the size change is
  idempotent.

## What v2 never does

It never saves a stream's layout to Windows' display database: `SDC_SAVE_TO_DATABASE`
is used only by a restore that leaves owned outputs off beside another
display (step 2 of "Stop, failure and recovery"), and not when v2 itself chose a
place for a display that came during the stream. It never uses the
`SDC_TOPOLOGY_EXTEND`, `CLONE`, `INTERNAL` or `EXTERNAL` shortcuts, changes drivers, restarts Windows or
changes security settings. Capture selects only owned outputs; when none is
ready the stream fails instead of falling back to the console or another
display.

## Diagnostics

v2 reports fixed numbers only, as `hostAction` events in the Host diagnostics
([host-diagnostics.md](host-diagnostics.md)):

| Action | Meaning |
|---|---|
| 210 | stream start (`changed` = console switched off); the stream's preparation record (200) carries stage 100 + v2 stage |
| 202 | resize; stage 100 + v2 stage on failure, 400 = console switched off again, 410/411/412 = queued packets, SDK retries, capture re-plans, 420 = group restored in place, 430 = refused before anything stopped (resize-accept-v1; `error` 1 = desktop not available, such as a UAC prompt, 4 = display mode) |
| 200, stage 260 | the stream's layout put back (layout-keep-v1). `error` = result (1 already right, 2 put back, 3 the desktop cannot be changed now, 4 failed) + 16 × where (1 at a start, 2 running, 3 after a UAC prompt; + 8 when only a display beside the outputs was to go off) + 256 × times asked + 65,536 × milliseconds until the outputs were in place |
| 200, stage 261 | the capture found its graphics device gone and goes on with a new one (a driver reset or update; `error` = Windows' reason, [x264-encoder.md](x264-encoder.md)) |
| 200, stage 262 | a call of Windows the session worker waits for (display-watch-v1, below) |
| 200, stage 263 | a display that the stream's original does not name was found on (`error` = how many so far): somebody switched a monitor on during the stream |
| 200, stage 264 | the worker of an administrator's desktop has no ordinary token to open copied files with (`error` 1 = the service could not give it, 2 = what it gave is not that token): no file can be copied out of the desktop during this stream, which goes on ([remote-session-protocol.md](remote-session-protocol.md), "Integrity levels") |
| 212 | output count change; an extra row with stage 412 when the last look had to be repeated (`error` = how often) |
| 214 | restore or background recovery (`changed` = console-only fallback; `stale` = saved adapters missing; `items` = displays that came during the stream and are on again). Stage 0 = no answer; `cause` 1 = the helper process never opened its pipe, 2 = it did and gave none |
| 215 | stages 3 and 4: owned outputs taken away at a locked or signed-out console, and called back; stages 1 and 2: the console park |
| 216 | v1 files archived |
| 218 | display manager selected (`changed` = v2) |

**A call that does not come back (display-watch-v1).** A display function of
Windows can stand still, and with it everything behind it: the worker, then
every new process, then a restart. The worker marks each call it makes at a
stream's start, while it runs and at its end (`display_call_watch.hpp`,
`display_call_marks.hpp`). A call that takes 3 s is recorded while it still
stands, by a thread that only waits and writes to the worker's pipe, and once
more when it comes back. `error` = call + 32 × phase (0 start, 1 running,
2 end) + 128 when it came back + 256 × milliseconds. A record without the second
one means that Windows had not answered by the time the worker was given up.

| Call | What the worker waits for |
|---|---|
| 1, 2, 3 | the capture's end, the clipboard's end, the speakers' sound |
| 4, 5, 6 | the Windows scale: its thread, reading, changing |
| 7 | the outputs in the service's lease |
| 8 | whether this desktop may be changed now |
| 9, 10, 11 | `QueryDisplayConfig`, `SetDisplayConfig` asking only, `SetDisplayConfig` changing |
| 12 | an output's size, by the service and the display driver |
| 13 | the state file |
| 14 | the outputs as Windows shows them to programs |

A worker without a stream (background recovery, a count change) writes none.

v2 stages: 1 not eligible, 2 display query, 3 state file, 4 SDK size or count,
5 owned target missing, 6 apply, 7 verify, 8 another display changed, 9
internal. At stage 8 `error` says what differed: 1 count, 2 identity, 3 size,
4 refresh rate, 5 rotation, 6 pixel format.

## Configuration

`displayManager` in the Host's `settings.json`, else in `native-display.json`:
`"v1"` selects the older transaction model, anything else or nothing selects
v2. The value is read once when the service starts.
