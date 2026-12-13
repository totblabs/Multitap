// Only the loopback test harness installs these observers. Keep message bodies,
// paths, addresses, error strings and identifiers out of the timeline.
import { randomUUID } from 'node:crypto';
import { openSync, writeSync } from 'node:fs';
import { join } from 'node:path';

const milestones = new Set([
  'clipboard.ready', 'clipboard.watch', 'clipboard.changed', 'clipboard.read',
  'clipboard.begin', 'clipboard.commit', 'clipboard.applied', 'clipboard.complete',
  'clipboard.cancel', 'clipboard.error',
]);

export function observeClipboard(clipboard, record) {
  const start = performance.now();
  const state = new WeakMap();
  let next = 0;
  let heartbeat = false;
  function emit(pair, event, fields = {}) {
    if (!state.has(pair)) state.set(pair, { id: ++next, chunks: 0 });
    const { id, chunks } = state.get(pair);
    record({ ms: Math.round(performance.now() - start), pair: id, event, chunks, ...fields });
  }
  const attach = clipboard.attach.bind(clipboard);
  clipboard.attach = (ws, session, role, ...rest) => {
    const result = attach(ws, session, role, ...rest);
    const pair = session.clipboardPair;
    if (pair?.[role] !== ws) return result;
    emit(pair, 'attach', { role });
    ws.prependListener('error', () => emit(pair, 'socketError', { role }));
    ws.prependListener('close', code => emit(pair, 'socketClose', { role, code }));
    ws.on('pong', () => emit(pair, 'pong', { role }));
    return result;
  };
  const send = clipboard.send.bind(clipboard);
  clipboard.send = (pair, role, message, ...rest) => {
    if (milestones.has(message?.type)) emit(pair, message.type, { to: role });
    if (message?.type === 'clipboard.chunk' && state.has(pair)) {
      const progress = state.get(pair);
      if (++progress.chunks === 1) emit(pair, 'firstChunk', { to: role });
    }
    return send(pair, role, message, ...rest);
  };
  const check = clipboard.heartbeat.bind(clipboard);
  clipboard.heartbeat = () => {
    heartbeat = true;
    try {
      return check();
    } finally {
      heartbeat = false;
    }
  };
  const close = clipboard.closePair.bind(clipboard);
  clipboard.closePair = (pair, reason) => {
    if (!pair.closed) {
      emit(pair, 'closePair', {
        heartbeat, hostAlive: pair.hostAlive, clientAlive: pair.clientAlive,
        transportClosed: reason === 'clipboard_transport_closed',
      });
    }
    return close(pair, reason);
  };
  return () => {
    for (const pair of clipboard.pairs) emit(pair, 'teardown');
  };
}

export function traceClipboard(clipboard, directory) {
  // Windows can reuse a PID during a single suite, even between short tests.
  const file = openSync(join(directory, 'clipboard-' + randomUUID() + '.jsonl'), 'wx');
  return observeClipboard(clipboard, event => writeSync(file, JSON.stringify(event) + '\n'));
}
