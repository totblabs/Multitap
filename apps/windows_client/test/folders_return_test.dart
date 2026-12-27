// folders-return-v1 without a view (share_reconnect_notice_test.dart has the
// PC's window, android_session_view_test.dart the phone's): which folders a
// new session takes over from the last one of its window
// (DriveSession.goOnFrom), what the window keeps between them (FolderCarry),
// what a session knows of who took the desktop, and when the channels beside
// the picture open. The real sessions and folder channels over memory
// sockets; no file system, device or network.
import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/drive_files.dart';
import 'package:multitap_client/data/drive_session.dart';
import 'package:multitap_client/data/folder_carry.dart';
import 'package:multitap_client/data/product_log.dart';
import 'package:multitap_client/data/remote_session.dart';

import 'drive_session_test.dart' show DriveSocket, FakeFiles, flush, ready;
import 'remote_session_test.dart' show SessionSocket, packet, until;
import 'session_recovery_test.dart' show RecoveryMedia, connected, session;
import 'viewport_session_test.dart' show ResizeMedia, startInfo;

const _origin = 'https://fixture.invalid', _vm = 'pve-149';
String _id(int number) => '0b7d6f5c-3f9e-4f69-9d8c-2c1d6b8f0a1$number';

class _Channel {
  _Channel(
    int number, {
    required FakeFiles files,
    String? server = _origin,
    String? desktop = _vm,
    Object? refusal,
  }) : id = _id(number) {
    drive = DriveSession(
      url: Uri.parse('wss://fixture.invalid/api/v1/sessions/$id/drive'),
      token: 'not-persisted',
      sessionId: id,
      files: files,
      server: server,
      desktopId: desktop,
      log: ProductLog(),
      dialer: (_, _) async => refusal == null ? socket : throw refusal,
    );
  }
  final String id;
  final socket = DriveSocket();
  late final DriveSession drive;

  Future<void> open() async {
    await drive.start();
    socket.emit({...ready, 'sessionId': id});
    await flush();
  }

  List<Object?> get offered => socket.lastOf('drive.shares')['shares'] as List;
}

/// A session of a window as FolderCarry sees it.
class _Stream extends Fake implements RemoteSession {
  _Stream([this.drive, bool afterOther = false])
    : connection = BrokerConnection(
        sessionId: _id(1),
        webSocketUrl: Uri.parse('wss://fixture.invalid/api/v1/sessions/x'),
        otherAccountLast: afterOther,
      );
  @override
  final BrokerConnection connection;
  @override
  DriveSession? drive, driveBefore;
  @override
  bool takenByOther = false,
      closed = false,
      channelsOpened = false,
      foldersGoOn = false;
}

