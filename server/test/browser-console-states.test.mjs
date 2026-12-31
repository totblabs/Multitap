// The Console page's cards for what really happens around a connection: the shipped
// page run in a DOM with noVNC, the socket, fetch and the timers replaced. No server, no Proxmox.
import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { runInNewContext } from 'node:vm';
import { parseHTML } from 'linkedom';
import { t, translatePage } from '../admin/console/i18n.js';
import { createConsoleAuthentication } from '../admin/console/console-auth.js';
import { createAccountSecurityController } from '../admin/js/account-security-controller.js';
import { createAccountSecurityView } from '../admin/js/account-security-view.js';

const html = await readFile(new URL('../admin/console/index.html', import.meta.url), 'utf8');
const script = (await readFile(new URL('../admin/console/console.js', import.meta.url), 'utf8')).replace(/^import .+;\r?\n/gm, '').replace(/\bboot\(\);\s*$/, '')
  .replace(/import\('\/admin\/js\/account-security-controller\.js'\),import\('\/admin\/js\/account-security-view\.js'\),/, '{createAccountSecurityController},{createAccountSecurityView},');
const tick = async (turns = 8) => { for (let i = 0; i < turns; i++) await new Promise(resolve => setImmediate(resolve)); };
const id = '0d4b3f0e-6a52-4a7e-9a39-1f3c55d1a0b2';
const granted = extra => ({ status: 200, body: { id, wsPath: '/console/ws/' + id, expiresAt: new Date(Date.now() + 30000).toISOString(), desktop: { id: 'pve-170', name: '업무용' },
  clipboardPolicy: { textToRemote: false, textToLocal: false }, qemuConsolePreparation: { status: 'isolated' }, ...extra } });
const refused = (code, status = 409, details) => ({ status, body: { error: { code, ...(details ? { details } : {}) } } });
const powered = action => refused('console_busy', 409, { reason: 'power', action });
const inUse = who => refused('console_busy', 409, { reason: 'console', ...who });
const offline = 'offline'; // The request does not reach the server.
const cleaning = { status: 202, body: { code: 'console_cleanup_pending' } };

// `answers`: what POST …/connect answers, in order (the sign-in before it is answered here).
function consolePage(answers, userAgent = 'Fixture browser') {
  const { document, window: dom } = parseHTML(html), window = new EventTarget();
  const timers = new Map(), instances = [], sockets = [], requests = []; let sequence = 0;
  for (const node of document.querySelectorAll('dialog')) { node.open = false; node.showModal = () => { node.open = true; }; node.close = () => { node.open = false; }; }
  const fetch = async (url, options = {}) => {
    requests.push((options.method ?? 'GET') + ' ' + url + (options.body ? ' ' + options.body : ''));
    const next = url.endsWith('/login') ? { status: 200, body: { csrfToken: 'S'.repeat(43), user: { username: 'fixture-user' } } }
      : options.method === 'DELETE' ? { status: 204 } : url.endsWith('/connect') ? answers.shift() : { status: 200, body: { qemuConsolePreparation: { status: 'isolated' } } };
    assert.ok(next, 'unexpected request ' + url);
    if (next === offline) throw new TypeError('fetch failed');
    return { status: next.status, ok: next.status < 400, json: async () => next.body };
  };
  class RFB extends EventTarget { constructor() { super(); instances.push(this); } disconnect() {} focus() {} blur() {} getImageData() { return { data: [] }; } }
  class WebSocket extends EventTarget { constructor() { super(); sockets.push(this); } close() {} }
  const schedule = (fn, ms) => { const key = ++sequence; timers.set(key, { fn, ms }); return key; };
  const context = { createAccountSecurityController, createAccountSecurityView, document, window, location: { pathname: '/console/pve-170', origin: 'https://fixture.invalid', protocol: 'https:', hostname: 'fixture.invalid' }, navigator: { userAgent },
    matchMedia: () => ({ matches: false, addEventListener() {} }), fetch, AbortSignal, URL, RFB, WebSocket, initLogging() {}, releaseCapture() {}, createHangulKeyAdapter: () => ({ reset() {} }), t, translatePage,
    setTimeout: schedule, clearTimeout: key => timers.delete(key),
    createConsoleAuthentication: options => createConsoleAuthentication({ ...options, schedule, cancel: key => timers.delete(key) }) };
  runInNewContext(script, context);
  const $ = name => document.getElementById(name);
  // Runs the pending timers of exactly this delay (as the clock would), then lets the page settle.
  const after = async ms => { for (const [key, timer] of [...timers]) if (timer.ms === ms) { timers.delete(key); timer.fn(); } await tick(); };
  return { $, instances, sockets, requests, timers, after, document,
    card: () => ({ title: $('notice-title').textContent, text: $('notice-text').textContent, tone: $('notice').dataset.tone, hidden: $('notice').hidden, retry: !$('retry').hidden, takeover: !$('takeover').hidden, code: $('notice-code').hidden ? '' : $('notice-code').textContent }),
    press(name) { $(name).dispatchEvent(new dom.Event('click')); },
    async signIn() { $('username').value = 'fixture-user'; $('password').value = 'synthetic-password'; $('login-form').dispatchEvent(new dom.Event('submit', { cancelable: true })); await tick(); },
    // The server's end of the socket: its close reason, then noVNC's own disconnect.
    close(reason = '') { const event = new Event('close'); event.reason = reason; sockets.at(-1).dispatchEvent(event); instances.at(-1).dispatchEvent(new Event('disconnect')); } };
}

