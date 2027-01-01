import { HttpError } from './errors.mjs';
import { compareReleaseVersions } from './downloads.mjs';

// lock-stream-v1 (docs/remote-session-protocol.md "Lock screen in the stream"): a desktop whose Windows is locked, a
// local PC or a VM, is connected to like any other. The stream shows Windows' own lock screen, the person unlocks it
// there, and the same stream goes on; a lock during a stream does not end it either. Nothing of Windows' lock is
// bypassed. A VM has its Console beside it, as ever.
// A Host that can says so in its power hello (lockStreamProtocol). While its Windows is locked it reports what it
// always did, so an older broker refuses as ever, and beside it what holds for a stream opened now
// (lockStream: {protocol, capabilities}). This broker lays those fields over the report as it comes in, here and
// nowhere else: every gate after it (the list, the ticket, the start, a new size, the clipboard) reads one report and
// knows no exception. That Windows is locked stays readable as `windowsLocked`, the broker's own word.
export const lockStreamProtocol = 'lock-stream-v1';
// The fields of a report that a lock changes. Nothing else of `lockStream.capabilities` is read.
const changed = ['interactiveSession', 'streaming', 'virtualDisplayReady', 'virtualMonitorControl', 'clipboard', 'clipboardSync', 'dynamicResolution', 'viewportProvisioning', 'viewportFailureReason',
  'resizeProtocol', 'resizeAcceptProtocol', 'initialViewportProtocol', 'viewportEncoderLimitsProtocol', 'streamProfileProtocol', 'streamProfileViewportProtocol', 'driveProtocol', 'driveFs', 'driveUnavailableReason', 'maxStreamFps', 'monitors'];
const states = new Set(['locked', 'unlocked', 'ready', 'display_failed']);
// How long after `ready` the Host's ordinary report may still miss what a stream of two monitors needs.
const settleMs = 20000;
const object = value => !!value && typeof value === 'object' && !Array.isArray(value);
const saysLocked = capabilities => capabilities?.service === true && capabilities.consoleRecoveryReason === 'windows_session_locked';

// The first Host that can. A locked PC with an older one is connected to once somebody unlocked it, or once it has this one: the list
// says so beside the update it offers (hostUpdate.streamsLocked), and only where that update brings it. A VM with an older Host is
// unlocked in its Console right away, and the list names that.
export const lockStreamHostVersion = '1.1.123';
export const lockStreamUpdate = (kind, host, latest) => kind === 'pc' && !!host && host.lockStream !== true && typeof latest === 'string' && compareReleaseVersions(latest, lockStreamHostVersion) >= 0;

export function lockStreamHello(host, value) { host.lockStream = value.lockStreamProtocol === lockStreamProtocol; }

// The capabilities of one report of the Host: `read` is the relay's own validation. A `lockStream` this broker cannot
// read leaves the report as it is: locked, no stream.
export function lockStreamReport(host, value, read) {
  const own = value?.lockStream;
  if (!object(own) || own.protocol !== lockStreamProtocol) return read(value);
  host.lockStream = true; // The report may come before the hello.
  const given = own.capabilities;
  if (!saysLocked(value) || !object(given) || !['interactiveSession', 'streaming', 'virtualDisplayReady'].every(key => given[key] === true)) return read(value);
  const { secureDesktop: _prompt, thumbnailPrivacy, ...laid } = value;
  // A locked Windows gives no preview, whatever else is said beside it.
  if (thumbnailPrivacy?.allowed === false) laid.thumbnailPrivacy = thumbnailPrivacy;
  for (const key of changed) if (Object.hasOwn(given, key)) laid[key] = given[key];
  const capabilities = read(laid);
  return capabilities ? { ...capabilities, windowsLocked: true } : read(value);
}

// Connect body field: the client shows what the Host says of the lock (stream.lock). A malformed request is refused
// before any session.
export function requestedLockStream(mode, value) {
  if (value === undefined) return false;
  if (mode !== 'stream' || value !== lockStreamProtocol) throw new HttpError(400, 'invalid_lock_stream_protocol');
  return true;
}
// What a session keeps, or null (a Host from before it): every stream of such a Host carries the marker to it, also one
// of a client that does not know the protocol and only sees the lock screen.
export const lockStreamSession = (host, client) => host?.lockStream === true ? { client, state: null, at: 0 } : null;
// A VM's start says beside it that there is a Console, which the Host names in a notice it has to show instead of a
// security prompt or the lock screen. Host 1.1.123 does not read that and takes every marked start for a PC's, whose
// notice names none: two monitors of a VM, whose stream ends at a lock with or without the marker, go without it.
export const lockStreamFields = session => !session.lock ? {} : session.localPc ? { lockStreamProtocol } : session.trackState ? {} : { lockStreamProtocol, hasConsole: true };
// A Host takes the name of Proxmox's own display (consoleProfile) only with a Windows that is unlocked, and refuses a
// locked start that carries it. Without it every display that is not the Host's own goes off after the unlock all the
// same. Whose VM it is was asked before this.
export const lockStreamBare = session => session.host.capabilities?.windowsLocked === true;

// Exactly {type:'stream.lock', sessionId, state}; null: not such a word. A state this broker does not know is one of a
// later Host and is not passed on.
export function lockStreamWord(value) {
  if (Object.keys(value).length !== 3 || value.type !== 'stream.lock' || typeof value.sessionId !== 'string' || typeof value.state !== 'string' || !/^[a-z_]{1,32}$/.test(value.state)) return null;
  return { sessionId: value.sessionId, state: value.state, known: states.has(value.state) };
}
// The state for the client, when there is one it has to hear.
export const lockStreamTold = session => session.lock?.client && session.lock.state ? { type: 'stream.lock', sessionId: session.id, state: session.lock.state } : null;

// The desktop is in the picture as it is, because the Host could not get its display ready after the unlock. Its report says so too, and would
// keep every new size from the one that tries it again: until a size has worked, that stream's Host answers for itself.
export const lockStreamRetries = session => session.lock?.state === 'display_failed';

// A locked Windows reports one output, and after the unlock its displays come back one after the other: meanwhile the
// report says nothing about a stream of two monitors that runs.
export function lockStreamHolds(session, now = Date.now()) {
  const { lock, host } = session;
  return !!lock && (saysLocked(host.capabilities) || (lock.state !== null && (lock.state !== 'ready' || now - lock.at < settleMs)));
}
