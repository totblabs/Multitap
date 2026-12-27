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
import 'package:multitap_client/data/session_windows.dart';
import 'package:multitap_client/l10n/l10n.dart';
import 'package:multitap_client/models/session_display_mode.dart';
import 'package:multitap_client/ui/app_dialog.dart' show AppConfirmDialog;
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
  @override
  File get absolute => throw const FileSystemException('no fixture');
}

class _Printer extends PrintSession {
  _Printer() : super(url: _url, sessionId: _id, token: 'fixture-only');

  final held = <PrintDocument>[];
  final finished = <(PrintDocument, PrintOutcome)>[];
  bool arriving = false;

  @override
  bool get receiving => arriving;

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

/// Minimized: no frame comes until the window is back.
void _minimize(WidgetTester t) {
  t.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
  t.binding.handleAppLifecycleStateChanged(AppLifecycleState.hidden);
}

void _restore(WidgetTester t) {
  t.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
  t.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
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

  /// The printers of this PC, the print that runs (what Windows answers), and
  /// what is asked about it.
  List<Object?> local = const [];
  final print = Completer<Map<String, Object?>>(), spooled = Completer<String>();
  final asked = <String>[];
  SessionWindowActions? actions;
  int closes = 0;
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
      if (call.method == 'printers') return local;
      if (call.method == 'pages') return null;
      if (local.isNotEmpty) {
        asked.add(call.method);
        if (call.method == 'print') return print.future;
        if (call.method == 'cancel') {
          print.complete({'ok': false, 'code': 'print_cancelled', 'pages': 0});
          return null;
        }
        if (call.method == 'spooled') return spooled.future;
        return null;
      }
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
          windowActions: actions,
          initialDisplayMode: actions == null
              ? SessionDisplayMode.fullscreen
              : SessionDisplayMode.windowed,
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
  Future<void> Function(WidgetTester, _Windows) run, {
  bool windowed = false,
}) {
  testWidgets(name, (t) async {
    await IOOverrides.runZoned(() async {
      final window = _Windows();
      if (windowed) {
        window.actions = SessionWindowActions(
          closeWindow: () async => window.closes++,
        );
      }
      await window.show(t);
      try {
        await run(t, window);
      } finally {
        if (t.binding.lifecycleState != AppLifecycleState.resumed) _restore(t);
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

      _windowsTest(
        'Windows holds and flashes a document that arrives minimized, and offers it once back',
        (t, window) async {
          final calls = <String>[];
          TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
              .setMockMethodCallHandler(const MethodChannel('multitap/window'), (
                call,
              ) async {
                calls.add(call.method);
                return false;
              });
          _minimize(t);
          await t.pump();
          final a = window.printers.single;
          final first = a.receive('A');
          await t.pump();
          await t.pump(const Duration(seconds: 1));
          expect(a.held, [first]);
          expect(calls.where((method) => method == 'flash'), hasLength(1));
          expect(find.byType(PrintDialog), findsNothing);
          // The channel falls and comes back meanwhile: the document stays.
          final b = await window.replace(t);
          expect(a.lostDocuments, 0);
          expect(b.held, isEmpty);
          // Back on screen: offered once, then finished on its own channel.
          _restore(t);
          await _frames(t);
          expect(t.widget<PrintDialog>(find.byType(PrintDialog)).document, first);
          expect(a.held, [first]);
          await t.tap(find.byKey(const Key('print-cancel')));
          await _frames(t);
          expect(a.finished, [(first, PrintOutcome.cancelled)]);
          expect(b.finished, isEmpty);
          expect(find.byType(PrintDialog), findsNothing);
          expect(calls.where((method) => method == 'flash'), hasLength(1));
        },
      );

      _windowsTest(
        'Windows deletes a held document unseen when printing is turned off before the window is back',
        (t, window) async {
          _minimize(t);
          await t.pump();
          final a = window.printers.single;
          final first = a.receive('A');
          await t.pump();
          expect(a.held, [first]);
          a.end(_revoked);
          await t.pump();
          _restore(t);
          await _frames(t);
          expect(find.byType(PrintDialog), findsNothing);
          expect(a.finished, [(first, PrintOutcome.cancelled)]);
          expect(find.text(printCodeMessage(_revoked)), findsOneWidget);
          expect(window.printers, hasLength(1));
        },
      );

      _windowsTest(
        'Windows deletes a held document unseen when the stream ends before the window is back',
        (t, window) async {
          _minimize(t);
          await t.pump();
          final a = window.printers.single;
          final first = a.receive('A');
          await t.pump();
          await window.session.close();
          await t.pump();
          _restore(t);
          await _frames(t);
          expect(find.byType(PrintDialog), findsNothing);
          expect(a.finished, [(first, PrintOutcome.cancelled)]);
        },
      );

      _windowsTest(
        'Windows deletes a held document unseen when access ends while minimized',
        (t, window) async {
          _minimize(t);
          await t.pump();
          final a = window.printers.single;
          final first = a.receive('A');
          await t.pump();
          expect(a.held, [first]);
          // Retired without a frame: nothing would come to do it later.
          await window.actions!.retire();
          await t.pump();
          expect(a.finished, [(first, PrintOutcome.cancelled)]);
          expect(window.closes, 1);
          // A frame afterwards does not settle it a second time.
          _restore(t);
          await _frames(t);
          expect(a.finished, hasLength(1));
          expect(find.byType(PrintDialog), findsNothing);
        },
        windowed: true,
      );

      _windowsTest(
        'Windows says before a window closes that a document on its way goes with it',
        (t, window) async {
          final a = window.printers.single;
          Future<void> asked(Matcher said) async {
            unawaited(window.actions!.requestClose());
            await _frames(t);
            expect(find.text(l10n.disconnect2), findsOneWidget);
            expect(find.textContaining(l10n.text14(1)), said);
            await t.tap(find.text(l10n.cancel));
            await _frames(t);
            expect(window.closes, 0);
          }

          await asked(findsNothing);
          a.arriving = true;
          await asked(findsOneWidget);
          a.arriving = false;
          await asked(findsNothing);
        },
        windowed: true,
      );

      _windowsTest('Windows deletes the document of a dialog that goes with its view', (
        t,
        window,
      ) async {
        final a = window.printers.single;
        final first = a.receive('A');
        await _frames(t);
        expect(t.widget<PrintDialog>(find.byType(PrintDialog)).document, first);
        await t.pumpWidget(const SizedBox.shrink());
        await t.pump();
        expect(a.finished, [(first, PrintOutcome.cancelled)]);
      });

      _windowsTest(
        'Windows deletes a held document unseen when its ended window is closed while minimized',
        (t, window) async {
          _minimize(t);
          await t.pump();
          final a = window.printers.single;
          final first = a.receive('A');
          await t.pump();
          await window.session.close();
          await t.pump();
          expect(a.finished, isEmpty);
          // Nothing live: closed without asking, and without a frame.
          await window.actions!.requestClose();
          await t.pump();
          expect(a.finished, [(first, PrintOutcome.cancelled)]);
          expect(window.closes, 1);
        },
        windowed: true,
      );

      _windowsTest(
        'Windows stops the print that runs when the person closes its window',
        (t, window) async {
          window.local = [
            {'name': 'Office', 'default': true},
          ];
          final a = window.printers.single;
          final first = a.receive('A');
          await _frames(t);
          await t.tap(find.byKey(const Key('print-confirm')));
          await _frames(t);
          unawaited(window.actions!.requestClose());
          await _frames(t);
          expect(window.asked, isNot(contains('cancel')));
          await t.tap(
            find.descendant(
              of: find.byType(AppConfirmDialog),
              matching: find.text(l10n.disconnect),
            ),
          );
          await _frames(t);
          expect(window.asked.where((method) => method == 'cancel'), hasLength(1));
          expect(a.finished, [(first, PrintOutcome.cancelled)]);
          expect(window.closes, 1);
        },
        windowed: true,
      );

      _windowsTest(
        'Windows lets the print that runs go on when the app closes its window',
        (t, window) async {
          window.local = [
            {'name': 'Office', 'default': true},
          ];
          final a = window.printers.single;
          final first = a.receive('A');
          await _frames(t);
          await t.tap(find.byKey(const Key('print-confirm')));
          await _frames(t);
          await window.actions!.retire();
          await _frames(t);
          expect(window.asked, isNot(contains('cancel')));
          expect(a.finished, [(first, PrintOutcome.cancelled)]);
          expect(window.closes, 1);
          window.print.complete({'ok': true, 'code': '', 'pages': 1});
          await _frames(t);
        },
        windowed: true,
      );

      for (final code in ['', 'print_failed', 'print_cancelled']) {
        _windowsTest(
          'Windows closes the dialog with the last page; the spooler then says "$code"',
          (t, window) async {
            window.local = [
              {'name': 'Office', 'default': true},
            ];
            final a = window.printers.single;
            final first = a.receive('A');
            await _frames(t);
            await t.tap(find.byKey(const Key('print-confirm')));
            window.print.complete({
              'ok': true,
              'code': 'print_in_progress',
              'pages': 1,
              'job': 7,
            });
            await _frames(t);
            expect(find.byType(PrintDialog), findsNothing);
            expect(a.finished, [(first, PrintOutcome.printed)]);
            expect(find.text(l10n.printed), findsOneWidget);
            expect(window.asked.last, 'spooled');
            window.spooled.complete(code);
            await _frames(t);
            expect(
              find.text(l10n.printerCouldntPrintDocument),
              code == 'print_failed' ? findsOneWidget : findsNothing,
            );
            expect(
              find.text(l10n.printingCanceledPrintAgainFrom),
              code == 'print_cancelled' ? findsOneWidget : findsNothing,
            );
          },
        );
      }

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
