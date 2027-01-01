// Maintenance and settings: 업데이트 (the server and every Host), and the pages
// of the sidebar's 설정 group that live here: Proxmox 연결, 서버 정보 and
// 오픈소스 라이선스. Each is entered from the sidebar; there
// is no 설정 overview page (nothing may hide one level down).
import { el, icon, button, stateDot, panel, facts, date, hhmm, disable, selectVisibleText } from './dom.js';
import { messages, updateActive, updateLabels, deploymentLabels, hostUpdateCodeText, serverUpdateCodeText } from './labels.js';
import { hostUpdateEligible, hostUpdateView, hostUpdateButton, hostUpdateAll, hostUpdateAllLabel, hostUpdateFailed, hostBatchPanel, registeredHostIds } from './hosts.js';
import { healthLine } from './overview.js';
import { proxmoxes, several, proxmoxOf, pvePath, scriptSha, nameOf, shortNames, proxmoxFailure, failureText, tokenPast, proxmoxChecking } from './proxmoxes.js';
import { proxmoxList, proxmoxWindow, addProxmoxButton, offPage } from './proxmox-list.js';
import { localPcOffer } from './vm-link.js';
import { createShellSetup, enrollmentCommand, renewalCommand, enableConsoleCommand, dedicatedIdentity, decodeRenewalBlock, commandBox } from '../proxmox-shell-setup.js';
import { t, localNotes } from './i18n.js';


// a.b.c against a.b.c, as numbers.
export function newerVersion(a, b) {
  const left = String(a).split('.').map(Number), right = String(b).split('.').map(Number);
  if (left.length !== 3 || right.length !== 3 || [...left, ...right].some(part => !Number.isInteger(part) || part < 0)) return false;
  for (let index = 0; index < 3; index++) if (left[index] !== right[index]) return left[index] > right[index];
  return false;
}
// The server's part of 업데이트: what runs now, the new version with its notes,
// the check and the apply action (server-update-v1).
function serverUpdate(ctx) {
  const state = ctx.state, info = state.serverInfo, kind = info?.deployment?.kind ?? 'unknown';
  // Docker: the install command's multitap tool first; editing Compose by hand is the fallback.
  const guide = kind === 'docker' ? [
    t('system.1'),
    t('system.dockerCli'),
    t('system.dockerCompose'),
  ] : kind === 'systemd' ? [
    t('system.4'),
    t('system.5'),
    t('system.6'),
    t('system.7'),
  ] : [t('system.8'), t('system.9')];
  const update = info?.update, connected = update?.feedConfigured === true, busy = state.serverUpdateSubmitting || updateActive.has(update?.state) || state.serverUpdatePending;
  const check = disable(button(busy ? t('system.10') : t('system.11'), () => connected ? ctx.checkServerUpdate() : ctx.loadServerInfo(), 'secondary', 'refresh'), busy ? t('system.12') : state.serverInfoLoading ? t('system.13') : null);
  const apply = disable(button(t('common.8'), ctx.applyServerUpdate, 'primary', 'download'), busy ? t('system.12') : update?.state !== 'available' ? t('system.14') : !update.applySupported ? t('system.15') : null);
  const stepsList = el('ol', { class: 'steps-list' }, guide.map(step => el('li', {}, step)));
  const copy = button(t('system.16'), async () => { try { if (!globalThis.navigator?.clipboard?.writeText) throw Error('unavailable'); await globalThis.navigator.clipboard.writeText(guide.map((step, i) => `${i + 1}. ${step}`).join('\n')); ctx.notice(t('system.17')); } catch { selectVisibleText(stepsList); ctx.notice(t('system.18'), true); } }, 'quiet');
  const stateTone = update?.state === 'succeeded' || update?.state === 'current' ? 'green' : ['failed', 'rolled_back', 'recovery_required'].includes(update?.state) ? 'red' : 'amber';
  // A Docker Compose install only checks the signed release feed; the operator runs the commands.
  const manual = update?.channel === 'docker-release-feed';
  // A metadata check has no selected release or apply operation. Keep a real
  // installation failure visible even when it failed before operationId existed.
  const checkFailed = update?.state === 'failed' && !update.operationId && !update.latest && !update.releaseId && update.errorCode !== 'update_interrupted';
  // A check that failed is 확인 실패 on every install: nothing was updated (업데이트 실패 is an update that did not finish).
  const stateLabel = (manual || checkFailed) && update.state === 'failed' ? t('system.19') : updateLabels[update?.state] ?? t('common.17');
  const current = panel({ title: t('system.20'), className: 'server-current' },
    facts([[t('system.21'), info?.version ? el('span', { class: 'mono-value' }, info.version) : t('common.17')], [t('system.22'), el('span', { title: kind === 'unknown' ? t('system.23') : null }, deploymentLabels[kind])], ...(info?.transport?.protocol === 'broker-transport-v1' ? [[t('common.148'), info.transport.scheme === 'http' ? t('system.25') : info.transport.directTls ? t('system.26') : t('system.27')], [t('common.103'), info.transport.publicOrigin], [t('system.28'), el('span', { title: kind === 'docker' ? t('system.29') : t('system.30') }, Number.isInteger(info.listener?.port) ? String(info.listener.port) : t('common.17'))]] : []), [t('system.31'), info ? date(info.checkedAt) : '—']]),
    // The line under the table: only while there is nothing to show yet, or for a failed read. A repeated read
    // (every 1.5 s during an update) must not add and remove it, and the restart of an update is told once, as
    // the progress on the right, not here as an error as well.
    state.serverInfoLoading && !info ? el('p', { role: 'status', class: 'muted panel-foot' }, t('system.32')) : state.serverInfoError && !busy ? el('p', { class: 'is-error panel-foot', role: 'alert' }, state.serverInfoError) : null,
    serverAutoRow(ctx));
  // This server runs a release newer than the newest one the feed lists (a pre-release, or a build of one's own).
  const ahead = !!info?.version && !!update?.latest?.version && update.state !== 'available' && newerVersion(info.version, update.latest.version);
  const release = panel({ title: update?.state === 'available' && update.latest ? t('system.33') + update.latest.version : ahead ? t('system.latestPublic') + update.latest.version : update?.latest ? t('common.34') + update.latest.version : t('common.8'), description: update?.latest?.releasedAt ? t('system.34', { date: date(update.latest.releasedAt) }) : null, className: 'server-release', actions: ['current', 'available'].includes(update?.state) || !connected ? [] : [stateDot(stateLabel, stateTone)] },
    connected ? el('div', {},
      ahead ? el('p', { class: 'release-current', 'data-server-ahead': '' }, t('system.newerThanLatest', { version: info.version, latest: update.latest.version })) : update?.state === 'current' ? el('p', { class: 'release-current' }, t('system.35')) : null,
      update?.latest ? el('div', {}, el('h3', {}, t('common.104')), el('p', { class: 'release-notes' }, localNotes(update.latest.changelog))) : update?.state === 'current' || busy ? null : el('p', {}, t('system.36')),
      busy ? el('div', { role: 'status', class: 'progress-block' }, el('p', {}, state.serverInfoError || updateLabels[update?.state] || t('system.37')), el('progress', { ...(update?.state === 'downloading' && update.totalBytes > 0 ? { max: update.totalBytes, value: update.downloadedBytes ?? 0 } : {}) })) : null,
      update?.errorCode ? el('p', { class: 'is-error', role: 'alert' }, manual ? (update.errorCode === 'update_signature_invalid' ? t('system.38') : t('system.39'))
        : update.errorCode === 'server_update_unavailable' ? messages.server_update_unavailable
          : update.state === 'rolled_back' ? t(kind === 'docker' ? 'system.wentBack' : 'system.40') : update.state === 'recovery_required' ? t('system.41') : checkFailed ? t('system.39') : t('system.42')) : null,
      ...(manual ? [dockerSteps(update)] : update?.state === 'available' || busy ? [el('div', { class: 'actions' }, apply), el('p', { class: 'field-hint' }, t('system.43'))] : []))
      : el('div', {}, el('p', {}, t('system.44')), el('p', { class: 'muted' }, t('system.45'))));
  return { check, manual, body: [el('div', { class: 'detail-grid' }, current, release),
    ...(!connected ? [panel({ title: deploymentLabels[kind] + t('system.46'), actions: [copy] }, stepsList)] : [])] };
}

