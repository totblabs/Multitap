// Proxmox 연결 with more than one Proxmox: the list, the window of one of them (its page's content in tabs), and what can be
// done with one: add, rename, stop using, use again, remove. With a single one system.js shows its page as it always was,
// with "Proxmox 서버 추가" beside it. Every request names the connection's number (proxmoxes.js pvePath).
import { el, icon, button, stateDot, disable, tally, listHead, queryBox, queryField, queryText, conditions, board, select, detailWindow, emptyState, timeTag } from './dom.js';
import { messages } from './labels.js';
import { registeredHostIds, desktopStatus } from './hosts.js';
import { deleteDesktops, desktopKind, vmOrder } from './desktops.js';
import { proxmoxes, proxmoxOf, pvePath, scriptSha, nameOf, proxmoxFailure, failureText, proxmoxChecking } from './proxmoxes.js';
import { ask, putProxmox, cleanInput, unlimitedExpiry } from './system.js';
import { localPcOffer, findInProxmox, keepAsPc } from './vm-link.js';
import { commandBox, decodeConnectionBlock, enrollmentCommand } from '../proxmox-shell-setup.js';
import { t } from './i18n.js';

const userOf = row => row?.userId || String(row?.tokenId ?? '').split('!')[0] || null;
const daysLeft = iso => { const time = Date.parse(iso ?? ''); return Number.isFinite(time) ? Math.ceil((time - Date.now()) / 86400000) : null; };
// The registered desktops of one Proxmox; null while the Host list is unknown.
const desktopsOf = (ctx, connection) => { const ids = registeredHostIds(ctx); return ids ? ctx.state.data.desktops.filter(d => d.kind !== 'pc' && d.pve_conn === connection && ids.has(d.id)).sort(vmOrder) : null; };
// What an answer about the connections says at once; the inventory that is read after it has the rest.
function takeLists(ctx, result) {
  if (Array.isArray(result?.proxmoxConnections) && ctx.state.data) ctx.state.data.proxmoxConnections = result.proxmoxConnections;
}

// 상태 of one: a word and its colour, and which choice of 조회 조건 it belongs to.
function rowState(ctx, row) {
  if (row.off) return ['off', t('proxmoxes.off'), 'muted'];
  const failure = proxmoxFailure(ctx.state, row);
  if (proxmoxChecking(ctx.state, row)) return [failure ? 'bad' : 'ok', t('common.30'), 'blue'];
  if (failure || ['changed', 'expired', 'untrusted', 'clock'].includes(row.certificateFailure?.kind)) return ['bad', t('system.95'), 'red'];
  return row.state !== 'ok' ? ['bad', t('common.17'), 'amber'] : row.vmAccess === 'some' ? ['ok', t('system.partial'), 'amber'] : ['ok', t('system.96'), 'green'];
}
function expiryText(row) {
  const days = daysLeft(row.expiresAt);
  if (unlimitedExpiry(row)) return t('system.111');
  if (days === null) return row.off ? '—' : t('common.17');
  const text = days <= 0 ? t('proxmoxes.tokenPast') : t('system.112', { days });
  return !row.off && days <= 30 ? el('span', { class: days <= 7 ? 'pve-due is-bad' : 'pve-due' }, text) : text;
}
const columns = [{ label: t('common.84'), cls: 'col-num' }, { label: t('common.61'), cls: 'col-state is-state' }, { label: t('proxmoxes.name'), cls: 'col-name is-name' }, { label: t('system.124'), cls: 'col-address is-left' },
  { label: t('common.5'), cls: 'col-count' }, { label: t('proxmoxes.lastAnswer'), cls: 'col-seen' }, { label: t('proxmoxes.token'), cls: 'col-token' }, { label: t('common.85'), cls: 'col-manage' }];
