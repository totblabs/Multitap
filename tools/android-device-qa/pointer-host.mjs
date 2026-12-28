// The mouse of the stand-in desktop (host.mjs with PROBE_POINTER=yes): its cursor apart from the picture (cursor-v1),
// movement (relative-mouse-v1), the cursor in the picture (cursor-compose-v1) and the held pointer (pointer-hold-v1).
// `takes('movement')`: a program hides the cursor and takes movement, as a game does; `takes('places', x, y)`: it shows
// the cursor again, there. What the app does is counted in `seen`.
export const pointerCapabilities = { cursorProtocol: 'cursor-v1', relativeMouseProtocol: 'relative-mouse-v1', cursorComposeProtocol: 'cursor-compose-v1', pointerHoldProtocol: 'pointer-hold-v1' };

// A magenta arrow of 24 x 24 with its point in the corner: 32-bit colour with alpha, an empty mask.
const SIZE = 24;
function shape(id) {
  const stride = Math.floor((SIZE + 31) / 32) * 4, b = Buffer.alloc(16 + stride * SIZE + SIZE * SIZE * 4);
  b[0] = 1; b[1] = 1; b.writeInt32LE(id, 4); b.writeUInt16LE(SIZE, 8); b.writeUInt16LE(SIZE, 10);
  for (let y = 0; y < SIZE; y++) for (let x = 0; x <= Math.min(y, SIZE - 1 - y / 3); x++) b.writeUInt32LE(0xffff00ff, 16 + stride * SIZE + (y * SIZE + x) * 4);
  return b;
}
function stands(id) { const b = Buffer.alloc(16); b[0] = 2; b[1] = id ? 1 : 0; b.writeInt32LE(id, 4); return b; }

export class PointerHost {
  // send: JSON to the server; record: one binary message; seen: what /state shows of it.
  constructor(sessionId, send, record, seen) {
    Object.assign(this, { sessionId, send, record, seen, epoch: -1, id: 0, movement: false, composed: false, held: false, at: [0.5, 0.5] });
    Object.assign(seen, { holds: [], composes: [], relative: { x: 0, y: 0, count: 0 }, shapes: 0 });
  }
  // The first key frame of an epoch went out: the cursor of that epoch follows.
  picture(epoch) { if (this.epoch === epoch) return; this.epoch = epoch; this.#show(true); }
  #show(again = false) {
    if (this.epoch < 0) return;
    const visible = !this.movement && !this.composed;
    if (visible && (again || !this.id)) { this.#say(shape(++this.id)); this.seen.shapes++; }
    this.#say(stands(visible ? this.id : 0));
  }
  #say(payload) { const b = Buffer.alloc(12 + payload.length); b[0] = 3; b.writeUInt16LE(this.epoch, 2); b.writeBigUInt64LE(BigInt(Math.round(performance.now() * 1000)), 4); payload.copy(b, 12); this.record(b); }
  #word() { const [x, y] = this.at; this.send({ type: 'pointer.held', sessionId: this.sessionId, device: true, movement: this.movement, x, y, left: 0, top: 0, right: 1, bottom: 1 }); }
  takes(what, x = 0.5, y = 0.5) { this.movement = what === 'movement'; this.at = [x, y]; this.#show(); if (this.held) this.#word(); }
  // True: the message was about the mouse.
  received(m) {
    if (m.type === 'pointer.hold') { this.held = m.on; this.seen.holds.push({ on: m.on, at: Date.now() }); if (m.on) this.#word(); return true; }
    if (m.type === 'cursor.compose') { this.composed = m.on; this.seen.composes.push({ on: m.on, at: Date.now() }); this.#show(); return true; }
    if (m.type === 'input' && m.event === 'moveRelative') { const r = this.seen.relative; r.x += m.dx; r.y += m.dy; r.count++; r.at = Date.now(); }
    return false;
  }
}
