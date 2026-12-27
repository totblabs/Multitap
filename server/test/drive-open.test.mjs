import { test } from 'node:test';
import assert from 'node:assert/strict';
import { EventEmitter } from 'node:events';
import { WebSocket } from 'ws';
import { DriveRelay, driveLimits } from '../src/drive.mjs';

// Actual relay handlers, in-memory peers. No listener, credentials or filesystem.
class Peer extends EventEmitter {
  readyState = WebSocket.OPEN; bufferedAmount = 0; sent = [];
  send(text, options, done) { this.sent.push(JSON.parse(text)); done?.(); }
  close() { this.readyState = WebSocket.CLOSED; this.emit('close'); }
  terminate() { this.close(); }
  pause() {} resume() {} ping() {}
  json(value) { this.emit('message', Buffer.from(JSON.stringify(value)), false); }
  last(type) { return this.sent.findLast(x => x.type === type); }
}
function fixture(t, { client = true, host = true, driveFs = false, clientFs, hostFs, deletable } = {}) {
  let allowed = true, authorized = true;
  const session = { id: 'fixture-session', mode: 'stream', driveEnabled: true, ...(driveFs ? { driveFs: true } : {}),
    userId: 'user', desktopId: 'vm', ws: { readyState: WebSocket.OPEN } };
  const owner = { current: s => s === session, authorized: () => authorized,
    store: { devicePolicy: () => ({ drives: allowed }) } };
  const relay = new DriveRelay(owner), c = new Peer(), h = new Peer();
  const req = (enabled, fs, word) => ({ headers: { ...(enabled ? { 'x-multitap-drive-open': 'drive.open-v1' } : {}), ...(fs ? { 'x-multitap-drive-fs': fs } : {}), ...(word ? { 'x-multitap-drive-deletable': word } : {}) } });
  relay.attach(c, session, 'client', req(client, clientFs, deletable)); relay.attach(h, session, 'host', req(host, hostFs));
  t.after(() => relay.close());
  return { relay, c, h, session, deny: () => { allowed = false; }, revoke: () => { authorized = false; } };
}
const share = { id: 'docs', name: 'Documents', readOnly: false };
const select = f => f.c.json({ type: 'drive.shares', shares: [share] });
const mapped = (f, letter = 'Z') => f.h.json({ type: 'drive.mounted', shares: [{ id: 'docs', state: 'mapped', letter }] });
const open = (f, id = 1) => f.c.json({ type: 'drive.open', id, share: 'docs' });
const ack = (f, id = 1) => f.h.json({ type: 'drive.opened', id, share: 'docs', ok: true });