const defaults = { filter: 'all', query: '' };
export function proxmoxList(ctx, route = {}) {
  const ui = ctx.state.ui.proxmoxList ??= { ...defaults }, asked = conditions(ui, ['filter', 'query'], defaults), draft = asked.values();
  const all = proxmoxes(ctx.state.data).map(row => ({ row, state: rowState(ctx, row) })), count = key => all.filter(({ state }) => state[0] === key).length;
  const query = ui.query.trim().toLowerCase();
  const rows = all.filter(({ row, state }) => (ui.filter === 'all' || state[0] === ui.filter) && (!query || `${nameOf(row)} ${row.endpoint ?? ''}`.toLowerCase().includes(query)));
  const apply = (refocus = { key: 'query-apply' }) => { asked.apply(); ctx.render({ refocus }); }, clear = () => { asked.clear(); ctx.render(); };
  const box = queryBox(t('proxmoxes.query'), [
    queryField(t('common.61'), select(t('common.61'), [['all', t('proxmoxes.all', { count: all.length })], ['ok', t('proxmoxes.well', { count: count('ok') })], ['bad', t('proxmoxes.bad', { count: count('bad') })], ['off', t('proxmoxes.offCount', { count: count('off') })]], draft.filter, value => asked.set({ filter: value }), { attrs: { 'data-focus': 'proxmox-state' } })),
    queryField(t('common.89'), queryText({ key: 'proxmox-search', value: draft.query, placeholder: t('proxmoxes.search'), onInput: value => asked.set({ query: value }), onApply: apply }), 'is-search')], apply, clear);
  const checking = ctx.state.pveChecking.size > 0;
  const refresh = disable(button(checking ? t('common.86') : t('common.42'), ctx.syncProxmox, 'secondary', 'refresh'), checking ? t('common.149') : null);
  const item = ({ row, state: [key, word, tone] }, index) => {
    const id = String(row.connection), open = () => ctx.navigate('proxmox-server', id), desktops = row.desktopCount ?? desktopsOf(ctx, row.connection)?.length ?? null;
    const failure = key === 'bad' ? proxmoxFailure(ctx.state, row)?.text ?? null : null;
    return { attrs: { class: 'is-pick' + (key === 'off' ? ' is-off' : '') + (route.id === id ? ' is-on' : ''), 'data-proxmox': id, onclick: event => { if (!event.target?.closest?.('a,button')) open(); } }, cells: [
      String(index + 1), stateDot(word, tone, failure ? { title: failure } : {}),
      ctx.link(el('span', { class: 'vm-list-name' }, el('strong', {}, nameOf(row)), el('small', {}, row.endpoint ?? '')), 'proxmox-server', id, { class: 'vm-list-item', 'aria-label': `${nameOf(row)} · ${word}`, 'aria-current': route.id === id ? 'true' : null, 'data-focus': 'proxmox-pick-' + id }),
      row.endpoint ?? '—', desktops === null ? '—' : t('proxmoxes.desktops', { count: desktops }), row.checkedAt ? timeTag(row.checkedAt) : '—', expiryText(row),
      button(t('common.91'), open, 'secondary small', null, { 'aria-label': t('desktops.124', { name: nameOf(row) }) })] };
  };
  const head = listHead(tally([[t('common.92'), all.length, t('common.93')], count('bad') ? [t('system.95'), count('bad'), '', 'bad'] : null, count('off') ? [t('proxmoxes.off'), count('off')] : null]), [refresh, addProxmoxButton(ctx, 'primary')]);
  return [ctx.pageHeader({ title: t('common.10') }), box, localPcOffer(ctx),
    el('section', { class: 'vm-list', 'aria-label': t('proxmoxes.list') }, head, el('div', { class: 'vm-list-items' },
      board(columns, rows.map(item), { className: 'vm-table pve-table', empty: emptyState(t('proxmoxes.none'), t('desktops.133'), { compact: true, iconName: 'search', action: button(t('common.99'), clear, 'quiet') }) })))];
}

