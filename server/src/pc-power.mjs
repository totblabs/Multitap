import { randomUUID } from 'node:crypto';
import dgram from 'node:dgram';
import { networkInterfaces } from 'node:os';
import { readFileSync } from 'node:fs';
import { HttpError } from './errors.mjs';
import { hostResourcesFreshMs } from './host-resources.mjs';
import { lockStreamHello } from './lock-stream.mjs';

// Power for approved physical PCs (pc-power-v1).
// 종료 and 다시 시작 go to the PC's Host over its authenticated
// channel, which asks Windows for an ordinary (never forced) shutdown. 켜기
// is a Wake-on-LAN magic packet this broker broadcasts on its own networks,
// so it reaches only a PC in the broker's broadcast domain, and that a
// connected Host on the PC's own network sends too (wake-relay-v1, below):
// the only way for a broker that is not on that network. No 정지: a PC has
// no hypervisor to cut its power, and a forced Windows shutdown closes apps
// without asking: that one is only for a locked PC, after a second question
// (pc-power-force-v1, below). Authorization is the VM rule: the account's assignment.
export const pcPowerProtocol = 'pc-power-v1';
const hostActions = ['shutdown', 'reboot'];
// The Host's fixed refusal codes (apps/windows_host/src/host_power.hpp).
export const pcPowerRefusals = new Set(['invalid_request', 'shutdown_in_progress', 'privilege_unavailable', 'other_users_signed_in', 'machine_locked', 'shutdown_failed']);
const uuid = /^[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}$/;

// wake-relay-v1 (apps/windows_host/src/host_power.hpp). A Host's power hello names, beside its wake list, the
// networks it can send on and those of its own wake adapters, each as a key every Host computes alike from the
// IPv4 network and its gateway (32 hex digits; this broker only compares them). A PC's own keys are kept with its
// wake addresses. To wake it, every connected Host that named one of them (three at most) is asked to send the
// packet (host.wake.request {requestId, macs, networks}) and answers how many its network took
// (host.wake.result {requestId, sent, code}). A Host is asked only after it named its networks, so a released
// Host never sees the request.
export const wakeRelayProtocol = 'wake-relay-v1';
// How many Hosts one wake asks.
const wakeRelayAsked = 3;
const relayKey = /^[0-9a-f]{32}$/;
const relayKeys = value => Array.isArray(value) && value.length <= 8 && value.every(key => typeof key === 'string' && relayKey.test(key)) && new Set(value).size === value.length ? value : null;
// { networks, own } of a hello's relay field, or null when it is not exactly that.
export function wakeRelay(value) {
  if (!value || typeof value !== 'object' || Array.isArray(value) || Object.keys(value).some(key => !['protocol', 'networks', 'own'].includes(key)) || value.protocol !== wakeRelayProtocol) return null;
  const networks = relayKeys(value.networks), own = relayKeys(value.own);
  if (!networks || !own || own.some(key => !networks.includes(key))) return null;
  return { networks, own };
}
// The Host's fixed codes for a send that took no packet.
export const wakeRelayCodes = new Set(['invalid_request', 'networks_unavailable', 'no_network', 'send_failed']);

// host-awake-v1 (apps/windows_host/src/host_power.hpp): "절전하지 않기". A PC that sleeps by itself cannot be
// reached, and one that cannot be woken over its network (Wi-Fi only, or no sender on it) stays away until
// somebody goes to it. A Host that can ask Windows not to sleep says so in its power hello
// (awake: {protocol, enabled}); a client that may use the PC turns it on or off while the PC is on
// (PUT .../power/awake {enabled} -> host.awake.set {requestId, enabled}), and the Host answers what holds now
// (host.awake.result {requestId, enabled, code}). The choice is the Host's: it keeps it on its own disk and
// holds it without this broker. Off until somebody turns it on. Only for an approved PC: a VM that went to
// sleep is started through Proxmox.
export const hostAwakeProtocol = 'host-awake-v1';
// The Host's fixed codes for a choice it could not make.
export const hostAwakeCodes = new Set(['invalid_request', 'request_failed', 'save_failed']);
// true or false of a hello's awake field, or null when it is not exactly that.
export function hostAwake(value) {
  if (!value || typeof value !== 'object' || Array.isArray(value) || Object.keys(value).some(key => !['protocol', 'enabled'].includes(key)) || value.protocol !== hostAwakeProtocol || typeof value.enabled !== 'boolean') return null;
  return value.enabled;
}

// pc-power-force-v1 (apps/windows_host/src/host_power.hpp): 종료 and 다시 시작 of a locked PC. Windows takes no
// ordinary request while its screen is locked, and nobody can unlock a local PC from afar: it could be neither used
// nor restarted. A Host that can close the locked session's programs says so in its power hello (force: the
// protocol's name). After a request that ended as machine_locked the client asks once more, saying that unsaved work
// is lost, and sends the same action with force: true. It is taken only from the account whose request was refused
// so, within forceMs of that answer, and once for each refusal; anything else is force_not_offered. The Host
// itself asks Windows the ordinary way first and forces only a Windows that says again that it is locked.
export const pcPowerForceProtocol = 'pc-power-force-v1';
const iso = value => new Date(value).toISOString();