test('a code the page has no words for is still shown to pass on to the administrator', async () => {
  const page = consolePage([refused('console_identity_unavailable')]);
  await page.signIn();
  assert.deepEqual(page.card(), { title: '연결하지 못했어요', text: '서버 연결 상태를 확인한 뒤 다시 시도하세요.', tone: 'error', hidden: false, retry: true, takeover: false, code: '오류 코드 console_identity_unavailable' });
  // Never a sentence: only a fixed code shape is shown.
  const odd = consolePage([refused('Something went wrong <b>here</b>')]);
  await odd.signIn();
  assert.equal(odd.card().code, '');
});

test('a socket that closes before the Console answered is a failure with its code, not a plain end', async () => {
  const page = consolePage([granted()]);
  await page.signIn();
  assert.equal(page.instances.length, 1);
  page.close();
  assert.deepEqual(page.card(), { title: '콘솔에 연결하지 못했어요', text: '서버와 콘솔 연결이 열리지 않았어요. 다시 연결해 보고, 계속되면 관리자에게 알려 주세요.', tone: 'error', hidden: false, retry: true, takeover: false, code: '오류 코드 transport_refused' });
});

test('after the Console answered, a plain close is an end; a lost assignment and a stopping server say so', async () => {
  const plain = consolePage([granted()]);
  await plain.signIn(); plain.instances[0].dispatchEvent(new Event('connect')); assert.equal(plain.card().hidden, true);
  plain.close();
  assert.deepEqual(plain.card(), { title: '콘솔 연결이 끝났어요', text: '데스크톱과 작업은 유지돼요. 다시 연결할 수 있어요.', tone: 'ended', hidden: false, retry: true, takeover: false, code: '' });
  const revoked = consolePage([granted()]);
  await revoked.signIn(); revoked.instances[0].dispatchEvent(new Event('connect')); revoked.close('authorization_revoked');
  assert.deepEqual(revoked.card(), { title: '이 데스크톱에 연결할 수 없어요', text: '관리자에게 데스크톱 배정 확인을 요청하세요.', tone: 'lock', hidden: false, retry: true, takeover: false, code: '오류 코드 authorization_revoked' });
  const stopping = consolePage([granted()]);
  await stopping.signIn(); stopping.instances[0].dispatchEvent(new Event('connect')); stopping.close('server_stopping');
  assert.deepEqual(stopping.card(), { title: '서버가 멈추거나 다시 시작하고 있어요', text: '잠시 후 다시 연결하세요.', tone: 'wait', hidden: false, retry: true, takeover: false, code: '오류 코드 server_stopping' });
});