// The window of one: what its page shows with a single Proxmox (`view`, system.js connectionView), its desktops, and the
// form that gives it new settings.
export function proxmoxWindow(ctx, row, view) {
  const [, word, tone] = rowState(ctx, row), desktops = desktopsOf(ctx, row.connection), busy = proxmoxChecking(ctx.state, row) ? t('common.149') : null;
  const list = desktops?.length ? board([{ label: t('common.61'), cls: 'col-state is-state' }, { label: t('common.60'), cls: 'col-name is-name' }, { label: t('common.62'), cls: 'col-kind' }, { label: t('common.63'), cls: 'col-node' }], desktops.map(d => { const status = desktopStatus(ctx, d);
    return { cells: [stateDot(status.label, status.tone), ctx.link(el('span', { class: 'vm-list-name' }, el('strong', {}, d.name), el('small', {}, `${desktopKind(d)} · ${d.pve_node || t('common.77')}`)), 'desktop', d.id, { class: 'vm-list-item' }), desktopKind(d), d.pve_node || '—'] }; }), { className: 'vm-table' })
    : el('p', { class: 'panel-empty' }, desktops ? t('proxmoxes.noDesktops') : t('common.83'));
  const main = row.off ? useButton(ctx, row) : view.sync;
  return detailWindow(ctx, { key: 'proxmox:' + row.connection, kind: t('proxmoxes.detail'), title: nameOf(row), sub: row.endpoint ?? null, focusKey: 'proxmox-pick-' + row.connection, close: () => ctx.navigate('proxmox'),
    badges: stateDot(word, tone),
    tabs: [{ key: 'info', label: t('common.78'), nodes: [row.off ? offNote() : null, localPcOffer(ctx, row.connection), view.card] },
      { key: 'desktops', label: t('common.5'), count: desktops?.length ?? null, nodes: list },
      row.off ? null : { key: 'change', label: t('proxmoxes.settings'), nodes: el('div', { class: 'pve-disclosure is-tab', inert: view.busy }, view.change) }],
    actions: [disable(button(t('proxmoxes.remove'), () => removeProxmox(ctx, row), 'danger dt-delete'), busy), button(t('proxmoxes.rename'), () => renameProxmox(ctx, row), 'secondary'),
      row.off ? null : disable(button(t('proxmoxes.stop'), () => stopUsing(ctx, row), 'secondary'), busy), row.off || !row.endpoint ? null : view.renew].filter(Boolean), main });
}
const offNote = () => el('div', { class: 'inline-alert is-warn pve-off', role: 'status' }, icon('info'), el('div', {}, el('strong', {}, t('proxmoxes.offTitle')), el('span', {}, t('proxmoxes.offText'))));
// The only one left is not used: not the first setup, and not a page of errors.
export const offPage = (ctx, row, view) => [ctx.pageHeader({ title: t('common.10'), actions: [useButton(ctx, row), addProxmoxButton(ctx)] }), offNote(), ...view.card];

