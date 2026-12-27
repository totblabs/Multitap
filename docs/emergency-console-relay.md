# Emergency console relay

The broker relays the Proxmox VNC console of an assigned VM to the user. Proxmox credentials, the `vncproxy` ticket and the VNC password stay on the broker. The relay (`server/src/console-relay.mjs`, RFB filter `console-rfb.mjs`, Proxmox adapter `proxmox.mjs`) serves two kinds of grant:

- `novnc`: the browser viewer under `/console`, also shown by the Windows and Android clients in a WebView. Its HTTP routes, cookie and clipboard rules are in [browser-console-v1.md](browser-console-v1.md).
- `native`: a bearer-authenticated WebSocket for a client that speaks RFB itself (below).

Both kinds share the admission, lifetime and bounds described here.

## Admission

A grant is created only when all of these hold:

- the bearer or console cookie belongs to an enabled account whose credentials do not need changing, and the account is currently assigned the desktop;
- the desktop is a Proxmox VM (not a local PC) with a numeric VMID of at least 100 and a stored SMBIOS UUID that is not all zeros or all `F`;
- the integration token currently holds `VM.Console` on `/vms/<vmid>` (read from Proxmox's own effective-permission API; the value only describes propagation, so `0` counts as granted). Missing privilege gives 403 `console_permission_denied`; the broker never edits permissions. The admin console's **긴급 콘솔 권한** button shows the Shell command that adds it;
- Proxmox reports the VM running (`console_vm_unavailable` otherwise), and its current configuration still has the stored SMBIOS UUID (`console_identity_changed` otherwise);
- nothing else is going on with the VM. Otherwise the answer is 409 `console_busy`, and `details.reason` says what:

| `reason` | What is in the way |
| --- | --- |
| `power` | a power action, with `action` (`start`, `shutdown`, `reboot` or `stop`); also while the VM is off in the middle of a restart |
| `stream` | a streaming session, of this account or another one |
| `console` | another console: `mine: true` for one of the same account, otherwise `mine: false` and the other `account`'s name |
| `cleanup` | the end of the last connection: its connections still close, or the Host still puts the display back |
| `display` | a display change (the monitor count, or Windows handed to its console session) |
| `host_update` | a Host update being installed |
| `vm_config` | a change of the VM's settings in Proxmox (the sound card) |

The identity and permission checks run again before dialling Proxmox, after dialling but before any upstream byte reaches the user, and every 5 seconds while the console is open. The first two must be answered. The repeated one ends the console for an answer that something is wrong (another SMBIOS UUID, no `VM.Console`, the VM stopped, a refused certificate); a question that Proxmox leaves unanswered is asked again, and only a minute without a good answer ends the console (`console_unavailable`). The account, assignment and identity are also checked on every client message and every delayed upstream delivery. Logout, account disablement, a removed assignment, a changed VM identity or Proxmox configuration end the exact grant. These checks are fresh reads, not an atomic guarantee against a VM being replaced in Proxmox.

While a console is open the VM refuses new streaming and display operations: 409 `console_busy` with `details.reason` `console_connection`. The desktop list says it beforehand (`consoleInUse: true`, and `canConnect` and `connectionModes.stream` false, whether or not that console reserved the display), so the apps show "Console에서 사용 중이에요" with **Console 끊고 연결** on the card and on a connection window's card. Beside it `activeConsole` says whose console it is, in the words of `activeSession` for a stream: `{mine: true}`, or `{mine: false, account}` with the other account's name and nothing else, to the accounts assigned to the desktop and to administrators. The apps name that account in the question before **Console 끊고 연결** and before Shut down, Restart and Stop, and on a connection window's card, whose button asks nothing more; never on the card in the list. Without the field (a server up to 1.2.118) they say only that a Console is open. That button calls `POST /api/v1/desktops/:id/console/release`, which ends every console on the VM for an account assigned to it (`{released: n}`, audited as `console_taken_over`); the stream is offered again once the ended console's sockets have closed. The console page ends another console in the same way (`takeover: 'console'`, [browser-console-v1.md](browser-console-v1.md)). The ended console is told `console_taken_over`. Nothing here starts or stops a stream, changes power or touches drivers.

### Power while a console is open

A console is opened because Windows hangs, is signed out or locked, and restarting is the next step. So an open console is no reason to refuse Shut down, Restart or Stop, from the apps or the admin page. They are refused only while the Host gets the display ready for a console or puts it back: 409 `display_in_progress` with `details.reason` `console`, for 25 seconds at most each. The desktop list says the same in `display.changing` (`console`, `monitors` for a change of the monitor count, `session` while Windows is handed to its console session, otherwise null). `display.busy` says only that the display is reserved, also by an open console.

An open console goes on during the power action and shows Windows going down. Proxmox restarts a VM by turning it off and on, and QEMU ends with a VM that is off, so the connection to its screen ends in the middle of every restart. The broker then asks Proxmox once whether the VM is off (3 seconds at most; the last picture stays until then) and ends the console with `console_vm_restarting` when a power action turns the VM on again, with `console_vm_unavailable` when it stays off and with `console_transport_closed` otherwise. After `console_vm_restarting` the page asks again every three seconds and shows the desktop as soon as Proxmox runs it. Proxmox calls a VM running while its QEMU still starts (a graphics card, much memory) and does not show its screen yet; that does not end the wait, and the page then tries every ten seconds (each such try is a `console_ended` in the phase `opening`).

### Limits

- One console per VM, at most 2 per account and 8 per broker (429 `console_limit_reached`).
- At most 6 new attempts per account per minute (tracked for up to 256 accounts).
- An unclaimed grant expires after 30 seconds; native authentication must arrive within 5 seconds; the RFB handshake has 10 seconds.
- An open console that is used lasts as long as the login it was opened from; `session_expired` is the end code when that login is over, `authorization_revoked` when the assignment is.
- It ends after an hour without input (`console_idle`). A forgotten console would keep its desktop from everybody else, a Host update waiting and one of the 8 places taken, for as long as its login lives. Every accepted key and every move of the pointer starts the hour anew; pongs, picture requests and the picture do not. It is counted on the login's clock, which never goes back.
- The broker pings the client every 10 seconds and ends the console after 30 seconds without a pong.
- It pings Proxmox on the console's WebSocket as often. A connection that has answered a ping before and then gives no sign (neither a pong nor a byte of the screen) for three pings in a row, 31 to 41 seconds, ends the console (`console_proxmox_silent`); the last picture would otherwise stay and take keys. One that has never answered a ping is left alone. Pings are counted, not time, so neither one late answer nor a jump of the clock ends a console.

## Native client contract

Assigned VM desktops in `GET /api/v1/desktops` carry `consoleRelayProtocol: "rfb-none-v1"`. Local PCs do not.

- `POST /api/v1/desktops/:desktopId/console-sessions` with the bearer and `{}`: 201 `{consoleSession:{id, ticket, relayPath, expiresAt}}`.
- `DELETE /api/v1/desktops/:desktopId/console-sessions/:id` without a body: 200 `{id, released:true}`. It cancels only that account's exact grant.
- Connect a WebSocket to the broker origin plus `relayPath` (`/relay/console/<id>`) with the same `Authorization: Bearer` header and no query string. The first message must be TEXT `{"type":"console-auth","ticket":"..."}`. The ticket is single-use and independent of any Proxmox ticket.
- After upstream authentication and a fresh identity check the broker sends TEXT `{"type":"console-ready","protocol":"rfb-none-v1","keyboardProtocol":"qemu-keyboard-v1"}`, then a binary RFB 3.8 stream with security type None. It is protected by the bearer, the ticket and TLS; it is not an open VNC port.
- The client sets the pixel format `[32,24,0,1,0,255,0,255,0,255,16,8,0,0,0,0]` and may request at most 8 encodings, all from: Raw (0), CopyRect (1), DesktopSize (-223), Cursor (-239), QEMU Extended Key Event (-258) and QEMU LED State (-261). Anything else ends the connection.
- The end of a console is a TEXT `{"type":"console-ended","code":"..."}` followed by close, or just the close if sending failed. A grant cannot be reused; reconnecting needs a new grant.

The browser profile differs only where noVNC needs it: the broker spends the ticket itself after cookie authentication, sends no JSON, removes encodings it does not allow from noVNC's request instead of failing, and passes clipboard text in the directions the assignment allows. The native profile never carries clipboard text.

## Upstream

The adapter calls the configured Proxmox HTTPS endpoint with the stored CA and full certificate verification, without redirects. It reads the effective permissions and current VM configuration, opens `vncproxy` (`websocket=1`) and connects to `vncwebsocket` with the API token. It answers the VNC challenge with the returned password, or the ticket when no password is returned (DES through Node's `des-ede3` with the key repeated; an unavailable cipher fails as `console_crypto_unavailable` without changing OpenSSL policy). Only upstream RFB 3.8 with None or VNC authentication is supported.

The pings are answered by `pveproxy` itself, on the node the broker talks to (since `libpve-http-server-perl` 3.0-5 of March 2020; older ones close the connection on a ping). They say that this node and the way to it live, not that the VM does. Proxmox reaches the screen of a VM on another node from there over SSH: when only that other node dies, the identity question ends the console after a minute.

No credential, ticket, upstream address or raw upstream error reaches a client, a URL, a diagnostic or an audit row. Audit rows (`console_granted`, `console_ready`, `console_ended`) carry only the desktop, the grant ID and fixed end codes.

## Bounds

The relay never trusts sizes it has not checked:

- 16 MiB parser and receive buffers; 16 MiB and at most 1,024 queued pieces towards the client; 1 MiB towards Proxmox; one send in flight per socket, 5 seconds per send.
- From the client: at most 1,000 messages and 1 MiB per second.
- Framebuffer at most 8192 pixels per side and 16,777,216 pixels; at most 4096 rectangles per update; cursor at most 256×256; clipboard text at most 64 KiB.
- An oversized, unsupported or malformed stream closes the console with a fixed code instead of allocating a claimed frame.

A cancelled grant releases its slot only after its Proxmox requests and sockets have actually ended; a socket that arrives late is closed.

## Activity and updates

For the broker's activity report (`/internal/activity`, `activity-v1`) every console grant counts as display activity, so the server's idle check does not treat a VM with an open console as idle.

## Display

The QEMU display may be switched off while Multitap's virtual displays are in use, and GPU passthrough VMs often draw nothing on it. When the VM uses the standard VGA model and its Host is online and supports `qemu-console-v2`, the broker first asks the Host to make the QEMU display primary for the duration of the grant (see "QEMU display preparation" in [browser-console-v1.md](browser-console-v1.md)). Otherwise an authenticated console can still show a black picture; the relay does not change guest displays without the Host.

## Tests

`server/test/console-relay.test.mjs` (grant lifecycle, limits, the hour without input, a silent Proxmox, revocation, cancellation, idle activity), `console-power.test.mjs` (power actions beside an open console, a restart from its beginning to the picture after it, what is free again after the hour), `console-rfb.test.mjs` (RFB parsing, VNC authentication, encodings, bounds, clipboard filtering), `console-proxmox.test.mjs` (permission, identity and upstream adapter), `console-read-budget.test.mjs` and `console-novnc-protocol.test.mjs`.
