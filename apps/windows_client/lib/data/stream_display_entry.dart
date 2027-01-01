import 'dart:async';

import 'broker_api.dart';
import '../models/desktop_machine.dart';
import '../models/stream_preparation.dart';

/// How often a broker that is restarting is asked again (gateway answers, a
/// refused or reset port) while a stream recovers.
const restartPollInterval = Duration(milliseconds: 250);

/// How often the list is read while a Host update still runs on an online
/// Host (downloading, installing): progress needs no 500 ms reads.
const hostUpdatePollInterval = Duration(seconds: 2);

/// How long a VM is seen off before a recovering window says so. A restart
/// done in Proxmox, or one Windows was late for, is off for a few seconds.
const desktopOffAfter = Duration(seconds: 15);

/// Display states a Host passes through while it works on its own outputs:
/// after its connection to the relay was lost (stream stop, console restore,
/// fresh probe), in the second after it ended a stream (its outputs are
/// switched off and for about half a second it lists none), and in the
/// seconds after its service started. States that need the user (locked,
/// login, console, administrator, configuration, verification, restart) are
/// never waited for.
bool streamPreparationTransient(StreamPreparation? value) =>
    value == null ||
    value == StreamPreparation.maintenance ||
    value == StreamPreparation.checking ||
    value == StreamPreparation.display ||
    value == StreamPreparation.recovery;

/// A failure a stream's recovery may outwait in a read-only request: a
/// gateway answer, a restarting broker's refused or reset port, or this PC
/// without a network path (no DNS answer, a timeout). Parsed authorization,
/// policy and protocol answers stay final.
bool recoveryMayOutwait(BrokerException error) =>
    (const {502, 503, 504}.contains(error.status) &&
        const {
          'server_restarting',
          'invalid_response',
          'request_failed',
        }.contains(error.code)) ||
    error.serverRestarting ||
    error.networkUnavailable;

