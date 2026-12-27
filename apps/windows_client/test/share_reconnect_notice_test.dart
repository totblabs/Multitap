// A window that connects again (다시 연결, a new quality, another screen mode)
// gets a new session. The folders shared before go on in it
// (folders-return-v1), as the USB devices do; where they cannot, the window
// says so once, and two notices of the same moment are shown together, not
// only the last. Folders whose disk is away for a while have a line, and one
// when it is back.
// RemoteView with memory sessions (as usb_reconnect_test) and the real folder
// channel over a memory socket; no file system, device or window operation.
import 'dart:async';
import 'dart:convert';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/drive_files.dart';
import 'package:multitap_client/data/drive_session.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/data/usb_redirection.dart';
import 'package:multitap_client/ui/remote_view.dart';

import 'drive_session_test.dart' as drives show DriveSocket, FakeFiles, ready;
import 'remote_session_test.dart'
    show SessionSocket, SessionMedia, info, packet;
import 'stream_display_entry_test.dart' show entryMachine;
import 'usb_redirection_test.dart' show FakeBackend;

const _id = '0b7d6f5c-3f9e-4f69-9d8c-2c1d6b8f0a1';
Uri _url(String id, [String channel = '']) =>
    Uri.parse('wss://fixture.invalid/api/v1/sessions/$id$channel');
const _ended = '다시 연결하면서 폴더 공유를 끝냈어요. 폴더·USB에서 다시 추가하세요.';
const _notReopened = '폴더를 다시 열지 못했어요. 폴더·USB에서 다시 시도하세요.';

/// The folder channel over a memory socket, with this PC's folders in memory.
class _Drive extends DriveSession {
  _Drive(String id, drives.FakeFiles files, this.socket)
    : super(
        url: _url(id, '/drive'),
        token: 'fixture',
        sessionId: id,
        files: files,
        server: 'https://fixture.invalid',
        desktopId: 'pve-149',
        dialer: (_, _) async => socket,
      );
  final drives.DriveSocket socket;
  @override
  Future<void> start() async {
    await super.start();
    socket.emit({...drives.ready, 'sessionId': sessionId});
  }

  /// What the desktop was offered last: the id and the name of each folder.
  List<(Object?, Object?)> get offered => [
    for (final share in socket.lastOf('drive.shares')['shares'] as List)
      ((share as Map)['id'], share['name']),
  ];

  /// The administrator takes the permission away while the stream goes on
  /// (an end that is not dialled again).
  void revoke() =>
      socket.emit({'type': 'drive.error', 'reason': 'drive_policy_changed'});

  /// The disk of [names] went out of reach, or is back.
  void away(List<String> names) {
    lastAway = names;
    awayCount++;
    notifyListeners();
  }

  void back(List<String> names) {
    lastBack = names;
    backCount++;
    notifyListeners();
  }
}

class _Usb extends UsbSession {
  _Usb(String id)
    : super(
        url: _url(id, '/usb'),
        token: 'fixture',
        sessionId: id,
        backend: FakeBackend(),
      );
  bool ended = false;
  @override
  bool get closed => ended;
  @override
  Future<void> start() async => notifyListeners();
  void revoke() {
    ended = true;
    error = 'usb_policy_changed';
    notifyListeners();
  }

  /// The line about the devices offered again after a reconnect.
  void announce(String text) {
    resumeNotice = text;
    resumeFailed = false;
    resumeNotices++;
    notifyListeners();
  }

  @override
  Future<void> close({String reason = 'usb_session_closed'}) async {
    ended = true;
    notifyListeners();
  }
}

class _Session {
  /// [folders]: this PC's folders; null where this connection may not share.
  /// [afterOther]: the server says that another account had the desktop last.
  _Session(
    int number, {
    this.folders,
    bool usb = false,
    this.afterOther = false,
  }) : id = '$_id$number',
      usb = usb ? _Usb('$_id$number') : null;
  final String id;
  final drives.FakeFiles? folders;
  final bool afterOther;
  final _Usb? usb;
  final socket = SessionSocket(), media = SessionMedia();
  _Drive get drive => session.drive! as _Drive;
  late final session = RemoteSession(
    connection: BrokerConnection(
      sessionId: id,
      webSocketUrl: _url(id),
      driveWebSocketUrl: folders == null ? null : _url(id, '/drive'),
      otherAccountLast: afterOther,
      usbWebSocketUrl: usb == null ? null : _url(id, '/usb'),
    ),
    token: 'fixture-only',
    media: media,
    dialer: (_, _) async => socket,
    driveFactory: folders == null
        ? null
        : (_, _) => _Drive(id, folders!, drives.DriveSocket()),
    usbFactory: usb == null ? null : (_, _) => usb!,
  );
  Future<void> picture(WidgetTester tester) async {
    socket.incoming.add(jsonEncode(info));
    await tester.pump();
    await tester.pump();
    socket.incoming.add(packet());
    for (var i = 0; i < 4; i++) {
      await tester.pump();
    }
    expect(session.frameReady, isTrue);
  }