// ---- 이름 바꾸기, 쓰지 않음, 다시 쓰기 ----
async function change(ctx, row, body, text) {
  const action = ctx.pageAction('proxmox-change:' + row.connection);
  const result = await ctx.api(pvePath(row), 'PUT', body);
  action.check(); takeLists(ctx, result); await ctx.refresh({ sync: false }); action.check();
  ctx.notice(text);
}
const nameField = (name, label, value = '', hint = null) => ({ name, label, value, max: 40, placeholder: t('proxmoxes.namePlaceholder'), ...(hint ? { hint } : {}) });
const nameFrom = value => { const name = String(value ?? '').trim(); if (!name || /[\u0000-\u001f\u007f]/.test(name)) throw new Error(messages.invalid_proxmox_name); return name; };
function renameProxmox(ctx, row) {
  ctx.modal(t('proxmoxes.rename'), [nameField('name', t('proxmoxes.name'), row.name ?? '', row.endpoint)], async input => {
    const name = nameFrom(input.name);
    if (name !== row.name) await change(ctx, row, { name }, t('proxmoxes.renamed'));
  }, { reload: false, description: t('proxmoxes.renameText') });
}
function stopUsing(ctx, row) {
  const count = desktopsOf(ctx, row.connection)?.length ?? row.desktopCount ?? 0;
  ctx.modal(t('proxmoxes.titleOf', { name: nameOf(row), title: t('proxmoxes.stop') }), [],
    () => change(ctx, row, { off: true }, t('proxmoxes.stopped', { name: nameOf(row) })), { save: t('proxmoxes.stop'), danger: true, reload: false, description: [count ? t('proxmoxes.stopText', { count }) : t('proxmoxes.stopNone'), t('proxmoxes.stopBack')].join('\n') });
}
function useButton(ctx, row) {
  const ui = ctx.state.ui, pending = ui.proxmoxUsing === row.connection;
  return disable(button(t('proxmoxes.use'), async () => {
    const action = ctx.pageAction('proxmox-use');
    ui.proxmoxUsing = row.connection; ctx.render();
    try { await change(ctx, row, { off: false }, t('proxmoxes.used', { name: nameOf(row) })); action.check(); void ctx.syncProxmox(row.connection); }
    catch (error) { if (action.current() && error.code !== 'admin_session_changed') ctx.notice(error.message, true); }
    finally { if (action.current()) { ui.proxmoxUsing = null; if (ctx.state.user) ctx.render(); } }
  }, 'primary'), pending ? t('common.86') : null);
}