test('a Console that nobody used for an hour says that it was closed for it, as an end and not as a fault, and opens again with one press', async () => {
  for (const agent of ['Fixture browser', 'Fixture Multitap-ConsoleWebView/1']) {
    const page = consolePage([granted(), granted()], agent);
    await page.signIn(); page.instances[0].dispatchEvent(new Event('connect')); page.close('console_idle');
    assert.deepEqual(page.card(), { title: '한 시간 동안 입력이 없어 닫았어요', text: '키를 누르거나 포인터를 움직인 적이 없었어요. 데스크톱과 작업은 그대로예요.', tone: 'ended', hidden: false, retry: true, takeover: false, code: '' });
    assert.equal(page.$('notice-more').hidden, true); assert.equal(page.$('retry').textContent.trim(), '다시 연결');
    // It does not come back by itself.
    assert.equal([...page.timers.values()].some(timer => [1000, 3000].includes(timer.ms)), false);
    page.press('retry'); await tick(); assert.equal(page.instances.length, 2);
  }
});

test('a Console that ended because Proxmox fell silent says so, and claims nothing about the desktop and its work', async () => {
  const page = consolePage([granted()]);
  await page.signIn(); page.instances[0].dispatchEvent(new Event('connect')); page.close('console_proxmox_silent');
  assert.deepEqual(page.card(), { title: 'Proxmox 서버가 응답하지 않아요', text: '30초 넘게 응답이 없어 콘솔을 닫았어요. 잠시 후 다시 연결하세요.', tone: 'wait', hidden: false, retry: true, takeover: false, code: '오류 코드 console_proxmox_silent' });
  assert.equal(page.$('notice-detail').hidden, true); assert.equal(page.$('retry').textContent.trim(), '다시 연결');
});

test('the end of the sign-in leads back to signing in, or to the app, and never to the administrator', async () => {
  const signInAgain = [granted(), refused('session_expired', 401)];
  for (const ended of ['the open Console', 'the connection']) {
    // In a browser: the sign-in is shown again and says why.
    const page = consolePage(ended === 'the connection' ? signInAgain.slice(1) : signInAgain.slice(0, 1));
    await page.signIn();
    if (ended === 'the open Console') { page.instances[0].dispatchEvent(new Event('connect')); assert.equal(page.$('login-panel').hidden, true); page.close('session_expired'); }
    assert.equal(page.$('login-panel').hidden, false, ended); assert.equal(page.$('login-message').textContent, '로그인이 만료됐어요'); assert.equal(page.card().hidden, true);
    // In the app there is nothing to sign in to: the window is opened from the app again.
    const view = consolePage(ended === 'the connection' ? signInAgain.slice(1) : signInAgain.slice(0, 1), 'Fixture Multitap-ConsoleWebView/1');
    await view.signIn();
    if (ended === 'the open Console') { view.instances[0].dispatchEvent(new Event('connect')); view.close('session_expired'); }
    assert.equal(view.$('login-panel').hidden, true, ended);
    assert.deepEqual(view.card(), { title: '콘솔 인증이 끝났어요', text: '창을 닫고 앱에서 다시 열어 주세요.', tone: 'lock', hidden: false, retry: false, takeover: false, code: '' });
  }
});