test('open marker is bilateral; released peers keep exact ready fields', t => {
  for (const options of [{ client: false }, { host: false }, { client: false, host: false }]) {
    const f = fixture(t, options);
    assert.deepEqual(Object.keys(f.c.last('drive.ready')).sort(), ['limits', 'protocol', 'sessionId', 'type']);
    select(f); mapped(f); open(f);
    assert.equal(f.h.last('drive.open'), undefined);
    assert.equal(f.session.driveClosed, true);
  }
});
test('selection alone never authorizes opening; current mapped share does', t => {
  const f = fixture(t); select(f); open(f);
  assert.equal(f.c.last('drive.opened').error, 'drive_share_unknown');
  assert.equal(f.h.last('drive.open'), undefined);
  mapped(f); open(f, 2);
  assert.deepEqual(f.h.last('drive.open'), { type: 'drive.open', id: 2, share: 'docs' });
  ack(f, 2); assert.equal(f.c.last('drive.opened').ok, true);
});
test('no caller path, shell arguments or noninteger IDs are accepted', t => {
  for (const extra of [{ path: 'C:\\Windows' }, { command: 'explorer.exe' }, { id: 1.5 }, { id: 0 }]) {
    const f = fixture(t); select(f); mapped(f);
    f.c.json({ type: 'drive.open', id: 1, share: 'docs', ...extra });
    assert.equal(f.h.last('drive.open'), undefined); assert.equal(f.session.driveClosed, true);
  }
});
test('single actual slot survives ordinary request timeout observation', t => {
  const f = fixture(t); select(f); mapped(f); open(f);
  f.session.drivePair.createdAt = 0; f.relay.requestMs = -1; f.relay.revalidate();
  open(f, 2); assert.equal(f.c.last('drive.opened').error, 'drive_busy');
  assert.equal(f.h.sent.filter(x => x.type === 'drive.open').length, 1);
  ack(f); open(f, 3); assert.equal(f.h.last('drive.open').id, 3);
});
test('removed or replaced mapping cannot bless a late success', t => {
  for (const remove of [false, true]) {
    const f = fixture(t); select(f); mapped(f); open(f);
    if (remove) f.c.json({ type: 'drive.shares', shares: [] }); else mapped(f, 'Y');
    ack(f); assert.equal(f.c.last('drive.opened').error, 'drive_share_unknown');
  }
});
test('readonly-only change preserves the same current mapping', t => {
  const f = fixture(t); select(f); mapped(f); open(f);
  f.c.json({ type: 'drive.shares', shares: [{ ...share, readOnly: true }] });
  ack(f); assert.equal(f.c.last('drive.opened').ok, true);
});
test('permission loss and exact session end retire opens before forwarding', t => {
  for (const finish of [f => f.deny(), f => f.revoke(), f => f.relay.closeSession(f.session, 'session_ended')]) {
    const f = fixture(t); select(f); mapped(f); open(f);
    finish(f); const count = f.c.sent.length; ack(f);
    assert.equal(f.c.sent.slice(count).some(x => x.type === 'drive.opened'), false);
    assert.equal(f.session.driveClosed, true);
  }
});
test('old channel replies cannot reach a replacement pair', t => {
  const f = fixture(t); select(f); mapped(f); open(f);
  const count = f.c.sent.length; f.session.drivePair = {};
  ack(f); assert.equal(f.c.sent.length, count);
});

test('actual terminal unknown permits a later explicit request without replay', t => {
  const f = fixture(t); select(f); mapped(f); open(f);
  f.h.json({ type: 'drive.opened', id: 1, share: 'docs', ok: false, error: 'drive_open_unknown' });
  assert.equal(f.h.sent.filter(x => x.type === 'drive.open').length, 1);
  open(f, 2); assert.equal(f.h.last('drive.open').id, 2);
});

// Revision 2 of the file operations (X-Multitap-Drive-Fs) is bilateral in the same way, and needs a session with the Host's WinFsp volumes.
const both = { driveFs: true, clientFs: '2', hostFs: '2' };
const file = { name: 'a.txt', dir: false, size: 3, modified: 1761300000000, created: 1761200000000, readOnly: false };
const asked = [
  { op: 'deletable', path: 'a.txt' }, { op: 'stat', path: 'a.txt', write: true }, { op: 'create', path: 'a.txt', dir: false, truncate: false, attributes: 0x20 }, { op: 'touch', path: 'a.txt', attributes: 0x02 }, { op: 'touch', path: 'a.txt', created: 5 },
  { op: 'touch', path: 'a.txt', modified: 5, modifiedTicks: 1 }, { op: 'touch', path: 'a.txt', modified: 5, created: 5, createdTicks: 1 }];