const row = (iconName, tone, title, text, actions = []) => el('div', { class: 'row-line' }, el('span', { class: 'tile' + (tone ? ' ' + tone : '') }, icon(iconName)),
  el('div', { class: 'row-text' }, el('strong', {}, title), text ? el('small', {}, text) : null), actions.filter(Boolean).length ? el('div', { class: 'row-actions' }, actions) : null);
const minutes = ms => Math.max(1, Math.round(ms / 60000));
// A switch of this page and the line that says where it stands. While it is being set it shows what was asked for and
// takes no other press, whatever redraws the page meanwhile.
export function autoRow(ctx, { name, title, text, auto, path, taken, iconName = 'refresh' }) {
  const ui = ctx.state.ui, key = name + 'Setting', setting = ui[key];
  const set = async event => {
    const input = event.target, enabled = input.checked === true;
    input.disabled = true; ui[key] = enabled;
    try { taken(await ctx.api(path, 'PUT', { enabled })); }
    catch (error) { ctx.notice(error.message, true); }
    ui[key] = undefined;
    ctx.render();
  };
  const mark = name.replace(/[A-Z]/g, letter => '-' + letter.toLowerCase()) + '-update';
  // A server that somebody took back to an older version has nothing wrong with it.
  return row(iconName, auto.state === 'stopped' && auto.code !== 'went_back' ? 'bad' : '', title, text, [el('label', { class: 'switch-label' },
    el('input', { type: 'checkbox', role: 'switch', class: 'switch-input', checked: typeof setting === 'boolean' ? setting : auto.enabled === true, disabled: typeof setting === 'boolean', 'aria-label': title, 'data-focus': mark, ['data-' + mark]: '', onchange: set }),
    el('span', { class: 'switch-track', 'aria-hidden': 'true' }))]);
}

// 서버 자동 업데이트 (server/src/server-auto-update.mjs, server-auto-update-v1). Only where 업데이트 here can apply a
// release: a server that shows commands instead has nothing to switch on.
export function serverAutoText(auto) {
  if (!auto?.enabled) return t('system.serverAutoOff');
  const { version, state } = auto, next = version ? t('system.serverAutoNext', { version }) : t('system.serverAutoOn');
  return state === 'current' ? t('system.serverAutoCurrent')
    : state === 'settling' && version ? next + t('system.serverAutoSettling', { time: hhmm(auto.at) })
    : state === 'waiting' && version ? next + t(auto.inUse ? 'system.serverAutoInUse' : 'system.serverAutoIdle', { minutes: minutes(auto.idleMs) })
    : state === 'busy' && version ? next + t(auto.reason === 'host_update' ? 'system.serverAutoAfterHosts' : auto.reason === 'power' ? 'system.serverAutoAfterPower' : auto.reason === 'backup' ? 'system.serverAutoAfterBackup' : 'system.serverAutoAfterAccess')
    : state === 'updating' ? t('system.serverAutoUpdating')
    : state === 'retry' && version ? next + t('system.serverAutoRetry', { time: hhmm(auto.at) })
    : state === 'stopped' && version ? t('system.serverAutoStopped', { version, reason: Object.hasOwn(serverUpdateCodeText, auto.code ?? '') ? serverUpdateCodeText[auto.code] : serverUpdateCodeText.update_failed })
    : state === 'unreadable' ? t('system.serverAutoUnreadable')
    : state === 'person' ? t('system.serverAutoPerson')
    : state === 'unsupported' ? t('system.serverAutoUnsupported') : t('system.autoStarting');
}
function serverAutoRow(ctx) {
  const update = ctx.state.serverInfo?.update, auto = update?.auto;
  if (!auto || (update.applySupported !== true && auto.enabled !== true)) return null;
  return el('div', { class: 'row-list' }, autoRow(ctx, { name: 'serverAuto', title: t('system.serverAutoTitle'), text: serverAutoText(auto), auto, path: '/server-update/auto',
    // With nobody connected it can begin at once: the page follows it as it follows a press of 업데이트.
    taken: view => { if (ctx.state.serverInfo?.update) ctx.state.serverInfo.update.auto = view; void ctx.loadServerInfo({ fresh: true }); } }));
}

