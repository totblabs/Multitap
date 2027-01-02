import { createHash } from 'node:crypto';
import { HttpError, fields } from './errors.mjs';
import { readRegisteredInventory } from './vm-relocate.mjs';
import { connectionCode, pinnedCertificate } from './proxmox-health.mjs';
import { accessOf, connectionFailure, readRights } from './proxmox-access.mjs';
import { findRegistered, missingConfirmation, sameConfirmation, sameProxmox, wrongMachine } from './proxmox-address.mjs';
import { addConnection, connectionList, connectionName, connectionOf, connectionStands, maxConnections, openConnection, removeConnection, renameConnection, saveConnection, sealedConnection, syncKey, tokenKey, useConnection, usedConnections } from './proxmox-connections.mjs';
import { dropHostlessVms } from './desktop-kind.mjs';
import { tokenMoves, validateProxmox } from './proxmox.mjs';

// The Proxmox connections in the administrator console (docs/design-multi-proxmox.md chapters 2, 3, 9 and 10): what the page
// is told about them, and the requests that add, change, check, switch off and remove one. admin-http.mjs asks for each
// request who sends it (session, origin, CSRF) before anything here runs.
//
// Whatever is asked of a Proxmox is asked before the transaction, and the transaction looks again: the administrator, the
// settings the page saw, the addresses and the numbers. A page from before there could be several names no connection: its
// reads are about the lowest-numbered one in use, and its save is taken only while there is no doubt which one it means.
const syncSequences = new WeakMap(); // store -> Map(connection -> the last check that began)
const sequencesOf = store => { let value = syncSequences.get(store); if (!value) syncSequences.set(store, value = new Map()); return value; };
// How long the other connections may take to say which VMs they have, when one is added (sameProxmox).
const compareMs = 5000;
// Proxmox /access/permissions values describe propagation, not the grant: presence is authoritative.
function vmsPrivilege(permissions, privilege) {
  const own = permissions?.['/vms'];
  return !!own && !Array.isArray(own) && Object.hasOwn(own, privilege) && [0, 1, false, true].includes(own[privilege]);
}
// The stored connection as a page saw it: it is sent back with a save, and a save over another one is refused.
const connectionRevision = sealed => sealed ? createHash('sha256').update(sealed).digest('hex').slice(0, 32) : null;
const token32 = value => typeof value === 'string' && /^[0-9a-f]{32}$/.test(value);
const settingFields = ['endpoint', 'tokenId', 'secret', 'ca', 'fingerprint', 'expiresAt'];
// Everything a page reads of a connection whose settings cannot be opened: not known, except that it is there.
const unknownDetails = Object.fromEntries(['checkedAt', 'attemptedAt', 'unavailableCount', 'certificateFailure', 'endpoint', 'tokenId', 'userId', 'tokenName', 'hasSecret', 'ca', 'fingerprint', 'tokenMoves', 'vmCount', 'vmAccess', 'powerPrivilege',
  'expiresAt', 'expirySource', 'expiresInDays', 'tokenExpiresAt', 'accountExpiresAt', 'accountExpiryKnown', 'expiryCheckedAt', 'expiryError', 'agentPrivilegeMissing', 'pinnedCertificate', 'consolePrivilege'].map(key => [key, null]));

