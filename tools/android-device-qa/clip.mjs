// Splits an H.264 Annex B clip into pictures. The clip is made with access unit delimiters (make-clip.sh).
export function accessUnits(bytes) {
  const starts = [];
  for (let i = 0; i + 4 < bytes.length; i++)
    if (bytes[i] === 0 && bytes[i + 1] === 0 && bytes[i + 2] === 1) { starts.push({ at: i > 0 && bytes[i - 1] === 0 ? i - 1 : i, type: bytes[i + 3] & 31 }); i += 3; }
  const units = [];
  for (const [n, s] of starts.entries()) {
    if (s.type === 9) units.push({ from: s.at, key: false });
    const unit = units.at(-1);
    if (!unit) throw Error('the clip has no access unit delimiter');
    if (s.type === 5) unit.key = true;
    unit.to = starts[n + 1]?.at ?? bytes.length;
  }
  return units.map(u => ({ data: bytes.subarray(u.from, u.to), key: u.key }));
}
