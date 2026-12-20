// drive-hold-v1 on the PC's side (docs/drive-redirection.md): the Host sends
// calls without an answer again on the session's next channel, so a folder is
// offered there only when the changes the last channel started are over.
import 'dart:async';

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/drive_files.dart';
import 'package:multitap_client/data/drive_session.dart';
import 'package:multitap_client/data/product_log.dart';

import 'drive_session_test.dart'
    show DriveSocket, FakeFiles, driveUrl, ready, sessionId, writeFrame;

void main() {
  DriveSession channel(
    FakeFiles files,
    DriveSocket socket, {
    Duration wait = const Duration(seconds: 10),
  }) => DriveSession(
    url: driveUrl,
    token: 'synthetic',
    sessionId: sessionId,
    files: files,
    dialer: (_, _) async => socket,
    log: ProductLog(),
    folderCheckInterval: const Duration(hours: 1),
    restoreWait: wait,
  );
  Future<void> settle() =>
      Future<void>.delayed(const Duration(milliseconds: 80));
  Future<(DriveSession, String)> share(FakeFiles files, DriveSocket socket) async {
    final drive = channel(files, socket);
    await drive.start();
    socket.emit(ready);
    await settle();
    files.pick = const DrivePick('R:/memory/first', 'first');
    expect(await drive.addFolder(), isNull);
    return (drive, drive.shares.single.id);
  }

  Map<String, Object> header(String share) => {
    'op': 'write',
    'share': share,
    'path': 'a.bin',
    'offset': 0,
    'truncate': false,
  };
  Iterable<String> offered(DriveSocket socket) => socket.sent
      .where((value) => value['type'] == 'drive.shares')
      .expand((value) => value['shares'] as List)
      .map((value) => (value as Map<String, dynamic>)['id'] as String);

  test('a folder is offered again when the writes of the lost channel are over', () async {
    final files = FakeFiles(), old = DriveSocket(), next = DriveSocket();
    final (drive, id) = await share(files, old);
    final running = files.gates[id] = Completer<void>();
    old.incoming.add(writeFrame(1, header(id), [1, 2, 3]));
    await settle();
    expect(files.calls, ['write $id a.bin']);
    unawaited(old.close());
    await settle();
    expect(drive.closed, isTrue);

    final again = channel(files, next)..inherit(drive);
    await again.start();
    next.emit(ready);
    await settle();
    expect(files.opened, isEmpty, reason: 'the first write still runs');
    expect(offered(next), isEmpty);
    running.complete();
    await settle();
    expect(files.writes.single.data, [1, 2, 3]);
    expect(files.opened.keys, [id]);
    expect(offered(next), [id]);

    // The same write once more, as the Host sends it: the same result.
    next.incoming.add(writeFrame(1, header(id), [1, 2, 3]));
    await settle();
    expect(next.response(1)['ok'], isTrue);
    expect(files.writes, hasLength(2));
    await again.close();
  });

  for (final patient in [true, false]) {
    test('two folders, one with a write that still runs: ${patient ? 'one offer names both, so the Host keeps both drives' : 'the open one goes ahead when the wait is over'}', () async {
      final files = FakeFiles(), old = DriveSocket(), next = DriveSocket();
      final (drive, first) = await share(files, old);
      files.pick = const DrivePick('R:/memory/second', 'second');
      expect(await drive.addFolder(), isNull);
      final second = drive.shares.last.id;
      final running = files.gates[second] = Completer<void>();
      old.incoming.add(writeFrame(1, header(second), [1, 2, 3]));
      await settle();
      unawaited(old.close());
      await settle();

      final again = channel(
        files,
        next,
        wait: patient
            ? const Duration(seconds: 10)
            : const Duration(milliseconds: 150),
      )..inherit(drive);
      await again.start();
      next.emit(ready);
      await settle();
      expect(offered(next), isEmpty);
      if (!patient) {
        await Future<void>.delayed(const Duration(milliseconds: 200));
        expect(offered(next), [first]);
      }
      running.complete();
      await settle();
      expect(offered(next), [if (!patient) first, first, second]);
      await again.close();
    });
  }

  test('a read that still runs, and a write that failed, hold nothing back', () async {
    final files = FakeFiles(), old = DriveSocket(), next = DriveSocket();
    final (drive, id) = await share(files, old);
    files.failure = const DriveFileException('drive_no_space');
    old.incoming.add(writeFrame(1, header(id), [1]));
    await settle();
    expect(old.response(1)['error'], 'drive_no_space');
    files.failure = null;
    final running = files.gates[id] = Completer<void>();
    old.emit({
      'type': 'drive.request',
      'id': 2,
      'op': 'stat',
      'share': id,
      'path': 'a.bin',
    });
    await settle();
    expect(files.calls.last, 'stat $id a.bin');
    unawaited(old.close());
    await settle();

    final again = channel(files, next)..inherit(drive);
    await again.start();
    next.emit(ready);
    await settle();
    expect(offered(next), [id]);
    running.complete();
    await again.close();
  });
}