test('스트리밍 끊고 연결 keeps one card while it asks again, then connects', async () => {
  const page = consolePage([refused('console_busy'), cleaning, cleaning, cleaning, granted()]);
  await page.signIn();
  assert.equal(page.card().takeover, true);
  page.press('takeover'); await tick();
  const waiting = { title: '이전 연결을 정리하고 있어요', text: '끝나면 바로 연결해요.', tone: 'progress', hidden: false, retry: false, takeover: false, code: '' };
  assert.deepEqual(page.card(), waiting);
  // Each second it asks again; the card does not change to 연결 중 and back in between.
  const seen = [];
  const observer = () => seen.push(page.$('notice-title').textContent);
  for (let n = 0; n < 2; n++) {
    for (const [key, timer] of [...page.timers]) if (timer.ms === 1000) { page.timers.delete(key); timer.fn(); observer(); }
    await tick(); observer();
    assert.deepEqual(page.card(), waiting, 'retry ' + n);
  }
  assert.deepEqual([...new Set(seen)], ['이전 연결을 정리하고 있어요']);
  await page.after(1000);
  assert.deepEqual(page.card(), { title: '콘솔에 연결 중', text: '콘솔 화면을 준비하고 있어요.', tone: 'progress', hidden: false, retry: false, takeover: false, code: '' });
  assert.equal(page.instances.length, 1);
  assert.deepEqual(page.requests.filter(line => line.includes('/connect')).map(line => line.split(' ').at(-1)), ['{}', '{"takeover":true}', '{}', '{}', '{}']);
});

test('the end of the last connection is waited for: asked each second, and after 20 seconds the next try is the person\'s', async () => {
  const quick = consolePage([cleaning, cleaning, granted()]);
  await quick.signIn();
  assert.deepEqual(quick.card(), { title: '이전 연결을 정리하고 있어요', text: '끝나면 바로 연결해요.', tone: 'progress', hidden: false, retry: false, takeover: false, code: '' });
  await quick.after(1000); assert.equal(quick.instances.length, 0); await quick.after(1000); assert.equal(quick.instances.length, 1);
  const page = consolePage(Array.from({ length: 21 }, () => cleaning));
  await page.signIn();
  for (let n = 0; n < 19; n++) await page.after(1000);
  assert.equal(page.card().retry, false); await page.after(1000);
  assert.deepEqual(page.card(), { title: '이전 연결을 정리하고 있어요', text: '잠시 후 다시 연결하세요.', tone: 'wait', hidden: false, retry: true, takeover: false, code: '오류 코드 console_cleanup_pending' });
  assert.equal(page.requests.filter(line => line.includes('/connect')).length, 21); assert.equal([...page.timers.values()].some(timer => timer.ms === 1000), false);
});

test('a Console that somebody has says who, and its one button ends it and connects', async () => {
  const text = '그 연결을 끊고 바로 연결할 수 있어요. 데스크톱과 작업은 그대로예요.';
  for (const [who, title] of [[{ mine: false, account: 'hong.gildong' }, 'hong.gildong 님이 콘솔에서 사용 중이에요'], [{ mine: false }, '다른 사용자가 콘솔에서 사용 중이에요'], [{ mine: true }, '콘솔이 다른 곳에서 열려 있어요']]) {
    const page = consolePage([inUse(who), cleaning, granted()]);
    await page.signIn();
    assert.deepEqual(page.card(), { title, text, tone: 'wait', hidden: false, retry: false, takeover: true, code: '' });
    assert.equal(page.$('takeover').textContent.trim(), '콘솔 끊고 연결'); assert.equal(page.$('notice-more').hidden, true);
    assert.equal([...page.timers.values()].some(timer => [1000, 3000].includes(timer.ms)), false, 'nothing is ended or asked before the press');
    page.press('takeover'); await tick();
    assert.equal(page.card().title, '이전 연결을 정리하고 있어요'); assert.equal(page.card().takeover, false);
    await page.after(1000); assert.equal(page.instances.length, 1);
    assert.deepEqual(page.requests.filter(line => line.includes('/connect')).map(line => line.split(' ').at(-1)), ['{}', '{"takeover":"console"}', '{}']);
  }
});

