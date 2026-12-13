import assert from 'node:assert/strict';
import { EventEmitter } from 'node:events';
import test from 'node:test';
import { ClipboardRelay } from '../../server/src/clipboard.mjs';
import { observeClipboard } from './relay_timeline.mjs';

function socket() {
  return Object.assign(new EventEmitter(), {
    readyState: 1,
    bufferedAmount: 0,
    send(_message, callback) { callback?.(); },
    ping() { if (!this.silent) this.emit('pong'); },
    close() { this.readyState = 3; },
    terminate() { this.readyState = 3; },
  });
}

function setup(t) {
  const policy = { textToRemote: true, textToLocal: true, filesToRemote: true, filesToLocal: true };
  const clipboard = new ClipboardRelay({
    current: () => true, authorized: () => true, store: { clipboardPolicy: () => policy },
  });
  t.after(() => clipboard.close());
  const events = [];
  const teardown = observeClipboard(clipboard, event => events.push(event));
  const session = {
    mode: 'stream', ws: socket(), host: { capabilities: { clipboard: true } },
    clipboardEnabled: true, clipboardPolicy: policy,
  };
  function connect() {
    const host = socket(), client = socket();
    clipboard.attach(host, session, 'host');
    clipboard.attach(client, session, 'client');
    return { host, client, pair: session.clipboardPair };
  }
  return { clipboard, events, connect, teardown };
}

test('a silent host closes by heartbeat, while normal shutdown has an earlier teardown marker', t => {
  const { clipboard, events, connect, teardown } = setup(t);
  const first = connect();
  first.host.silent = true;
  clipboard.heartbeat();
  assert.equal(first.pair.closed, false);
  clipboard.heartbeat();
  const lost = events.find(e => e.event === 'closePair');
  assert.equal(lost.heartbeat, true);
  assert.equal(lost.hostAlive, false);
  assert.equal(lost.transportClosed, true);
  assert.equal(events.some(e => e.event === 'teardown'), false);

  const next = connect();
  first.host.emit('close', 1006);
  clipboard.heartbeat();
  clipboard.heartbeat();
  assert.equal(next.pair.closed, false);
  teardown();
  next.client.emit('close', 1000);
  const fresh = events.filter(e => e.pair !== lost.pair);
  assert.deepEqual(fresh.slice(-3).map(e => e.event), ['teardown', 'socketClose', 'closePair']);
  assert.equal(fresh.at(-1).heartbeat, false);
  assert.equal(fresh.at(-2).role, 'client');
});

test('messages and error text never enter the timeline', t => {
  const { clipboard, events, connect } = setup(t);
  const { pair, client } = connect();
  const sample = 'private-test-value';
  clipboard.send(pair, 'client', { type: 'clipboard.begin', requestId: sample });
  for (let i = 0; i < 3; i++) clipboard.send(pair, 'client', { type: 'clipboard.chunk', data: sample });
  clipboard.send(pair, 'client', { type: 'clipboard.commit', requestId: sample });
  clipboard.send(pair, 'client', { type: sample });
  client.emit('error', new Error(sample));
  assert.equal(JSON.stringify(events).includes(sample), false);
  assert.equal(events.filter(e => e.event === 'firstChunk').length, 1);
  assert.equal(events.find(e => e.event === 'clipboard.commit').chunks, 3);
  assert.deepEqual(events.slice(-2).map(e => e.event), ['socketError', 'closePair']);
  assert.equal(events.at(-1).heartbeat, false);
});
