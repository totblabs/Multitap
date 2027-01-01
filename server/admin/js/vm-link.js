// A desktop and its VM in Proxmox: a local PC that turns out to be a VM of a connected Proxmox ("Proxmox에 연결하기"), a desktop
// looked for in every Proxmox ("Proxmox에서 찾기"), and the way back ("로컬 PC로 남기기"). Names, assignments and permissions
// stay in all three. The server decides (vm-link.mjs); this page never links by itself, and says of every desktop
// what happened to it.
import { el, icon, button, stateDot, disable, loadingState, errorState } from './dom.js';
import { messages } from './labels.js';
import { localPc } from './hosts.js';
import { whoBox } from './desktops.js';
import { announceFirst, announcements } from './notices.js';
import { proxmoxes, several, proxmoxOf, nameOf, connectionName, placeText, shortNames, notSearched, vmGone, vmCandidates } from './proxmoxes.js';
import { t } from './i18n.js';

const accountsOn = (ctx, id) => [...new Set((ctx.value('sessions')?.sessions ?? []).filter(session => session.desktopId === id).map(session => session.account).filter(Boolean))];
// 먼저 알리기 for one desktop somebody is on.
const tellFirst = (ctx, desktop, people) => announceFirst(ctx, { audience: { target: { kind: 'desktop', desktopIds: [desktop.id] }, people }, text: announcements.relink(desktop.name) });

// "로컬 PC 가운데 2대는 본사의 VM이에요", with its button: on 홈, on Proxmox 연결 and in the window of that Proxmox. Nothing while
// no check has found one.
export function offered(ctx, connection = null) {
  const rows = vmCandidates(ctx.state).filter(row => row.places.some(place => !place.copy && (connection === null || place.connection === connection)));
  if (!rows.length) return null;
  const data = ctx.state.data, found = new Set(rows.flatMap(row => row.places.filter(place => !place.copy).map(place => place.connection)));
  const at = proxmoxes(data).map(row => row.connection).filter(n => found.has(n) && (connection === null || n === connection));
  const title = several(data) ? t('vmLink.offerAt', { count: rows.length, name: shortNames(at.map(n => connectionName(data, n))) }) : t('vmLink.offer', { count: rows.length });
  return { rows, title, text: t('vmLink.offerText'), open: () => linkLocalPcs(ctx, connection) };
}
export function localPcOffer(ctx, connection = null) {
  const offer = offered(ctx, connection);
  return offer ? el('div', { class: 'inline-alert pve-offer', role: 'status' }, icon('link'), el('div', {}, el('strong', {}, offer.title), el('span', {}, offer.text)), button(t('vmLink.link'), offer.open, 'primary', null, { 'data-focus': 'link-vms' })) : null;
}