void main() {
  late FakeFiles files;
  setUp(() => files = FakeFiles());

  Future<void> share(DriveSession drive, String path, String name) async {
    files.pick = DrivePick(path, name);
    expect(await drive.addFolder(), isNull);
  }

  Future<_Channel> sharing(List<(String, String)> folders) async {
    final channel = _Channel(1, files: files);
    await channel.open();
    for (final (path, name) in folders) {
      await share(channel.drive, path, name);
    }
    return channel;
  }

  const two = [(r'C:\Work', 'Work'), (r'D:\Photos', 'Photos')];

  test('the next session offers the same folders under the same ids, '
      'read-only where they were', () async {
    final first = await sharing(two);
    await first.drive.setReadOnly(first.drive.shares.last.id, true);
    final offered = first.offered;
    expect(offered, hasLength(2));
    await first.drive.close();
    await flush();
    expect(files.opened, isEmpty);
    final next = _Channel(2, files: files);
    addTearDown(next.drive.close);
    expect(next.drive.goOnFrom(first.drive), isTrue);
    expect(files.opened, isEmpty, reason: 'not before the desktop is there');
    await next.open();
    expect(next.offered, offered);
    expect(files.opened.values, [
      (path: r'C:\Work', readOnly: false),
      (path: r'D:\Photos', readOnly: true),
    ]);
    expect(next.drive.lostOnReturn, 0);
  });

  for (final (reason, comes) in [
    ('drive_session_closed', true), // the window's own end
    ('session_ended', true), // the server ended the stream
    ('server_stopping', true),
    ('drive_transport_closed', true),
    ('drive_stream_away', true),
    ('drive_policy_changed', false),
    ('drive_unavailable', false),
    ('authorization_revoked', false),
    ('signin_phase_changed', false),
    ('drive_invalid_message', false),
  ]) {
    test('sharing that ended with $reason ${comes ? 'goes on' : 'stays ended'}', () async {
      final first = await sharing(two);
      await first.drive.close(reason: reason);
      final next = _Channel(2, files: files);
      addTearDown(next.drive.close);
      expect(first.drive.endedWithStream, comes);
      expect(next.drive.goOnFrom(first.drive), comes);
      await next.open();
      expect(next.offered, hasLength(comes ? 2 : 0));
      expect(files.opened, hasLength(comes ? 2 : 0));
    });
  }

  test('only into another session of the same desktop on the same server, '
      'and only before it starts', () async {
    final first = await sharing(two);
    expect(
      _Channel(2, files: files).drive.goOnFrom(first.drive),
      isFalse,
      reason: 'it still shares them itself',
    );
    await first.drive.close();
    for (final other in [
      _Channel(2, files: files, desktop: 'pve-247'),
      _Channel(2, files: files, server: 'https://other.invalid'),
      _Channel(2, files: files, server: null, desktop: null),
      _Channel(1, files: files),
    ]) {
      expect(other.drive.goOnFrom(first.drive), isFalse);
      await other.open();
      expect(other.offered, isEmpty);
      await other.drive.close();
    }
    final late = _Channel(2, files: files);
    addTearDown(late.drive.close);
    await late.open();
    expect(late.drive.goOnFrom(first.drive), isFalse);
    expect(late.offered, isEmpty);
    expect(files.opened, isEmpty);
  });

  test('a folder given back after the end does not come along', () async {
    final first = await sharing(two);
    final offered = first.offered;
    await first.drive.close();
    await first.drive.remove(first.drive.sharesAtEnd.first.id);
    final next = _Channel(2, files: files);
    addTearDown(next.drive.close);
    expect(next.drive.goOnFrom(first.drive), isTrue);
    await next.open();
    expect(next.offered, [offered.last]);
    await next.drive.remove(next.drive.shares.single.id);
    await next.drive.close();
    expect(_Channel(3, files: files).drive.goOnFrom(next.drive), isFalse);
  });

  for (final gap in ['before the desktop answered', 'while they opened']) {
    test('a session that ended $gap passes them on whole', () async {
      final first = await sharing(two);
      final offered = first.offered;
      await first.drive.close();
      final middle = _Channel(2, files: files);
      expect(middle.drive.goOnFrom(first.drive), isTrue);
      final gate = files.openGate = Completer<void>();
      if (gap == 'while they opened') {
        await middle.open();
        expect(
          middle.socket.sent.where((sent) => sent['type'] == 'drive.shares'),
          isEmpty,
        );
      } else {
        await middle.drive.start();
      }
      await middle.drive.close(reason: 'session_ended');
      files.openGate = null;
      final last = _Channel(3, files: files);
      addTearDown(last.drive.close);
      expect(last.drive.goOnFrom(middle.drive), isTrue);
      await last.open();
      gate.complete();
      await flush();
      expect(last.offered, offered);
      expect(files.opened.keys, offered.map((share) => (share! as Map)['id']));
      expect(middle.drive.lostOnReturn, 0);
      expect(last.drive.lostOnReturn, 0);
    });
  }

  test('folders that cannot be opened again are counted once and stay in the '
      'list, also when the channel is dialled a second time', () async {
    final first = await sharing(two);
    final offered = first.offered;
    await first.drive.close();
    files.failOpen[r'C:\Work'] = 'drive_not_found';
    final middle = _Channel(2, files: files);
    expect(middle.drive.goOnFrom(first.drive), isTrue);
    await middle.drive.start();
    await middle.socket.incoming.close(); // lost before the desktop answered
    await flush();
    expect(middle.drive.error, 'drive_transport_closed');
    expect(middle.drive.lostOnReturn, 0);
    final again = _Channel(2, files: files)..drive.inherit(middle.drive);
    var told = 0;
    again.drive.addListener(() => told += again.drive.lostOnReturn);
    await again.open();
    expect(again.offered, [offered.last]);
    expect(again.drive.lostOnReturn, 1);
    expect(told, 1);
    expect(again.drive.shares.first.state, DriveShareState.unavailable);
    // The same channel lost again: what is not there was said already.
    await again.socket.incoming.close();
    await flush();
    final third = _Channel(2, files: files)..drive.inherit(again.drive);
    addTearDown(third.drive.close);
    await third.open();
    expect(third.offered, [offered.last]);
    expect(third.drive.lostOnReturn, 0);
  });

  test('another USB stick at the same letter is not shared by itself, only by '
      '다시 시도', () async {
    const stick = r'E:\';
    files.marks[stick] = 'the first stick';
    final first = await sharing(const [(stick, 'E')]);
    await first.drive.close();
    files.marks[stick] = 'another stick';
    final next = _Channel(2, files: files);
    expect(next.drive.goOnFrom(first.drive), isTrue);
    await next.open();
    var share = next.drive.shares.single;
    expect(share.state, DriveShareState.unavailable);
    expect(share.error, 'drive_not_found');
    expect(next.offered, isEmpty);
    expect(files.opened, isEmpty);
    expect(next.drive.lostOnReturn, 1);
    // Asked for while no stick was there: that is no choice of this one.
    files.failOpen[stick] = 'drive_not_found';
    expect(await next.drive.retry(share.id), 'drive_not_found');
    files.failOpen.clear();
    Future<_Channel> redialled(_Channel lost) async {
      await lost.socket.incoming.close();
      await flush();
      final channel = _Channel(2, files: files)..drive.inherit(lost.drive);
      addTearDown(channel.drive.close);
      await channel.open();
      return channel;
    }

    final again = await redialled(next);
    share = again.drive.shares.single;
    expect(share.state, DriveShareState.unavailable);
    expect(again.offered, isEmpty);
    expect(await again.drive.retry(share.id), isNull);
    expect(again.offered, hasLength(1));
    // It is the shared one from then on.
    final last = await redialled(again);
    expect(last.offered, hasLength(1));
    files.marks[stick] = 'the first stick';
    await last.drive.setReadOnly(share.id, true);
    expect(last.offered, isEmpty);
  });

  test('a session whose folder channel the server refused passes nothing on', () async {
    final first = await sharing(two);
    await first.drive.close();
    final middle = _Channel(
      2,
      files: files,
      refusal: const WebSocketException('denied', 409),
    );
    expect(middle.drive.goOnFrom(first.drive), isTrue);
    await middle.drive.start();
    expect(middle.drive.dialRefused, isTrue);
    expect(_Channel(3, files: files).drive.goOnFrom(middle.drive), isFalse);
  });

  group('FolderCarry', () {
    /// A session that shared [two] and is over, for [reason].
    Future<_Stream> over([String reason = 'drive_session_closed']) async {
      final channel = await sharing(two);
      await channel.drive.close(reason: reason);
      return _Stream(channel.drive)..closed = true;
    }

    test('hands the last folders to the next session and is done', () async {
      final carry = FolderCarry(), first = await over(), next = _Stream();
      carry
        ..leave(first)
        ..enter(next);
      expect(next.driveBefore, same(first.drive));
      expect(carry.settle(next), isFalse, reason: 'its picture is not there');
      next
        ..channelsOpened = true
        ..foldersGoOn = true;
      expect(carry.settle(next), isFalse);
      final later = _Stream();
      carry
        ..leave(null)
        ..enter(later);
      expect(later.driveBefore, isNull);
    });

    test('keeps them over attempts that never showed a picture', () async {
      final carry = FolderCarry(), first = await over(), next = _Stream();
      carry
        ..leave(first)
        ..enter(next)
        ..leave(next..closed = true)
        ..leave(null);
      expect(carry.settle(next), isFalse);
      final last = _Stream();
      carry.enter(last);
      expect(last.driveBefore, same(first.drive));
    });

    test('tells once of a session that has no folders', () async {
      final carry = FolderCarry(), next = _Stream()..channelsOpened = true;
      carry
        ..leave(await over())
        ..enter(next);
      expect(carry.settle(next), isTrue);
      expect(carry.settle(next), isFalse);
    });

    test('ends when another account takes the desktop, also while the window '
        'tries to come back', () async {
      for (final early in [true, false]) {
        final carry = FolderCarry(), first = await over(), next = _Stream();
        if (early) {
          carry.leave(first..takenByOther = true);
        } else {
          carry
            ..leave(first)
            ..enter(next)
            ..leave(
              next
                ..closed = true
                ..takenByOther = true,
            );
        }
        final last = _Stream()..channelsOpened = true;
        carry.enter(last);
        expect(last.driveBefore, isNull);
        expect(carry.settle(last), isTrue);
        expect(carry.settle(last), isFalse);
      }
    });

    // The window saw nothing of it: its network was away, or the person took
    // the desktop back. The server says so with the next connection.
    test('ends when another account had the desktop in between, and says it '
        'once', () async {
      final carry = FolderCarry(), next = _Stream(null, true);
      carry
        ..leave(await over())
        ..enter(next);
      expect(next.driveBefore, isNull);
      expect(carry.settle(next), isFalse, reason: 'its picture is not there');
      // That connection ends before its picture. Of the one after it the
      // server says nothing: the last one there was this account.
      carry.leave(next..closed = true);
      final last = _Stream()..channelsOpened = true;
      carry.enter(last);
      expect(last.driveBefore, isNull);
      expect(carry.settle(last), isTrue);
      expect(carry.settle(last), isFalse);
      // Nothing was shared: nothing ended.
      final none = _Stream(null, true)..channelsOpened = true;
      carry
        ..leave(null)
        ..enter(none);
      expect(carry.settle(none), isFalse);
    });

    test('ends with sharing that was taken away, and does not say it twice', () async {
      for (final said in [true, false]) {
        final carry = FolderCarry();
        final last = _Stream()..channelsOpened = true;
        carry
          ..leave(await over('drive_policy_changed'), said: said)
          ..enter(last);
        expect(last.driveBefore, isNull);
        expect(carry.settle(last), !said);
      }
    });

    test('what the person gave back in the last session is over', () async {
      final carry = FolderCarry(), empty = _Channel(2, files: files);
      await empty.open();
      await empty.drive.close();
      final last = _Stream()..channelsOpened = true;
      carry
        ..leave(await over())
        ..leave(_Stream(empty.drive)..closed = true)
        ..enter(last);
      expect(last.driveBefore, isNull);
      expect(carry.settle(last), isFalse);
      expect(carry.settle(null), isFalse);
    });
  });

  for (final (detail, other) in [
    ('same_account', false),
    ('console_same_account', false),
    ('other_account', true),
    ('console_other_account', true),
    (null, true), // an older server does not say who
  ]) {
    testWidgets('a session taken over ($detail) knows whether it was somebody '
        'else', (t) async {
      final socket = SessionSocket(), media = RecoveryMedia();
      final current = session(socket, media);
      await connected(t, current, socket);
      socket.incoming.add(
        jsonEncode({
          'type': 'session.ended',
          'reason': 'taken_over',
          'detail': ?detail,
        }),
      );
      await t.pump();
      await t.pump();
      expect(current.diagnosticCode, 'taken_over');
      expect(current.takenByOther, other);
      await current.close();
      await media.events.close();
    });
  }

  for (final (reason, other) in [('taken_over', true), ('host_timeout', false)]) {
    testWidgets('a relay that only closes the line with $reason', (t) async {
      final socket = SessionSocket(), media = RecoveryMedia();
      final current = session(socket, media);
      await connected(t, current, socket);
      socket.closeReason = reason;
      unawaited(socket.incoming.close());
      await t.pump();
      await t.pump();
      expect(current.closed, isTrue);
      expect(current.takenByOther, other);
      await current.close();
      await media.events.close();
    });
  }

  // A window asks for its size as soon as there is a decoder. What comes
  // before the answer is skipped, the first picture with it, and the server
  // has a whole one follow a refusal: with that one the channels beside the
  // picture open (clipboard, folders, printer, USB), and not before.
  test('a size refused before a first picture is shown', () async {
    final ready = <ProductLogEntry>[];
    final listening = ProductLog.instance.localRecords.listen((entry) {
      if (entry.event == LogEvent.streamReady) ready.add(entry);
    });
    addTearDown(listening.cancel);
    final socket = SessionSocket(), media = ResizeMedia();
    final id = _id(1);
    final channel = _Channel(1, files: files);
    final current = RemoteSession(
      connection: BrokerConnection(
        sessionId: id,
        webSocketUrl: Uri.parse('wss://fixture.invalid/api/v1/sessions/$id'),
        driveWebSocketUrl: channel.drive.url,
        epochMedia: true,
        viewportProvisioning: true,
      ),
      token: 'fixture-only',
      media: media,
      dialer: (_, _) async => socket,
      driveFactory: (_, _) => channel.drive,
    );
    final running = current.start();
    socket.incoming.add(jsonEncode(startInfo));
    await until(() => current.textureId != null);
    final result = current.resizeViewport(1346, 812);
    bool asked(Map<String, dynamic> sent) => sent['type'] == 'stream.resize';
    await until(() => socket.sent.any(asked));
    socket.incoming
      ..add(packet())
      ..add(
        jsonEncode({
          'type': 'stream.resize.failed',
          'requestId': socket.sent.lastWhere(asked)['requestId'],
          'unchanged': true,
          'reason': 'unsupported_display_mode',
        }),
      );
    expect(await result, isFalse);
    expect(media.packets, isEmpty, reason: 'skipped while the size was open');
    expect(current.channelsOpened, isFalse);
    expect(current.hasStreamed, isFalse);
    socket.incoming.add(packet());
    await until(() => current.channelsOpened);
    expect(current.channelsOpened, isTrue);
    expect(current.drive, same(channel.drive));
    expect(current.hasStreamed, isTrue);
    expect(current.hasPresentedFrame, isTrue);
    expect(current.closed, isFalse);
    await flush();
    expect(ready, hasLength(1), reason: 'said once');
    await current.close();
    await running;
    await media.events.close();
  });
}
