// The socket and both folders are in memory. Reuse the same wire id across
// genuine DriveSession retries without opening a platform file or channel.
import 'dart:async';
import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/drive_files.dart';
import 'package:multitap_client/data/drive_rules.dart';
import 'package:multitap_client/data/drive_session.dart';
import 'package:multitap_client/data/product_log.dart';

import 'drive_session_test.dart'
    show DriveSocket, FakeFiles, driveUrl, ready, sessionId, writeFrame;

const _deadline = Duration(seconds: 2);
const _gone = DriveRootStatus(deleted: true, path: '', name: '');
const _fresh = [
  DriveEntry(name: 'fresh', dir: false),
  DriveEntry(name: 'fresh-tail', dir: false),
];

class _Files extends FakeFiles {
  Completer<List<DriveEntry>>? oldList;
  Completer<DriveRootStatus>? oldStatus;
  Completer<void>? opening;
  bool listHeld = false, statusHeld = false;

  @override
  Future<List<DriveEntry>> list(String share, String path) {
    if (oldList != null && !listHeld) {
      listHeld = true;
      return oldList!.future;
    }
    return super.list(share, path);
  }

  @override
  Future<DriveRootStatus> status(String share) {
    if (oldStatus != null && !statusHeld) {
      statusHeld = true;
      return oldStatus!.future;
    }
    return super.status(share);
  }

  @override
  Future<String> open(
    String share,
    String path, {
    required bool readOnly,
  }) async {
    if (opening != null) await opening!.future;
    return super.open(share, path, readOnly: readOnly);
  }
}

class _Fixture {
  _Fixture(this.tester);
  final WidgetTester tester;
  final files = _Files();
  final socket = DriveSocket();
  final log = ProductLog();
  late final DriveSession drive = DriveSession(
    url: driveUrl,
    token: 'synthetic',
    sessionId: sessionId,
    files: files,
    dialer: (_, _) async => socket,
    log: log,
    requestDeadline: _deadline,
    folderCheckInterval: const Duration(hours: 1),
  );
  late String first, other;

  Future<void> start() async {
    await drive.start();
    socket.emit(ready);
    await drain();
    for (final name in ['first', 'other']) {
      files.pick = DrivePick('R:/memory/$name', name);
      expect(await drive.addFolder(), isNull);
    }
    first = drive.shares.first.id;
    other = drive.shares.last.id;
  }

  Future<void> drain() async {
    await tester.pump();
    await tester.pump();
  }

  /// [busy]: the folder's own calls hold both of its turns, so the folder
  /// query waits for a later round (drive_rules.dart); what it would report
  /// (the device is gone) is set here instead.
  Future<void> reopen({bool busy = false}) async {
    files.offline.add(first);
    await drive.checkFolders();
    if (busy) {
      expect(
        drive.shares.first.offline,
        isFalse,
        reason: 'not asked while its calls hold both turns',
      );
      drive.shares.first.offline = true;
    }
    expect(drive.shares.first.offline, isTrue);
    files.offline.remove(first);
    expect(await drive.retry(first), isNull);
    expect(drive.shares.first.id, first);
    expect(drive.shares.first.offline, isFalse);
  }

  void request(int id, String op, {String? share, int cursor = 0}) {
    socket.emit({
      'type': 'drive.request',
      'id': id,
      'op': op,
      'share': share ?? first,
      'path': op == 'list' ? '' : 'memory.bin',
      if (op == 'list') 'cursor': cursor,
      if (op == 'read') ...{'offset': 0, 'length': 1},
    });
  }

  void write(int id) {
    socket.incoming.add(
      writeFrame(
        id,
        {
          'op': 'write',
          'share': first,
          'path': 'memory.bin',
          'offset': 0,
          'truncate': false,
        },
        [id],
      ),
    );
  }

