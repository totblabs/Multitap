// One activity timeline from three independent sources: administrator and
// server audit records (inventory), Windows client diagnostics and Host
// diagnostics events. Each entry keeps its source; times are as reported by
// that source (client/Host PCs use their own clocks).
import { el, button, stateDot, facts, board, detailWindow, clock, day, date, emptyState, fixed, integer, ms } from './dom.js';
import { own, messages, clientEvents, clientCodes, hostEvents, hostActions, hostClipboardWin32Text, hostUpdateEventStates, hostUpdateEventCodes, hostUpdateStateText, valueNames, endModules, endReasons, eventLabel, windowsStopDetail, auditFailures, hostUpdateCodeText, serverUpdateCodeText, hostMediaDropText, hostPrintText, hostPrintDefaultReasonText, hostDriveText, hostDriveErrorText, hostChannelCloseCodes, hostChannelCloseText, hostUsbText, usbControllerCodes, usbControllerText, hostDisplayInventoryText, hostUsbReasons, usbRequestClassText, usbErrnoLabel, clientUsbText, clientUsbBack, hostClipboardStageText, hostClipboardFormatText, hostClipboardNoteText, hostClipboardFormatBits, hostClipboardReasons, hostClipboardCauses, hostClipboardCauseText, hostConsoleParkText, hostConsoleParkRefusalText, hostConsoleParkCauseText, hostInputKindText, hostInputLevelText, hostInputInjectorReasonText, hostFinishStepText, hostFinishDisplayCodes, hostFinishWinfspCodes, hostFinishCodeText, hostRemovalReasons, hostRemovalReasonText, hostRemovalCertificates, hostRemovalCertificateText, hostLiveReportKinds, hostLiveReportCodes, hostLiveReportText, hostLiveReportUsuallyText, hostCrashPrograms, hostCrashModules, hostUdpProbeText, hostUdpPathText, hostUdpPathReasonText, hostHeldText, hostHeldPartText, hostHeldRequestText, hostSlowCommandText, hostDisplayCallText, hostSpeakerMuteText, hostSpeakerMuteCauseText, hostSpeakerMuteStepText, hostSpeakerText, hostSpeakerBarText, hostSpeakerCauseText, hostSpeakerFaultText, hostThumbnailText, hostBootStages, failureAdvice, loginFailureAdvice, consoleProofCodeText } from './labels.js';
import { connectionName } from './proxmoxes.js';
import { t } from './i18n.js';

const uuid = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/i;
const powerActions = { start: t('common.150'), shutdown: t('timeline.1'), reboot: t('common.46'), 'power-cycle': t('common.46'), stop: t('timeline.2') };
// Automatic bookkeeping of every Proxmox synchronisation; hidden by default. A check of the registered VMs is that when
// its record holds a number alone: servers up to 1.2.115 wrote one each time a page was opened, whatever was found.
export const routineAudit = e => e.event === 'proxmox_synchronized' || (e.event === 'registered_hosts_refreshed' && !String(e.subject ?? '').includes(':')) || (e.event === 'integration_updated' && /^proxmox_(sync|token_status)(:[1-9]\d*)?$/.test(e.subject ?? ''));
const settingNames = { proxmox: t('timeline.3'), proxmox_sync: t('timeline.4'), proxmox_token_status: t('timeline.5'), proxmox_initialized: t('timeline.6') };

// Why the server itself closed an open Console (server/src/console-relay.mjs); the other ends of a Console have no words here.
const consoleEnds = { console_idle: t('timeline.consoleIdle'), console_proxmox_silent: t('timeline.consoleProxmoxSilent') };
const recordsEvents = { records_file_replaced: t('timeline.recordsFileReplaced'), records_file_unavailable: t('timeline.recordsFileUnavailable'), records_disk_low: t('timeline.recordsDiskLow'),
  records_file_damaged: t('timeline.recordsFileDamaged'), records_move_failed: t('timeline.recordsMoveFailed') };
