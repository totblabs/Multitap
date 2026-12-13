// The common media/session owner only. Clipboard bytes and native APIs are fake.
import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/clipboard_policy.dart';
import 'package:multitap_client/data/clipboard_session.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/data/stream_capacity.dart';
import 'package:multitap_client/data/stream_size.dart';
import 'package:multitap_client/models/stream_options.dart';
import 'package:multitap_client/ui/clipboard_notices.dart';

import 'profile_track_resize_test.dart' as resize;
import 'profile_track_session_test.dart' as profile;
import 'remote_session_test.dart' show SessionMedia, SessionSocket, packet;
import 'session_recovery_test.dart' show RecoveryMedia, connected;
import 'session_resume_test.dart' show message, tokenA;
import 'track_stream_test.dart' as outputs;

class _Clipboard extends ClipboardSession {
  _Clipboard()
    : super(
        url: Uri.parse(
          'wss://fixture.invalid/api/v1/sessions/qa-session/clipboard',
        ),
        token: 'fixture-only',
        sessionId: 'qa-session',
      );
  bool ended = false, retry = false;
  int starts = 0, sharingCalls = 0;
  ClipboardSession? inheritedFrom, inheritedAtStart;
  Completer<void>? cleanup;
  @override
  void inheritRecoveryFrom(ClipboardSession previous) {
    inheritedFrom = previous;
    super.inheritRecoveryFrom(previous);
  }

  @override
  bool get closed => ended;
  @override
  bool get canReconnect => ended && retry;
  @override
  Future<void> start() async {
    inheritedAtStart = inheritedFrom;
    starts++;
    ready = true;
  }

  /// The pair is ready, as the real owner tells its listeners.
  void announceReady() {
    ready = true;
    notifyListeners();
  }

  @override
  Future<void> setSharingActive(bool active) async {
    sharingCalls++;
  }

  @override
  Future<void> close({String reason = 'clipboard_transport_closed'}) async {
    ended = true;
    ready = false;
    if (reason == 'clipboard_session_closed') retry = false;
    await cleanup?.future;
  }

  void fail({
    bool transient = true,
    String code = 'clipboard_transport_closed',
  }) {
    ended = true;
    retry = transient;
    error = code;
    ready = false;
    notifyListeners();
  }
}

class _Fixture {
  _Fixture({
    this.resume = false,
    this.viewport = false,
    this.tracks = false,
    this.probe,
  });

  final bool viewport, tracks;
  final Completer<DecoderAdmission>? probe;

  /// session-resume-v1 granted: the stream can be away and come back.
  final bool resume;

  /// The client's own resume dial, held open until a test completes it.
  Completer<WebSocket>? redial;
  final socket = SessionSocket();
  late final SessionMedia media = tracks ? profile.Media() : RecoveryMedia();
  final created = <_Clipboard>[];
  late final current = RemoteSession(
    connection: BrokerConnection(
      sessionId: tracks ? 'track-session' : 'qa-session',
      options: tracks ? outputs.options : const StreamOptions(),
      epochMedia: viewport,
      viewportProvisioning: viewport,
      trackPlan: tracks ? outputs.plan() : null,
      profileTracks: tracks,
      streamSize: probe == null ? null : DecoderLimits.safeDefault,
      streamSizeV2: probe != null,
      webSocketUrl: Uri.parse(
        'wss://fixture.invalid/api/v1/sessions/qa-session',
      ),
      clipboardWebSocketUrl: Uri.parse(
        'wss://fixture.invalid/api/v1/sessions/qa-session/clipboard',
      ),
      clipboardPolicy: const ClipboardPolicy(textToRemote: true),
      sessionResume: resume,
      resumeGraceMs: 15000,
    ),
    token: 'fixture-only',
    media: media,
    clock: viewport || tracks ? profile.Clock() : null,
    capacity: probe == null ? null : (_, _) => probe!.future,
    dialer: (_, _) async => socket,
    resumeDialer: (_, _, _) => (redial = Completer<WebSocket>()).future,
    clipboardFactory: (_, _) {
      final fresh = _Clipboard();
      created.add(fresh);
      return fresh;
    },
  );
  Future<void> start(WidgetTester t) async {
    if (tracks) {
      unawaited(current.start());
      await t.pump();
      socket.incoming.add(jsonEncode(resize.metadata(outputs.plan())));
      await t.pump();
      socket.incoming.add(outputs.packet(0));
      socket.incoming.add(outputs.packet(1));
      await t.pump();
      await t.pump(const Duration(milliseconds: 1100));
    } else {
      await connected(t, current, socket);
    }
    await t.pump();
    expect(current.frameReady, isTrue);
    expect(created, hasLength(1));
  }

