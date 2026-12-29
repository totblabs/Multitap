// both-devices-v1: the account's other device, which speaks to the server as its app does (client_session_policy.dart, desktop_watch.dart)
// while the app under test is signed in too. It signs in, hears what the server tells it, signs the app out, or leaves.
import { createRequire } from 'node:module';
const { WebSocket } = createRequire(new URL('../../server/package.json', import.meta.url))('ws');

export class OtherDevice {
  // told: what GET /state shows of it. answer: 'signed in', or the code the server refused it with (a question is one).
  constructor(server, origin, login, say) { this.server = server; this.origin = origin; this.login = login; this.say = say; this.told = null; }
  async #call(path, { token, headers, body = {} }) {
    const answer = await fetch(this.server + '/api/v1' + path, { method: 'POST', body: JSON.stringify(body), headers: { 'Content-Type': 'application/json', ...(token ? { Authorization: 'Bearer ' + token } : {}), ...headers } });
    return { status: answer.status, body: await answer.json() };
  }
  async signIn(platform) {
    const { status, body } = await this.#call('/auth/login', { body: this.login, headers: { 'X-Multitap-Client-Platform': platform, 'X-Multitap-Session-Policy': 'windows-pc-v1', 'X-Multitap-Login-Intent': 'confirmable-v1', 'X-Multitap-Both-Devices': 'v1' } });
    const told = this.told = { platform, answer: status === 200 ? 'signed in' : body.error?.code ?? String(status), others: null, ended: null };
    this.say('other device', platform, told.answer); if (status !== 200) return;
    this.token = body.sessionToken;
    const live = new WebSocket(this.server.replace('http', 'ws') + '/api/v1/events', { perMessageDeflate: false, headers: { Origin: this.origin, Authorization: 'Bearer ' + this.token, 'x-totb-live': 'devices' } });
    live.on('error', error => this.say('other device', platform, error.message));
    live.on('message', data => { const message = JSON.parse(String(data)); if (message.type === 'devices') told.others = message.others; });
    live.on('close', (code, reason) => { told.ended = String(reason) || String(code); this.say('other device', platform, 'ended', told.ended); });
  }
  // Its button: everything else the account is signed in on.
  async signOthersOut() { const { status, body } = await this.#call('/auth/logout/others', { token: this.token }); this.told.signedOut = body.ended ?? body.error?.code ?? status; this.say('other device signed out', this.told.signedOut); }
  async leave() { await this.#call('/auth/logout', { token: this.token }); }
}