/// Used after retiring this view's stream or observing another window's pending
/// cleanup. Local closure is not proof that Host restored its display profile.
/// Observe fresh capabilities; never retry a count/connection mutation here.
///
/// [recovering]: the previous stream ended because the relay lost the Host.
/// Its service reconnects within seconds and restores the display before it
/// reports count control again; the transient states in between are waited
/// for too (up to 30 s) instead of failing: a reconnect 3 s after such a drop
/// can fail as display_not_supported where the same retry 0.4 s later
/// succeeds. [countControl] false (a view that prepares no virtual
/// monitor count) waits for the Host to stream again instead of for count
/// control.
///
/// [initialPreparation] also waits through an explicit maintenance/checking/
/// recovery observation even if count control is already advertised. It still
/// permits count activation when that is needed to make an inactive output
/// ready. A new HTTP response can contain an old Host observation; this helper
/// never treats HTTP freshness as proof of a newer Host readiness generation.
/// [refreshFirst] includes the first inventory read in this wait. Only explicit
/// post-transport recovery opts into [retryGatewayErrors]; it retries read-only
/// gateway failures within this same deadline, never a connection mutation.
///
/// [restarting]: the user restarted the VM from this window (the sound
/// card). Its power task, a stopped moment, the Host's absence and the
/// time before Windows signs in are waited through too, within [maxWait].
///
/// Restart recovery: a broker update ends every stream as
/// server_stopping. While the broker itself is away, a refused or reset
/// connection is retried like a gateway answer, every [restartPollInterval]
/// (inside this wait, not in a 1-2-4-8 s backoff). While its Host
/// is away, [waitHost] (host-ready-wait-v1) is answered by the broker the
/// moment the Host reported, instead of reading the whole list every 500 ms;
/// it returns null where the broker does not offer it, and the list is read
/// every 500 ms as before.
///
/// [hostUpdating]: a Host update ended the stream (host_update).
/// While the broker reports that update under way, the list is read every
/// [hostUpdatePollInterval]; the Host's own restart is then waited through
/// like any Host return. A Host that stays away after the update
/// (hostMissingAfterUpdate) ends the wait at once, and a wait that runs out
/// while the update still runs ends as `host_update` (409).
///
/// [hostAwayWait]: Windows restarted from inside the desktop (Start → 다시
/// 시작, an update, a crash) or from the desktop list (a power task) takes
/// longer than the 30 s a Host restart gets (within those the window would
/// give up while Windows is still starting). While recovering, the first read
/// that finds the Host away, or a power task under way, extends this wait to
/// [hostAwayWait] from then and waits like [restarting] (power task, Windows
/// sign-in); [onHostAway] is told once. Nothing says whether a local PC
/// restarts or was shut down, nor a VM while Proxmox does not answer: they
/// are waited for too.
///
/// A VM that stays off for [desktopOffAfter] ends a recovery as
/// `host_offline` with the reason `desktop_off`: somebody shut Windows down.
/// A restart done in Proxmox, or one that Windows was late for, passes
/// through a stop nobody announces. A shutdown seen here as a power task of
/// this account ends it with the first such read.
///
/// A Windows the broker calls not responding ends every wait at once as
/// `host_offline` with the reason `windows_not_responding`: it needs a
/// restart, not more waiting.
Future<DesktopMachine> waitForStreamDisplayControl(
  DesktopMachine machine, {
  required Future<DesktopMachine> Function() refresh,
  required bool Function() current,
  bool recovering = false,
  bool countControl = true,
  bool initialPreparation = false,
  bool independentTracks = false,
  bool refreshFirst = false,
  bool retryGatewayErrors = false,
  bool restarting = false,
  bool hostUpdating = false,
  Duration? maxWait,
  Future<bool?> Function()? waitHost,
  Duration? hostAwayWait,
  void Function()? onHostAway,
}) async {
  var retired = false;
  // Set once [hostAwayWait] took over: the wait is then a restart's.
  var hostAway = false;
  final result = Completer<DesktopMachine>();
  // Runs while the VM is off; and whether this account asked for that.
  Timer? offTimer;
  var askedOff = false;
  const desktopOff = BrokerException('host_offline', 409, 'desktop_off');
  void check() {
    if (retired || !current()) {
      throw const BrokerException('operation_cancelled');
    }
  }

  // A running VM whose Host service is restarting (a Host update, a worker or
  // capture failure, its own recovery) usually returns within seconds.
  // Production diagnostics: reconnecting in that gap failed at once as
  // display_not_supported, and the same retry seconds later succeeded.
  // A recovering stream was alive a moment ago: there, only a desktop known to
  // be off is not expected back.
  bool hostReturning(DesktopMachine value) =>
      value.hostOnline == false &&
      !value.sessionCleanup.pending &&
      !value.powerBusy &&
      (recovering && !initialPreparation
          ? value.status != MachineStatus.poweredOff
          : value.powerState == 'running' && !value.powerStale);

  // A locked Windows offers no second output until it is unlocked: its stream
  // starts with one (lock-stream-v1).
  bool settled(DesktopMachine value) =>
      (!independentTracks ||
              value.independentDisplayStreaming ||
              value.windowsLocked) &&
          !(initialPreparation &&
              (value.streamPreparation == StreamPreparation.maintenance ||
                  value.streamPreparation == StreamPreparation.checking ||
                  value.streamPreparation == StreamPreparation.recovery)) &&
          (countControl
              ? value.canConfigureDisplays
              : value.status == MachineStatus.ready);

  bool restartPending(DesktopMachine value) =>
      !value.sessionCleanup.pending &&
      (restarting
          ? (value.hostOnline != true ||
                value.powerBusy ||
                value.powerState != 'running' ||
                value.interactiveSession == false)
          // Windows restarting: the Host away or a power task running, then
          // Windows signing in.
          : hostAway &&
                (hostReturning(value) ||
                    value.powerBusy ||
                    (value.hostOnline == true &&
                        value.interactiveSession == false)));

  bool updatePending(DesktopMachine value) =>
      hostUpdating && value.hostUpdate.busy;

  bool waiting(DesktopMachine value) =>
      updatePending(value) ||
      restartPending(value) ||
      hostReturning(value) ||
      value.hostOnline == true &&
          (value.sessionCleanup.pending
              ? !value.canRecoverConsole
              : !settled(value) &&
                    value.interactiveSession != false &&
                    value.status != MachineStatus.poweredOff &&
                    !value.powerBusy &&
                    // Every wait outwaits a Host that is working on its
                    // display, not only a recovering one: a connection asked
                    // for 0.9 s after this window's own stream ended (a
                    // setting changed in the window, 2026-12-24) met the
                    // Host's half second without outputs, and one asked for
                    // as a restarted desktop came back met its first seconds;
                    // both failed at once as display_not_supported and
                    // connected a second later. A count somebody is changing
                    // is not waited for here: that request says display_busy.
                    // Nor is a Console, which keeps the display for as long
                    // as it is open: the caller says so (console_busy).
                    (recovering ||
                        !(value.display.busy || value.consoleInUse)) &&
                    streamPreparationTransient(value.streamPreparation));

  var latest = machine;
  BrokerException? gatewayFailure;
  // Restarts the deadline below from now ([hostAwayWait]).
  void Function(Duration wait)? extendWait;
  Future<DesktopMachine> read() async {
    while (true) {
      check();
      try {
        final fresh = await refresh().timeout(const Duration(seconds: 8));
        check();
        if (fresh.id != machine.id) {
          throw const BrokerException('invalid_response');
        }
        latest = fresh;
        gatewayFailure = null;
        if (hostAwayWait != null &&
            !hostAway &&
            recovering &&
            !initialPreparation &&
            (hostReturning(fresh) ||
                (fresh.powerBusy && !fresh.sessionCleanup.pending))) {
          hostAway = true;
          extendWait?.call(hostAwayWait);
          onHostAway?.call();
        }
        return fresh;
      } on BrokerException catch (error) {
        check();
        // Only an existing transport recovery may outwait a gateway response
        // or a restarting broker's refused/reset port. Parsed authorization/
        // policy/protocol decisions remain authoritative.
        if (!retryGatewayErrors ||
            !recovering ||
            initialPreparation ||
            !recoveryMayOutwait(error)) {
          rethrow;
        }
        gatewayFailure = error;
        await Future<void>.delayed(restartPollInterval);
        check();
      } on TimeoutException {
        // No answer within 8 s: the same lost network path, while recovering.
        check();
        if (!retryGatewayErrors || !recovering || initialPreparation) rethrow;
        gatewayFailure = const BrokerException('network_error', 0, 'timeout');
        await Future<void>.delayed(restartPollInterval);
        check();
      }
    }
  }

  Future<DesktopMachine> observe() async {
    var fresh = machine;
    if (refreshFirst) fresh = await read();
    // The broker's last host-ready answer was "reported": if the next read
    // still misses the Host, read the list again instead of asking at once.
    var answered = false;
    while (true) {
      check();
      if (hostUpdating && fresh.hostMissingAfterUpdate != null) {
        throw const BrokerException('host_update', 409);
      }
      if (fresh.windowsNotResponding && !fresh.powerBusy) {
        throw const BrokerException(
          'host_offline',
          409,
          'windows_not_responding',
        );
      }
      if (fresh.powerBusy && fresh.powerTaskStatus != 'stopped') {
        askedOff = const {'shutdown', 'stop'}.contains(fresh.powerAction);
      }
      final isOff =
          recovering &&
          !initialPreparation &&
          !restarting &&
          fresh.status == MachineStatus.poweredOff &&
          !fresh.powerBusy;
      if (isOff) {
        if (askedOff) throw desktopOff;
        offTimer ??= Timer(desktopOffAfter, () {
          if (!result.isCompleted) result.completeError(desktopOff);
        });
      } else {
        offTimer?.cancel();
        offTimer = null;
        if (!waiting(fresh)) return fresh;
      }
      // A Host that just reported is read again at the usual pace.
      Duration? pause =
          updatePending(fresh) && fresh.hostOnline == true && !answered
          ? hostUpdatePollInterval
          : const Duration(milliseconds: 500);
      if (waitHost != null && fresh.hostOnline != true && !answered) {
        try {
          final reported = await waitHost().timeout(
            const Duration(seconds: 10),
          );
          if (reported != null) {
            pause = null;
            answered = reported;
          }
        } catch (_) {
          // Its own failure (a gateway answer, a refused port): the list
          // read below decides, soon.
          pause = restartPollInterval;
        }
        check();
      } else {
        answered = false;
      }
      if (pause != null) await Future<void>.delayed(pause);
      check();
      fresh = await read();
    }
  }

  BrokerException timedOut() =>
      gatewayFailure ??
      BrokerException(
        // By the last read: a cleanup that ended while this waited is not
        // what the wait ran out on.
        latest.sessionCleanup.pending
            ? 'session_cleanup_pending'
            : updatePending(latest)
            ? 'host_update'
            // The restarted VM is up but nobody signed in to Windows.
            : (restarting || hostAway) &&
                  latest.hostOnline == true &&
                  latest.interactiveSession == false
            ? 'no_interactive_session'
            : hostReturning(latest) ||
                  restartPending(latest) ||
                  latest.status == MachineStatus.poweredOff
            ? 'host_offline'
            : independentTracks &&
                  latest.canConfigureDisplays &&
                  !latest.independentDisplayStreaming
            ? 'track_streaming_unavailable'
            // A wait of its own that ran out on a Host still working on its
            // display says what the list says of that Host (a display that
            // stays not ready, a repair that is needed), not that it is
            // being set up. A recovering window keeps its own text.
            : !recovering &&
                  latest.hostOnline == true &&
                  (latest.streamPreparation == StreamPreparation.display ||
                      latest.streamPreparation == StreamPreparation.recovery)
            ? streamDisplayRefusal(latest).code
            : 'host_maintenance',
        409,
      );

  // A deadline that [extendWait] can restart (Future.timeout's cannot).
  Timer? deadline;
  void arm(Duration wait) {
    deadline?.cancel();
    deadline = Timer(wait, () {
      if (!result.isCompleted) result.completeError(timedOut());
    });
  }

  extendWait = arm;
  arm(
    maxWait ??
        Duration(
          seconds: machine.sessionCleanup.pending
              ? 45
              : recovering
              ? 30
              : 15,
        ),
  );
  observe().then(
    (value) {
      if (!result.isCompleted) result.complete(value);
    },
    onError: (Object error, StackTrace stack) {
      if (!result.isCompleted) result.completeError(error, stack);
    },
  );
  try {
    return await result.future;
  } finally {
    deadline?.cancel();
    offTimer?.cancel();
    // A deadline cannot cancel an outstanding HTTP read. Its late result
    // must not schedule further reads or reach the caller's count mutation.
    retired = true;
  }
}

