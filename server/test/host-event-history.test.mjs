// Tuning #8: a rolling, bounded Host event history per Host on the broker.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { once } from 'node:events';
import { WebSocket } from 'ws';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { newToken, tokenHash } from '../src/security.mjs';
import { safeDiagnosticReport, recordHostEventHistory, windowsStopSubject, hostEventHistory, hostEventCount, hostHistorySince, hostHistoryRequestWindowMs, hostHistoryClockToleranceMs } from '../src/host-diagnostics.mjs';
import { clientEntry, desktopHostList, hostEntries } from '../admin/js/timeline.js';
import { recordLimits, recordStep } from '../src/records.mjs';
import { pruneStep } from '../src/retention.mjs';
const hostEventHistoryMs = recordLimits.days * 86400000;

// Event times just before the fixtures register: a Host's history starts with its registration (hostHistorySince).
const started = Date.now(), at = ms => new Date(started + ms).toISOString();
const event = (ms, values = { action: 250, stage: 31, ok: true, items: ms }) => ({ time: at(ms), event: 'hostAction', values });
const report = (events, version = '0.2.146') => safeDiagnosticReport({ protocol: 'host-diagnostics-v1', source: 'host-service', version, collectedAt: at(0), interactiveSession: true, consoleSession: true, captureAvailable: true,
  display: { observed: true, observationAgeMs: 0, installed: true, deviceReady: true, owned: true, activeDisplay: true, configurationPending: false, recoveryRequired: false, rebootRequired: false, remoteSession: false, monitorCount: 0, width: 0, height: 0, reason: '' },
  native: { available: false }, events });

function enrolled(store, vmids) {
  store.syncProxmox(vmids.map(vmid => ({ vmid, node: 'fixture', name: 'VM' + vmid, status: 'running' })), 'fixture');
  return vmids.map((vmid, index) => {
    const code = newToken(), machine = `00000000-1234-1234-1234-00000000000${index}`;
    store.issueEnrollment('pve-' + vmid, machine, tokenHash(code), 'fixture');
    store.consumeEnrollment(tokenHash(code), machine, { hostname: 'fixture', version: '0.2.146', tokenHash: tokenHash(newToken()) });
    return store.db.prepare('SELECT id FROM hosts WHERE desktop_id=?').get('pve-' + vmid).id;
  });
}

test('Each report merges into its Host history once per event, whatever the field order', () => {
  const store = new Store(':memory:');
  try {
    const [first, second] = enrolled(store, [149, 170]), now = Date.now();
    recordHostEventHistory(store, first, report([event(1), event(2)]), now);
    // The next report repeats event 2 (fields in another order) beside a new one.
    recordHostEventHistory(store, first, report([{ time: at(2), event: 'hostAction', values: { items: 2, ok: true, stage: 31, action: 250 } }, event(3)], '0.2.147'), now + 5000);
    recordHostEventHistory(store, second, report([event(2)]), now);
    const history = hostEventHistory(store, first, now + 5000);
    assert.deepEqual(history.map(row => row.values.items), [3, 2, 1], 'newest first, each once');
    assert.equal(history[0].version, '0.2.147');
    assert.equal(history[1].version, '0.2.146', 'a repeat keeps its first receipt');
    assert.deepEqual(Object.keys(history[0]).sort(), ['event', 'receivedAt', 'time', 'values', 'version']);
    assert.equal(hostEventHistory(store, second, now).length, 1, 'Hosts are kept apart');
  } finally { store.close(); }
});

