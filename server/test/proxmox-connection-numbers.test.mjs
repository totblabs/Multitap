import test from 'node:test';
import assert from 'node:assert/strict';
import { readdirSync, readFileSync } from 'node:fs';

// Node names and VM IDs are unique within one Proxmox only, and with a single connection a line that forgets its number
// behaves correctly: nothing but reading the code finds it (docs/design-multi-proxmox.md chapter 14, item 12).
const folder = new URL('../src/', import.meta.url), files = readdirSync(folder).filter(name => name.endsWith('.mjs'));
const lines = files.flatMap(file => readFileSync(new URL(file, folder), 'utf8').split('\n').map((text, index) => ({ file, at: `${file}:${index + 1}`, text: text.replace(/^\s*\/\/.*$/, '') })));
const told = found => found.map(({ at, text }) => `${at} ${text.trim().slice(0, 160)}`).join('\n');

test('only proxmox-connections.mjs knows under which settings a connection is kept', () => {
  const allowed = {
    'proxmox-connections.mjs': () => true,
    // Whether an old installation had ever reached its only Proxmox, and whether this one ever did.
    'store.mjs': text => /proxmox_initialized/.test(text) || text.includes("sync = JSON.parse(this.setting('proxmox_sync')"),
  };
  const found = lines.filter(({ file, text }) => /['"`]proxmox(?:_sync|_token_status|_connections)?['"`]/.test(text) && /setting\(|Setting\(|keepFinding\(|settings/i.test(text) && !allowed[file]?.(text));
  assert.equal(told(found), '');
});

test('a VM is looked for by its number only together with its connection', () => {
  const found = lines.filter(({ text }) => /pve_vmid\s*(?:=\?|=\s*\?|<>\s*\?|IN\s*\()/.test(text) && !/pve_conn/.test(text) && !/SET [^"'`]*pve_vmid=\?[^"'`]* WHERE id=\?/.test(text));
  assert.equal(told(found), '');
});

test('registered VMs are compared and read within one connection', () => {
  const found = lines.filter(({ text }) => /registeredVmTargets\(\)/.test(text) && !/desktopId/.test(text));
  assert.equal(told(found), '');
});