// Host 자동 업데이트 (server/src/host-auto-update.mjs, host-auto-update-v1). A server without it (an older one behind a
// newer page) shows no row.
export function hostAutoText(auto, nameOf) {
  if (!auto?.enabled) return t('system.autoOff');
  // A desktop that is no longer in the list is named by its id; a line never names nothing.
  const name = id => (typeof id === 'string' && id ? nameOf(id) ?? id : null);
  // The desktop that stopped it (a later failure of one that was still under way is not the reason).
  const failed = name(auto.stoppedBy?.desktopId ?? auto.failed?.at(-1)?.desktopId), first = name(auto.first);
  const line = auto.state === 'stopped' ? (failed ? t('system.autoStopped', { name: failed }) : t('system.autoStoppedAny'))
    : auto.state === 'first' ? (first ? t('system.autoFirst', { name: first }) : t('system.autoStarting'))
    : auto.state === 'checking' ? (first ? t('system.autoChecking', { name: first, minutes: minutes(auto.settleMs) }) : t('system.autoCheckingAny', { minutes: minutes(auto.settleMs) }))
    : auto.state === 'updating' ? t('system.autoUpdating', { updating: auto.updating, remaining: auto.remaining })
    : auto.state === 'waiting' ? t('system.autoWaiting', { remaining: auto.remaining, minutes: minutes(auto.idleMs) })
    : auto.state === 'current' ? t('system.autoCurrent')
    : auto.state === 'behind' && auto.version ? t('system.autoBehind', { version: auto.version })
    : auto.state === 'none' ? t('system.54') : t('system.autoStarting');
  if (auto.state === 'behind' || auto.state === 'none') return line;
  // A stop already names its desktop; the other counts are the ones a person does, and the VMs nothing is known of yet.
  return line + (auto.needsPerson && auto.state !== 'stopped' ? t('system.autoNeedsPerson', { count: auto.needsPerson }) : '') + (auto.offline && auto.state !== 'stopped' ? t('system.autoOffline', { count: auto.offline }) : '')
    + (auto.localPcs ? t('system.autoLocalPcs', { count: auto.localPcs }) : '');
}
function hostAutoRow(ctx) {
  const auto = ctx.state.data?.hostUpdates?.auto;
  if (!auto) return null;
  return autoRow(ctx, { name: 'hostAuto', title: t('system.autoTitle'), text: hostAutoText(auto, id => ctx.state.data.desktops.find(d => d.id === id)?.name), auto, path: '/host-updates/auto',
    taken: view => { if (ctx.state.data?.hostUpdates) ctx.state.data.hostUpdates.auto = view; } });
}

// Desktops whose Host can be updated from here (hosts.js), with the bulk
// update and the ones that failed last time.
function hostUpdates(ctx) {
  const data = ctx.state.data;
  const open = (label, cls, filter) => el('a', { href: ctx.hashFor('desktops'), class: 'button ' + cls, onclick: event => { if (event.ctrlKey || event.metaKey || event.shiftKey) return; event.preventDefault?.(); ctx.state.ui.desktops = { ...(ctx.state.ui.desktops ?? { byNode: false }), query: '', filter }; ctx.navigate('desktops'); } }, label);
  const registered = registeredHostIds(ctx), latest = data.hostUpdates?.latest, eligible = hostUpdateEligible(ctx);
  const views = (registered ? data.desktops.filter(d => registered.has(d.id)) : []).map(d => ({ d, view: hostUpdateView(ctx, d) }));
  const inUse = eligible.filter(d => hostUpdateView(ctx, d).sessionActive).length;
  const hostRow = eligible.length && latest ? row('download', 'warn', t('system.47', { eligibleCount: eligible.length, version: latest.version }), t('system.49', { value: inUse ? t('system.48', { inUse }) : '' }), [open(t('system.50'), 'secondary small', 'update'), button(hostUpdateAllLabel(eligible.length), () => hostUpdateAll(ctx), 'primary small')])
    // No registered desktop at all is not "every desktop has the latest Host".
    : latest && registered && !views.length ? row('download', '', t('system.52', { version: latest.version }), t('system.noDesktops'))
    : latest ? row('download', registered ? 'good' : '', registered ? t('system.51', { version: latest.version }) : t('system.52', { version: latest.version }), registered || ctx.serverDown?.() === true ? null : t('system.53'))
    : row('download', '', t('system.54'), t('system.55'));
  const failedRows = views.filter(({ view }) => view?.available && hostUpdateFailed(view))
    .map(({ d, view }) => row('alert', 'bad', t('system.56', { name: d.name }), hostUpdateCodeText[view.operation.code] ?? t('system.57'), [hostUpdateButton(ctx, d, 'secondary small')]));
  if (views.some(({ view }) => ['waiting', 'dispatched', 'accepted', 'downloading', 'verifying', 'installing'].includes(view?.operation?.status))) ctx.scheduleHostUpdatePoll();
  const batch = ctx.state.ui.hostBatch ? hostBatchPanel(ctx, ctx.state.ui.hostBatch, () => { ctx.state.ui.hostBatch = null; ctx.render(); }) : null;
  return [panel({ title: t('common.33'), className: 'settings-updates' }, el('div', { class: 'row-list' }, hostRow, failedRows, hostAutoRow(ctx))), batch];
}
// How many things 업데이트 can apply now: a newer server (0 or 1) and the
// desktops whose Host can be updated. The sidebar badge shows the sum.
export function updateCounts(ctx, serverVersion = null) {
  const hosts = ctx.state.data ? hostUpdateEligible(ctx).length : 0;
  return { server: serverVersion ? 1 : 0, hosts, total: (serverVersion ? 1 : 0) + hosts };
}
// 업데이트: the server first, then the Hosts.
export function updates(ctx) {
  // The server does not answer (app.js, the state of its banner "서버가 응답하지 않아요"): one steady line until it
  // answers again, instead of a read that fails every few seconds and a guide for an install of an unknown kind.
  if (ctx.serverDown?.() === true) return [ctx.pageHeader({ title: t('app.updatesPage'), actions: [disable(button(t('system.11'), () => {}, 'secondary', 'refresh'), t('system.serverDownHint'))] }),
    panel({ title: t('system.20'), className: 'server-current server-down' }, el('p', { role: 'status', class: 'panel-foot', 'data-server-down': '' }, el('span', { class: 'loading-dot is-inline', 'aria-hidden': 'true' }), t('system.serverDown'))),
    ...hostUpdates(ctx)];
  const server = serverUpdate(ctx);
  return [ctx.pageHeader({ title: t('app.updatesPage'), description: server.manual ? t('system.59') : null, actions: [server.check] }),
    ...server.body, ...hostUpdates(ctx)];
}

// Docker Compose: the exact commands for the verified newer release, run by the operator.
// A Docker server made with the install command updates with its own tool (multitap update: a backup, then
// the new release); the Compose commands are for a server whose Compose files are kept by hand.
function dockerSteps(update) {
  if (update.state !== 'available' || !Array.isArray(update.manual?.commands)) return null;
  return el('div', { class: 'docker-update' },
    el('h3', {}, t('system.61')),
    el('p', {}, t('system.dockerCliStep')),
    commandBox(el, button, 'sudo multitap update'),
    el('p', { class: 'field-hint' }, t('system.63')),
    // The same command sets up the helper (console-update-v1): from then on 업데이트 here applies it.
    el('p', { class: 'field-hint', 'data-console-once': '' }, t('system.dockerConsoleOnce')),
    el('details', {}, el('summary', {}, t('system.dockerComposeSummary')), el('p', {}, t('system.62')), ...update.manual.commands.map(command => commandBox(el, button, command))),
    Array.isArray(update.manual.sourceCommands) ? el('details', {}, el('summary', {}, t('system.64')), ...update.manual.sourceCommands.map(command => commandBox(el, button, command))) : null);
}

