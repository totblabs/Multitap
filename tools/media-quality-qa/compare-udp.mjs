// Compare the two complete CSV files from MultitapHostUdpRateLoopTest --quality.
import { readFile } from 'node:fs/promises';
import { resolve } from 'node:path';
import { pathToFileURL } from 'node:url';

const header = 'link,seed,firstUs,earlyMaxGapUs,earlyHitches,earlyLost,earlyP95Ms,earlyMbps,lateHitches,lateLost,lateP95Ms,lateMbps,endMbps,allHitches,stalls,fallbacks';
const columns = header.split(',');
const links = ['narrow', 'medium', 'wide', 'fast', 'long-rtt', 'dip'];
const seeds = Array.from({ length: 10 }, (_, i) => 0x5eed + 7919 * i);

function parse(csv, name) {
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

export function compareRuns(before, after) {
  const data = [parse(before, 'before'), parse(after, 'after')];
  const results = {};
  for (const link of links) {
    const pair = data.map(runs => seeds.map(seed => runs.get(link + '/' + seed)));
    const result = { worstIncrease: null };
    for (const column of columns.slice(2)) {
      result[column] = pair.map(rows => {
        const values = rows.map(row => row[column]);
        if (column.endsWith('Us')) return Math.max(...values);
        const sum = values.reduce((a, b) => a + b, 0);
        if (column.endsWith('Mbps') || column.endsWith('Ms')) return Number((sum / rows.length).toFixed(4));
        return sum;
      });
    }
    let largest = 0;
    for (const [i, seed] of seeds.entries()) {
      const a = pair[0][i].lateHitches, b = pair[1][i].lateHitches;
      if (b - a > largest) {
        largest = b - a;
        result.worstIncrease = { seed, before: a, after: b };
      }
    }
    results[link] = result;
  }
  return results;
}

if (process.argv[1] && import.meta.url === pathToFileURL(resolve(process.argv[1])).href) {
  try {
    if (process.argv.length !== 4) throw Error('Usage: compare-udp.mjs <before.csv> <after.csv>');
    const files = await Promise.all(process.argv.slice(2).map(path => readFile(path, 'utf8')));
    console.log(JSON.stringify(compareRuns(...files), null, 2));
  } catch (error) {
    console.error(error.message);
    process.exitCode = 1;
  }
}
