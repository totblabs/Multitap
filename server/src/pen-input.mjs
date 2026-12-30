import { HttpError } from './errors.mjs';

// The negotiated pen (pen-input-v1; see docs/remote-session-protocol.md
// "Pen input"). A client with a pen (the Android app's S Pen) sends what the
// pen does instead of emulating a mouse; the Host injects it as a Windows pen,
// so Windows itself decides what a stroke means, as it does for a pen on a PC
// and for RDP: a drag pans, a drag after a rest or with the barrel button
// selects and drags, and ink follows pressure and tilt. Every field exists
// only in a session whose client requested it, whose Host advertised it and
// whose broker granted it; released peers keep mouse and key input only.
export const penInputProtocol = 'pen-input-v1';
const penPhases = new Set(['hover', 'down', 'move', 'up', 'out', 'cancel']);
const required = ['type', 'event', 'phase', 'x', 'y'];
const allowed = new Set([...required, 'pressure', 'tiltX', 'tiltY', 'barrel', 'eraser']);

// Host capability: exactly the marker; anything else is omitted. A Host on a
// Windows without the pen injection calls (before Windows 10 1809) does not
// send it.
export function penInputCapability(value) {
  return value?.penInputProtocol === penInputProtocol;
}

// Connect body field. Malformed requests are refused before any session.
export function requestedPenInput(mode, protocol) {
  if (protocol === undefined) return false;
  if (mode !== 'stream' || protocol !== penInputProtocol) throw new HttpError(400, 'invalid_pen_input_protocol');
  return true;
}

// Never a reason to refuse a connection: an incapable Host, or independent
// outputs (tracks-v1 keeps pointer and keys), leave it ungranted, and the
// client goes on sending its pen as a mouse.
export function negotiatePenInput(requested, host, tracks) {
  return requested === true && !tracks && penInputCapability(host?.capabilities);
}

const within = (value, low, high) => typeof value === 'number' && Number.isFinite(value) && value >= low && value <= high;

// One client pen frame: exactly type, event, phase and x/y (0..1 over the
// streamed source rectangle, the mouse input space), optionally pressure
// (0..1), the tilt in degrees (tiltX and tiltY, both or neither, -90..90) and
// the barrel button and the eraser end (true or false). No other field; never
// sampled for input latency.
export function validPenInput(value) {
  if (!value || typeof value !== 'object' || Array.isArray(value)) return false;
  const keys = Object.keys(value);
  if (keys.some(key => !allowed.has(key)) || required.some(key => !Object.hasOwn(value, key))) return false;
  if (value.type !== 'input' || value.event !== 'pen' || !penPhases.has(value.phase) || !within(value.x, 0, 1) || !within(value.y, 0, 1)) return false;
  if (Object.hasOwn(value, 'pressure') && !within(value.pressure, 0, 1)) return false;
  const tilted = Object.hasOwn(value, 'tiltX');
  if (tilted !== Object.hasOwn(value, 'tiltY') || (tilted && (!within(value.tiltX, -90, 90) || !within(value.tiltY, -90, 90)))) return false;
  for (const key of ['barrel', 'eraser']) if (Object.hasOwn(value, key) && typeof value[key] !== 'boolean') return false;
  return true;
}
