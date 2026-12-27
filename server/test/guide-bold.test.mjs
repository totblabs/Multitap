import assert from 'node:assert/strict';
import { existsSync, readFileSync, readdirSync, statSync } from 'node:fs';
import { join } from 'node:path';
import test from 'node:test';

// CommonMark closes ** only when no punctuation mark or symbol stands before it, or when a space or another one follows. A Korean particle
// follows at once, so "**▾**에서" shows its asterisks on GitHub; such a place is written <b>▾</b>에서.
const punct = c => /[\p{P}\p{S}]/u.test(c), space = c => c === undefined || /\s/u.test(c);
function unclosedBold(line) {
  const l = line.replace(/`[^`]*`/g, m => 'x'.repeat(m.length)).replace(/\\\*/g, 'xx'), bad = []; let open = false;
  for (const { index } of l.matchAll(/\*\*/g)) {
    const before = l[index - 1], after = l[index + 2];
    const opens = !space(after) && (!punct(after) || space(before) || punct(before)), closes = !space(before) && (!punct(before) || space(after) || punct(after));
    if (!(open ? closes : opens)) bad.push(line.slice(Math.max(0, index - 30), index + 12)); open = !open;
  }
  if (open) bad.push(line.slice(-40)); return bad;
}
const root = join(import.meta.dirname, '..', '..'), source = join(root, 'tools', 'oss', 'public');
const guides = [existsSync(source) ? source : root, join(root, 'docs', 'guide')];

test('the check knows what GitHub shows with its asterisks', () => {
  for (const line of ['카드의 **▾**를 누릅니다.', '**폴더 추가…**를 누릅니다.', '**자동 (권장)**입니다.', '**열린 채로 끝남']) assert.equal(unclosedBold(line).length, 1, line);
  for (const line of ['**연결**을 누릅니다.', '<b>▾</b>를 누릅니다.', '카드의 **▾** 옆', '**자동 (권장)**, 그리고', '`**`는 코드', '**A** · **B(가)**']) assert.deepEqual(unclosedBold(line), [], line);
});

test('no guide and no public page shows the asterisks of a bold text', () => {
  const files = [], add = f => { if (f.endsWith('.md')) files.push(f); };
  const walk = d => { for (const n of readdirSync(d)) { const p = join(d, n); if (statSync(p).isDirectory()) walk(p); else add(p); } };
  for (const d of guides) { if (!existsSync(d)) continue; if (d === root) { for (const n of readdirSync(d)) if (statSync(join(d, n)).isFile()) add(join(d, n)); } else walk(d); }
  assert.ok(files.length >= 20, `${files.length} files`); const bad = [];
  for (const f of files) { let fence = false; readFileSync(f, 'utf8').split(/\r?\n/).forEach((line, i) => { if (/^\s*(```|~~~)/.test(line)) fence = !fence; else if (!fence) for (const b of unclosedBold(line)) bad.push(`${f.slice(root.length + 1)}:${i + 1} ${b}`); }); }
  assert.deepEqual(bad, []);
});