  Future<bool> changeSize() => tracks
      ? current.resizeTracks(resize.nextPlan())
      : current.resizeViewport(1346, 812);

  void refuseSize() {
    final pending = probe;
    if (pending != null) {
      expect(socket.sent.any((e) => e['type'] == resizeType), isFalse);
      pending.completeError(const StreamCapacityException('unsupported_size'));
      return;
    }
    final command = socket.sent.singleWhere((e) => e['type'] == resizeType);
    socket.incoming.add(jsonEncode({
      'type': '$resizeType.failed',
      'requestId': command['requestId'],
      'unchanged': true,
      'reason': tracks ? 'track_streaming_unavailable' : 'unsupported_display_mode',
    }));
  }

  String get resizeType => tracks ? 'stream.tracks.resize' : 'stream.resize';

  Future<void> expectRedial(WidgetTester t, int delayMs) async {
    final previous = created.last;
    final before = created.length;
    expect(current.clipboardRecovering, isTrue);
    await t.pump(Duration(milliseconds: delayMs - 1));
    expect(created, hasLength(before));
    await t.pump(const Duration(milliseconds: 1));
    await t.pump();
    expect(created, hasLength(before + 1));
    expect(created.last.inheritedAtStart, same(previous));
    expect(created.last.starts, 1);
    expect(current.clipboardRecovering, isFalse);
  }

  Future<void> videoStillWorks(WidgetTester t) async {
    final before = current.receivedBytes;
    socket.incoming.add(packet());
    await t.pump();
    await t.pump();
    expect(current.receivedBytes, greaterThan(before));
    expect(current.closed, isFalse);
    expect(socket.wasClosed, isFalse);
    expect(media.stopped, isFalse);
    expect(
      socket.sent.where((value) => value['type'] == 'session.stop'),
      isEmpty,
    );
  }

  Future<void> close() async {
    for (final item in created) {
      if (item.cleanup != null && !item.cleanup!.isCompleted) {
        item.cleanup!.complete();
      }
    }
    await current.close();
    await media.events.close();
  }
}

