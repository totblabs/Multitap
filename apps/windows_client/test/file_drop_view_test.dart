// file-drop-v1 in the real session view: which places of the window take files, and where on the desktop they land. Media, socket and the
// clipboard are fakes; Windows' own drag is not part of it.
import 'dart:async';
import 'dart:convert';

import 'package:flutter/gestures.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/clipboard_policy.dart';
import 'package:multitap_client/data/clipboard_progress.dart';
import 'package:multitap_client/data/clipboard_session.dart';
import 'package:multitap_client/data/file_drop.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/l10n/l10n.dart';
import 'package:multitap_client/models/session_display_mode.dart';
import 'package:multitap_client/ui/remote_view.dart';

import 'display_remote_test.dart' show machine;
import 'remote_pointer_input_test.dart' as pointer;
import 'remote_session_test.dart' show SessionSocket;
import 'stream_display_entry_test.dart' show entryMachine;
import 'track_stream_test.dart' as track_fixture;

class _Drags implements FileDropSource, FileDragSource {
  final told = <String>[];
  @override
  void arm() => told.add('arm');
  @override
  void disarm() => told.add('disarm');
  @override
  Future<String> drag(String owner, String offerId) async => 'started';
  FileDropView? view;
  @override
  void attach(FileDropView view) => this.view = view;
  @override
  void detach(FileDropView view) {
    if (identical(this.view, view)) this.view = null;
  }
}

class _Clipboard extends ClipboardSession {
  _Clipboard()
    : super(
        url: Uri.parse('wss://fixture.invalid/clipboard'),
        token: 'fixture-only-token',
        sessionId: 'file-drop',
        policy: const ClipboardPolicy.all(),
      ) {
    ready = true;
  }
  bool takes = true, allowed = true, running = false, gives = false;
  int asked = 0;
  @override
  bool get givesDrags => ready && gives;
  @override
  ClipboardGrab grabFiles() {
    asked++;
    return super.grabFiles();
  }

  /// A Ctrl+V in the desktop that waits for the copy.
  Completer<bool>? paste;
  final drops = <(int, double, double, String?)>[];
  @override
  bool get takesDrops => ready && takes;
  @override
  bool get filesToRemote => allowed;
  @override
  bool get transferring => running;
  @override
  bool get userWaiting => running;
  @override
  bool get automatic => true;
  @override
  bool get canSend => true;
  @override
  bool get holdingPaste => paste != null;
  @override
  Future<bool> preparePaste() async {
    final held = paste = Completer<bool>();
    notifyListeners();
    try {
      return await held.future;
    } finally {
      paste = null;
      notifyListeners();
    }
  }
  @override
  ClipboardProgress? get progress => running
      ? const ClipboardProgress(sending: true, format: 'tree', fileCount: 303, fileIndex: 19, transferred: 60, total: 64)
      : null;
  void copy(bool runs) {
    running = runs;
    notifyListeners();
  }
  @override
  Future<void> dropFiles(int token, {required double x, required double y, String? track, String? from, void Function(bool taken)? ended}) async {
    drops.add((token, x, y, track));
    this.from.add(from);
  }

  final from = <String?>[];
  @override
  Future<void> close({String reason = 'clipboard_transport_closed'}) async {}
}

