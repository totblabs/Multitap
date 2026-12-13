// Read only the counters from sample-resources.ps1. Segment by creation time
// as well as PID, since a later worker can reuse a stopped worker's PID.
import { readFile } from 'node:fs/promises';
import { resolve } from 'node:path';
import { pathToFileURL } from 'node:url';

const counters = ['privateBytes', 'handles', 'threads', 'cpu100ns'];
const nonnegative = n => Number.isSafeInteger(n) && n >= 0;

function median(series) {
  const sorted = [...series].sort((a, b) => a - b);
  const middle = sorted.length >> 1;
  return (sorted[middle] + sorted[sorted.length - middle - 1]) / 2;
}

function stats(points) {
  if (!points.length) return null;
  const values = {};
  for (const key of ['privateBytes', 'handles', 'threads']) {
    values[key] = median(points.map(p => p[key]));
  }
  return { samples: points.length, ...values };
}

export function analyze(text) {
  const groups = new Map();
  const missed = [], serviceDown = [];
  let last = null, count = 0, gaps = 0;
  for (const line of text.trim().split(/\r?\n/)) {
    const row = JSON.parse(line);
    if (!nonnegative(row.sample) || !Number.isFinite(row.seconds) || row.seconds < 0 ||
        !Array.isArray(row.processes) || !Number.isFinite(Date.parse(row.utc)) ||
        (last && (row.sample <= last.sample || row.seconds <= last.seconds))) {
      throw Error('Invalid or out-of-order sample');
    }
    gaps += row.sample - (last ? last.sample + 1 : 0);
    count++;
    last = row;
    if (row.error) { missed.push(row.sample); continue; }
    if (row.service !== 'Running') serviceDown.push(row.sample);
    const seen = new Set();
    for (const p of row.processes) {
      if (!['client', 'service', 'host-child'].includes(p.role) ||
          !nonnegative(p.pid) || seen.has(p.pid) || !Number.isFinite(Date.parse(p.started)) ||
          !counters.every(key => nonnegative(p[key]))) throw Error('Invalid process counters');
      seen.add(p.pid);
      const key = [p.pid, p.started, p.role].join('/');
      if (!groups.has(key)) groups.set(key, []);
      const group = groups.get(key);
      if (group.length && p.cpu100ns < group.at(-1).cpu100ns) throw Error('CPU time moved backwards');
      group.push({ ...p, seconds: row.seconds });
    }
  }

  const segments = [];
  for (const points of groups.values()) {
    const first = points[0], lastPoint = points.at(-1);
    const elapsed = lastPoint.seconds - first.seconds;
    const early = stats(points.filter(p => p.seconds >= 3600 && p.seconds < 10800));
    const late = stats(points.filter(p => p.seconds >= 79200 && p.seconds < 86400));
    // Require both complete two-hour windows from the same process. Never
    // infer the user's idle periods from CPU load or from an empty screen.
    let growth = null;
    if (early?.samples === 120 && late?.samples === 120 && last.seconds >= 86400 &&
        !gaps && !missed.length && count === 1441) {
      const bytes = late.privateBytes - early.privateBytes;
      const handles = late.handles - early.handles;
      growth = { bytes, handles,
        checkMemory: bytes > 64 * 1024 * 1024 && bytes > early.privateBytes * .1,
        checkHandles: handles > 20 && handles > early.handles * .1 };
    }
    segments.push({ role: first.role, pid: first.pid, started: first.started, samples: points.length,
      firstSeconds: first.seconds, lastSeconds: lastPoint.seconds,
      cpuCoresMean: elapsed > 0 ? (lastPoint.cpu100ns - first.cpu100ns) / 1e7 / elapsed : null,
      firstMiB: first.privateBytes / 1048576, lastMiB: lastPoint.privateBytes / 1048576,
      firstHandles: first.handles, lastHandles: lastPoint.handles, early, late, growth });
  }
  return { samples: count, seconds: last.seconds, gaps, missed, serviceDown,
    idlePeriodsVerified: false, segments };
}

if (process.argv[1] && import.meta.url === pathToFileURL(resolve(process.argv[1])).href) {
  if (process.argv.length !== 3) throw Error('Usage: node resource-report.mjs <samples.jsonl>');
  console.log(JSON.stringify(analyze(await readFile(process.argv[2], 'utf8')), null, 2));
}
