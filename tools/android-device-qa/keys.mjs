// Every key of a keyboard (a full one, with the keys only some have) and what the desktop gets for it: the key as Linux and Android number it
// (`linux`, what a real keyboard under Android says), and Windows' virtual key, scan code (0: the Host adds the one of the desktop's own
// layout) and whether it is one of the keys Windows calls extended. The phone's test presses them (run.mjs, `gameKeys`); the test of the
// Host gives Windows exactly these (../windows-desktop-qa/keys.mjs).
//   android: Android acts on it before any app gets it, unless it lets the app have such keys (from 16 QPR2 on)
//   windows: Windows itself acts on it (the Start menu, a picture of the screen): the test of the Host leaves it out
const rows = [], add = (name, linux, vk, more = {}) => rows.push({ name, linux, vk, scan: 0, extended: false, ...more });
add('Esc', 1, 0x1B); '1234567890'.split('').forEach((c, i) => add(c, 2 + i, c.charCodeAt(0))); add('-', 12, 0xBD); add('=', 13, 0xBB); add('Backspace', 14, 8); add('Tab', 15, 9);
for (const [first, letters] of [[16, 'QWERTYUIOP'], [30, 'ASDFGHJKL'], [44, 'ZXCVBNM']]) letters.split('').forEach((c, i) => add(c, first + i, c.charCodeAt(0)));
add('[', 26, 0xDB); add(']', 27, 0xDD); add('Enter', 28, 0x0D); add('Left Ctrl', 29, 0xA2); add(';', 39, 0xBA); add("'", 40, 0xDE); add('`', 41, 0xC0); add('Left Shift', 42, 0xA0); add('\\', 43, 0xDC);
add(',', 51, 0xBC); add('.', 52, 0xBE); add('/', 53, 0xBF); add('Right Shift', 54, 0xA1); add('Left Alt', 56, 0xA4); add('Space', 57, 0x20); add('Caps Lock', 58, 0x14);
for (let n = 1; n <= 10; n++) add('F' + n, 58 + n, 0x6F + n); add('F11', 87, 0x7A); add('F12', 88, 0x7B); add('Scroll Lock', 70, 0x91); add('Pause', 119, 0x13);
// (F13 to F24: some keyboards' extra keys, and what makers of gaming keyboards give their own ones.)
for (let n = 13; n <= 24; n++) add('F' + n, 170 + n, 0x6F + n);
add('European key beside Shift', 86, 0xE2, { scan: 0x56 }); const e = { extended: true };
add('Insert', 110, 0x2D, e); add('Delete', 111, 0x2E, e); add('Home', 102, 0x24, e); add('End', 107, 0x23, e); add('Page Up', 104, 0x21, e); add('Page Down', 109, 0x22, e);
add('Up', 103, 0x26, e); add('Left', 105, 0x25, e); add('Right', 106, 0x27, e); add('Down', 108, 0x28, e); add('Menu', 127, 0x5D, e);
add('Keypad *', 55, 0x6A); add('Keypad -', 74, 0x6D); add('Keypad +', 78, 0x6B); add('Keypad /', 98, 0x6F, e); add('Keypad Enter', 96, 0x0D, e); add('Keypad =', 117, 0xBB); add('Keypad ,', 121, 0xC2, { scan: 0x7E });
// (Right Alt and Right Ctrl are the Korean keyboard's 한/영 and 한자 where the desktop's layout is Korean.)
add('Right Alt', 100, 0xA5, { ...e, scan: 0x38 }); add('Right Ctrl', 97, 0xA3, { ...e, scan: 0x1D }); add('한/영', 122, 0x15); add('한자', 123, 0x19);
add('Zenkaku/Hankaku', 85, 0xC0, { scan: 0x29 }); add('Henkan', 92, 0x1C, { scan: 0x79 }); add('Muhenkan', 94, 0x1D, { scan: 0x7B }); add('Katakana', 93, 0xF2, { scan: 0x70 }); add('Ro', 89, 0xC1, { scan: 0x73 }); add('Yen', 124, 0xDC, { scan: 0x7D });
add('Print Screen', 99, 0x2C, { ...e, android: true, windows: true }); add('Left Windows', 125, 0x5B, { ...e, android: true, windows: true }); add('Right Windows', 126, 0x5C, { ...e, android: true, windows: true });
export const everyKey = rows;
export const numLock = { name: 'Num Lock', linux: 69, vk: 0x90, scan: 0x45, extended: false };
// The keypad with NumLock on and off: Android says which it is, and the Host puts the desktop's there.
export const keypad = [[82, 0x60, 0x2D], [79, 0x61, 0x23], [80, 0x62, 0x28], [81, 0x63, 0x22], [75, 0x64, 0x25], [76, 0x65, 0x0C], [77, 0x66, 0x27], [71, 0x67, 0x24], [72, 0x68, 0x26], [73, 0x69, 0x21], [83, 0x6E, 0x2E]]
  .map(([linux, digit, without]) => ({ name: 'Keypad ' + (digit === 0x6E ? '.' : digit - 0x60), linux, digit, without }));
