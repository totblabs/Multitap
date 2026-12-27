// console-restore-v1: 백업·복원 in the admin console of a Docker server that the
// install command set up (deploy/docker/multitap, "the admin console's restore").
// As with the server update (docker-update-check.mjs), this process reaches
// neither Docker nor root. BackupService (backup.mjs) has read the file, put the
// database and the vault key to install into its staging folder on the data
// volume, and taken the admission fence. This side then does what the native
// updater's engine does through the same probe (update/restore-engine.mjs): it
// waits for work the server itself has under way, ends the connections, and
// leaves one small request file. The machine's helper takes that: it stops this
// server, copies the data, has this release's own restore code (restore-cli.mjs)
// put the two files in place, starts the server and waits until it answers. If
// it does not, the copy goes back.
//
// The request names the operation and says what the two files are: no path, no
// address, no secret. A forged one could do nothing that this server's account
// cannot already do to its own data.
//   state/helper.json     its commands name 'restore': the machine's command knows this
//   request/restore.json  {schema, operationId, fromVersion, database, vault, schemaVersion}: written here, taken there
//   state/restore.json    the last request it took: its operation, its state, why it ended
// Without such a helper the console names the command instead (dockerRestoreCommand, backup.mjs).
import { renameSync, unlinkSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { HttpError } from './errors.mjs';
import { consoleHelperDoes, readSmall } from './docker-update-check.mjs';
import { restoreActiveStates, restoreProtocol, restoreTerminalStates } from '../update/restore-engine.mjs';
import { serverAccessQuiescence } from '../update/server-access-engine.mjs';
import { versionPattern } from '../update/protocol.mjs';

const uuid = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/, hex = /^[0-9a-f]{64}$/, isoTime = /^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ$/;
const exact = (value, keys) => value !== null && typeof value === 'object' && !Array.isArray(value) && Object.keys(value).length === keys.length && keys.every(key => Object.hasOwn(value, key));
const helperStates = new Set(['applying', 'health_check', ...restoreTerminalStates]);
const fail = code => { throw Error('restore_' + code); };
const codeOf = error => /^restore_[a-z_]{1,80}$/.test(error?.message) ? error.message : 'restore_failed';

// What the helper wrote about the last request it took, or null for anything else.
export function decodeConsoleRestore(text) {
  let v; try { v = JSON.parse(text); } catch { return null; }
  if (!exact(v, ['schema', 'operationId', 'state', 'errorCode', 'startedAt', 'updatedAt']) || v.schema !== 1 || !helperStates.has(v.state)) return null;
  // A request the helper could not read has no operation: it still says that one was refused.
  if (typeof v.operationId !== 'string' || (v.operationId !== '' && !uuid.test(v.operationId))) return null;
  if (v.errorCode !== null && (typeof v.errorCode !== 'string' || !/^restore_[a-z_]{1,60}$/.test(v.errorCode))) return null;
  if (!isoTime.test(v.startedAt) || !isoTime.test(v.updatedAt) || !Number.isFinite(Date.parse(v.startedAt)) || !Number.isFinite(Date.parse(v.updatedAt))) return null;
  return v;
}

export class DockerConsoleRestore {
  // maxWaitMs, endWaitMs: as the updater's engine. pickupMs: how long a request
  // may wait for the helper to take it, and as long again for its first word
  // about one it has taken. resultMs: how long its end is told.
  // stuckMs: a state that has not moved for this long is a restore that was cut
  // off; the longest step, the copy of the data, may take ten minutes.
  constructor({ consoleDir, currentVersion, otherBusy = () => false, now = Date.now, sleep = ms => new Promise(resolve => setTimeout(resolve, ms)), maxWaitMs = 120000, endWaitMs = 15000, pollMs = 1000, pickupMs = 30000, resultMs = 30 * 60 * 1000, stuckMs = 20 * 60 * 1000 }) {
    if (typeof consoleDir !== 'string' || !consoleDir) throw Error('invalid_console_update_dir');
    if (!versionPattern.test(currentVersion)) throw Error('restore_version_invalid');
    Object.assign(this, { dir: consoleDir, currentVersion, otherBusy, now, sleep, maxWaitMs, endWaitMs, pollMs, pickupMs, resultMs, stuckMs });
    this.hooks = null; this.mine = null; this.task = Promise.resolve();
  }
  // http.mjs: what is open and under way here, and the end of every connection.
  attach(hooks) { this.hooks = hooks; }
  ready() { return consoleHelperDoes(this.dir, 'restore'); }
  taken() { const text = readSmall(join(this.dir, 'state', 'restore.json')); return text === null ? null : decodeConsoleRestore(text); }
  // The request that was never taken is taken back, so that it cannot start later on its own. False when it is gone:
  // the helper has it then, and says in state/ what becomes of it.
  withdraw(operationId) {
    const target = join(this.dir, 'request', 'restore.json');
    try { if (JSON.parse(readSmall(target) ?? 'null')?.operationId !== operationId) return false; unlinkSync(target); return true; } catch { return false; }
  }
  end(operationId, errorCode) { this.mine = { ...(this.mine?.blockers?.length && errorCode === 'restore_idle_timeout' ? { blockers: this.mine.blockers } : {}), operationId, state: 'failed', errorCode, completedAt: new Date(this.now()).toISOString() }; }
  view() {
    const now = this.now(), op = this.taken();
    // What the helper says about this process's own request is what counts from then on.
    if (this.mine && op?.operationId === this.mine.operationId) this.mine = null;
    if (this.mine?.state === 'applying') {
      const { operationId, requestedAt } = this.mine, waited = now - requestedAt;
      // One that the helper could not read is answered without its operation.
      if (op?.operationId === '' && Date.parse(op.updatedAt) >= requestedAt - 1000) this.end(operationId, op.errorCode ?? 'restore_failed');
      // Nobody came for it; or whoever took it ended before it had said so.
      else if (waited >= this.pickupMs && this.withdraw(operationId)) this.end(operationId, 'restore_helper_unavailable');
      else if (waited >= this.pickupMs * 2) this.end(operationId, 'restore_interrupted');
    }
    if (this.mine) { const { requestedAt, ...rest } = this.mine; return { ...rest, busy: restoreActiveStates.has(rest.state) }; }
    if (!op || op.operationId === '') return { state: 'idle', busy: false };
    const age = now - Date.parse(op.updatedAt), finished = restoreTerminalStates.has(op.state);
    if (!finished) return age < this.stuckMs ? { operationId: op.operationId, state: op.state, busy: true } : { operationId: op.operationId, state: 'failed', errorCode: 'restore_interrupted', busy: false };
    if (!(age >= -60000 && age < this.resultMs)) return { state: 'idle', busy: false };
    return { operationId: op.operationId, state: op.state, ...(op.state === 'succeeded' ? {} : { errorCode: op.errorCode ?? 'restore_failed' }), completedAt: op.updatedAt, busy: false };
  }
  // Never refused: BackupService ends the fence of a restore by what this says, also once the helper is gone.
  async status() { return { protocol: restoreProtocol, supported: this.ready(), ...this.view() }; }
  // BackupService has checked who asks, staged the two files and holds the fence.
  async apply(input, context) {
    if (!exact(input, ['operationId', 'database', 'vault', 'schemaVersion', 'confirm']) || input.confirm !== true || !uuid.test(input.operationId ?? '') ||
        !exact(input.database, ['sha256', 'size']) || !hex.test(input.database.sha256 ?? '') || !Number.isSafeInteger(input.database.size) || input.database.size < 512 ||
        !exact(input.vault, ['sha256']) || !hex.test(input.vault.sha256 ?? '') || !Number.isSafeInteger(input.schemaVersion) || input.schemaVersion < 1) throw new HttpError(400, 'restore_command_invalid');
    if (context?.fence?.operationId !== input.operationId) throw new HttpError(409, 'restore_fence_invalid');
    // 409: nothing was asked for, and the fence opens at once (BackupService).
    if (!this.hooks || !this.ready()) throw new HttpError(409, 'restore_unavailable');
    if (this.view().busy || this.otherBusy()) throw new HttpError(409, 'restore_busy');
    this.mine = { operationId: input.operationId, state: 'waiting_idle', blockers: [] };
    this.task = this.perform(input);
    return { accepted: true, operationId: input.operationId, state: 'waiting_idle' };
  }
  observe() {
    const report = this.hooks.activity();
    if (report?.protocol !== 'server-access-activity-v1' || report.fence !== true) fail('fence_lost');
    const { blockers, open } = serverAccessQuiescence(report);
    return { blockers: blockers.map(row => ({ code: row.code.replace(/^server_access_/, 'restore_'), count: row.count })), open };
  }
  // A Host update already sent, a display or VM setting change and a power task
  // are bounded by their own time limits; they are waited for, not cut.
  async settle() {
    const deadline = this.now() + this.maxWaitMs;
    while (true) {
      const { blockers } = this.observe();
      this.mine = { ...this.mine, blockers, ...(blockers.length ? { waitUntil: new Date(deadline).toISOString() } : { waitUntil: undefined }) };
      if (!blockers.length) return;
      if (this.now() >= deadline) fail('idle_timeout');
      await this.sleep(this.pollMs);
    }
  }
  // Two reports in a row without a connection.
  async endConnections() {
    const deadline = this.now() + this.endWaitMs, pause = Math.min(250, this.pollMs);
    for (let quiet = 0; ;) {
      const { blockers, open } = this.observe();
      if (blockers.length) fail('activity_changed');
      if (!open) { if (++quiet === 2) return; } else {
        quiet = 0;
        if (this.now() >= deadline) fail('connections_busy');
        const ended = this.hooks.endConnections();
        if (ended?.protocol !== 'server-access-connections-v1' || ended.fence !== true) fail('fence_lost');
      }
      await this.sleep(pause);
    }
  }
  async perform(input) {
    const { operationId } = input;
    try {
      await this.settle();
      await this.endConnections();
      const body = JSON.stringify({ schema: 1, operationId, fromVersion: this.currentVersion, database: { sha256: input.database.sha256, size: input.database.size }, vault: { sha256: input.vault.sha256 }, schemaVersion: input.schemaVersion }) + '\n';
      const target = join(this.dir, 'request', 'restore.json'), temporary = join(this.dir, 'request', '.restore-' + operationId + '.tmp');
      // Whole or not at all: the helper wakes when restore.json appears.
      try { writeFileSync(temporary, body, { flag: 'wx', mode: 0o600 }); renameSync(temporary, target); }
      catch { try { unlinkSync(temporary); } catch { /* not written */ } fail('helper_unavailable'); }
      this.mine = { operationId, state: 'applying', requestedAt: this.now() };
    } catch (error) { this.end(operationId, codeOf(error)); }
  }
}

// The restore client of a Docker install whose console folder is there; the
// helper itself is looked for at every question, since an update of the
// machine's command can bring it while the server runs.
export function selectDockerRestore(config, currentVersion, { serverUpdate = null } = {}) {
  if (config.updateSocket || config.deploymentKind !== 'docker' || !config.consoleUpdateDir || !config.selfAccess) return null;
  return new DockerConsoleRestore({ consoleDir: config.consoleUpdateDir, currentVersion, otherBusy: () => serverUpdate?.installing?.() === true });
}