/// A read-only question a recovering stream asks before its wait (the
/// takeover check). A failure [recoveryMayOutwait] allows, or no answer
/// within [limit], is asked again every [restartPollInterval] until [within]
/// has passed; then the last failure stands. Any other failure stands at
/// once, and a retired caller ([current] false) ends it as
/// operation_cancelled. [before] is done ahead of every further question.
Future<void> askWhileRecovering(
  Future<void> Function() request, {
  required bool Function() current,
  required Duration within,
  Future<void> Function()? before,
  Duration limit = const Duration(seconds: 20),
}) async {
  var over = within <= Duration.zero;
  final deadline = over ? null : Timer(within, () => over = true);
  void check() {
    if (!current()) throw const BrokerException('operation_cancelled');
  }

  try {
    while (true) {
      try {
        await request().timeout(limit);
        return;
      } on BrokerException catch (error) {
        check();
        if (over || !recoveryMayOutwait(error)) rethrow;
      } on TimeoutException {
        check();
        if (over) rethrow;
      }
      await Future<void>.delayed(restartPollInterval);
      check();
      if (before != null) {
        await before();
        check();
      }
    }
  } finally {
    deadline?.cancel();
  }
}

/// Checks fresh owned outputs, rather than accepting a count-command ACK.
bool singleStreamDisplayReady(DesktopMachine machine) =>
    streamDisplayCountReady(machine, 1);