// One desktop in the dialog. `place` is the VM it would become; null while there are several to choose from. `unread`: the
// Proxmox servers the same search did not read, or not completely.
function rowOf(candidate, { except = null, unread = [] } = {}) {
  const places = candidate.places.filter(place => except === null || place.connection !== except), usable = places.filter(place => !place.copy);
  const row = { id: candidate.desktopId, name: candidate.name, kind: candidate.kind, conn: candidate.conn ?? null, vmid: candidate.vmid ?? null, old: candidate.old ?? null, online: candidate.online === true, places, usable, place: usable.length === 1 ? usable[0] : null, flags: {}, phase: 'ask', code: null, error: null, details: null };
  const one = row.place;
  if (!usable.length) row.code = places.length ? 'vm_is_copy' : 'vm_not_found';
  else if (!one) row.code = 'pick';
  else if (one.current) row.code = 'here';
  else if (one.takenBy) { row.code = 'vm_already_registered'; row.details = one.takenBy; }
  else if (candidate.ready) row.phase = 'ready';
  else if (one.status !== 'running') row.code = one.status === 'stopped' ? 'vm_off_confirmation_required' : 'unknown';
  // It runs, and so does its Host: what is left to ask about is another one like it that is off, or one that was not read.
  else row.code = !row.online ? 'silent' : places.length > 1 && !unread.some(other => other.connection === one.connection) ? 'copy_elsewhere' : 'partly';
  return row;
}
// Opens the dialog over `rows`. The ones that need no question go together in one press; every other one has its reason
// and a button of its own, and one that fails keeps none of the others. `then` runs when the only row is done.
function linkDialog(ctx, { title, description, rows = [], load = null, unread = [], except = null, empty = null, then = null }) {
  const holder = el('div', { class: 'link-rows', 'aria-live': 'polite' }), data = () => ctx.state.data, action = ctx.pageAction('vm-link');
  let loading = !!load, failure = null, together = false;
  const show = () => { if (ctx.modalCurrent(revision)) draw(); };
  const request = async (row, extra = {}) => {
    Object.assign(row.flags, extra); row.phase = 'busy'; show();
    try {
      const { connection, node, vmid } = row.place;
      await ctx.api('/desktops/' + encodeURIComponent(row.id) + '/link-vm', 'POST', { connection, node, vmid, ...row.flags });
      row.phase = 'done'; for (const kept of ctx.state.localPcs?.keys?.() ?? []) ctx.state.localPcs.set(kept, ctx.state.localPcs.get(kept).filter(candidate => candidate.desktopId !== row.id));
    } catch (error) {
      if (error.code === 'admin_session_changed') throw error;
      row.phase = 'ask'; row.code = error.code ?? 'failed'; row.error = error.message; row.details = error.details ?? null; row.said = null;
    }
    show();
  };
  // The list is read again once what was pressed is over, so a desktop is linked before its new state is asked.
  const after = async () => { action.check(); await Promise.all([ctx.load('hosts', { force: true }), ctx.refresh({ sync: false })]); action.check(); show(); };
  const send = async (list, extra = {}) => {
    for (const row of list) { await request(row, extra); action.check(); }
    const done = list.filter(row => row.phase === 'done');
    if (!done.length) return;
    await after();
    // Alone it closes the dialog; with others the results stay in it, and are said only to somebody who closed it meanwhile.
    const open = ctx.modalCurrent(revision);
    if (rows.length > 1) { if (!open) ctx.notice(t('vmLink.linkedSome', { total: list.length, done: done.length }), done.length < list.length); return; }
    if (open && then) then(); else if (open) await ctx.submitModal(revision, async () => {});
    // The VM it was before may still be there: turned on, it would be the same Windows twice. That stays until it is read.
    const [{ name, old, swapped, place }] = done, linked = t('vmLink.linked', { name });
    if (old && !swapped && !place.current) ctx.notice([linked, t('vmLink.oldVm', { name: old })].join('\n'), false, { label: t('common.21'), run: () => ctx.notice('') }); else ctx.notice(linked);
  };
  // One press at a time: `wrap` may wait for a notice first (먼저 알리기), whose 취소 is no failure.
  const press = async run => {
    if (together) return;
    together = true; show();
    try { await run(); }
    catch (error) { if (action.current() && !['admin_session_changed', 'announce_cancelled'].includes(error.code)) ctx.notice(error.message, true); }
    finally { together = false; show(); }
  };
  const act = (row, label, extra = {}, cls = 'secondary small', wrap = run => run) => disable(button(label, () => void press(wrap(() => send([row], extra))), cls), together ? t('vmLink.busy') : null);
  // Why a desktop is not simply linked, and what can be done about it: [text, control, more].
  const asked = row => {
    const go = (label = t('vmLink.linkOne')) => act(row, label), at = row.place;
    if (row.code === 'pick') return [t('vmLink.several'), null];
    if (row.code === 'picked') return [t('vmLink.picked'), go()];
    if (row.code === 'vm_is_copy') return [t('vmLink.copy'), null];
    if (row.code === 'vm_not_found' && !at) return [t('vmLink.nowhere'), null];
    if (row.code === 'vm_already_registered' && row.details?.id) {
      const { id, same } = row.details, other = row.details.name ?? id, swaps = row.kind === 'vm' && row.conn === at?.connection;
      // Under this number stands another machine's desktop. Within one Proxmox the two may have changed their numbers, and
      // then both go together; the server looks whether the other VM runs at the number this one leaves.
      if (same === false) return [row.flags.joinInto === undefined && swaps ? t('vmLink.swapRefused', { other, vmid: row.vmid }) : t('vmLink.takenOther', { other }), null, null, true];
      if (swaps && same !== true) return [t('vmLink.swap', { other, name: row.name }), act(row, t('vmLink.swapOne'), {}, 'secondary small', run => () => { row.swapped = true; return run(); })];
      return [t('vmLink.taken', { other, name: row.name }), act(row, t('vmLink.join'), { joinInto: id })];
    }
    if (row.code === 'vm_off_confirmation_required') return [t('vmLink.off', { name: row.name }), act(row, t('vmLink.linkOne'), { confirmOff: true })];
    if (row.code === 'desktop_in_use') {
      const account = row.details?.account ?? accountsOn(ctx, row.id)[0] ?? null;
      // Kept over a redraw: its countdown runs in it.
      row.said ??= tellFirst(ctx, row, accountsOn(ctx, row.id).length || 1);
      return [account ? t('vmLink.inUse', { account }) : t('vmLink.inUseSomebody'), act(row, t('vmLink.cut'), { endSessions: true }, 'danger small', row.said?.wrap), row.said?.node ?? null];
    }
    if (row.code === 'silent') return [t('vmLink.silent'), go()];
    if (row.code === 'unknown') return [t('vmLink.unknown'), go()];
    if (row.code === 'copy_elsewhere') return [t('vmLink.copyElsewhere', { places: row.places.filter(place => place.copy).map(place => placeText(data(), place)).join(', ') }), go()];
    if (row.code === 'partly') return [t('vmLink.partly', { name: several(data()) ? connectionName(data(), at.connection) : 'Proxmox' }), go()];
    return [row.error ?? t('vmLink.nowhere'), go(t('common.41')), null, true];
  };
  // The places to choose from stay while the dialog asks, whatever was answered about one of them. What was said yes to was
  // said about that place only.
  const pick = row => row.usable.length < 2 ? null : el('select', { 'aria-label': t('vmLink.pick'), 'data-pick': row.id, onchange: event => {
    const index = event.target.value === '' ? -1 : Number(event.target.value), place = row.usable[index] ?? null;
    Object.assign(row, { place, code: !place ? 'pick' : place.takenBy ? 'vm_already_registered' : 'picked', details: place?.takenBy ?? null, flags: {}, error: null, said: null, swapped: false }); show();
    // Drawn anew, it has the focus again: the arrow keys choose on.
    [...holder.querySelectorAll('[data-pick]')].find(node => node.getAttribute('data-pick') === row.id)?.focus?.();
  } }, el('option', { value: '', selected: !row.place }, t('hosts.samePick')), row.usable.map((place, index) => el('option', { value: String(index), selected: place === row.place }, `${placeText(data(), place)}${place.current ? t('vmLink.hereMark') : ''}${place.status === 'stopped' ? t('vmLink.offMark') : ''}`)));
  const line = row => {
    const picker = row.phase === 'ask' ? pick(row) : null, where = row.place && !picker ? placeText(data(), row.place) : null, ready = row.phase === 'ready', [text, control, more, bad] = row.phase === 'ask' ? asked(row) : [];
    return el('li', { class: 'link-row', 'data-link': row.id, 'data-phase': row.phase },
      el('div', { class: 'row-line' }, el('div', { class: 'row-text' }, el('strong', {}, row.name), where ? el('small', {}, where) : null),
        row.phase === 'busy' ? el('div', { class: 'row-actions' }, stateDot(t('vmLink.linking'), 'blue')) : row.phase === 'done' ? el('div', { class: 'row-actions' }, stateDot(t('vmLink.done'), 'green')) : control ? el('div', { class: 'row-actions' }, control) : null),
      picker ? el('div', { class: 'link-more' }, disable(picker, together ? t('vmLink.busy') : null)) : null,
      text ? el('p', { class: 'link-why' + (bad ? ' is-error' : ''), role: bad ? 'alert' : null }, text) : null, more ? el('div', { class: 'link-more' }, more) : null,
      (ready || row.phase === 'ask') && row.place?.consoleReady === false ? el('p', { class: 'link-why' }, t('vmLink.noConsole')) : null);
  };
  function draw() {
    // One that a row speaks of already is not named again below.
    const told = new Set(rows.filter(row => row.phase === 'ask' && row.code === 'partly').map(row => row.place.connection)), missed = unread.filter(other => !told.has(other.connection));
    const ready = rows.filter(row => row.phase === 'ready'), easy = rows.filter(row => row.easy), rest = rows.filter(row => !row.easy);
    holder.replaceChildren(...[
      loading ? loadingState(t('vmLink.searching'), t('vmLink.searchingText')) : failure ? errorState(t('vmLink.searchFailed'), failure, () => void read()) : null,
      easy.length ? el('section', { class: 'link-group' }, rest.length ? el('h3', {}, t('vmLink.easy', { count: easy.length })) : null, el('ul', { class: 'row-list' }, easy.map(line)),
        ready.length ? el('div', { class: 'actions' }, disable(button(ready.length > 1 ? t('vmLink.linkMany', { count: ready.length }) : t('vmLink.link'), () => void press(() => send(ready)), 'primary', null, { 'data-link-all': '' }), together ? t('vmLink.busy') : null)) : null) : null,
      rest.length ? el('section', { class: 'link-group' }, easy.length ? el('h3', {}, t('vmLink.asking', { count: rest.length })) : null, el('ul', { class: 'row-list' }, rest.map(line))) : null,
      !loading && !failure && !rows.length ? empty?.(unread) ?? el('p', { class: 'panel-empty' }, t('vmLink.nowhere')) : null,
      ...[missed.length ? unreadText(data(), missed, rows.flatMap(row => row.places.map(place => place.connection))) : null, !loading && !failure && !rows.length ? notSearched(data(), except) : null].filter(Boolean).map(line => el('p', { class: 'note' }, icon('info'), el('span', {}, line)))].filter(Boolean));
  }
  async function read() {
    loading = true; failure = null; show();
    try { const found = await load(); action.check(); rows = found.rows; unread = found.unread; }
    catch (error) { if (!action.current() || error.code === 'admin_session_changed') return; failure = error.message; }
    loading = false; mark(); show();
  }
  // Which group a row is in does not change while the dialog is open: a refused one stays beside the ones that went with it.
  const mark = () => { for (const row of rows) row.easy = row.phase === 'ready'; };
  mark();
  const revision = ctx.modal(title, [{ node: holder }], async () => {}, { info: true, save: t('common.31'), size: 'wide', reload: false, description });
  draw(); if (load) void read();
  return revision;
}
// "지점 서버는 읽지 못했어요.": what was not looked through, by name. One that answered with a part of its VMs, or whose token
// sees only some and the VM was `found` there, was read, only not all of it.
const partly = (row, found = []) => row.errorCode === 'proxmox_lookup_incomplete' || row.errorCode === 'proxmox_permission_denied' && found.includes(row.connection);
export const unreadText = (data, unread, found = []) => {
  const names = rows => shortNames(rows.map(row => row.name || connectionName(data, row.connection)));
  const none = unread.filter(row => !partly(row, found)), some = unread.filter(row => partly(row, found));
  return [none.length ? t('vmLink.notRead', { names: names(none) }) : null, some.length ? t('vmLink.partRead', { names: names(some) }) : null].filter(Boolean).join(' ');
};

