# System input and the secure-desktop helper

Two SYSTEM children of the Host service exist so that a stream can be operated
like the physical console. Both are the service's own image, started by the
service in the stream's console session, and both end with the stream.

| | Secure-desktop helper | System injector |
|---|---|---|
| Entry | `MultitapHost.exe --secure-desktop-helper-v1` | `MultitapHost.exe --system-input-v1` |
| Desktop | `winsta0\Winlogon` | `winsta0\Default` |
| Runs | only while a security prompt shows on the secure desktop (UAC with the secure desktop on) | for the whole stream, or from the first window its worker cannot reach, or from the first time the client holds the mouse (below) |
| Captures | the stream's one output, for the worker to encode | nothing |
| Injects | on the secure desktop only | on the user's desktop only |
| Code | `secure_desktop_*.hpp` | `system_input.hpp`, `system_input_entry.hpp`, `held_*.hpp` |

## Why the injector exists

Windows drops input a process injects into a window whose process has a higher
integrity level (UIPI). `SendInput` reports no error when that happens.

* A standard user's stream worker runs at medium integrity. It cannot operate
  any elevated window, and it cannot answer a UAC prompt that Windows shows on
  the user's own desktop (`PromptOnSecureDesktop = 0`: `consent.exe` is then an
  ordinary window at System integrity). Seen on a test VM: the prompt was
  in the stream, the keyboard did nothing, and the pointer was pulled back to one
  place (it stopped at the prompt, and the Host's cursor channel reported the
  stuck position to the client as an application warp).
* An administrator's worker runs with the elevated token (High). It reaches
  elevated windows, but not those of a SYSTEM process on the user's desktop: the
  question before a driver is installed ("Windows Security", seen on a user's
  desktop: no click and no key arrived), or `consent.exe` with
  `PromptOnSecureDesktop = 0`.

## Which stream gets it

When the stream's relay starts (`sysinput::systemInputNeed`):

| Worker | UAC policy | Injector |
|---|---|---|
| below High (standard user) | any | yes, all input of the stream |
| High (administrator) | `PromptOnSecureDesktop = 0` and `ConsentPromptBehaviorAdmin != 0` | yes, all input of the stream |
| High (administrator) | secure desktop on (Windows default), or prompts off | not yet: the worker injects until it meets a window it cannot reach |
| any | independent outputs (모든 모니터) | decided by the two rows above, like one stream |
| any | the client holds the mouse (pointer-hold-v1) | yes, from the first `pointer.hold` on, all input of the stream |