test('a stream keeps its own card and button, also where the server names nothing', async () => {
  for (const answer of [refused('console_busy'), refused('console_busy', 409, { reason: 'stream' })]) {
    // A Console before it: the button is not left with the words and the request for that one.
    const page = consolePage([inUse({ mine: true }), answer, cleaning]);
    await page.signIn(); page.press('takeover'); await tick();
    assert.deepEqual(page.card(), { title: '다른 원격 연결이 사용 중이에요', text: '스트리밍을 끊고 바로 연결할 수 있어요. 지금 쓰고 있는 연결은 끊겨요.', tone: 'error', hidden: false, retry: true, takeover: true, code: '오류 코드 console_busy' });
    assert.equal(page.$('takeover').textContent.trim(), '스트리밍 끊고 연결');
    page.press('takeover'); await tick();
    assert.equal(page.requests.filter(line => line.includes('/connect')).at(-1).split(' ').at(-1), '{"takeover":true}');
  }
});

test('other work on the desktop is named and waited for, without a button', async () => {
  for (const [reason, title] of [['display', '데스크톱 화면을 변경하는 작업이 있어요'], ['host_update', '데스크톱의 Host를 업데이트하고 있어요'], ['host_starting', '데스크톱의 Host가 준비되고 있어요'], ['vm_config', '데스크톱의 VM 설정을 바꾸고 있어요']]) {
    const answer = refused('console_busy', 409, { reason }), page = consolePage([answer, offline, answer, granted()]);
    await page.signIn();
    for (let n = 0; n < 3; n++) {
      assert.deepEqual(page.card(), { title, text: '끝나면 바로 연결해요.', tone: 'progress', hidden: false, retry: false, takeover: false, code: '' }, reason + ' ' + n);
      await page.after(3000);
    }
    assert.equal(page.instances.length, 1, reason);
    // It has an end, as a power action has.
    const long = consolePage(Array.from({ length: 101 }, () => answer));
    await long.signIn(); for (let n = 0; n < 100; n++) await long.after(3000);
    assert.deepEqual(long.card(), { title, text: '아직 끝나지 않았어요. 잠시 후 다시 시도하세요.', tone: 'wait', hidden: false, retry: true, takeover: false, code: '오류 코드 console_busy' });
  }
});

test('a Console that another connection took over says so in words that fit a stream and another Console, and does not take it back', async () => {
  const page = consolePage([granted()]);
  await page.signIn(); page.instances[0].dispatchEvent(new Event('connect')); page.close('console_taken_over');
  assert.deepEqual(page.card(), { title: '다른 곳에서 연결했어요', text: '다른 연결이 이 데스크톱을 가져갔어요. 데스크톱과 작업은 그대로예요.', tone: 'error', hidden: false, retry: true, takeover: false, code: '오류 코드 console_taken_over' });
  assert.equal([...page.timers.values()].some(timer => [1000, 3000].includes(timer.ms)), false);
});

test('an open Console whose desktop restarts says so, asks every three seconds and goes on by itself when the desktop is on', async () => {
  const page = consolePage([granted(), powered('reboot'), offline, powered('reboot'), granted()]);
  await page.signIn(); page.instances[0].dispatchEvent(new Event('connect')); page.close('console_vm_restarting');
  const card = { title: '데스크톱이 다시 시작하고 있어요', text: '켜지면 바로 이어서 보여 드려요.', tone: 'progress', hidden: false, retry: false, takeover: false, code: '' };
  assert.deepEqual(page.card(), card); assert.equal(page.document.body.classList.contains('console-connected'), false);
  // A question that did not reach the server is no answer: the card stays and it is asked again.
  for (let n = 0; n < 3; n++) { await page.after(3000); assert.deepEqual(page.card(), card, 'question ' + (n + 1)); }
  await page.after(3000);
  assert.equal(page.instances.length, 2); page.instances[1].dispatchEvent(new Event('connect')); assert.equal(page.card().hidden, true);
  assert.deepEqual(page.requests.filter(line => line.includes('/connect')).map(line => line.split(' ').at(-1)), ['{}', '{}', '{}', '{}', '{}']);
});