// A Host's wake report: at most 8 wired adapters, each a unicast MAC and
// Windows' read-only wake settings (true, false or null for unknown).
export function wakeAdapters(value) {
  if (!Array.isArray(value) || value.length > 8) return null;
  const seen = new Set(), adapters = [];
  for (const entry of value) {
    if (!entry || typeof entry !== 'object' || Array.isArray(entry) || Object.keys(entry).some(key => !['mac', 'wakeEnabled', 'magicPacket'].includes(key))) return null;
    const mac = typeof entry.mac === 'string' && /^[0-9A-Fa-f]{2}(?:[:-][0-9A-Fa-f]{2}){5}$/.test(entry.mac) ? entry.mac.toUpperCase().replaceAll('-', ':') : null;
    const flag = key => entry[key] === undefined || entry[key] === null ? null : typeof entry[key] === 'boolean' ? entry[key] : undefined;
    const wakeEnabled = flag('wakeEnabled'), magicPacket = flag('magicPacket');
    // Group (multicast) and all-zero addresses never name one adapter.
    if (!mac || (parseInt(mac.slice(0, 2), 16) & 1) || mac === '00:00:00:00:00:00' || wakeEnabled === undefined || magicPacket === undefined) return null;
    if (!seen.has(mac)) { seen.add(mac); adapters.push({ mac, wakeEnabled, magicPacket }); }
  }
  return adapters;
}

export function magicPacket(mac) {
  const address = Buffer.from(mac.replaceAll(':', ''), 'hex');
  return Buffer.concat([Buffer.alloc(6, 0xff), ...Array.from({ length: 16 }, () => address)]);
}

// The broadcast address of each IPv4 network this machine is directly on, from the kernel's routing table
// (/proc/net/route: a route without a gateway; addresses in the kernel's little-endian hex). Host routes and the
// default route say nothing about a network.
export function routeBroadcasts(text) {
  const out = [];
  for (const line of String(text).split('\n').slice(1)) {
    const [, destination, gateway, flags, , , , mask] = line.trim().split(/\s+/);
    if (!/^[0-9A-Fa-f]{8}$/.test(destination ?? '') || !/^[0-9A-Fa-f]{8}$/.test(gateway ?? '') || !/^[0-9A-Fa-f]{1,8}$/.test(flags ?? '') || !/^[0-9A-Fa-f]{8}$/.test(mask ?? '')) continue;
    const up = (parseInt(flags, 16) & 1) === 1, net = parseInt(destination, 16) >>> 0, bits = parseInt(mask, 16) >>> 0;
    if (!up || parseInt(gateway, 16) !== 0 || bits === 0 || bits === 0xffffffff) continue;
    const broadcast = (net | ~bits) >>> 0;
    out.push([broadcast & 255, broadcast >>> 8 & 255, broadcast >>> 16 & 255, broadcast >>> 24].join('.'));
  }
  return out;
}

// The limited broadcast plus each of this broker's own IPv4 networks'
// broadcast address. Never an address a Host or client supplied. The broker's
// systemd sandbox has no netlink sockets, so os.networkInterfaces() throws
// there (EAFNOSUPPORT): the networks are then read from the routing table, and
// failing that the limited broadcast alone leaves through the default route's network.
export function broadcastTargets(interfaces, read = networkInterfaces, routes = () => readFileSync('/proc/net/route', 'utf8')) {
  const targets = new Set(['255.255.255.255']);
  if (interfaces === undefined) {
    try { interfaces = read(); }
    catch {
      try { for (const target of routeBroadcasts(routes())) targets.add(target); } catch { /* the limited broadcast alone */ }
      return [...targets];
    }
  }
  for (const list of Object.values(interfaces ?? {})) for (const entry of list ?? []) {
    if ((entry.family !== 'IPv4' && entry.family !== 4) || entry.internal || entry.netmask === '255.255.255.255') continue;
    const address = entry.address.split('.').map(Number), mask = entry.netmask.split('.').map(Number);
    if (address.length !== 4 || mask.length !== 4 || [...address, ...mask].some(part => !Number.isInteger(part) || part < 0 || part > 255)) continue;
    targets.add(address.map((part, index) => part | (~mask[index] & 255)).join('.'));
  }
  return [...targets];
}