export const unlimitedExpiry = config => config.expirySource === 'proxmox' && config.accountExpiryKnown === true && config.tokenExpiresAt === null && config.accountExpiresAt === null;
// The raw form: a fingerprint is taken as Proxmox shows it, in either case.
function formInput(node) {
  return cleanInput(Object.fromEntries(new FormData(node)));
}
export function cleanInput(input) {
  if (typeof input.fingerprint === 'string') input.fingerprint = input.fingerprint.trim().toUpperCase();
  return input;
}
// Asks once, in the place of a question that is open already. The promise settles with what `run` did, or rejects when the
// dialog is closed without it; what fails while the dialog is still open is said there and can be tried again.
export function ask(ctx, title, text, label, run, { danger = true } = {}) {
  return new Promise((resolve, reject) => {
    const dialog = globalThis.document.querySelector('#modal');
    let running = false;
    ctx.modal(title, [], async () => {
      running = true;
      try { resolve(await run()); }
      catch (error) { running = false; if (!dialog?.open) reject(error); throw error; }
    }, { save: label, description: text, danger, reload: false });
    dialog?.addEventListener?.('close', () => { if (!running) reject(Object.assign(new Error(t('system.73')), { code: 'dialog_closed' })); }, { once: true });
  });
}
// (The total decides between one and many in English.)
export const addressFound = ({ found, total }) => t('system.addressFound', { count: total, found, total });
const missingReasons = { gone: t('system.missing.gone'), several: t('system.missing.several'), taken: t('system.missing.taken'), unread: t('system.missing.unread') };
// Saves the connection and names the one the page showed (`seen`), so that a change another administrator made meanwhile is
// not written over. At another address the server looks for the registered desktops first and saves nothing while some are
// missing: they are named here, and it is saved without them when the administrator says so. Without `confirm` it cannot be:
// another machine stands at the place of one of them there (wrongMachine, server/src/proxmox-address.mjs), and what to do
// first is said.
// `row` is the Proxmox that is changed (js/proxmoxes.js); none of them yet is the first setup.
export async function putProxmox(ctx, row, input, seen, confirmed = {}) {
  let result;
  try { result = await ctx.api(pvePath(row), 'PUT', { ...input, ...(seen.revision === undefined ? {} : { revision: seen.revision }), ...confirmed }); }
  catch (error) {
    const details = error.details;
    if (error.code !== 'proxmox_address_some_missing' || !Array.isArray(details?.missing)) throw error;
    if (!details.confirm) {
      const names = reason => { const list = details.missing.filter(row => row.reason === reason).map(row => row.name), first = list.slice(0, 5).join(', '); return list.length > 5 ? t('desktops.deleteNamesMore', { names: first, more: list.length - 5 }) : first; };
      const other = names('other'), off = names('off');
      throw Object.assign(new Error([...(other ? [t('system.blocked.other', { names: other })] : []), ...(off ? [t('system.blocked.off', { names: off })] : []), t('system.blocked.end')].join('\n')), { code: error.code });
    }
    const named = details.missing.slice(0, 10).map(({ name, reason }) => `${name} (${missingReasons[reason] ?? missingReasons.unread})`), more = details.missing.length - named.length;
    const text = [addressFound(details), ...named, ...(more > 0 ? [t('system.addressMore', { more })] : []), t('system.addressMissingText')].join('\n');
    return ask(ctx, t('system.addressMissing', { count: details.missing.length }), text, t('system.addressAnyway'), () => putProxmox(ctx, row, input, seen, { confirmMissing: details.confirm }));
  }
  const now = (Array.isArray(result?.proxmoxConnections) && row ? proxmoxOf(result, row.connection) : null) ?? result?.proxmox;
  if (now?.revision !== undefined) seen.revision = now.revision;
  return result;
}
async function saveProxmox(ctx, input, seen = {}, row = proxmoxes(ctx.state.data)[0]) {
  if (proxmoxChecking(ctx.state, row)) throw new Error(t('system.65'));
  const action = ctx.pageAction('proxmox-save');
  let saved = false;
  try {
    const put = await putProxmox(ctx, row, input, seen); action.check(); saved = true;
    ctx.state.pveLoaded = false; ctx.state.pveError = '';
    const inventory = await ctx.api('/inventory'); action.check(); ctx.state.data = inventory;
    const result = await ctx.syncProxmox(row?.connection ?? undefined); action.check();
    if (several(ctx.state.data)) {
      const now = proxmoxOf(ctx.state.data, row?.connection), bad = proxmoxFailure(ctx.state, now);
      if (bad) throw new Error(bad.text);
      ctx.notice(Number.isSafeInteger(put?.found) ? t('system.addressDone') + addressFound(put) : t('proxmoxes.checked', { name: nameOf(now) })); return;
    }
    // The first setup has no 토큰 갱신 and no 다시 연결 yet: nothing may send there.
    if (ctx.state.pveError) throw new Error((ctx.setupRequired?.() ? null : proxmoxFailure(ctx.state, proxmoxes(ctx.state.data)[0])?.text) ?? ctx.state.pveError);
    const checked = result ?? ctx.state.data?.proxmox, count = checked?.unavailableCount;
    if (checked?.state === 'error') throw new Error(ctx.setupRequired?.() ? messages[checked.errorCode] ?? t('common.37') : failureText(checked, checked.errorCode));
    if (Number.isSafeInteger(put?.found)) { ctx.notice(t('system.addressDone') + addressFound(put)); return; }
    // The check names the VMs it could not read by itself.
    if (!(Number.isSafeInteger(count) && count > 0)) ctx.notice(count === 0 ? t('system.67') : t('system.68'));
  } catch (error) {
    action.check();
    if (saved) throw new Error(t('system.69') + error.message);
    throw error;
  }
}
// Saving over a working connection asks once. Settings of another address may be another Proxmox's, pasted here by mistake: both
// addresses are named. Nothing else would stop it while no desktop is registered here.
const originOf = value => { try { return new URL(String(value).trim()).origin; } catch { return null; } };
function confirmOverwrite(ctx, row, input, run) {
  const many = several(ctx.state.data), now = originOf(row.endpoint), next = originOf(input.endpoint), other = now && next && now !== next;
  return ask(ctx, many ? t('proxmoxes.overwriteTitle', { name: nameOf(row) }) : t('system.71'), !many && !other ? t('system.70')
    : [t('proxmoxes.overwriteText'), other ? t('proxmoxes.overwriteOther', { now: row.endpoint, next }) : null].filter(Boolean).join('\n'), t('system.72'), run);
}
// With several of them a question says which Proxmox it is about.
const named = (ctx, row, title) => several(ctx.state.data) ? t('proxmoxes.titleOf', { name: nameOf(row), title }) : title;
// 주소 바꾸기: the same Proxmox under another address (it got another IP address, or another node of its cluster is used). The
// stored token goes along when the same certificate or CA answers there (tokenMoves); otherwise its secret is typed again.
function changeAddress(ctx, config) {
  if (proxmoxChecking(ctx.state, config)) { ctx.notice(t('system.65'), true); return; }
  const action = ctx.pageAction('proxmox-address'), seen = { revision: config.revision };
  ctx.modal(named(ctx, config, t('system.address')), [
    { name: 'endpoint', label: t('system.addressNew'), value: config.endpoint, placeholder: 'https://pve.example.com:8006' },
    ...(config.tokenMoves === false ? [{ name: 'secret', label: t('system.126'), type: 'password', max: 256, hint: t('system.addressSecret') }] : []),
  ], async input => {
    action.check();
    const endpoint = String(input.endpoint ?? '').trim();
    let same = false; try { same = new URL(endpoint).origin === config.endpoint; } catch { /* the server says what is wrong with it */ }
    if (same) throw new Error(t('system.addressSame'));
    try { await saveProxmox(ctx, { endpoint, tokenId: config.tokenId, ...(input.secret ? { secret: input.secret } : {}) }, seen, config); }
    catch (error) { throw error.code === 'proxmox_certificate_error' ? new Error(t('system.addressCertificate')) : error; }
  }, { save: t('system.address'), description: t('system.addressText'), reload: false });
}
function renewProxmox(ctx, config = proxmoxes(ctx.state.data)[0]) {
  if (proxmoxChecking(ctx.state, config)) { ctx.notice(t('system.74'), true); return; }
  const seen = { revision: config.revision };
  const action = ctx.pageAction('proxmox-renew');
  const command = renewalCommand(globalThis.location.origin, config.tokenId, config.endpoint, { allowInsecureHttp: globalThis.location.protocol === 'http:', sha256: scriptSha(ctx.state.data) });
  // A token of ours may not read its own expiry: Proxmox refuses that to it, always. Only a token made by hand without
  // privilege separation is told (`proxmox`); for every other one the block printed in the Shell is the one way the new date
  // gets here, so nothing is saved, asked or called renewed without it.
  const told = config.expirySource === 'proxmox';
  ctx.modal(named(ctx, config, t('system.75')), [
    // On another Proxmox the script finds no such account and changes nothing.
    { label: several(ctx.state.data) ? t('proxmoxes.renewWhere', { name: nameOf(config), endpoint: config.endpoint }) : t('system.76'), value: command, command: true, ...(several(ctx.state.data) ? { hint: t('proxmoxes.renewOnlyThere') } : {}) },
    { name: 'renewal', label: told ? t('system.renewalOptional') : t('system.77'), multiline: true, required: false, max: 32768, placeholder: t('system.78') },
  ], async input => {
    action.check();
    if (!told && !input.renewal.trim()) throw new Error(t('system.79'));
    if (proxmoxChecking(ctx.state, config)) throw new Error(t('system.65'));
    let saved = false;
    try {
      if (input.renewal.trim()) {
        const result = decodeRenewalBlock(input.renewal, config.tokenId);
        await putProxmox(ctx, config, { endpoint: config.endpoint, tokenId: config.tokenId, ca: config.ca || '', expiresAt: result.expiresAt }, seen);
        action.check(); saved = true;
      }
      await ctx.syncProxmox(config.connection ?? undefined); action.check();
      const many = several(ctx.state.data), result = many ? proxmoxOf(ctx.state.data, config.connection) ?? config : ctx.state.data.proxmox, bad = many ? proxmoxFailure(ctx.state, result) : null;
      if (bad) throw new Error(bad.text);
      if (ctx.state.pveError) throw new Error(proxmoxFailure(ctx.state, result)?.text ?? ctx.state.pveError);
      if (result.state === 'error') throw new Error(failureText(result, result.errorCode));
      if (!result.expiresAt && !unlimitedExpiry(result)) throw new Error(t('system.79'));
      // Proxmox tells the date of this one, and it is the one from when this dialog opened: nothing was renewed.
      if (!input.renewal.trim() && (result.expiresAt ?? null) === (config.expiresAt ?? null)) throw new Error(t('system.renewUnchangedF2'));
      ctx.notice(result.expirySource === 'proxmox' ? t('system.80') : t('system.81'));
    } catch (error) {
      action.check();
      if (saved) throw new Error(t('system.82') + error.message);
      throw error;
    }
  }, { save: t('system.83'), description: told ? t('system.renewText') : t('system.84') });
}
// 다시 연결: a new integration account and token made in the Proxmox Shell and
// pasted under ‘연결 설정 변경’, which this opens and brings into view. 토큰
// 갱신 only moves the expiry of the token the server holds; a token Proxmox
// refuses (removed or remade there, or brought by a backup from another
// server) is fixed only by connecting again.
function openReconnect(ctx, row) {
  // In the window of one of several it is a tab.
  if (ctx.state.route?.page === 'proxmox-server') { ctx.state.ui.detailTab = { key: 'proxmox:' + row.connection, tab: 'change' }; ctx.render({ refocus: { key: 'detail-tab:change' } }); return; }
  ctx.state.expanded?.set?.('pve-change', true);
  ctx.render();
  const node = globalThis.document.querySelector('details.pve-change');
  if (!node) return;
  node.setAttribute('open', '');
  node.scrollIntoView?.({ block: 'start' });
  node.querySelector('summary')?.focus?.();
}
// The integration account lacks VM.Console (an installation connected before
// the setup script granted it, or an account made by hand): the page says so
// where the account is shown, with the one command that adds it, and this
// asks Proxmox again once the command has run.
async function checkConsolePermission(ctx, row = proxmoxes(ctx.state.data)[0]) {
  const ui = ctx.state.ui;
  if (ui.consoleChecking) return;
  const action = ctx.pageAction('console-permission');
  ui.consoleChecking = true; ui.consoleCheck = ''; ui.consoleOf = row?.connection; ctx.render();
  try {
    const result = await ctx.api(pvePath(row, '/console-permission'), 'POST', {});
    action.check(); await (several(ctx.state.data) ? ctx.refresh({ sync: false }) : ctx.refresh()); action.check();
    if (result.granted) ctx.notice(t('system.85'));
    // What is still missing stays next to the command, not in a passing message.
    else ui.consoleCheck = t('system.86');
  } catch (error) { if (action.current()) ctx.notice(error.message, true); }
  finally { if (action.current()) { ui.consoleChecking = false; if (ctx.state.user) ctx.render(); } }
}