/// Why a desktop whose Host is connected offers no monitor count now, as the
/// failure its connection ends with, in the broker's order for a Host it
/// refuses a stream to (relay unavailableReason): setting up, nobody signed
/// in, no virtual display ready, not streaming for another reason. Nobody
/// signed in comes before the display: a Host without an unlocked Windows
/// session reads no display at all and reports it not ready too, and the way
/// in is the Console, which only that answer offers. Only a Host that could
/// stream and still offers no count is one without count control; saying
/// that of the others sent people to a wrong cause.
BrokerException streamDisplayRefusal(DesktopMachine machine) {
  if (machine.streamPreparation == StreamPreparation.maintenance) {
    return const BrokerException('host_maintenance', 409);
  }
  if (machine.interactiveSession == false) {
    return const BrokerException('no_interactive_session', 409);
  }
  if (machine.virtualDisplayReady == false) {
    return const BrokerException('virtual_display_required', 409);
  }
  if (machine.status != MachineStatus.ready) {
    return const BrokerException('streaming_unavailable', 409);
  }
  return const BrokerException('display_not_supported');
}

/// What the list said of a desktop when its connection could not be
/// prepared, as one number for that row (streamEnd, `error`): the two
/// failures of 2026-12-24 left nothing to tell which state they had met.
/// Decimal places, left to right:
///   1  always (so a state is never 0)
///   the Host: 0 not said, 1 connected, 2 away
///   somebody signed in to Windows: 0 not said, 1 yes, 2 no
///   a virtual display ready: 0 not said, 1 yes, 2 no
///   two places, a sum: 1 count control offered, 2 the list's display entry
///      supported, 4 that entry stale, 8 a count being changed, 16 the
///      earlier connection still being cleaned up, 32 a power task running
///   two places: 00 the Host states nothing, else 1 + the index of its state
///      in [StreamPreparation] (01 restart ... 09 recovery, 10 display,
///      13 maintenance, 14 checking)
int desktopStateCode(DesktopMachine machine) {
  int said(bool? value) => value == null
      ? 0
      : value
      ? 1
      : 2;
  final flags =
      (machine.virtualMonitorControl ? 1 : 0) +
      (machine.display.supported ? 2 : 0) +
      (machine.display.stale ? 4 : 0) +
      (machine.display.busy ? 8 : 0) +
      (machine.sessionCleanup.pending ? 16 : 0) +
      (machine.powerBusy ? 32 : 0);
  final preparation = machine.streamPreparation;
  return 10000000 +
      said(machine.hostOnline) * 1000000 +
      said(machine.interactiveSession) * 100000 +
      said(machine.virtualDisplayReady) * 10000 +
      flags * 100 +
      (preparation == null ? 0 : preparation.index + 1);
}