// Whether this broker can reach a local PC's network at all, before anything
// is sent. A Docker install runs the broker on a bridge network: its
// broadcasts stay on that bridge, are handed to the kernel without an error
// and never reach the LAN. So a Docker broker sends only when the server
// address the install recorded (MULTITAP_SERVER_ADDRESS) is one of its own
// addresses, which means it runs on the host's network. Otherwise the wake
// ends at once as NO_LAN_SENDER instead of reporting packets as sent.
// Returns null when sending may go ahead.
export function dockerWakeBlock(deploymentKind, serverAddress, read = networkInterfaces) {
  if (deploymentKind !== 'docker') return null;
  if (typeof serverAddress !== 'string' || !serverAddress) return 'NO_LAN_SENDER';
  let interfaces;
  try { interfaces = read(); } catch { return 'NO_LAN_SENDER'; }
  for (const list of Object.values(interfaces ?? {})) for (const entry of list ?? []) {
    if (!entry.internal && typeof entry.address === 'string' && entry.address.toLowerCase() === serverAddress.toLowerCase()) return null;
  }
  return 'NO_LAN_SENDER';
}

// Why no wake packet left: the system's error code (EPERM, ENETUNREACH...),
// a fixed token only, never a message or an address.
export function wakeFailureReason(error) {
  const reason = error?.reason ?? error?.code;
  return typeof reason === 'string' && /^[A-Z][A-Z0-9_]{1,31}$/.test(reason) ? reason : 'unknown';
}
const wakeFailure = error => Object.assign(new Error('wake_send_failed'), { reason: wakeFailureReason(error) });

// UDP port 9 (discard), three rounds. Resolves with the packets handed to the
// network; throws wake_send_failed with the first failure's reason when not
// one could be sent.
export async function sendWakePackets(macs, { targets = broadcastTargets(), port = 9, rounds = 3, createSocket = () => dgram.createSocket('udp4') } = {}) {
  const socket = createSocket();
  try {
    try {
      await new Promise((resolve, reject) => { socket.once('error', reject); socket.bind(0, () => { socket.off('error', reject); resolve(); }); });
      socket.setBroadcast(true);
    } catch (error) { throw wakeFailure(error); }
    let sent = 0, first = null;
    for (let round = 0; round < rounds; round++) for (const mac of macs) for (const target of targets) {
      try { await new Promise((resolve, reject) => socket.send(magicPacket(mac), port, target, error => error ? reject(error) : resolve())); sent++; }
      catch (error) { first ??= error; /* Another network may still reach the PC. */ }
    }
    if (!sent) throw wakeFailure(first);
    return sent;
  } finally { socket.close(); }
}

// Operation status in the VM power task vocabulary, so a client follows a PC
// action like a Proxmox task: submitted (sent to the Host / packets going
// out), running (packets sent, waiting for the Host, or a 종료 or 다시 시작
// Windows took, waiting for the PC to end), stopped with exitStatus 'OK' or a
// fixed code, unknown (no answer), superseded (another request took its place).
const active = operation => !!operation && ['submitted', 'running'].includes(operation.status);

// Windows may take a 종료 or 다시 시작 and never carry it out: a program with an
// unsaved document holds it until somebody answers in front of the PC, and a
// Windows that stands still does nothing at all. So one it took is followed
// until the PC has ended: its Host's service is stopped then, and says so. A
// channel that only drops proves nothing; the Host that dials again tells since
// when its Windows runs. A PC still on after endMs ends the task as
// windows_still_on. Nothing is asked twice, and nothing is forced but what a person agreed to (pc-power-force-v1).
// endMs: a PC that ends goes within seconds. The screen on which Windows names
// the programs that hold it waits a minute for an answer before Windows gives
// up, and after a late answer its services need seconds again to stop.
const stillOn = 'windows_still_on';
const followed = operation => operation?.status === 'running' && operation.action !== 'start';
// Since when the Windows of this report runs (host-resources-v2), on this server's clock; null when it does not tell.
const startedAt = report => report?.uptimeSeconds === undefined ? null : report.at - report.uptimeSeconds * 1000;

