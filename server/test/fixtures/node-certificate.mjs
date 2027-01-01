// A Proxmox node's certificate made here, so a test needs no OpenSSL. address: an IPv4 address it carries as a name; without one it
// is accepted by its fingerprint only. from: when it begins to be valid (later than now: how it reads to a server whose clock is behind).
import { generateKeyPairSync, sign, randomBytes, X509Certificate } from 'node:crypto';

const DAY = 86400000;
const der = (tag, ...parts) => {
  const body = Buffer.concat(parts), length = body.length < 128 ? [body.length] : body.length < 256 ? [0x81, body.length] : [0x82, body.length >> 8, body.length & 255];
  return Buffer.concat([Buffer.from([tag, ...length]), body]);
};
const seq = (...parts) => der(0x30, ...parts), oid = hex => der(0x06, Buffer.from(hex, 'hex'));
const utc = date => der(0x17, Buffer.from(date.toISOString().replace(/[-:T]/g, '').slice(2, 14) + 'Z'));
export function nodeCertificate(cn, { address = '', from = Date.now() - DAY } = {}) {
  const { privateKey, publicKey } = generateKeyPairSync('ec', { namedCurve: 'P-256' });
  const algorithm = seq(oid('2a8648ce3d040302')), name = seq(der(0x31, seq(oid('550403'), der(0x0c, Buffer.from(cn)))));
  const names = address ? [der(0xa3, seq(seq(oid('551d11'), der(0x04, seq(der(0x87, Buffer.from(address.split('.').map(Number))))))))] : [];
  const tbs = seq(der(0xa0, der(0x02, Buffer.from([2]))), der(0x02, randomBytes(8).fill(1, 0, 1)), algorithm, name,
    seq(utc(new Date(from)), utc(new Date(from + 31 * DAY))), name, publicKey.export({ type: 'spki', format: 'der' }), ...names);
  const body = seq(tbs, algorithm, der(0x03, Buffer.from([0]), sign('sha256', tbs, privateKey)));
  const cert = '-----BEGIN CERTIFICATE-----\n' + body.toString('base64').match(/.{1,64}/g).join('\n') + '\n-----END CERTIFICATE-----\n';
  return { cn, cert, key: privateKey.export({ type: 'pkcs8', format: 'pem' }), fingerprint: new X509Certificate(cert).fingerprint256 };
}
