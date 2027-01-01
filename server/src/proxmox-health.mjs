import { X509Certificate, createHash } from 'node:crypto';

// pve-health-v1: what the admin console says about the Proxmox connection
// before every desktop shows a generic error (vm-config-sweep items 2 and 7).
// - A Proxmox call (API or console WebSocket) refused on the certificate is
//   remembered for exactly the connection settings it used, and a later call
//   that gets through with them clears it. Every Proxmox server this broker
//   knows has its own. Kept in memory: after a restart the next Proxmox read
//   finds it again.
// - The pinned certificate (the setup script pins a node's own certificate
//   when it lacks the address) expires, or Proxmox renews it: both end every
//   call. Its expiry is read from the stored certificate itself, nothing is
//   fetched.
// The admin console (app.js, overview.js, system.js) shows both, and the
// token's expiry, from 30 days before, red from 7.

// The codes Node gives a TLS verification failure (the same test as Proxmox.call).
export const certificateFailure = error => /CERT|SELF_SIGNED|UNABLE_TO_VERIFY|ALTNAME/.test(error?.code ?? '');

// The connection settings a certificate decision belongs to: a new address,
// certificate or pin starts clean.
const trustKey = config => createHash('sha256').update(JSON.stringify([config?.endpoint ?? '', config?.ca ?? '', config?.fingerprint ?? ''])).digest('hex');

// expired: the certificate Proxmox presents is past its date.
// changed: a pinned connection met another certificate (Proxmox renewed or
//          regenerated it); the chain check usually refuses it before the pin
//          check does, so every non-expiry refusal under a pin counts.
// untrusted: no pin, and the certificate does not verify (CA, name).
// clock: the certificate is not valid yet. Nobody is given such a
//          certificate, so one of the two clocks is wrong: this server's is
//          behind, or Proxmox's was ahead when it made the certificate. A
//          clock that is ahead cannot be told from a certificate that really
//          expired: that stays `expired`.
export function certificateFailureKind(config, error) {
  if (error?.code === 'CERT_NOT_YET_VALID') return 'clock';
  if (error?.code === 'CERT_HAS_EXPIRED') return 'expired';
  return config?.fingerprint ? 'changed' : 'untrusted';
}

export class ProxmoxHealth {
  // failures, answers: by trustKey, the last certificate refusal and when (performance.now) any answer came last. Settings that were only
  // tried leave theirs behind, so the oldest go at 64: more than the connections there can be, each with the settings before.
  constructor({ now = Date.now } = {}) { this.now = now; this.failures = new Map(); this.answers = new Map(); }
  keep(map, key, value) { map.delete(key); map.set(key, value); if (map.size > 64) map.delete(map.keys().next().value); }
  // A refused handshake; anything else is not this module's business.
  observe(config, error) {
    if (!certificateFailure(error)) return;
    const key = trustKey(config), kind = certificateFailureKind(config, error), now = this.now();
    const before = this.failures.get(key);
    this.keep(this.failures, key, { kind, since: before?.kind === kind ? before.since : now, lastAt: now });
  }
  // A handshake with these settings got through (any HTTP answer at all).
  reached(config) { const key = trustKey(config); this.failures.delete(key); this.keep(this.answers, key, performance.now()); }
  // When this Proxmox last answered anything, by performance.now(); -Infinity when it never did.
  answeredAt(config) { return this.answers.get(trustKey(config)) ?? -Infinity; }
  // The failure of the settings stored now, or null.
  status(config) {
    const failure = config ? this.failures.get(trustKey(config)) : null;
    if (!failure) return null;
    return { kind: failure.kind, since: new Date(failure.since).toISOString(), lastAt: new Date(failure.lastAt).toISOString() };
  }
}

// The code a check of the connection keeps and shows: a certificate refused because of a clock is told as the clock.
// (A single VM's reading keeps proxmox_certificate_error, which released apps know.)
export const connectionCode = (code, proxmox, config) => code === 'proxmox_certificate_error' && proxmox?.health?.status?.(config)?.kind === 'clock' ? 'proxmox_clock_wrong' : code;

// The pinned certificate's expiry, or null without a pin (or with one that
// does not belong to the stored certificate: that never connects anyway).
export function pinnedCertificate(config) {
  if (!config?.fingerprint || typeof config.ca !== 'string' || !config.ca) return null;
  try {
    const certificate = new X509Certificate(config.ca);
    if (certificate.fingerprint256 !== config.fingerprint) return null;
    const expiresAt = Date.parse(certificate.validTo);
    return Number.isFinite(expiresAt) ? { expiresAt: new Date(expiresAt).toISOString() } : null;
  } catch { return null; }
}
