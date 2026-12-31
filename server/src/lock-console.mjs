import { WebSocketServer } from 'ws';
import { HttpError } from './errors.mjs';
import { tokenHash } from './security.mjs';

// lock-console-v1: a PC has no console of Proxmox's. While its Windows is locked, the Host on it serves the lock
// screen itself, as RFB without a password over a connection of its own (lock_console.hpp in the Host). The Console
// relay (console-relay.mjs) uses it in the place of Proxmox's; who may open it, one at a time, the audit and what
// passes in both directions are the relay's, the same as for a VM.
export const lockConsoleProtocol = 'lock-console-v1';
// The end the Host tells when it closes: fixed words, anything else is a connection that ended.
const ends = new Map(['console_unlocked', 'console_protocol_error', 'console_transport_closed'].map(code => [code, code]).concat([['console_unavailable', 'console_host_unavailable'], ['console_identity_changed', 'console_signed_out']]));
const route = /^\/api\/v1\/hosts\/consoles\/([a-f0-9]{8}(?:-[a-f0-9]{4}){3}-[a-f0-9]{12})$/;

export class LockConsoles {
  constructor(relay, { waitMs = 9000 } = {}) {
    this.r = relay; this.waitMs = waitMs;
    this.waiting = new Map(); // consoleId -> { host, settle }: asked, and the Host's connection has not come yet
    this.wss = new WebSocketServer({ noServer: true, maxPayload: 1024 * 1024, perMessageDeflate: false, maxFragments: 256, closeTimeout: 1000 });
  }
  static end(reason) { return ends.get(reason?.toString()) ?? 'console_transport_closed'; }
  // Told with the power hello, by a Host that can. A Host from before it tells nothing.
  hello(host, value) { host.lockConsole = value.lockConsole === lockConsoleProtocol; }
  supported(host) { return this.r.hostAuthenticated(host) && host.lockConsole === true; }
  // The Host says now that somebody is signed in and Windows is locked.
  locked(host) { return this.r.consolePreparation.fresh(host) && host.capabilities?.service === true && host.capabilities.consoleRecoveryReason === 'windows_session_locked'; }
  // Whether the list offers a PC's Console: it can be opened now, or it is open.
  offered(desktopId) {
    const host = this.r.hosts.get(desktopId);
    return this.supported(host) && (this.locked(host) || this.r.console.blocked(desktopId));
  }
  // The Host a Console is opened on, or why not. While the Host is away for a reason this broker knows (its own update, a
  // restart from the app) or has just come back, the page is told so and asks again by itself (console_busy).
  admit(desktopId) {
    const host = this.r.hosts.get(desktopId), pc = this.r.pcPower, busy = (reason, more) => new HttpError(409, 'console_busy', 'console_busy', { reason, ...more });
    try { this.r.hostUpdate?.guard(desktopId); } catch { throw busy('host_update'); }
    if (pc?.busy(desktopId)) throw busy('power', { action: pc.operations.get(desktopId)?.action });
    if (this.r.hostAuthenticated(host) && host.capabilitiesPending) throw busy('host_starting');
    if (!this.supported(host) || !this.r.consolePreparation.fresh(host)) throw new HttpError(409, 'console_host_unavailable');
    if (this.locked(host)) return host;
    const reason = host.capabilities?.consoleRecoveryReason;
    throw new HttpError(409, reason === 'windows_login_required' ? 'console_signed_out' : reason === 'console_ready' || host.capabilities?.streaming === true ? 'console_not_locked' : 'console_host_unavailable');
  }
  // The lock screen of this PC is open somewhere. It comes from the Host itself, so an update of the Host waits for its
  // end as for a stream's; a VM's Console is Proxmox's and is not in its way.
  // With an account: whether it is open for somebody else.
  shown(desktopId, besides) { for (const value of this.r.console.grants.values()) if (value.kind === 'pc' && value.desktopId === desktopId && !value.closed && value.userId !== besides) return true; return false; }
  // How the Console of a PC ended: somebody shut the PC down or restarts it from the app, or what the Host said.
  ended(desktopId, said) {
    const pc = this.r.pcPower, action = pc?.busy(desktopId) === true ? pc.operations.get(desktopId)?.action : undefined;
    return action === 'shutdown' ? 'console_vm_unavailable' : action === 'reboot' ? 'console_vm_restarting' : LockConsoles.end(said);
  }
  // The same Host connection as when it was opened. Whether Windows is still locked is the Host's own to say while
  // the Console is open: it closes the connection the moment it is not.
  same(host, desktopId) { return this.r.hosts.get(desktopId) === host && this.r.hostAuthenticated(host); }
  open(value, { signal } = {}) {
    return new Promise((resolve, reject) => {
      if (signal?.aborted) { reject(new HttpError(409, 'console_cancelled')); return; }
      const settle = (error, socket) => {
        if (this.waiting.get(value.id) !== entry) { socket?.terminate(); return; }
        this.waiting.delete(value.id); clearTimeout(timer); signal?.removeEventListener('abort', abort);
        if (error) reject(error); else resolve({ socket, password: null });
      };
      const entry = { host: value.host, settle };
      const abort = () => settle(new HttpError(409, 'console_cancelled'));
      const timer = setTimeout(() => settle(new HttpError(409, 'console_host_unavailable')), this.waitMs); timer.unref?.();
      signal?.addEventListener('abort', abort, { once: true });
      this.waiting.set(value.id, entry);
      if (!this.r.send(value.host.ws, { type: 'host.lock-console.open', consoleId: value.id })) settle(new HttpError(409, 'console_host_unavailable'));
    });
  }
  // host.lock-console.refused {consoleId, code}
  refused(host, message) {
    const entry = this.waiting.get(message.consoleId);
    if (entry?.host === host) entry.settle(new HttpError(409, message.code === 'not_locked' ? 'console_not_locked' : message.code === 'needs_sas' ? 'console_needs_sas' : 'console_host_unavailable'));
  }
  upgrade(req, socket, head, url, reject) {
    if (!url.pathname.startsWith('/api/v1/hosts/consoles/')) return false;
    const id = route.exec(url.pathname)?.[1], entry = id && this.waiting.get(id);
    const token = /^Host ([A-Za-z0-9_-]{43})$/.exec(req.headers.authorization ?? '')?.[1], hash = token ? tokenHash(token) : null;
    const identity = hash ? this.r.store.authenticateHost(hash) : null;
    if (!entry || !identity || identity.id !== entry.host.identity.id || hash !== entry.host.tokenHash || !this.r.hostAuthenticated(entry.host)) { reject(401, 'Unauthorized'); return true; }
    this.wss.handleUpgrade(req, socket, head, ws => { ws.on('error', () => {}); entry.settle(null, ws); });
    return true;
  }
  close() { for (const entry of [...this.waiting.values()]) entry.settle(new HttpError(409, 'console_cancelled')); this.wss.close(); }
}