test('a Console opened during a power action names it and waits; a desktop that is off then is said to be off', async () => {
  for (const [action, title, text] of [['start', '데스크톱을 켜고 있어요', '켜지면 바로 연결해요.'], ['shutdown', '데스크톱을 끄고 있어요', '꺼지면 여기에 알려 드려요.'], ['stop', '데스크톱을 끄고 있어요', '꺼지면 여기에 알려 드려요.']]) {
    const page = consolePage([powered(action), refused('console_vm_unavailable')]);
    await page.signIn(); assert.deepEqual(page.card(), { title, text, tone: 'progress', hidden: false, retry: false, takeover: false, code: '' });
    await page.after(3000);
    assert.deepEqual(page.card(), { title: '데스크톱이 꺼져 있어요', text: '앱에서 켠 뒤 다시 연결하세요.', tone: 'ended', hidden: false, retry: true, takeover: false, code: '' });
    assert.equal(page.$('notice-more').hidden, true, 'nothing says that its work goes on'); assert.equal(page.$('retry').textContent.trim(), '다시 연결');
  }
  // The same for one that was open, and an end that only says 'in use' asks the server what it is.
  const open = consolePage([granted()]);
  await open.signIn(); open.instances[0].dispatchEvent(new Event('connect')); open.close('console_vm_unavailable'); assert.equal(open.card().title, '데스크톱이 꺼져 있어요');
  const opening = consolePage([granted(), powered('reboot')]);
  await opening.signIn(); opening.close('console_busy'); await tick(); assert.equal(opening.card().title, '데스크톱이 다시 시작하고 있어요'); assert.equal(opening.card().takeover, false);
});

test('the waiting has an end after five minutes, with 다시 시도', async () => {
  const page = consolePage([...Array.from({ length: 101 }, () => powered('reboot')), granted()]);
  await page.signIn();
  for (let n = 0; n < 99; n++) await page.after(3000);
  assert.equal(page.card().retry, false); await page.after(3000);
  assert.deepEqual(page.card(), { title: '데스크톱이 다시 시작하고 있어요', text: '아직 끝나지 않았어요. 잠시 후 다시 시도하세요.', tone: 'wait', hidden: false, retry: true, takeover: false, code: '오류 코드 console_busy' });
  assert.equal(page.$('retry').textContent.trim(), '다시 시도'); assert.equal([...page.timers.values()].some(timer => timer.ms === 3000), false);
  page.press('retry'); await tick(); assert.equal(page.instances.length, 1);
});

// Proxmox calls a VM running while its QEMU still starts, with a graphics card or much memory for many seconds.
test('a desktop that is being turned on and does not show its screen yet is waited for on, at a slower pace', async () => {
  const card = { title: '데스크톱이 다시 시작하고 있어요', text: '켜지면 바로 이어서 보여 드려요.', tone: 'progress', hidden: false, retry: false, takeover: false, code: '' };
  for (const failed of ['console_transport_closed', 'console_unavailable', 'console_timeout']) {
    const page = consolePage([granted(), powered('reboot'), granted(), refused('console_unavailable'), granted()]);
    await page.signIn(); page.instances[0].dispatchEvent(new Event('connect')); page.close('console_vm_restarting');
    await page.after(3000); await page.after(3000); assert.equal(page.card().title, '콘솔에 연결 중'); assert.equal(page.instances.length, 2);
    // The connection to the screen does not open; then Proxmox has no answer at all.
    page.close(failed); assert.deepEqual(page.card(), card, failed); await page.after(3000); assert.deepEqual(page.card(), card);
    await page.after(10000); assert.deepEqual(page.card(), card, 'no answer'); await page.after(10000);
    assert.equal(page.instances.length, 3); page.instances[2].dispatchEvent(new Event('connect')); assert.equal(page.card().hidden, true);
    // It is on: whatever ends it now is an end again.
    page.close(failed); assert.equal(page.card().retry, true, failed); assert.notEqual(page.card().title, card.title);
  }
  // The wait keeps its end, and says then what the last try said. A desktop that is being turned off is not waited for like this.
  const long = consolePage([powered('start'), ...Array.from({ length: 31 }, () => refused('console_unavailable'))]);
  await long.signIn(); await long.after(3000);
  for (let n = 0; n < 30; n++) { assert.equal(long.card().title, '데스크톱을 켜고 있어요', 'try ' + (n + 1)); await long.after(10000); }
  const plain = { title: '콘솔에 연결하지 못했어요', text: '데스크톱 전원과 QEMU 콘솔 상태를 확인한 뒤 다시 연결하세요.', tone: 'error', hidden: false, retry: true, takeover: false, code: '오류 코드 console_unavailable' };
  assert.deepEqual(long.card(), plain); assert.equal([...long.timers.values()].some(timer => [3000, 10000].includes(timer.ms)), false);
  const off = consolePage([powered('shutdown'), refused('console_unavailable')]); await off.signIn(); await off.after(3000); assert.deepEqual(off.card(), plain);
});