const answered = [{ attributes: 0x20 }, { modifiedTicks: 1 }, { createdTicks: 1 }];
const request = (f, value) => f.h.json({ type: 'drive.request', id: 1, share: 'docs', ...value });
test('revision 2 holds only where the app, the Host and the session have it; every other mixture stays exactly as it was', t => {
  const plain = { type: 'drive.ready', sessionId: 'fixture-session', protocol: 'drive-v1', limits: driveLimits, openProtocol: 'drive.open-v1' };
  const older = [{ driveFs: true, hostFs: '2' }, { driveFs: true, clientFs: '2' }, { driveFs: true }, { clientFs: '2', hostFs: '2' }, { driveFs: true, clientFs: '1', hostFs: '2' }, { driveFs: true, clientFs: '02', hostFs: '2' }, { driveFs: true, clientFs: '2, 2', hostFs: '2' }];
  for (const mixture of older) {
    const name = JSON.stringify(mixture), first = fixture(t, mixture);
    assert.deepEqual([...first.c.sent, ...first.h.sent].map(value => JSON.stringify(value)), [JSON.stringify(plain), JSON.stringify({ ...plain, notices: true })], name);
    for (const value of asked) {
      const f = fixture(t, mixture); select(f); request(f, value);
      assert.equal(f.c.last('drive.request'), undefined, name + JSON.stringify(value)); assert.equal(f.session.driveClosed, true);
    }
    for (const op of [{ op: 'stat', path: 'a.txt' }, { op: 'list', path: '', cursor: 0 }]) for (const extra of [{}, ...answered]) {
      const f = fixture(t, mixture); select(f); request(f, op); const entry = { ...file, ...extra };
      f.c.json({ type: 'drive.response', id: 1, ok: true, ...(op.op === 'stat' ? { entry } : { entries: [entry] }) });
      assert.equal(f.h.last('drive.response') !== undefined, !Object.keys(extra).length, name + JSON.stringify(extra));
    }
    for (const said of [{}, { entry: file }]) {
      const f = fixture(t, mixture); select(f); request(f, { op: 'touch', path: 'a.txt', modified: 5 }); f.c.json({ type: 'drive.response', id: 1, ok: true, ...said });
      assert.equal(f.h.last('drive.response') !== undefined, !said.entry, name + JSON.stringify(said));
    }
  }
  // A later app or Host names a later revision: this server's newest holds.
  for (const mixture of [both, { ...both, clientFs: '3' }, { ...both, hostFs: '12' }]) {
    const f = fixture(t, mixture); assert.deepEqual([f.c.last('drive.ready'), f.h.last('drive.ready')], [{ ...plain, fsRevision: 2 }, { ...plain, fsRevision: 2, notices: true }]);
    for (const [at, value] of asked.entries()) {
      const id = at + 1, answer = { type: 'drive.response', id, ok: true, ...(['touch', 'stat'].includes(value.op) ? { entry: { ...file, attributes: 0x02 } } : {}) };
      select(f); f.h.json({ type: 'drive.request', id, share: 'docs', ...value }); assert.deepEqual(f.c.last('drive.request'), { type: 'drive.request', id, share: 'docs', ...value });
      f.c.json(answer); assert.deepEqual(f.h.last('drive.response'), answer);
    }
  }
});
// The op `deletable` is older than the revision: an app names it by itself (X-Multitap-Drive-Deletable) and the Host hears of it in its
// drive.ready. With an app or a Host that knows no revision it still goes that way, and nothing else of revision 2 does.
test('deletable goes by the word it had before the revision wherever that does not hold', t => {
  const plain = { type: 'drive.ready', sessionId: 'fixture-session', protocol: 'drive-v1', limits: driveLimits, openProtocol: 'drive.open-v1' };
  for (const mixture of [{ driveFs: true }, { driveFs: true, clientFs: '2' }, { driveFs: true, hostFs: '2' }]) {
    const name = JSON.stringify(mixture), first = fixture(t, { ...mixture, deletable: '1' });
    assert.deepEqual([first.c.sent, first.h.sent], [[plain], [{ ...plain, notices: true, deletable: true }]], name);
    select(first);
    for (const [at, said] of [{ ok: true }, { ok: false, error: 'drive_busy' }].entries()) {
      const value = { type: 'drive.request', id: at + 1, share: 'docs', op: 'deletable', path: 'a.txt' }, answer = { type: 'drive.response', id: at + 1, ...said };
      first.h.json(value); assert.deepEqual(first.c.last('drive.request'), value, name); first.c.json(answer); assert.deepEqual(first.h.last('drive.response'), answer, name);
    }
    for (const value of [...asked.filter(item => item.op !== 'deletable'), { op: 'deletable', path: '' }, { op: 'deletable', path: 'a.txt', write: true }]) {
      const f = fixture(t, { ...mixture, deletable: '1' }); select(f); request(f, value);
      assert.equal(f.c.last('drive.request'), undefined, name + JSON.stringify(value)); assert.equal(f.session.driveClosed, true);
    }
  }
  // Not where the session has no such volumes, not for another word, and not beside the revision, which has it in itself.
  for (const [mixture, word, said] of [[{}, '1', {}], [{ driveFs: true }, '0', {}], [{ driveFs: true }, 'yes', {}], [both, '1', { fsRevision: 2 }]]) {
    const f = fixture(t, { ...mixture, deletable: word }); assert.deepEqual(f.h.last('drive.ready'), { ...plain, ...said, notices: true });
    select(f); request(f, { op: 'deletable', path: 'a.txt' }); assert.equal(f.c.last('drive.request') !== undefined, mixture === both, JSON.stringify([mixture, word]));
  }
});
test('revision 2 carries only the marks and the ranges it names', t => {
  const touch = extra => ({ op: 'touch', path: 'a.txt', ...extra }), create = extra => ({ op: 'create', path: 'a', dir: false, truncate: false, ...extra });
  for (const bad of [touch({}), touch({ modifiedTicks: 1 }), touch({ created: 5, modifiedTicks: 1 }), touch({ modified: 5, createdTicks: 1 }), touch({ attributes: 0, createdTicks: 1 }), touch({ modified: 5, modifiedTicks: 10000 }), touch({ modified: 5, modifiedTicks: -1 }), touch({ modified: 5, modifiedTicks: 0.5 }),
    touch({ created: 253402300800000 }), touch({ created: -1 }), touch({ modified: null, attributes: 0 }), touch({ attributes: 0x10 }), touch({ attributes: 0x80 }), touch({ attributes: 0x1000 }), touch({ attributes: 0x400020 }), touch({ attributes: -1 }), touch({ attributes: 2 ** 32 }), touch({ attributes: '2' }), touch({ attributes: 2, accessed: 5 }), { ...touch({ attributes: 2 }), path: '' },
    create({ attributes: 0x40 }), create({ attributes: 0x401020 }), create({ attributes: 0x21, modified: 5 }), create({ dir: true, attributes: 0x04 }), create({ dir: true, attributes: 0x20 }), { op: 'deletable', path: '' }, { op: 'deletable', path: 'x', dir: false }, { op: 'stat', path: 'a.txt', attributes: 0 }, { op: 'delete', path: 'a.txt', attributes: 0 },
    { op: 'stat', path: '', write: true }, { op: 'stat', path: 'a.txt', write: false }, { op: 'stat', path: 'a.txt', write: 1 }, { op: 'stat', path: 'a.txt', write: null }, { op: 'list', path: 'd', cursor: 0, write: true }, { op: 'deletable', path: 'a.txt', write: true }, touch({ attributes: 0, write: true })]) {
    const f = fixture(t, both); select(f); request(f, bad);
    assert.equal(f.c.last('drive.request'), undefined, JSON.stringify(bad)); assert.equal(f.c.last('drive.error').reason, 'drive_invalid_message');
  }
  for (const extra of [{ attributes: 0x10 }, { attributes: 0x80 }, { attributes: 0x40020 }, { attributes: 0x401000, dir: true, size: 0 }, { attributes: 0x20, dir: true, size: 0 }, { attributes: 0x01, dir: true, size: 0 }, { modifiedTicks: 10000 }, { createdTicks: -1 }, { createdTicks: '1' }, { attributes: null }, { marks: 1 }]) {
    for (const op of [{ op: 'stat', path: 'a.txt' }, touch({ attributes: 0 })]) {
      const f = fixture(t, both); select(f); request(f, op); f.c.json({ type: 'drive.response', id: 1, ok: true, entry: { ...file, ...extra } });
      assert.equal(f.h.last('drive.response'), undefined, JSON.stringify(extra)); assert.equal(f.h.last('drive.error').reason, 'drive_invalid_message');
    }
  }
  // What the file has after a `touch` is part of its answer, and of no other's.
  for (const [op, said] of [[touch({ attributes: 0 }), {}], [create({ attributes: 0x20 }), { entry: file }], [{ op: 'deletable', path: 'a.txt' }, { entry: file }]]) {
    const f = fixture(t, both); select(f); request(f, op); f.c.json({ type: 'drive.response', id: 1, ok: true, ...said });
    assert.equal(f.h.last('drive.response'), undefined, op.op); assert.equal(f.h.last('drive.error').reason, 'drive_invalid_message');
  }
});