export function proxmox(ctx, route = {}) {
  if (several(ctx.state.data)) { const row = route.page === 'proxmox-server' ? proxmoxOf(ctx.state.data, Number(route.id)) : null; return [proxmoxList(ctx, route), row ? proxmoxWindow(ctx, row, connectionView(ctx, row)) : null]; }
  const only = proxmoxes(ctx.state.data)[0];
  const setup = ctx.setupRequired();
  // The first setup saves through the address without a number, as it always did.
  const view = connectionView(ctx, only && !setup ? only : { ...ctx.state.data.proxmox, connection: null });
  if (only?.off) return offPage(ctx, only, view);
  const result = [ctx.pageHeader({ title: t('common.10'), description: setup ? t('system.89') : null, actions: view.working ? [view.sync, view.renew, view.reconnect(), addProxmoxButton(ctx)] : view.configured ? [view.sync] : [] })];
  // The first setup in the order of its bar and of 홈 시작하기: the account, the server's address, Proxmox (this page).
  // The address step is ticked once the server has one (a Docker install made by the install command starts with it).
  if (setup) {
    const addressed = !!ctx.value?.('serverAccess')?.applied;
    result.push(el('ol', { class: 'onboarding-steps', 'aria-label': t('system.91') }, el('li', { class: 'complete' }, icon('check'), t('system.92')),
      el('li', { class: addressed ? 'complete' : '' }, addressed ? icon('check') : null, ctx.link(t('system.setupStepAccessF2'), 'server-access')),
      el('li', { class: 'current', 'aria-current': 'step' }, t('system.setupStepProxmoxF2'))));
  }
  result.push(...view.card);
  if (view.working) result.push(localPcOffer(ctx), el('details', { class: 'pve-disclosure pve-change', 'data-keep-open': 'pve-change', inert: view.busy }, el('summary', {}, t('system.135')), view.change));
  else result.push(...view.change);
  return result;
}
// One Proxmox (`config`): what there is to press, its card, and the two ways to give it new settings. The page shows them one
// under the other; the window of one of several (js/proxmox-list.js) has them in tabs.
function connectionView(ctx, config) {
  const state = ctx.state, setup = ctx.setupRequired(), many = several(state.data), busy = proxmoxChecking(state, config), still = busy || config.off === true, sha256 = scriptSha(state.data);
  const check = many ? () => ctx.syncProxmox(config.connection) : ctx.syncProxmox, own = many ? state.pveErrors.get(config.connection) : null;
  const pveError = many ? own?.text ?? '' : state.pveError, pveErrorCode = many ? own?.code ?? null : state.pveErrorCode;
  const sync = disable(button(busy ? t('common.86') : t('common.42'), check, 'secondary', 'refresh'), busy ? t('common.149') : !config.configured ? t('system.87') : null);
  const renew = disable(button(t('system.75'), () => renewProxmox(ctx, config), many ? 'secondary' : 'primary', 'key'), busy ? t('system.88') : null);
  const reconnect = () => disable(button(t('system.reconnect'), () => openReconnect(ctx, config), 'secondary', 'link'), busy ? t('common.149') : null);
  // `working`: a saved connection that has been checked at least once (the first setup ends with that check). Settings
  // saved during the first setup that never connected are still the first connection: the two steps stay open,
  // pasting again replaces them without the "바꾸기" confirmation, and there is no token to renew yet.
  const working = config.configured && !setup;
  // The connection this page shows: every save below names it (putProxmox).
  const seen = { revision: config.revision };
  const address = (label = t('system.address')) => disable(button(label, () => changeAddress(ctx, config), 'quiet', 'edit'), busy ? t('common.149') : null);
  const result = [];
  if (config.configured) {
    const expiry = config.expiresAt && Number.isFinite(Date.parse(config.expiresAt)) ? new Date(config.expiresAt) : null;
    const unlimited = unlimitedExpiry(config);
    const days = expiry ? Math.ceil((expiry.getTime() - Date.now()) / 86400000) : null;
    const status = config.off ? stateDot(t('proxmoxes.off'), 'muted') : busy ? stateDot(t('common.30'), 'blue') : pveError || config.state === 'error' ? stateDot(t('system.95'), 'red') : config.state === 'ok' ? config.vmAccess === 'some' ? stateDot(t('system.partial'), 'amber') : stateDot(t('system.96'), 'green') : stateDot(t('common.17'), 'amber');
    const item = (label, value, detail, tone = '') => el('div', { class: 'pve-detail' + (tone ? ' is-' + tone : '') }, el('span', {}, label), el('strong', {}, value), detail ? el('small', {}, detail) : null);
    // pve-health-v1: a Proxmox call refused on the certificate (power, Console,
    // status, not only this page's check) counts as this page's failure too.
    const refused = ['changed', 'expired', 'untrusted', 'clock'].includes(config.certificateFailure?.kind) ? config.certificateFailure.kind : null;
    const words = (code, text = messages[code] ?? t('common.37')) => working ? failureText(config, code, text) : text;
    const failure = (pveError ? words(pveErrorCode, pveError) : config.state === 'error' ? words(config.errorCode) : '') || (refused ? t('pveHealth.' + refused + 'Fix') : '');
    // A pinned connection (the setup script remembered the node's exact
    // certificate) fails on the certificate once Proxmox replaces it: say that,
    // and give the one command that makes a new connection setting.
    const failureCode = pveError ? pveErrorCode : config.state === 'error' ? config.errorCode : refused ? refused === 'clock' ? 'proxmox_clock_wrong' : 'proxmox_certificate_error' : null;
    const tokenRefused = working && failureCode === 'proxmox_permission_denied', tokenDue = tokenRefused && tokenPast(config) === true, blind = working && failureCode === 'proxmox_audit_missing';
    // Sealed with a key this server does not have: nothing of it can be used again, only connecting anew helps.
    const unreadable = working && failureCode === 'proxmox_settings_unreadable';
    const unanswered = working && ['proxmox_unreachable', 'proxmox_request_failed'].includes(failureCode);
    // One of two clocks (proxmox-health.mjs `clock`), not a certificate somebody has to renew.
    const clock = failureCode === 'proxmox_clock_wrong';
    let pinCommand = null;
    if (config.fingerprint && failureCode === 'proxmox_certificate_error') try { pinCommand = enrollmentCommand(globalThis.location.origin, { allowInsecureHttp: globalThis.location.protocol === 'http:', sha256 }); } catch { /* the plain line below */ }
    // Past its date: renew it in Proxmox first, then the same command.
    const pinExpired = refused === 'expired';
    const failureAlert = !failure || still ? null : config.fingerprint && failureCode === 'proxmox_certificate_error'
      ? el('div', { class: 'inline-alert is-error pin-changed-alert', role: 'alert' }, icon('alert'), el('div', {}, el('strong', {}, pinExpired ? t('pveHealth.expired') : t('system.97')),
          el('span', {}, t(pinExpired ? 'pveHealth.expiredPinned' : 'system.98', { place: many ? t('proxmoxes.settingsTab') : t('system.changePlace') })),
          pinCommand ? commandBox(el, button, pinCommand) : null), button(t('common.32'), check, 'quiet', 'refresh'))
      : el('div', { class: 'inline-alert is-error', role: 'alert' }, icon('alert'), el('div', {}, el('strong', {}, clock ? t('pveHealth.clock') : refused && failureCode === 'proxmox_certificate_error' && !pveError && config.state !== 'error' ? t('pveHealth.' + refused) : t('system.99')), el('span', {}, clock ? t('pveHealth.clockFix') : failure),
          // A refused token: renewing keeps the token Proxmox refuses, connecting again replaces it. One past its date is renewed first.
          tokenRefused ? el('small', { class: 'pve-reconnect-hint' }, tokenDue ? t('proxmoxes.expiredHint') : t('system.reconnectHint')) : null),
        button(t('common.32'), check, 'quiet', 'refresh'), tokenDue ? disable(button(t('system.75'), () => renewProxmox(ctx, config), 'secondary', 'key'), busy ? t('system.88') : null) : null, tokenRefused || blind || unreadable ? reconnect() : null, unanswered ? address() : null);
    // The pinned certificate's own expiry (pve-health-v1), next to the token's.
    const pinExpiry = config.pinnedCertificate?.expiresAt && Number.isFinite(Date.parse(config.pinnedCertificate.expiresAt)) ? new Date(config.pinnedCertificate.expiresAt) : null;
    const pinDays = pinExpiry ? Math.ceil((pinExpiry.getTime() - Date.now()) / 86400000) : null;
    // VM.Console: granted by the setup script from the start. Missing only on an
    // older connection or an account made by hand; then one line and one command.
    const consoleMissing = config.consolePrivilege === 'missing', consoleHere = state.ui?.consoleOf === undefined || state.ui.consoleOf === config.connection, consoleChecking = state.ui?.consoleChecking === true;
    let consoleCommand = null;
    if (consoleMissing && dedicatedIdentity(config.tokenId)) try { consoleCommand = enableConsoleCommand(globalThis.location.origin, config.tokenId, { allowInsecureHttp: globalThis.location.protocol === 'http:', sha256 }); } catch { /* no command for this address: the manual line below */ }
    result.push(el('section', { class: 'panel pve-connection-card' },
      el('div', { class: 'panel-head' }, el('div', { class: 'pve-identity' }, el('span', { class: 'connection-icon' }, icon('cube')), el('div', {}, el('h2', {}, 'Proxmox VE'), el('p', {}, config.endpoint))), status, working && !unanswered && !unreadable && !config.off ? address() : null),
      failureAlert,
      // What the token may not do (proxmox-access.mjs); only an account made by hand lacks it.
      working && !failure && !still && config.vmAccess === 'some' ? el('div', { class: 'inline-alert is-warn', role: 'status' }, icon('alert'), el('div', {}, el('strong', {}, t('system.someVms')), el('span', {}, t('system.someVmsText'))), reconnect()) : null,
      working && !failure && !still && config.powerPrivilege === 'missing' ? el('div', { class: 'inline-alert is-warn', role: 'status' }, icon('alert'), el('div', {}, el('strong', {}, t('system.powerMissing')), el('span', {}, t('system.powerMissingText'))), reconnect()) : null,
      config.agentPrivilegeMissing && !still ? el('div', { class: 'inline-alert is-warn', role: 'status' }, icon('alert'), el('div', {}, el('strong', {}, t('system.100')), el('span', {}, t('system.101')), commandBox(el, button, renewalCommand(globalThis.location.origin, config.tokenId, config.endpoint, { allowInsecureHttp: globalThis.location.protocol === 'http:', sha256 })))) : null,
      consoleMissing && !still ? el('div', { class: 'inline-alert is-warn console-permission-alert', role: 'status' }, icon('alert'), el('div', {}, el('strong', {}, t('system.102')),
        el('span', {}, consoleCommand ? t('system.103') : t('system.104')),
        consoleCommand ? commandBox(el, button, consoleCommand) : null,
        consoleHere && state.ui?.consoleCheck ? el('small', { class: 'is-error', role: 'alert' }, state.ui.consoleCheck) : null),
        disable(button(consoleChecking ? t('common.86') : t('system.105'), () => checkConsolePermission(ctx, config), 'secondary', 'refresh'), consoleChecking ? t('system.106') : null)) : null,
      el('div', { class: 'pve-details' }, item(t('system.107'), config.userId || String(config.tokenId ?? '').split('!')[0] || t('common.17'), config.tokenId), item(t('system.108'), config.checkedAt ? date(config.checkedAt) : t('common.17'), config.state === 'error' ? config.checkedAt ? t('system.lastAnswer') : null : config.vmCount !== null && config.vmCount !== undefined ? t('system.109', { vmCount: config.vmCount }) : null),
        item(t('system.110'), unlimited ? t('system.111') : days === null ? t('common.17') : days <= 0 ? t('proxmoxes.tokenPast') : t('system.112', { days }), expiry ? t('system.113', { date: date(expiry) }) : unlimited ? t('system.114') : t('system.115'), days !== null && days <= 7 ? 'warn' : ''),
        pinExpiry ? item(t('pveHealth.detail'), pinDays <= 0 ? t('common.113') : t('system.112', { days: pinDays }), t('system.113', { date: date(pinExpiry) }), pinDays <= 30 ? 'warn' : '') : null,
        item(t('system.116'), config.consolePrivilege === 'granted' ? t('common.117') : consoleMissing ? t('common.36') : t('common.17'), consoleMissing ? t('system.117') : config.consolePrivilege === 'granted' ? t('system.118') : t('system.119'), consoleMissing ? 'warn' : '')),
      el('div', { class: 'pve-card-footer' }, el('small', {}, config.expirySource === 'proxmox' ? t('system.120') : expiry ? t('system.121') : t('system.122')), setup || many ? null : ctx.link(t('system.123'), 'desktops', null, { class: 'button quiet' }))));
  }
  const field = (label, name, value, placeholder, type = 'text') => el('label', {}, label, el('input', { name, type, value: value || '', placeholder, required: type !== 'password' || !config.configured, autocomplete: type === 'password' ? 'new-password' : 'off', maxlength: name === 'secret' ? 256 : 200 }));
  const form = el('form', { class: 'pve-raw-form', onsubmit: async event => {
    event.preventDefault(); const action = ctx.pageAction('proxmox-form'), submit = event.target.querySelector('button[type=submit]');
    if (working) {
      const node = event.target, input = formInput(node);
      try { await confirmOverwrite(ctx, config, input, () => saveProxmox(ctx, input, seen, config)); node.reset(); }
      catch (error) { if (error.code !== 'dialog_closed' && action.current()) ctx.notice(error.message, true); }
      return;
    }
    submit.disabled = true;
    try { await saveProxmox(ctx, formInput(event.target), seen, config); action.check(); event.target.reset(); }
    catch (error) { if (action.current() && error.code !== 'admin_session_changed') ctx.notice(error.message, true); }
    finally { if (action.current()) submit.disabled = false; }
  } }, el('div', { class: 'form-grid' }, field(t('system.124'), 'endpoint', config.endpoint, 'https://pve.example.com:8006'), field(t('system.125'), 'tokenId', config.tokenId, 'multitap@pve!broker')), field(t('system.126'), 'secret', '', config.configured ? t('system.127') : t('system.128'), 'password'), el('label', {}, t('system.129'), el('textarea', { name: 'ca', placeholder: '-----BEGIN CERTIFICATE-----', maxlength: 16000 }, config.ca || '')), el('label', {}, t('system.130'), el('input', { name: 'fingerprint', type: 'text', value: config.fingerprint || '', placeholder: t('system.131'), autocomplete: 'off', spellcheck: 'false', maxlength: 95 }), el('small', {}, t('system.132'))), el('button', { type: 'submit', class: 'primary' }, t('system.133')));
  const shell = createShellSetup(el, button, input => working ? confirmOverwrite(ctx, config, input, () => saveProxmox(ctx, input, seen, config)) : saveProxmox(ctx, input, seen, config), { sha256 });
  const raw = el('details', { class: 'pve-disclosure' }, el('summary', {}, t('system.134')), form);
  return { configured: config.configured, working, busy, sync, renew, reconnect, card: result, change: [shell, raw] };
}

