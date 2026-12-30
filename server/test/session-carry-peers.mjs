// A synthetic Host and client that speak to a server as the real ones do today:
// for session-carry.test.mjs, and for tools/oss/stream-carry-docker.mjs, which
// updates and restarts a server in Docker under them.
import assert from 'node:assert/strict';
import { setTimeout as delay } from 'node:timers/promises';
import { WebSocket } from 'ws';

export const machine = '12345678-1234-1234-1234-123456789abc', desktop = 'pve-171';
const monitors = [{ id: '0', width: 1920, height: 1080, primary: true, modes: [{ width: 1920, height: 1080, refreshRate: 60 }] }];
// What a Host says today, of one picture (the names the real Host sends).
export const capabilities = { service: true, interactiveSession: true, streaming: true, virtualDisplayReady: true, monitors, dynamicResolution: true, viewportProvisioning: true, virtualMonitorControl: true,
  resizeProtocol: 'epoch-v1', initialViewportProtocol: 'epoch-v1', viewportEncoderLimitsProtocol: 'separate-v1', streamSizeProtocol: 'stream-size-v1', streamSizeProtocols: ['stream-size-v1', 'stream-size-v2'], maxStreamFps: 120,
  keyFrameProtocol: 'keyframe-v1', hostResumeProtocol: 'host-resume-v1', hostChannelResumeProtocol: 'channel-resume-v1', sessionStopProtocol: 'stop-v1',
  clipboard: true, clipboardSync: true, printProtocol: 'print-v1', driveProtocol: 'drive-v1', driveFs: true, usbProtocol: 'usb-v1', udpMediaProtocol: 'udp-media-v1', audioCodecProtocol: 'audio-opus-v1',
  inputLatencyProtocol: 'input-latency-v1', observabilityProtocol: 'stream-observability-v1', cursorProtocol: 'cursor-v1', cursorEchoProtocol: 'cursor-echo-v1', cursorComposeProtocol: 'cursor-compose-v1', backgroundVideoProtocol: 'background-video-v1',
  gamepadProtocol: 'gamepad-v1', pointerHoldProtocol: 'pointer-hold-v1', textInputProtocol: 'text-input-v1', displayScaleProtocol: 'display-scale-v1', touchInputProtocol: 'touch-input-v1', penInputProtocol: 'pen-input-v1', horizontalWheelProtocol: 'horizontal-wheel-v1', relativeMouseProtocol: 'relative-mouse-v1', caretProtocol: 'caret-v1', bitrateProtocol: 'bitrate-adaptive-v1', maxBitrate: 100000000 };
// What the apps ask for.
export const request = { mode: 'stream', options: { maxWidth: 3840, maxHeight: 3840, fps: 60, bitrate: 20000000, bitrateMode: 'auto', audio: true, monitor: '0' }, resizeProtocol: 'epoch-v1', initialViewportProtocol: 'epoch-v1', initialViewport: { monitor: '0', fps: 60, width: 1920, height: 1080 }, viewportEncoderLimitsProtocol: 'separate-v1',
  streamSizeProtocol: 'stream-size-v2', decoderLimits: { maxWidth: 3840, maxHeight: 3840, maxPixels: 8294400, maxPixelRate: 0 }, clipboardProtocol: 'clipboard-sync-v1', printProtocol: 'print-v1', driveProtocol: 'drive-v1', driveFs: true, usbProtocol: 'usb-v1',
  udpMediaProtocol: 'udp-media-v1', audioCodecProtocol: 'audio-opus-v1', inputLatencyProtocol: 'input-latency-v1', observabilityProtocol: 'stream-observability-v1', cursorProtocol: 'cursor-v1', cursorEchoProtocol: 'cursor-echo-v1', cursorComposeProtocol: 'cursor-compose-v1',
  backgroundVideoProtocol: 'background-video-v1', gamepadProtocol: 'gamepad-v1', pointerHoldProtocol: 'pointer-hold-v1', textInputProtocol: 'text-input-v1', displayScaleProtocol: 'display-scale-v1', displayScale: 150, touchInputProtocol: 'touch-input-v1', penInputProtocol: 'pen-input-v1', relativeMouseProtocol: 'relative-mouse-v1', caretProtocol: 'caret-v1', sessionResumeProtocol: 'session-resume-v1' };