// ---- Proxmox 서버 추가 ----
// A server from before several Proxmox servers sends no list of them: there is nothing to add to.
export const addProxmoxButton = (ctx, cls = 'secondary') => Array.isArray(ctx.state.data.proxmoxConnections) ? button(t('proxmoxes.add'), () => addProxmox(ctx), cls, 'plus', { 'data-focus': 'proxmox-add' }) : null;
function addProxmox(ctx) {
  if (ctx.state.pveBusy) { ctx.notice(t('system.65'), true); return; }
  const plainHttp = globalThis.location.protocol === 'http:';
  let command;
  try { command = enrollmentCommand(globalThis.location.origin, { allowInsecureHttp: plainHttp, sha256: scriptSha(ctx.state.data) }); } catch (error) { ctx.notice(error.message, true); return; }
  const raw = (label, name, attrs = {}) => el('label', {}, label, el(name === 'ca' ? 'textarea' : 'input', { name, type: 'text', autocomplete: 'off', spellcheck: 'false', maxlength: 200, ...attrs }));
  // The steps look as on the first setup's page (proxmox-shell-setup.js).
  const step = (number, tag, title, hint, control) => ({ node: el(tag, { class: 'pve-add-step' }, el('span', { class: 'setup-step-number', 'aria-hidden': 'true' }, String(number)), el('strong', {}, title), hint ? el('small', { class: 'field-hint' }, hint) : null, control) });
  // The names start with "secret" or are private by their type: a sign-in that ends keeps none of it (app.js privateField).
  ctx.modal(t('proxmoxes.add'), [
    step(1, 'div', t('proxmoxes.step1'), t('proxmoxes.step1Hint'), commandBox(el, button, command)),
    step(2, 'label', t('proxmoxes.step2'), plainHttp ? t('shell.39') : null, el('textarea', { name: 'secretBlock', maxlength: 32768, autocomplete: 'off', spellcheck: 'false', placeholder: t('shell.10') })),
    step(3, 'label', [t('proxmoxes.name'), el('span', { class: 'pve-add-optional' }, t('proxmoxes.optional'))], t('proxmoxes.newNameHint'), el('input', { name: 'name', type: 'text', maxlength: 40, autocomplete: 'off', placeholder: t('proxmoxes.namePlaceholder') })),
    { node: el('details', { class: 'disclosure pve-add-raw' }, el('summary', {}, t('system.134')), el('div', { class: 'disclosure-body' },
      raw(t('system.124'), 'secretEndpoint', { placeholder: 'https://pve.example.com:8006' }), raw(t('system.125'), 'secretTokenId', { placeholder: 'multitap@pve!broker' }),
      raw(t('system.126'), 'secretValue', { type: 'password', autocomplete: 'new-password', maxlength: 256 }), raw(t('system.130'), 'secretFingerprint', { maxlength: 95, placeholder: t('system.131') }),
      el('label', {}, t('system.129'), el('textarea', { name: 'secretCa', placeholder: '-----BEGIN CERTIFICATE-----', maxlength: 16000 })))) },
  ], async input => {
    const names = String(input.name ?? '').trim() ? { name: nameFrom(input.name) } : {};
    const typed = cleanInput({ endpoint: String(input.secretEndpoint ?? '').trim(), tokenId: String(input.secretTokenId ?? '').trim(), secret: input.secretValue ?? '', ca: input.secretCa ?? '', fingerprint: input.secretFingerprint ?? '' });
    const block = String(input.secretBlock ?? '').trim();
    if (!block && !typed.endpoint) throw new Error(t('proxmoxes.pasteFirst'));
    await send(ctx, { ...names, ...(block ? decodeConnectionBlock(block) : Object.fromEntries(Object.entries(typed).filter(([, value]) => value !== ''))) });
  }, { save: t('shell.12'), size: 'wide', reload: false, description: t('proxmoxes.addText') });
}
async function send(ctx, body) {
  const action = ctx.pageAction('proxmox-add');
  let result;
  try { result = await ctx.api('/proxmox/connections', 'POST', body); action.check(); }
  catch (error) {
    const found = error.details;
    if (error.code === 'proxmox_already_connected' && Number.isSafeInteger(found?.connection)) return sameAddress(ctx, found, body);
    if (error.code === 'proxmox_same_machines' && found?.confirm)
      return ask(ctx, t('proxmoxes.sameTitle', { name: found.name || nameOf(proxmoxOf(ctx.state.data, found.connection) ?? { connection: found.connection }) }), t('proxmoxes.sameText', { same: found.same, of: found.of }), t('proxmoxes.sameAnyway'), () => send(ctx, { ...body, confirmSame: found.confirm }));
    throw error;
  }
  takeLists(ctx, result);
  await ctx.refresh({ sync: false }); action.check();
  const row = proxmoxOf(ctx.state.data, result.connection), name = nameOf(row ?? { connection: result.connection, name: body.name });
  ctx.navigate('proxmox-server', String(result.connection));
  if (result.checked === false) { ctx.notice(t('proxmoxes.addedUnchecked', { name, text: failureText(row ?? { expiresAt: body.expiresAt }, result.errorCode) }), true); return; }
  ctx.notice(t('proxmoxes.added', { name }));
  // What it has: the state of its VMs, and the local PCs that are VMs of it.
  void ctx.syncProxmox(result.connection);
}
// The address is one that is connected already: the token the command just made can take the place of the old one there.
async function sameAddress(ctx, found, { endpoint, tokenId, secret, ca, fingerprint, expiresAt }) {
  if (!proxmoxOf(ctx.state.data, found.connection)) await ctx.refresh({ sync: false });
  const row = proxmoxOf(ctx.state.data, found.connection);
  if (!row) throw new Error(messages.proxmox_connection_changed);
  const old = userOf(row), name = found.name || nameOf(row);
  return ask(ctx, t('proxmoxes.alreadyTitle', { name }), t('proxmoxes.alreadyText'), t('proxmoxes.alreadyReplace'), async () => {
    const action = ctx.pageAction('proxmox-add');
    await putProxmox(ctx, row, Object.fromEntries(Object.entries({ endpoint, tokenId, secret, ca, fingerprint, expiresAt }).filter(([, value]) => value !== undefined)), { revision: row.revision }); action.check();
    await ctx.refresh({ sync: false }); action.check();
    ctx.navigate('proxmox-server', String(row.connection));
    ctx.notice([t('proxmoxes.replaced', { name }), old && old !== String(tokenId ?? '').split('!')[0] ? t('proxmoxes.oldAccount', { user: old }) : null].filter(Boolean).join('\n'));
    void ctx.syncProxmox(row.connection);
  }, { danger: false });
}

