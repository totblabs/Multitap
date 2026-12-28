import { HttpError } from './errors.mjs';
import { cursorCapability } from './cursor.mjs';
import { relativeMouseCapability } from './relative-mouse.mjs';

// The held pointer (pointer-hold-v1; docs/remote-session-protocol.md "Held pointer"): while the client holds the mouse
// (마우스 잠금) it shows its own cursor, kept inside the picture, and goes on sending the place it is at. It says so
// ({type:'pointer.hold', on}); the Host brings the desktop's pointer there with its own USB mouse, which games take
// where they take nothing a program injects, and says how the desktop stands ({type:'pointer.held', sessionId, device,
// movement, x, y, left, top, right, bottom}): whether that mouse is there, whether the application takes movement
// instead of a place (it hides the cursor, or puts it back), where the pointer is, and the room it has. Only with
// cursor-v1 and relative-mouse-v1, for an ordinary (single-output) stream.
export const pointerHoldProtocol = 'pointer-hold-v1';
const exact = (value, keys) => !!value && typeof value === 'object' && !Array.isArray(value) && Object.keys(value).length === keys.length && keys.every(key => Object.hasOwn(value, key));
const share = value => typeof value === 'number' && value >= 0 && value <= 1;

export function pointerHoldCapability(value) {
  return cursorCapability(value) && relativeMouseCapability(value) && value?.pointerHoldProtocol === pointerHoldProtocol;
}

// Connect body field. A malformed request is refused before any session.
export function requestedPointerHold(mode, value) {
  if (value === undefined) return false;
  if (mode !== 'stream' || value !== pointerHoldProtocol) throw new HttpError(400, 'invalid_pointer_hold_protocol');
  return true;
}

// Never a reason to refuse a connection: without it the client holds the mouse as before (relative-mouse-v1).
export function negotiatePointerHold(requested, host, { cursor, relativeMouse, tracks }) {
  return requested === true && !tracks && cursor === true && relativeMouse === true && pointerHoldCapability(host?.capabilities);
}

// Exactly {type:'pointer.hold', on:boolean}.
export function validPointerHold(value) {
  return exact(value, ['type', 'on']) && value.type === 'pointer.hold' && typeof value.on === 'boolean';
}

// The Host's word for the client: exact fields, every number a share of the picture; the client gets it without the
// sessionId. null: not such a word.
export function pointerHeld(value) {
  if (!exact(value, ['type', 'sessionId', 'device', 'movement', 'x', 'y', 'left', 'top', 'right', 'bottom']) || value.type !== 'pointer.held' ||
    typeof value.sessionId !== 'string' || typeof value.device !== 'boolean' || typeof value.movement !== 'boolean' ||
    ![value.x, value.y, value.left, value.top, value.right, value.bottom].every(share) || value.left >= value.right || value.top >= value.bottom) return null;
  const { sessionId, ...held } = value;
  return { sessionId, held };
}