export const channelHeader = { 'X-Multitap-Channel-Resume': 'channel-resume-v1' };
export const type = name => value => !Buffer.isBuffer(value) && value.type === name;
export async function until(check, ms = 4000) { const end = Date.now() + ms; for (;;) { const value = check(); if (value) return value; assert.ok(Date.now() < end, 'fixture_timeout'); await delay(5); } }

// What both peers do at `f.base`.
export function opening(f) {
  f.call = async (path, method = 'GET', data, headers) => { const answer = await fetch(`http://${f.base}/api/v1${path}`, { method, headers: { Authorization: 'Bearer ' + f.alice, ...(data ? { 'Content-Type': 'application/json' } : {}), ...headers }, body: data && JSON.stringify(data) }); return { status: answer.status, body: await answer.json() }; };
  f.open = (path, authorization, headers = {}) => new Promise((done, fail) => {
    const ws = new WebSocket(`ws://${f.base}${path}`, { headers: { Authorization: authorization, ...headers }, perMessageDeflate: false }); ws.messages = [];
    ws.once('unexpected-response', (_req, answer) => { answer.resume(); fail(Object.assign(Error('refused'), { status: answer.statusCode })); }); ws.on('error', fail);
    ws.ended = new Promise(end => ws.once('close', (closeCode, reason) => end({ code: closeCode, reason: String(reason) })));
    ws.on('message', (data, binary) => ws.messages.push(binary ? data : JSON.parse(String(data))));
    ws.json = value => ws.send(JSON.stringify(value));
    ws.take = async (check, ms) => { const value = await until(() => ws.messages.find(check), ms); ws.messages.splice(ws.messages.indexOf(value), 1); return value; };
    ws.once('open', () => { f.peers.push(ws); done(ws); });
  });
  f.host = async (value = capabilities) => { const ws = await f.open('/api/v1/hosts/channel', 'Host ' + f.hostToken, { 'X-Multitap-Host-Protocol': 'capabilities-v1' }); ws.json({ type: 'host.capabilities', capabilities: value }); assert.equal((await ws.take(type('host.capabilities.ack'))).accepted, true); return ws; };
  f.client = (id, headers = channelHeader) => f.open('/api/v1/sessions/' + id, 'Bearer ' + f.alice, headers);
}
export const picture = (epoch, key, marker) => { const bytes = Buffer.alloc(32); bytes[0] = 1; bytes[1] = key ? 1 : 0; bytes.writeUInt16LE(epoch, 2); bytes[12] = marker; return bytes; };
export const marked = marker => value => Buffer.isBuffer(value) && value[0] === 1 && value[12] === marker;
// A stream that shows its first picture, as the apps ask for it.
export async function streaming(f, host, { body = request, headers = channelHeader } = {}) {
  const answer = await f.call(`/desktops/${desktop}/connect`, 'POST', body); assert.equal(answer.status, 200, JSON.stringify(answer.body));
  const id = answer.body.sessionId, client = await f.client(id, headers), asked = answer.body.initialViewport, epoch = asked.epoch; await host.take(type('session.start'));
  host.json({ type: 'stream.info', codec: 'h264', ...asked, width: 1920, height: 1080, sourceWidth: 1920, sourceHeight: 1080, fpsTarget: 60, audio: { sampleRate: 48000, channels: 2, format: 's16le', available: true } });
  await client.take(type('stream.info')); host.send(picture(epoch, true, 1)); await client.take(marked(1));
  return { id, client, epoch, token: body.sessionResumeProtocol ? (await client.take(type('session.resume.token'))).token : null };
}
export const resuming = token => ({ ...channelHeader, 'X-Multitap-Resume': token });
// The Host is back and offers the stream it kept.
export async function returning(f, s) { const host = await f.host(); host.json({ type: 'host.session.resume', sessions: [s.id] }); await host.take(type('host.session.resumed')); return host; }
