import assert from 'node:assert/strict';
import { randomUUID } from 'node:crypto';
import { test } from 'node:test';
import { Store } from '../src/store.mjs';
import { newToken, tokenHash } from '../src/security.mjs';

test('reuse the desktop list statement per database, never the assignment or user rows', t => {
  for (const vmid of [101, 102]) {
    const store = new Store(':memory:');
    t.after(() => store.close());
    const machineUuid = randomUUID(), id = 'pve-' + vmid;
    store.syncProxmox([{ vmid, node: 'fixture', name: 'VM', status: 'running', machineUuid }], 'fixture');
    const enrollment = tokenHash(newToken());
    store.issueEnrollment(id, machineUuid, enrollment, 'fixture');
    store.consumeEnrollment(enrollment, machineUuid, {
      hostname: 'Fixture', version: '1.0.0', tokenHash: tokenHash(newToken())
    });
    for (const name of ['first', 'second']) store.addUser({ name, passwordHash: tokenHash(newToken()) });
    const first = store.findUser('first').id, second = store.findUser('second').id;
    const prepare = store.db.prepare;
    let builds = 0;
    store.db.prepare = function (sql, ...args) {
      if (sql.includes('AS host_machine_uuid')) builds++;
      return prepare.call(this, sql, ...args);
    };
    const list = user => store.listDesktops(user).map(row => row.id);
    assert.deepEqual(list(first), []);
    store.assign('first', id);
    assert.deepEqual(list(first), [id]);
    assert.deepEqual(list(second), []);
    store.setUserEnabled('first', false);
    assert.deepEqual(list(first), []);
    store.setUserEnabled('first', true);
    assert.deepEqual(list(first), [id]);
    store.revoke('first', id);
    assert.deepEqual(list(first), []);
    store.assign('second', id);
    assert.deepEqual(list(second), [id]);
    assert.equal(builds, 1);
  }
});