// serverName(n): what Proxmox number n is called now.
export function auditEntry(e, usersById, desktopsById, serverName = n => connectionName(null, n)) {
  const entry = { key: 'audit:' + e.id, time: e.created_at, source: 'audit', event: e.event, title: eventLabel(e.event), detail: [], failure: auditFailures.has(e.event), desktopId: null, userId: null, account: null, routine: routineAudit(e) };
  const actor = usersById.get(e.actor);
  entry.actor = actor ? actor.username : ['host_enrolled', 'host_channel_closed', 'host_machine_changed', 'windows_stopped'].includes(e.event) ? 'Host' : ['server-admin', 'server'].includes(e.actor) ? t('common.146') : ['unverified-host', 'request-owner'].includes(e.actor) ? t('timeline.7') : uuid.test(e.actor) ? t('common.71') : e.actor;
  entry.actorId = actor?.id ?? null;
  let tokens = [];
  if (e.subject?.startsWith('{')) { try { const value = JSON.parse(e.subject); tokens = [value.desktopId]; if (value.mode) entry.detail.push(t('common.67')); if (value.status) entry.detail.push(String(value.status)); if (e.event === 'console_ended' && own(consoleEnds, value.code)) { entry.code = value.code; entry.codeLabel = consoleEnds[value.code]; entry.detail.push(entry.codeLabel); } } catch { tokens = []; } }
  else tokens = String(e.subject ?? '').split(':');
  for (const token of tokens) {
    if (!entry.desktopId && desktopsById.has(token)) entry.desktopId = token;
    else if (!entry.userId && usersById.has(token)) { entry.userId = token; entry.account = usersById.get(token).username; }
  }
  const rest = tokens.slice(1);
  if (e.event.startsWith('host_update_') && rest[0]?.includes('>')) { const [from, to] = rest[0].split('>'); entry.detail.push(`${from} → ${to}`); if (rest[1] && rest[1] !== '-' && rest[1] !== 'admin' && rest[1] !== 'client' && rest[1] !== 'auto') { entry.code = rest[1]; entry.codeLabel = own(hostUpdateCodeText, rest[1]); } if (rest[1] === 'client') entry.detail.push(t('timeline.8')); if (rest[1] === 'auto') entry.detail.push(t('timeline.autoUpdate')); if (rest.includes('disconnect')) entry.detail.push(t('timeline.9')); if (rest.includes('restart_required')) entry.detail.push(t('timeline.10')); }
  // desktopId:version:code (server/src/host-auto-update.mjs): the desktop whose failure stopped the version, and why.
  else if (e.event === 'host_auto_update_stopped' && /^\d{1,6}\.\d{1,6}\.\d{1,6}$/.test(rest[0] ?? '')) { entry.detail.push('Host ' + rest[0]); if (rest[1] && rest[1] !== '-') { entry.code = rest[1]; entry.codeLabel = own(hostUpdateCodeText, rest[1]) ?? null; } }
  // from>to, and version:code (server/src/server-auto-update.mjs).
  else if (['server_auto_update_requested', 'server_auto_updated'].includes(e.event) && tokens[0]?.includes('>')) entry.detail.push(tokens[0].replace('>', ' → '));
  else if (e.event === 'server_auto_update_stopped') { entry.detail.push(tokens[0]); if (rest[0]) { entry.code = rest[0]; entry.codeLabel = own(serverUpdateCodeText, rest[0]) ?? null; if (rest[0] === 'went_back') entry.failure = false; } }
  // desktopId:action[:force] (server/src/pc-power.mjs, pc-power-force-v1): the person agreed to force it if it is locked.
  else if (e.event.startsWith('power_') && own(powerActions, rest[0])) { entry.detail.push(own(powerActions, rest[0])); if (rest[1] === 'force') entry.detail.push(t('timeline.forced')); }
  else if (e.event === 'display_requested' && rest[0]) entry.detail.push(t('timeline.11', { value: rest[0] }));
  // desktopId:reason:detail:ended sessions (server/src/relay.mjs dropHost).
  else if (e.event === 'host_channel_closed') { entry.code = rest[1] || rest[0] || null; entry.codeLabel = entry.code ? own(clientCodes, entry.code) ?? null : null; if (Number(rest[2]) > 0) entry.detail.push(t('timeline.12', { Number: Number(rest[2]) })); }
  // desktopId:seconds:reason:code:graphics (server/src/host-diagnostics.mjs windowsStopSubject).
  else if (e.event === 'windows_stopped') { if (rest[1] === 'bugcheck') entry.code = rest[2]; entry.detail.push(...windowsStopDetail(rest)); entry.codeLabel = entry.detail[0]; }
  // desktopId:code (server/src/relay.mjs auditConsoleProof).
  else if (['stream_console_unverified', 'stream_console_identity_refused'].includes(e.event) && rest[0]) { entry.code = rest[0]; entry.codeLabel = own(consoleProofCodeText, rest[0]) ?? null; if (entry.codeLabel) entry.detail.push(entry.codeLabel); }
  else if (['display_completed', 'console_resume_completed'].includes(e.event) && rest.length) { entry.code = rest.filter(Boolean).join(':'); if (e.event === 'display_completed' && rest[0] && rest[0] !== 'succeeded' && rest[0] !== 'completed') entry.failure = true; }
  else if (e.event === 'assignments_replaced') { const added = rest.find(t => t.startsWith('+')), removed = rest.find(t => t.startsWith('-')); entry.detail.push(t('timeline.13', { slice: added?.slice(1) ?? 0, slice2: removed?.slice(1) ?? 0 })); }
  // hostId:desktopId:count, desktopId:count and count (server/src/store.mjs): how many assignments went with the Host.
  else if (e.event === 'host_registration_removed' && /^\d+$/.test(rest[1] ?? '')) entry.detail.push(t('timeline.14', { Number: Number(rest[1]) }));
  else if (e.event === 'desktop_assignments_removed' && /^\d+$/.test(rest[0] ?? '')) entry.detail.push(t('timeline.14', { Number: Number(rest[0]) }));
  // desktopId:oldNode:oldVmid:newNode:newVmid (server/src/store.mjs relocateRegisteredVm).
  else if (e.event === 'desktop_vm_relocated' && rest.length === 4 && /^\d+$/.test(rest[1]) && /^\d+$/.test(rest[3])) entry.detail.push(t('timeline.vmRelocated', { fromNode: rest[0], fromVmid: rest[1], toNode: rest[2], toVmid: rest[3] }));
  // ... and with :oldConnection:newConnection when it went to another Proxmox.
  else if (e.event === 'desktop_vm_relocated' && rest.length === 6 && [1, 3, 4, 5].every(index => /^\d+$/.test(rest[index]))) entry.detail.push(t('timeline.vmMoved', { from: serverName(Number(rest[4])), fromNode: rest[0], fromVmid: rest[1], to: serverName(Number(rest[5])), toNode: rest[2], toVmid: rest[3] }));
  // connection:name or "-":address (server/src/admin-proxmox.mjs), as they were then.
  else if (e.event.startsWith('proxmox_connection_') && /^\d+$/.test(tokens[0] ?? '')) entry.detail.push(...[tokens.slice(1, -1).join(':'), tokens.length > 1 ? tokens.at(-1) : ''].filter(text => text && text !== '-'));
  else if (e.event === 'hostless_assignments_removed' && /^\d+$/.test(tokens[0] ?? '')) entry.detail.push(t('timeline.14', { Number: Number(tokens[0]) }));
  // operationId:people:connections (server/src/http.mjs, a save of the server access settings).
  else if (e.event === 'server_access_connections_ended' && /^\d+$/.test(rest[0] ?? '') && /^\d+$/.test(rest[1] ?? '')) entry.detail.push(t('timeline.15', { Number: Number(rest[0]), Number2: Number(rest[1]) }));
  // operationId:address (server/src/self-access.mjs): the address to prove from outside, proven or not; the one a save went back for.
  else if (['server_access_outside_started', 'server_access_outside_confirmed', 'server_access_outside_expired', 'server_access_rolled_back'].includes(e.event) && rest.length && rest.join(':')) entry.detail.push(rest.join(':'));
  // The backup dialog asked for the administrator's password again and it was wrong (server/src/admin-http.mjs): the
  // record has no subject, its event is its reason.
  // server/src/records.mjs: what became of the app and Host records (the subject is SQLite's code or the byte limit).
  else if (own(recordsEvents, e.event)) { entry.code = e.event; entry.codeLabel = recordsEvents[e.event]; }
  else if (e.event === 'backup_reauthentication_failed') { entry.code = 'current_password_incorrect'; entry.codeLabel = t('timeline.backupPasswordWrong'); }
  // desktopId:code (server/src/pc-power.mjs): why no wake packet left, the system's error code (EPERM...) or unknown.
  else if (e.event === 'pc_wake_failed' && /^[A-Za-z][A-Za-z0-9_]{0,31}$/.test(rest[0] ?? '')) { entry.code = rest[0]; entry.codeLabel = rest[0] === 'unknown' ? t('timeline.wakeFailedUnknown') : rest[0] === 'NO_LAN_SENDER' ? t('timeline.wakeFailedNoLan') : rest[0] === 'RELAY_NO_ANSWER' ? t('timeline.wakeFailedRelayNoAnswer') : rest[0].startsWith('RELAY_') ? t('timeline.wakeFailedRelay', { code: rest[0].slice(6).toLowerCase() }) : t('timeline.wakeFailedCode', { code: rest[0] }); }
  // desktopId:action (server/src/pc-power.mjs): what the PC's Windows took and did not carry out.
  else if (e.event === 'pc_power_timeout' && ['shutdown', 'reboot'].includes(rest[0])) { entry.detail.push(powerActions[rest[0]]); entry.code = 'windows_still_on'; entry.codeLabel = t('timeline.stillOn'); }
  // desktopId:on|off:code (host-awake-v1): which way 절전하지 않기 was asked, and why the PC did not change it.
  else if (e.event === 'pc_awake_failed' && ['on', 'off'].includes(rest[0])) { entry.detail.push(t(rest[0] === 'on' ? 'timeline.awakeOn' : 'timeline.awakeOff')); if (/^[a-z_]{1,31}$/.test(rest[1] ?? '')) { entry.code = rest[1]; entry.codeLabel = t(rest[1] === 'no_answer' ? 'timeline.awakeNoAnswer' : rest[1] === 'request_failed' ? 'timeline.awakeRequestFailed' : rest[1] === 'save_failed' ? 'timeline.awakeSaveFailed' : 'timeline.awakeUnknown'); } }
  // desktopId:host:relayDesktopId (wake-relay-v1): the desktop whose Host sent the packet (a server that can send has a row of its own).
  else if (e.event === 'pc_wake_sent' && rest[0] === 'host' && desktopsById.has(rest[1])) entry.detail.push(t('timeline.wakeVia', { name: desktopsById.get(rest[1]).name }));
  // VMs:not readable:code (server/src/store.mjs keepVmCheck): a check that found something else than the one before it.
  // From the second Proxmox on it begins with n and its number.
  else if (e.event === 'registered_hosts_refreshed' && /^\d+$/.test((/^n\d+$/.test(tokens[0]) ? rest[1] : rest[0]) ?? '')) {
    if (/^n\d+$/.test(tokens[0])) { entry.detail.push(serverName(Number(tokens.shift().slice(1)))); rest.shift(); }
    const count = Number(tokens[0]), missed = Number(rest[0]);
    if (rest[1]) { entry.code = rest[1]; entry.codeLabel = own(messages, rest[1]) ?? null; }
    else entry.detail.push(missed ? t('timeline.vmsMissed', { count, missed }) : t('timeline.vmsChecked', { count }));
    entry.failure = !!rest[1] || missed > 0;
  }
  // The kept settings and findings of the second Proxmox and later end in its number.
  else if (e.event === 'integration_updated' && own(settingNames, tokens[0]) && /^\d+$/.test(rest[0] ?? '')) entry.detail.push(own(settingNames, tokens[0]), serverName(Number(rest[0])));
  else if (e.event === 'integration_updated') entry.detail.push(own(settingNames, e.subject) ?? e.subject);
  else if (e.event === 'proxmox_synchronized') entry.detail.push(t('timeline.16', { subject: e.subject }));
  // threshold:expiry date:fingerprint prefix (certificate-expiry.mjs).
  else if (e.event === 'tls_certificate_expiring') entry.detail.push(t('timeline.17', { value: tokens[0] }), t('timeline.18', { value: tokens[1] ?? t('common.17') }));
  else if (e.event === 'login_failed') { entry.code = e.subject || null; if (e.actor) entry.detail.push(t('timeline.19', { actor: e.actor })); }
  // userId:count (failed codes within one minute) and userId:minutes | userId:day (server/src/mfa.mjs).
  else if (e.event === 'mfa_failed' && /^\d{1,6}$/.test(rest[0] ?? '')) entry.detail.push(t('timeline.mfaFailed', { count: Number(rest[0]) }));
  else if (e.event === 'mfa_locked' && rest[0] === 'day') entry.detail.push(t('timeline.mfaLockedDay'));
  else if (e.event === 'mfa_locked' && /^\d{1,3}$/.test(rest[0] ?? '')) entry.detail.push(t('timeline.mfaLockedMinutes', { minutes: Number(rest[0]) }));
  return entry;
}
// Virtual display adapter inventory and cleanup (hostAction 273, labels.js hostDisplayInventoryText).
function displayInventoryDetail(v) {
  const stage = hostDisplayInventoryText[v.stage] ?? t('timeline.20', { stage: v.stage });
  return v.stage === 0 ? [stage, t('timeline.21', { value: v.expected ?? 0 }), t('timeline.22', { value: v.stale ?? 0 }), t('timeline.23', { value: v.missingOwned ?? 0 }), t('timeline.24', { value: v.fallback ?? 0 }), t('timeline.25', { value: v.items ?? 0 }), v.ok ? t('timeline.26') : null]
    : [stage, t('timeline.27', { value: v.items ?? 0 }), t('timeline.28', { value: v.missing ?? 0 }), t('timeline.29', { value: v.error ?? 0 })];
}
// One service start's way to 연결 준비됨 (hostAction 274, labels.js hostBootStages): when the service started
// after Windows did, then each stage reached, in seconds after the service start.
export function bootReadyDetail(v) {
  const seconds = value => t('timeline.30', { value: (value / 1000).toFixed(1) });
  return [v.ok ? t('timeline.31') : t('timeline.32'), Number.isFinite(v.uptimeMs) ? t('timeline.33', { seconds: seconds(v.uptimeMs) }) : null,
    ...hostBootStages.filter(([key]) => Number.isFinite(v[key])).map(([key, label]) => `${label} +${seconds(v[key])}`)];
}
// Why one of the Host's own devices could not be plugged in (usb_driver.hpp Prepare 1..7, 20 its loopback server with the Windows
// socket error, 21 the plug-in).
const ownDeviceFailure = (error, socket) => error >= 1 && error <= 7 ? t('timeline.ownPrepare' + error) : error === 20 ? (Number.isFinite(socket) ? t('timeline.ownServerFailed', { code: socket }) : t('timeline.ownServerShut')) : error === 21 ? t('timeline.ownAttachFailed') : null;
// Codes and identifiers (error numbers, stages) are shown without digit grouping.
// Streaming USB redirection on the desktop (hostAction 250): the stage, then what the numbers of that stage mean (labels.js hostUsbText).
export function usbHostDetail(v) {
  const stage = hostUsbText[v.stage] ?? t('timeline.20', { stage: v.stage });
  const reason = hostUsbReasons[v.error - 1];
  const request = v.expected > 0 && [17, 24, 25, 26].includes(v.stage) ? usbRequestClassText(v.expected) : null;
  switch (v.stage) {
    case 8: return [stage, Number.isInteger(v.expected) ? t('timeline.34', { value: usbControllerText[usbControllerCodes[v.expected]] ?? v.expected }) : null];
    case 30: return [stage, t('timeline.35', { value: v.expected ?? 0 })];
    // Stage 32's cause is the native detach result, not a Win32 error or the reason table.
    // A failed request does not establish whether the kernel port remains or the PC reclaimed the device.
    case 32: return [stage, v.cause === 1 ? t('timeline.36') : v.cause === 2 ? t('timeline.37') : t('timeline.39', { isInteger: Number.isInteger(v.cause) ? t('timeline.38', { cause: v.cause }) : '' }), t('timeline.40')];
    case 24: return [stage, usbErrnoLabel(v.error), request];
    case 25: return [stage, v.error === 1 ? t('timeline.41') : t('timeline.42'), request];
    case 26: return [stage, t('timeline.43', { error: v.error }), request];
    case 27: return [stage, t('timeline.44', { value: v.items ?? 0 }), t('timeline.45', { value: v.kib ?? 0 }), t('timeline.29', { value: v.cause ?? 0 }), t('timeline.46', { value: v.expected ?? 0 })];
    case 28: return [stage, v.error ? t('timeline.47', { error: v.error }) : t('timeline.48'), t('timeline.49', { expected: v.expected })];
    case 17: return [stage, valueText('error', v.error), request];
    // The Host's own devices (pointer_device.hpp, gamepad_device.hpp, speaker_device.hpp): the controller port, the pad number, and
    // why one could not be plugged in (20 has the Windows socket error in `expected`). Never the session reason table or "to restore".
    case 33: case 39: return [stage, v.expected > 0 ? t('timeline.ownPort', { port: v.expected }) : null];
    case 35: return [stage];
    case 36: case 38: return [stage, v.expected > 0 ? t('timeline.ownPad', { pad: v.expected }) : null];
    case 34: case 37: case 40: return [stage, ownDeviceFailure(v.error, v.expected) ?? valueText('error', v.error)];
    case 41: return [stage, v.error === 1 ? t('timeline.ownLetGo') : v.error === 2 ? t('timeline.ownClosed') : null];
    default: return [stage, v.error ? (own(clientCodes, reason) ?? reason ?? valueText('error', v.error)) : null, v.expected && ![17, 24, 25, 26, 28].includes(v.stage) ? valueText('expected', v.expected) : null];
  }
}
// A client usb event: the stage, then the counts and the first non-OK request in words.
export function usbClientDetail(values) {
  const v = values ?? {};
  return [clientUsbText[v.stage] ?? t('timeline.20', { stage: v.stage }), v.usbReq > 0 ? t('timeline.50', { usbRequestClassText: usbRequestClassText(v.usbReq), value: v.error ? `(${usbErrnoLabel(v.error)})` : '' }) : null, v.stage === 10 && Object.hasOwn(v, 'usbBack') ? clientUsbBack[v.usbBack] ?? null : null,
    ...['usbDevices', 'usbUrbs', 'usbKib', 'usbStalls', 'usbFailed', 'usbTimeouts', 'usbSlow', 'elapsedMs', 'usbClass'].filter(key => Number.isFinite(v[key])).map(key => valueText(key, v[key]))].filter(Boolean);
}
const valueText = (key, value) => `${own(valueNames, key) ?? key} ${typeof value === 'boolean' ? (value ? t('common.115') : t('common.116')) : ['error', 'action', 'stage', 'width', 'height'].includes(key) ? String(value) : ['endCode', 'endModuleHash', 'endModuleStamp', 'endOffset', 'endTypeHash', 'endPlaceHash'].includes(key) ? `0x${value.toString(16)}` : key === 'endModule' ? (endModules[value] ?? String(value)) : key === 'endReason' ? (endReasons[value] ?? String(value)) : ['current', 'latest', 'endVersion'].includes(key) ? `${Math.floor(value / 1e6)}.${Math.floor(value / 1000) % 1000}.${value % 1000}` : integer(value)}`;
function statsText(v) {
  const f = key => Number.isFinite(v[key]) ? v[key] : null;
  return [f('textureFps10') ?? f('decodeFps10'), f('rttMs'), f('inputFrameP50Us')].some(x => x !== null)
    ? [((f('textureFps10') ?? f('decodeFps10')) !== null ? t('timeline.51', { fixed: fixed((f('textureFps10') ?? f('decodeFps10')) / 10) }) : null), f('rttMs') !== null ? t('timeline.52', { integer: integer(f('rttMs')) }) : null, f('inputFrameP50Us') !== null ? t('timeline.53', { ms: ms(f('inputFrameP50Us')) }) : null].filter(Boolean) : [];
}
export function clientEntry(row, index = 0) {
  const values = row.values ?? {};
  return { key: `client:${row.runId ?? ''}:${row.sequence ?? ''}:${index}:${row.time}`, time: Date.parse(row.time), receivedAt: row.receivedAt, source: 'client', event: row.event, title: (own(clientEvents, row.event) ?? row.event) + (row.mode && !['streamStats'].includes(row.event) && !/^stream/.test(row.event) ? ` · ${t('common.67')}` : ''),
    detail: row.event === 'streamStats' ? statsText(values) : row.event === 'usb' ? usbClientDetail(values) : Object.entries(values).filter(([key]) => !['samples', 'windowMs'].includes(key)).map(([key, value]) => valueText(key, value)),
    // `ok` is the verdict; a code beside ok:true is information (a record without ok keeps its code as the failure).
    failure: values.ok === false || (!!row.code && values.ok !== true), code: row.code ?? null, codeLabel: row.code ? own(clientCodes, row.code) ?? null : null, desktopId: row.desktopId ?? null, account: row.account ?? null, version: row.version ?? null,
    ids: ['sessionId', 'operationId', 'requestId'].filter(key => row[key]).map(key => [key, row[key]]), stats: row.event === 'streamStats' };
}
// action254 is a protected numeric-only record of an actual encoded output.
// An initialized device/selected setting (or an old live snapshot) cannot
// become a successful GPU-use label. The timestamp is historical, not liveness.
const gpuFailures = { 32: t('timeline.54'), 33: t('timeline.55'), 34: t('timeline.56'), 35: t('timeline.57'), 36: t('timeline.58'), 37: t('timeline.59'), 38: t('timeline.60'), 39: t('timeline.61'), 40: t('timeline.62'), 41: t('timeline.63'), 42: t('timeline.64'), 43: t('timeline.65'), 44: t('timeline.66') };
function encoderHostUsage(v) {
  const names = { 1: 'CPU x264', 2: 'CPU Windows MFT', 3: 'NVIDIA NVENC', 4: 'AMD AMF', 5: 'Intel QSV' };
  const vendors = { 1: 0, 2: 0, 3: 0x10de, 4: 0x1002, 5: 0x8086 };
  const known = Number.isInteger(v.stage) && Object.hasOwn(names, v.stage), hardware = known && v.stage >= 3;
  const codes = Number.isInteger(v.fallback) && (v.fallback === 0 || (v.fallback >= 32 && v.fallback <= 44)) && Number.isInteger(v.error) && v.error >= 0 && v.error <= 7;
  const verified = known && codes && v.ok === true && v.active === true && v.format === vendors[v.stage] && v.owned === hardware;
  const cpuFailures = { 1: t('timeline.67'), 2: t('timeline.68'), 3: t('timeline.69'), 4: t('timeline.70'), 5: t('timeline.71'), 6: t('timeline.72'), 7: t('timeline.73') };
  return {
    title: verified ? t('timeline.74', { value: names[v.stage] }) : t('timeline.76', { value: known ? names[v.stage] : t('timeline.75') }),
    detail: [verified ? (hardware ? t('timeline.77') : t('timeline.78')) : t('timeline.79'),
      [0, 1].includes(v.items) ? t('timeline.80', { value: v.items + 1 }) : null,
      Number.isInteger(v.fallback) ? gpuFailures[v.fallback] ?? null : null, Number.isInteger(v.error) ? cpuFailures[v.error] ?? null : null,
      // amf-open-v1: an AMD encoder's row says which optional settings its driver refused, a bit each (gpu_h264_amf_policy.hpp).
      v.stage === 4 && Number.isInteger(v.missing) && v.missing > 0 ? t('timeline.360', { count: v.missing.toString(2).replaceAll('0', '').length }) : null, t('timeline.81')].filter(Boolean),
  };
}
// amf-open-v1 (encoder_gpu_failure.hpp, the amf sites): where an AMD card was given up (255), and the time it takes for a
// picture (200 stage 265, encode_pace.hpp: hundredths of a millisecond, and the longest in tenths << 16). Null for another record.
// `stale` 1: the reason is from earlier in this connection, and the card was not asked again (encoder_diagnostics.hpp).
export function amdEncoderDetail(v) {
  if (v?.action === 200 && v.stage === 265 && Number.isInteger(v.error) && v.error > 0) return [t('timeline.361', { value: ((v.error & 0xffff) / 100).toFixed(1), longest: ((v.error >>> 16) / 10).toFixed(1) })];
  if (v?.action !== 255 || v.format !== 0x1002 || !Number.isInteger(v.stage) || v.stage < 200 || v.stage > 213) return null;
  return [t(v.stage < 208 ? 'timeline.362' : 'timeline.363'), own(gpuFailures, v.error) ?? null, v.stale === 1 ? t('timeline.364') : null, ...['stage', 'win32', 'cause', 'items'].filter(key => Number.isInteger(v[key])).map(key => valueText(key, v[key]))].filter(Boolean);
}
// service.hpp recordRenderObservation: these fields are adapter identities.
// `ok` says whether the compositor used a known hardware vendor; it does not
// report a failed operation or the encoder that actually produced video.
function renderGpuDetail(v) {
  const adapter = (vendor, device) => {
    if (vendor === 0) return t('timeline.82');
    if (vendor === 1) return t('timeline.83');
    if (!Number.isInteger(vendor) || vendor < 0 || vendor > 0xffff) return t('common.17');
    const names = {0x10de: 'NVIDIA', 0x1002: 'AMD', 0x8086: 'Intel', 0x1414: 'Microsoft'};
    const label = names[vendor] ?? t('timeline.84', { toString: vendor.toString(16).toUpperCase().padStart(4, '0') });
    return label + (Number.isInteger(device) && device > 0 && device <= 0xffff ? t('timeline.85', { toString: device.toString(16).toUpperCase().padStart(4, '0') }) : '');
  };
  return [t('timeline.86', { adapter: adapter(v.stage, v.expected) }),
    t('timeline.87', { adapter: adapter(v.error, v.missing) }),
    v.ok === true ? t('timeline.88') : t('timeline.89'),
    t('timeline.90')];
}
// Two producers share action280. Require the complete producer field set;
// a stage number or absent thumbnail size cannot identify a display trace.
function displayOrThumbnail(v) {
  const exact = names => Object.keys(v).length === names.length && names.every(key => Object.hasOwn(v, key));
  const bit = key => typeof v[key] === 'boolean';
  const uint = (key, max = 0xffffffff) => Number.isInteger(v[key]) && v[key] >= 0 && v[key] <= max;
  const raw = () => t('timeline.91') + Object.entries(v).filter(([, value]) => typeof value === 'boolean' || Number.isFinite(value)).map(([key, value]) => `${key}=${value}`).join(' ');
  if (exact(['action','stage','ok','kib']) && uint('stage',5) && uint('kib') && bit('ok') && v.ok === (v.stage !== 0)) {
    return {title:t('timeline.92'),detail:[hostThumbnailText[v.stage],v.stage === 1 ? valueText('kib',v.kib) : null],failure:v.stage === 0};
  }
  if (exact(['action','stage','ok','cause']) && v.stage === 5 && v.ok === false && v.cause === 1) {
    return {title:t('timeline.93'),detail:[t('timeline.94'),t('timeline.95'),raw()],failure:false};
  }
  // (`items`, since Host 1.1.108: the displays that came during the stream and are on again.)
  if ((exact(['action','stage','active','ok','format','cause','error','owned','pending']) || exact(['action','stage','items','active','ok','format','cause','error','owned','pending']) && uint('items',64)) && v.stage === 3 &&
      ['active','ok','owned','pending'].every(bit) && uint('format',3) && uint('cause',9) && uint('error') &&
      (v.owned || !v.pending) && (v.active ? v.ok === (v.format !== 3) : !v.ok && v.format === 0 && v.cause === 0 && v.error === 0)) {
    const complete = v.active && v.ok && v.format === 1 && v.cause === 0 && v.error === 0 && v.owned && !v.pending;
    const result = !v.active ? t('timeline.96') : v.format === 0 ? t('timeline.97')
      : v.format === 1 ? complete ? t('timeline.98') : t('timeline.99')
      : v.format === 2 ? t('timeline.100') : t('timeline.101');
    // owned is statePreserved.has_value(); pending is its value: state-file
    // evidence, never device ownership or an operation waiting in a queue.
    const state = !v.owned ? t('timeline.102') : v.pending ? t('timeline.103') : t('timeline.104');
    return {title:t('timeline.93'),detail:[result,v.items ? t('timeline.275', { count: v.items }) : null,state,v.cause ? t('timeline.105', { cause: v.cause }) : null,v.error ? t('timeline.106', { error: v.error }) : null,t('timeline.107'),raw()],failure:v.active && v.format === 3};
  }
  if (exact(['action','stage','items','monitors','owned','ok','active','changed','width','height','expected','missing','recovery','stale']) &&
      [1,2,4].includes(v.stage) && ['owned','ok','active','changed','recovery','stale'].every(bit) && uint('items',2) && uint('monitors',2) &&
      uint('width',32768) && uint('height',32768) && uint('expected') && uint('missing')) {
    return {title:t('timeline.108'),detail:[{1:t('timeline.109'),2:t('timeline.110'),4:t('timeline.111')}[v.stage],
      v.owned ? t('timeline.112', { monitors: v.monitors }) : t('timeline.113'),v.items < 2 ? t('timeline.80', { value: v.items + 1 }) : null,
      v.active ? t('timeline.114') : t('timeline.115'),v.ok ? `${v.width}×${v.height}` : t('timeline.116'),
      v.recovery ? t('timeline.117') : null,v.stale ? t('timeline.118') : null,t('timeline.119'),raw()],failure:false};
  }
  return {title:t('timeline.120'),detail:[t('timeline.121'),raw()],failure:false};
}
// Legacy worker.stream.failure also carried healthy capture observations.
// Decode only the released four-field shape; never change its original values.
// hostAction 200 stage 243 reason (error & 255; apps/windows_host/src/gpu_capture.hpp GpuPathReason). 5-8 are the
// GPU path breaking (the Host records them ok:false); the others say why a capture took the CPU path.
const gpuPathReasons = {
  1: t('timeline.122'),
  2: t('timeline.123'),
  3: t('timeline.124'),
  4: t('timeline.125'),
  5: t('timeline.126'),
  6: t('timeline.127'),
  7: t('timeline.128'),
  8: t('timeline.129'),
  9: t('timeline.130'),
};
// hostAction 200 stage 244 (apps/windows_host/src/secure_desktop_notice.hpp): error & 255, and the seconds of a return.
const secureDesktopNotice = {
  1: t('timeline.131'),
  2: t('timeline.132'),
  3: t('timeline.133'),
  4: t('timeline.134'),
  // 5-8 (the SYSTEM helper that streams the real prompt): the stream is kept in every case.
  5: t('timeline.135'),
  6: t('timeline.136'),
  7: t('timeline.137'),
  8: t('timeline.138'),
};
// hostAction 200 stage 245, the way back to the GPU encoder after a missed output deadline:
// error = kind | attempt << 8 | GPU code << 16. The stream runs on the CPU encoder meanwhile, so none is a failed stream.
const gpuEncoderReturn = {
  1: t('timeline.139'),
  2: t('timeline.140'),
  3: t('timeline.141'),
  4: t('timeline.142'),
  5: t('timeline.143'),
};
// What the encoder is told for the desktop's own frame rate (hostAction 200 stage 254, arrival_frame_rate.hpp):
// error = told | paced << 8 | most changed pictures a second << 16 | fastest run of eight << 24, each at most 255.
// hostAction 283 (office_rate_record.hpp), one row a minute at most: the target before and after in kbit/s, then what
// happened since the last row: bursts that raised it, the pace of bursts lowered to `format` kbit/s, full queues let be.
function officeRateDetail(v) {
  const mbps = value => (value / 1000).toFixed(1), counted = value => Number.isInteger(value) && value > 0;
  return [counted(v.expected) && counted(v.stale) ? t('timeline.237', { from: mbps(v.stale), to: mbps(v.expected) }) : null,
    counted(v.items) ? t('timeline.238', { count: v.items }) : null,
    counted(v.cause) ? t('timeline.239', { value: mbps(counted(v.format) ? v.format : 0), count: v.cause }) : null,
    counted(v.error) ? t('timeline.240', { count: v.error }) : null];
}
// hostAction 284 (card_watch.hpp): the card's own counts inside a pause of `expected` ms, and the datagrams this stream
// read and handed to Windows in that time.
function cardGapDetail(v) {
  if (!Number.isInteger(v.expected) || v.expected <= 0) return [];
  const count = value => Number.isInteger(value) ? value : 0, mbps = kib => (count(kib) * 8.192 / v.expected).toFixed(1);
  return [t('timeline.241', { value: (v.expected / 1000).toFixed(1) }),
    t('timeline.242', { count: count(v.items), value: mbps(v.kib), own: count(v.missingOwned) }),
    t('timeline.243', { count: count(v.stale), value: mbps(v.format), own: count(v.missing) }),
    v.dropped ? t('timeline.244', { count: v.dropped }) : null];
}
// hostAction 279: `expected` is the rate told from then on (0: none is known and 60 is told); stage 1 a service start
// took the saved answer, 2 a measurement finished (`stale`: the rate told before it), 3 one failed, 4 a stream's
// start ended one, 5 a stream on a PC with an AMD card only showed who makes its pictures (more than 60: the card).
const refreshCeilingDetail = v => {
  const rate = Number.isInteger(v.expected) && v.expected > 0 ? v.expected : 0;
  const still = rate ? t('timeline.235', { value: rate }) : t('timeline.236');
  return v.stage === 1 ? [rate ? t('timeline.230', { value: rate }) : null]
    : v.stage === 2 ? [rate ? t('timeline.231', { value: rate }) : null, Number.isInteger(v.stale) && v.stale > 0 && v.stale !== rate ? t('timeline.232', { value: v.stale }) : null]
    : v.stage === 3 ? [t('timeline.233'), still]
    : v.stage === 4 ? [t('timeline.234'), still]
    : v.stage === 5 && rate ? [t(rate > 60 ? 'timeline.372' : 'timeline.373', { value: rate }), Number.isInteger(v.stale) && v.stale > 0 && v.stale !== rate ? t('timeline.232', { value: v.stale }) : null]
    : [t('timeline.20', { stage: v.stage })];
};
// display-watch-v1 (hostAction 200 stage 262, apps/windows_host/src/display_call_watch.hpp): a call of Windows' display part that took
// long: call | phase << 5 (2 = the stream was ending) | came back << 7 | ms << 8. Null for another record.
const displayCallDetail = v => {
  if (v?.action !== 200 || v.stage !== 262 || !Number.isInteger(v.error) || v.error <= 0) return null;
  const call = v.error & 31, value = ((v.error >>> 8) / 1000).toFixed(1);
  return [t(v.error & 128 ? 'timeline.270' : 'timeline.269', { value, call: hostDisplayCallText[call] ?? call }), (v.error >> 5 & 3) === 2 ? t('timeline.271') : null];
};
// layout-keep-v1 (hostAction 200 stage 260): the text for what became of the stream's layout, null for another record.
const layoutKept = v => {
  if (v?.action !== 200 || v.stage !== 260 || !Number.isInteger(v.error) || v.error <= 0) return null;
  const back = [1, 2].includes(v.error & 15), beside = v.error >> 4 & 8;
  return beside ? (back ? 'timeline.266' : 'timeline.267') : back ? 'timeline.264' : 'timeline.265';
};
// hostAction 303: what Windows noted, what that usually has to do with, and when it did. Whether Windows was started since
// is absent when the report lies ahead of the desktop's clock.
function liveReportDetail(v) {
  const [noted, usually] = hostLiveReportCodes[v.win32] ?? [], code = '0x' + (v.win32 ?? 0).toString(16).toUpperCase(), kind = hostLiveReportKinds[v.cause];
  return [noted ? `${hostLiveReportText[noted]} (${code})` : t('timeline.283', { code: kind ? `${code} (${kind})` : code }), usually ? hostLiveReportUsuallyText[usually] : null,
    Number.isInteger(v.reportUtc) ? t(v.started === true ? 'timeline.280' : v.started === false ? 'timeline.281' : 'timeline.282', { date: date(v.reportUtc * 1000) }) : null];
}
// hostAction 314: where a program of the Host crashed, as Windows wrote it down (stage 1), and the places it had come through, the last
// one first, four in a row of the record (stage 2). A place is a file and how far into it, for whoever has that build's map.
const crashPlace = (module, offset) => !module && !offset ? t('timeline.crashNowhere') : (hostCrashModules[module] || t('timeline.crashOther')) + (Number.isInteger(offset) ? '+0x' + offset.toString(16).toUpperCase() : '');
function crashDetail(v) {
  const code = '0x' + (v.win32 ?? 0).toString(16).toUpperCase(), version = Number.isInteger(v.hostVersion) ? ` ${Math.floor(v.hostVersion / 1000000)}.${Math.floor(v.hostVersion / 1000) % 1000}.${v.hostVersion % 1000}` : '';
  if (v.stage === 1) return [(hostCrashPrograms[v.format] || valueText('format', v.format)) + version, t('timeline.crashAt', { place: crashPlace(v.cause, v.moduleOffset), code }),
    Number.isInteger(v.moduleBuild) ? t('timeline.crashBuild', { value: `${Math.floor(v.moduleBuild / 100000)}.${v.moduleBuild % 100000}` }) : null, v.missing ? t('timeline.crashGone') : null,
    Number.isFinite(v.runSeconds) ? t('timeline.crashRan', { value: integer(v.runSeconds) }) : null, Number.isInteger(v.reportUtc) ? t('timeline.crashWhen', { date: date(v.reportUtc * 1000) }) : null,
    v.dropped ? t('timeline.crashMany', { count: v.dropped }) : null];
  const places = [1, 2, 3, 4].filter(n => Number.isInteger(v['module' + n])).map(n => crashPlace(v['module' + n], v['offset' + n])), last = v.frame + places.length;
  return [t('timeline.crashWay', { from: v.frame + 1, to: last, count: v.items, code }), places.join(' ← '), v.dropped && !v.frame ? t('timeline.crashLeft', { count: v.dropped }) : null,
    last === v.items && v.cause ? t(v.cause === 1 ? 'timeline.crashMore' : 'timeline.crashBroken') : null];
}
// hostAction 310, of Host 1.1.121 alone: the lock screen of a PC opened from the app as its Console. 1 it opened, 2 it did not, 3 it
// ended. Whoever closes it, or finds Windows unlocked, had no fault. Read for as long as such records are kept.
const lockScreenOf = v => {
  if (v?.action !== 310) return null;
  const value = v.stage === 1 ? Number.isFinite(v.readyMs) ? (v.readyMs / 1000).toFixed(1) : '?' : Number.isFinite(v.runSeconds) ? v.runSeconds : '?';
  if (v.stage === 1) return { detail: [t('timeline.302', { value })], failure: false };
  if (v.stage === 2) return { detail: [t({ 1: 'timeline.303', 2: 'timeline.304', 3: 'timeline.305', 4: 'timeline.306' }[v.error] ?? 'timeline.311', { code: v.error })], failure: ![1, 4].includes(v.error) };
  return { detail: [t({ 0: 'timeline.308', 1: 'timeline.307', 2: 'timeline.309', 4: 'timeline.310' }[v.error] ?? 'timeline.311', { value, code: v.error }), v.cause === 1 ? t('timeline.312') : null], failure: ![0, 1, 2].includes(v.error) };
};
// hostAction 312 (apps/windows_host/src/keep_unlocked.hpp): what 자동으로 잠그지 않기 did, and (stage 4) what Windows was locked beside.
// The settings and the policies come as bits. A lock is told as it was found: who or what locked it is not known.
const lockBits = (bits, names) => names.filter((_, index) => bits >> index & 1).map(name => t(name)).join(', ');
const lockSettings = ['timeline.320', 'timeline.321', 'timeline.322', 'timeline.323'], lockPolicies = ['timeline.320', 'timeline.321', 'timeline.324', 'timeline.325', 'timeline.323'];
const keepUnlockedDetail = v => {
  const refused = v.missing ? [t('timeline.330', { value: lockBits(v.missing, lockSettings) }), v.win32 ? valueText('win32', v.win32) : null] : [];
  const policies = v.cause ? t('timeline.329', { value: lockBits(v.cause, lockPolicies) }) : null;
  if (v.stage === 1) return [v.items ? t('timeline.326', { count: v.items }) : v.missing ? null : t('timeline.327'), v.changed === true ? t('timeline.328') : null, policies, ...refused, v.active === false ? t('timeline.331') : null];
  if (v.stage === 2 || v.stage === 3) return [t(v.stage === 2 ? 'timeline.332' : 'timeline.333', { count: v.items ?? 0 }), v.dropped ? t('timeline.334', { count: v.dropped }) : null, ...refused, v.pending === true ? t('timeline.335') : null];
  const display = { 1: 'timeline.337', 2: 'timeline.339', 3: 'timeline.338' }[v.format];
  return [display && Number.isFinite(v.stale) ? t(display, { value: (v.stale / 1000).toFixed(1) }) : null, Number.isFinite(v.runSeconds) ? t('timeline.340', { value: v.runSeconds }) : null,
    v.expected ? t('timeline.341', { value: lockBits(v.expected, lockSettings) }) : null, policies, v.active === true ? t('timeline.342') : null];
};
const arrivalRateDetail = error => {
  const told = error & 0xff, paced = (error >>> 8) & 0xff;
  return [told < paced ? t('timeline.225', { told, paced }) : t('timeline.226', { paced }), t('timeline.227', { count: (error >>> 16) & 0xff, run: error >>> 24 })];
};
export function streamGpuObservation(v) {
  if (!v || v.action !== 200 || ![242, 243, 244, 245].includes(v.stage)) return null;
  const uint = n => Number.isInteger(n) && n >= 0 && n <= 0xffffffff;
  const keys = ['action', 'stage', 'error', 'ok'];
  const raw = t('timeline.91') + keys.filter(key => uint(v[key]) || typeof v[key] === 'boolean').map(key => `${key}=${v[key]}`).join('; ');
  const title = v.stage === 242 ? t('timeline.144') : v.stage === 243 ? t('timeline.145') : v.stage === 245 ? t('timeline.146') : t('timeline.147');
  const historical = v.stage === 244 ? t('timeline.148') : v.stage === 245 ? t('timeline.149') : t('timeline.150');
  const unknown = () => ({ title: title + t('timeline.151'), detail: [t('timeline.152'), historical, raw], failure: v.ok === false });
  if (Object.keys(v).length !== keys.length || !keys.every(key => Object.hasOwn(v, key)) || typeof v.ok !== 'boolean' || !uint(v.error)) return unknown();
  if (v.stage === 243) {
    const reason = v.error & 0xff, extra = v.error >>> 8, broken = reason >= 5 && reason <= 8;
    // Only a broken path carries its failed step and result in the upper bits.
    if (!own(gpuPathReasons, reason) || (extra && !broken)) return unknown();
    return { title, detail: [own(gpuPathReasons, reason), broken && extra ? t('timeline.153', { value: extra & 0xff, value2: extra >>> 8 }) : null, historical, raw].filter(Boolean), failure: broken };
  }
  if (v.stage === 245) {
    const kind = v.error & 0xff, attempt = (v.error >>> 8) & 0xff, gpu = v.error >>> 16;
    if (!gpuEncoderReturn[kind]) return unknown();
    // The GPU code is named where the table knows it; otherwise it stays in the raw line only.
    return { title, detail: [gpuEncoderReturn[kind], attempt ? t('timeline.154', { attempt }) : null, gpu ? gpuFailures[gpu] ?? null : null, historical, raw].filter(Boolean), failure: false };
  }
  if (v.stage === 244) {
    const what = v.error & 0xff, seconds = v.error >>> 8;
    if (!own(secureDesktopNotice, what) || (seconds && what !== 2)) return unknown();
    // A lock or the limit ends the stream as decided (Console or a restart), not a product failure.
    return { title, detail: [own(secureDesktopNotice, what), what === 2 ? t('timeline.155', { seconds }) : null, historical, raw].filter(Boolean), failure: false };
  }
  // stream_gpu_priority.hpp: nibbles wanted/applied; bits8..12 HAGS known,
  // HAGS on, privilege, GPU thread raised, previous class already sufficient.
  if (v.error > 0x1fff) return unknown();
  const wanted = v.error & 15, applied = (v.error >>> 4) & 15;
  const hagsKnown = !!(v.error & 0x100), hagsOn = !!(v.error & 0x200), threadRaised = !!(v.error & 0x800), already = !!(v.error & 0x1000);
  if (![4, 5].includes(wanted) || ![4, 5, 15].includes(applied) || (hagsOn && !hagsKnown) ||
      wanted !== (hagsKnown && !hagsOn ? 5 : 4) || (already && applied !== 15) || (applied !== 15 && applied > wanted)) return unknown();
  const names = { 4: t('timeline.156'), 5: t('timeline.157') }, confirmed = already || applied !== 15;
  return { title, detail: [
    t('timeline.159', { value: names[wanted], value2: already ? t('timeline.158') : applied === 15 ? t('common.119') : names[applied] }),
    t('timeline.160', { value: hagsKnown ? hagsOn ? t('common.118') : t('common.96') : t('common.119'), value2: threadRaised ? t('common.21') : t('common.64') }),
    historical, raw,
  ], failure: !confirmed };
}
// hostAction 282 (apps/windows_host/src/native_render_adapter.hpp): the render adapter re-arm after a capture on WARP.
const renderRearmSkips = {
  1: t('timeline.161'), 2: t('timeline.162'), 3: t('timeline.163'),
  4: t('timeline.164'), 5: t('timeline.165'), 6: t('timeline.166'),
  7: t('timeline.167'), 8: t('timeline.168'),
};
export function renderRearmDetail(v) {
  if (v.stage === 1) return [t('timeline.169')];
  if (v.stage === 2) return [v.ok === false ? t('timeline.170') : t('timeline.171')];
  if (v.stage === 3) return [t('timeline.172'), renderRearmSkips[v.error] ?? valueText('error', v.error)];
  return [t('timeline.20', { stage: v.stage })];
}
// A local PC's own speakers while it is streamed (hostAction 298, labels.js hostSpeakerMuteText): what happened and why.
// A failed step names the step and Windows' answer; process loopback that did not open names the capture step.
export function speakerMuteDetail(v) {
  const what = hostSpeakerMuteText[v.stage] ?? t('timeline.20', { stage: v.stage });
  const error = v.error ? valueText('error', '0x' + (v.error >>> 0).toString(16)) : null;
  if (v.stage === 3) return [what, hostSpeakerMuteStepText[v.cause] ?? (v.cause ? valueText('cause', v.cause) : null), error];
  if (v.stage === 4) return [what, v.cause ? valueText('cause', v.cause) : null, error];
  return [what, hostSpeakerMuteCauseText[v.cause] ?? (v.cause ? valueText('cause', v.cause) : null), v.stage === 6 && v.items ? valueText('items', v.items) : null];
}
// The speaker a Host brings (hostAction 313): plugged in, why and after how long Windows played on it; removed, after how long, how much
// sound never played (Hosts after 1.1.123: `items` gaps, `dropped` ms, `stale` of them the Host's own) and whether Windows used it; no sound from it and why, with the device's own number (that of hostAction 250 stage 40); not possible.
// Without one the desktop has no sound, so stages 3 and 4 are problems whatever `ok` says.
const speakerDetail = v => [hostSpeakerText[v.stage] ?? t('timeline.20', { stage: v.stage }),
  { 1: hostSpeakerCauseText, 3: hostSpeakerFaultText, 4: hostSpeakerBarText }[v.stage]?.[v.cause] ?? (v.cause ? valueText('cause', v.cause) : null),
  v.stage === 3 && v.error ? ownDeviceFailure(v.error) ?? valueText('error', v.error) : null,
  v.stage === 1 && Number.isFinite(v.readyMs) ? t('timeline.speakerReady', { value: (v.readyMs / 1000).toFixed(1) }) : null,
  v.stage === 2 && Number.isFinite(v.runSeconds) ? t('timeline.speakerStayed', { value: integer(v.runSeconds) }) : null,
  v.stage === 2 && v.dropped > 0 ? t('timeline.speakerLost', { value: integer(v.dropped), count: v.items ?? 0 }) : null, v.stage === 2 && v.dropped > 0 && v.stale > 0 ? t('timeline.speakerLate', { value: integer(v.stale) }) : null,
  v.stage === 2 && v.active === false ? t('timeline.speakerUnused') : null, v.stage === 2 && v.changed ? t('timeline.speakerForgotten') : null];
