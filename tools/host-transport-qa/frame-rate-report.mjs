// Only fixed numeric fields from the Host diagnostic ring. These are sparse
// encoder decisions, not an FPS measurement or one sample per frame.
import { readFile } from 'node:fs/promises';
import { resolve } from 'node:path';
import { pathToFileURL } from 'node:url';

const uint32 = n => Number.isInteger(n) && n >= 0 && n <= 0xffffffff;

export function frameRateReport(sources) {
  const rates = [], backoffs = [], limits = [];
  let unreadable = 0;
  for (const text of sources) {
    for (const line of text.replace(/^\uFEFF/, '').split(/\r?\n/)) {
      if (!line.trim()) continue;
      let row;
      try { row = JSON.parse(line); } catch { unreadable++; continue; }
      if (row?.event !== 'hostAction') continue;
      const v = row.values;
      const rate = v?.action === 200 && v.stage === 254;
      if (!rate && v?.action !== 278 && v?.action !== 279) continue;
      const t = typeof row.time === 'string' ? Date.parse(row.time) : NaN;
      if (!Number.isFinite(t)) { unreadable++; continue; }
      const time = new Date(t).toISOString();
      if (rate) {
        // arrival_frame_rate.hpp, ArrivalFrameRate::record
        if (!uint32(v.error)) { unreadable++; continue; }
        rates.push({ time, told: v.error & 255, paced: (v.error >>> 8) & 255,
          sustained: (v.error >>> 16) & 255, fastestFour: v.error >>> 24 });
      } else if (v.action === 278) {
        // path_edge_record.hpp combines steps in a one-minute window.
        if (!uint32(v.expected) || !uint32(v.stale) || !uint32(v.items ?? 0)) { unreadable++; continue; }
        backoffs.push({ time, leftKbps: v.expected, queueMs: v.stale, steps: 1 + (v.items ?? 0) });
      } else {
        // refresh_ceiling.hpp: zero means no measured limit, with 60 as fallback.
        if (![1, 2, 3, 4].includes(v.stage) || !uint32(v.expected)) { unreadable++; continue; }
        limits.push({ time, stage: v.stage, measured: v.expected || null, advertised: v.expected || 60 });
      }
    }
  }
  return { unreadable, rates, backoffs, limits };
}

if (process.argv[1] && pathToFileURL(resolve(process.argv[1])).href === import.meta.url) {
  const files = process.argv.slice(2);
  if (!files.length) throw new Error('Provide Host event files in chronological order');
  const report = frameRateReport(await Promise.all(files.map(path => readFile(path, 'utf8'))));
  console.log(JSON.stringify(report));
  if (report.unreadable) process.exitCode = 1;
}