function linkLocalPcs(ctx, connection) {
  const unread = ctx.value('vmCandidates')?.unread ?? [], rows = (offered(ctx, connection)?.rows ?? []).map(row => rowOf(row, { unread }));
  if (rows.length) linkDialog(ctx, { title: t('vmLink.link'), description: t('vmLink.text'), rows, unread });
}
// "Proxmox에서 찾기", wherever it stands.
export const findButton = (ctx, desktop, cls = 'secondary small') => button(t('vmLink.find'), () => findInProxmox(ctx, desktop), cls, null, { 'data-find': desktop.id });
// One desktop, looked for in every Proxmox now. `except`: the Proxmox it is leaving, which is neither searched nor missed.
export function findInProxmox(ctx, desktop, { except = null, then = null } = {}) {
  const vm = desktop.kind !== 'pc', old = vm && !vmGone(desktop) ? several(ctx.state.data) ? connectionName(ctx.state.data, desktop.pve_conn) : 'Proxmox' : null;
  let here = false, off = false;
  linkDialog(ctx, { title: t('proxmoxes.titleOf', { name: desktop.name, title: t('vmLink.find') }), description: t(vm ? 'vmLink.textVm' : 'vmLink.text'), except, then,
    load: async () => {
      const found = await ctx.api('/desktops/vm-candidates?id=' + encodeURIComponent(desktop.id)), unread = (found.unread ?? []).filter(row => row.connection !== except);
      const mine = (found.candidates ?? []).filter(candidate => candidate.desktopId === desktop.id).map(candidate => rowOf({ ...candidate, name: desktop.name, conn: desktop.pve_conn, vmid: desktop.pve_vmid, old }, { except, unread }));
      // Found only where the desktop stands already: there is nothing to link. `off`: its own VM is off while its Host is on, and
      // no other was found, so it is the one that runs that is missing.
      here = mine.some(row => row.code === 'here'); off = mine.some(row => row.places.length > 0 && row.places.every(place => place.copy && place.current));
      return { rows: mine.filter(row => row.places.length && row.code !== 'here' && !row.places.every(place => place.copy && place.current)), unread };
    },
    empty: unread => here ? el('div', { class: 'empty compact' }, el('strong', {}, t('vmLink.here')), el('p', {}, t('vmLink.hereText')))
      : el('div', { class: 'empty compact' }, el('strong', {}, t(off ? 'vmLink.nowhereRuns' : 'vmLink.nowhere')), el('p', {}, t(unread.length ? unread.every(row => partly(row)) ? 'vmLink.nowherePart' : 'vmLink.nowhereUnread' : off ? 'vmLink.nowhereRunsText' : except !== null ? 'vmLink.nowhereOther' : vm ? 'vmLink.nowhereVm' : 'vmLink.nowherePc')),
        // The Proxmox it stands on is going: it can stay without one, whatever the others could not say.
        vm && (except !== null || !unread.length) ? button(t('vmLink.keep'), () => keepAsPc(ctx, desktop, { then }), 'secondary') : null) });
}
// 로컬 PC로 남기기: the desktop goes on without Proxmox. Nothing is asked of Proxmox, which may be gone.
export function keepAsPc(ctx, desktop, { then = null, account = null } = {}) {
  const people = accountsOn(ctx, desktop.id), busy = people.length > 0 || account !== null, named = people.length ? people : account ? [account] : [];
  const announce = busy ? tellFirst(ctx, desktop, named.length || 1) : null, action = ctx.pageAction('to-local-pc:' + desktop.id);
  const run = async () => {
    try { await ctx.api('/desktops/' + encodeURIComponent(desktop.id) + '/to-local-pc', 'POST', { confirm: true, ...(busy ? { endSessions: true } : {}) }); }
    catch (error) {
      // Somebody connected since the list was read: asked again with the name.
      if (error.code === 'desktop_in_use' && !busy) { action.check(); keepAsPc(ctx, desktop, { then, account: error.details?.account ?? '' }); return; }
      throw error;
    }
    action.check(); await Promise.all([ctx.load('hosts', { force: true }), ctx.refresh({ sync: false })]); action.check();
    ctx.notice(t('vmLink.kept', { name: desktop.name })); then?.();
  };
  ctx.modal(t('proxmoxes.titleOf', { name: desktop.name, title: t('vmLink.keep') }), [...(busy ? [{ node: named.length ? whoBox(ctx, named) : el('p', { class: 'confirm-who' }, icon('user'), el('span', {}, t('vmLink.inUseSomebody'))) }] : []), ...(announce ? [{ node: announce.node }] : [])], announce ? announce.wrap(run) : run,
    { save: busy ? t('vmLink.cut') : t('vmLink.keep'), danger: busy, reload: false, description: t('vmLink.keepText') });
}
// A local PC that a check found to be a VM, or null.
export const foundAsVm = (ctx, desktop) => localPc(desktop) ? vmCandidates(ctx.state).find(row => row.desktopId === desktop.id) ?? null : null;
export const linkOne = (ctx, candidate) => linkDialog(ctx, { title: t('vmLink.link'), description: t('vmLink.text'), rows: [rowOf(candidate, { unread: ctx.value('vmCandidates')?.unread ?? [] })] });
