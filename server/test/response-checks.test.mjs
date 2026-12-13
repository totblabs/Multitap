import { test } from 'node:test';
import assert from 'node:assert/strict';
import { setImmediate as nextTurn } from 'node:timers/promises';
import { responseChecks } from '../src/response-checks.mjs';

function fixture() {
  const events = [];
  const checks = responseChecks({
    relay: { revalidate() { events.push('check'); } },
    desktopEvents: { notify() { events.push('wake'); } },
    logger: { error() { assert.fail('unexpected revalidation error'); } }
  });
  return { events, ...checks };
}

test('first stream reservation checks immediately, further grants in one turn share a trailing sweep', async () => {
  const r = fixture();
  r.reserved();
  await Promise.resolve();
  assert.deepEqual(r.events, ['check', 'wake']);
  for (let i = 0; i < 29; i++) {
    r.reserved();
    await Promise.resolve();
  }
  assert.equal(r.events.length, 2);
  await nextTurn();
  assert.deepEqual(r.events, ['check', 'wake', 'check', 'wake']);
  r.reserved();
  await Promise.resolve();
  assert.equal(r.events.length, 6);
  await nextTurn();
  assert.equal(r.events.length, 6);
});

test('a mutation never joins the delayed sweep and takes over any pending list wakeup', async () => {
  const r = fixture();
  r.reserved();
  await Promise.resolve();
  r.reserved();
  await Promise.resolve();
  r.changed(false);
  await Promise.resolve();
  assert.deepEqual(r.events, ['check', 'wake', 'check', 'wake']);
  r.changed(false);
  await Promise.resolve();
  assert.equal(r.events.at(-1), 'check');
  await nextTurn();
  assert.equal(r.events.length, 5);
});

test('late grants after an intervening mutation are checked again', async () => {
  const r = fixture();
  r.reserved();
  await Promise.resolve();
  r.reserved();
  r.changed();
  await Promise.resolve();
  r.reserved();
  await nextTurn();
  assert.deepEqual(r.events, ['check', 'wake', 'check', 'wake', 'check', 'wake']);
});

test('closing cancels pending reservation work and suppresses late responses', async () => {
  for (const pending of ['first', 'trailing']) {
    const r = fixture();
    r.reserved();
    if (pending === 'trailing') {
      await Promise.resolve();
      r.reserved();
    }
    const before = [...r.events];
    r.close();
    r.changed();
    r.reserved();
    await nextTurn();
    assert.deepEqual(r.events, before);
  }
});