// ---- Proxmox 서버 지우기 ----
// Desktops that are still on it are settled first, one by one: none of the three ways asks this Proxmox anything.
export function removeProxmox(ctx, row, left = null) {
  const name = nameOf(row), again = () => removeProxmox(ctx, proxmoxOf(ctx.state.data, row.connection) ?? row);
  const desktops = (left ?? desktopsOf(ctx, row.connection) ?? []).map(entry => ctx.desktopById(entry.id) ?? entry), title = t('proxmoxes.titleOf', { name, title: t('proxmoxes.remove') });
  if (desktops.length) {
    // Each way opens in the place of this list and comes back to it, done or closed without doing anything. One that says at once
    // why it cannot be done opens nothing.
    const route = ctx.state.route, action = ctx.pageAction('proxmox-left:' + row.connection);
    const choice = (label, run, cls = 'secondary small') => button(label, () => {
      const dialog = globalThis.document.querySelector('#modal');
      const closed = () => { void Promise.resolve().then(() => { if (action.current() && ctx.state.route?.page === route?.page && ctx.state.route?.id === route?.id && !dialog.open) again(); }); };
      dialog.addEventListener('close', closed, { once: true });
      const stay = () => dialog.removeEventListener('close', closed);
      run(() => { stay(); again(); });
      if (ctx.modalCurrent(list)) stay();
    }, cls);
    const list = ctx.modal(title, [{ node: el('ul', { class: 'row-list pve-left' }, desktops.map(d => el('li', { class: 'row-line', 'data-left': d.id },
      el('div', { class: 'row-text' }, el('strong', {}, d.name), d.pve_vmid ? el('small', {}, `${desktopKind(d)} · ${d.pve_node || t('common.77')}`) : null),
      el('div', { class: 'row-actions' }, choice(t('proxmoxes.leftFind'), then => findInProxmox(ctx, d, { except: row.connection, then })), choice(t('vmLink.keep'), then => keepAsPc(ctx, d, { then })), choice(t('proxmoxes.leftDelete'), then => deleteDesktops(ctx, [d], { then }), 'danger small'))))) }],
    async () => {}, { info: true, save: t('common.31'), size: 'wide', reload: false, description: t('proxmoxes.leftText', { count: desktops.length }) });
    return;
  }
  const user = userOf(row), action = ctx.pageAction('proxmox-remove');
  ctx.modal(title, [], async () => {
    let result;
    try { result = await ctx.api(pvePath(row), 'DELETE', { revision: row.revision }); action.check(); }
    catch (error) {
      // A desktop was approved on it meanwhile: the list of what is left takes the place of the question.
      if (error.code !== 'proxmox_connection_in_use' || !error.details?.desktops?.length) throw error;
      await ctx.refresh({ sync: false }); removeProxmox(ctx, row, error.details.desktops); return;
    }
    takeLists(ctx, result); await ctx.refresh({ sync: false }); action.check();
    ctx.navigate('proxmox');
    ctx.notice([t('proxmoxes.removed', { name }), user ? t('proxmoxes.removeAccount', { user }) : null].filter(Boolean).join('\n'));
  }, { save: t('proxmoxes.removeDo'), danger: true, reload: false, description: [t('proxmoxes.removeText'), user ? t('proxmoxes.removeAccount', { user }) : null].filter(Boolean).join('\n') });
}
