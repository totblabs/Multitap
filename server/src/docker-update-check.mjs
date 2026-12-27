import { randomUUID } from 'node:crypto';
import { accessSync, constants, lstatSync, readFileSync, renameSync, unlinkSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { HttpError } from './errors.mjs';
import { ServerUpdateClient } from './server-update.mjs';
import { activePhases, compareVersion, decodeFeed, feedUrl, versionPattern } from '../update/protocol.mjs';

// docker-release-check-v1. A Docker Compose installation has no root updater:
// the broker only reads the project's public, signed server feed and tells the
// administrator the exact commands. It never pulls, restarts or applies
// anything itself. The native install keeps its own updater (server-update.mjs).
//
// Feed: the existing server update envelope {release, signature}
// (update/protocol.mjs), platform linux-x64-docker, signed with the server
// update key pinned below (the same key the native updater is configured with).
// Only the metadata is read; the release's artifact is never downloaded here.

// The project's Ed25519 server-update public key (public half only).
export const serverUpdatePublicKey = "-----BEGIN PUBLIC KEY-----\nMCowBQYDK2VwAyEAh9QWZRImt31KX/fWrhKV2FpSol+RjYPjAp1IO0JI2yY=\n-----END PUBLIC KEY-----\n";
// PUBLICATION CONSTANT: the public GitHub repository ("owner/name"). The Docker
// update feed (its Releases) and the published image name follow it; the image
// name is repeated in compose.yaml, compose.direct-https.yaml and .env.example
// (a test keeps them equal). A fork changes this line and those files.
export const publicRepository = 'totblabs/Multitap';
export const defaultDockerUpdateFeed = `https://github.com/${publicRepository}/releases/latest/download/server-updates-docker.json`;
// GHCR names are lower case (.github/workflows/broker-image.yml pushes here).
export const publicImageRepository = `ghcr.io/${publicRepository.split('/')[0].toLowerCase()}/multitap-broker`;
export const dockerUpdatePlatform = 'linux-x64-docker';

const placeholder = feed => /[<>]|%3C|%3E/i.test(feed);
// MULTITAP_DOCKER_UPDATE_FEED: unset/empty = the project feed, `off` = no
// outbound check, otherwise an https URL without credentials, query or fragment.
export function dockerUpdateFeed(value) {
  if (value === undefined || value === '') return placeholder(defaultDockerUpdateFeed) ? null : defaultDockerUpdateFeed;
  if (value === 'off') return null;
  try { return feedUrl(value).href; } catch { throw Error('invalid_docker_update_feed'); }
}

const redirects = new Set([301, 302, 303, 307, 308]);
const failure = error => /^update_[a-z_]{1,60}$/.test(error?.message) ? error.message : 'update_download_failed';

// GET with at most `maxRedirects` https redirects (GitHub's latest/download
// link redirects twice), a 32 KiB body cap and one overall deadline. The
// signature, not the transport, decides whether the content is trusted.
export async function fetchFeed(url, { fetcher = fetch, timeoutMs = 8000, maxRedirects = 4, limit = 32768, userAgent = 'Multitap-Broker', allowInsecureHttp = false } = {}) {
  const controller = new AbortController(), timer = setTimeout(() => controller.abort(), timeoutMs); timer.unref?.();
  const allowed = target => (target.protocol === 'https:' || (allowInsecureHttp === true && target.protocol === 'http:')) && !target.username && !target.password;
  try {
    let target = new URL(url);
    if (!allowed(target)) throw Error('update_feed_invalid');
    for (let hop = 0; ; hop++) {
      const response = await fetcher(target.href, { redirect: 'manual', signal: controller.signal, headers: { Accept: 'application/json', 'User-Agent': userAgent } });
      if (redirects.has(response.status)) {
        await response.body?.cancel?.().catch(() => {});
        const location = response.headers.get('location');
        if (hop >= maxRedirects || !location) throw Error('update_feed_redirect_invalid');
        let next;
        try { next = new URL(location, target); } catch { throw Error('update_feed_redirect_invalid'); }
        if (!allowed(next)) throw Error('update_feed_redirect_invalid');
        next.hash = ''; target = next; continue;
      }
      if (response.status !== 200 || !response.body) { await response.body?.cancel?.().catch(() => {}); throw Error('update_download_failed'); }
      const length = response.headers.get('content-length');
      if (length !== null && (!/^\d+$/.test(length) || Number(length) > limit)) throw Error('update_download_size');
      const chunks = []; let total = 0;
      for await (const chunk of response.body) {
        total += chunk.length;
        if (total > limit) { controller.abort(); throw Error('update_download_size'); }
        chunks.push(Buffer.from(chunk));
      }
      return Buffer.concat(chunks, total);
    }
  } catch (error) { throw Error(failure(error)); }
  finally { clearTimeout(timer); }
}

// The commands an operator runs in the folder of compose.yaml. The version is
// a validated x.y.z, so it is safe inside the shell line.
export function dockerUpdateCommands(version) {
  compareVersion(version, version);
  return {
    kind: 'docker-compose', version,
    commands: [`sed -i '/^MULTITAP_VERSION=/d' .env && echo 'MULTITAP_VERSION=${version}' >> .env`, 'docker compose pull && docker compose up -d'],
    sourceCommands: ['git pull', 'docker compose -f compose.yaml -f compose.build.yaml up -d --build'],
  };
}

export class DockerReleaseCheck {
  constructor({ feed, currentVersion, publicKey = serverUpdatePublicKey, fetcher = fetch, now = Date.now, ttlMs = 10 * 60 * 1000, retryMs = 60 * 1000, forcedMs = 10 * 1000, waitMs = 3000, timeoutMs = 8000, allowInsecureHttp = false }) {
    compareVersion(currentVersion, currentVersion);
    Object.assign(this, { feed: feedUrl(feed, { allowInsecureHttp }).href, currentVersion, publicKey, fetcher, now, ttlMs, retryMs, forcedMs, waitMs, timeoutMs, allowInsecureHttp });
    this.state = { phase: 'idle' }; this.inflight = null; this.finishedAt = 0;
  }
  status() {
    const s = this.state, result = { state: s.phase, feedConfigured: true, applySupported: false, channel: 'docker-release-feed', currentVersion: this.currentVersion };
    if (s.checkedAt) result.checkedAt = s.checkedAt;
    if (s.errorCode) result.errorCode = s.errorCode;
    if (s.release) {
      result.latest = { version: s.release.version, releasedAt: s.release.releasedAt, changelog: s.release.changelog };
      result.releaseId = s.releaseId;
      if (s.phase === 'available') result.manual = dockerUpdateCommands(s.release.version);
    }
    return result;
  }
  // One request at a time for every administrator session.
  start() {
    if (this.inflight) return this.inflight;
    this.state = { ...this.state, phase: 'checking' };
    this.inflight = (async () => {
      try {
        const bytes = await fetchFeed(this.feed, { fetcher: this.fetcher, timeoutMs: this.timeoutMs, userAgent: 'Multitap-Broker/' + this.currentVersion, allowInsecureHttp: this.allowInsecureHttp });
        const { release, releaseId } = decodeFeed(bytes, this.publicKey);
        if (release.platform !== dockerUpdatePlatform) throw Error('update_platform_unsupported');
        this.state = { phase: compareVersion(release.version, this.currentVersion) > 0 ? 'available' : 'current', release, releaseId, checkedAt: new Date(this.now()).toISOString() };
      } catch (error) {
        this.state = { phase: 'failed', errorCode: failure(error), checkedAt: new Date(this.now()).toISOString() };
      } finally { this.finishedAt = this.now(); this.inflight = null; }
    })();
    return this.inflight;
  }
  stale() {
    if (this.state.phase === 'idle') return true;
    if (this.inflight) return false;
    return this.now() - this.finishedAt >= (this.state.phase === 'failed' ? this.retryMs : this.ttlMs);
  }
  // Server information: a cached answer, or a fresh check awaited briefly. A
  // slow feed leaves state `checking`, and the console polls until it settles.
  async discover({ authorize = () => {} } = {}) {
    if (this.stale()) { authorize(); this.start(); }
    if (this.inflight) await Promise.race([this.inflight, new Promise(resolve => { const t = setTimeout(resolve, this.waitMs); t.unref?.(); })]);
    return this.status();
  }
  // The administrator's 업데이트 확인. Repeated presses within a few seconds reuse the last answer.
  check() {
    if (!this.inflight && this.now() - this.finishedAt >= this.forcedMs) this.start();
    return { accepted: true };
  }
  apply() { throw new HttpError(409, 'update_manual_docker'); }
}

// console-update-v1: the admin console's server update on a Docker server that
// the install command set up (deploy/docker/multitap, "the admin console's
// server update"). This process still cannot reach Docker or root. Its only
// part is one small request file in <dir>/request, a folder of its own on the
// machine, and reading what the machine's helper writes into <dir>/state
// (root's folder, mounted read-only). The helper does exactly `multitap update`
// to the release the request names, and only when that release is the newest
// public one and newer than the one running: nothing here can choose what else
// runs on the machine or take the server back to an older release.
//   state/helper.json  {schema:1, protocol, commands:['update', …]}: the helper is installed, and what it does
//   state/update.json  the last request it took: its operation, the two releases, its state
//   request/update.json {schema, operationId, version, fromVersion}: written here, taken there
// Without the helper (a Compose install of one's own, or an install command
// from before 1.2.29 whose helper is not set up yet) this is the read-only
// check above, with its commands.
export const consoleUpdateProtocol = 'console-update-v1';
const uuid = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/;
const isoTime = /^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ$/;
const helperStates = new Set(['verifying', 'downloading', 'backing_up', 'applying', 'restarting', 'health_check', 'succeeded', 'rolled_back', 'failed', 'recovery_required']);
// MULTITAP_CONSOLE_UPDATE_DIR (compose.yaml): unset = no helper, the read-only check.
export function consoleUpdateDir(value) {
  if (value === undefined || value === '') return null;
  if (typeof value !== 'string' || !/^\/[A-Za-z0-9_./-]{1,120}$/.test(value) || value.split('/').includes('..')) throw Error('invalid_console_update_dir');
  return value;
}
const exactKeys = (value, keys) => value && typeof value === 'object' && !Array.isArray(value) && Object.keys(value).length === keys.length && keys.every(key => Object.hasOwn(value, key));
export function readSmall(path, limit = 4096) {
  try { const stat = lstatSync(path); if (!stat.isFile() || stat.size > limit) return null; return readFileSync(path, 'utf8'); } catch { return null; }
}
// The helper is set up on this machine, does that, and can be asked: 'update' here, 'restore' in docker-restore.mjs.
export function consoleHelperDoes(dir, command) {
  let value; try { value = JSON.parse(readSmall(join(dir, 'state', 'helper.json'))); } catch { return false; }
  if (!exactKeys(value, ['schema', 'protocol', 'commands']) || value.schema !== 1 || value.protocol !== consoleUpdateProtocol || !Array.isArray(value.commands) || !value.commands.includes(command)) return false;
  try { accessSync(join(dir, 'request'), constants.W_OK); return true; } catch { return false; }
}
// What the helper wrote about the last request, or null for anything else.
export function decodeConsoleOperation(text) {
  let v; try { v = JSON.parse(text); } catch { return null; }
  if (!exactKeys(v, ['schema', 'operationId', 'fromVersion', 'toVersion', 'state', 'errorCode', 'startedAt', 'updatedAt']) || v.schema !== 1 || !helperStates.has(v.state)) return null;
  // A request the helper could not read has no operation and no releases: it still says that one was refused.
  if (typeof v.operationId !== 'string' || (v.operationId !== '' && !uuid.test(v.operationId))) return null;
  for (const name of ['fromVersion', 'toVersion']) if (typeof v[name] !== 'string' || (v[name] !== '' && !versionPattern.test(v[name]))) return null;
  if (v.errorCode !== null && (typeof v.errorCode !== 'string' || !/^update_[a-z_]{1,60}$/.test(v.errorCode))) return null;
  if (!isoTime.test(v.startedAt) || !isoTime.test(v.updatedAt) || !Number.isFinite(Date.parse(v.startedAt)) || !Number.isFinite(Date.parse(v.updatedAt))) return null;
  return v;
}

export class DockerConsoleUpdate extends DockerReleaseCheck {
  // pickupMs: how long a request may wait for the helper to take it. resultMs:
  // how long the end of an update stays on the page. stuckMs: a state that has
  // not moved for this long is an update that was cut off (the machine went
  // down in the middle); the longest step, the wait for the new release, takes
  // at most three minutes.
  constructor({ consoleDir, pickupMs = 30000, resultMs = 30 * 60 * 1000, stuckMs = 20 * 60 * 1000, ...options }) {
    super(options);
    // The setting itself is checked where it is read (consoleUpdateDir, config.mjs).
    if (typeof consoleDir !== 'string' || !consoleDir) throw Error('invalid_console_update_dir');
    this.dir = consoleDir;
    Object.assign(this, { pickupMs, resultMs, stuckMs });
    this.pending = null; this.lost = null; this.dismissed = null;
  }
  helperReady() { return consoleHelperDoes(this.dir, 'update'); }
  operation() { const text = readSmall(join(this.dir, 'state', 'update.json')); return text === null ? null : decodeConsoleOperation(text); }
  stuck(op, now) { return activePhases.has(op.state) && !(now - Date.parse(op.updatedAt) < this.stuckMs); }
  // An update was asked for and may still be taken, or is under way.
  installing(now = this.now(), op = this.operation()) { return (!!this.pending && now - this.pending.at < this.pickupMs) || (!!op && activePhases.has(op.state) && !this.stuck(op, now)); }
  // The release the helper's last update brought here, and when: it ran on this machine, whatever the data says that
  // somebody may have put back since (`multitap restore` of the copy made before that update).
  brought() { const op = this.operation(); return op?.state === 'succeeded' && op.toVersion ? { version: op.toVersion, at: Date.parse(op.updatedAt) } : null; }
  // How the last request the helper took ended without its release, also after that end was put away; null otherwise.
  outcome(operationId) {
    const op = this.operation();
    if (!op || op.operationId !== operationId || op.state === 'succeeded' || op.toVersion === this.currentVersion) return null;
    if (activePhases.has(op.state)) return this.stuck(op, this.now()) ? { state: 'failed', errorCode: 'update_interrupted' } : null;
    return { state: op.state, errorCode: op.errorCode ?? 'update_failed' };
  }
  // The request that was never taken is taken back, so that it cannot start later on its own.
  withdraw(operationId) {
    const target = join(this.dir, 'request', 'update.json');
    try { if (JSON.parse(readSmall(target) ?? 'null')?.operationId === operationId) unlinkSync(target); } catch { /* gone already */ }
  }
  status() {
    const base = super.status();
    if (!this.helperReady()) return base;
    const result = { ...base, applySupported: true, channel: 'docker-console-update' };
    delete result.manual;
    const now = this.now(), op = this.operation();
    if (this.pending) {
      if (op?.operationId === this.pending.operationId) this.pending = null;
      else if (now - this.pending.at < this.pickupMs) return { ...result, state: 'verifying', operationId: this.pending.operationId };
      else { this.withdraw(this.pending.operationId); this.lost = { operationId: this.pending.operationId, at: now }; this.pending = null; }
    }
    if (this.lost) {
      if (this.lost.operationId !== this.dismissed && now - this.lost.at < this.resultMs) return { ...result, state: 'failed', errorCode: 'update_helper_unavailable', operationId: this.lost.operationId };
      this.lost = null;
    }
    if (!op || op.operationId === '' || op.operationId === this.dismissed) return result;
    if (activePhases.has(op.state)) {
      if (!this.stuck(op, now)) return { ...result, state: op.state, operationId: op.operationId };
      // Cut off after its release had started: that release runs, and nothing of the update is left to do.
      return op.toVersion === this.currentVersion ? result : { ...result, state: 'failed', errorCode: 'update_interrupted', operationId: op.operationId };
    }
    const age = now - Date.parse(op.updatedAt);
    if (!(age >= -60000 && age < this.resultMs)) return result;
    // The new release reads the end of its own update; the one that came back after a failed one, why.
    if (op.state === 'succeeded') return op.toVersion === this.currentVersion ? { ...result, state: 'succeeded', operationId: op.operationId } : result;
    if (op.fromVersion === this.currentVersion) return { ...result, state: op.state, errorCode: op.errorCode ?? 'update_failed', operationId: op.operationId };
    return result;
  }
  // 업데이트 확인 also puts away the end of the last update, so that the release can be tried again.
  check() {
    const op = this.operation();
    if (op && (!activePhases.has(op.state) || this.stuck(op, this.now()))) this.dismissed = op.operationId;
    if (this.lost) this.dismissed = this.lost.operationId;
    this.lost = null;
    return super.check();
  }
  apply({ releaseId, fromVersion } = {}) {
    if (!this.helperReady()) throw new HttpError(409, 'update_manual_docker');
    const now = this.now();
    if (this.installing(now)) throw new HttpError(409, 'update_busy');
    // What the console shows must be the release offered: the end of a failed
    // update is put away by 업데이트 확인 first, as on the native updater.
    const s = this.state;
    if (this.status().state !== 'available' || s.phase !== 'available' || !s.release || releaseId !== s.releaseId) throw new HttpError(409, 'update_check_required');
    if (fromVersion !== this.currentVersion) throw new HttpError(409, 'update_version_changed');
    const operationId = randomUUID();
    const body = JSON.stringify({ schema: 1, operationId, version: s.release.version, fromVersion: this.currentVersion }) + '\n';
    const target = join(this.dir, 'request', 'update.json'), temporary = join(this.dir, 'request', '.update-' + operationId + '.tmp');
    // Whole or not at all: the helper wakes when update.json appears.
    try { writeFileSync(temporary, body, { flag: 'wx', mode: 0o600 }); renameSync(temporary, target); }
    catch { try { unlinkSync(temporary); } catch { /* not written */ } throw new HttpError(503, 'server_update_unavailable'); }
    this.pending = { operationId, at: now }; this.lost = null; this.dismissed = null;
    return { accepted: true, operationId };
  }
}

// The broker's server update source. An updater socket (the native install, or
// a root Docker updater) keeps the full check/apply path unchanged; a Docker
// install with the console helper's folder gets the console update, and
// without it the read-only signed feed check.
export function selectServerUpdate(config, currentVersion) {
  if (config.updateSocket) return new ServerUpdateClient(config.updateSocket);
  if (config.deploymentKind === 'docker' && config.dockerUpdateFeed && config.consoleUpdateDir) return new DockerConsoleUpdate({ feed: config.dockerUpdateFeed, currentVersion, consoleDir: config.consoleUpdateDir });
  if (config.deploymentKind === 'docker' && config.dockerUpdateFeed) return new DockerReleaseCheck({ feed: config.dockerUpdateFeed, currentVersion });
  return null;
}
