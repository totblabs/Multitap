// The desktop's side of files that come from the app (file-drop-v1, docs/remote-session-protocol.md): takes the place, asks for the list,
// then for one file after another as Explorer does, and keeps the length and SHA-256 of what really arrived. The other way
// (phone-save-v1): what was copied here ({ path, bytes } each) is announced without its list and served as it is asked for.
// With `dragged` this desktop is dragging those files whenever the app asks (file-drag-v1); how each drag ended goes to `ends`.
import { createHash } from 'node:crypto';
import { createRequire } from 'node:module';
const { WebSocket } = createRequire(new URL('../../server/package.json', import.meta.url))('ws');
const announced = Object.fromEntries(['Limits:2', 'Formats:2', 'Pull:1', 'Scale:1', 'OnPaste:1', 'PullQueue:1', 'Deferred:1', 'Drop:1'].map(v => v.split(':')).map(([k, v]) => ['X-Multitap-Clipboard-' + k, v]));

export class ClipboardHost {
  constructor(url, token, say, drops, copied = () => [], { dragged = null, ends = [] } = {}) {
    Object.assign(this, { url, token, say, drops, copied, dragged, ends, offers: new Map(), serving: null, asked: [], pulls: 0, waiting: new Map(), closed: false }); this.dial();
  }
  dial() {
    if (this.closed) return;
    const ws = this.ws = new WebSocket(this.url, { perMessageDeflate: false, headers: { Authorization: 'Host ' + this.token, ...announced, ...(this.dragged ? { 'X-Multitap-Clipboard-Drag': '1' } : {}) } });
    ws.on('error', e => this.say('clipboard error', e.message));
    // The pair ends with either side of it (the app came back over another connection): the next one is asked for, as the Host does.
    ws.on('close', (code, why) => { this.say('clipboard closed', code, why.toString()); for (const w of this.waiting.values()) w.fail(Error('the clipboard connection ended')); this.waiting.clear(); this.serving = null; this.asked = []; this.again = setTimeout(() => this.dial(), 1000); });
    ws.on('message', d => { const m = JSON.parse(d.toString()); this.received(m).catch(e => this.say('clipboard', m.type, 'FAILED', e.stack)); });
  }
  close() { this.closed = true; clearTimeout(this.again); this.ws.close(); }
  send(m) { if (this.ws.readyState === 1) this.ws.send(JSON.stringify(m)); }
  async received(m) {
    if (m.type === 'clipboard.ready') { this.window = m.clipboardPullQueue === 'pull-queue-4-v1' ? { units: 128, bytes: 4 * 1024 * 1024 } : { units: 32, bytes: 1024 * 1024 }; this.say('clipboard ready', m.clipboardDrop ?? 'without files dropped'); return; }
    if (m.type === 'clipboard.drop') { await this.drop(m); return; }
    if (m.type === 'clipboard.grab') {
      const files = this.dragged?.() ?? []; if (files.length) this.offers.set(m.requestId, files);
      this.send({ type: 'clipboard.grab.result', requestId: m.requestId, result: files.length ? 'files' : 'none', ...(files.length ? { count: new Set(files.map(f => f.path.split('/')[0])).size } : {}) }); return;
    }
    if (m.type === 'clipboard.grab.end') { this.ends.push(m.result); if (m.result !== 'dropped') this.offers.delete(m.requestId); return; }
    if (m.type === 'clipboard.read') {
      const files = this.copied(); this.say('the app reads what was copied:', files.length, 'files');
      if (!files.length) { this.send({ type: 'clipboard.error', requestId: m.requestId, reason: m.textImageOnly ? 'unsupported_clipboard_format' : 'clipboard_empty' }); return; }
      if (m.textImageOnly) { this.send({ type: 'clipboard.error', requestId: m.requestId, reason: 'unsupported_clipboard_format' }); return; }
      if (files[0].image) { this.push(m.requestId, files[0]); return; }
      this.offers.set(m.requestId, files); this.send({ type: 'clipboard.offer', requestId: m.requestId, format: 'tree', deferred: true }); return;
    }
    if (m.type === 'clipboard.manifest') { this.list(m); return; }
    if (m.type === 'clipboard.pull') { this.serve(m); return; }
    // Given up before its turn came.
    if ((m.type === 'clipboard.cancel' || m.type === 'clipboard.error') && this.asked.some(a => a.requestId === m.requestId)) { this.asked = this.asked.filter(a => a.requestId !== m.requestId); return; }
    if (this.serving && m.requestId === this.serving.id) {
      if (m.type === 'clipboard.chunk.ack') { this.serving.written = m.offset; this.pump(); } else if (m.type === 'clipboard.cancel' || m.type === 'clipboard.error') { this.say('the app gave a file up'); this.serving = null; this.next(); }
      return;
    }
    if (m.type === 'clipboard.item.ack' && m.requestId === this.pushed) { this.send({ type: 'clipboard.commit', requestId: m.requestId }); return; }
    if (m.type === 'clipboard.chunk.ack') return; // (a picture's, or a file's that has ended)
    if (m.type === 'clipboard.applied' || m.type === 'clipboard.complete' || m.type === 'clipboard.watch') return;
    const one = this.waiting.get(m.requestId); if (one) one.take(m); else this.say('clipboard', m.type, m.reason ?? '');
  }
  // One question and its answers up to the last one.
  ask(question, take) {
    const requestId = 'pullh-' + (++this.pulls);
    return new Promise((done, fail) => {
      const end = how => value => { this.waiting.delete(requestId); how(value); };
      this.waiting.set(requestId, { fail, take: m => { if (m.type === 'clipboard.error') return end(fail)(Error(m.reason)); if (m.type === 'clipboard.cancel') return end(fail)(Error('cancelled')); try { take(m, end(done), requestId); } catch (e) { end(fail)(e); } } });
      this.send({ ...question, requestId });
    });
  }
  // A copied picture of a few kilobytes goes at once, without an offer; it is closed when the app has all of it (the relay ends the
  // channel of a side that closes it earlier).
  push(requestId, { bytes, image }) {
    this.pushed = requestId;
    this.send({ type: 'clipboard.begin', requestId, format: 'image', items: [{ kind: 'png', size: bytes.length, ...image }] });
    this.send({ type: 'clipboard.chunk', requestId, index: 0, offset: 0, data: bytes.toString('base64') });
    this.send({ type: 'clipboard.item.end', requestId, index: 0, sha256: createHash('sha256').update(bytes).digest('hex') });
  }
  // The copy's list: every folder before what is in it.
  list({ requestId, offerId }) {
    const files = this.offers.get(offerId); if (!files) { this.send({ type: 'clipboard.error', requestId, reason: 'clipboard_offer_expired' }); return; }
    const entries = [], known = new Set(), mtime = 1798243200000;
    for (const { path, bytes } of files) {
      const parts = path.split('/'); for (let i = 1; i < parts.length; i++) { const folder = parts.slice(0, i).join('/'); if (!known.has(folder)) { known.add(folder); entries.push({ path: folder, kind: 'dir', attrs: 0, mtime }); } }
      entries.push({ path, kind: 'file', size: bytes.length, attrs: 32, mtime });
    }
    this.send({ type: 'clipboard.manifest.begin', requestId, offerId, entries: entries.length, files: files.length, bytes: files.reduce((sum, f) => sum + f.bytes.length, 0), tops: entries.filter(e => !e.path.includes('/')).length, skipped: 0 });
    this.send({ type: 'clipboard.entries', requestId, start: 0, entries });
  }
  // One file after another, in the order they were asked for (the app asks for the next ones while one is on its way).
  serve(pull) { this.asked.push(pull); if (!this.serving) this.next(); }
  next() {
    if (!this.asked.length) return; const { requestId, offerId, index, offset } = this.asked.shift();
    const file = this.offers.get(offerId)?.[index]; if (!file) { this.send({ type: 'clipboard.error', requestId, reason: 'clipboard_offer_expired' }); this.next(); return; }
    this.serving = { id: requestId, index, bytes: file.bytes, at: offset, from: offset, written: offset }; this.pump();
  }
  // As much on its way as from a Host (clipboard_worker.hpp): 4 MiB in 128 pieces to an app that queues its pulls and acknowledges
  // about every 1 MiB, 1 MiB in 32 pieces to any other (a phone): the relay ends the channel of a side that sends more. The end follows
  // the last piece at once: the last ones are never acknowledged.
  pump() {
    const s = this.serving, piece = 45000;
    for (;;) {
      const end = Math.min(s.bytes.length, s.at + piece); if (end === s.at || end - s.written > this.window.bytes || Math.ceil((end - s.written) / piece) > this.window.units) break;
      this.send({ type: 'clipboard.chunk', requestId: s.id, index: s.index, offset: s.at, data: s.bytes.subarray(s.at, end).toString('base64') }); s.at = end;
    }
    if (s.at === s.bytes.length) { this.serving = null; this.send({ type: 'clipboard.item.end', requestId: s.id, index: s.index, sha256: createHash('sha256').update(s.bytes.subarray(s.from)).digest('hex') }); this.next(); }
  }
  async drop({ requestId, x, y }) {
    const row = { x, y, items: [], result: null }, from = performance.now(); this.drops.push(row); this.say('files dropped at', x, y);
    try {
      let begin = null; const entries = [];
      await this.ask({ type: 'clipboard.manifest', offerId: requestId }, (m, done) => {
        if (m.type === 'clipboard.manifest.begin') begin = m; else if (m.type === 'clipboard.entries') entries.push(...m.entries);
        if (begin && entries.length === begin.entries) done();
      });
      this.send({ type: 'clipboard.drop.result', requestId, result: 'taken' }); row.result = 'taken';
      let files = 0; // A pull names a file by its number among the files: folders are not counted.
      for (const entry of entries) {
        if (entry.kind !== 'file') { row.items.push({ path: entry.path, kind: entry.kind }); continue; }
        const index = files++, hash = createHash('sha256'); let size = 0;
        await this.ask({ type: 'clipboard.pull', offerId: requestId, index, offset: 0 }, (m, done, id) => {
          if (m.type === 'clipboard.chunk') { const b = Buffer.from(m.data, 'base64'); if (m.offset !== size) throw Error('a chunk out of order'); hash.update(b); size += b.length; this.send({ type: 'clipboard.chunk.ack', requestId: id, index, offset: size }); }
          else if (m.type === 'clipboard.item.end') done();
        });
        row.items.push({ path: entry.path, listed: entry.size, size, sha256: hash.digest('hex') });
      }
      row.ms = Math.round(performance.now() - from);
    } catch (e) { row.error = e.message; if (!row.result) { row.result = 'failed'; this.send({ type: 'clipboard.drop.result', requestId, result: 'failed', reason: 'clipboard_transfer_failed' }); } }
    this.say('files', JSON.stringify(row));
  }
}
