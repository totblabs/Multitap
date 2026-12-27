# The Korean keys in the browser console

A VM's keyboard is QEMU's 101-key PS/2 keyboard. Windows' Korean layout on it (`kbd101a`, what a new Windows uses) has 한/영 on the right Alt and 한자 on the right Ctrl. It ignores the scan codes of the two keys that only a Korean 103/106-key keyboard has (`Lang1` 한/영 and `Lang2` 한자, QEMU key codes `0x72` and `0x71`): `Lang1` did nothing in a real VM and the right Alt switched its mode, as the Host read it on 12 November 2026. For 한자 the same follows from the layout alone.

`server/admin/console/hangul-key.js` (`createHangulKeyAdapter`) therefore presses the key that does the work: a `Lang1` or `Lang2` key becomes one whole tap of the right Alt or the right Ctrl through the public `RFB.sendKey`. It acts only when all of these hold: Windows, a trusted event, the focused console canvas, an active session and an RFB connection that is not view-only. No noVNC private state is read or changed, and the vendored noVNC files are unmodified.

What Windows and the browser make of these keys differs, so the adapter goes by the place of the key (`code`) and by what Windows calls it (`key`, or the virtual key code when there is no place):

| The PC's keyboard and setting | Events | In the VM |
| --- | --- | --- |
| Korean 103/106-key keyboard | `Lang1` / `HangulMode` or `Lang2` / `HanjaMode`, the release alone. noVNC drops a release whose press it never saw (`core/input/keyboard.js`, `_sendKeyEvent`) | one tap of the right Alt or Ctrl |
| The same key as a press and a release | the press may be called `Process` (key code 229) when the PC's input method took it, the release keeps its name | one tap, at the press. Repeats and the release add nothing, so a missing release leaves no key down |
| 101-key keyboard, right Alt and right Ctrl ("type 1") | `AltRight` and `ControlRight` as a pair, called `HangulMode`, `HanjaMode` or `Process` | noVNC's own pair of the same key |
| "type 2", the two keys the other way round | the same pairs with the names exchanged | noVNC's own pair of the same key: the VM's own setting decides what it does |
| A program that sends the Korean key without a place | no `code`, virtual key 21 or 25 | one tap |

A key whose press went to noVNC has its release go there too, whatever Windows calls it then. Otherwise the right Alt would stay down in the VM. A release of 한/영 or 한자 without any press is always a tap, also where the key is the right Alt. A lone `Process` release or composition event is not one of these keys, and a Japanese keyboard's `Lang1` (`KanaMode`) stays on the noVNC path. A `Lang1` that is held since before the picture had the keyboard sends nothing.

The release alone and the pairs of the right Alt and Ctrl are what the Windows client's keyboard code meets (`remote_input.cpp`). The browser's names for them are Chromium's, which Chrome, Edge and the app's WebView2 share. No run with a physical keyboard is on record for the page.

The listener sits on the `#remote` container in the capture phase, so it runs before noVNC's own listener on the canvas and before the page's held-key tracking. The page's input release (blur, hidden tab, toolbar focus, logout, disconnect) resets the adapter first. A keyup that arrives only after focus returns cannot be told apart from a new one; the adapter taps, preferring not to lose the first real key press after focus.

A key pressed in the picture also ends what the page knows of the VM's 한/영 mode for its on-screen typing (`touchForget` in `console.js`): the next character asks the Host again, and an answer that was on its way is asked for once more.

On the wire, `RFB.sendKey` uses the negotiated QEMU Extended Key Event when the server acknowledged it (right Alt: keysym `0xffea`, QEMU keycode `0xb8`; right Ctrl: `0xffe4`, `0x9d`; two 12-byte messages) and otherwise two 8-byte standard RFB key events. The broker's RFB filter is not relaxed for this.

Tests: `server/test/browser-hangul-key.test.mjs` (every row of the table through the unchanged noVNC keyboard class, no press without its release, classification and lifecycle), `server/test/browser-console-touch-ui.test.mjs` (the mode the page knows) and, by hand, `tools/test-browser-hangul.mjs` (trusted CDP key events in a headless Chromium browser through the real page, unchanged noVNC and an RFB WebSocket on loopback). They do not test a real Windows guest's IME.

References: [W3C UI Events key values](https://www.w3.org/TR/uievents-key/), [W3C UI Events code values](https://www.w3.org/TR/uievents-code/), [QEMU keycode map](https://github.com/qemu/keycodemapdb/blob/master/data/keymaps.csv).