// A Console park (hostAction 215, labels.js hostConsoleParkText): the Host stopped its own virtual outputs so that the
// Proxmox console shows Windows, and why no worker could do it instead. Stages 3 and 4: the same for a local PC whose stream
// ended with the desktop locked or signed out, so that its own monitor shows the sign-in screen.
export function consoleParkDetail(v) {
  if (v.stage === 2 || v.stage === 4) return [hostConsoleParkText[v.stage]];
  if (v.stage !== 1 && v.stage !== 3) return [t('timeline.20', { stage: v.stage })];
  const why = hostConsoleParkCauseText[v.cause] ?? (v.cause ? valueText('cause', v.cause) : null);
  if (v.ok) return [hostConsoleParkText[v.stage], why];
  // Refused before the stop, or the stop itself failed (changed: it was tried).
  const refusal = v.error === 1 && v.changed ? t('timeline.173') : hostConsoleParkRefusalText[v.error] ?? (v.error ? valueText('error', v.error) : null);
  return [t(v.stage === 3 ? 'timeline.277' : 'timeline.174'), refusal, why];
}
// One window that was in front while the client held the mouse (pointer_hold.hpp WindowRow): how long, why its movement was not that of
// places, and how far the mouse and the pointer went. Times are in tenths of a second. What program it is stays unsaid.
function heldWindowDetail(v, value) {
  const seconds = (key, tenths) => tenths ? t(key, { value: fixed(tenths / 10, 1) }) : null, count = (key, number) => number ? t(key, { integer: integer(number) }) : null;
  const both = (key, one, other) => one || other ? t(key, { integer: integer(one ?? 0), integer2: integer(other ?? 0) }) : null, speed = v.format ?? 0;
  const why = ['timeline.299', 'timeline.300', 'timeline.301'].filter((_, i) => speed >> 6 + i & 1).map(key => t(key));
  return [t('timeline.30', { value: fixed((value & 0xfffff) / 10, 1) }), value >> 20 & 1 ? t('timeline.287') : null, ...why, seconds('timeline.293', v.missingOwned), both('timeline.288', v.expected, v.items), both('timeline.289', v.width, v.height),
    seconds('timeline.292', v.missing), seconds('timeline.294', v.dropped), seconds('timeline.295', v.kib), count('timeline.296', v.fallback), count('timeline.297', v.cause),
    count('timeline.298', speed & 31), speed >> 5 & 1 ? t('timeline.291') : null, seconds('timeline.290', v.stale)];
}
// Input counts and levels (hostAction 200 stage 246, labels.js hostInputKindText): never an input itself.
export function inputRecordObservation(v) {
  if (!v || v.action !== 200 || v.stage !== 246 || !Number.isInteger(v.error) || v.error < 0) return null;
  const kind = v.error & 255, value = v.error >>> 8, label = hostInputKindText[kind] ?? t('timeline.175', { kind });
  const level = code => own(hostInputLevelText, code) ?? t('timeline.176', { code });
  const detail = [6, 16].includes(kind) ? [label, t('common.126', { value })]
    : kind === 10 ? [label, t('timeline.177', { level: level(value & 15), level2: level((value >> 4) & 15) })]
    : [18, 19].includes(kind) ? [label, hostInputInjectorReasonText[(value >> 4) & 15] ?? null, t('timeline.178', { level: level(value & 15) })]
    // The mouse a client holds (pointer_hold.hpp): times in microseconds, and how often with whether the Host's USB mouse was there.
    : [30, 34, 35].includes(kind) ? [label, ms(value)]
    : kind === 33 ? [label, t('usage.108', { integer: integer(value & 0xfffff) }), t(value >> 20 & 1 ? 'timeline.285' : 'timeline.286')]
    : kind === 32 ? [label, t('usage.108', { integer: integer(value) })]
    : kind === 37 ? [label, ...heldWindowDetail(v, value)]
    : [label, t('timeline.179', { integer: integer(value) })];
  return { title: t('timeline.180'), detail: detail.filter(Boolean), failure: false };
}
// Host settings' finish of an install (hostAction 276, labels.js hostFinishStepText): one record per step.
export function finishStepDetail(v) {
  const step = hostFinishStepText[v.stage];
  if (!step) return [t('timeline.20', { stage: v.stage })];
  const code = (v.stage === 1 ? hostFinishDisplayCodes : hostFinishWinfspCodes)[v.error];
  const reason = v.error ? own(hostFinishCodeText, code) ?? valueText('error', v.error) : null;
  const restart = v.reboot ? t('timeline.10') : null;
  if (v.stage === 2) return [step, v.ok ? (v.installed ? t('timeline.181') : reason ?? t('timeline.182')) : t('timeline.183'), v.ok ? null : reason, restart];
  return [step, v.ok ? (v.installed ? (v.started ? t('timeline.184') : t('timeline.185')) : t('timeline.182')) : t('timeline.183'), reason,
    v.changed ? t('timeline.186') : null, restart, v.restartAttempted ? t('timeline.187') : null,
    v.running ? t('timeline.188') : v.restartAttempted ? t('timeline.189') : null, v.recovery ? t('timeline.190') : null];
}
// What removing the Host cleaned up (hostAction 285, labels.js hostRemovalReasons). Read after a reinstall: the record
// stays in the Host's journal on that machine.
export function removalDetail(v) {
  const reason = hostRemovalReasonText[hostRemovalReasons[v.error]] ?? (v.error ? valueText('error', v.error) : null);
  if (reason) return [reason];
  const certificate = hostRemovalCertificateText[hostRemovalCertificates[v.cause]] ?? (Number.isInteger(v.cause) ? valueText('cause', v.cause) : null);
  return [v.ok ? t('timeline.191') : t('timeline.192'), t('timeline.193', { value: v.items ?? 0 }), v.missing ? t('timeline.194', { missing: v.missing }) : null, v.pending ? t('timeline.195') : null,
    t('timeline.196', { value: v.dropped ?? 0 }), v.expected ? t('timeline.197', { expected: v.expected }) : null, certificate, v.owned ? t('timeline.198') : t('timeline.199'), v.recovery ? t('timeline.371') : null];
}
export function hostEntries(hostList) {
  const out = [];
  for (const host of hostList ?? []) for (const [index, row] of (host.diagnostics?.events ?? []).entries()) {
    // hostAction carries a fixed action code: name it in the title.
    const v = row.values ?? {};
    const renderObservation = row.event === 'hostAction' && v.action === 211;
    const gpuObservation = row.event === 'hostAction' ? streamGpuObservation(v) ?? inputRecordObservation(v) : null;
    const encoderUsage = row.event === 'hostAction' && v.action === 254 ? encoderHostUsage(v) : null;
    const displayTrace = row.event === 'hostAction' && v.action === 280 ? displayOrThumbnail(v) : null;
    // Hosts 0.2.73-0.2.76 sent print records as 240 too; those carry `ok`.
    const print = v.action === 242 || (v.action === 240 && Object.hasOwn(v, 'ok'));
    const action = row.event !== 'hostAction' ? null : v.action === 215 && v.stage > 2 ? t('timeline.278') : v.action === 312 && v.stage === 4 ? t('timeline.336') : hostActions[print ? 242 : v.action];
    // A remote Host update names its state and reason instead of index numbers.
    const update = gpuObservation ? gpuObservation.detail : renderObservation ? renderGpuDetail(v) : encoderUsage ? encoderUsage.detail : v.action === 230 ? [hostUpdateStateText[hostUpdateEventStates[v.stage - 1]], hostUpdateCodeText[hostUpdateEventCodes[v.error]]]
      // The spooler that did not answer (242 stage 35) did after all: `expected` seconds after it was asked.
      : print && v.stage === 35 ? [v.ok === true ? t('timeline.276', { value: v.expected ?? 0 }) : hostPrintText[35]]
      : print ? [hostPrintText[v.stage] ?? t('timeline.20', { stage: v.stage }), v.error ? (v.stage === 30 ? hostPrintDefaultReasonText[v.error] : null) ?? valueText('error', v.error) : null, v.expected ? valueText('expected', v.expected) : null, v.cause ? t('timeline.200', { cause: v.cause }) : null]
      // Streaming drive sharing (hostAction 247): the stage, the reason and, for a failed mapping, the Windows error.
      : v.action === 250 ? usbHostDetail(v)
      : v.action === 215 ? consoleParkDetail(v)
      : v.action === 276 ? finishStepDetail(v)
      : v.action === 285 ? removalDetail(v)
      : v.action === 282 ? renderRearmDetail(v)
      : v.action === 291 ? [v.active ? t('timeline.201') : t('timeline.202')]
      : v.action === 298 ? speakerMuteDetail(v)
      : v.action === 313 ? speakerDetail(v)
      : v.action === 273 ? displayInventoryDetail(v)
      : v.action === 274 ? bootReadyDetail(v)
      : v.action === 247 ? [hostDriveText[v.stage] ?? t('timeline.20', { stage: v.stage }), v.error ? hostDriveErrorText[v.error] ?? valueText('error', v.error) : null, v.expected ? valueText('expected', v.expected) : null, v.missing ? valueText('missing', v.missing) : null, v.cause ? t('timeline.200', { cause: v.cause }) : null]
      // A media backlog the Host degraded, and a broker channel the Host closed (with its Win32 error).
      : v.action === 240 ? [hostMediaDropText[v.stage] ?? t('timeline.20', { stage: v.stage }), Number.isFinite(v.dropped) ? valueText('dropped', v.dropped) : null]
      // A clipboard transfer on the desktop (hostAction 253): which side, what, how big, and why it failed.
      // Files the PC's user dropped on the picture (stages 15-17): what was under the place, how long it took and why it failed.
      : v.action === 253 && v.stage >= 15 && v.stage <= 17 ? [hostClipboardStageText[v.stage], v.items === 1 ? t('timeline.253') : v.items === 2 ? t('timeline.254') : null,
        v.error ? (clientCodes[hostClipboardReasons[v.error - 1]] ?? hostClipboardReasons[v.error - 1] ?? valueText('error', v.error)) : null, v.stage === 15 && Number.isFinite(v.kib) ? t('timeline.255', { value: v.kib }) : null]
      // Files dragged out of the picture to the PC (stages 18-19): how many, how long the look took and why it failed.
      : v.action === 253 && (v.stage === 18 || v.stage === 19) ? [hostClipboardStageText[v.stage], v.items ? t('timeline.256', { value: v.items }) : null,
        v.error ? (clientCodes[hostClipboardReasons[v.error - 1]] ?? hostClipboardReasons[v.error - 1] ?? valueText('error', v.error)) : null, Number.isFinite(v.kib) ? t('timeline.255', { value: v.kib }) : null]
      : v.action === 253 && v.stage >= 10 ? [hostClipboardStageText[v.stage] ?? t('timeline.20', { stage: v.stage }), v.error ? (hostClipboardNoteText[v.error - 1] ?? valueText('error', v.error)) : null,
        v.items ? t('timeline.203', { filter: hostClipboardFormatBits.filter(([bit]) => v.items & bit).map(([, name]) => name).join(', ') || t('common.121') }) : null]
      : v.action === 253 ? [hostClipboardStageText[v.stage] ?? t('timeline.20', { stage: v.stage }), hostClipboardFormatText[v.format] ?? null, v.items ? valueText('items', v.items) : null, v.format && Number.isFinite(v.kib) ? valueText('kib', v.kib) : null,
        v.error ? (clientCodes[hostClipboardReasons[v.error - 1]] ?? hostClipboardReasons[v.error - 1] ?? valueText('error', v.error)) : null, v.cause ? t('timeline.204', { value: hostClipboardCauseText[hostClipboardCauses[v.cause - 1]] ?? clientCodes[hostClipboardCauses[v.cause - 1]] ?? hostClipboardCauses[v.cause - 1] ?? v.cause }) : null, hostClipboardWin32Text(v.win32)]
      : v.action === 241 ? [hostChannelCloseText[hostChannelCloseCodes[v.stage]] ?? t('timeline.20', { stage: v.stage }), v.error ? valueText('error', v.error) : null]
      // The UDP relay leg: whether it bound (the relay's list index) and which path carries video, with the reason it changed.
      : v.action === 270 ? [hostUdpProbeText[v.stage] ?? t('timeline.20', { stage: v.stage }), Number.isInteger(v.error) ? t('timeline.205', { value: v.error + 1 }) : null]
      // Reason 9 (the viewer's network stopped and came back) carries how long nothing was heard, in milliseconds. So
      // does reason 11 (only the reports came late) while video stayed on UDP; back on UDP, how long it was away.
      : v.action === 271 ? [hostUdpPathText[v.stage] ?? t('timeline.20', { stage: v.stage }), hostUdpPathReasonText[v.error] ?? (v.error ? valueText('error', v.error) : null),
        (v.error === 9 || v.error === 11) && Number.isInteger(v.cause) && v.cause > 0 ? t(v.stage === 1 ? 'timeline.245' : 'timeline.219', { value: (v.cause / 1000).toFixed(1) }) : null,
        // Reason 10 (the leg's own thread stood still): the gap in the low 16 bits, and above them how much of it was
        // the leg's own work and not a wait, in ms.
        ...(v.error === 10 && Number.isInteger(v.cause) && v.cause > 0 ? [t('timeline.220', { value: ((v.cause & 0xffff) / 1000).toFixed(1) }), t('timeline.224', { value: ((v.cause >>> 16) / 1000).toFixed(1) })] : [])]
      // The Host itself stood still (hostAction 277): whose wait, how long, and what the stage knows about it.
      : v.action === 277 ? [hostHeldText[v.stage] ?? t('timeline.20', { stage: v.stage }), Number.isInteger(v.stale) ? t('timeline.220', { value: (v.stale / 1000).toFixed(1) }) : null,
        v.stage === 2 && v.cause ? t('timeline.221', { part: hostHeldPartText[v.cause] ?? v.cause, value: ((v.expected ?? 0) / 1000).toFixed(1) }) : null,
        v.stage === 4 && Number.isInteger(v.expected) ? t('timeline.222', { value: (v.expected / 1000).toFixed(1) }) : null,
        v.stage === 5 && v.expected ? t('timeline.246', { count: v.expected }) : null,
        v.stage === 6 && v.cause ? t('timeline.247', { request: hostHeldRequestText[v.cause] ?? v.cause }) : null,
        v.items ? t('timeline.223', { count: v.items }) : null]
      // The rate stepped back from the edge of its path (hostAction 278, apps/windows_host/src/path_edge_record.hpp):
      // the rate it left in kbit/s, the queue that stood then in ms, and the steps since the last row that got none.
      : v.action === 278 ? [Number.isInteger(v.expected) && v.expected > 0 ? t('timeline.228', { value: (v.expected / 1000).toFixed(1) }) : null,
        Number.isInteger(v.stale) ? t('timeline.229', { value: v.stale }) : null, v.items ? t('timeline.223', { count: v.items }) : null]
      // The path itself became longer (hostAction 287, the same record): by how many ms, the target then in kbit/s, and by
      // how much the round trip goes up and down on its own.
      : v.action === 287 ? [Number.isInteger(v.stale) && v.stale > 0 ? t('timeline.250', { value: v.stale }) : null,
        Number.isInteger(v.expected) && v.expected > 0 ? t('timeline.251', { value: (v.expected / 1000).toFixed(1) }) : null,
        v.format ? t('timeline.252', { value: v.format }) : null, v.items ? t('timeline.223', { count: v.items }) : null]
      // The rate of a stream of bursts (hostAction 283, apps/windows_host/src/office_rate_record.hpp).
      : v.action === 283 ? officeRateDetail(v)
      // The network card during a pause of the path (hostAction 284, apps/windows_host/src/card_watch.hpp).
      : v.action === 284 ? cardGapDetail(v)
      // Windows stopped without shutting down (hostAction 286, apps/windows_host/src/windows_stop_record.hpp).
      : v.action === 286 ? windowsStopDetail([String(v.runSeconds ?? ''), v.cause === 1 && v.win32 ? 'bugcheck' : v.cause === 2 ? 'silent' : 'unknown', '0x' + (v.win32 ?? 0).toString(16).toUpperCase(), String(v.graphicsVendor ?? ''), '', String(v.graphicsDriver ?? '')])
      // A report Windows wrote about itself while it went on running (hostAction 303, apps/windows_host/src/live_report.hpp).
      : v.action === 303 ? liveReportDetail(v)
      // Where a program of the Host crashed (hostAction 314, apps/windows_host/src/crash_report.hpp).
      : v.action === 314 && (v.stage === 1 || v.stage === 2 && Number.isInteger(v.frame)) ? crashDetail(v)
      : lockScreenOf(v) ? lockScreenOf(v).detail
      : v.action === 312 && v.stage >= 1 && v.stage <= 4 ? keepUnlockedDetail(v)
      // The highest frame rate the Host says its encoder takes (hostAction 279, apps/windows_host/src/refresh_ceiling.hpp).
      : v.action === 279 ? refreshCeilingDetail(v)
      // The desktop's own frame rate, as the encoder is told it.
      : v.action === 200 && v.stage === 254 && Number.isInteger(v.error) && v.error > 0 ? arrivalRateDetail(v.error)
      // What kept the stream worker: a change of the Windows scale (ms), or one command (code << 24 | ms).
      : v.action === 200 && v.stage === 255 && Number.isInteger(v.error) && v.error > 0 ? [t('timeline.248', { value: (v.error / 1000).toFixed(1) })]
      : v.action === 200 && v.stage === 256 && Number.isInteger(v.error) && v.error > 0 ? [t('timeline.249', { value: ((v.error & 0xffffff) / 1000).toFixed(1), command: hostSlowCommandText[v.error >>> 24] ?? v.error >>> 24 })]
      // A stream of several monitors (stages 257 and 258: why it ended; 259: ms it waited for its monitors,
      // apps/windows_host/src/stream_prepare_diagnostics.hpp).
      : v.action === 200 && (v.stage === 257 || v.stage === 258) ? [t(v.stage === 257 ? 'timeline.257' : 'timeline.258'), v.error ? valueText('error', v.error) : null]
      : v.action === 200 && v.stage === 259 && Number.isInteger(v.error) && v.error > 0 ? [t('timeline.259', { value: (v.error / 1000).toFixed(1) })]
      // Windows had laid its displays out again under the stream (stage 260, apps/windows_host/src/layout_keep.hpp: result | place << 4 |
      // asks << 8 | ms << 16; 8 in the place = only a monitor beside the stream), or under a change of the monitor count (212 stage 412: how often).
      : layoutKept(v) ? [t(layoutKept(v), { value: ((v.error >>> 16) / 1000).toFixed(1) })]
      : v.action === 212 && v.stage === 412 && Number.isInteger(v.error) && v.error > 0 ? [t('timeline.268', { value: v.error })]
      : displayCallDetail(v) ? displayCallDetail(v)
      : amdEncoderDetail(v) ? amdEncoderDetail(v)
      // The Host's session program has no Windows rights to open copied files with (apps/windows_host/src/worker_service_binding.hpp).
      : v.action === 200 && v.stage === 264 && Number.isInteger(v.error) && v.error > 0 ? [t('timeline.284'), valueText('error', v.error)]
      // The capture's graphics device went (a driver reset or update) and the stream goes on with a new one; `error` is Windows' reason.
      : v.action === 200 && v.stage === 263 && Number.isInteger(v.error) && v.error > 0 ? [t('timeline.279', { count: v.error })]
      : v.action === 200 && v.stage === 261 && Number.isInteger(v.error) ? [t('timeline.274'), valueText('error', '0x' + (v.error >>> 0).toString(16))]
      // Putting the displays back had no answer at all (214 stage 0): `cause` 1 the helper process never reached the service, 2 it did.
      : v.action === 214 && v.ok === false && !v.stage && [1, 2].includes(v.cause) ? [t(v.cause === 1 ? 'timeline.272' : 'timeline.273')]
      // One that had an answer keeps its own fields; the displays that came during the stream and are on again are told in words.
      : v.action === 214 && Number.isInteger(v.items) ? [...(v.items ? [t('timeline.275', { count: v.items })] : []), ...Object.entries(v).filter(([key]) => key !== 'action' && key !== 'items').map(([key, value]) => valueText(key, value))]
      // The desktop at the Host's start (302, apps/windows_host/src/worker_desktop_wait.hpp), and who waited for the Host's own look (220).
      : v.action === 302 && Number.isInteger(v.stale) ? [t(v.ok ? 'timeline.260' : 'timeline.261', { value: (v.stale / 1000).toFixed(1) })]
      : v.action === 220 && (v.stage === 6 || v.stage === 7) && Number.isInteger(v.stale) ? [t(v.stage === 6 ? 'timeline.262' : 'timeline.263', { value: (v.stale / 1000).toFixed(1) })]
      // A launcher picture (hostAction 280): what the Host answered and the picture's size, never the picture.
      : displayTrace ? displayTrace.detail : null;
    // 282 waits and skips are recorded ok:false; only an unorderly re-arm or a re-arm that cannot happen is a problem.
    // 302: a desktop that does not show yet is no problem either.
    // 200 stage 260: a monitor left on beside the stream takes nothing from it.
    // 303 and 314: a report or a crash of long ago, which a Host tells once after its update, is no failure of today.
    const rearmFailure = row.event === 'hostAction' && (v.action === 302 || layoutKept(v) === 'timeline.267' || (v.action === 303 || v.action === 314) && v.reportAgeSeconds > 86400) ? false : row.event === 'hostAction' && lockScreenOf(v) ? lockScreenOf(v).failure : row.event === 'hostAction' && v.action === 313 ? v.stage === 3 || v.stage === 4 : row.event === 'hostAction' && v.action === 282 ? (v.stage === 2 ? v.ok === false : v.stage === 3 && [2, 3, 7].includes(v.error)) : null;
    const rawDiagnostic = (gpuObservation ?? displayTrace)?.detail.find(value => typeof value === 'string' && value.startsWith(t('timeline.91')));
    const detail = update ? update.filter(value => value && value !== rawDiagnostic) : Object.entries(row.values ?? {}).filter(([key]) => !(action && key === 'action')).map(([key, value]) => valueText(key, value));
    out.push({ key: `host:${host.desktopId}:${index}:${row.time}`, time: Date.parse(row.time), source: 'host', event: row.event, title: gpuObservation?.title ?? displayTrace?.title ?? encoderUsage?.title ?? (action ? t('timeline.206', { action }) : own(hostEvents, row.event) ?? row.event), detail, ...(rawDiagnostic ? {rawDiagnostic} : {}), failure: gpuObservation ? gpuObservation.failure : displayTrace ? displayTrace.failure : rearmFailure !== null ? rearmFailure : !renderObservation && row.values?.ok === false, desktopId: host.desktopId, account: null, version: row.version ?? host.diagnostics.version });
  }
  return out;
}
// One VM's Host events for its own timeline: the broker's rolling history (its
// diagnostics view) once it holds any, else the latest report in the Host list.
export function desktopHostList(ctx, desktopId) {
  const history = ctx.value('diagnostics:' + desktopId)?.history?.events;
  return Array.isArray(history) && history.length ? [{ desktopId, diagnostics: { version: null, events: history } }] : (ctx.value('hosts')?.hosts ?? []).filter(row => row.desktopId === desktopId);
}
// All entries newest first. `clientRows` may be the global or a per-VM list.
export function collect(ctx, { clientRows = ctx.value('clientDiagnostics')?.events ?? [], hostList = ctx.value('hosts')?.hosts ?? [], audit = ctx.state.data.audit } = {}) {
  const { users, desktops } = ctx.state.data;
  const usersById = new Map(users.map(u => [u.id, u])), desktopsById = new Map(desktops.map(d => [d.id, d]));
  return [...(audit ?? []).map(e => auditEntry(e, usersById, desktopsById, n => connectionName(ctx.state.data, n))), ...clientRows.map(clientEntry), ...hostEntries(hostList)]
    .filter(entry => Number.isFinite(entry.time)).sort((a, b) => b.time - a.time);
}

