// Compare the two complete CSV files from MultitapHostUdpRateLoopTest --quality.
import { readFile } from 'node:fs/promises';
import { resolve } from 'node:path';
import { pathToFileURL } from 'node:url';

const header = 'link,seed,firstUs,earlyMaxGapUs,earlyHitches,earlyLost,earlyP95Ms,earlyMbps,lateHitches,lateLost,lateP95Ms,lateMbps,endMbps,allHitches,stalls,fallbacks';
const columns = header.split(',');
const standardLinks = ['narrow', 'medium', 'wide', 'fast', 'long-rtt', 'dip'];
const standardSeeds = Array.from({ length: 10 }, (_, i) => 0x5eed + 7919 * i);
const openingSeeds = [
  ...standardSeeds,
  ...Array.from({ length: 10 }, (_, i) => 0x39f7d + 7919 * i),
  ...Array.from({ length: 40 }, (_, i) => 0xfabcd + 7907 * i),
];

function parse(csv, name, links, seeds) {
  const [line, ...rows] = csv.trim().split(/\r?\n/);
  if (line !== header) throw Error(`${name}: unexpected CSV header`);
  const runs = new Map();
  for (const [i, row] of rows.entries()) {
    const values = row.split(',');
    const run = { link: values[0] };
    const invalid = () => Error(`${name}: invalid result at line ${i + 2}`);
    if (values.length !== columns.length || !links.includes(run.link)) throw invalid();
    for (let j = 1; j < columns.length; ++j) {
      const key = columns[j], value = Number(values[j]);
      if (!/^\d+(?:\.\d+)?$/.test(values[j]) || !Number.isFinite(value) ||
          (!key.endsWith('Mbps') && !Number.isSafeInteger(value))) throw invalid();
      run[key] = value;
    }
    const key = run.link + '/' + run.seed;
    if (!run.firstUs || !seeds.includes(run.seed) || runs.has(key)) throw invalid();
    runs.set(key, run);
  }
  if (runs.size !== links.length * seeds.length) throw Error(`${name}: incomplete simulation`);
  return runs;
}

export function compareRuns(before, after, startup = false) {
  const links = startup ? ['narrow', 'rise'] : standardLinks;
  const seeds = startup ? openingSeeds : standardSeeds;
  const data = [parse(before, 'before', links, seeds), parse(after, 'after', links, seeds)];
  const results = {};
  for (const link of links) {
    const pair = data.map(runs => seeds.map(seed => runs.get(link + '/' + seed)));
    const result = {};
    for (const column of columns.slice(2)) {
      result[column] = pair.map(rows => {
        const values = rows.map(row => row[column]);
        if (column.endsWith('Us')) return Math.max(...values);
        const sum = values.reduce((a, b) => a + b, 0);
        if (column.endsWith('Mbps') || column.endsWith('Ms')) return Number((sum / rows.length).toFixed(4));
        return sum;
      });
    }
    for (const [metric, worst] of [['earlyHitches', 'worstEarlyIncrease'], ['lateHitches', 'worstIncrease']]) {
      result[worst] = null;
      result[metric + 'Median'] = pair.map(rows => {
        const sorted = rows.map(row => row[metric]).sort((a, b) => a - b);
        const mid = sorted.length / 2;
        return (sorted[mid - 1] + sorted[mid]) / 2;
      });
      let largest = 0;
      for (const [i, seed] of seeds.entries()) {
        const a = pair[0][i][metric], b = pair[1][i][metric];
        if (b - a > largest) {
          largest = b - a;
          result[worst] = { seed, before: a, after: b };
        }
      }
    }
    // An average can hide a single run that misses the recovery goal.
    result.worstRecovery = null;
    result.slowerFirstPictures = 0;
    for (const [i, seed] of seeds.entries()) {
      const a = pair[0][i], b = pair[1][i];
      if (b.firstUs > a.firstUs) ++result.slowerFirstPictures;
      if (a.endMbps > 0 && b.endMbps < a.endMbps) {
        const ratio = b.endMbps / a.endMbps;
        if (!result.worstRecovery || ratio < result.worstRecovery.ratio)
          result.worstRecovery = { seed, before: a.endMbps, after: b.endMbps, ratio };
      }
    }
    results[link] = result;
  }
  return results;
}

if (process.argv[1] && import.meta.url === pathToFileURL(resolve(process.argv[1])).href) {
  try {
    const startup = process.argv[2] === '--quality-startup';
    const paths = process.argv.slice(startup ? 3 : 2);
    if (paths.length !== 2) throw Error('Usage: compare-udp.mjs [--quality-startup] <before.csv> <after.csv>');
    const files = await Promise.all(paths.map(path => readFile(path, 'utf8')));
    console.log(JSON.stringify(compareRuns(...files, startup), null, 2));
  } catch (error) {
    console.error(error.message);
    process.exitCode = 1;
  }
}