  void refused(int id, [String reason = 'drive_share_unknown']) {
    expect(socket.sent.where((item) => item['id'] == id).toList(), [
      {'type': 'drive.response', 'id': id, 'ok': false, 'error': reason},
    ]);
    expect(
      socket.binary.where(
        (bytes) =>
            ByteData.sublistView(bytes).getUint32(1, Endian.little) == id,
      ),
      isEmpty,
    );
  }

  void freshPage(int id) {
    final entries = socket.response(id)['entries'] as List;
    expect(entries.map((entry) => entry['name']), ['fresh-tail']);
  }

  Future<void> close() async {
    await drive.close();
    final listing = files.oldList;
    if (listing != null && !listing.isCompleted) listing.complete([]);
    final status = files.oldStatus;
    if (status != null && !status.isCompleted) status.complete(_gone);
    final opening = files.opening;
    if (opening != null && !opening.isCompleted) opening.complete();
    for (final gate in files.gates.values) {
      if (!gate.isCompleted) gate.complete();
    }
    await drain();
    log.dispose();
  }
}

void _case(String label, Future<void> Function(_Fixture) run) {
  testWidgets(label, (tester) async {
    final f = _Fixture(tester);
    try {
      await f.start();
      await run(f);
    } finally {
      await f.close();
    }
  });
}

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();

  for (final remove in [false, true]) {
    _case(
      'a late read and stat cannot follow a changed root (remove=$remove)',
      (f) async {
        final old = f.files.gates[f.first] = Completer<void>();
        final healthy = f.files.gates[f.other] = Completer<void>();
        f.request(1, 'read');
        f.request(2, 'stat');
        f.request(3, 'stat', share: f.other);
        await f.drain();
        expect(f.drive.active, 3);
        if (remove) {
          await f.drive.remove(f.first);
        } else {
          await f.reopen(busy: true);
        }
        healthy.complete();
        old.complete();
        await f.drain();
        f.refused(1);
        f.refused(2);
        expect(f.socket.response(3)['ok'], isTrue);
        expect(f.drive.failedRequests, 2);
        expect(f.drive.requests, 3);
        expect(f.drive.active, 0);
        if (!remove) {
          f.request(4, 'read');
          await f.drain();
          expect(f.socket.binary.single, [1, 4, 0, 0, 0, 104]);
        }
      },
    );
  }

  for (final timeout in [false, true]) {
    _case('a retired list cannot replace a newer snapshot (timeout=$timeout)', (
      f,
    ) async {
      final old = f.files.oldList = Completer<List<DriveEntry>>();
      f.request(1, 'list');
      await f.drain();
      expect(f.files.listHeld, isTrue);
      if (timeout) {
        await f.tester.pump(_deadline + const Duration(milliseconds: 1));
      } else {
        await f.reopen();
      }
      f.files.listing = _fresh;
      f.request(2, 'list');
      await f.drain();
      expect(f.socket.response(2)['ok'], isTrue);
      old.complete(
        List.filled(
          driveMaxListEntries,
          const DriveEntry(name: 'old', dir: false),
        ),
      );
      await f.drain();
      f.files.listing = [];
      f.request(3, 'list', cursor: 1);
      await f.drain();
      f.freshPage(3);
      expect(f.drive.listingTruncated, isFalse);
      f.refused(1, timeout ? 'drive_io_failed' : 'drive_share_unknown');
      expect(f.drive.failedRequests, 1);
      expect(f.drive.active, 0);
    });
  }

  _case('removing a share during the listing notification blocks its reply', (
    f,
  ) async {
    var removed = false;
    f.drive.addListener(() {
      if (f.drive.listingTruncated && !removed) {
        removed = true;
        unawaited(f.drive.remove(f.first));
      }
    });
    f.files.listing = List.filled(
      driveMaxListEntries,
      const DriveEntry(name: 'entry', dir: false),
    );
    f.request(1, 'list');
    await f.drain();
    expect(removed, isTrue);
    f.refused(1);
  });

  _case('other folder pages survive an unrelated reopen and mutation', (
    f,
  ) async {
    f.files.listing = _fresh;
    f.request(1, 'list', share: f.other);
    await f.drain();
    expect(f.socket.response(1)['ok'], isTrue);
    await f.reopen();
    f.request(2, 'delete');
    await f.drain();
    expect(f.socket.response(2)['ok'], isTrue);
    f.files.listing = [];
    f.request(3, 'list', share: f.other, cursor: 1);
    await f.drain();
    f.freshPage(3);
  });

  for (final retry in [false, true]) {
    _case('keep a committed write, reject waiting mutations (retry=$retry)', (
      f,
    ) async {
      final blocked = f.files.gates[f.first] = Completer<void>();
      f.write(1);
      f.request(2, 'delete');
      f.write(3);
      f.request(4, 'delete');
      await f.drain();
      expect(f.files.calls, hasLength(2));
      expect(f.drive.active, 4);
      if (retry) {
        await f.reopen(busy: true);
      } else {
        await f.drive.setReadOnly(f.first, true);
        await f.drive.setReadOnly(f.first, false);
      }
      blocked.complete();
      await f.drain();
      expect(f.files.writes.single.data, [1]);
      expect(f.files.calls, hasLength(2));
      for (final id in [1, 2]) {
        expect(f.socket.response(id)['ok'], isTrue);
        expect(f.socket.sent.where((row) => row['id'] == id), hasLength(1));
      }
      f.refused(3);
      f.refused(4);
      expect(f.drive.active, 0);
      expect(f.drive.requests, 4);
      expect(f.drive.failedRequests, 2);
    });
  }

  _case('while a replacement opens no request can use the previous root', (
    f,
  ) async {
    final held = f.files.opening = Completer<void>();
    final changing = f.drive.setReadOnly(f.first, true);
    f.request(1, 'stat');
    f.request(2, 'stat', share: f.other);
    await f.drain();
    f.refused(1, 'drive_busy');
    expect(f.socket.response(2)['ok'], isTrue);
    expect(f.files.calls, hasLength(1));
    held.complete();
    await changing;
    f.request(3, 'stat');
    await f.drain();
    expect(f.socket.response(3)['ok'], isTrue);
  });

  _case('old timeouts do not mark the replacement offline', (f) async {
    final gate = f.files.gates[f.first] = Completer<void>();
    f.request(1, 'stat');
    f.request(2, 'read');
    await f.drain();
    await f.reopen(busy: true);
    await f.tester.pump(_deadline + const Duration(milliseconds: 1));
    expect(f.drive.shares.first.offline, isFalse);
    expect(f.drive.shares.first.stalls, 0);
    gate.complete();
    await f.drain();
    f.refused(1, 'drive_io_failed');
    f.refused(2, 'drive_io_failed');
    expect(f.drive.active, 0);
  });

  _case('a delete observation from a previous open cannot remove a new one', (
    f,
  ) async {
    final old = f.files.oldStatus = Completer<DriveRootStatus>();
    final checking = f.drive.checkFolders();
    await f.drain();
    expect(f.files.statusHeld, isTrue);
    await f.drive.setReadOnly(f.first, true);
    old.complete(_gone);
    await checking;
    expect(f.drive.goneCount, 0);
    expect(f.drive.shares.map((item) => item.id), [f.first, f.other]);
    expect(f.files.opened[f.first]?.readOnly, isTrue);
  });

  _case('a revoked channel cannot retain a late listing or send a reply', (
    f,
  ) async {
    final old = f.files.oldList = Completer<List<DriveEntry>>();
    f.request(1, 'list');
    await f.drain();
    expect(f.files.listHeld, isTrue);
    f.socket.emit({'type': 'drive.error', 'reason': 'authorization_revoked'});
    await f.drain();
    expect(f.drive.closed, isTrue);
    old.complete(
      List.filled(
        driveMaxListEntries,
        const DriveEntry(name: 'entry', dir: false),
      ),
    );
    await f.drain();
    expect(f.drive.listingTruncated, isFalse);
    expect(f.drive.active, 0);
    expect(f.socket.sent.where((row) => row['id'] == 1), isEmpty);
  });
}
