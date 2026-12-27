// The desktop's side of the folders that the app shares (drive-v1, docs/drive-redirection.md): it says that each of them is a drive, and
// asks for what the file system of the Host asks for.
import { createRequire } from 'node:module';
const { WebSocket } = createRequire(new URL('../../server/package.json', import.meta.url))('ws');

export class DriveHost {
  constructor(url, token, say) { Object.assign(this, { url, token, say, shares: [], waiting: new Map(), last: 0, closed: false }); this.dial(); }
  dial() {
    if (this.closed) return;
    const ws = this.ws = new WebSocket(this.url, { perMessageDeflate: false, headers: { Authorization: 'Host ' + this.token, 'X-Multitap-Drive-Fs': '2' } });
    ws.on('error', e => this.say('drive error', e.message));
    // The pair ends with either side of it: the next one is asked for, as the Host does.
    ws.on('close', (code, why) => { this.say('drive closed', code, why.toString()); this.shares = []; for (const done of this.waiting.values()) done({ ok: false, error: 'the drive connection ended' }); this.waiting.clear(); this.again = setTimeout(() => this.dial(), 1000); });
    ws.on('message', (d, binary) => {
      if (binary) return; const m = JSON.parse(d.toString());
      if (m.type === 'drive.shares') { this.shares = m.shares; this.send({ type: 'drive.mounted', shares: m.shares.map(({ id }, n) => ({ id, state: 'mapped', letter: 'ZYXWVUTS'[n] })) }); }
      else if (m.type === 'drive.response') { const done = this.waiting.get(m.id); this.waiting.delete(m.id); done?.(m); }
      else this.say('drive', m.type, m.reason ?? '');
    });
  }
  send(m) { if (this.ws.readyState === 1) this.ws.send(JSON.stringify(m)); }
  // One question (stat or list) about a path in the first folder that is shared, and its answer.
  ask(op, path) {
    if (!this.shares.length) return Promise.resolve({ ok: false, error: 'no folder is shared' });
    return new Promise(done => { const id = ++this.last; this.waiting.set(id, done); this.send({ type: 'drive.request', id, op, share: this.shares[0].id, path, ...(op === 'list' ? { cursor: 0 } : {}) }); });
  }
  close() { this.closed = true; clearTimeout(this.again); this.ws.close(); }
}