test('History is bounded: a limit kept for each Host, the newest 500 shown, and 30 days', () => {
  // Tried at a small size: the real limit is 65,536 events for each Host (records.mjs).
  const store = new Store(':memory:'); store.recordLimits = { hostEvents: 520 };
  try {
    assert.equal(recordLimits.hostShown, 500);
    const [host, other] = enrolled(store, [149, 170]), now = Date.now();
    recordHostEventHistory(store, other, report([event(1)]), now);
    for (let batch = 0; batch < 66; batch++) recordHostEventHistory(store, host, report(Array.from({ length: 8 }, (_, i) => event(batch * 8 + i))), now);
    const count = id => store.db.prepare('SELECT count(*) AS n FROM records.host_diagnostic_events WHERE host_id=?').get(id).n;
    assert.equal(count(host), 520, 'what is kept');
    assert.equal(hostEventCount(store, host), 520, 'the kept count says the same');
    assert.equal(store.db.prepare('SELECT min(id) first FROM records.host_diagnostic_events WHERE host_id=?').get(host).first, 10, 'the oldest 8 went');
    const kept = hostEventHistory(store, host, now);
    assert.equal(kept.length, 500, 'what is shown');
    assert.equal(kept[0].values.items, 527, 'the newest stays');
    assert.equal(kept.at(-1).values.items, 28, 'the newest 500 of the 528');
    assert.equal(count(other), 1, "one Host's volume never evicts another's");
    // Older than 30 days: hidden at once; a merge deletes a few of them, the sweep the rest.
    const later = now + hostEventHistoryMs + 1;
    assert.equal(hostEventHistory(store, other, later).length, 0);
    assert.equal(hostEventHistory(store, host, later).length, 0);
    recordHostEventHistory(store, host, report([event(9999)]), later);
    assert.equal(count(host) + count(other), 521 - recordStep + 1, 'one merge deletes only a few of the events past their time');
    assert.equal(hostEventHistory(store, host, later).length, 1);
    while (pruneStep(store, later));
    assert.equal(count(other), 0);
    assert.equal(count(host), 1);
    assert.equal(hostEventCount(store, other), 0);
  } finally { store.close(); }
});

test('Stored rows are re-projected on read: unknown fields and damaged rows never leave', () => {
  const store = new Store(':memory:');
  try {
    const [host] = enrolled(store, [149]), now = Date.now();
    recordHostEventHistory(store, host, report([event(1)]), now);
    const insert = store.db.prepare('INSERT INTO records.host_diagnostic_events(host_id,received_at,version,row) VALUES(?,?,?,?)');
    insert.run(host, now, '0.2.146', JSON.stringify({ time: at(2), event: 'hostAction', values: { action: 253, ok: false, token: 'DO_NOT_SEND', name: 'secret.txt' } }));
    insert.run(host, now, '0.2.146', '{not json');
    insert.run(host, now, 'DO_NOT_SEND', JSON.stringify(event(3)));
    insert.run(host, now, '0.2.146', JSON.stringify({ time: at(4), event: 'DO_NOT_SEND', values: {} }));
    const history = hostEventHistory(store, host, now);
    assert.deepEqual(history.map(row => row.time), [at(2), at(1)]);
    assert.deepEqual(history[0].values, { action: 253, ok: false });
    assert.equal(JSON.stringify(history).includes('DO_NOT_SEND'), false);
  } finally { store.close(); }
});