A worker without an injector looks ten times a second at the window in front and
at the one where the client last pointed (`input_reach.hpp`; Windows also drops a
pointer movement over such a window, so the pointer's own place does not tell).
As soon as one of them belongs to a process above the worker, the worker says so
(`worker.input.reach`, levels only) and the service starts the injector, which
then takes all input for the rest of the stream. A press that is the first
sign of such a window (it is not in front and nothing pointed at it in the
100 ms before, as with a finger) still goes to the worker and is lost; the next
one arrives. What the worker had pressed is
let go of by both when the client lets go of it, and a finger that was down in
the worker ends there. The
worker asks again every 2 s while the input still comes to it unmarked; the
service starts at most eight injectors for one stream.

All input of a stream with an injector goes through it. Switching back when the
window is gone was not chosen: a prompt can appear between two events.

The two policy values are only read. No policy or registry value is written.

## The way of one input

```
client -> broker -> service (ServiceBridge::control)
   -> secure-desktop helper, while it streams a prompt on the secure desktop
   -> otherwise the system injector's pipe  -> SendInput on winsta0\Default
      and the worker's pipe, marked "systemInput": true
   -> otherwise the worker (as before)
```

The worker does not inject a marked input. It keeps its bookkeeping for it: the
cursor mark (so the cursor channel does not report the injector's move as an
application warp), the capture wake and the latency sample. The number of hops
from the service to `SendInput` is the same as before (one pipe).

What the injector takes is what the worker takes: keys, absolute moves,
buttons, wheel, and by the session's own grants relative mouse (게임 마우스),
text-input-v1, touch-input-v1 and pen-input-v1 (the pen device is then the
injector's own). Ctrl+Alt+Del stays refused by the same code
(`RemoteInput`). The stream's rectangle on the desktop comes from the worker
(`worker.input.area`, sent at the start and after a mode change); positions are
fractions of that rectangle and are refused when it is not inside the physical
desktop (DXGI output rectangles, which are never DPI-virtualized).

## The held pointer (pointer-hold-v1)

While the client holds the mouse ([the messages](remote-session-protocol.md#held-pointer-pointer-hold-v1)),
its places become the movement of the Host's own USB mouse
([usb-redirection.md](usb-redirection.md)). The part that looks at the pointer
after every report has to run in the user's session, and only the service has the
mouse, so they share the work:

```
client -> broker -> service -> the injector's pipe -> HeldPointer (held_pointer.hpp)
   -> records of 64 bytes on a second pipe -> service (pointer_hold.hpp)
        a report     -> the Host's USB mouse -> Windows
        a standing   -> pointer.held -> broker -> client
        counts, once -> the records below, also for each window that was in front
```

* The second pipe is made like the first one: unnamed for others (one instance,
  a DACL that admits SYSTEM only), both ends opened by the service, one of them
  inherited by the injector.
* The service tells the injector `{"type":"system.hold", on, device}`: whether the
  client holds the mouse, and whether Windows reads the USB mouse. A client's
  message of that type is refused.
* Keys, text and touch are injected as ever, in the client's order: a button that
  waits for its place keeps the keys behind it waiting too, and what is injected
  right behind a button waits until its report has reached Windows (2 ms), so a
  Ctrl+click stays one.
* A button that is down when the hold ends comes up by the client's own release.
  Whatever else ends (the injector, the stream, the client's connection), the
  service lets go of the mouse's buttons.
* The injector for a client that takes the mouse is started beside the relay's
  thread, so the pictures go on, and gets the input once it says that it takes
  it (an event it inherits). Until then the worker injects. It ends when the service
  no longer reads its records, and one that is gone while the client holds the mouse
  is started again (at most eight in a stream).

## Independent outputs (모든 모니터)

The client names an output and a position on that output's picture. Only the
worker's track plan knows where that output is on the desktop right now, and
whether the client's plan is still the current one. So the worker still places
every input, but it does not inject it:

```
client -> tunnel -> service: keeps the client's event, numbers it
   -> worker (marked, "systemSeq": n): the track plan admits it exactly as before
      (session, topology, the output and its epoch, the client's acknowledgement)
   <- worker.input.track {seq: n, ok, px, py}: ok and, for a positional event,
      the desktop pixel
   -> injector: the CLIENT's event and content with that pixel -> SendInput
```

* The worker supplies a position and nothing else. An `event`, key or button in
  its answer is never used; a position answered for a key is ignored.
* Answers are taken in order. An answer for an input that is not the next one
  waiting drops the ones it skipped; a second answer, or one for nothing that
  waits, injects nothing.
* Nothing is guessed. An input is dropped and counted (246/23) when the plan
  refuses it (an output that is gone or changed, an old topology, a plan the
  client has not acknowledged, a malformed event), when a positional event gets
  no usable pixel, when the worker does not answer within 2 s, or when the pixel
  is not on the physical desktop (the injector's own 246/14).
* Nothing stays pressed. A key that such a dropped input lets go of is let go of
  without a position, and so is a button whose press went to the injector. An
  `input.reset` waits for the inputs before it, so that a press does not go down
  after it.
* There is no stored geometry outside the worker: every input is placed against
  the plan under the plan's lock, and the answer is written under that lock, so a
  mode change and the inputs around it stay in order.
* Independent outputs take keys, positions, buttons, wheel and, by their own
  grant, 게임 마우스 movement. Text and touch were never part of their input and
  stay refused by the plan.
* The injector takes a desktop pixel as a fraction of the physical desktop
  (DXGI). The product binds at most two independent outputs today; the
  placement itself is tested for three.
* One more pipe round trip (service to worker and back) is on the way of such an
  input compared with one stream. It is not measured on a real worker.

## The secure desktop on independent outputs

* **The stream stays** (`track_source.hpp`). While the secure desktop of the
  unlocked session shows, every output codes a still picture on its own
  encoder: the notice, or its helper's frame. When the desktop returns every
  capture is made again (up to 3 s of attempts) and each output goes on with an
  IDR. A lock under the prompt and the 10-minute notice limit end the stream as
  `no_interactive_session`, as for one output.
* **One helper per output** (`secure_desktop_tracks.hpp`). The secure desktop
  is one desktop across the outputs; each output of the stream gets the same
  SYSTEM helper a single stream gets, bound to exactly that output's rectangle.
  Every `worker.secure.*` message of such a stream carries `output` (0 or 1);
  the service keeps one launch state per output and answers with the same
  number. A helper that fails leaves the notice on its own output only.
* **Input.** The worker's track plan places each input exactly as it does for
  the injector (a desktop pixel, nothing else) and the service writes the
  client's own event to a helper: a positional event to the helper whose output
  the pixel is on, which takes a pixel only inside its own output; keys and
  other events without a position to one helper, the same one for as long as
  it shows the prompt. This also holds for a stream without an injector (an
  elevated worker): only while a helper shows the prompt is its input placed
  and written by the service; otherwise the worker injects as before.
* **Not covered.** A drag that starts on one output and ends on the other
  under the prompt (each helper releases only what it pressed). An output
  whose helper does not show the prompt takes no input.

## Boundary

* Input comes only from the service's control path, which carries the
  authenticated client's input of this desktop's own stream. The worker never
  carries input to the injector, and a `systemInput` field a client sends is
  removed by the service.
* Nothing is named. The input pipe has one instance, a DACL that admits SYSTEM
  only, and both ends are opened by the service; the child inherits exactly its
  handles (`PROC_THREAD_ATTRIBUTE_HANDLE_LIST`). The injector's token is the
  service's own token with the session set; no other process's token is used.
* The injector is in the service's worker registry (a service stop waits for
  it) and in a kill-on-close job held by the relay. It ends when the relay ends,
  when the worker exits, and by itself when its session is no longer the
  active, unlocked console session signed in as the stream's user (checked at
  most 50 ms apart; the input desktop is checked for every input).
* While the input desktop is not the user's (secure desktop, lock screen) the
  injector injects nothing. On the way back it releases what it held. The
  secure-desktop helper's rules are unchanged. A client that was told
  `movement:true` (pointer-hold-v1: a game hides its cursor) is told
  `movement:false` as the other desktop takes the input, so that it sends
  places again and a prompt can be pointed at; back on the user's desktop it is
  told how the pointer stands there. The helper takes the pen frames of a
  granted session as a mouse (pen-input-v1).
* It has no capture, no encoder, no socket, and writes no policy value.
* Only counts are recorded, never a key, a text or a position.

### Threat notes

* A process of the user (including a compromised worker) cannot make the
  injector press anything: it has no handle to the pipe, cannot open it by name
  (access denied; one instance), and the worker's messages to the service carry
  no input. It can report a wrong rectangle (`worker.input.area`): the client's
  own positions would then land elsewhere on the desktop. It cannot choose keys
  or clicks.
* The remote user gains what a person at the console has: they can type into
  elevated windows and answer UAC prompts of their own session. That is the
  decision. They gain nothing while the session is locked, signed out or not the
  console session, and nothing in another session.
* The secure desktop is not weakened: with `PromptOnSecureDesktop = 1` prompts
  stay on the secure desktop, where only the secure-desktop helper acts, under
  its own rules.
* On independent outputs a compromised worker can misplace the client's own
  pointer (answer a wrong pixel) or make inputs disappear (refuse them). It
  cannot choose what is pressed and cannot inject when the client sent nothing.
* A worker can ask for the injector without a reason. It gains nothing by it:
  the injector takes only the client's own input.

## Records

`hostAction`, values `{action: 200, stage: 246, error, ok: true}`,
`error = kind | value << 8`. All are observations.

| kind | written by | value |
|---|---|---|
| 1 | worker, when a secure-desktop helper ends | inputs the helper received (written even when 0) |
| 2 | 〃 | inputs Windows accepted |
| 3 | 〃 | dropped by the allowlist |
| 4 | 〃 | not accepted (malformed, outside the output, or 5) |
| 5 | 〃 | `SendInput` failures |
| 6 | 〃 | last `SendInput` error (Win32 code) |
| 7 | service, when a secure-desktop helper ends | inputs written to the helper |
| 8 | 〃 | inputs kept for the worker while a helper was held but not showing |
| 9 | 〃 | failed writes to the helper |
| 10 | service, when a worker without an injector asks for one | the window in front, or where the client points, is above the worker: worker level \| window level << 4 (2 medium, 3 high, 4 system, 15 not readable) |
| 11 | service, when the injector ends | inputs the injector received (written even when 0) |
| 12 | 〃 | inputs Windows accepted |
| 13 | 〃 | dropped (not an input, or not granted to the session) |
| 14 | 〃 | not accepted (malformed, outside the output, no rectangle yet, or 15) |
| 15 | 〃 | `SendInput` failures |
| 16 | 〃 | last `SendInput` error |
| 17 | 〃 | not injected because the input desktop was not the user's |
| 18 | service, at the stream's start or after 10 | the injector was started: worker level \| reason << 4 (1 worker not elevated, 2 elevated worker with prompts on the user's desktop, 3 the worker met a window it cannot reach, 4 the client holds the mouse) |
| 19 | 〃 | the injector could not be started (same value); the worker injects as before |
| 20 | service, when the injector ends | inputs written to the injector (written even when 0) |
| 21 | 〃 | failed writes |
| 22 | 〃 | inputs given to the worker because no injector was alive |
| 23 | 〃 | independent outputs: inputs not injected because the worker did not place them (refused, no position, no answer) |
| 24 | 〃 | independent outputs: inputs the service asked the worker to place |
| 25 | 〃 | independent outputs under a secure desktop: placed inputs written to a secure-desktop helper. For a stream without an injector 23, 24 and 25 are written on their own |
| 26 | service, at the end of a stream whose client held the mouse | reports sent to the USB mouse |
| 27 | 〃 | places the client named |
| 28 | 〃 | reports that corrected an earlier one |
| 29 | 〃 | buttons and wheel steps that did not wait for a late report: they went right behind it, with the rest of the way in their own |
| 30 | 〃 | the longest a button waited, in microseconds |
| 31 | 〃 | reports given up: nothing had come from the mouse for three seconds, or a later one came without them |
| 32 | 〃 | changes between places and movement |
| 33 | 〃 | how often the client held the mouse, and bit 20 when the USB mouse was there (written even when nothing else is) |
| 34 | 〃 | the longest a report took until Windows had it, in microseconds |
| 35 | 〃 | the longest the pointer lagged behind that, in microseconds: programs that watch the mouse hold each movement up as long as they take (up to 2,000 is the injector's own pace) |
| 36 | 〃 | reports whose coming Windows' history of the pointer told of (none: it goes by the pointer's place alone) |
| 37 | service, at the end of a stream whose client held the mouse, one row for each of up to four windows that were in front meanwhile (three seconds or more; those that filled the screen first, then the longest) | how long the window was in front, in tenths of a second, and bit 20 when it filled its screen. The rest is in the row's other numbers (below). What program it was is not recorded |

The other numbers of a row of kind 37, times in tenths of a second:

| field | value |
|---|---|
| `expected` | reports with movement |
| `items` | movements in Windows' history of the pointer, those of other programs too (far fewer than `expected`: it stands still there) |
| `width`, `height` | how far the mouse went, in counts, and how far the pointer went, in pixels |
| `missing` | how long the pointer stood still although the client's mouse moved, away from where the hand was (not counted while the cursor was hidden or kept there) |
| `missingOwned` | how long movement was on because the program had a pointer of its own, or its pointer did not follow (`format` says which) |
| `dropped` | how long the cursor was hidden there |
| `kib` | how long it was kept on a spot, or put back there |
| `fallback` | inputs that went in without the USB mouse |
| `cause` | how often something else moved the pointer |
| `format` | Windows' pointer speed (1 to 20); bit 5 when pointer precision is on; why movement was told there: bit 6, the pointer kept leaving the places it was brought to, bit 7, it was put back on a spot again, bit 8, it did not follow the hand for half a second |
| `stale` | how long before the end of the helper that counted (the stream's, or an earlier one of it) the client last held the mouse in that window (a window is not seen while nobody does) |

The secure-desktop records stay `stage: 244` (1 notice without a helper,
2 desktop returned, 3 ended locked, 4 ended at the limit, 5 helper streamed the
prompt, 6 launch failed, 7 helper lost, 8 no frame in 2 s). A stream of
independent outputs writes 5 to 8 once per output (two helpers), and 2, 3 and 4
once.

## Not verified

Touch injection from SYSTEM, a pen on a layout whose virtual screen does not
start at the primary output's corner, the administrator case with prompts on the user's
desktop, and the cost of the session observations on a real VM. On independent
outputs under a secure desktop: two helpers at once, their duplications of two
outputs, and input to them. The tests use
fakes for Windows and the real pipe and reader for the transport.