// ownOrigins: the addresses this server itself is reached at. localPcs(n, until): the local PCs that are VMs of connection n
// (vm-link.mjs), for the answer of its check. forgetDesktops(ids): what this process remembers of desktops that are gone.
export function proxmoxAdmin({ store, vault, proxmox, proxmoxReadMs, relay, power = null, setupScriptSha256, agentAccess, audioInventory, consoleAccess, relocation, ownOrigins = () => [], localPcs = null, forgetDesktops = () => {} }) {
  const context = { store, vault };
  function readStatus(key) { try { return JSON.parse(store.setting(key) ?? '{}'); } catch { return {}; } }
  const only = () => usedConnections(store)[0]?.n ?? null;
  function requireOnly() { const n = only(); if (n === null) throw new HttpError(409, 'proxmox_not_configured'); return n; }
  // How the connection is: what the last check said, unless the registered VMs were read since then and say otherwise. They
  // are read all the time (power.mjs): a Proxmox that went away, or came back, is told without anybody opening its page.
  function condition({ n, revision, value }) {
    const sync = readStatus(syncKey(n)), at = ms => new Date(ms).toISOString();
    const result = { revision: connectionRevision(revision), state: sync.state ?? 'unchecked', errorCode: sync.errorCode ?? null,
      // checkedAt: when Proxmox last answered. attemptedAt: the check that got no answer, later than that.
      checkedAt: sync.checkedAt ?? null, attemptedAt: sync.attemptedAt ?? null, unavailableCount: Number.isSafeInteger(sync.unavailable) && sync.unavailable >= 0 ? sync.unavailable : null,
      // pve-health-v1 (proxmox-health.mjs): the last Proxmox call refused on the certificate with these settings.
      certificateFailure: proxmox?.health?.status?.(value) ?? null };
    // A check that lies ahead was made before this server's clock was set back: everything read counts as later.
    const written = Date.parse(sync.state === 'error' ? sync.attemptedAt : sync.state === 'ok' ? sync.checkedAt : ''), since = written > Date.now() ? 0 : written;
    const later = Number.isFinite(since) ? store.registeredVmReadings(n).filter(row => row.at > since) : [];
    if (!later.length) return store.registeredVmTargets(n).length ? result : quiet(result, n, value, sync, since);
    const read = later.filter(row => row.powerError === undefined), last = rows => at(Math.max(...rows.map(row => row.at)));
    if (sync.state === 'error') return read.length ? { ...result, state: 'ok', errorCode: null, checkedAt: last(read), attemptedAt: null, unavailableCount: later.length - read.length } : result;
    // One round without any answer can be a moment's pause; the next one says whether it is. (Nobody asked about the rights
    // here, so an HTTP error is taken for Proxmox's answer about that VM.)
    const failure = store.silentVmRounds.get(n) >= 2 && later.length === store.registeredVmTargets(n).length ? connectionFailure(later, { answered: true, access: { audit: 'all' } }) : null;
    return failure ? { ...result, state: 'error', errorCode: connectionCode(failure, proxmox, value), attemptedAt: last(later), unavailableCount: later.length } : result;
  }
  // The same of one without a registered VM: nothing of it is read, but it is asked whether it answers (power.mjs, proxmox-pulse-v1).
  // Its answer says nothing about what the token may see, and here too one question without an answer says nothing yet.
  function quiet(result, n, value, sync, since) {
    const pulse = power?.pulseOf?.(n); if (!pulse || !(pulse.at > since)) return result;
    const at = new Date(pulse.at).toISOString();
    if (sync.state === 'error') return pulse.code === null && sync.errorCode !== 'proxmox_audit_missing' ? { ...result, state: 'ok', errorCode: null, checkedAt: at, attemptedAt: null } : result;
    return pulse.before > since ? { ...result, state: 'error', errorCode: connectionCode(pulse.code, proxmox, value), attemptedAt: at } : result;
  }
  // Settings that cannot be opened (a backup without its key) put only their own connection out of use, not the page.
  function opened(n) { try { return openConnection(context, n, { evenOff: true }); } catch (error) { if (error?.code !== 'proxmox_settings_unreadable') throw error; return null; } }
  const unreadable = n => ({ state: 'error', errorCode: 'proxmox_settings_unreadable', revision: connectionRevision(sealedConnection(store, n)) });
  function details(n) {
    const connection = opened(n);
    if (!connection) return { configured: true, ...unknownDetails, ...unreadable(n) };
    const { value } = connection, sync = readStatus(syncKey(n)), expiry = readStatus(tokenKey(n));
    const expiresAt = expiry.expirySource === 'proxmox' ? expiry.expiresAt : value.expiresAt ?? null;
    const [userId, tokenName] = value.tokenId.split('!');
    return { configured: true, ...condition(connection), endpoint: value.endpoint, tokenId: value.tokenId, userId, tokenName, hasSecret: true, ca: value.ca, fingerprint: value.fingerprint || '',
      // Whether a new address can be saved without the token's secret (proxmox.mjs tokenMoves).
      tokenMoves: tokenMoves(value),
      vmCount: sync.count ?? null,
      // What the token may do on the VMs, as Proxmox said in the last check (proxmox-access.mjs).
      vmAccess: sync.access?.audit ?? 'unknown', powerPrivilege: { true: 'granted', false: 'missing' }[sync.access?.power] ?? 'unknown',
      expiresAt, expirySource: expiry.expirySource === 'proxmox' ? 'proxmox' : expiresAt ? 'configured' : 'unknown',
      expiresInDays: expiresAt ? Math.max(0, Math.ceil((Date.parse(expiresAt) - Date.now()) / 86400000)) : null,
      tokenExpiresAt: expiry.tokenExpiresAt ?? null, accountExpiresAt: expiry.accountExpiresAt ?? null,
      accountExpiryKnown: !!expiry.accountExpiryKnown, expiryCheckedAt: expiry.expiryCheckedAt ?? null, expiryError: expiry.expiryError ?? null,
      // True while the broker's last QEMU guest-agent call was refused for lack of privilege.
      agentPrivilegeMissing: agentAccess.denied(n) === true,
      // pve-health-v1: the pinned certificate's expiry.
      pinnedCertificate: pinnedCertificate(value),
      // Proxmox's latest answer about the integration's VM.Console at /vms
      // (http.mjs keeps it): every sync and the administrator's own check
      // update it. It is shown, and grants nothing.
      consolePrivilege: { true: 'granted', false: 'missing' }[consoleAccess.state(n)] ?? 'unknown' };
  }
  // What a page from before there could be several reads: the one it knew, or the next that is in use.
  function metadata() {
    const n = only();
    // The SHA-256 of /setup/proxmox.py as served to this address: the setup
    // command checks the download against it before running it as root.
    const script = { setupScriptSha256: setupScriptSha256() };
    return n === null ? { configured: false, state: 'unconfigured', revision: null, ...script } : { ...details(n), ...script };
  }
  function entry({ n, name, off }) { return { connection: n, name, off, desktopCount: store.registeredVmTargets(n).length, ...details(n) }; }
  const connectionMetadata = n => { const connection = connectionOf(store, n); return connection && entry(connection); };
  // By name, those without one last: they have no order of their own.
  const connections = () => connectionList(store).sort((a, b) => (a.name === null) - (b.name === null) || (a.name ?? '').localeCompare(b.name ?? '', 'ko') || a.n - b.n).map(entry);
  const told = () => ({ proxmox: metadata(), proxmoxConnections: connections() });
  // Just read, for a page that stays open for hours (GET /resources): how each connection is now, without what only a save
  // changes. proxmoxConnection is the one of metadata().
  function conditions() {
    const now = n => { const connection = opened(n); return connection ? condition(connection) : { ...unreadable(n), checkedAt: null, attemptedAt: null, unavailableCount: null, certificateFailure: null }; };
    const n = only();
    return { ...(n === null ? {} : { proxmoxConnection: now(n) }), proxmoxConditions: connectionList(store).map(connection => ({ connection: connection.n, off: connection.off, ...now(connection.n) })) };
  }

  // --- changes -----------------------------------------------------------------
  const record = (event, n, name, endpoint, actor) => store.audit(event, actor, `${n}:${name ?? '-'}:${endpoint ? new URL(endpoint).hostname : '-'}`);
  const endpointOf = n => opened(n)?.value.endpoint ?? null;
  // What this process remembers of a connection was read with other settings, or of one that is not used any more.
  function forget(n) { power?.forgetConnection?.(n); relocation?.forget(n); agentAccess.reset(n); consoleAccess.record(n, null); }
  // One address is one connection: a second one would be the same Proxmox with two tokens.
  function assertAddressFree(endpoint, except = null) {
    for (const { n, name } of connectionList(store)) if (n !== except && endpointOf(n) === endpoint) throw new HttpError(409, 'proxmox_already_connected', undefined, { connection: n, name });
  }
  function settingsFrom(input, previous) {
    const value = validateProxmox(input, previous); input.secret = '';
    if (ownOrigins().includes(value.endpoint)) throw new HttpError(400, 'invalid_proxmox_endpoint');
    return value;
  }
  // A power action, a late start or a Console of one of its desktops is under way: it would end without its Proxmox.
  function assertQuiet(n) { if (power?.connectionBusy?.(n) === true) throw new HttpError(409, 'proxmox_connection_busy'); }

  // Saves address, token and certificate of connection n. null: the first one, which has no number before this.
  async function saveSettings(n, input, { user, actor, currentAdmin }) {
    for (const key of ['revision', 'confirmMissing']) if (input[key] !== undefined && !(key === 'revision' && input[key] === null) && !token32(input[key])) throw new HttpError(400, 'invalid_proxmox_' + (key === 'revision' ? 'revision' : 'confirmation'));
    currentAdmin();
    // A page from before 1.2.136 sends no revision: it saves as it did, and gets only the codes it has words for.
    const sealed = n === null ? null : sealedConnection(store, n), known = input.revision !== undefined;
    const overtaken = () => new HttpError(409, known ? 'proxmox_connection_changed' : 'proxmox_settings_changed');
    if (known && input.revision !== connectionRevision(sealed)) throw overtaken();
    // Settings that cannot be opened say neither which token nor which address: everything is given anew.
    const previous = n === null ? null : opened(n)?.value ?? null;
    const value = settingsFrom(input, previous); assertAddressFree(value.endpoint, n);
    // Another address while desktops are registered: they are looked for there first, by the unique ID of each VM.
    const targets = n === null ? [] : store.registeredVmTargets(n);
    let found = null;
    if (sealed && value.endpoint !== previous?.endpoint && targets.length) {
      try { found = await findRegistered({ proxmox, config: value, targets, connected: id => relay?.hostConnected?.(id) === true, signal: AbortSignal.timeout(proxmoxReadMs) }); }
      catch (error) { if (error instanceof HttpError) throw new HttpError(error.status, connectionCode(error.code, proxmox, value)); throw error; }
      if (found.missing.length) {
        const names = new Map(store.db.prepare('SELECT id,name FROM desktops').all().map(row => [row.id, row.name]));
        const details = { found: found.places.length, total: targets.length, missing: found.missing.map(({ desktopId, reason }) => ({ id: desktopId, name: names.get(desktopId) ?? desktopId, reason })) };
        if (!found.places.length) throw new HttpError(409, known ? 'proxmox_address_no_desktops' : 'proxmox_has_linked_desktops', undefined, details);
        // Without one of these the desktop would stand on another machine there: nothing to agree to, something to do first.
        if (found.missing.some(({ reason }) => wrongMachine.has(reason))) throw new HttpError(409, known ? 'proxmox_address_some_missing' : 'proxmox_has_linked_desktops', undefined, details);
        const confirm = missingConfirmation(value.endpoint, found.missing);
        if (input.confirmMissing !== confirm) throw new HttpError(409, known ? 'proxmox_address_some_missing' : 'proxmox_has_linked_desktops', undefined, { ...details, confirm });
      }
    }
    // The same content sealed again would read as another connection: open Consoles and running power tasks would be cut.
    const same = previous && JSON.stringify(value) === JSON.stringify(previous);
    if (!same) n = store.transaction(() => {
      currentAdmin();
      if (n === null ? connectionList(store).length : sealedConnection(store, n) !== sealed) throw overtaken();
      assertAddressFree(value.endpoint, n);
      if (n === null) { const added = addConnection(store, { sealed: vault.seal(value) }); record('proxmox_connection_added', added, null, value.endpoint, actor); return added; }
      if (found) store.placeRegisteredVms(n, targets, found.places.filter(place => place.moved), actor);
      saveConnection(store, n, vault.seal(value), found ? { sync: { state: 'ok', checkedAt: new Date().toISOString(), count: targets.length, unavailable: found.missing.length, access: found.access } } : {});
      record('proxmox_connection_changed', n, connectionOf(store, n).name, value.endpoint, actor);
      return n;
    });
    if (same) agentAccess.reset(n); else forget(n);
    return { ...told(), onboarding: store.onboarding(user), ...(found ? { found: found.places.length, total: targets.length } : {}) };
  }

  // The names of an added connection and of the only one there is, as the list is now. From two on, a desktop is told by the name
  // of its Proxmox. What nobody has typed is the name of its node (`nodes`: what each one said of itself); without one, or where
  // both are called the same, it stays without a name and is shown by its address.
  function namesFor(input, nodes = { own: null, first: null }) {
    const list = connectionList(store);
    if (!list.length) return { name: input.name === undefined ? null : connectionName(input.name), first: null };
    const unnamed = list.length === 1 && list[0].name === null;
    const typed = value => value === undefined ? null : connectionName(value), same = (a, b) => a !== null && b !== null && a.toLowerCase() === b.toLowerCase();
    const said = value => { try { return connectionName(value); } catch { return null; } };
    let name = typed(input.name), first = unnamed ? typed(input.firstName) : null;
    const taken = (value, other) => same(value, other) || list.some(connection => same(connection.name, value));
    if (name !== null && taken(name, first)) throw new HttpError(409, 'proxmox_name_taken');
    const own = said(nodes.own), old = unnamed ? said(nodes.first) : null, alike = same(own, old);
    if (unnamed && first === null && old !== null && !alike && !same(old, name)) first = old;
    if (name === null && own !== null && !alike && !taken(own, first)) name = own;
    return { name, first: first && { n: list[0].n, name: first } };
  }
  // The first look at an added Proxmox: what its token may do, and which VMs it shows, to tell whether it is one that is there
  // already. It is saved whatever comes of this (a token is shown only once), except when the administrator has to be asked.
  async function lookAt(value) {
    const signal = AbortSignal.timeout(proxmoxReadMs), others = connectionList(store);
    let rights = null, access = null;
    try {
      rights = await readRights(proxmox, value, { signal }); access = accessOf(rights);
      if (access.audit === null) throw rights.error;
      if (access.audit === 'none') throw new HttpError(502, 'proxmox_audit_missing');
    } catch (error) { return { rights, access, errorCode: error instanceof HttpError ? connectionCode(error.code, proxmox, value) : 'proxmox_invalid_response', same: [] }; }
    if (!others.length) return { rights, access, errorCode: null, same: [] };
    const node = (config, limit) => Promise.resolve().then(() => proxmox.onlyNode(config, { signal: limit })).catch(() => null);
    const index = (config, limit) => Promise.resolve().then(() => proxmox.machineIndex(config, { signal: limit })).catch(() => null);
    const nearby = AbortSignal.any([signal, AbortSignal.timeout(compareMs)]);
    const only = others.length === 1 && others[0].name === null ? opened(others[0].n)?.value : null;
    const [own, first, shown, known] = await Promise.all([node(value, nearby), only ? node(only, nearby) : null, index(value, signal), Promise.all(others.map(async ({ n, name, off }) => {
      // One that is not used is not read, and one that is known to be away would only be waited for.
      const config = opened(n)?.value, ask = config && !off && !power?.connectionError?.(n);
      return { n, name, ca: config?.ca ?? '', targets: store.registeredVmTargets(n), index: ask ? await index(config, nearby) : null };
    }))]);
    return { rights, access, errorCode: null, same: sameProxmox(shown, value.ca, known), nodes: { own, first } };
  }
  async function add(input, { user, actor, currentAdmin }) {
    if (input.confirmSame !== undefined && !token32(input.confirmSame)) throw new HttpError(400, 'invalid_proxmox_confirmation');
    currentAdmin();
    namesFor(input);
    const value = settingsFrom(input, null); assertAddressFree(value.endpoint);
    if (connectionList(store).length >= maxConnections) throw new HttpError(409, 'proxmox_connections_full');
    const { rights, access, errorCode, same, nodes } = await lookAt(value);
    if (same.length) {
      const confirm = sameConfirmation(value.endpoint, same);
      if (input.confirmSame !== confirm) { currentAdmin(); throw new HttpError(409, 'proxmox_same_machines', undefined, { ...same[0], confirm }); }
    }
    const n = store.transaction(() => {
      currentAdmin();
      // Another administrator may have added one meanwhile: both stay, unless it is the same address or name.
      const { name, first } = namesFor(input, nodes); assertAddressFree(value.endpoint);
      if (first) { renameConnection(store, first.n, first.name); record('proxmox_connection_renamed', first.n, first.name, endpointOf(first.n), actor); }
      const added = addConnection(store, { name, sealed: vault.seal(value) });
      record('proxmox_connection_added', added, name, value.endpoint, actor);
      // The result of the check, as a check of its own would keep it. No desktop is registered there yet.
      if (errorCode === null) store.refreshRegisteredVms(added, [], [], actor, () => {}, Date.now(), { answered: true, access });
      else store.keepVmCheck(added, { state: 'error', attemptedAt: new Date().toISOString(), errorCode, ...(access ? { access } : {}) }, actor);
      return added;
    });
    forget(n); if (rights) consoleAccess.record(n, vmsPrivilege(rights.permissions, 'VM.Console'));
    return { connection: n, checked: errorCode === null, errorCode, ...told(), onboarding: store.onboarding(user) };
  }
  function rename(n, input, { actor, currentAdmin }) {
    const name = connectionName(input.name);
    store.transaction(() => {
      currentAdmin();
      if (connectionOf(store, n)?.name === name) return;
      renameConnection(store, n, name); record('proxmox_connection_renamed', n, name, endpointOf(n), actor);
    });
    return told();
  }
  // 쓰지 않음: kept, but neither read nor warned about. Its desktops go on streaming, without power and Console.
  function switchOff(n, input, { actor, currentAdmin }) {
    if (typeof input.off !== 'boolean') throw new HttpError(400, 'invalid_proxmox_off');
    const changed = store.transaction(() => {
      currentAdmin();
      const connection = connectionOf(store, n); if (!connection) throw new HttpError(404, 'proxmox_connection_not_found');
      if (connection.off === input.off) return false;
      if (input.off) assertQuiet(n);
      useConnection(store, n, !input.off); record(input.off ? 'proxmox_connection_off' : 'proxmox_connection_on', n, connection.name, endpointOf(n), actor);
      return true;
    });
    if (changed) forget(n);
    return told();
  }
  // Removes a connection no desktop hangs on any more. Nothing changes in that Proxmox, and nobody has to reach it for this.
  function remove(n, input, { actor, currentAdmin }) {
    if (!token32(input.revision)) throw new HttpError(400, 'invalid_proxmox_revision');
    const gone = store.transaction(() => {
      currentAdmin();
      const connection = connectionOf(store, n); if (!connection) throw new HttpError(404, 'proxmox_connection_not_found');
      if (connectionRevision(sealedConnection(store, n)) !== input.revision) throw new HttpError(409, 'proxmox_connection_changed');
      if (connectionList(store).length === 1) throw new HttpError(409, 'proxmox_last_connection');
      const desktops = store.db.prepare("SELECT d.id,d.name FROM desktops d WHERE d.kind='vm' AND d.pve_conn=? AND EXISTS(SELECT 1 FROM hosts h WHERE h.desktop_id=d.id AND h.revoked=0) ORDER BY d.name,d.id").all(n).map(row => ({ ...row }));
      if (desktops.length) throw new HttpError(409, 'proxmox_connection_in_use', undefined, { desktops });
      assertQuiet(n);
      const endpoint = endpointOf(n), ids = dropHostlessVms(store, n, actor, Date.now());
      removeConnection(store, n); record('proxmox_connection_removed', n, connection.name, endpoint, actor);
      return ids;
    });
    forget(n); sequencesOf(store).delete(n); forgetDesktops(gone);
    return told();
  }

  // --- reads -------------------------------------------------------------------
  const changedMeanwhile = ({ n, revision }) => { if (!connectionStands(store, n, revision)) throw new HttpError(409, 'proxmox_settings_changed'); };
  async function tokenStatus(connection, { user, actor }) {
    const { n, value } = connection;
    let status;
    try {
      if (typeof proxmox.tokenStatus !== 'function') throw new HttpError(502, 'proxmox_expiry_unavailable');
      status = { ...await proxmox.tokenStatus(value), expirySource: 'proxmox', expiryCheckedAt: new Date().toISOString() };
    } catch (error) {
      status = { expiryCheckedAt: new Date().toISOString(), expiryError: error instanceof HttpError ? error.code : 'proxmox_expiry_unavailable' };
    }
    changedMeanwhile(connection);
    store.keepFinding(tokenKey(n), status, actor);
    return { ...told(), onboarding: store.onboarding(user) };
  }
  async function consolePermission(connection, { currentAdmin }) {
    const permissions = await proxmox.call(connection.value, '/access/permissions?path=%2Fvms');
    currentAdmin(); changedMeanwhile(connection);
    const granted = vmsPrivilege(permissions, 'VM.Console');
    consoleAccess.record(connection.n, granted);
    return { granted, scope: '/vms', checkedAt: new Date().toISOString(), ...told() };
  }
  async function registeredVms(connection, { currentAdmin }) {
    const { n, revision, value } = connection;
    // A registered VM that moved (migration, HA, restore to a new VM ID) is looked up by its UUID first (vm-relocate.mjs).
    const { targets, vms } = await readRegisteredInventory({ proxmox, relocation, store, conn: n, config: value, revision, targets: store.registeredVmTargets(n), waitMs: 8000, signal: AbortSignal.timeout(proxmoxReadMs) });
    currentAdmin(); changedMeanwhile(connection);
    if (JSON.stringify(store.registeredVmTargets(n)) !== JSON.stringify(targets)) throw new HttpError(409, 'host_registration_changed');
    const allowed = new Set(targets.map(target => target.node + ':' + target.vmid));
    if (!Array.isArray(vms) || vms.length !== targets.length || new Set(vms.map(vm => vm?.node + ':' + vm?.vmid)).size !== targets.length || vms.some(vm => !allowed.has(vm?.node + ':' + vm?.vmid))) throw new HttpError(502, 'proxmox_invalid_response');
    return { vms, checkedAt: new Date().toISOString(), proxmoxConnections: connections() };
  }
  // One check at a time counts per connection: a later one of the same connection takes over, one of another never does.
  async function check(connection, { user, actor, currentAdmin }) {
    const { n, revision, value } = connection, sequences = sequencesOf(store), until = performance.now() + proxmoxReadMs - 500;
    const sequence = (sequences.get(n) ?? 0) + 1; sequences.set(n, sequence);
    const overtaken = () => { if (sequences.get(n) !== sequence) throw new HttpError(409, 'proxmox_sync_superseded'); };
    let access = null;
    try {
      let targets = store.registeredVmTargets(n), relocations = [];
      let rights, vms;
      if (!targets.length) {
        if (typeof proxmox.call !== 'function') throw new HttpError(503, 'proxmox_validation_unavailable');
        rights = await readRights(proxmox, value);
        access = accessOf(rights);
        // Nothing is registered that could show it, so a token that sees no VM at all has to be told here.
        if (access.audit === null) throw rights.error;
        if (access.audit === 'none') throw new HttpError(502, 'proxmox_audit_missing');
        vms = [];
      } else {
        const signal = AbortSignal.timeout(proxmoxReadMs);
        [{ targets, vms, relocations }, rights] = await Promise.all([
          readRegisteredInventory({ proxmox, relocation, store, conn: n, config: value, revision, targets, force: true, waitMs: 8000, signal }),
          // Existing scoped observations remain useful without optional privilege metadata.
          Promise.resolve().then(() => readRights(proxmox, value, { signal })).catch(() => undefined),
        ]);
        access = accessOf(rights, targets.map(target => target.vmid), { seen: Array.isArray(vms) && vms.some(vm => vm?.machineUuid !== undefined) });
      }
      currentAdmin(); changedMeanwhile(connection); overtaken();
      if (JSON.stringify(store.registeredVmTargets(n)) !== JSON.stringify(targets)) throw new HttpError(409, 'host_registration_changed');
      // This callback receives only observed registered rows, never a
      // cluster discovery result. Complete all awaits before final commit.
      try { await audioInventory?.(value, vms, n); } catch { /* Optional audio metadata does not change registration. */ }
      let result;
      try { result = store.refreshRegisteredVms(n, targets, vms, actor, () => { currentAdmin(); changedMeanwhile(connection); overtaken(); }, Date.now(), { answered: !!rights, access, code: code => connectionCode(code, proxmox, value) }); }
      catch (error) { if (error.message === 'host_registration_changed') throw new HttpError(409, error.message); if (/^invalid_/.test(error.message)) throw new HttpError(502, 'proxmox_invalid_response'); throw error; }
      if (rights) consoleAccess.record(n, vmsPrivilege(rights.permissions, 'VM.Console'));
      // Registered VMs looked up by UUID in this refresh and what came of it.
      const relocated = relocations.map(({ desktopId, state, from, to }) => ({ desktopId, state, from, ...(to ? { to } : {}) }));
      // The local PCs that are VMs of this Proxmox (6.1). Not knowing them takes nothing from the check, and they are looked for
      // in what is left of its time: the listener ends a request that is silent for 20 s, and the result would be lost with it.
      let found; if (localPcs && until - performance.now() > 500) try { found = await localPcs(n, until); currentAdmin(); } catch (error) { if (error?.status === 401 || error?.status === 403) throw error; }
      return { ...result, ...(relocated.length ? { relocations: relocated } : {}), ...(found ? { localPcs: found } : {}), ...told(), onboarding: store.onboarding(user) };
    } catch (caught) {
      const code = connectionCode(caught?.code, proxmox, value), error = code === caught?.code ? caught : new HttpError(caught.status, code);
      currentAdmin();
      if (connectionStands(store, n, revision) && sequences.get(n) === sequence && !(error instanceof HttpError && error.status === 409)) {
        store.keepVmCheck(n, { ...readStatus(syncKey(n)), ...(access ? { access } : {}), state: 'error', attemptedAt: new Date().toISOString(), errorCode: error instanceof HttpError ? error.code : 'proxmox_invalid_response' }, actor);
      }
      throw error;
    }
  }
  // A task belongs to the Proxmox its desktop is on. One this server did not start can only be asked about while there is one.
  async function task({ node, task: id }) {
    if (typeof node !== 'string' || typeof id !== 'string') throw new HttpError(400, 'invalid_task');
    const started = store.db.prepare("SELECT d.pve_conn AS n FROM power_tasks p JOIN desktops d ON d.id=p.desktop_id AND d.kind='vm' WHERE p.pve_node=? AND p.pve_task=? ORDER BY p.rowid DESC LIMIT 1").get(node, id)?.n;
    if (started === undefined && usedConnections(store).length > 1) throw new HttpError(409, 'proxmox_connection_required');
    return proxmox.task(openConnection(context, started ?? requireOnly()).value, node, id);
  }

  // True when the request was one of these. currentAdmin: the same administrator is still signed in, asked again after every wait.
  async function route(req, path, { user, actor, body, currentAdmin, send }) {
    if (!path.startsWith('/api/v1/admin/proxmox')) return false;
    const who = { user, actor, currentAdmin };
    const asked = /^\/api\/v1\/admin\/proxmox(?:\/connections\/([1-9]\d{0,8}))?\/(status|vms|sync|console-permission)$/.exec(path);
    if (asked && req.method === (['status', 'vms'].includes(asked[2]) ? 'GET' : 'POST')) {
      if (req.method === 'POST') fields(await body(req, 256), []);
      currentAdmin();
      const connection = openConnection(context, asked[1] === undefined ? requireOnly() : Number(asked[1]));
      if (asked[2] === 'status') send(200, await tokenStatus(connection, who));
      else if (asked[2] === 'vms') send(200, await registeredVms(connection, who));
      else if (asked[2] === 'sync') send(200, await check(connection, who));
      else send(200, await consolePermission(connection, who), false);
      return true;
    }
    if (path === '/api/v1/admin/proxmox' && req.method === 'PUT') {
      const input = await body(req, 24576); fields(input, [...settingFields, 'revision', 'confirmMissing']);
      const list = connectionList(store);
      // Which one the page means is known only while it can have seen one: none yet, or the first alone.
      if (list.length > 1 || (list.length === 1 && list[0].n !== 1)) throw new HttpError(409, 'proxmox_connection_required');
      send(200, await saveSettings(list.length ? 1 : null, input, who)); return true;
    }
    if (path === '/api/v1/admin/proxmox/connections' && req.method === 'POST') {
      const input = await body(req, 24576); fields(input, ['name', 'firstName', ...settingFields, 'confirmSame']);
      send(201, await add(input, who)); return true;
    }
    const one = /^\/api\/v1\/admin\/proxmox\/connections\/([1-9]\d{0,8})$/.exec(path);
    if (one && ['PUT', 'DELETE'].includes(req.method)) {
      const n = Number(one[1]), input = await body(req, 24576);
      currentAdmin(); if (!connectionOf(store, n)) throw new HttpError(404, 'proxmox_connection_not_found');
      if (req.method === 'DELETE') { fields(input, ['revision']); send(200, remove(n, input, who)); return true; }
      if (input.name !== undefined) { fields(input, ['name']); send(200, rename(n, input, who)); return true; }
      if (input.off !== undefined) { fields(input, ['off']); send(200, switchOff(n, input, who)); return true; }
      fields(input, [...settingFields, 'revision', 'confirmMissing']);
      // Every page that knows numbers has seen what it changes.
      if (input.revision === undefined) throw new HttpError(400, 'invalid_proxmox_revision');
      send(200, await saveSettings(n, input, who)); return true;
    }
    if (path === '/api/v1/admin/proxmox/import' && req.method === 'POST') {
      throw new HttpError(405, 'proxmox_sync_required');
    }
    if (path === '/api/v1/admin/proxmox/task' && req.method === 'POST') {
      const input = await body(req); fields(input, ['node', 'task']);
      currentAdmin();
      send(200, await task(input)); return true;
    }
    return false;
  }
  return { metadata, connections, connectionMetadata, conditions, route };
}
