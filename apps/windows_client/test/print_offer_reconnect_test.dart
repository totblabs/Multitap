// Print dialogs outlive a print-v1 socket. Exercise the real redial, Windows
// RemoteView and AndroidPrintOffers. Only the channels and files are fakes.
import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_print.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/native_print.dart' show printCodeMessage;
import 'package:multitap_client/data/print_session.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/l10n/l10n.dart';
import 'package:multitap_client/ui/app_theme.dart';
import 'package:multitap_client/ui/print_dialog.dart';
import 'package:multitap_client/ui/remote_view.dart';

import 'remote_session_test.dart'
    show SessionMedia, SessionSocket, info, packet;
import 'session_recovery_test.dart' show mockPresentation;
import 'stream_display_entry_test.dart' show entryMachine;

const _id = 'test-print-session';
final _url = Uri.parse('wss://fixture.invalid/api/v1/sessions/$_id');
const _revoked = 'print_policy_changed';

// Neither the PDF nor the PC's remembered printer is read from disk.
class _File extends Fake implements File {
  _File(this.path);
  @override
  final String path;
  @override
  Future<int> length() async => throw const FileSystemException('no fixture');
}

class _Printer extends PrintSession {
  _Printer() : super(url: _url, sessionId: _id, token: 'fixture-only');

  final held = <PrintDocument>[];
  final finished = <(PrintDocument, PrintOutcome)>[];

  @override
  Future<void> start() async {
    ready = true;
    notifyListeners();
  }

  PrintDocument receive(String channel) {
    // Job IDs can be reused across channels. Only the object that offered
    // the document owns its result, even if a new printer is already ready.
    final document = PrintDocument(
      jobId: 'same-job',
      title: channel,
      size: 4,
      file: _File('$channel.pdf'),
    );
    pending.add(document);
    signal();
    return document;
  }

  void signal() => notifyListeners();

  @override
  void hold(PrintDocument document) => held.add(document);

  @override
  Future<void> finish(PrintDocument document, PrintOutcome outcome) async {
    finished.add((document, outcome));
    pending.remove(document);
    notifyListeners();
  }

  void end(String? reason) {
    closed = true;
    ready = false;
    error = reason;
    lostDocuments = pending.where((doc) => !held.contains(doc)).length;
    pending.clear();
    notifyListeners();
  }

  @override
  Future<void> close() async => end(null);
}

class _Android implements AndroidPrintBridge {
  final offered = <PrintDocument>[];
  final answers = <Completer<bool>>[];

  @override
  Future<bool> print(PrintDocument document) {
    offered.add(document);
    final answer = Completer<bool>();
    answers.add(answer);
    return answer.future;
  }
}

Future<void> _frames(WidgetTester t) async {
  await t.pump();
  await t.pump();
  await t.pump(const Duration(milliseconds: 350));
  await t.pump();
}

class _Windows {
  final socket = SessionSocket(), media = SessionMedia();
  final printers = <_Printer>[];
  final saves = <Completer<bool>>[];
  late final session = RemoteSession(
    connection: BrokerConnection(
      sessionId: _id,
      webSocketUrl: _url,
      printWebSocketUrl: _url,
      sessionResume: true,
      resumeGraceMs: 15000,
    ),
    token: 'fixture-only',
    media: media,
    dialer: (_, _) async => socket,
    printFactory: (_, _, _) {
      final printer = _Printer();
      printers.add(printer);
      return printer;
    },
  );

  Future<void> show(WidgetTester t) async {
    mockPresentation();
    t.view.devicePixelRatio = 1;
    t.view.physicalSize = const Size(1366, 768);
    addTearDown(t.view.resetDevicePixelRatio);
    addTearDown(t.view.resetPhysicalSize);
    const channel = MethodChannel('multitap/print');
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(channel, (call) async {
      if (call.method == 'printers') return <Object?>[];
      if (call.method == 'pages') return null;
      if (call.method == 'save') {
        final done = Completer<bool>();
        saves.add(done);
        return {'ok': await done.future};
      }
      fail('Unexpected native print request');
    });
    addTearDown(() => messenger.setMockMethodCallHandler(channel, null));
    await t.pumpWidget(
      MaterialApp(
        theme: buildAppTheme(),
        home: RemoteView(
          machine: entryMachine(1),
          load: () async => session,
          sessionGuideEnabled: false,
        ),
      ),
    );
    await t.pump();
    await t.pump();
    socket.incoming.add(jsonEncode(info));
    await t.pump();
    await t.pump();
    socket.incoming.add(packet());
    await t.pump();
    await t.pump();
    socket.incoming.add(
      jsonEncode({
        'type': 'session.resume.token',
        'sessionId': _id,
        'token': 'A' * 43,
        'channelResumeProtocol': 'channel-resume-v1',
      }),
    );
    await t.pump();
    expect(session.frameReady, isTrue);
    expect(session.channelResume, isTrue);
    expect(session.printer, same(printers.single));
  }

  Future<_Printer> replace(WidgetTester t) async {
    final first = printers.single;
    first.end('print_transport_closed');
    expect(first.recovering, isTrue);
    await t.pump(const Duration(seconds: 1));
    await t.pump();
    expect(printers, hasLength(2));
    expect(session.printer, same(printers.last));
    expect(first.recovering, isFalse);
    return printers.last;
  }

  Future<void> close(WidgetTester t) async {
    await t.pumpWidget(const SizedBox.shrink());
    for (var i = 0; i < 4; i++) {
      await t.pump(const Duration(seconds: 3));
    }
    await session.close();
    await media.events.close();
  }
}