bool streamDisplayCountReady(DesktopMachine machine, int count) =>
    !machine.sessionCleanup.pending &&
    (count == 1 || count == 2) &&
    machine.hostOnline == true &&
    machine.virtualMonitorControl &&
    machine.display.supported &&
    !machine.display.stale &&
    !machine.display.busy &&
    !machine.powerBusy &&
    machine.display.activeCount == count &&
    machine.monitors.length == count &&
    machine.monitors.map((m) => m.id).toSet().containsAll([
      '0',
      if (count == 2) '1',
    ]);

Future<DesktopMachine> prepareSingleStreamDisplay(
  DesktopMachine machine,
  Future<DesktopMachine> Function(int count)? configure,
) async {
  return prepareStreamDisplayCount(machine, 1, configure);
}

Future<DesktopMachine> prepareStreamDisplayCount(
  DesktopMachine machine,
  int count,
  Future<DesktopMachine> Function(int count)? configure,
) async {
  if (count != 1 && count != 2) {
    throw const BrokerException('invalid_display_count');
  }
  if (machine.sessionCleanup.pending) {
    throw const BrokerException('session_cleanup_pending', 409);
  }
  if (streamDisplayCountReady(machine, count)) return machine;
  // An offline Host says nothing about display support; report it as such.
  if (machine.hostOnline == false) {
    throw BrokerException(
      'host_offline',
      409,
      machine.status == MachineStatus.poweredOff && !machine.powerBusy
          ? 'desktop_off'
          : null,
    );
  }
  if (!machine.virtualMonitorControl || !machine.display.supported) {
    throw streamDisplayRefusal(machine);
  }
  if (configure == null) {
    throw const BrokerException('display_not_supported');
  }
  final fresh = await configure(count).timeout(
    const Duration(seconds: 32),
    onTimeout: () => throw const BrokerException('display_operation_timeout'),
  );
  if (fresh.id != machine.id || !streamDisplayCountReady(fresh, count)) {
    throw const BrokerException('display_operation_unknown');
  }
  return fresh;
}