void main() {
  setUp(() {
    final messenger = TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(const MethodChannel('multitap/window'), (_) async => false);
    messenger.setMockMethodCallHandler(const MethodChannel('multitap/window/events'), (_) async => null);
  });

  testWidgets('files land where they are let go on the picture, on a scaled screen too', (t) async {
    final fixture = pointer.PointerFixture(), drags = _Drags(), clipboard = _Clipboard();
    fixture.session.clipboard = clipboard;
    await fixture.mount(t, claim: false, ratio: 1.5, fileDrop: drags);
    final view = drags.view!, name = machine(1).name;
    // Physical pixels, as Windows says them.
    Offset at(double x, double y) => fixture.point(t, x, y) * 1.5;
    var answer = view.filesOver(at(.5, .5));
    expect((answer.allowed, answer.text, answer.name), (true, l10n.dropCopyTo, name));
    view.filesDropped(at(.25, .75), 7, from: '디자인');
    expect(clipboard.drops, hasLength(1));
    expect(clipboard.from, ['디자인']);
    final (token, x, y, track) = clipboard.drops.single;
    expect((token, track), (7, null));
    expect(x, closeTo(.25, .002));
    expect(y, closeTo(.75, .002));
    // Outside the picture there is no desktop.
    expect(view.filesOver(const Offset(-5, 20)).allowed, isFalse);
    expect(view.filesOver(const Offset(99999, 20)).allowed, isFalse);

    // Not permitted, and a Host that does not know drops: the reason stands beside the pointer.
    clipboard.allowed = false;
    answer = view.filesOver(at(.5, .5));
    expect((answer.allowed, answer.text), (false, l10n.dropNotAllowed));
    clipboard
      ..allowed = true
      ..takes = false;
    answer = view.filesOver(at(.5, .5));
    expect((answer.allowed, answer.text), (false, l10n.dropNeedsNewerHost));
    clipboard
      ..takes = true
      ..ready = false;
    answer = view.filesOver(at(.5, .5));
    expect((answer.allowed, answer.text), (false, ''));
    clipboard.ready = true;

    // A dialog over the picture takes nothing, and files let go there go nowhere and are told.
    final context = t.element(find.byType(RemoteView));
    showDialog<void>(context: context, builder: (_) => const AlertDialog(title: Text('dialog')));
    await t.pump();
    await t.pump(const Duration(milliseconds: 300));
    expect(view.filesOver(at(.5, .5)).allowed, isFalse);
    view.filesDropped(at(.5, .5), 8);
    expect(clipboard.drops, hasLength(1));
    Navigator.of(context).pop();
    await t.pump();
    await t.pump(const Duration(milliseconds: 300));
    expect(find.text(l10n.couldntDropFiles), findsOneWidget);
    expect(view.filesOver(at(.5, .5)).allowed, isTrue);

    // A Ctrl+V held for the copy covers the picture: the reason stands beside the pointer.
    clipboard.copy(true);
    await fixture.mouse.down(fixture.point(t, .5, .5));
    await t.pump();
    await fixture.mouse.up();
    await t.pump();
    for (final vk in [0x11, 0x56]) {
      fixture.media.events.add({'type': 'input', 'event': 'key', 'vk': vk, 'down': true});
    }
    await t.pump();
    expect(fixture.session.preparingClipboardPaste, isTrue);
    await t.pump(const Duration(seconds: 1));
    answer = view.filesOver(at(.5, .5));
    expect((answer.allowed, answer.text), (false, l10n.dropAfterCopy));
    view.filesDropped(at(.5, .5), 9);
    expect(clipboard.drops, hasLength(1));
    // Once the paste is sent its files are on their way, and more can be dropped meanwhile.
    clipboard.paste!.complete(true);
    await t.pump();
    await t.pump(const Duration(seconds: 1));
    expect(fixture.session.preparingClipboardPaste, isFalse);
    expect(view.filesOver(at(.5, .5)).allowed, isTrue);
    view.filesDropped(at(.5, .5), 10);
    expect(clipboard.drops, hasLength(2));
    clipboard.copy(false);
    await t.pump();
    await t.pump(const Duration(seconds: 1));
    expect(view.filesOver(at(.5, .5)).allowed, isTrue);

    await fixture.close(t);
    expect(drags.view, isNull);
  });

  testWidgets('only a left press in the picture is watched for files that leave the window', (t) async {
    final fixture = pointer.PointerFixture(), drags = _Drags(), clipboard = _Clipboard();
    fixture.session.clipboard = clipboard;
    await fixture.mount(t, fileDrop: drags);
    final view = drags.view! as FileDragView, mouse = fixture.mouse;
    // A desktop that does not give files: nothing is looked at.
    await mouse.down(fixture.point(t, .5, .5));
    await t.pump();
    await mouse.up();
    await t.pump();
    expect(drags.told, isEmpty);

    clipboard.gives = true;
    await mouse.down(fixture.point(t, .5, .5));
    await t.pump();
    expect(drags.told, ['arm']);
    view.pointerOutside(true);
    await t.pump();
    expect(clipboard.asked, 1);
    await mouse.moveTo(fixture.point(t, .9, .5));
    await t.pump();
    expect(drags.told, ['arm']);
    await mouse.up();
    await t.pump();
    expect(drags.told, ['arm', 'disarm']);
    // Not held: the pointer is where it likes.
    view.pointerOutside(true);
    await t.pump();
    expect(clipboard.asked, 1);

    // The right button drags nothing out.
    final right = TestPointer(90, PointerDeviceKind.mouse, 90, kSecondaryMouseButton), at = fixture.point(t, .5, .5);
    await t.sendEventToBinding(right.addPointer(location: at));
    await t.sendEventToBinding(right.down(at));
    await t.pump();
    await t.sendEventToBinding(right.up());
    await t.pump();
    await t.sendEventToBinding(right.removePointer(location: at));
    expect(drags.told, ['arm', 'disarm']);

    // A view that goes with the button held lets go of the press.
    await mouse.down(fixture.point(t, .5, .5));
    await t.pump();
    expect(drags.told, ['arm', 'disarm', 'arm']);
    await fixture.close(t);
    expect(drags.told, ['arm', 'disarm', 'arm', 'disarm']);
  });

  testWidgets('with two monitors the drop names the one it was let go on', (t) async {
    t.view.devicePixelRatio = 1;
    t.view.physicalSize = const Size(1920, 720);
    addTearDown(t.view.resetDevicePixelRatio);
    addTearDown(t.view.resetPhysicalSize);
    final messenger = TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    Map<String, Object?> monitor(String id, int x, int width, int height, bool primary) =>
        {'id': id, 'x': x, 'y': 0, 'width': width, 'height': height, 'primary': primary, 'dpi': 96};
    messenger.setMockMethodCallHandler(const MethodChannel('multitap/window'), (call) async {
      if (call.method == 'monitorLayout') {
        return {
          'x': 0,
          'y': 0,
          'width': 1920,
          'height': 720,
          'monitors': [monitor('0', 0, 640, 360, true), monitor('1', 640, 1280, 720, false)],
        };
      }
      return call.method == 'allMonitors' || call.method == 'fullscreen';
    });
    final socket = SessionSocket(), media = track_fixture.TrackMedia(), drags = _Drags(), clipboard = _Clipboard();
    final session = RemoteSession(
      connection: track_fixture.connection(),
      token: 'fixture-only-token',
      media: media,
      dialer: (_, _) async => socket,
    )..clipboard = clipboard;
    await t.pumpWidget(
      MaterialApp(
        home: RemoteView(
          machine: entryMachine(2),
          initialDisplayMode: SessionDisplayMode.allMonitors,
          load: () async => session,
          onConnectTracks: (_, _) async => session,
          fileDrop: drags,
        ),
      ),
    );
    for (var i = 0; i < 6; i++) {
      await t.pump();
    }
    socket.incoming.add(jsonEncode(track_fixture.info()));
    await t.pump();
    await t.pump();
    socket.incoming.add(track_fixture.packet(0));
    socket.incoming.add(track_fixture.packet(1));
    media.currentStats = track_fixture.trackStats();
    await t.pump(const Duration(seconds: 1));
    await t.pump();
    await t.pump();
    expect(session.frameReady, isTrue, reason: session.error);
    final view = drags.view!;
    expect(view.filesOver(const Offset(160, 270)).allowed, isTrue);
    view.filesDropped(const Offset(160, 270), 1);
    view.filesDropped(const Offset(1280, 180), 2);
    expect(clipboard.drops, [
      (1, 160 / 639, 270 / 359, '0'),
      (2, 640 / 1279, 180 / 719, '1'),
    ]);
    // Below the smaller monitor there is no picture.
    expect(view.filesOver(const Offset(160, 500)).allowed, isFalse);
    await t.pumpWidget(const SizedBox());
    await session.close();
    await t.pump(const Duration(seconds: 3));
  });
}