const sources = { audit: t('common.85'), client: t('common.128'), host: 'Host' };
const idNames = { sessionId: t('timeline.211'), operationId: t('timeline.212'), requestId: t('timeline.213') };
// What a failed connection means for the operator (labels.js failureAdvice):
// a client failure or a failed login. Host records keep their own wording. A
// code without advice is named by its label (or 원인 미확인) and never suggests a fix.
export function failureAdviceFor(entry) {
  if (!entry.failure) return null;
  if (entry.source === 'audit') return entry.event !== 'login_failed' ? null : entry.code ? own(loginFailureAdvice, entry.code) ?? null : failureAdvice.login_failed;
  if (entry.source !== 'client') return null;
  const known = entry.code ? failureAdvice[entry.code] : null;
  if (known) return known;
  const named = entry.codeLabel && entry.code !== 'unknown_failure';
  return { who: 'unknown', what: named ? entry.codeLabel : t('labels.108'), fix: null };
}
const whoOf = entry => entry.source === 'audit' ? entry.actor : entry.account;
const subjectOf = entry => entry.source === 'audit' ? entry.account ?? entry.actor : entry.account;
const person = (ctx, name) => name && ctx.userByName?.(name) ? ctx.link(name, 'user', name) : name || '—';
const desktopOf = (ctx, entry) => entry.desktopId ? ctx.desktopById(entry.desktopId) : null;
const place = (ctx, entry) => { const desktop = desktopOf(ctx, entry); return desktop ? ctx.link(desktop.name, 'desktop', desktop.id) : entry.desktopId ?? '—'; };
const result = entry => entry.failure ? el('span', { class: 'is-bad' }, t('common.110')) : t('common.57');
const when = entry => el('time', { datetime: new Date(entry.time).toISOString(), title: date(entry.time) }, clock(entry.time));
// 원인 of a failure in a few words (조치 필요 under it when the administrator has something to do); for a record
// that did not fail, what it says (내용).
export function causeCell(entry) {
  const advice = failureAdviceFor(entry);
  if (advice) return [advice.what, advice.who === 'admin' ? el('small', { class: 'log-todo' }, t('timeline.needsAction')) : null];
  if (entry.failure) return entry.codeLabel ?? (entry.detail.join(' · ') || t('labels.108'));
  return entry.detail.join(' · ') || '—';
}
// The whole record as a form table: the row's detail (the window of 기록, or the line opened under the row in a
// desktop's or a user's window). What to do about a failure (조치) is read here, not in the row.
export function entryFacts(ctx, entry) {
  const advice = failureAdviceFor(entry), who = whoOf(entry);
  const ids = (entry.ids ?? []).map(([key, id]) => `${own(idNames, key) ?? key} ${id}`).join(' · ');
  return facts([
    [t('timeline.colTime'), `${day(entry.time)} ${clock(entry.time)}`],
    [t('monitor.12'), sources[entry.source] ?? entry.source],
    [t('timeline.colEvent'), entry.title],
    who ? [entry.source === 'audit' ? t('timeline.actor') : t('timeline.colUser'), person(ctx, who)] : null,
    entry.source === 'audit' && entry.account ? [t('timeline.subject'), person(ctx, entry.account)] : null,
    entry.desktopId ? [t('timeline.colDesktop'), place(ctx, entry)] : null,
    [t('timeline.colResult'), result(entry)],
    entry.failure ? [t('timeline.colCause'), advice?.what ?? entry.codeLabel ?? t('labels.108')] : null,
    advice?.fix ? [t('timeline.fix'), advice.fix] : null,
    entry.code ? [t('timeline.code'), [entry.codeLabel && entry.codeLabel !== advice?.what ? entry.codeLabel + ' ' : null, el('code', {}, entry.code)]] : null,
    entry.detail.length ? [t('timeline.colDetail'), entry.detail.join(' · ')] : null,
    entry.version ? [t('system.21'), `${sources[entry.source] ?? ''} ${entry.version}`.trim()] : null,
    ids ? [t('timeline.ids'), ids] : null,
    entry.rawDiagnostic ? [t('common.120'), el('code', { class: 'log-raw' }, entry.rawDiagnostic)] : null,
  ], 'form-table log-facts');
}
// The window of one record on 기록 (dom.js detailWindow); 데스크톱 열기 when the record is about one.
export function logWindow(ctx, entry, close) {
  const desktop = desktopOf(ctx, entry);
  return detailWindow(ctx, { key: 'log:' + entry.key, kind: t('common.2'), title: entry.title, size: 'narrow', className: 'log-window', focusKey: 'log-open:' + entry.key, close,
    badges: entry.failure ? stateDot(t('common.110'), 'red') : null,
    tabs: [{ key: 'entry', label: t('common.2'), nodes: [entryFacts(ctx, entry)] }],
    actions: desktop ? [ctx.link(t('common.136'), 'desktop', desktop.id, { class: 'button secondary' })] : [] });
}
// Records as a board, newest first, a heading row per day: 시간 / 사용자 / 데스크톱 / 작업 / 결과 / 원인 (or 내용).
// A row opens its detail: `open(entry)` (a window, 기록), or with `inline` (a name for this board) a line under the
// row (inside a window, where no second window can open).
export function logBoard(ctx, entries, { limit = 150, showVm = true, showAccount = true, cause = true, emptyTitle = t('timeline.217'), emptyText = '', open = null, inline = null } = {}) {
  if (!entries.length) return emptyState(emptyTitle, emptyText, { iconName: 'list', compact: true });
  const ui = ctx.state.ui, shown = entries.slice(0, limit);
  const columns = [{ label: t('timeline.colTime'), cls: 'col-time' }, showAccount ? { label: t('timeline.colUser'), cls: 'col-who' } : null, showVm ? { label: t('timeline.colDesktop'), cls: 'col-desktop is-left' } : null,
    { label: t('timeline.colEvent'), cls: 'col-event is-name' }, { label: t('timeline.colResult'), cls: 'col-result is-state' }, { label: cause ? t('timeline.colCause') : t('timeline.colDetail'), cls: 'col-cause is-left' }, { label: t('common.85'), cls: 'col-manage' }].filter(Boolean);
  const rows = [];
  let label = null;
  for (const entry of shown) {
    const today = day(entry.time);
    if (today !== label) { label = today; rows.push({ group: today, cls: 'log-day' }); }
    const key = inline ? `${inline}|${entry.key}` : entry.key, opened = inline && ui.logRow === key;
    const show = () => { if (inline) { ui.logRow = opened ? null : key; ctx.render({ refocus: { key: 'log-open:' + key } }); } else open?.(entry); };
    const advice = failureAdviceFor(entry);
    rows.push({ attrs: { class: 'is-pick' + (entry.failure ? ' is-failure' : '') + (opened ? ' is-on' : ''), 'data-entry': entry.key, 'data-advice': advice?.who ?? null, onclick: event => { if (!event.target?.closest?.('a,button,input,label,summary')) show(); } },
      cells: [when(entry), ...(showAccount ? [el('span', { title: entry.source === 'audit' && entry.actor ? t('timeline.actor') + ' ' + entry.actor : null }, person(ctx, subjectOf(entry)))] : []), ...(showVm ? [place(ctx, entry)] : []), entry.title, result(entry), causeCell(entry),
        button(t('common.91'), show, 'secondary small', null, { 'aria-label': t('common.131', { title: entry.title }), 'aria-expanded': inline ? String(!!opened) : null, 'data-focus': 'log-open:' + key })] });
    if (opened) rows.push({ detail: entryFacts(ctx, entry) });
  }
  return [board(columns, rows, { className: 'log-board' }), entries.length > limit ? el('p', { class: 'field-hint log-limit' }, t('timeline.218', { limit })) : null];
}
