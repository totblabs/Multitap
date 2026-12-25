// The desktop's side of files that come from the app (file-drop-v1, docs/remote-session-protocol.md): takes the place, asks for the list,
// then for one file after another as Explorer does, and keeps the length and SHA-256 of what really arrived.
import { createHash } from 'node:crypto';
import { createRequire } from 'node:module';
const { WebSocket } = createRequire(new URL('../../server/package.json', import.meta.url))('ws');
const announced = Object.fromEntries(['Limits:2', 'Formats:2', 'Pull:1', 'Scale:1', 'OnPaste:1', 'PullQueue:1', 'Deferred:1', 'Drop:1'].map(v => v.split(':')).map(([k, v]) => ['X-Multitap-Clipboard-' + k, v]));

export class ClipboardHost {
  constructor(url, token, say, drops) {
    Object.assign(this, { url, token, say, drops, pulls: 0, waiting: new Map(), closed: false }); this.dial();
  }
  dial() {
    if (this.closed) return;
    const ws = this.ws = new WebSocket(this.url, { perMessageDeflate: false, headers: { Authorization: 'Host ' + this.token, ...announced } });
    ws.on('error', e => this.say('clipboard error', e.message));
    // The pair ends with either side of it (the app came back over another connection): the next one is asked for, as the Host does.
    ws.on('close', (code, why) => { this.say('clipboard closed', code, why.toString()); for (const w of this.waiting.values()) w.fail(Error('the clipboard connection ended')); this.waiting.clear(); this.again = setTimeout(() => this.dial(), 1000); });
    ws.on('message', d => { const m = JSON.parse(d.toString()); this.received(m).catch(e => this.say('clipboard', m.type, 'FAILED', e.stack)); });
  }
  close() { this.closed = true; clearTimeout(this.again); this.ws.close(); }
  send(m) { if (this.ws.readyState === 1) this.ws.send(JSON.stringify(m)); }
  async received(m) {
    if (m.type === 'clipboard.ready') { this.say('clipboard ready', m.clipboardDrop ?? 'without files dropped'); return; }
    if (m.type === 'clipboard.drop') { await this.drop(m); return; }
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
  async drop({ requestId, x, y }) {
    const row = { x, y, items: [], result: null }, from = performance.now(); this.drops.push(row); this.say('files dropped at', x, y);
    try {
      let begin = null; const entries = [];
      await this.ask({ type: 'clipboard.manifest', offerId: requestId }, (m, done) => {
        if (m.type === 'clipboard.manifest.begin') begin = m; else if (m.type === 'clipboard.entries') entries.push(...m.entries);
        if (begin && entries.length === begin.entries) done();
      });
      this.send({ type: 'clipboard.drop.result', requestId, result: 'taken' }); row.result = 'taken';
      for (const [index, entry] of entries.entries()) {
        if (entry.kind !== 'file') { row.items.push({ path: entry.path, kind: entry.kind }); continue; }
        const hash = createHash('sha256'); let size = 0;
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
