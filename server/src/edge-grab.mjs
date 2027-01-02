import { HttpError } from './errors.mjs';
import { touchInputCapability } from './touch-input.mjs';

// Edges by finger (edge-grab-v1; docs/remote-session-protocol.md "Edges by finger"): a finger is wider than the border of
// a window or the line between two panes, which Windows takes only where the finger's middle meets it. While a finger of
// touch-input-v1 rests, the client asks ({type:'input', event:'edge', id, x, y, w, h}: the contact, its place, and how far
// from it a line may be, in shares of the picture). The Host looks there and, if a line that can be dragged is near,
// names it ({type:'edge.line', sessionId, id, x, y, left, top, right, bottom}: where it is taken, and how far it goes
// from left to right and from top to bottom; an upright line has left = right, a level one top = bottom, the corner of a
// window both). It says nothing when there is none. When the finger then moves across the line the client says so
// ({type:'input', event:'edgeTake', id}), and the Host goes on with that contact as the left mouse button on the line.
export const edgeGrabProtocol = 'edge-grab-v1';
const exact = (value, keys) => !!value && typeof value === 'object' && !Array.isArray(value) && Object.keys(value).length === keys.length && keys.every(key => Object.hasOwn(value, key));
const share = value => typeof value === 'number' && value >= 0 && value <= 1;
const contact = value => Number.isInteger(value) && value >= 0 && value <= 0x7fffffff;

export function edgeGrabCapability(value) {
  return touchInputCapability(value) && value?.edgeGrabProtocol === edgeGrabProtocol;
}

// Connect body field. A malformed request is refused before any session.
export function requestedEdgeGrab(mode, value) {
  if (value === undefined) return false;
  if (mode !== 'stream' || value !== edgeGrabProtocol) throw new HttpError(400, 'invalid_edge_grab_protocol');
  return true;
}

// Never a reason to refuse a connection: without it a finger is what it was (touch-input-v1).
export function negotiateEdgeGrab(requested, host, { touchInput, tracks }) {
  return requested === true && !tracks && touchInput === true && edgeGrabCapability(host?.capabilities);
}

// Exactly the question or the taking of one contact.
export function validEdgeInput(value) {
  if (value?.event === 'edgeTake') return exact(value, ['type', 'event', 'id']) && value.type === 'input' && contact(value.id);
  return exact(value, ['type', 'event', 'id', 'x', 'y', 'w', 'h']) && value.type === 'input' && value.event === 'edge' && contact(value.id) &&
    share(value.x) && share(value.y) && share(value.w) && share(value.h) && value.w > 0 && value.h > 0;
}

// The Host's line for the client: exact fields, every number a share of the picture, the place on the line and the line
// longer than nothing. The client gets it without the sessionId. null: not such a word.
export function edgeLine(value) {
  if (!exact(value, ['type', 'sessionId', 'id', 'x', 'y', 'left', 'top', 'right', 'bottom']) || value.type !== 'edge.line' || typeof value.sessionId !== 'string' || !contact(value.id) ||
    ![value.x, value.y, value.left, value.top, value.right, value.bottom].every(share) || value.left > value.x || value.x > value.right || value.top > value.y || value.y > value.bottom ||
    (value.left === value.right && value.top === value.bottom)) return null;
  const { sessionId, ...line } = value;
  return { sessionId, line };
}