test('the sign-in screen hint goes away after 20 seconds', async () => {
  const page = consolePage([granted({ consoleHint: 'signin_other_display' })]);
  await page.signIn(); page.instances[0].dispatchEvent(new Event('connect'));
  assert.equal(page.$('frame-note').hidden, false);
  await page.after(20000);
  assert.equal(page.$('frame-note').hidden, true);
  // A later check of the picture does not bring it back (only the black-screen line may come, after its own wait).
  await page.after(1000); await page.after(5000);
  assert.equal(page.$('frame-note').hidden, true);
});

// lock-console-v1 (lock-console.mjs): a PC's Console is its own lock screen.
test('a locked PC shows its lock screen without what only a VM has, and says that it is over when Windows is unlocked', async () => {
  const lockScreen = granted({ screen: 'host', qemuConsolePreparation: { status: 'unknown' } }), page = consolePage([lockScreen]), vm = consolePage([granted()]);
  await page.signIn(); page.instances[0].dispatchEvent(new Event('connect')); await vm.signIn(); vm.instances[0].dispatchEvent(new Event('connect'));
  assert.equal(page.$('connection-state').textContent, '잠금 화면 연결됨'); assert.equal(vm.$('connection-state').textContent, '콘솔 연결됨');
  assert.deepEqual([page.$('send-cad').hidden, vm.$('send-cad').hidden], [true, false], 'Windows takes no Ctrl+Alt+Del from a program');
  assert.deepEqual([page.document.body.dataset.qemuConsole, vm.document.body.dataset.qemuConsole], [undefined, 'isolated']);
  await page.after(1000); await page.after(5000); assert.equal(page.document.body.dataset.qemuConsole, undefined); assert.equal(page.$('connection-state').textContent, '잠금 화면 연결됨');
  page.close('console_unlocked'); const over = page.card();
  assert.deepEqual([over.title, over.text, over.tone, over.hidden, over.takeover], ['잠금이 풀렸어요', '이제 데스크톱에 바로 연결할 수 있어요.', 'ended', false, false]);
  assert.equal(page.document.body.classList.contains('console-connected'), false);
});

test('a PC that is not locked, or whose Host cannot show the lock screen, is said as that', async () => {
  for (const [code, title, text, tone] of [['console_needs_sas', '여기서는 잠금을 풀 수 없어요', 'Ctrl+Alt+Del을 먼저 눌러야 하는 Windows예요. 앱에서 강제로 다시 시작하면 연결할 수 있어요.', 'lock'], ['console_signed_out', '잠금 화면이 끝났어요', 'Windows에서 로그아웃됐거나 다른 곳에서 쓰고 있어요.', 'ended'], ['console_not_locked', 'Windows가 잠겨 있지 않아요', '이제 데스크톱에 바로 연결할 수 있어요.', 'ended'], ['console_host_unavailable', '잠금 화면을 가져오지 못했어요', '데스크톱이 켜져 있는지 확인하고 다시 연결하세요.', 'error']]) {
    const page = consolePage([refused(code)]); await page.signIn(); const card = page.card(); assert.deepEqual([card.title, card.text, card.tone], [title, text, tone], code);
    // The same word as the socket's own end, before the picture came.
    const late = consolePage([granted({ screen: 'host' })]); await late.signIn(); late.close(code); assert.equal(late.card().title, title, code);
  }
});