const protections = [
  [t('system.136'), t('system.protectSignIn'), t('system.137')],
  [t('system.138'), t('system.protectForgery'), t('system.139')],
  [t('system.140'), t('system.protectContent'), t('system.141')],
  [t('system.142'), t('system.protectSecrets'), t('system.143')],
  [t('system.144'), t('system.protectDiagnostics'), t('system.145')],
];
// Display only the broker's complete, canonical transport profile. The URL used
// to open this console is not evidence of the configured client address.
function clientTransport(info) {
  const transport = info?.transport;
  if (!transport || typeof transport !== 'object' || Array.isArray(transport) ||
      Object.keys(transport).sort().join(',') !== 'allowInsecureHttp,directTls,protocol,publicOrigin,scheme' ||
      transport.protocol !== 'broker-transport-v1' || !['http', 'https'].includes(transport.scheme) ||
      typeof transport.directTls !== 'boolean' || typeof transport.allowInsecureHttp !== 'boolean' ||
      typeof transport.publicOrigin !== 'string' || transport.publicOrigin.length > 512 ||
      /[\s\x00-\x20\x7f\\@?#%]/u.test(transport.publicOrigin) ||
      (transport.scheme === 'http' ? !transport.allowInsecureHttp || transport.directTls : transport.allowInsecureHttp)) return null;
  try {
    const url = new URL(transport.publicOrigin);
    if (url.protocol !== transport.scheme + ':' || url.origin !== transport.publicOrigin || !url.hostname || url.port === '0') return null;
    return { ...transport, port: url.port || (transport.scheme === 'https' ? '443' : '80') };
  } catch { return null; }
}


// 서버 정보: the address, version and deployment of this server, and the
// protections it always applies.
export function serverInformation(ctx) {
  const info = ctx.state.serverInfo, servers = proxmoxes(ctx.state.data);
  const transport = clientTransport(info), consoleOrigin = globalThis.location.origin;
  // 서버 다시 시작: only where the server says ending it starts it again (a Docker Compose install without an updater).
  const restarting = !!ctx.state.serverRestart;
  const restart = info?.restart?.supported === true || restarting ? disable(button(t('system.restart'), ctx.restartServer, 'secondary', 'refresh', { 'data-server-restart': '' }), restarting ? t('system.restarting') : null) : null;
  return [ctx.pageHeader({ title: t('common.14') }),
    panel({ title: t('system.147'), className: 'server-facts', actions: [restart, ctx.link(t('system.148'), 'updates', null, { class: 'button quiet' })].filter(Boolean) },
      restarting ? el('p', { role: 'status', class: 'field-hint server-restarting', 'data-server-restarting': '' }, el('span', { class: 'loading-dot is-inline', 'aria-hidden': 'true' }), t('system.restarting')) : null, facts([
      [t('system.149'), transport ? el('span', { class: 'mono-value' }, transport.publicOrigin) : ctx.state.serverInfoLoading ? t('common.30') : t('common.17'), transport ? t('system.transport', { scheme: transport.scheme === 'http' ? t('system.25') : t('system.150'), port: transport.port }) : t('system.153')],
      consoleOrigin !== transport?.publicOrigin ? [t('system.154'), el('span', { class: 'mono-value', title: t('system.155') }, consoleOrigin)] : null,
      [t('system.156'), info?.version ? el('span', { class: 'mono-value' }, info.version) : ctx.state.serverInfoLoading ? t('common.30') : t('common.17')],
      [t('system.22'), deploymentLabels[info?.deployment?.kind ?? 'unknown']],
      [t('system.157'), info ? (info.update.feedConfigured ? t('system.96') : t('system.158')) : t('common.17')],
      ['Proxmox', servers.length > 1 ? shortNames(servers.map(nameOf)) : servers.length ? servers[0].endpoint : t('system.158'), servers.length ? ctx.link(t('common.10'), 'proxmox') : null],
    ])),
    panel({ title: t('system.159'), className: 'server-protections' },
      facts(protections.map(([title, value, text]) => [title, el('span', { title: text }, value)])),
      el('details', { class: 'protection-more', 'data-keep-open': 'server-protections' }, el('summary', {}, t('common.80')),
        el('ul', { class: 'protection-list' }, protections.map(([title, , text]) => el('li', {}, el('strong', {}, title), ' ', text))))),
    healthLine(ctx)];
}

// What this server and its admin console ship, each with its original text.
// The ws version must match server/package.json (a test reads both).
export const serverOpenSource = [
  [t('system.161'), 'AGPL-3.0', '/admin/licenses/Multitap-AGPL-3.0.txt', null],
  ['Node.js', t('system.162'), '/admin/licenses/nodejs-LICENSE.txt', t('system.163')],
  ['ws', 'MIT', '/admin/licenses/ws-LICENSE.txt', '8.22.0 · WebSocket'],
  ['noVNC', t('system.164'), '/admin/licenses/noVNC-LICENSE.txt', t('system.165')],
  ['Pretendard', 'SIL OFL 1.1', '/admin/fonts/LICENSE.txt', t('system.166')],
  [t('system.167'), 'GFDL 1.3', '/admin/help/LICENSE-proxmox.txt', t('system.168')],
];

// 오픈소스 라이선스: every component with a link to its original text.
export function licenses(ctx) {
  const info = ctx.state.serverInfo;
  const row = ([name, license, href, detail]) => [name,
    el('a', { href, target: '_blank', rel: 'noopener' }, license),
    detail ?? (info?.version ? t('common.34') + info.version : null)];
  return [ctx.pageHeader({ title: t('common.15') }),
    panel({ title: t('system.170'), count: serverOpenSource.length, className: 'server-licenses' }, facts(serverOpenSource.map(row)),
      el('p', { class: 'field-hint' }, t('system.171')))];
}