test('Accepted reports reach the administrator diagnostics view as history beside the latest report', async t => {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32));
  store.addUser({ name: 'admin', passwordHash: 'fixture', role: 'admin' });store.addUser({ name: 'alice', passwordHash: 'fixture', role: 'user' });
  const adminToken = newToken(), userToken = newToken();
  store.createSession(store.findUser('admin'), tokenHash(adminToken), Date.now(), 60000, 'admin');store.createSession(store.findUser('alice'), tokenHash(userToken), Date.now(), 60000);
  const vms = [{ vmid: 149, node: 'fixture', name: 'TESTER', status: 'running' }];store.syncProxmox(vms, 'fixture');store.assign('alice', 'pve-149');
  store.saveSetting('proxmox', vault.seal({ endpoint: 'https://pve.invalid', tokenId: 'fixture@pve!fixture', secret: 'fixture' }), 'fixture');
  const code = newToken(), hostToken = newToken(), machine = '00000000-1234-1234-1234-000000000001';
  store.issueEnrollment('pve-149', machine, tokenHash(code), 'fixture');store.consumeEnrollment(tokenHash(code), machine, { hostname: 'fixture', version: '0.2.146', tokenHash: tokenHash(hostToken) });
  const server = await buildServer({ store, vault, publicOrigin: 'https://diagnostics.invalid', proxmox: { inventory: async () => vms }, logger: { error: () => assert.fail('Unexpected server error') } });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));t.after(async () => { await new Promise(resolve => server.close(resolve));store.close(); });
  const base = `http://127.0.0.1:${server.address().port}`;
  const ws = new WebSocket(base.replace('http:', 'ws:') + '/api/v1/hosts/channel', { headers: { Authorization: 'Host ' + hostToken, 'X-Multitap-Host-Protocol': 'capabilities-v1' } });await once(ws, 'open');t.after(() => ws.close());
  const send = async value => { const receive = once(ws, 'message');ws.send(JSON.stringify(value));const [bytes] = await receive;return JSON.parse(bytes.toString()); };
  const api = async (who = 'admin') => { const response = await fetch(base + '/api/v1/admin/desktops/pve-149/diagnostics', { headers: who === 'admin' ? { Cookie: '__Secure-multitap-admin=' + adminToken } : { Authorization: 'Bearer ' + userToken } });return { status: response.status, body: await response.json() }; };
  await send({ type: 'host.capabilities', capabilities: { service: true, interactiveSession: true, streaming: false, virtualDisplayReady: false, monitors: [], diagnosticsSupported: true } });
  const raw = events => ({ protocol: 'host-diagnostics-v1', source: 'host-service', version: '0.2.146', collectedAt: new Date().toISOString(), interactiveSession: true, consoleSession: true, captureAvailable: true,
    display: { observed: true, observationAgeMs: 0, installed: true, deviceReady: true, owned: true, activeDisplay: true, configurationPending: false, recoveryRequired: false, rebootRequired: false, remoteSession: false, monitorCount: 0, width: 0, height: 0, reason: '' },
    native: { available: false }, events });
  assert.equal((await send({ type: 'host.diagnostics', report: raw([event(1), event(2, { action: 250, stage: 9, ok: false, token: 'DO_NOT_SEND' })]) })).accepted, true);
  store.db.prepare('UPDATE host_diagnostics SET received_at=?').run(Date.now() - 6000);
  assert.equal((await send({ type: 'host.diagnostics', report: raw([event(2, { action: 250, stage: 9, ok: false }), event(3)]) })).accepted, true);
  const view = await api();
  assert.equal(view.status, 200);
  assert.deepEqual(view.body.report.events.map(row => row.time), [at(2), at(3)], 'the latest report stays as it came');
  assert.equal(view.body.history.retentionDays, 30);assert.equal(view.body.history.limit, 500);
  assert.deepEqual(view.body.history.events.map(row => row.time), [at(3), at(2), at(1)]);
  assert.equal(JSON.stringify(view.body).includes('DO_NOT_SEND'), false);
  assert.equal((await api('alice')).status, 401, 'administrators only');
  // The VM page's timeline reads the history, each event with its own Host version.
  const ctx = { value: name => name === 'diagnostics:pve-149' ? view.body : name === 'hosts' ? { hosts: [{ desktopId: 'pve-149', diagnostics: { version: '0.2.146', events: view.body.report.events } }] } : null };
  const entries = hostEntries(desktopHostList(ctx, 'pve-149'));
  assert.equal(entries.length, 3);
  assert.ok(entries.every(entry => entry.version === '0.2.146' && entry.desktopId === 'pve-149'));
  assert.equal(entries.filter(entry => entry.failure).length, 1);
  // Without a history (an older broker, or none merged yet) it falls back to the latest report.
  const latest = [{ desktopId: 'pve-170', diagnostics: { events: [event(1)] } }];
  for (const diagnostics of [null, { history: { events: [] } }]) assert.deepEqual(desktopHostList({ value: name => name === 'hosts' ? { hosts: latest } : name === 'diagnostics:pve-170' ? diagnostics : null }, 'pve-170'), latest);
});

test('A client record is a failure by its ok; a code beside ok:true is information', () => {
  const entry = (values, code) => clientEntry({ time: at(0), event: 'drive', values, ...(code ? { code } : {}) });
  assert.equal(entry({ stage: 4, ok: true }, 'drive_session_closed').failure, false);
  assert.equal(entry({ stage: 4, ok: true }, 'drive_session_closed').code, 'drive_session_closed', 'the code is still shown');
  assert.equal(entry({ stage: 4, ok: false }, 'drive_transport_closed').failure, true);
  assert.equal(entry({ stage: 3, ok: false }).failure, true);
  assert.equal(entry({ stage: 1 }, 'unknown_failure').failure, true, 'a code without ok stays a failure (older clients)');
  assert.equal(entry({ stage: 1 }).failure, false);
});

