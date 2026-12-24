import test from 'node:test';
import assert from 'node:assert/strict';
import { compareVersion } from '../update/protocol.mjs';
import { compareReleaseVersions, publicDownloadCatalog } from '../src/downloads.mjs';
import { compareReleaseHistoryVersions } from '../src/release-history-core.mjs';
import { newerVersion } from '../admin/js/system.js';

// 1.2.100 follows 1.2.99. Compared as text it would come before it: the server would never offer it, the console
// would show no badge, and the downloads would list the older files first.
const pairs = [['1.2.100', '1.2.99'], ['1.1.100', '1.1.98'], ['1.10.0', '1.9.99'], ['10.0.0', '9.99.99'], ['1.2.1000', '1.2.999']];

test('a part with more digits is the newer version in every comparison of the server', () => {
  for (const [newer, older] of pairs) {
    for (const [name, compare] of [['update feed', compareVersion], ['downloads', compareReleaseVersions], ['release history', compareReleaseHistoryVersions]]) {
      assert.equal(Math.sign(compare(newer, older)), 1, `${name}: ${newer} over ${older}`);
      assert.equal(Math.sign(compare(older, newer)), -1, `${name}: ${older} under ${newer}`);
      assert.equal(compare(newer, newer), 0, `${name}: ${newer} equals itself`);
    }
  }
});

test('the administrator console offers such a version and not the older one', () => {
  for (const [newer, older] of pairs) {
    assert.equal(newerVersion(newer, older), true, `${newer} over ${older}`);
    assert.equal(newerVersion(older, newer), false, `${older} under ${newer}`);
    assert.equal(newerVersion(newer, newer), false);
  }
});

test('the public downloads list the three-digit release first', () => {
  const entry = version => ({ product: 'host', version, filename: `Multitap-Host-${version}-windows-x64.exe`, format: 'installer', size: 1, sha256: 'a'.repeat(64), url: `/downloads/Multitap-Host-${version}-windows-x64.exe` });
  const listed = publicDownloadCatalog(['1.1.98', '1.1.100', '1.1.99'].map(entry)).filter(item => item.product === 'host').map(item => item.version);
  assert.deepEqual(listed, ['1.1.100', '1.1.99', '1.1.98']);
});