  Future<void> share(WidgetTester tester, String path, String name) async {
    folders!.pick = DrivePick(path, name);
    String? failure = 'still adding';
    unawaited(drive.addFolder().then((code) => failure = code));
    for (var i = 0; i < 4; i++) {
      await tester.pump();
    }
    expect(failure, isNull);
  }

  /// The stream ends: with [message], or because the Host's part of it did.
  Future<void> end(WidgetTester tester, [Map<String, Object>? message]) async {
    socket.incoming.add(
      jsonEncode(
        message ??
            {
              'type': 'stream.unavailable',
              'sessionId': id,
              'reason': 'worker_failed',
            },
      ),
    );
    await tester.pump();
    await tester.pump();
    expect(session.closed, isTrue);
  }
}

void main() {
  setUp(() {
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(
      const MethodChannel('multitap/window'),
      (_) async => false,
    );
    messenger.setMockMethodCallHandler(
      const MethodChannel('multitap/window/events'),
      (_) async => null,
    );
  });
  tearDown(() {
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(
      const MethodChannel('multitap/window'),
      null,
    );
    messenger.setMockMethodCallHandler(
      const MethodChannel('multitap/window/events'),
      null,
    );
  });

  /// One window: [sessions] in the order they are connected, an exception
  /// where the server refuses.
  void window(
    String name,
    List<Object> Function() sessions,
    Future<void> Function(WidgetTester tester, List<_Session> views) body,
  ) => testWidgets(name, (tester) async {
    tester.view.devicePixelRatio = 1;
    tester.view.physicalSize = const Size(1366, 768);
    addTearDown(tester.view.resetPhysicalSize);
    addTearDown(tester.view.resetDevicePixelRatio);
    final all = sessions(), views = all.whereType<_Session>().toList();
    var next = 1;
    try {
      await tester.pumpWidget(
        MaterialApp(
          home: RemoteView(
            machine: entryMachine(1),
            load: () async => views.first.session,
            onReconnect: (_) async => switch (all[next++]) {
              _Session view => view.session,
              final Object refusal => throw refusal,
            },
            sessionGuideEnabled: false,
          ),
        ),
      );
      await tester.pump();
      await tester.pump();
      await views.first.picture(tester);
      await body(tester, views);
      expect(tester.takeException(), isNull);
      expect(next, all.length, reason: 'every session was asked for');
    } finally {
      // Unmounted, the view closes its session. The bounded steps of that run
      // on the test clock: waited for in runAsync, they would never end.
      await tester.pumpWidget(const SizedBox.shrink());
      for (final view in views) {
        unawaited(view.session.close());
      }
      for (var i = 0; i < 4; i++) {
        await tester.pump(const Duration(seconds: 3));
      }
      await tester.runAsync(() async {
        for (final view in views) {
          await view.media.events.close();
        }
      });
    }
  });

  Future<void> again(WidgetTester tester) async {
    await tester.tap(find.byKey(const Key('retry-remote-connection')));
    for (var i = 0; i < 6; i++) {
      await tester.pump();
    }
  }

  /// Said now, and not a second time.
  Future<void> once(WidgetTester tester, String text) async {
    expect(find.text(text), findsOneWidget);
    await tester.pump(const Duration(seconds: 7));
    await tester.pump();
    expect(find.text(text), findsNothing);
  }

  void silent() {
    expect(find.textContaining('폴더 공유를 끝냈어요'), findsNothing);
    expect(find.textContaining('폴더를 다시 열지 못했어요'), findsNothing);
  }

  List<Object> same([List<Object> between = const []]) {
    final folders = drives.FakeFiles();
    return [
      _Session(1, folders: folders),
      ...between,
      _Session(2, folders: folders),
    ];
  }

  window('folders shared before a reconnect are shared again, without a word', same, (
    tester,
    views,
  ) async {
    final [first, second] = views;
    await first.share(tester, r'C:\Work', 'Work');
    await first.share(tester, r'D:\Photos', 'Photos');
    final offered = first.drive.offered;
    expect(offered.map((share) => share.$2), ['Work', 'Photos']);
    await first.end(tester);
    expect(first.folders!.opened, isEmpty, reason: 'nothing stays open');
    await again(tester);
    expect(second.session.drive, isNull, reason: 'not before the picture');
    expect(second.folders!.opened, isEmpty);
    await second.picture(tester);
    expect(second.drive.offered, offered);
    expect(second.folders!.opened.keys, offered.map((share) => share.$1));
    silent();
    // Shared as it was: what is given back now is gone.
    unawaited(second.drive.remove(offered.first.$1! as String));
    await tester.pump();
    expect(second.drive.offered, [offered.last]);
  });

  window(
    'a folder given back before the reconnect is not shared again',
    same,
    (tester, views) async {
      final [first, second] = views;
      await first.share(tester, r'C:\Work', 'Work');
      await first.share(tester, r'D:\Photos', 'Photos');
      final photos = first.drive.offered.last;
      unawaited(first.drive.remove(first.drive.shares.first.id));
      await tester.pump();
      await first.end(tester);
      await again(tester);
      await second.picture(tester);
      expect(second.drive.offered, [photos]);
      expect(second.folders!.opened.keys, [photos.$1]);
      silent();
    },
  );

  window(
    'one that cannot be opened again is said once and stands in the panel; the other goes on',
    same,
    (tester, views) async {
      final [first, second] = views;
      await first.share(tester, r'E:\Stick', 'Stick');
      await first.share(tester, r'C:\Work', 'Work');
      final offered = first.drive.offered;
      first.folders!.failOpen[r'E:\Stick'] = 'drive_not_found';
      await first.end(tester);
      await again(tester);
      await second.picture(tester);
      await tester.pump();
      expect(second.drive.offered, [offered.last]);
      expect(second.drive.shares.map((share) => share.state), [
        DriveShareState.unavailable,
        DriveShareState.pending,
      ]);
      await once(tester, _notReopened);
      expect(find.textContaining('폴더 공유를 끝냈어요'), findsNothing);
      // The stick is back: 다시 시도 shares it under its old id.
      first.folders!.failOpen.clear();
      unawaited(second.drive.retry(offered.first.$1! as String));
      for (var i = 0; i < 4; i++) {
        await tester.pump();
      }
      expect(second.drive.offered, offered);
    },
  );

  window(
    'an attempt that the server refuses in between does not lose them',
    () => same([const BrokerException('desktop_busy', 409)]),
    (tester, views) async {
      final [first, second] = views;
      await first.share(tester, r'C:\Work', 'Work');
      final offered = first.drive.offered;
      await first.end(tester);
      await again(tester);
      await again(tester);
      await second.picture(tester);
      expect(second.drive.offered, offered);
      silent();
    },
  );

  window(
    'nor does a connection that ended before its first picture',
    () {
      final folders = drives.FakeFiles();
      return [for (var n = 1; n < 4; n++) _Session(n, folders: folders)];
    },
    (tester, views) async {
      final [first, second, third] = views;
      await first.share(tester, r'C:\Work', 'Work');
      final offered = first.drive.offered;
      await first.end(tester);
      await again(tester);
      await second.end(tester);
      expect(second.session.drive, isNull);
      await again(tester);
      await third.picture(tester);
      expect(third.drive.offered, offered);
      silent();
    },
  );

  window(
    'taken by the same account on another device: shared again when it is back here',
    same,
    (tester, views) async {
      final [first, second] = views;
      await first.share(tester, r'C:\Work', 'Work');
      final offered = first.drive.offered;
      await first.end(tester, {
        'type': 'session.ended',
        'reason': 'taken_over',
        'detail': 'same_account',
      });
      await again(tester);
      await second.picture(tester);
      expect(second.drive.offered, offered);
      silent();
    },
  );

  for (final detail in ['other_account', 'console_other_account', null]) {
    window(
      'taken by ${detail ?? 'somebody the server does not name'}: not shared again, and said once',
      same,
      (tester, views) async {
        final [first, second] = views;
        await first.share(tester, r'C:\Work', 'Work');
        await first.end(tester, {
          'type': 'session.ended',
          'reason': 'taken_over',
          'detail': ?detail,
        });
        await again(tester);
        await second.picture(tester);
        expect(second.drive.offered, isEmpty);
        expect(second.folders!.opened, isEmpty);
        await once(tester, _ended);
      },
    );
  }

  // This window lost its network, somebody else worked there and left, or the
  // person took the desktop back from them: it saw nothing of it itself.
  window(
    'another account was there while this window was away: not shared again, and said once',
    () {
      final folders = drives.FakeFiles();
      return [
        _Session(1, folders: folders),
        const BrokerException('desktop_busy', 409),
        _Session(2, folders: folders, afterOther: true),
      ];
    },
    (tester, views) async {
      final [first, second] = views;
      await first.share(tester, r'C:\Work', 'Work');
      await first.end(tester);
      await again(tester);
      await again(tester);
      await second.picture(tester);
      expect(second.drive.offered, isEmpty);
      expect(second.folders!.opened, isEmpty);
      await once(tester, _ended);
    },
  );

  window(
    'a next connection that may not share folders: said once that their sharing ended',
    () => [
      _Session(1, folders: drives.FakeFiles()),
      _Session(2),
    ],
    (tester, views) async {
      final [first, second] = views;
      await first.share(tester, r'C:\Work', 'Work');
      await first.share(tester, r'D:\Photos', 'Photos');
      await first.end(tester);
      await again(tester);
      expect(find.text(_ended), findsNothing, reason: 'not before the picture');
      await second.picture(tester);
      expect(second.session.drive, isNull);
      await once(tester, _ended);
    },
  );

  window(
    'after a reconnect the folders line is not replaced by the USB line: both are shown',
    () => [
      _Session(1, folders: drives.FakeFiles(), usb: true),
      _Session(2, usb: true),
    ],
    (tester, views) async {
      final [first, second] = views;
      await first.share(tester, r'C:\Work', 'Work');
      await first.end(tester);
      await again(tester);
      await second.picture(tester);
      expect(find.text(_ended), findsOneWidget);
      second.usb!.announce('USB 장치를 다시 연결했어요');
      await tester.pump();
      await tester.pump();
      expect(find.text('$_ended\nUSB 장치를 다시 연결했어요'), findsOneWidget);
    },
  );

  window(
    'sharing the administrator ended stays ended, and that is not said a second time',
    same,
    (tester, views) async {
      const revoked = '관리자가 공유 폴더 권한을 해제했어요.';
      final [first, second] = views;
      await first.share(tester, r'C:\Work', 'Work');
      first.drive.revoke();
      // The message, the end of the frame it is heard in, the line.
      for (var i = 0; i < 4; i++) {
        await tester.pump();
      }
      await once(tester, revoked);
      await first.end(tester);
      await again(tester);
      await second.picture(tester);
      expect(second.drive.offered, isEmpty);
      expect(second.folders!.opened, isEmpty);
      expect(find.text(revoked), findsNothing);
      silent();
    },
  );

  window('no folder was shared: nothing is said', same, (tester, views) async {
    final [first, second] = views;
    await first.end(tester);
    await again(tester);
    await second.picture(tester);
    expect(second.drive.offered, isEmpty);
    silent();
  });

  window(
    'a disk that is away for a while is said once, and that it is back in its place',
    () => [_Session(1, folders: drives.FakeFiles())],
    (tester, views) async {
      final drive = views.single.drive;
      const away = '‘사진’ 폴더를 지금 열 수 없어요.\n다시 연결되면 이어서 공유해요.';
      drive.away(['사진']);
      await tester.pump();
      await tester.pump();
      expect(find.text(away), findsOneWidget);
      expect(find.byIcon(Icons.folder_off_rounded), findsOneWidget);
      drive.back(['사진']);
      await tester.pump();
      await tester.pump();
      expect(find.text('‘사진’ 폴더가 다시 연결됐어요'), findsOneWidget);
      expect(find.textContaining('지금 열 수 없어요'), findsNothing);
      await tester.pump(const Duration(seconds: 7));
      await tester.pump();
      expect(find.text('‘사진’ 폴더가 다시 연결됐어요'), findsNothing);
      // Several at once: how many, and beside another line of the moment.
      drive.away(['사진', '문서']);
      await tester.pump();
      await tester.pump();
      expect(
        find.text('공유 폴더 2개를 지금 열 수 없어요.\n다시 연결되면 이어서 공유해요.'),
        findsOneWidget,
      );
      await tester.pump(const Duration(seconds: 7));
      await tester.pump();
      drive.back(['사진', '문서']);
      await tester.pump();
      await tester.pump();
      expect(find.text('공유 폴더 2개가 다시 연결됐어요'), findsOneWidget);
      await tester.pump(const Duration(seconds: 7));
    },
  );

  window(
    'shared folders and USB ending at the same moment are both said, one line each',
    () => [_Session(1, folders: drives.FakeFiles(), usb: true)],
    (tester, views) async {
      final [first] = views;
      await first.share(tester, r'C:\Work', 'Work');
      first.usb!.revoke();
      first.drive.revoke();
      await tester.pump();
      await tester.pump();
      // In the order they ended, one line each.
      expect(
        find.text('관리자가 USB 권한을 해제했어요.\n관리자가 공유 폴더 권한을 해제했어요.'),
        findsOneWidget,
      );
      expect(find.byIcon(Icons.info_outline_rounded), findsOneWidget);
    },
  );
}
