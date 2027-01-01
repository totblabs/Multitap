// Questions to a real Proxmox, two ways: as they go over the wire (the status line and the body, both of which Proxmox writes its
// reasons into) and through the product's own client.
import { request } from 'node:https'; import { Proxmox, proxmoxTls } from '../../server/src/proxmox.mjs'; import { say } from './machines.mjs';
export const proxmox = new Proxmox();
const cut = v => { const t = typeof v === 'string' ? v : JSON.stringify(v); return t.length > 900 ? t.slice(0, 900) + ` ... (${t.length})` : t; };
export function wire(config, path, { method = 'GET', body = '', timeout = 40_000 } = {}) {
  const start = performance.now(), took = () => Math.round(performance.now() - start);
  return new Promise(resolve => {
    const req = request(new URL('/api2/json' + path, config.endpoint), { method, ...proxmoxTls(config), agent: false, timeout,
      headers: { ...(config.secret ? { Authorization: `PVEAPIToken=${config.tokenId}=${config.secret}` } : {}), Accept: 'application/json', ...(method === 'GET' ? {} : { 'Content-Type': 'application/x-www-form-urlencoded', 'Content-Length': String(Buffer.byteLength(body)) }) } }, res => {
      let text = ''; res.setEncoding('utf8'); res.on('data', t => { text += t; }); res.on('end', () => { let data; try { data = JSON.parse(text); } catch { data = undefined; } resolve({ status: res.statusCode, reason: res.statusMessage, body: data ?? text, data: data?.data, ms: took() }); });
      res.on('error', e => resolve({ failed: e.code ?? e.message, ms: took() }));
    });
    req.on('timeout', () => req.destroy(Object.assign(Error('no answer'), { code: 'no answer in ' + timeout / 1000 + ' s' }))); req.on('error', e => resolve({ failed: e.code ?? e.message, ms: took() })); req.end(body);
  });
}
// The same, written into the log. `pick`: what of the answer matters, when the whole is long.
export async function see(config, path, { pick, name = '', ...options } = {}) {
  const r = await wire(config, path, options); let shown = r.body; if (r.status === 200 && pick) { try { shown = pick(r.data); } catch (e) { shown = 'pick: ' + e.message; } }
  say(`${name ? name + ': ' : ''}${options.method ?? 'GET'} ${path}${options.body ? ' {' + options.body + '}' : ''} -> ${r.failed ? r.failed : `${r.status} "${r.reason}"`} in ${r.ms} ms${r.failed ? '' : '  ' + cut(shown)}`); return r;
}
// What the product's client makes of it.
export async function client(name, run) {
  const start = performance.now(); let result;
  try { result = { value: await run(proxmox) }; } catch (error) { result = { code: error.code ?? error.name + ': ' + error.message, http: error.proxmoxStatus, noTask: error.noTask }; }
  result.ms = Math.round(performance.now() - start);
  const shown = result.value instanceof Map ? Object.fromEntries(result.value) : result.value?.machines instanceof Map ? { ...result.value, machines: Object.fromEntries(result.value.machines) } : result.value;
  say(`client ${name} -> ${result.code ? `REFUSED ${result.code}${result.http ? ` (HTTP ${result.http})` : ''}${result.noTask ? ' noTask' : ''}` : cut(shown ?? null)} in ${result.ms} ms`); return result;
}