void main() {
  group('clipboard during resize', () {
    for (final tracks in [false, true]) {
      final mode = tracks ? 'tracks' : 'viewport';
      for (final probing in [false, true]) {
        final refusal = probing ? 'capacity refused' : 'unchanged';
        testWidgets('$mode $refusal keeps the unspent first delay', (t) async {
          final f = _Fixture(
            tracks: tracks,
            viewport: !tracks,
            probe: probing ? Completer<DecoderAdmission>() : null,
          );
          try {
            await f.start(t);
            f.created.single.fail();
            final changed = f.changeSize();
            await t.pump();
            expect(f.current.resizing, isTrue);
            await t.pump(const Duration(seconds: 1));
            expect(f.created, hasLength(1));
            f.refuseSize();
            await t.pump();
            expect(await changed, isFalse);
            expect(f.current.resizing, isFalse);
            expect(f.current.frameReady, isTrue);
            expect(f.media.stopped, isFalse);
            await f.expectRedial(t, 1000);
            f.created.last.fail();
            await f.expectRedial(t, 2000);
            expect(f.current.clipboardLost, isFalse);
          } finally {
            await f.close();
          }
        });
      }
    }

    testWidgets('loss after dispatch still recovers when the picture stays', (
      t,
    ) async {
      final f = _Fixture(viewport: true);
      try {
        await f.start(t);
        final changed = f.changeSize();
        await t.pump();
        expect(f.current.resizing, isTrue);
        f.created.single.fail();
        await t.pump(const Duration(seconds: 2));
        expect(f.created, hasLength(1));
        f.refuseSize();
        await t.pump();
        expect(await changed, isFalse);
        await f.expectRedial(t, 1000);
      } finally {
        await f.close();
      }
    });

    testWidgets('a quick refusal leaves the existing timer alone', (t) async {
      final f = _Fixture(viewport: true);
      try {
        await f.start(t);
        f.created.single.fail();
        final changed = f.changeSize();
        await t.pump();
        await t.pump(const Duration(milliseconds: 400));
        f.refuseSize();
        await t.pump();
        expect(await changed, isFalse);
        await f.expectRedial(t, 600);
        await t.pump(const Duration(seconds: 3));
        expect(f.created, hasLength(2));
      } finally {
        await f.close();
      }
    });

    testWidgets('native cleanup interrupted by resize keeps the second delay', (
      t,
    ) async {
      final f = _Fixture(viewport: true);
      try {
        await f.start(t);
        f.created.single.fail();
        await f.expectRedial(t, 1000);
        final previous = f.created.last..cleanup = Completer<void>();
        previous.fail();
        await t.pump(const Duration(seconds: 2));
        expect(f.current.clipboardRecovering, isTrue);
        final changed = f.changeSize();
        await t.pump();
        expect(f.current.resizing, isTrue);
        previous.cleanup!.complete();
        await t.pump();
        expect(f.created, hasLength(2));
        f.refuseSize();
        await t.pump();
        expect(await changed, isFalse);
        await f.expectRedial(t, 2000);
        f.created.last.fail();
        await f.expectRedial(t, 4000);
      } finally {
        await f.close();
      }
    });

    testWidgets('a superseded viewport probe has no response to wait for', (
      t,
    ) async {
      final probe = Completer<DecoderAdmission>();
      final f = _Fixture(viewport: true, probe: probe);
      try {
        await f.start(t);
        var wanted = true;
        f.created.single.fail();
        final changed = f.current.resizeViewport(1346, 812, isCurrent: () => wanted);
        await t.pump();
        expect(f.current.resizing, isTrue);
        await t.pump(const Duration(seconds: 1));
        wanted = false;
        probe.complete(const DecoderAdmission(DecoderLimits.safeDefault, [
          StreamSourceSize(1346, 812),
        ]));
        await t.pump();
        expect(await changed, isFalse);
        expect(f.socket.sent.any((e) => e['type'] == f.resizeType), isFalse);
        await f.expectRedial(t, 1000);
      } finally {
        await f.close();
      }
    });

    for (final cause in ['clipboard_policy_changed', 'clipboard_invalid_message']) {
      testWidgets('$cause remains terminal after unchanged', (t) async {
        final f = _Fixture(viewport: true);
        try {
          await f.start(t);
          final old = f.created.single;
          old.fail();
          final changed = f.changeSize();
          await t.pump();
          old.fail(transient: false, code: cause);
          await t.pump(const Duration(seconds: 1));
          f.refuseSize();
          await t.pump();
          expect(await changed, isFalse);
          await t.pump(const Duration(seconds: 16));
          expect(f.current.clipboardRecovering, isFalse);
          expect(f.current.clipboardLost, isFalse);
          expect(f.created, [old]);
          expect(old.error, cause);
        } finally {
          await f.close();
        }
      });
    }

    testWidgets('a probe returning after close cannot restart sharing', (
      t,
    ) async {
      final f = _Fixture(viewport: true, probe: Completer<DecoderAdmission>());
      try {
        await f.start(t);
        f.created.single.fail();
        final changed = f.changeSize();
        await t.pump();
        expect(f.current.resizing, isTrue);
        await t.pump(const Duration(seconds: 1));
        await f.current.close();
        f.refuseSize();
        await t.pump();
        expect(await changed, isFalse);
        await t.pump(const Duration(seconds: 16));
        expect(f.current.clipboardRecovering, isFalse);
        expect(f.current.closed, isTrue);
        expect(f.created, hasLength(1));
      } finally {
        await f.close();
      }
    });
  });

  testWidgets('a queued clipboard notice belongs only to its live session', (
    t,
  ) async {
    final notices = ClipboardNotices();
    final shown = <Duration>[];
    RemoteSession? current;
    void watch() =>
        notices.watch(() => current, (_, duration, _) => shown.add(duration));

    final first = _Fixture(), second = _Fixture();
    await first.start(t);
    await second.start(t);
    current = first.current;
    first.created.single.fail(
      transient: false,
      code: 'clipboard_policy_changed',
    );
    watch();
    current = second.current;
    // This fixture has no view to request the frame that delivers notices.
    t.binding.scheduleFrame();
    await t.pump();
    expect(shown, isEmpty);
    second.created.single.fail(
      transient: false,
      code: 'clipboard_policy_changed',
    );
    watch();
    watch();
    t.binding.scheduleFrame();
    await t.pump();
    expect(shown, [const Duration(seconds: 6)]);
    await first.close();
    await second.close();
  });

  testWidgets(
    'a Host outage during native cleanup defers clipboard replacement',
    (t) async {
      final f = _Fixture(resume: true);
      await f.start(t);
      final old = f.created.single..cleanup = Completer<void>();
      old.fail();
      await t.pump(const Duration(seconds: 1));
      f.socket.incoming.add(message('session.resuming'));
      await t.pump();
      expect(f.current.resuming, isTrue);
      old.cleanup!.complete();
      await t.pump();
      await t.pump(const Duration(seconds: 5));
      expect(f.created, hasLength(1));
      f.socket.incoming.add(message('session.resumed'));
      await t.pump();
      await t.pump(const Duration(milliseconds: 999));
      expect(f.created, hasLength(1));
      await t.pump(const Duration(milliseconds: 1));
      await t.pump();
      expect(f.created, hasLength(2));
      expect(f.created.last.inheritedAtStart, same(old));
      expect(f.created.last.starts, 1);
      await f.close();
    },
  );

  testWidgets(
    'A transient pair failure waits for old native cleanup, creates a fresh owner and leaves video running',
    (t) async {
      final f = _Fixture();
      await f.start(t);
      final old = f.created.single..cleanup = Completer<void>();
      old.fail();
      expect(f.current.clipboardRecovering, isTrue);
      await t.pump(const Duration(milliseconds: 999));
      expect(f.created, hasLength(1));
      await t.pump(const Duration(milliseconds: 1));
      expect(
        f.created,
        hasLength(1),
        reason: 'Never overlap native clipboard owners.',
      );
      await f.videoStillWorks(t);
      old.cleanup!.complete();
      await t.pump();
      await t.pump();
      expect(f.created, hasLength(2));
      expect(f.created.last.starts, 1);
      expect(f.created.last.inheritedAtStart, same(old));
      expect(identical(f.current.clipboard, old), isFalse);
      expect(f.current.clipboardRecovering, isFalse);
      await f.videoStillWorks(t);
      await f.close();
    },
  );

  // clipboard-redial-v1. Before, a connection had three attempts in all and
  // the fourth loss left the clipboard off until the next connection.
  testWidgets(
    'A channel that keeps failing is dialled after 1, 2 and 4 s, then every 15 s for as long as the connection lives, and the views are told once it takes long',
    (t) async {
      expect(RemoteSession.clipboardQuickRedials, 3);
      expect(RemoteSession.clipboardSteadyRedial, const Duration(seconds: 15));
      expect(RemoteSession.clipboardSettled, const Duration(seconds: 10));
      expect(
        [for (var n = 0; n < 6; n++) RemoteSession.clipboardRedialDelay(n)],
        const [
          Duration(seconds: 1),
          Duration(seconds: 2),
          Duration(seconds: 4),
          Duration(seconds: 15),
          Duration(seconds: 15),
          Duration(seconds: 15),
        ],
      );
      final f = _Fixture();
      await f.start(t);
      var told = 0;
      var lost = f.current.clipboardLost;
      f.current.addListener(() {
        if (f.current.clipboardLost != lost) {
          lost = f.current.clipboardLost;
          told++;
        }
      });
      expect(lost, isFalse);
      for (final seconds in [1, 2, 4, ...List.filled(40, 15)]) {
        final count = f.created.length;
        f.created.last.fail();
        expect(f.current.clipboardRecovering, isTrue);
        expect(
          f.current.clipboardLost,
          seconds == 15,
          reason: 'The quick attempts say nothing; the steady ones do',
        );
        await t.pump(Duration(milliseconds: seconds * 1000 - 1));
        expect(f.created, hasLength(count));
        await t.pump(const Duration(milliseconds: 1));
        await t.pump();
        expect(f.created, hasLength(count + 1));
      }
      expect(f.created, hasLength(44));
      expect(told, 1, reason: 'One notice for one outage');
      await f.videoStillWorks(t);
      // The pair is ready at last: the views are told it is back.
      f.created.last.announceReady();
      expect(f.current.clipboardLost, isFalse);
      expect(told, 2);
      expect(f.current.clipboardRecovering, isFalse);
      await f.close();
    },
  );

  testWidgets(
    'A pair that stayed ready for ten seconds starts the count again; one that got ready and fell at once does not',
    (t) async {
      final f = _Fixture();
      await f.start(t);
      Future<void> lose(int seconds) async {
        final count = f.created.length;
        f.created.last.fail();
        await t.pump(Duration(milliseconds: seconds * 1000 - 1));
        expect(f.created, hasLength(count), reason: '$seconds s');
        await t.pump(const Duration(milliseconds: 1));
        await t.pump();
        expect(f.created, hasLength(count + 1), reason: '$seconds s');
        f.created.last.announceReady();
        expect(f.current.clipboardLost, isFalse);
      }

      // Ready, and gone again one millisecond before the settling time: the
      // delays grow as if no pair had come, four dials a minute at most.
      for (final seconds in [1, 2, 4, 15, 15, 15]) {
        await lose(seconds);
        await t.pump(const Duration(milliseconds: 9999));
      }
      await lose(15);
      // A later notice of the same pair (a transfer, a setting) does not
      // move the start of its time.
      await t.pump(const Duration(seconds: 6));
      f.created.last.announceReady();
      await t.pump(const Duration(seconds: 4));
      // This pair lasted: the next losses start from the first delay.
      for (final seconds in [1, 2, 4, 15]) {
        await lose(seconds);
      }
      await f.videoStillWorks(t);
      await f.close();
    },
  );

  testWidgets(
    'A channel that ends for good after the steady dials began is no longer "being reconnected", and nothing is dialled',
    (t) async {
      final f = _Fixture();
      await f.start(t);
      for (final seconds in [1, 2, 4]) {
        f.created.last.fail();
        await t.pump(Duration(seconds: seconds));
        await t.pump();
      }
      f.created.last.fail();
      expect(f.current.clipboardLost, isTrue);
      await t.pump(const Duration(seconds: 15));
      await t.pump();
      expect(f.created, hasLength(5));
      f.created.last.fail(transient: false, code: 'clipboard_policy_changed');
      expect(f.current.clipboardLost, isFalse);
      await t.pump(const Duration(seconds: 60));
      expect(f.created, hasLength(5));
      expect(f.current.clipboardRecovering, isFalse);
      await f.videoStillWorks(t);
      await f.close();
    },
  );

  // The field case of 2026-12-08: three losses within fifteen seconds, each
  // dial answered; then hours later a fourth. Every one is dialled.
  testWidgets(
    'A long connection that loses its clipboard again and again gets it back every time',
    (t) async {
      final f = _Fixture();
      await f.start(t);
      for (var loss = 0; loss < 30; loss++) {
        final count = f.created.length;
        f.created.last.fail();
        await t.pump(const Duration(seconds: 1));
        await t.pump();
        expect(f.created, hasLength(count + 1), reason: 'loss ${loss + 1}');
        expect(f.created.last.starts, 1);
        f.created.last.announceReady();
        expect(f.current.clipboardLost, isFalse);
        await t.pump(const Duration(minutes: 13));
      }
      await f.videoStillWorks(t);
      await f.close();
    },
  );

  for (final code in [
    'authorization_revoked',
    'clipboard_policy_denied',
    'clipboard_invalid_message',
  ]) {
    testWidgets(
      'Policy/security closure stays closed without automatic pair attempts: $code',
      (t) async {
        final f = _Fixture();
        await f.start(t);
        f.created.single.fail(transient: false, code: code);
        await t.pump(const Duration(seconds: 60));
        expect(f.created, hasLength(1));
        expect(f.current.clipboardRecovering, isFalse);
        expect(f.current.clipboardLost, isFalse);
        await f.videoStillWorks(t);
        await f.close();
      },
    );
  }

  testWidgets(
    'Closing video while clipboard cleanup is pending cancels the scheduled replacement',
    (t) async {
      final f = _Fixture();
      await f.start(t);
      final old = f.created.single..cleanup = Completer<void>();
      old.fail();
      await t.pump(const Duration(seconds: 1));
      unawaited(f.current.close());
      await t.pump(const Duration(seconds: 2));
      old.cleanup!.complete();
      await t.pump();
      await t.pump(const Duration(seconds: 8));
      expect(f.created, hasLength(1));
      expect(f.current.closed, isTrue);
      await f.close();
    },
  );

  testWidgets(
    'An old native cleanup that does not end never permits an overlapping fresh owner, however long; once it ends the next attempt owns the clipboard',
    (t) async {
      final f = _Fixture();
      await f.start(t);
      final old = f.created.single..cleanup = Completer<void>();
      old.fail();
      for (var second = 0; second < 120; second++) {
        await t.pump(const Duration(seconds: 1));
        expect(
          f.created,
          hasLength(1),
          reason: 'Never overlap native clipboard owners.',
        );
      }
      expect(f.current.clipboardLost, isTrue);
      await f.videoStillWorks(t);
      old.cleanup!.complete();
      await t.pump(const Duration(seconds: 21));
      await t.pump();
      expect(f.created, hasLength(2));
      expect(f.created.last.inheritedAtStart, same(old));
      expect(f.created.last.starts, 1);
      await f.close();
    },
  );
  // session-resume-v1: the clipboard channel is lost with the stream. Its
  // attempts used to be spent in the first seconds of the outage, so a
  // connection that resumed later kept a dead clipboard.
  testWidgets(
    'While the Host is away a lost channel spends no attempt; the resumed stream starts it again from the first delay',
    (t) async {
      final f = _Fixture(resume: true);
      await f.start(t);
      f.socket.incoming.add(message('session.resuming'));
      await t.pump();
      expect(f.current.resuming, isTrue);
      f.created.single.fail();
      expect(f.current.clipboardRecovering, isFalse);
      await t.pump(const Duration(seconds: 12));
      expect(
        f.created,
        hasLength(1),
        reason: 'A dial while the stream is away',
      );
      f.socket.incoming.add(message('session.resumed'));
      await t.pump();
      expect(f.current.resuming, isFalse);
      expect(f.current.clipboardRecovering, isTrue);
      // Counted from the resume: 1, 2 and 4 s, then every 15 s.
      for (final seconds in [1, 2, 4, 15, 15]) {
        final count = f.created.length;
        if (count > 1) f.created.last.fail();
        await t.pump(Duration(milliseconds: seconds * 1000 - 1));
        expect(f.created, hasLength(count));
        await t.pump(const Duration(milliseconds: 1));
        await t.pump();
        expect(f.created, hasLength(count + 1));
      }
      expect(f.current.clipboardLost, isTrue);
      await f.videoStillWorks(t);
      await f.close();
    },
  );

  testWidgets(
    'Attempts spent before the stream went away do not count against the resumed stream, and a delay that ends while it is away is not spent',
    (t) async {
      final f = _Fixture(resume: true);
      await f.start(t);
      for (final seconds in [1, 2]) {
        f.created.last.fail();
        await t.pump(Duration(seconds: seconds));
        await t.pump();
      }
      expect(f.created, hasLength(3));
      // The third delay (4 s) is running when the Host goes away.
      f.created.last.fail();
      expect(f.current.clipboardRecovering, isTrue);
      await t.pump(const Duration(seconds: 1));
      f.socket.incoming.add(message('session.resuming'));
      await t.pump();
      await t.pump(const Duration(seconds: 10));
      expect(
        f.created,
        hasLength(3),
        reason: 'A dial while the stream is away',
      );
      expect(f.current.clipboardRecovering, isFalse);
      f.socket.incoming.add(message('session.resumed'));
      await t.pump();
      for (final seconds in [1, 2, 4, 15]) {
        final count = f.created.length;
        if (count > 3) f.created.last.fail();
        await t.pump(Duration(milliseconds: seconds * 1000 - 1));
        expect(f.created, hasLength(count), reason: '$seconds s');
        await t.pump(const Duration(milliseconds: 1));
        await t.pump();
        expect(f.created, hasLength(count + 1), reason: '$seconds s');
      }
      await f.close();
    },
  );

  testWidgets(
    'A refusal while the stream is away stays closed after the resume',
    (t) async {
      final f = _Fixture(resume: true);
      await f.start(t);
      f.socket.incoming.add(message('session.resuming'));
      await t.pump();
      f.created.single.fail(transient: false, code: 'authorization_revoked');
      f.socket.incoming.add(message('session.resumed'));
      await t.pump();
      expect(f.current.resuming, isFalse);
      await t.pump(const Duration(seconds: 60));
      expect(f.created, hasLength(1));
      expect(f.current.clipboardRecovering, isFalse);
      expect(f.current.clipboardLost, isFalse);
      await f.videoStillWorks(t);
      await f.close();
    },
  );

  testWidgets('A resume with a live channel starts nothing', (t) async {
    final f = _Fixture(resume: true);
    await f.start(t);
    f.socket.incoming.add(message('session.resuming'));
    await t.pump();
    f.socket.incoming.add(message('session.resumed'));
    await t.pump();
    await t.pump(const Duration(seconds: 8));
    expect(f.created, hasLength(1));
    expect(f.current.clipboardRecovering, isFalse);
    await f.close();
  });

  testWidgets(
    'When the client socket is replaced the channel waits for the new socket, then starts again',
    (t) async {
      final f = _Fixture(resume: true);
      await f.start(t);
      f.socket.incoming.add(message('session.resume.token', tokenA));
      await t.pump();
      unawaited(f.socket.incoming.close()); // dropped without a close frame
      await t.pump();
      await t.pump();
      expect(f.current.resuming, isTrue, reason: f.current.error);
      f.created.single.fail();
      await t.pump(const Duration(seconds: 12));
      expect(
        f.created,
        hasLength(1),
        reason: 'A dial while the stream is away',
      );
      expect(f.current.clipboardRecovering, isFalse);
      final second = SessionSocket();
      f.redial!.complete(second);
      await t.pump();
      await t.pump();
      expect(f.current.resuming, isFalse);
      expect(f.current.closed, isFalse, reason: f.current.error);
      expect(f.current.clipboardRecovering, isTrue);
      await t.pump(const Duration(seconds: 1));
      await t.pump();
      expect(f.created, hasLength(2));
      expect(f.created.last.starts, 1);
      await f.current.close();
      await f.media.events.close();
    },
  );
}
