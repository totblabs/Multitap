# Host transport policy QA

`fixture.cpp` calls the Host's production broker-address policy
(`apps/windows_host/src/broker_origin.hpp`) directly: no copy of the policy, no
Windows API, network, credentials or settings. Its cases cover canonical
HTTPS/HTTP origins with default and explicit ports, IPv4/IPv6, ambiguous input,
exact local consent, session relay paths, scheme and authority, the HTTP
health opt-in and type flags, and HTTPS compatibility with older settings.

Build it standalone:

```powershell
$cmake = '.tools/visualstudio-buildtools/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe'
& $cmake -S tools/host-transport-qa -B <build> -A x64
& $cmake --build <build> --config Release
& <build>/Release/MultitapHostTransportPolicyTest.exe
```

The Host's own CMake project has the same target, `MultitapHostTransportPolicyTest`,
and `MultitapHostTransportJsonTest` (`src/broker_transport_test.cpp`), which tests
the JSON adapter with memory inputs only. Both are excluded from the default
build; build them by name.

These fixtures check the address policy only. They do not exercise WinHTTP,
TLS, a broker channel or enrolment; never run the Host against real stored
credentials as a substitute.

## Repeated disconnects

From the server directory, run the two loopback suites below. Set
`MULTITAP_RESUME_STRESS=1` for twenty interruptions of three seconds per
scenario. Without it, the same cases do two short interruptions each.

```powershell
$env:MULTITAP_RESUME_STRESS = '1'
node --test --test-name-pattern="Repeated stream recovery" test/session-resume.test.mjs test/tracks-extend.test.mjs
```

Both suites use an in-memory broker and local sockets. They check session
identity, key frames, input and recovery after the client, Host, both peers
or the independent display tunnel go away. Timings start after the simulated
outage and end at the receiving socket. Real displays, input devices and
network paths need separate tests.

With the same environment variable set, these two additional tests exercise
the channels and the interval between successive sessions.

```powershell
node --test --test-name-pattern="Repeated side channel recovery|Repeated session cleanup" test/channel-resume.test.mjs test/session-stop-barrier.test.mjs
```

The channel test uses four sessions of five interruptions for each peer.
It checks a new key frame and both ends of all four channels. The cleanup
test starts and ends 20 sessions, delays display readiness and sends late
acknowledgements from the previous session. Premature connects must return
409 with `session_cleanup_pending`. The fixtures do not open real devices.

## Observe Windows resources

From the repository root, choose a new local output file in an existing
private directory. The sampler runs for 24 hours by default and writes once
a minute, including a first and last observation. It reads process counters
and service status locally. It does not change service state or collect window
contents, input, command lines or credentials.

```powershell
.\tools\host-transport-qa\sample-resources.ps1 -OutputFile <new-file.jsonl>
node tools/host-transport-qa/resource-report.mjs <new-file.jsonl>
node --test tools/host-transport-qa/resource-report.test.mjs
```

The report separates process lifetimes by start time and PID. The growth
comparison requires the complete one-minute series and samples from the same
process in hours 1–3 and 22–24. It flags increases in median private memory
above both 10% and 64 MiB, or in median handles above both 10% and 20 handles.
Check flagged intervals against comparable idle periods. The report cannot
identify idle time or prove that a session stayed connected. CPU averages
use one logical processor as the unit. Keep the raw samples local.

## Host frame rate decisions

Run the report against copies of the Host event files in chronological order. One file is also sufficient.

```powershell
node tools/host-transport-qa/frame-rate-report.mjs events.previous.jsonl events.jsonl
node --test tools/host-transport-qa/frame-rate-report.test.mjs
```

The report only emits timestamps and fixed numeric fields. It counts malformed lines and invalid
measurements as unreadable, keeps the usable records and exits with an error when any were unreadable.

- Action 200 stage 254 records the encoder budget in frames per second (`told`), the pacing at that
  instant (`paced`), sustained activity and the fastest four-frame run. Updates are rate limited.
- Action 278 shows the previous target in kbit/s and the excess queue delay in milliseconds at a
  rate reduction. A row can include multiple steps. The values describe the deepest queue.
- Action 279 reports the encoder capability. A missing measurement uses a fallback of 60.

These sparse records cannot measure displayed FPS, a user-visible stall or average bandwidth.
Compare timing with independent client and network measurements before adjusting the rate controller.