void _windowsTest(
  String name,
  Future<void> Function(WidgetTester, _Windows) run,
) {
  testWidgets(name, (t) async {
    await IOOverrides.runZoned(() async {
      final window = _Windows();
      await window.show(t);
      try {
        await run(t, window);
      } finally {
        await window.close(t);
      }
    }, createFile: _File.new);
  });
}

void main() {
  for (final language in [AppLanguage.ko, AppLanguage.en]) {
    group(language.name, () {
      setUp(() => AppLanguageController.instance.debugReset(language));

      _windowsTest('Windows offers B once after A finishes saving', (
        t,
        window,
      ) async {
        final a = window.printers.single;
        final first = a.receive('A');
        await _frames(t);
        expect(t.widget<PrintDialog>(find.byType(PrintDialog)).document, first);
        await t.tap(find.byKey(const Key('print-save')));
        await t.pump();
        expect(window.saves, hasLength(1));

        final b = await window.replace(t);
        final next = b.receive('B');
        expect(first.jobId, next.jobId);
        b.signal();
        await _frames(t);
        expect(a.held, [first]);
        expect(b.held, isEmpty);

        // No further B event should be needed after A's delayed native reply.
        window.saves.single.complete(true);
        await _frames(t);
        expect(a.finished, [(first, PrintOutcome.saved)]);
        expect(b.held, [next]);
        expect(b.finished, isEmpty);
        expect(find.text(l10n.savedAsPdf), findsNothing);
        expect(t.widget<PrintDialog>(find.byType(PrintDialog)).document, next);
        b.signal();
        await _frames(t);
        await t.tap(find.byKey(const Key('print-cancel')));
        await _frames(t);
        expect(find.text(l10n.printingCanceledPrintAgainFrom), findsOneWidget);
        expect(b.finished, [(next, PrintOutcome.cancelled)]);
        expect(b.held, [next]);
        expect(window.saves, hasLength(1));
        expect(find.byType(PrintDialog), findsNothing);
      });

      _windowsTest('Windows successful redial does not ask to reconnect', (
        t,
        window,
      ) async {
        await window.replace(t);
        await _frames(t);
        expect(
          find.text(l10n.printerConnectionWasLostReconnect2),
          findsNothing,
        );
      });

      _windowsTest('Windows keeps the revocation notice after a late result', (
        t,
        window,
      ) async {
        final a = window.printers.single;
        final first = a.receive('A');
        await _frames(t);
        a.receive('waiting');
        a.end(_revoked);
        await _frames(t);
        expect(find.text(printCodeMessage(_revoked)), findsOneWidget);

        // The original held document is finished locally, never offered again.
        final route = t.element(find.byType(PrintDialog));
        Navigator.of(route).pop(PrintOutcome.printed);
        await _frames(t);
        expect(a.finished, [(first, PrintOutcome.printed)]);
        expect(a.held, [first]);
        expect(window.printers, hasLength(1));
        expect(find.byType(PrintDialog), findsNothing);
        expect(find.text(l10n.printed), findsNothing);
        expect(find.text(printCodeMessage(_revoked)), findsOneWidget);
      });

      testWidgets('Android resumes before A replies and offers B once', (
        t,
      ) async {
        t.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
        final a = _Printer(), b = _Printer();
        final native = _Android();
        final notices = <String>[];
        final offers = AndroidPrintOffers(
          bridge: native,
          onNotice: notices.add,
          foregroundOnly: true,
        );
        addTearDown(offers.dispose);
        offers.watch(a);
        final first = a.receive('A');
        expect(native.offered, [first]);
        t.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
        try {
          await a.close();
          offers.watch(b);
          b.receive('B');
          b.signal();
        } finally {
          t.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
        }
        final next = b.pending.single;
        expect(first.jobId, next.jobId);
        await t.pump();
        expect(native.offered, [first]);
        native.answers.single.complete(true);
        await t.pump();
        expect(a.finished, [(first, PrintOutcome.printed)]);
        expect(b.finished, isEmpty);
        expect(native.offered, [first, next]);
        b.signal();
        native.answers.last.complete(false);
        await t.pump();
        b.signal();
        await t.pump();
        expect(b.finished, [(next, PrintOutcome.cancelled)]);
        expect(a.held, [first]);
        expect(b.held, [next]);
        expect(native.offered, [first, next]);
        expect(notices, isEmpty);
      });

      testWidgets('Android skips a revoked B while A is still open', (t) async {
        final a = _Printer(), b = _Printer();
        final native = _Android();
        final notices = <String>[];
        final offers = AndroidPrintOffers(
          bridge: native,
          onNotice: notices.add,
        );
        addTearDown(offers.dispose);
        offers.watch(a);
        final first = a.receive('A');
        await a.close();
        b.receive('B');
        offers.watch(b);
        b.end(_revoked);
        native.answers.single.completeError(
          const AndroidPrintFailure('print_unavailable'),
        );
        await t.pump();
        expect(a.finished, [(first, PrintOutcome.failed)]);
        expect(native.offered, [first]);
        expect(b.held, isEmpty);
        expect(b.finished, isEmpty);
        expect(notices, [printCodeMessage(_revoked)]);
      });

      testWidgets('Android drops a late failure on the revoked printer', (
        t,
      ) async {
        final a = _Printer();
        final native = _Android();
        final notices = <String>[];
        final offers = AndroidPrintOffers(
          bridge: native,
          onNotice: notices.add,
        );
        addTearDown(offers.dispose);
        offers.watch(a);
        final first = a.receive('A');
        a.end(_revoked);
        native.answers.single.completeError(
          const AndroidPrintFailure('print_unavailable'),
        );
        await t.pump();
        expect(a.finished, [(first, PrintOutcome.failed)]);
        expect(native.offered, [first]);
        expect(notices, [printCodeMessage(_revoked)]);
      });
    });
  }
}
