import { closeSync, fsyncSync, openSync, readFileSync, renameSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { cursorState } from './cursor.mjs';
import { inputLatencyState } from './input-latency.mjs';
import { hostResumeCapability, resumable, sessionResumeCapability } from './session-resume.mjs';

// restart-resume-v1: a stream goes on over a restart of this server (an update,
// the console's 서버 다시 시작, a service restart). Both peers already wait for
// a server that vanished without a close frame: the client asks again with its
// resume token for 15 s (session-resume-v1), the Host keeps its worker for 60 s
// and offers the stream on its next channel (host-resume-v1). What was missing
// is a server that knows the session. So a server that is told to stop writes
// down the streams that can go on, ends their sockets without a word, and the
// next one starts with them: each waits for its two sides as after a short loss
// of both, with every check a resume passes (the resume token, the client's and
// the Host's sign-in, the assignment as it is now).
//   * Only a single picture in full swing, whose sides and side channels can
//     come back. Anything else ends as server_stopping, as before: a ticket, a
//     stream that starts or changes its size, two screens, a sign-in stream.
//   * The file holds what the database already holds about a sign-in (hashes,
//     never a token) and the negotiated settings. It is read once and deleted
//     before it is used, and it counts for maxAgeMs.
//   * The client's 15 s began when this server ended its socket. A start that
//     took longer finds nobody waiting, and holds the desktop for nobody.
//   * Media over UDP goes on where it was: the next relay is told the two
//     addresses each stream's datagrams came from. The peers' media keys are
//     their own, and the tickets are spent; neither is written.
//   * A field this list does not know keeps its session from being carried, so
//     a new one cannot be lost on the way (session-carry.test.mjs).
export const carryFile = 'restart-sessions.json';
// lateMs: a dial begun in the client's last moment still arrives.
const format = 1, maxAgeMs = 60000, lateMs = 2000, maxBytes = 4 * 1024 * 1024;
// Plain values, taken as they are.
const kept = ['id', 'desktopId', 'localPc', 'userId', 'tokenHash', 'createdAt', 'mode', 'observability', 'stopProtocol', 'options', 'maxStreamFps', 'epochMedia',
  'initialViewport', 'profileViewport', 'profileTracks', 'profilePreparing', 'profileDispatched', 'viewportEncoderLimits', 'clipboardEnabled', 'clipboardPolicy', 'clipboardProtocol', 'clipboardSync', 'clipboardWiden', 'clipboardLivePolicy',
  'bitrateAdaptive', 'cursorTracks', 'cursorEcho', 'cursorCompose', 'backgroundVideo', 'gamepad', 'pointerHold', 'lock', 'textInput', 'displayScaleControl', 'displayScale', 'displayScaleOutputs',
  'touchInput', 'penInput', 'edgeGrab', 'horizontalWheel', 'relativeMouse', 'caret', 'streamSize', 'streamSizeVersion', 'print', 'driveEnabled', 'driveFs', 'driveClosed', 'deviceReach', 'source', 'usb',
  'udpMedia', 'udpDirect', 'udpTracks', 'udpGranted', 'udpKeyed', 'audioOpus', 'resume', 'epoch', 'nextEpoch', 'streamReady', 'awaitingKeyFrame', 'clientOrigin', 'hostDispatched', 'notices', 'channelResume',
  // 모니터링 (usage.mjs): the picture's size, which the Host says only when it changes.
  'usagePicture'];
// Written in a form of their own below.
const shaped = ['cursor', 'inputLatency', 'gamepadPads', 'channelState', 'resumeTokens', 'unproven', 'detached', 'hostHeld'];
// Counters, timers and sockets of this process: they begin anew. Two screens
// and sign-in streams, which are never carried, have more (session-carry.test.mjs).
const dropped = ['host', 'ws', 'trackState', 'trackTunnel', 'trackHeld', 'trackAlive', 'trackTraffic', 'alive', 'expiresAt', 'resize', 'resizeWindow', 'resizeCount', 'initialFrameDeadline', 'profileDeadline', 'consoleIdentity', 'keyFrameRequestedAt', 'skippingVideo',
  'decoderReportAt', 'caretRate', 'gamepadRumble', 'releasedAt', 'resetOwed', 'observabilityForward', 'observabilityPending', 'hostPings', 'hostRttMaxMs', 'clipboardPair', 'printPair', 'drivePair', 'usbPair', 'takenBy', 'udpAgain', 'usageStats'];
const known = new Set([...kept, ...shaped, ...dropped]);
export const unknownFields = session => Object.keys(session).filter(key => !known.has(key));

// Both peers come back by themselves, and so do the stream's side channels.
export function carriable(relay, session) {
  const capabilities = session.host?.capabilities;
  return resumable(session) && !session.trackState && !session.signinPolicy && !session.trackHeld && !session.profileTracks && !unknownFields(session).length &&
    (relay.current(session) || !!session.hostHeld) && (!!session.ws || !!session.detached) && relay.authorized(session) && !relay.powerBusy(session.desktopId, 'stream') &&
    hostResumeCapability(capabilities) && sessionResumeCapability(capabilities) && (session.channelResume === true || !(session.clipboardEnabled || session.print || session.driveEnabled || session.usb));
}
const away = value => value ? { reason: value.reason, ...(value.detail === undefined ? {} : { detail: value.detail }), at: value.at, until: value.until } : null;
function written(relay, session) {
  const row = {};
  for (const key of kept) if (session[key] !== undefined) row[key] = session[key];
  const { unproven, resumeTokens, channelState } = session;
  return { ...row,
    cursor: session.cursor ? { lastShapeId: session.cursor.lastShapeId, sourceWidth: session.cursor.sourceWidth, sourceHeight: session.cursor.sourceHeight } : null,
    // The Host may still report an input from before: a sample above the last one is a violation.
    inputLatency: session.inputLatency ? { lastSample: session.inputLatency.lastSample } : null, gamepadPads: [...session.gamepadPads ?? []],
    finalChannels: Object.keys(channelState ?? {}).filter(kind => channelState[kind].final),
    // Cursor shapes are not written: a Host that comes back says them again.
    resumeTokens, unproven: { mark: unproven?.mark ?? 0, info: unproven?.info ?? null },
    detached: away(session.detached), hostHeld: away(session.hostHeld),
    host: { tokenHash: session.host.tokenHash, origin: session.host.origin, capabilities: session.host.capabilities },
    udp: relay.udp?.carried(session.id) ?? null };
}
export const carriedFrom = (relay, now = Date.now()) => ({ format, at: now, sessions: [...relay.sessions.values()].filter(session => carriable(relay, session)).map(session => written(relay, session)) });

// The stopping server: one file, whole or not at all.
export function saveCarried(directory, value) {
  const path = join(directory, carryFile), part = path + '.part', bytes = Buffer.from(JSON.stringify(value));
  if (bytes.length > maxBytes) throw Error('carry_too_large');
  rmSync(part, { force: true });
  const file = openSync(part, 'wx', 0o600);
  // writeFileSync goes on after a short write (a disk that fills up) until all is written, or throws.
  try { writeFileSync(file, bytes); fsyncSync(file); } finally { closeSync(file); }
  renameSync(part, path);
}
// The starting server: taken once. Null when there is none, or none that counts.
export function takeCarried(directory, now = Date.now()) {
  const path = join(directory, carryFile);
  let text;
  try { text = readFileSync(path, 'utf8'); } catch { return null; }
  // Deleted first: what is read twice would bring back a stream that ended.
  try { rmSync(path); } catch { return null; }
  try {
    const value = JSON.parse(text);
    return value?.format === format && Number.isSafeInteger(value.at) && value.at <= now && now - value.at <= maxAgeMs && Array.isArray(value.sessions) && value.sessions.length <= 500 ? value : null;
  } catch { return null; }
}

const closed = { readyState: 3, bufferedAmount: 0, send() {}, ping() {}, close() {}, terminate() {} };
// One session of the file as this server holds it while both sides are away. Null: it cannot go on here.
function restored(relay, row, at, time) {
  const identity = relay.store.authenticateHost(row.host?.tokenHash);
  if (!identity || identity.desktop_id !== row.desktopId || relay.sessions.has(row.id) || [...relay.sessions.values()].some(other => other.desktopId === row.desktopId)) return null;
  // A side that was away already keeps its own time.
  const detached = row.detached ?? { reason: 'server_stopping', at, until: Math.min(time, at + lateMs) + relay.resume.clientGraceMs };
  if (detached.until <= time) return null;
  const session = { resize: null, initialFrameDeadline: null, trackState: null, trackTunnel: null, ws: null, expiresAt: time };
  for (const key of kept) if (Object.hasOwn(row, key)) session[key] = row[key];
  const { capabilities, origin, tokenHash } = row.host;
  return Object.assign(session, {
    host: { ws: closed, identity, tokenHash, origin, capabilities, tls: 'unknown' },
    cursor: row.cursor ? { ...cursorState(), ...row.cursor } : null, inputLatency: row.inputLatency ? { ...inputLatencyState(), lastSample: row.inputLatency.lastSample } : null,
    gamepadPads: new Set(row.gamepadPads), channelState: Object.fromEntries(row.finalChannels.map(kind => [kind, { final: true, pairs: [] }])),
    resumeTokens: row.resumeTokens, unproven: { mark: row.unproven.mark, info: row.unproven.info, state: null, shapes: [], shapeBytes: 0 },
    // Both sides are away: whatever the client held is let go of, whichever comes back first.
    detached, resetOwed: true,
    hostHeld: row.hostHeld ?? { reason: 'host_disconnected', at, until: time + relay.resume.hostGraceMs },
  });
}
// The starting server takes the sessions up. What it cannot take ends like a
// stream whose server is gone: the client connects anew.
export function restoreCarried(relay, value, time = Date.now()) {
  let count = 0;
  for (const row of value?.sessions ?? []) {
    try {
      const session = restored(relay, row, value.at, time);
      if (!session || !relay.authorized(session)) continue;
      relay.sessions.set(session.id, session); count++;
      // A server before udp-again-v1 does not say whether a key had passed: two bound legs may be in use.
      if (session.udpGranted) session.udpKeyed ??= !!row.udp;
      if (row.udp && session.udpGranted) relay.udp?.restore(session.id, row.udp);
    } catch { /* one session that does not fit leaves the others alone */ }
  }
  return count;
}
