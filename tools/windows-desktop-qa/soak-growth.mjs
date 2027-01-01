// Whether a process grew over a soak: the middle of its second quarter of samples against the middle of its last one (samples.csv of sampler.ps1, once a minute).
// Windows' own window manager keeps about ten handles for every change of the display and the process of the display
// driver (a signed driver that is taken as it is) about one, both with memory that stays flat.
// "host-workers" adds up every process of the Host but its service: one that always stays, and one more for as long as a connection lasts. How many of the
// samples fall into a connection is chance (8 to 16 of 42), so its sums are compared only between samples with the fewest processes of their quarter; a process
// that stays behind raises that fewest number, which is a fault of its own (run 53108988971 of 1 January 2027 went red by chance alone: 252 -> 514 handles).
const middle = list => { const part = [...list].sort((a, b) => a - b); return part[part.length >> 1]; };
const quarter = (list, n) => list.slice(Math.floor(list.length * (n - 1) / 4), Math.floor(list.length * n / 4));
export const samplesOf = text => text.replace(/^\uFEFF/, '').trim().split(/\r?\n/).slice(1).map(l => l.split(','));
export function growth(samples, changes = 0) {
  const growth = {}, grew = [];
  for (const what of new Set(samples.map(s => s[1]))) {
    const own = samples.filter(s => s[1] === what); if (own.length < 40) continue;
    const [early, late] = [2, 4].map(n => { const part = quarter(own, n), fewest = Math.min(...part.map(s => Number(s[7]))); return { fewest, rows: what === 'host-workers' ? part.filter(s => Number(s[7]) === fewest) : part }; });
    if (what === 'host-workers') { (growth[what] ??= {}).processes = [early.fewest, late.fewest]; if (late.fewest > early.fewest) grew.push(`${what} processes ${early.fewest} -> ${late.fewest}`); }
    for (const [column, name, ratio, least] of [[2, 'privateMB', 1.25, 25], [3, 'handles', 1.2, 150], [4, 'threads', 1.3, 10], [5, 'gdi', 1.3, 100], [6, 'user', 1.3, 100]]) {
      const from = middle(early.rows.map(s => Number(s[column]))), to = middle(late.rows.map(s => Number(s[column]))); (growth[what] ??= {})[name] = [from, to];
      if (to > from * ratio && to - from > least + (name === 'handles' ? ({ dwm: 25, WUDFHost: 3 }[what] ?? 0) * changes : 0)) grew.push(`${what} ${name} ${from} -> ${to}`);
    }
  }
  return { growth, grew };
}
