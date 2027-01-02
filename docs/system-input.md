# System input and the secure-desktop helper

Two SYSTEM children of the Host service exist so that a stream can be operated
like the physical console. Both are the service's own image, started by the
service in the stream's console session, and both end with the stream. A third
one shows Windows' lock screen in a stream that may go through it
([the lock screen](#the-lock-screen-lock-stream-v1)).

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
| any | the client holds the mouse (pointer-hold-v1) | yes, from the first `pointer.hold` on, all input of the stream but the fingers |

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

All input of a stream with an injector goes through it, with one exception. One
that is there only because the client holds the mouse leaves the fingers to the
worker: `touch`, and `edge` and `edgeTake`, the words about them. The worker
finds the lines a finger may drag ([edge-grab-v1](remote-session-protocol.md#edges-by-finger-edge-grab-v1)),
and the mouse of a tablet's keyboard must not end that. When that worker meets a
window it cannot reach (with a client that has fingers it looks for one whatever
the last input was), the injector takes the fingers too for the rest of the
stream, and so does every later injector of it. Where the injector has the
fingers no line is named: a standard user's stream, and one that has met such a
window.

Switching back when the window is gone was not chosen: a prompt can appear
between two events.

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
desktop (DXGI output rectangles, which are never DPI-virtualized). A picture that
shows the rectangle with bars beside it (lock-stream-v1, the desktop as it is)
names its own size there, `pictureWidth` and `pictureHeight`: the service then
turns the client's places into places of the rectangle before anyone takes them
(`onPicture`; on a bar: the nearest edge).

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
* Keys and text are injected as ever, in the client's order: a button that
  waits for its place keeps the keys behind it waiting too, and what is injected
  right behind a button waits until its report has reached Windows (2 ms), so a
  Ctrl+click stays one.
* A finger or a pen brings Windows' pointer to it, and a finger that drags a line
  does so with the pointer. The injector must not take that for an application
  with a pointer of its own (the client would be told movement). It knows of the
  pens and fingers it injects; of those the worker has the service tells it,
  `{"type":"system.finger"}`, at every word about one and five times a second while
  one moves. For a second after that nothing is concluded from what moves the
  pointer.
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

## The lock screen (lock-stream-v1)

A desktop is streamed through its lock: see "Lock screen in the stream" in
`docs/remote-session-protocol.md` for what the broker and the client hear. This is
how the Host does it. Everything here needs the broker's marker in
`session.start`; without it, and for independent outputs, a lock ends the stream
as it always did.

* **Two worlds, one rule each.** The secure-desktop helper shows a prompt of an
  *unlocked* session and keeps that rule. The lock screen has a helper of its own
  (`MultitapHost.exe --lock-stream-helper-v1`, `lock_stream_helper.hpp`): SYSTEM on
  `winsta0\Winlogon`, and only while Windows itself says that the console session
  is *locked*, with the stream's own user signed in. It asks that before every
  picture and before every single input.
* **The desktop of a locked session is never shown or touched.** Windows' clock
  (`LockApp.exe`) is a window on the user's own desktop, and that desktop has the
  input while the clock lies over the lock screen. Then the helper takes no picture
  and passes no input on. It brings the lock screen out as a person does, with a
  Ctrl for the clock (a Space would do it too, but one that came a moment late would
  sign in an account without a password). That the session is locked and the user's
  desktop has the input is enough for it: the clock need not be the window in front. A
  PC with modern standby locks some minutes after its display went off, and then the
  clock lies suspended under a hidden window of the lock's own; the first Ctrl only
  wakes the display and brings the clock, the second takes it away. So it looks again
  700 ms after each one, ten times, and then every 5 s while somebody watches. Only
  where a window of the user's seems to be in front, the mouse is moved by nothing
  first, which wakes the display; the Ctrl follows with the next try.
* **The clock can lie over a desktop that is not locked.** Such a PC lays it down as its
  display goes off and locks only minutes later. A marked stream that begins in between
  wakes the display and presses Ctrl before its first picture, once in a session: the
  desktop is there again 0.9 s later. Once more every second, and after 4 s the stream
  begins as it is. Here the rule is the other way round: a key only while the clock
  itself is in front. A program of the user's gets none, and an unmarked stream does
  nothing of this. Neither does a marked one where no clock lies and the display is on:
  it looks once and begins. On a PC with "Don't lock automatically" on Windows brings no
  clock at all.
* **The display can be off at an open desktop.** Windows gives no picture then, and an
  ordinary start does not turn it on: the stream stood still, and Windows locked itself
  under it. So a marked stream turns it on first, with a mouse movement of one pixel
  there and back. A clock that could not come in the dark comes 35 ms after the display
  and is taken away as above. An unmarked stream stays as it was: the first movement of
  the client's mouse turns the display on.
* **The worker** cannot see `winsta0\Winlogon`. Its capture ends and its lock loop
  takes that place (`agent.hpp`, `LockFeed`): the same encoder settings, epoch and
  time base, the helper's picture, a plain notice when none comes for 1.5 s. A
  helper that is lost is asked for again, twelve a minute at most. There is no
  time limit.
* **The picture** is the primary display, drawn with GDI into the size the stream has,
  its proportions kept. While the display is off Windows draws nothing but black: such
  a picture is not shown, and the display is woken. Places are counted back
  accordingly; a finger or a pen is a mouse there.
* **Input** goes from the service to the helper, never through the worker. Nothing
  held stays down over the change. The system injector ends at the lock by its own
  rule and is started again with the desktop.
* **A stream that is opened while Windows is locked** has not touched a display:
  Windows refuses that from a locked session. The lock screen is drawn into the
  size that was asked for. After the unlock the service does what it does for a PC
  that somebody unlocked (outputs that were taken away come back and are verified),
  then the worker prepares the display as before any start, while the last picture
  stays. Sound and the clipboard's content begin with the desktop. Where Windows
  does not give the display, the desktop is drawn as it is into the same picture
  (`display_failed`), and a later size from the client tries again.
* **Signing out, another person at the PC, the console going to RDP**, and whatever
  cannot be read end the stream as ever.
* A Windows that asks for Ctrl+Alt+Del first cannot be opened from afar: the report
  says `needs_sas`, and a lock during a stream ends it. The way out is the Console of a
  VM, and of a local PC its own keyboard or a forced restart.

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
  decision. They gain nothing while the session is signed out or not the console
  session, and nothing in another session. While it is locked they have Windows' own
  lock screen, in a marked stream only, and nothing of the desktop behind it.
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
| 18 | service, at the stream's start or after 10 | the injector was started: worker level \| reason << 4 (1 worker not elevated, 2 elevated worker with prompts on the user's desktop, 3 the worker met a window it cannot reach, 4 the client holds the mouse, 5 Windows was unlocked under the stream) |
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

The lock of a stream with the marker is `{action: 200, stage: 266, error, ok}`.
Times are `readyMs`, details `items`. A change of Windows' session under the stream
is action 201 as ever, with `ok: true` where the stream goes on.

| `error` | written when | |
|---|---|---|
| `1` | the lock screen came into the picture | ms since the worker was told |
| `2` | a plain notice stood in for it | ms since the worker was told |
| `3` | its helper was lost | its last state |
| `4` | no helper could be started | 1: it gave no answer; 0: refused. Just after `17` that is no fault: the one before had ended, and Windows was open already |
| `5` | the user's desktop had the input of the locked session | what was in front there. 0: a window of the user's, or not readable; 1: Windows' clock; 2: no window; 3: the lock's own hidden one |
| `6` | the lock screen came out from under it | keys \| movements << 8 |
| `7` | unlocked, and the desktop has the input | ms since the worker was told |
| `8` | the capture of the desktop could not begin yet | which attempt |
| `9` | the clock lay over the unlocked desktop as the stream began | keys pressed; 256 more and `ok: false` where it stayed |
| `10` | the stream began at the open desktop with the display off: turned on, and no clock came | 0 |
| `16`, `17`, `18`, `19` | `locked`, `unlocked`, `ready`, `display_failed` was said to the client | ms since the one before |
| `20` | the stream was opened while Windows was locked | `changed`: the outputs had been verified before |
| `21` | its display may be prepared | ms since the unlock; `ok: false`: with what there was after 30 s. Action 210 says what came of it |

## Not verified

Touch injection from SYSTEM, a pen on a layout whose virtual screen does not
start at the primary output's corner, the administrator case with prompts on the user's
desktop, and the cost of the session observations on a real VM. On independent
outputs under a secure desktop: two helpers at once, their duplications of two
outputs, and input to them. The tests use
fakes for Windows and the real pipe and reader for the transport. The lock screen in
the stream: everything Windows itself does (`tools/win11-qa/job-stream.ps1` is the
test on a real one).
