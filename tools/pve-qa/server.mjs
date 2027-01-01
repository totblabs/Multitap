// The product's whole server from this checkout, with a database of its own, for the jobs (job-<name>.mjs). Everything goes through its HTTP API,
// as the admin console, an app and a Host do it; the only thing read beside it is its own log (the first setup's one-time code).
import { spawn } from 'node:child_process'; import { randomBytes } from 'node:crypto'; import { createWriteStream, mkdirSync, mkdtempSync, rmSync } from 'node:fs'; import { join, resolve } from 'node:path';
import { gateway, hide, out, say, until, work } from './machines.mjs'; import { opening } from '../../server/test/session-carry-peers.mjs';
const server = join(import.meta.dirname, '../../server');
export const secret = bytes => hide(randomBytes(bytes).toString('base64url'));
export class Server {
  constructor({ address = gateway, port = 18480, data = mkdtempSync(resolve(work, 'server-')), name = 'server' } = {}) { Object.assign(this, { address, port, data, name, base: `${address}:${port}`, origin: `http://${address}:${port}`, text: '', cookie: '', csrf: '', token: '' }); mkdirSync(data, { recursive: true }); }
  get env() { return { ...process.env, NODE_ENV: 'production', MULTITAP_DATA_DIR: this.data, MULTITAP_HOST: this.address, MULTITAP_PORT: String(this.port), MULTITAP_PUBLIC_ORIGIN: this.origin, MULTITAP_ALLOW_INSECURE_HTTP: '1' }; }
  async start() {
    const run = (file, ...args) => spawn(process.execPath, [join(server, 'src', file), ...args], { env: this.env, cwd: server, stdio: ['ignore', 'pipe', 'pipe'] });
    const first = run('bootstrap.mjs', 'keep'); let said = ''; first.stdout.on('data', t => { said += t; }); first.stderr.on('data', t => { said += t; }); if (await new Promise(r => first.on('close', r))) throw Error('bootstrap: ' + said);
    this.log ??= createWriteStream(join(process.env.PVE_QA_QUIET ? work : out, this.name + '.log'), { flags: 'a' }); this.child = run('index.mjs'); this.text = ''; for (const s of [this.child.stdout, this.child.stderr]) s.on('data', t => { this.text += t; this.log.write(String(t).replace(/("setupCode":")[^"]+/, '$1(secret)')); });
    this.ended = new Promise(r => this.child.on('exit', code => { this.code = code; r(code); })); this.code = undefined;
    await until('the server answers', async () => { if (this.code !== undefined) throw Error(`it ended with ${this.code}: ${process.env.PVE_QA_QUIET ? /^\w*Error[^\n]*/m.exec(this.text)?.[0] ?? '' : this.text.slice(-1500)}`); return (await fetch(this.origin + '/healthz')).ok; }, { limit: 30_000, every: 100 }); return this;
  }
  async stop(signal = 'SIGTERM') { this.child.kill(signal); return this.ended; }
  remove() { rmSync(this.data, { recursive: true, force: true }); }
  async ask(path, method = 'GET', body, headers = {}) {
    const began = performance.now(), answer = await fetch(this.origin + path, { method, headers: { ...(body !== undefined ? { 'Content-Type': 'application/json' } : {}), ...headers }, body: body === undefined ? undefined : JSON.stringify(body) });
    const text = await answer.text(); let value; try { value = JSON.parse(text); } catch { value = text; }
    for (const set of answer.headers.getSetCookie()) this.cookie = set.split(';')[0];
    return { status: answer.status, body: value, ms: Math.round(performance.now() - began) };
  }
  // The administrator's browser. Refusals are answers too: `ok` asks for a good one and throws otherwise.
  admin(path, method = 'GET', body) { return this.ask('/api/v1/admin' + path, method, body, { Origin: this.origin, Cookie: this.cookie, 'X-CSRF-Token': this.csrf }); }
  // An app, signed in with the same account.
  app(path, method = 'GET', body) { return this.ask('/api/v1' + path, method, body, { Authorization: 'Bearer ' + this.token }); }
  async ok(answer, what = '') { const r = await answer; if (r.status < 200 || r.status > 299) throw Error(`${what || 'refused'}: ${r.status} ${JSON.stringify(r.body).slice(0, 600)}`); return r.body; }
  async signIn() { const r = await this.ok(this.admin('/login', 'POST', { username: this.username, password: this.password }), 'admin sign-in'); this.csrf = r.csrfToken; return r; }
  async signInApp() { const r = await this.ok(this.ask('/api/v1/auth/login', 'POST', { username: this.username, password: this.password }), 'app sign-in'); this.token = hide(r.sessionToken); return r; }
  // The first administrator, with the code the server wrote into its log.
  async firstAdministrator() {
    this.username = 'qa-admin'; this.password = 'admin'; const code = hide(/"setupCode":"([^"]+)"/.exec(this.text)?.[1]); this.username = 'admin'; await this.signIn(); this.password = secret(18); this.username = 'qa-admin';
    await this.ok(this.admin('/setup', 'POST', { username: this.username, password: this.password, passwordConfirmation: this.password, setupCode: code }), 'first setup'); await this.signIn(); return this.signInApp();
  }
  // A Host that asks to be let in from a machine with this UUID, as a new one does: it goes on asking until the administrator decides.
  async hostAsks({ machineUuid, hostname = 'QA-HOST', version = '1.1.124' }) {
    const requestKey = secret(32), header = { 'X-Multitap-Host-Request-Code': 'v1' }, ask = this.ask.bind(this); let on = true;
    const made = await this.ok(ask('/api/v1/hosts/requests', 'POST', { requestKey, hostname, machineUuid, version }, header), 'host request'), host = { id: made.requestId, machineUuid, hostname, server: this, answer: made };
    host.polling = (async () => { while (on) { const r = await ask('/api/v1/hosts/requests/status', 'POST', { requestId: host.id, requestKey }, header).catch(e => ({ status: 0, body: e.message })); host.answer = r.body; if (r.body?.credentials) { host.credentials = r.body.credentials; hide(host.credentials.hostToken); } if (r.body?.status && r.body.status !== 'pending') return; await new Promise(r => setTimeout(r, 1000)); } })();
    // stay: it dials again whenever its channel ends, as a Host does; go: its Windows is off.
    host.stay = async () => { if (host.home) return host.connected(); host.home = true; host.dialled = 0; void (async () => { while (host.home) { try { const channel = await host.connect(); host.dialled++; await channel.ended; } catch (e) { host.refused = e.status ?? e.message; } await new Promise(r => setTimeout(r, 500)); } })(); return host.connected(); };
    host.connected = () => until(hostname + ' is connected', () => host.channel?.readyState === 1, { limit: 20_000, every: 50 }); host.go = async () => { host.home = false; const channel = host.channel; channel?.close(); await channel?.ended; };
    host.stop = () => { on = false; host.home = false; host.channel?.close(); }; host.settled = limit => until('the Host heard the decision', () => host.answer?.status !== 'pending' && host.answer, { limit: limit ?? 15_000, every: 200 });
    // Its channel, with what a Host of today says of itself.
    host.connect = async () => { host.channel = await this.dial(host.credentials.hostToken); return host.channel; }; return host;
  }
  async dial(hostToken) { const f = { base: this.base, hostToken, peers: [] }; opening(f); return f.host(); }
  async request(host) { return (await this.ok(this.admin('/hosts/requests'), 'requests')).requests.find(r => r.requestId === host.id); }
}
export function check(what, good, seen) { say(good ? 'PASS' : 'FAIL', what, seen === undefined ? '' : seen); if (!good) check.failed = (check.failed ?? 0) + 1; return good; }