// A Host deleted and added again: the Host keeps its own log on the PC and
// sends its newest events with every report, so without a start its earlier
// registration's events would come back into the new one.
test('A Host added again starts its history with the request it was approved from', () => {
  const store = new Store(':memory:');
  try {
    const [host] = enrolled(store, [149]), now = Date.now(), requested = now - 120000;
    store.db.prepare('INSERT INTO host_requests(id,key_hash,hostname,machine_uuid,version,status,created_at,expires_at,decided_at,desktop_id,host_id) VALUES(?,?,?,?,?,?,?,?,?,?,?)')
      .run('request-1', 'key-1', 'fixture', '00000000-1234-1234-1234-000000000000', '0.2.146', 'approved', requested, requested + 600000, requested + 1000, 'pve-149', host);
    assert.equal(hostHistorySince(store, host), requested - hostHistoryClockToleranceMs);
    const old = ms => ({ time: new Date(requested - hostHistoryClockToleranceMs - ms).toISOString(), event: 'hostAction', values: { action: 250, stage: 31, ok: true, items: ms } });
    const fresh = ms => ({ time: new Date(requested + ms).toISOString(), event: 'hostAction', values: { action: 250, stage: 31, ok: true, items: 1000 + ms } });
    recordHostEventHistory(store, host, report([old(1000), old(1), fresh(0), fresh(5)]), now);
    assert.deepEqual(hostEventHistory(store, host, now).map(row => row.values.items), [1005, 1000], 'only events since the request');
    // A row an older broker stored from the earlier registration is not shown either.
    store.db.prepare('INSERT INTO records.host_diagnostic_events(host_id,received_at,version,row) VALUES(?,?,?,?)').run(host, now, '0.2.146', JSON.stringify(old(7)));
    assert.deepEqual(hostEventHistory(store, host, now).map(row => row.values.items), [1005, 1000]);
  } finally { store.close(); }
});

test('A Host registered with an enrollment code starts its history 10 minutes before its registration', () => {
  const store = new Store(':memory:');
  try {
    const [host] = enrolled(store, [149]), now = Date.now();
    const registered = store.db.prepare('SELECT created_at FROM hosts WHERE id=?').get(host).created_at;
    assert.equal(hostHistorySince(store, host), registered - hostHistoryRequestWindowMs - hostHistoryClockToleranceMs);
    const around = ms => ({ time: new Date(registered + ms).toISOString(), event: 'hostAction', values: { action: 250, stage: 31, ok: true, items: Math.abs(ms) } });
    recordHostEventHistory(store, host, report([around(-(hostHistoryRequestWindowMs + hostHistoryClockToleranceMs + 1000)), around(-60000), around(0)]), now);
    assert.deepEqual(hostEventHistory(store, host, now).map(row => row.values.items), [0, 60000]);
  } finally { store.close(); }
});