export class PcPower {
  constructor(relay, { now = Date.now, tickMs = 1000, replyMs = 15000, endMs = 75000, wakeMs = 240000, rebootMs = 300000, relayMs = 5000, awakeMs = 5000, forceMs = 300000, sendWake = sendWakePackets, wakeBlocked = () => null, onChange = () => {} } = {}) {
    Object.assign(this, { relay, now, replyMs, endMs, wakeMs, rebootMs, relayMs, awakeMs, forceMs, sendWake, wakeBlocked, onChange });
    // desktopId -> its last request. In memory only: a restart of this server claims nothing of one from before it.
    this.operations = new Map();
    // host-awake-v1: the one choice a PC's Host is being asked for, by desktop.
    this.awakeWaits = new Map();
    // desktopId -> the question whose wait ended without an answer, for an answer that comes after all.
    this.awakeLate = new Map();
    this.timer = setInterval(() => this.tick(), tickMs); this.timer.unref();
  }
  close() { clearInterval(this.timer); for (const wait of [...this.awakeWaits.values()]) wait.settle(null); }
  get store() { return this.relay.store; }
  changed() { try { this.onChange(); } catch { /* A watcher cannot fail power bookkeeping. */ } }
  audit(event, actor, detail) { try { this.store.audit(event, actor, detail); } catch { /* Audit I/O cannot fail a power state change. */ } }
  busy(desktopId) { return active(this.operations.get(desktopId)); }
  // A request that is being asked. One Windows took is no reason to end a stream whose line drops or to refuse a
  // display change: the PC may stay on.
  asking(desktopId) { const operation = this.operations.get(desktopId); return active(operation) && !followed(operation); }
  working() { for (const operation of this.operations.values()) if (active(operation)) return true; return false; }
  // Whether this broker's own record says the PC is off or restarting since
  // `since` (hostMissingAfterUpdate): an action under way, a 종료 its Host
  // accepted (or whose answer the closing channel cut off), or a 다시 시작
  // still within rebootMs. One that Windows had not carried out in time may
  // still end the PC. A wake that timed out says nothing.
  explainsAbsence(desktopId, since) {
    const operation = this.operations.get(desktopId);
    if (!operation) return false;
    if (active(operation)) return true;
    if (operation.action === 'start' || operation.checkedAt === null || operation.checkedAt < since) return false;
    const accepted = operation.exitStatus === 'OK' || operation.exitStatus === stillOn || (operation.status === 'unknown' && operation.exitStatus === 'host_disconnected');
    return accepted && (operation.action === 'shutdown' || this.now() - operation.checkedAt < this.rebootMs);
  }
  // For the administrator console: which request this PC's Windows took and did not carry out, 'shutdown' or 'reboot',
  // as long as that is how the PC still stands: on, not started and not used since (the app's own rule, power_failure.dart).
  stillOn(desktopId) {
    const operation = this.operations.get(desktopId);
    if (operation?.exitStatus !== stillOn || !this.relay.hostConnected(desktopId) || startedAt(this.relay.hostResources(desktopId)) > operation.checkedAt) return null;
    const used = this.store.db.prepare('SELECT max(last_used_at) AS at FROM assignments WHERE desktop_id=?').get(desktopId).at;
    return used > operation.checkedAt ? null : operation.action;
  }
  // The last reported adapters of this PC (server and administrator data).
  adapters(desktopId) {
    try { const row = this.store.db.prepare('SELECT adapters FROM pc_wake WHERE desktop_id=?').get(desktopId); return row ? wakeAdapters(JSON.parse(row.adapters)) ?? [] : []; }
    catch { return []; }
  }
  // The network keys this PC's wake adapters last named; none from a Host before wake-relay-v1.
  networks(desktopId) {
    try { const row = this.store.db.prepare('SELECT networks FROM pc_wake WHERE desktop_id=?').get(desktopId); return row?.networks ? relayKeys(JSON.parse(row.networks)) ?? [] : []; }
    catch { return []; }
  }
  // Whether this PC named a network of its own: 'known'; 'none' (its Host tells networks, and its wake adapters
  // were on none so far: no cable, or no gateway); 'untold' (a Host before wake-relay-v1).
  network(desktopId) {
    if (this.networks(desktopId).length) return 'known';
    try { return this.store.db.prepare('SELECT networks FROM pc_wake WHERE desktop_id=?').get(desktopId)?.networks ? 'none' : 'untold'; }
    catch { return 'untold'; }
  }
  // The connected Hosts on one of this PC's networks, with the keys they share (never the PC's own Host).
  relays(desktopId) {
    const own = this.networks(desktopId), out = [];
    if (!own.length) return out;
    for (const [id, host] of this.relay.hosts) {
      if (id === desktopId || !host.wakeRelay || !this.relay.hostConnected(id)) continue;
      const shared = own.filter(key => host.wakeRelay.has(key));
      if (shared.length) out.push({ id, host, networks: shared });
    }
    return out;
  }
  // A Host whose own PC is being shut down now wakes nobody once it has gone: two PCs that could only wake each other were
  // both shut down within two seconds, and then nothing could start either of them.
  leaving(desktopId) { const operation = this.operations.get(desktopId); return operation?.action === 'shutdown' && active(operation); }
  blocked() { try { return this.wakeBlocked(); } catch { return 'unknown'; } }
  // How a wake packet would leave now, for the administrator console: whether this broker sends on its own
  // networks, how many connected Hosts on the PC's network would be asked to, and whether the PC named its network.
  wakeRoute(desktopId) { return { server: !this.blocked(), relays: Math.min(wakeRelayAsked, this.relays(desktopId).length), network: this.network(desktopId) }; }
  message(host, value) {
    try {
      if (this.relay.hosts.get(host.identity.desktop_id) !== host) return;
      if (value.type === 'host.power.hello') this.hello(host, value);
      else if (value.type === 'host.power.result') this.result(host, value);
      else if (value.type === 'host.wake.result') this.wakeResult(host, value);
      else if (value.type === 'host.awake.result') this.awakeResult(host, value);
    } catch { /* Optional power reporting cannot break the control channel. */ }
  }
  hello(host, value) {
    if (value.protocol !== pcPowerProtocol || !Array.isArray(value.actions) || value.actions.length > 2 || value.actions.some(action => !hostActions.includes(action))) return;
    // No list: the Host could not read its adapters; the last report stays.
    const adapters = value.wake === undefined ? undefined : wakeAdapters(value.wake);
    if (adapters === null) return;
    // wake-relay-v1. No field: a Host before it (a Host that cannot read its networks now names none).
    const relay = value.relay === undefined ? undefined : wakeRelay(value.relay);
    if (relay === null) return;
    // host-awake-v1. No field: a Host that cannot keep its machine awake (one from before it).
    const awake = value.awake === undefined ? undefined : hostAwake(value.awake);
    if (awake === null) return;
    host.awake = awake ?? null;
    host.powerForce = value.force === pcPowerForceProtocol;
    lockStreamHello(host, value);
    host.pcPower = new Set(value.actions);
    host.wakeRelay = relay ? new Set(relay.networks) : null;
    const id = host.identity.desktop_id;
    // Only an approved PC keeps wake data; a VM is started through Proxmox.
    if (adapters && this.store.db.prepare("SELECT 1 FROM desktops WHERE id=? AND kind='pc'").get(id)) {
      this.store.db.prepare('INSERT INTO pc_wake(desktop_id,host_id,adapters,reported_at) VALUES(?,?,?,?) ON CONFLICT(desktop_id) DO UPDATE SET host_id=excluded.host_id,adapters=excluded.adapters,reported_at=excluded.reported_at')
        .run(id, host.identity.id, JSON.stringify(adapters), this.now());
    }
    // The PC's own networks stay as last named while a hello names none: what a Host reads in the moment its
    // adapter is down (going to sleep, a cable out) must not make the PC one that cannot be started. Until a
    // first network is named, '[]' marks that this Host tells them. The mark is written also when this hello
    // carries no adapter list (they could not be read now): a row left by an older Host would otherwise go on
    // reading as "its Host is from before wake-relay-v1". Only a PC has a row; for a VM this changes nothing.
    if (relay) this.store.db.prepare(relay.own.length ? 'UPDATE pc_wake SET networks=? WHERE desktop_id=?' : "UPDATE pc_wake SET networks=? WHERE desktop_id=? AND networks=''").run(JSON.stringify(relay.own), id);
    // The Host tells its networks again when they change, only to a broker that said it reads them.
    if (relay) this.relay.send(host.ws, { type: 'host.wake.ready', protocol: wakeRelayProtocol });
    this.changed();
  }
  // 절전하지 않기 as the administrator console shows it: true or false while the PC is on and its Host can hold
  // it, null otherwise (off, or a Host from before host-awake-v1).
  awakeOf(desktopId) {
    const host = this.relay.hosts.get(desktopId);
    return this.relay.hostConnected(desktopId) && typeof host?.awake === 'boolean' ? host.awake : null;
  }
  // The Host's answer to a changed choice: what holds now, whatever was asked. What the PC's current channel says
  // it holds is what the list shows, also in an answer that comes after its wait ended (a held service loop, a
  // path pause): the request was then told as not answered, and the change the PC made after all is recorded for
  // the one who asked.
  awakeResult(host, value) {
    if (typeof value.requestId !== 'string' || typeof value.enabled !== 'boolean' || typeof value.code !== 'string') return;
    const id = host.identity.desktop_id;
    if (this.relay.hosts.get(id) !== host || typeof host.awake !== 'boolean') return;
    if (host.awake !== value.enabled) { host.awake = value.enabled; this.changed(); }
    const wait = this.awakeWaits.get(id), late = this.awakeLate.get(id);
    if (wait && wait.host === host && wait.requestId === value.requestId) wait.settle({ enabled: value.enabled, code: value.code });
    else if (late && late.host === host && late.requestId === value.requestId) {
      this.awakeLate.delete(id);
      if (late.actor !== null && value.code === '' && value.enabled === late.enabled) this.audit(late.enabled ? 'pc_awake_on' : 'pc_awake_off', late.actor, id);
    }
  }
  // The question itself, to a connected Host: its answer { enabled, code }, or null when none came within awakeMs
  // or the Host went away.
  askAwake(id, enabled, actor = null) {
    const host = this.relay.hosts.get(id), requestId = randomUUID();
    this.awakeLate.delete(id);
    return new Promise(resolve => {
      const wait = { host, requestId, settle: value => { if (this.awakeWaits.get(id) !== wait) return; clearTimeout(timer); this.awakeWaits.delete(id); resolve(value); } };
      // Only a question that reached a Host which then said nothing can be answered late.
      const timer = setTimeout(() => { this.awakeLate.set(id, { host, requestId, enabled, actor }); wait.settle(null); }, this.awakeMs); timer.unref?.();
      this.awakeWaits.set(id, wait);
      if (!host || !this.relay.send(host.ws, { type: 'host.awake.set', requestId, enabled })) wait.settle(null);
    });
  }
  // 절전하지 않기 on or off, for a PC that is on. Answers like a status read; a choice the Host could not make
  // is a refusal with a fixed code, and the list keeps saying what the Host holds.
  async setAwake(authorize, actor, enabled) {
    if (typeof enabled !== 'boolean') throw new HttpError(400, 'invalid_request');
    const desktop = authorize(), id = desktop.id;
    if (desktop.kind !== 'pc') throw new HttpError(400, 'invalid_power_action');
    if (!this.relay.hostConnected(id) || typeof this.relay.hosts.get(id)?.awake !== 'boolean') throw new HttpError(409, 'pc_awake_unavailable');
    if (this.awakeWaits.has(id)) throw new HttpError(409, 'power_in_progress');
    const answer = await this.askAwake(id, enabled, actor);
    const word = enabled ? 'on' : 'off';
    if (!answer) { this.audit('pc_awake_failed', actor, `${id}:${word}:no_answer`); throw new HttpError(504, 'pc_awake_no_answer'); }
    if (answer.code !== '' || answer.enabled !== enabled) {
      this.audit('pc_awake_failed', actor, `${id}:${word}:${hostAwakeCodes.has(answer.code) ? answer.code : 'unknown'}`);
      this.changed();
      throw new HttpError(409, 'pc_awake_refused');
    }
    this.audit(enabled ? 'pc_awake_on' : 'pc_awake_off', actor, id);
    this.changed();
    return this.view(id, actor);
  }
  // A relay Host's answer to this wake: the first one whose network took packets is what "sent" means.
  wakeResult(host, value) {
    if (typeof value.requestId !== 'string' || !Number.isInteger(value.sent) || value.sent < 0 || value.sent > 100000) return;
    const from = host.identity.desktop_id;
    for (const operation of this.operations.values()) {
      if (operation.id !== value.requestId || operation.action !== 'start' || !operation.asked?.has(from)) continue;
      operation.asked.delete(from);
      if (!active(operation)) return;
      if (value.sent > 0) {
        if (!operation.sent) { operation.sent = true; this.audit('pc_wake_sent', operation.actor, `${operation.desktopId}:host:${from}`); }
        if (operation.status === 'submitted') { operation.status = 'running'; operation.checkedAt = this.now(); this.changed(); }
      } else if (operation.relayOnly && operation.status === 'submitted' && !operation.asked.size) this.wakeUnsent(operation, wakeRelayCodes.has(value.code) ? `RELAY_${value.code.toUpperCase()}` : 'RELAY_FAILED');
      return;
    }
  }
  // No packet left for this wake, by any way.
  wakeUnsent(operation, reason) {
    this.finish(operation, 'stopped', 'wake_send_failed');
    this.audit('pc_wake_failed', operation.actor, `${operation.desktopId}:${wakeFailureReason({ reason })}`);
  }
  result(host, value) {
    const operation = this.operations.get(host.identity.desktop_id);
    if (!operation || operation.id !== value.requestId || operation.status !== 'submitted' || operation.action === 'start') return;
    if (value.state === 'accepted' && (value.code ?? '') === '') {
      operation.status = 'running'; operation.channel = host; operation.acceptedAt = operation.checkedAt = this.now();
      // Windows has this one now, not the one it was pressed over.
      if (followed(operation.beside)) { operation.beside.status = 'superseded'; operation.beside.checkedAt = this.now(); }
      this.changed();
      this.audit('pc_power_accepted', operation.actor, `${operation.desktopId}:${operation.action}${operation.force ? ':force' : ''}`);
    } else if (value.state === 'refused' && pcPowerRefusals.has(value.code)) {
      this.finish(operation, 'stopped', value.code);
      this.audit('pc_power_refused', operation.actor, `${operation.desktopId}:${operation.action}:${value.code}`);
    }
  }
  // Host channel events from the relay: a Host that comes back ends a wake, one whose service is stopped ends a
  // 종료 or 다시 시작.
  hostEvent(desktopId, kind, detail) {
    // A Host that went away answers no choice.
    if (kind === 'disconnected') this.awakeWaits.get(desktopId)?.settle(null);
    // A new channel or none: the Host object a late answer could come from is gone.
    if (kind === 'disconnected' || kind === 'connected') this.awakeLate.delete(desktopId);
    const operation = this.operations.get(desktopId);
    if (!operation) return;
    if (kind === 'connected' && operation.action === 'start' && active(operation)) {
      this.finish(operation, 'stopped', 'OK');
      this.audit('pc_wake_online', operation.actor, desktopId);
    } else if (kind === 'disconnected' && operation.action !== 'start') {
      // Windows may have accepted and closed the channel before the answer left.
      if (operation.status === 'submitted') this.finish(operation, 'unknown', 'host_disconnected');
      // Windows is ending, also one that needed longer than endMs (it installs its updates first). The installer of a
      // Host update stops the service too.
      const taken = this.operations.get(desktopId);
      if ((followed(taken) || taken.exitStatus === stillOn) && detail?.detail === 'host_service_stopping' && this.relay.hostUpdate?.ending(desktopId, detail.detail) !== true) this.finish(taken, 'stopped', 'OK');
    }
  }
  finish(operation, status, exitStatus) {
    operation.status = status; operation.exitStatus = exitStatus; operation.checkedAt = this.now(); operation.channel = null;
    // Windows did not take this one: the one it was pressed over goes on, and this one stays beside it for the app
    // that asks how it ended.
    const under = operation.beside;
    if (followed(under)) { operation.beside = null; under.beside = operation; this.operations.set(operation.desktopId, under); }
    this.changed();
  }
  // A request Windows took, until its PC has ended or endMs is over.
  follow(operation, now) {
    const id = operation.desktopId, host = this.relay.hostConnected(id) ? this.relay.hosts.get(id) : null, report = this.relay.hostResources(id), started = startedAt(report);
    if (host && host !== operation.channel && started !== null) {
      if (started > operation.acceptedAt) { this.finish(operation, 'stopped', 'OK'); return; }
      operation.channel = host; // the same Windows on a new line
    }
    const over = now - operation.acceptedAt - this.endMs;
    if (over <= 0) return;
    if (host && host === operation.channel) {
      this.finish(operation, 'stopped', stillOn);
      this.audit('pc_power_timeout', operation.actor, `${id}:${operation.action}`);
    }
    // Gone, or back from a Host that does not tell (one before host-resources-v2). One that is just back tells it
    // with its first heartbeat.
    else if (!host || report || over > hostResourcesFreshMs) this.finish(operation, 'stopped', 'OK');
  }
  tick() {
    const now = this.now();
    for (const operation of this.operations.values()) {
      if (followed(operation)) this.follow(operation, now);
      else if (operation.action !== 'start' && operation.status === 'submitted' && now - operation.submittedAt > this.replyMs) this.finish(operation, 'unknown', 'host_no_response');
      // Only relay Hosts were asked and none answered that a packet left.
      else if (operation.action === 'start' && operation.relayOnly && operation.status === 'submitted' && now - operation.submittedAt > this.relayMs) this.wakeUnsent(operation, 'RELAY_NO_ANSWER');
      else if (operation.action === 'start' && active(operation) && now - operation.submittedAt > this.wakeMs) {
        this.finish(operation, 'stopped', 'wake_timeout');
        this.audit('pc_wake_timeout', operation.actor, operation.desktopId);
      }
    }
  }
  // Whether the account whose request this was may send it again with force now.
  forceOffered(operation, actor) {
    return !!operation && operation.actor === actor && operation.action !== 'start' && operation.status === 'stopped' && operation.exitStatus === 'machine_locked' && !operation.forced
      && this.now() - operation.checkedAt <= this.forceMs && this.relay.hostConnected(operation.desktopId) && this.relay.hosts.get(operation.desktopId)?.powerForce === true;
  }
  taskPublic(operation) {
    return operation ? { id: operation.id, desktopId: operation.desktopId, action: operation.action, status: operation.status, exitStatus: operation.exitStatus,
      submittedAt: iso(operation.submittedAt), checkedAt: operation.checkedAt === null ? null : iso(operation.checkedAt), ...(this.forceOffered(operation, operation.actor) ? { canForce: true } : {}) } : null;
  }
  // What a client may do now. Online: the actions the Host announced (none
  // for a Host before pc-power-v1). Offline: 켜기 when a wake address is known.
  // wakeSender (wake-relay-v1), with a known address: who would send the packet
  // now, this broker ('server'), a connected Host on the PC's network that is not being shut down itself ('host')
  // or nobody ('none': 켜기 would end as wake_send_failed, and a client can say
  // so before asking). The address itself goes only to the administrator
  // console and to such a Host, which broadcasts it on the PC's own network.
  // wakeNetwork, only beside 'none': why nobody would send, as what the PC told of its own network ('known': no
  // connected Host is on it now; 'none': its Host has named no network yet; 'untold': its Host is from before
  // wake-relay-v1). A state only, never a network key.
  // awake (host-awake-v1), only while the PC is on and its Host can keep it awake: whether 절전하지 않기 is on.
  listView(desktopId, actor) {
    const online = this.relay.hostConnected(desktopId), host = this.relay.hosts.get(desktopId), operation = this.operations.get(desktopId);
    const wake = this.adapters(desktopId).length > 0;
    const actions = online ? hostActions.filter(action => host.pcPower?.has(action)) : wake ? ['start'] : [];
    const wakeSender = !wake ? null : !this.blocked() ? 'server' : this.relays(desktopId).some(({ id }) => !this.leaving(id)) ? 'host' : 'none';
    const awake = online && typeof host?.awake === 'boolean' ? host.awake : null;
    return { protocol: pcPowerProtocol, actions, wake, ...(wakeSender ? { wakeSender } : {}), ...(wakeSender === 'none' ? { wakeNetwork: this.network(desktopId) } : {}), ...(awake === null ? {} : { awake }), busy: active(operation), ...(operation && operation.actor === actor ? { task: this.taskPublic(operation) } : {}) };
  }
  // The VM power answer's shape (power, powerTask, powerBusy, canForceStop).
  view(desktopId, actor, operation = this.operations.get(desktopId)) {
    const online = this.relay.hostConnected(desktopId);
    return { power: { state: online ? 'running' : 'unknown', checkedAt: iso(this.now()), stale: false, error: null },
      powerTask: operation && operation.actor === actor ? this.taskPublic(operation) : null, powerBusy: this.busy(desktopId), canForceStop: false, pcPower: this.listView(desktopId, actor) };
  }
  async status(authorize, actor, taskId) {
    const desktop = authorize();
    if (taskId === undefined) return this.view(desktop.id, actor);
    const current = this.operations.get(desktop.id), operation = [current, current?.beside].find(value => value?.id === taskId);
    if (!uuid.test(taskId) || !operation || operation.actor !== actor) throw new HttpError(404, 'power_task_not_found');
    return this.view(desktop.id, actor, operation);
  }
  async submit(authorize, actor, action, { force = false } = {}) {
    if (!['start', ...hostActions].includes(action)) throw new HttpError(400, 'invalid_power_action');
    if (typeof force !== 'boolean' || (force && action === 'start')) throw new HttpError(400, 'invalid_request');
    const desktop = authorize(), id = desktop.id;
    if (desktop.kind !== 'pc') throw new HttpError(400, 'invalid_power_action');
    this.relay.assertPowerAllowed(id);
    // One that Windows took leaves the way free for another: whoever sees that a 다시 시작 hangs may try 종료.
    const last = this.operations.get(id), taken = followed(last) ? last : null;
    if (active(last) && !taken) throw new HttpError(409, 'power_in_progress');
    const online = this.relay.hostConnected(id), host = this.relay.hosts.get(id);
    const adapters = action === 'start' ? this.adapters(id) : [];
    if ((action === 'start') === online) throw new HttpError(409, 'invalid_power_state');
    if (action === 'start' && !adapters.length) throw new HttpError(409, 'pc_wake_unavailable');
    if (action !== 'start' && !host.pcPower?.has(action)) throw new HttpError(409, 'pc_power_unsupported');
    // The refusal this one answers: the last request, or the one that was pressed over one Windows still has.
    const locked = force ? [last, last?.beside].find(value => value?.action === action && this.forceOffered(value, actor)) : null;
    if (force && !locked) throw new HttpError(409, 'force_not_offered');
    if (this.operations.size >= 10000 && !this.operations.has(id)) throw new HttpError(503, 'power_busy');
    const operation = { id: randomUUID(), desktopId: id, actor, action, status: 'submitted', exitStatus: null, submittedAt: this.now(), checkedAt: null, beside: taken, force };
    if (locked) locked.forced = true;
    // Two are kept at most. 켜기 asks no Windows that could refuse it: it takes the place at once.
    if (taken) { taken.beside = null; if (action === 'start') { taken.status = 'superseded'; taken.checkedAt = this.now(); } }
    this.operations.set(id, operation);
    this.audit('power_submitted', actor, `${id}:${action}${force ? ':force' : ''}`);
    if (action === 'start') {
      const macs = adapters.map(adapter => adapter.mac);
      // wake-relay-v1: the connected Hosts on the PC's network send too, three at most.
      operation.asked = new Set(); operation.sent = false;
      for (const relay of this.relays(id).slice(0, wakeRelayAsked)) {
        if (this.relay.send(relay.host.ws, { type: 'host.wake.request', requestId: operation.id, macs, networks: relay.networks })) operation.asked.add(relay.id);
      }
      // A broker that cannot reach the PC's network sends nothing itself (dockerWakeBlock).
      const blocked = this.blocked();
      let failure = blocked ? wakeFailureReason({ reason: blocked }) : null;
      if (!blocked) {
        try { await this.sendWake(macs); }
        catch (error) { failure = wakeFailureReason(error); }
      }
      // An answer, or the PC itself, may have come while the packets went out.
      if (!active(operation)) return this.view(id, actor, operation);
      if (failure && !operation.asked.size && !operation.sent) {
        this.finish(operation, 'stopped', 'wake_send_failed');
        this.audit('pc_wake_failed', actor, `${id}:${failure}`);
        return this.view(id, actor, operation);
      }
      if (!failure) {
        // The Host may already be back (a PC that was only offline).
        if (this.relay.hostConnected(id)) this.finish(operation, 'stopped', 'OK');
        else { operation.status = 'running'; operation.checkedAt = this.now(); }
        this.audit('pc_wake_sent', actor, id);
      }
      // Otherwise only Hosts were asked: 'submitted' until one answers that packets left (relayMs).
      else if (operation.status === 'submitted') operation.relayOnly = true;
    } else if (!this.relay.send(host.ws, { type: 'host.power.request', requestId: operation.id, action, ...(force ? { force: true } : {}) })) {
      this.relay.dropHost(host, 'host_backpressure');
      this.finish(operation, 'unknown', 'host_disconnected');
    }
    this.changed();
    return this.view(id, actor, operation);
  }
}