// windows-stop-v1: the history is gone after 7 days; each unexpected stop of Windows stays as an audit event.
const stops = store => store.db.prepare("SELECT created_at,actor,subject FROM audit_events WHERE event='windows_stopped' ORDER BY id").all();
test('A stop of Windows becomes one audit event, with the reason where the Host knows it', () => {
  const store = new Store(':memory:');
  try {
    const [old, next] = enrolled(store, [184, 173]), now = Date.now(), when = ms => new Date(now - ms).toISOString();
    const stopped = { time: when(5000), event: 'hostAction', values: { action: 275, stage: 1, cause: 3, runSeconds: 46520, ok: false } };
    // A Host before 1.1.86: the service's own record is all there is. Sent again with every report.
    for (let n = 0; n < 3; n++) recordHostEventHistory(store, old, report([stopped, event(n)], '1.1.85'), now + n);
    assert.deepEqual(stops(store).map(row => [row.actor, row.subject]), [[old, 'pve-184:46520:unknown::::']]);
    // 1.1.86 sends both; only the one with the reason counts.
    const why = { time: when(2000), event: 'hostAction', values: { action: 286, stage: 1, cause: 1, win32: 0x50, runSeconds: 900, graphicsVendor: 4318, graphicsDevice: 7032, graphicsDriver: 153941, ok: false } };
    recordHostEventHistory(store, next, report([stopped, why], '1.1.86'), now); recordHostEventHistory(store, next, report([stopped, why], '1.1.87'), now + 1);
    assert.deepEqual(stops(store).slice(1).map(row => [row.actor, row.subject]), [[next, 'pve-173:900:bugcheck:0x50:4318:7032:153941']]);
  } finally { store.close(); }
});
test('The admin console still gets a stop of months ago when newer records have pushed the others out', () => {
  const store = new Store(':memory:');
  try {
    const day = 86400000, now = Date.now();
    store.db.exec('DELETE FROM audit_events');
    store.audit('login_succeeded', 'a', 'old', now - 150 * day); store.audit('windows_stopped', 'h', 'pve-184:5:silent::::', now - 150 * day);
    for (let n = 0; n < 130; n++) store.audit('login_succeeded', 'a', String(n), now - 130 + n);
    const rows = store.auditLog();
    assert.equal(rows.length, 101); assert.equal(rows.filter(row => row.event === 'login_succeeded').length, 100);
    assert.deepEqual([rows.at(-1).event, rows.at(-1).subject], ['windows_stopped', 'pve-184:5:silent::::']);
    assert.ok(rows.every((row, i) => !i || row.id < rows[i - 1].id), 'newest first, none twice');
    // One among the newest 100 as well is still one row, and the list has an end.
    store.audit('windows_stopped', 'h', 'pve-184:6:silent::::', now);
    assert.equal(store.auditLog().filter(row => row.event === 'windows_stopped').length, 2);
    for (let n = 0; n < 250; n++) store.audit('windows_stopped', 'h', 'pve-173:' + n + ':silent::::', now);
    assert.equal(store.auditLog().length, 200);
  } finally { store.close(); }
});
test('No Host fills the audit trail with stops: ten an hour, each Host for itself', () => {
  const store = new Store(':memory:');
  try {
    const [one, two] = enrolled(store, [184, 173]), now = Date.now(), hour = 3600000;
    const stop = (at, n) => ({ time: new Date(at - n * 1000).toISOString(), event: 'hostAction', values: { action: 275, stage: 1, cause: 3, runSeconds: n + 1 } });
    const send = (host, at) => { for (let batch = 0; batch < 5; batch++) recordHostEventHistory(store, host, report(Array.from({ length: 8 }, (_, n) => stop(at, batch * 8 + n)), '1.1.85'), at); };
    const count = host => stops(store).filter(row => row.actor === host).length;
    send(one, now); assert.equal(count(one), 10);
    send(two, now); assert.equal(count(two), 10, 'one Host does not use up what another may say');
    send(one, now + hour - 1000); assert.equal(count(one), 10);
    send(one, now + hour + 1000); assert.equal(count(one), 20);
  } finally { store.close(); }
});
test('Other ends, old events and a removed Host are no stop of Windows', () => {
  const at = values => windowsStopSubject({ event: 'hostAction', values }, '1.1.85');
  assert.equal(at({ action: 275, stage: 1, cause: 1, win32: 3221225477, runSeconds: 5 }), null, 'the service crashed, Windows went on');
  assert.equal(at({ action: 275, stage: 1, cause: 2, runSeconds: 5 }), null, 'the service was ended');
  assert.equal(at({ action: 275, stage: 2, cause: 3, runSeconds: 5 }), null);
  assert.equal(at({ action: 285, stage: 1, cause: 1, ok: true }), null, 'the Host was removed (hostAction 285)');
  assert.equal(windowsStopSubject({ event: 'serviceState', values: { action: 286, stage: 1 } }, '1.1.86'), null);
  for (const [version, counts] of [['1.1.85', true], ['1.1.86', false], ['1.2.0', false], ['2.0.0', false], ['1.0.99', true], ['0.9.200', true]])
    assert.equal(windowsStopSubject({ event: 'hostAction', values: { action: 275, stage: 1, cause: 3, runSeconds: 5 } }, version) !== null, counts, version);
  assert.equal(windowsStopSubject({ event: 'hostAction', values: { action: 286, stage: 1, cause: 2, runSeconds: 60 } }, '1.1.86'), '60:silent::::');
  assert.equal(windowsStopSubject({ event: 'hostAction', values: { action: 286, stage: 1, cause: 0 } }, '1.1.86'), ':unknown::::');
  const store = new Store(':memory:');
  try {
    const [host] = enrolled(store, [184]), now = Date.now() + 9 * 86400000;
    // An event of eight days ago that the Host's report still carries: not a stop of now.
    recordHostEventHistory(store, host, report([{ time: new Date(now - 8 * 86400000).toISOString(), event: 'hostAction', values: { action: 275, stage: 1, cause: 3, runSeconds: 5 } }], '1.1.85'), now);
    assert.deepEqual(stops(store), []);
  } finally { store.close(); }
});
