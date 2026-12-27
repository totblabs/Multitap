// drive-v1 on the client (docs/drive-redirection.md): the pair handshake,
// the share list, every file request incl. the binary read/write framing,
// list paging from a snapshot, refusals, size bounds, remembered folders and
// the end of sharing. Fake socket and file system; no relay, Host or disk.
import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_transport.dart';
import 'package:multitap_client/data/drive_files.dart';
import 'package:multitap_client/data/drive_memory.dart';
import 'package:multitap_client/data/drive_rules.dart';
import 'package:multitap_client/data/drive_session.dart';
import 'package:multitap_client/data/product_log.dart';
import 'package:multitap_client/ui/drive_panel.dart';

const sessionId = '0b7d6f5c-3f9e-4f69-9d8c-2c1d6b8f0a11';
final driveUrl = Uri.parse(
  'wss://fixture.invalid/api/v1/sessions/$sessionId/drive',
);
const ready = {
  'type': 'drive.ready',
  'sessionId': sessionId,
  'protocol': 'drive-v1',
  'limits': {
    'maxShares': 8,
    'chunkBytes': 262144,
    'maxInFlight': 8,
    'listPage': 256,
    'maxPath': 1024,
    'maxName': 255,
    'maxDepth': 64,
  },
};

class DriveSocket extends Fake implements WebSocket {
  final incoming = StreamController<dynamic>();

  /// Every time the session set it (channel_liveness.dart).
  final pingIntervals = <Duration?>[];
  @override
  Duration? get pingInterval => pingIntervals.isEmpty ? null : pingIntervals.last;
  @override
  set pingInterval(Duration? value) => pingIntervals.add(value);
  final sent = <Map<String, dynamic>>[];
  final binary = <Uint8List>[];
  final sizes = <int>[];
  bool wasClosed = false;
  @override
  StreamSubscription<dynamic> listen(
    void Function(dynamic)? onData, {
    Function? onError,
    void Function()? onDone,
    bool? cancelOnError,
  }) => incoming.stream.listen(
    onData,
    onError: onError,
    onDone: onDone,
    cancelOnError: cancelOnError,
  );
  @override
  void add(dynamic data) {
    if (data is String) {
      sizes.add(utf8.encode(data).length);
      sent.add(jsonDecode(data) as Map<String, dynamic>);
    } else {
      binary.add(Uint8List.fromList(data as List<int>));
    }
  }

  void emit(Object value) => incoming.add(jsonEncode(value));
  @override
  Future<void> close([int? code, String? reason]) async {
    wasClosed = true;
    unawaited(incoming.close());
  }

  Map<String, dynamic> lastOf(String type) =>
      sent.lastWhere((value) => value['type'] == type);
  Map<String, dynamic> response(int id) => sent.lastWhere(
    (value) => value['type'] == 'drive.response' && value['id'] == id,
  );
}

class FakeFiles implements DriveFileSystem {
  final opened = <String, ({String path, bool readOnly})>{};
  final closed = <String>[];
  final calls = <String>[];

  /// Codes for opening a path, or for opening it as this share.
  final failOpen = <String, String>{};

  /// What the folder at a path is known by, where a test tells it.
  final marks = <String, String>{};
  Completer<void>? openGate;
  DrivePick? pick;
  List<DriveEntry> listing = const [];
  DriveFileException? failure;

  /// What [stat] and [touch] say of a file, where a test wants its own.
  DriveEntry? entry;
  Uint8List content = Uint8List.fromList(utf8.encode('hello world'));
  final writes = <({String path, int offset, List<int> data, bool truncate})>[];
  Completer<void>? gate;

  /// Win32 errors reported with a failed open, and what happens while the
  /// native picker is up (the real one takes the window's focus).
  final win32 = <String, int>{};
  void Function()? whilePicking;

  /// Holds the picker open until completed.
  Completer<void>? pickGate;
  DriveFileException? pickFailure;
  @override
  Future<DrivePick?> pickFolder() async {
    whilePicking?.call();
    await pickGate?.future;
    if (pickFailure != null) throw pickFailure!;
    return pick;
  }

  @override
  Future<String?> open(
    String share,
    String path, {
    required bool readOnly,
    String? only,
  }) async {
    if (openGate != null) await openGate!.future;
    final code = failOpen[path] ?? failOpen[share];
    if (code != null) throw DriveFileException(code, win32: win32[path] ?? 0);
    final mark = marks[path];
    if (only != null && only != mark) {
      throw const DriveFileException('drive_not_found');
    }
    opened[share] = (path: path, readOnly: readOnly);
    return mark;
  }

  @override
  Future<void> close(String share) async {
    closed.add(share);
    opened.remove(share);
  }

  /// Share ids whose folder was deleted on the PC, and the new path of ones
  /// renamed or moved there.
  final deleted = <String>{};
  final movedTo = <String, String>{};
  /// Folder queries in order, and a hold for one share's query (the root
  /// handle of a network share that stopped answering).
  final statusCalls = <String>[];
  final statusGates = <String, Completer<void>>{};
  @override
  Future<DriveRootStatus> status(String share) async {
    statusCalls.add(share);
    await statusGates[share]?.future;
    final path = movedTo[share] ?? opened[share]?.path;
    if (path == null) throw const DriveFileException('drive_share_unknown');
    return DriveRootStatus(
      deleted: deleted.contains(share),
      offline: offline.contains(share),
      path: path,
      name: path.split(r'\').last,
    );
  }

  /// Share ids whose device is gone (a pulled USB stick).
  final offline = <String>{};

  /// A hold for one share's calls only (a folder that stops answering), and
  /// one for the contents of a file (an online-only one that is being fetched).
  final gates = <String, Completer<void>>{};
  final slow = <String, Completer<void>>{};

  /// The PC's workers that are free (null: as many as are asked for). A call
  /// keeps one until it ends, and the next ones wait in their order.
  int? workers;
  final _queue = <Completer<void>>[];
  Future<void> _check(String call) async {
    calls.add(call);
    final free = workers;
    if (free == null) return _held(call);
    if (free > 0) {
      workers = free - 1;
    } else {
      final turn = Completer<void>();
      _queue.add(turn);
      await turn.future;
    }
    try {
      await _held(call);
    } finally {
      if (_queue.isEmpty) {
        workers = workers! + 1;
      } else {
        _queue.removeAt(0).complete();
      }
    }
  }

  Future<void> _held(String call) async {
    await gate?.future;
    final parts = call.split(' ');
    if (parts.length > 1) await gates[parts[1]]?.future;
    if (parts.length > 2 && !driveLookups.contains(parts[0])) {
      await slow[parts[2]]?.future;
    }
    if (failure != null) throw failure!;
  }

  @override
  Future<DriveEntry> stat(
    String share,
    String path, {
    bool write = false,
  }) async {
    await _check('stat $share $path${write ? ' write' : ''}');
    return path.isEmpty
        ? const DriveEntry(
            name: '',
            dir: true,
            modified: 5,
            created: 4,
            free: 10,
            total: 20,
          )
        : entry ??
              DriveEntry(
                name: path.split('/').last,
                dir: false,
                size: 11,
                modified: 1700000000000,
                created: 1600000000000,
              );
  }

  @override
  Future<List<DriveEntry>> list(String share, String path) async {
    await _check('list $share $path');
    return listing;
  }

  @override
  Future<Uint8List> read(
    String share,
    String path,
    int offset,
    int length,
  ) async {
    await _check('read $share $path $offset $length');
    final end = (offset + length).clamp(0, content.length);
    return Uint8List.fromList(
      offset >= content.length ? const [] : content.sublist(offset, end),
    );
  }

  @override
  Future<void> write(
    String share,
    String path,
    int offset,
    Uint8List data, {
    required bool truncate,
  }) async {
    await _check('write $share $path');
    writes.add((
      path: path,
      offset: offset,
      data: data.toList(),
      truncate: truncate,
    ));
  }

  @override
  Future<void> setSize(String share, String path, int size) =>
      _check('setsize $share $path $size');
  @override
  Future<void> flush(String share, String path) => _check('flush $share $path');
  @override
  Future<void> create(
    String share,
    String path, {
    required bool dir,
    required bool truncate,
    int? attributes,
  }) => _check(
    'create $share $path $dir $truncate${attributes == null ? '' : ' marks $attributes'}',
  );
  @override
  Future<void> rename(
    String share,
    String path,
    String to, {
    required bool replace,
  }) => _check('rename $share $path $to $replace');
  @override
  Future<void> delete(String share, String path) =>
      _check('delete $share $path');
  @override
  Future<void> deletable(String share, String path) =>
      _check('deletable $share $path');
  @override
  Future<DriveEntry> touch(
    String share,
    String path,
    DriveTouch change,
  ) async {
    await _check(
      [
        'touch $share $path',
        if (change.modified != null) '${change.modified}',
        if (change.modifiedTicks > 0) '+${change.modifiedTicks}',
        if (change.created != null) 'made ${change.created}',
        if (change.createdTicks > 0) '+${change.createdTicks}',
        if (change.attributes != null) 'marks ${change.attributes}',
      ].join(' '),
    );
    return entry ?? DriveEntry(name: path.split('/').last, dir: false);
  }
}

Future<void> flush() async {
  for (var i = 0; i < 20; i++) {
    await Future<void>.delayed(Duration.zero);
  }
}

Uint8List writeFrame(int id, Map<String, Object> header, List<int> data) {
  final json = utf8.encode(jsonEncode(header));
  final frame = Uint8List(7 + json.length + data.length);
  frame[0] = 2;
  ByteData.sublistView(frame)
    ..setUint32(1, id, Endian.little)
    ..setUint16(5, json.length, Endian.little);
  frame.setRange(7, 7 + json.length, json);
  frame.setRange(7 + json.length, frame.length, data);
  return frame;
}

void main() {
  late DriveSocket socket;
  late FakeFiles files;
  late SessionDriveMemory memory;
  late ProductLog log;
  var dials = 0;

  var requestDeadline = const Duration(seconds: 40);
  var fs = false;
  // The broker and the Host know revision 2 of the fs operations as well.
  var second = false;
  DriveSession session({Uri? url, Duration? readyTimeout}) => DriveSession(
    requestDeadline: requestDeadline,
    fs: fs,
    url: url ?? driveUrl,
    token: 'not-persisted',
    sessionId: sessionId,
    files: files,
    memory: memory,
    server: 'https://fixture.invalid',
    desktopId: 'pve-149',
    dialer: (_, _) async {
      dials++;
      return socket;
    },
    readyTimeout: readyTimeout ?? const Duration(seconds: 20),
    log: log,
  );

  Future<DriveSession> started({
    List<DriveFolder> remembered = const [],
    List<DriveFolder> legacyFolders = const [],
  }) async {
    await memory.save('https://fixture.invalid', 'pve-149', legacyFolders);
    final drive = session();
    await drive.start();
    socket.emit({...ready, if (second) 'fsRevision': 2});
    await flush();
    // Current-session fixtures use the same explicit picker as the UI.
    for (final folder in remembered) {
      files.pick = DrivePick(folder.path, folder.label);
      expect(await drive.addFolder(), isNull);
      if (folder.readOnly) await drive.setReadOnly(drive.shares.last.id, true);
    }
    files.pick = null;
    return drive;
  }

  Future<DriveSession> sharing({bool readOnly = false}) async {
    final drive = await started(
      remembered: [
        DriveFolder(path: r'C:\Data', label: 'Data', readOnly: readOnly),
      ],
    );
    return drive;
  }

  String idOf(DriveSession drive) => drive.shares.single.id;

  void request(
    int id,
    String op,
    String share,
    String path, [
    Map<String, Object> extra = const {},
  ]) => socket.emit({
    'type': 'drive.request',
    'id': id,
    'op': op,
    'share': share,
    'path': path,
    ...extra,
  });

  setUp(() {
    socket = DriveSocket();
    files = FakeFiles();
    memory = SessionDriveMemory();
    log = ProductLog();
    dials = 0;
    requestDeadline = const Duration(seconds: 40);
    fs = second = false;
  });

  test('fs revision: setsize and flush are served with exact fields', () async {
    fs = true;
    final drive = await sharing();
    final share = idOf(drive);
    request(1, 'setsize', share, 'a.bin', {'size': 0});
    request(2, 'setsize', share, 'a.bin', {'size': 9007199254740991});
    request(3, 'flush', share, 'a.bin');
    request(4, 'flush', share, '');
    await flush();
    for (final id in [1, 2, 3, 4]) {
      expect(socket.response(id), {
        'type': 'drive.response',
        'id': id,
        'ok': true,
      });
    }
    expect(files.calls, [
      'setsize $share a.bin 0',
      'setsize $share a.bin 9007199254740991',
      'flush $share a.bin',
      'flush $share ',
    ]);
    // A size out of range, the root as a setsize target and a missing size
    // are refused before any file access; the pair stays up.
    files.calls.clear();
    request(5, 'setsize', share, 'a.bin', {'size': 9007199254740992});
    request(6, 'setsize', share, 'a.bin', {'size': -1});
    request(7, 'setsize', share, '', {'size': 1});
    request(8, 'setsize', share, 'a.bin', {'size': 1.5});
    request(9, 'setsize', share, 'a.bin');
    request(10, 'flush', share, 'a.bin', {'size': 1});
    request(11, 'flush', share, '../x');
    await flush();
    for (final id in [5, 6, 7, 8, 9, 10, 11]) {
      expect(socket.response(id)['error'], 'drive_invalid_path', reason: '$id');
    }
    expect(files.calls, isEmpty);
    expect(drive.closed, isFalse);
    // Errors keep their fixed codes.
    files.failure = const DriveFileException('drive_no_space');
    request(12, 'setsize', share, 'a.bin', {'size': 5});
    await flush();
    expect(socket.response(12)['error'], 'drive_no_space');
  });

  test(
    'fs revision: a read-only share refuses setsize, flush is not a change',
    () async {
      fs = true;
      final drive = await sharing(readOnly: true);
      final share = idOf(drive);
      request(1, 'setsize', share, 'a', {'size': 3});
      request(2, 'flush', share, 'a');
      await flush();
      expect(socket.response(1)['error'], 'drive_read_only');
      expect(socket.response(2)['ok'], isTrue);
      expect(files.calls, ['flush $share a']);
    },
  );

  test('without the fs revision setsize and flush are unknown ops', () async {
    final drive = await sharing();
    final share = idOf(drive);
    request(1, 'flush', share, 'a');
    await flush();
    expect(drive.closed, isTrue);
    expect(drive.error, 'drive_invalid_message');
    expect(files.calls, isEmpty);
  });

  test('deletable says what a deletion would, and deletes nothing', () async {
    fs = second = true;
    final drive = await sharing();
    final share = idOf(drive);
    request(1, 'deletable', share, 'docs/open.docx');
    await flush();
    expect(socket.response(1), {
      'type': 'drive.response',
      'id': 1,
      'ok': true,
    });
    files.failure = const DriveFileException('drive_busy');
    request(2, 'deletable', share, 'docs/open.docx');
    await flush();
    expect(socket.response(2)['error'], 'drive_busy');
    // The share's root and a field too many never reach the files.
    request(3, 'deletable', share, '');
    request(4, 'deletable', share, 'a', {'dir': false});
    await flush();
    for (final id in [3, 4]) {
      expect(socket.response(id)['error'], 'drive_invalid_path', reason: '$id');
    }
    expect(files.calls, [
      'deletable $share docs/open.docx',
      'deletable $share docs/open.docx',
    ]);
    expect(drive.closed, isFalse);
    files.failure = null;
    await drive.setReadOnly(share, true);
    request(5, 'deletable', share, 'a');
    await flush();
    expect(socket.response(5)['error'], 'drive_read_only');
    expect(files.calls, hasLength(2));
  });

  test('a stat that asks to write says what a write would, and writes nothing', () async {
    fs = second = true;
    final drive = await sharing();
    final share = idOf(drive);
    request(1, 'stat', share, 'docs/plan.xlsx', {'write': true});
    await flush();
    expect(socket.response(1)['entry'], {
      'name': 'plan.xlsx',
      'dir': false,
      'size': 11,
      'modified': 1700000000000,
      'created': 1600000000000,
      'readOnly': false,
    });
    for (final (index, code) in ['drive_busy', 'drive_denied'].indexed) {
      files.failure = DriveFileException(code);
      request(2 + index, 'stat', share, 'docs/plan.xlsx', {'write': true});
      await flush();
      expect(socket.response(2 + index)['error'], code);
    }
    files.failure = null;
    expect(files.calls, List.filled(3, 'stat $share docs/plan.xlsx write'));
    // The share's root, and anything but a plain yes, never reach the files.
    files.calls.clear();
    final bad = <(String, String, Map<String, Object>)>[
      ('stat', '', {'write': true}),
      ('stat', 'a', {'write': false}),
      ('stat', 'a', {'write': 1}),
      ('list', 'a', {'cursor': 0, 'write': true}),
      ('deletable', 'a', {'write': true}),
    ];
    for (final (index, (op, path, extra)) in bad.indexed) {
      request(4 + index, op, share, path, extra);
      await flush();
      expect(
        socket.response(4 + index)['error'],
        'drive_invalid_path',
        reason: '$op $path $extra',
      );
    }
    expect(files.calls, isEmpty);
    expect(drive.closed, isFalse);
    // Shared for reading only: the question is refused, a lookup is not.
    await drive.setReadOnly(share, true);
    request(10, 'stat', share, 'a', {'write': true});
    request(11, 'stat', share, 'a');
    await flush();
    expect(socket.response(10)['error'], 'drive_read_only');
    expect(socket.response(11)['ok'], isTrue);
    expect(files.calls, ['stat $share a']);
  });

  // A broker or a Host from before revision 2 says nothing of it in
  // drive.ready; either would end the pair on a word it does not know.
  test(
    'with an older broker or Host nothing of revision 2 is on the wire',
    () async {
      const known = DriveEntry(
        name: 'a.txt',
        dir: false,
        size: 3,
        modified: 1700000000123,
        modifiedTicks: 4567,
        created: 1600000000001,
        createdTicks: 1,
        attributes: 0x26,
      );
      const today =
          '{"name":"a.txt","dir":false,"size":3,"modified":1700000000123,'
          '"created":1600000000001,"readOnly":false}';
      for (final driveFs in [false, true]) {
        socket = DriveSocket();
        files = FakeFiles()
          ..entry = known
          ..listing = const [
            known,
            DriveEntry(name: r'$RECYCLE.BIN', dir: true, attributes: 0x06),
          ];
        fs = driveFs;
        final drive = await sharing();
        final share = idOf(drive);
        request(1, 'stat', share, 'a.txt');
        request(2, 'list', share, '', {'cursor': 0});
        request(3, 'touch', share, 'a.txt', {'modified': 1700000000123});
        request(4, 'create', share, 'b', {'dir': false, 'truncate': false});
        await flush();
        expect(
          [for (final id in [1, 2, 3, 4]) jsonEncode(socket.response(id))],
          [
            '{"type":"drive.response","id":1,"ok":true,"entry":$today}',
            '{"type":"drive.response","id":2,"ok":true,"entries":[$today,'
                r'{"name":"$RECYCLE.BIN","dir":true,"size":0,"modified":0,'
                '"created":0,"readOnly":false}]}',
            '{"type":"drive.response","id":3,"ok":true}',
            '{"type":"drive.response","id":4,"ok":true}',
          ],
          reason: 'driveFs $driveFs',
        );
        // The Host would never ask for more; what does not belong there is a
        // malformed request, as ever.
        files.calls.clear();
        request(5, 'touch', share, 'a.txt', {'attributes': 2});
        request(6, 'touch', share, 'a.txt', {'modified': 5, 'modifiedTicks': 1});
        request(7, 'create', share, 'b', {
          'dir': false,
          'truncate': false,
          'attributes': 0x22,
        });
        request(9, 'stat', share, 'a.txt', {'write': true});
        await flush();
        for (final id in [5, 6, 7, 9]) {
          expect(socket.response(id)['error'], 'drive_invalid_path');
        }
        expect(files.calls, isEmpty);
        expect(drive.closed, isFalse);
        // One op of it is older than the revision, and this app names it by
        // itself (X-Multitap-Drive-Deletable): a broker or a Host of that time
        // asks it wherever the session has these operations.
        request(8, 'deletable', share, 'a.txt');
        await flush();
        if (driveFs) {
          expect(socket.response(8), {
            'type': 'drive.response',
            'id': 8,
            'ok': true,
          });
          expect(files.calls, ['deletable $share a.txt']);
          expect(drive.closed, isFalse);
        } else {
          expect(drive.error, 'drive_invalid_message');
          expect(files.calls, isEmpty);
        }
        drive.dispose();
      }
    },
  );

  test('revision 2: marks and exact times go both ways', () async {
    fs = second = true;
    final drive = await sharing();
    final share = idOf(drive);
    // What the PC says of a file and a folder. What an ordinary one has
    // anyway is left out.
    const time = 1700000000000;
    files.listing = const [
      DriveEntry(name: 'plain', dir: false, modified: time, attributes: 0x20),
      DriveEntry(
        name: 'read',
        dir: false,
        readOnly: true,
        attributes: 0x21,
        modified: time,
        modifiedTicks: 1,
      ),
      DriveEntry(name: 'hidden', dir: false, attributes: 0x27, readOnly: true),
      DriveEntry(name: 'none', dir: false, attributes: 0),
      DriveEntry(name: 'phone', dir: false, attributes: 0, readOnly: true),
      DriveEntry(name: 'old', dir: false, created: 9, createdTicks: 9999),
      DriveEntry(name: 'folder', dir: true, attributes: 0x10 | 0x20 | 0x01),
      DriveEntry(name: r'$RECYCLE.BIN', dir: true, attributes: 0x10 | 0x06),
      DriveEntry(name: 'other bits', dir: false, attributes: 0x20 | 0x80a00),
      // Online-only files, as OneDrive leaves them (sparse, a reparse point).
      DriveEntry(name: 'online', dir: false, attributes: 0x20 | 0x501600),
      DriveEntry(
        name: 'online read',
        dir: false,
        readOnly: true,
        attributes: 0x21 | 0x401000,
      ),
      DriveEntry(name: 'online folder', dir: true, attributes: 0x401000),
    ];
    request(1, 'list', share, '', {'cursor': 0});
    await flush();
    const plain = {'dir': false, 'size': 0, 'modified': 0, 'created': 0};
    expect(socket.response(1)['entries'], [
      {...plain, 'name': 'plain', 'modified': time, 'readOnly': false},
      {
        ...plain,
        'name': 'read',
        'modified': time,
        'readOnly': true,
        'modifiedTicks': 1,
      },
      {...plain, 'name': 'hidden', 'readOnly': true, 'attributes': 0x27},
      {...plain, 'name': 'none', 'readOnly': false, 'attributes': 0},
      {...plain, 'name': 'phone', 'readOnly': true, 'attributes': 1},
      {
        ...plain,
        'name': 'old',
        'created': 9,
        'readOnly': false,
        'createdTicks': 9999,
      },
      {...plain, 'name': 'folder', 'dir': true, 'readOnly': false},
      {
        ...plain,
        'name': r'$RECYCLE.BIN',
        'dir': true,
        'readOnly': false,
        'attributes': 0x06,
      },
      {...plain, 'name': 'other bits', 'readOnly': false},
      {...plain, 'name': 'online', 'readOnly': false, 'attributes': 0x401020},
      {
        ...plain,
        'name': 'online read',
        'readOnly': true,
        'attributes': 0x401021,
      },
      {...plain, 'name': 'online folder', 'dir': true, 'readOnly': false},
    ]);
    // What the desktop gives a file, all of it or one thing alone; the answer
    // is what the file has afterwards, not what was asked for.
    files.calls.clear();
    files.entry = const DriveEntry(
      name: 'a.txt',
      dir: false,
      size: 11,
      modified: 1700000000000,
      created: 5,
      attributes: 0x22,
    );
    request(2, 'touch', share, 'docs/a.txt', {
      'modified': 1700000000123,
      'modifiedTicks': 4567,
      'created': 1600000000001,
      'createdTicks': 1,
      'attributes': 0x27,
    });
    request(3, 'touch', share, 'docs/a.txt', {'attributes': 0});
    request(4, 'touch', share, 'docs/a.txt', {'created': 0});
    request(5, 'touch', share, 'docs/a.txt', {'modified': 7});
    request(6, 'create', share, r'~$a.docx', {
      'dir': false,
      'truncate': false,
      'attributes': 0x22,
    });
    request(7, 'create', share, 'hidden', {
      'dir': true,
      'truncate': false,
      'attributes': 0x02,
    });
    request(8, 'create', share, 'plain', {'dir': false, 'truncate': false});
    await flush();
    expect(files.calls, [
      'touch $share docs/a.txt 1700000000123 +4567 made 1600000000001 +1 marks 39',
      'touch $share docs/a.txt marks 0',
      'touch $share docs/a.txt made 0',
      'touch $share docs/a.txt 7',
      'create $share ~\$a.docx false false marks 34',
      'create $share hidden true false marks 2',
      'create $share plain false false',
    ]);
    for (final id in [2, 3, 4, 5]) {
      expect(socket.response(id), {
        'type': 'drive.response',
        'id': id,
        'ok': true,
        'entry': {
          'name': 'a.txt',
          'dir': false,
          'size': 11,
          'modified': 1700000000000,
          'created': 5,
          'readOnly': false,
          'attributes': 0x22,
        },
      });
    }
    for (final id in [6, 7, 8]) {
      expect(socket.response(id), {
        'type': 'drive.response',
        'id': id,
        'ok': true,
      });
    }
    // The top of the shared folder is the drive itself, whatever the folder
    // is marked with on the PC.
    files.calls.clear();
    request(9, 'stat', share, '');
    await flush();
    expect((socket.response(9)['entry'] as Map).keys, isNot(contains('attributes')));
    files.calls.clear();
    final bad = <(String, Map<String, Object>)>[
      ('touch', {}),
      ('touch', {'modifiedTicks': 1}),
      ('touch', {'attributes': 2, 'createdTicks': 1}),
      ('touch', {'modified': 5, 'modifiedTicks': 10000}),
      ('touch', {'created': -1}),
      ('touch', {'attributes': 0x80}),
      ('touch', {'attributes': 0x401020}),
      ('touch', {'attributes': -1}),
      ('touch', {'attributes': 2, 'accessed': 5}),
      ('create', {'dir': true, 'truncate': false, 'attributes': 0x04}),
      ('create', {'dir': false, 'truncate': false, 'attributes': 0x10}),
      ('create', {'dir': false, 'truncate': false, 'attributes': 0x1000}),
      ('stat', {'attributes': 0}),
    ];
    for (final (index, (op, extra)) in bad.indexed) {
      request(20 + index, op, share, 'x', extra);
      await flush();
      expect(
        socket.response(20 + index)['error'],
        'drive_invalid_path',
        reason: '$op $extra',
      );
    }
    expect(files.calls, isEmpty);
    expect(drive.closed, isFalse);
  });

  // The broker offers the Host what this app says of itself in its upgrade,
  // and nothing else: without this header nothing of revision 2 is ever used.
  test('a real dial says which revision this app knows', () async {
    BrokerTransport.clear();
    final server = await HttpServer.bind(InternetAddress.loopbackIPv4, 0);
    final origin = Uri.parse('http://127.0.0.1:${server.port}');
    final approval = BrokerTransport.approve(origin, origin.origin);
    final seen = Completer<Map<String, String?>>();
    server.listen((request) async {
      if (request.uri.path == '/healthz') {
        request.response.headers.contentType = ContentType.json;
        request.response.write(
          '{"service":"multitap-broker","status":"ok",'
          '"authentication":"id-password","media":"relay-v1",'
          '"version":"1.0.9","transport":{"protocol":"broker-transport-v1",'
          '"publicOrigin":"${origin.origin}","scheme":"http",'
          '"allowInsecureHttp":true,"directTls":false}}',
        );
        await request.response.close();
        return;
      }
      seen.complete({
        for (final name in ['notices', 'open', 'fs', 'deletable'])
          name: request.headers.value('x-multitap-drive-$name'),
      });
      (await WebSocketTransformer.upgrade(request)).listen((_) {});
    });
    final drive = DriveSession(
      url: origin.replace(
        scheme: 'ws',
        path: '/api/v1/sessions/$sessionId/drive',
      ),
      token: 'fixture-only-token',
      sessionId: sessionId,
      files: files,
      fs: true,
      log: log,
    );
    addTearDown(() async {
      drive.dispose();
      approval.release();
      BrokerTransport.clear();
      await server.close(force: true);
    });
    await drive.start();
    expect(await seen.future.timeout(const Duration(seconds: 5)), {
      'notices': '1',
      'open': 'drive.open-v1',
      'fs': '2',
      'deletable': '1',
    });
  });

  test(
    'a write beyond the end and above 4 GiB reaches the files unchanged',
    () async {
      final drive = await sharing();
      final share = idOf(drive);
      socket.incoming.add(
        writeFrame(
          3,
          {
            'op': 'write',
            'share': share,
            'path': 'big.bin',
            'offset': 5 * 1024 * 1024 * 1024,
            'truncate': false,
          },
          [7],
        ),
      );
      await flush();
      expect(files.writes.single.offset, 5 * 1024 * 1024 * 1024);
      expect(socket.response(3)['ok'], isTrue);
    },
  );

  test('Host notices set the hints once; unknown codes and a notice before ready are handled', () async {
    final drive = await started();
    expect(drive.oldFileLimit || drive.fileTooLarge, isFalse);
    socket.emit({'type': 'drive.notice', 'code': 'drive_webclient_old_limit'});
    socket.emit({'type': 'drive.notice', 'code': 'drive_webclient_old_limit'});
    socket.emit({'type': 'drive.notice', 'code': 'something_newer'});
    await flush();
    expect(drive.oldFileLimit, isTrue);
    expect(drive.fileTooLarge, isFalse);
    expect(drive.closed, isFalse, reason: 'an unknown code never ends sharing');
    socket.emit({'type': 'drive.notice', 'code': 'drive_file_too_large'});
    await flush();
    expect(drive.fileTooLarge, isTrue);
    expect(drive.closed, isFalse);
    // A malformed notice ends sharing like any other malformed message.
    socket.emit({
      'type': 'drive.notice',
      'code': 'drive_file_too_large',
      'x': 1,
    });
    await flush();
    expect(drive.error, 'drive_invalid_message');
    // Before ready the same message is a violation.
    socket = DriveSocket();
    final early = session();
    await early.start();
    socket.emit({'type': 'drive.notice', 'code': 'drive_file_too_large'});
    await flush();
    expect(early.error, 'drive_invalid_message');
    expect(early.fileTooLarge, isFalse);
  });
  test('a hung folder is answered at the deadline, once; two in a row make it offline', () async {
    requestDeadline = const Duration(milliseconds: 60);
    final drive = await sharing();
    final share = idOf(drive);
    final gate = files.gate = Completer<void>();
    request(1, 'read', share, 'big.bin', {'offset': 0, 'length': 100});
    await Future<void>.delayed(const Duration(milliseconds: 160));
    await flush();
    // Answered as a plain failure well before the relay's 60 s limit.
    expect(socket.response(1), {
      'type': 'drive.response',
      'id': 1,
      'ok': false,
      'error': 'drive_io_failed',
    });
    expect(
      drive.closed,
      isFalse,
      reason: 'one hung folder must not end the pair',
    );
    expect(
      drive.shares.single.offline,
      isFalse,
      reason: 'a slow read (a OneDrive download) is not an unplugged disk',
    );
    expect(
      drive.active,
      1,
      reason: 'the unanswered native action still owns its slot',
    );
    request(2, 'stat', share, 'again');
    await Future<void>.delayed(const Duration(milliseconds: 160));
    await flush();
    expect(socket.response(2)['error'], 'drive_io_failed');
    expect(drive.shares.single.offline, isTrue);
    expect(drive.closed, isFalse);
    expect(drive.active, 2);
    // Later requests for that folder are refused at once, not queued behind it.
    files.gate = null;
    files.calls.clear();
    request(3, 'stat', share, 'f');
    await flush();
    expect(socket.response(3)['error'], 'drive_not_found');
    expect(files.calls.where((call) => call.startsWith('stat')), isEmpty);
    gate.complete();
    await flush();
    expect(drive.active, 0, reason: 'real completion returns both slots');
    for (final id in [1, 2]) {
      expect(socket.sent.where((value) => value['id'] == id), hasLength(1));
    }
  });

  // OneDrive fetches an online-only file when it is read, which can take
  // minutes. The program that reads it gives up; the folder goes on.
  test('eight reads of one slow file at once do not make its folder offline', () async {
    requestDeadline = const Duration(milliseconds: 60);
    files.workers = driveWorkers;
    final drive = await sharing();
    final share = idOf(drive);
    final fetching = files.slow['online.bin'] = Completer<void>();
    void read(int id, String path) => request(id, 'read', share, path, {
      'offset': (id - 1) * 262144,
      'length': 262144,
    });
    for (var id = 1; id <= 8; id++) {
      read(id, 'online.bin');
    }
    await Future<void>.delayed(const Duration(milliseconds: 160));
    await flush();
    for (var id = 1; id <= 8; id++) {
      expect(socket.response(id)['error'], 'drive_io_failed');
    }
    expect(drive.shares.single.offline, isFalse);
    expect(drive.shares.single.stalls, 1);
    // Those that had not begun gave their places back. The others still wait
    // for the file, and leave a worker to everything else in the folder.
    expect(drive.active, driveWorkers - 1);
    request(9, 'stat', share, 'online.bin');
    await flush();
    request(10, 'list', share, '', {'cursor': 0});
    await flush();
    request(11, 'delete', share, 'other.txt');
    await flush();
    for (final id in [9, 10, 11]) {
      expect(socket.response(id)['ok'], isTrue, reason: 'call $id');
    }
    // Asked for again and again it is still one file.
    for (var id = 12; id <= 14; id++) {
      read(id, 'online.bin');
      await Future<void>.delayed(const Duration(milliseconds: 90));
      await flush();
      expect(socket.response(id)['error'], 'drive_io_failed');
      expect(drive.shares.single.offline, isFalse);
    }
    expect(
      files.calls.where((call) => call.startsWith('read ')),
      hasLength(driveWorkers - 1),
      reason: 'a read that was answered as failed never runs',
    );
    fetching.complete();
    await flush();
    expect(drive.active, 0);
    request(15, 'read', share, 'online.bin', {'offset': 0, 'length': 5});
    await flush();
    expect(socket.binary, hasLength(1));
  });

  for (final several in [false, true]) {
    test('while one file is slow the rest of its folder answers'
        '${several ? ', with another folder shared' : ''}', () async {
      files.workers = driveWorkers;
      final drive = await started(
        remembered: [
          const DriveFolder(path: r'C:\Data', label: 'Data'),
          if (several) const DriveFolder(path: r'C:\More', label: 'More'),
        ],
      );
      final share = drive.shares.first.id;
      final fetching = files.slow['online.bin'] = Completer<void>();
      for (var id = 1; id <= 6; id++) {
        request(id, 'read', share, 'online.bin', {'offset': 0, 'length': 5});
      }
      await flush();
      request(7, 'stat', share, 'a.txt');
      await flush();
      request(8, 'list', share, '', {'cursor': 0});
      await flush();
      expect(socket.response(7)['ok'], isTrue);
      expect(socket.response(8)['ok'], isTrue);
      socket.incoming.add(
        writeFrame(9, {
          'op': 'write',
          'share': share,
          'path': 'b.txt',
          'offset': 0,
          'truncate': true,
        }, [1]),
      );
      await flush();
      expect(socket.response(9)['ok'], isTrue);
      if (several) {
        request(10, 'stat', drive.shares.last.id, 'c.txt');
        await flush();
        expect(socket.response(10)['ok'], isTrue);
      }
      expect(socket.binary, isEmpty);
      fetching.complete();
      await flush();
      expect(socket.binary, hasLength(6));
      expect(drive.active, 0);
      expect(files.workers, driveWorkers);
    });
  }

  // The first requests that run out of time may all be for one file.
  for (final (op, path) in [
    ('stat', 'a.bin'),
    ('list', ''),
    ('read', 'b.bin'),
  ]) {
    test('a folder that hangs is offline once a $op of "$path" runs out of time as well', () async {
      requestDeadline = const Duration(milliseconds: 60);
      files.workers = driveWorkers;
      final drive = await sharing();
      final share = idOf(drive);
      final gate = files.gate = Completer<void>();
      for (var id = 1; id <= 5; id++) {
        request(id, 'read', share, 'a.bin', {'offset': 0, 'length': 5});
      }
      await Future<void>.delayed(const Duration(milliseconds: 160));
      await flush();
      expect(drive.shares.single.offline, isFalse);
      request(6, op, share, path, {
        if (op == 'list') 'cursor': 0,
        if (op == 'read') ...{'offset': 0, 'length': 5},
      });
      await Future<void>.delayed(const Duration(milliseconds: 160));
      await flush();
      expect(socket.response(6)['error'], 'drive_io_failed');
      expect(drive.shares.single.offline, isTrue);
      gate.complete();
      await flush();
      expect(drive.active, 0);
    });
  }

  test('a hung folder leaves one of the PC\'s workers to another shared folder, which keeps answering', () async {
    requestDeadline = const Duration(milliseconds: 200);
    final drive = await started(
      remembered: const [
        DriveFolder(path: r'\\nas\share', label: 'NAS'),
        DriveFolder(path: r'C:\Data', label: 'Data'),
      ],
    );
    final hung = drive.shares[0].id, healthy = drive.shares[1].id;
    final gate = files.gates[hung] = Completer<void>();
    files.workers = driveWorkers;
    for (var id = 1; id <= 4; id++) {
      request(id, 'stat', hung, 'f$id');
    }
    request(5, 'stat', healthy, 'ok');
    await flush();
    List<String> begun(String share) =>
        files.calls.where((call) => call.startsWith('stat $share ')).toList();
    final three = [for (var id = 1; id <= 3; id++) 'stat $hung f$id'];
    expect(begun(hung), three);
    expect(socket.response(5)['ok'], isTrue, reason: 'the other folder is not behind the hung one');
    await Future<void>.delayed(const Duration(milliseconds: 400));
    await flush();
    for (var id = 1; id <= 4; id++) {
      expect(socket.response(id)['error'], 'drive_io_failed', reason: 'call $id');
    }
    expect(drive.shares[1].offline, isFalse);
    request(6, 'stat', healthy, 'still');
    await flush();
    expect(socket.response(6)['ok'], isTrue);
    // The folder answers again: the waiting call was already answered as
    // failed and never runs.
    gate.complete();
    await flush();
    expect(begun(hung), three);
    expect(drive.active, 0);
    for (var id = 1; id <= 6; id++) {
      expect(socket.sent.where((value) => value['id'] == id), hasLength(1), reason: 'call $id');
    }
  });

  // The folder query takes one of the PC's workers as well, and on a hung
  // network share it hangs too: it counts as one of the folder's turns, so
  // the other folders keep the last worker.
  test('the folder check does not take the last worker for a hung folder', () async {
    final drive = await started(
      remembered: const [
        DriveFolder(path: r'\\nas\share', label: 'NAS'),
        DriveFolder(path: r'C:\Data', label: 'Data'),
      ],
    );
    final hung = drive.shares[0].id, healthy = drive.shares[1].id;
    final gate = files.gates[hung] = Completer<void>();
    final held = files.statusGates[hung] = Completer<void>();
    addTearDown(() {
      if (!gate.isCompleted) gate.complete();
      if (!held.isCompleted) held.complete();
    });
    for (var id = 1; id <= drivePerFolderRunning; id++) {
      request(id, 'stat', hung, 'f$id');
    }
    await flush();
    files.statusCalls.clear();
    unawaited(drive.checkFolders());
    await flush();
    expect(
      files.statusCalls,
      isNot(contains(hung)),
      reason: 'its calls hold all of its turns',
    );
    expect(files.statusCalls, contains(healthy), reason: 'not behind the hung folder');
    // The folder answers again: the next check asks it.
    gate.complete();
    held.complete();
    await flush();
    files.statusCalls.clear();
    await drive.checkFolders();
    expect(files.statusCalls, [hung, healthy]);
  });

  test('a folder query in progress is one of the folder\'s turns', () async {
    final drive = await started(
      remembered: const [
        DriveFolder(path: r'\\nas\share', label: 'NAS'),
        DriveFolder(path: r'C:\Data', label: 'Data'),
      ],
    );
    final hung = drive.shares[0].id, healthy = drive.shares[1].id;
    final gate = files.gates[hung] = Completer<void>();
    final held = files.statusGates[hung] = Completer<void>();
    addTearDown(() {
      if (!gate.isCompleted) gate.complete();
      if (!held.isCompleted) held.complete();
    });
    request(1, 'stat', hung, 'f1');
    request(2, 'stat', hung, 'f2');
    await flush();
    final check = drive.checkFolders();
    await flush();
    expect(files.statusCalls, [hung]);
    request(3, 'stat', hung, 'f3');
    request(4, 'stat', healthy, 'ok');
    await flush();
    List<String> begun(String share) =>
        files.calls.where((call) => call.startsWith('stat $share ')).toList();
    expect(begun(hung), ['stat $hung f1', 'stat $hung f2'], reason: 'the query holds the third turn');
    expect(socket.response(4)['ok'], isTrue);
    held.complete();
    await check;
    await flush();
    expect(begun(hung), ['stat $hung f1', 'stat $hung f2', 'stat $hung f3']);
    gate.complete();
    await flush();
    expect(drive.active, 0);
  });

  test('a single shared folder keeps every admitted call running at once', () async {
    final drive = await sharing();
    final share = idOf(drive);
    final gate = files.gates[share] = Completer<void>();
    for (var id = 1; id <= 4; id++) {
      request(id, 'stat', share, 'f$id');
    }
    await flush();
    expect(files.calls.where((call) => call.startsWith('stat $share ')), hasLength(4));
    gate.complete();
    await flush();
    expect(drive.active, 0);
  });

  test('calls waiting for a folder\'s turn never run once the session closes', () async {
    final drive = await started(
      remembered: const [
        DriveFolder(path: r'\\nas\share', label: 'NAS'),
        DriveFolder(path: r'C:\Data', label: 'Data'),
      ],
    );
    final hung = drive.shares[0].id;
    final gate = files.gates[hung] = Completer<void>();
    for (var id = 1; id <= 5; id++) {
      request(id, 'stat', hung, 'f$id');
    }
    await flush();
    await drive.close();
    gate.complete();
    await flush();
    expect(
      files.calls.where((call) => call.contains(' $hung ')),
      hasLength(drivePerFolderRunning),
    );
  });

  test(
    'one slow request followed by a fast one does not count as a stall',
    () async {
      requestDeadline = const Duration(milliseconds: 60);
      final drive = await sharing();
      final share = idOf(drive);
      final gate = files.gate = Completer<void>();
      request(1, 'stat', share, 'slow');
      await Future<void>.delayed(const Duration(milliseconds: 160));
      gate.complete();
      files.gate = null;
      await flush();
      request(2, 'stat', share, 'fast');
      await flush();
      expect(socket.response(2)['ok'], isTrue);
      request(3, 'stat', share, 'fast-again');
      await flush();
      expect(socket.response(3)['ok'], isTrue);
      files.gate = Completer<void>();
      request(4, 'stat', share, 'slow-again');
      await Future<void>.delayed(const Duration(milliseconds: 160));
      expect(
        drive.shares.single.offline,
        isFalse,
        reason: 'the success in between reset the count',
      );
    },
  );

  test('a folder with more entries than the protocol carries is flagged, and only then', () async {
    final drive = await sharing();
    final share = idOf(drive);
    files.listing = [
      for (var i = 0; i < 100; i++) DriveEntry(name: 'f$i', dir: false),
    ];
    request(1, 'list', share, '', {'cursor': 0});
    await flush();
    expect(drive.listingTruncated, isFalse);
    files.listing = [
      for (var i = 0; i < driveMaxListEntries; i++)
        DriveEntry(name: 'f$i', dir: false),
    ];
    request(2, 'list', share, '', {'cursor': 0});
    await flush();
    expect(drive.listingTruncated, isTrue);
    expect(socket.response(2)['ok'], isTrue);
  });

  test('the late result of a request already answered is dropped', () async {
    requestDeadline = const Duration(milliseconds: 60);
    final drive = await sharing();
    final share = idOf(drive);
    final gate = files.gate = Completer<void>();
    request(7, 'read', share, 'big.bin', {'offset': 0, 'length': 5});
    await Future<void>.delayed(const Duration(milliseconds: 160));
    final before = socket.sent.length + socket.binary.length;
    gate.complete();
    await flush();
    expect(
      socket.sent.length + socket.binary.length,
      before,
      reason: 'the id is answered exactly once',
    );
    expect(socket.binary, isEmpty, reason: 'no late read data frame');
    expect(drive.closed, isFalse);
  });

  test('a folder whose device is gone is offline, answers not found and returns on retry', () async {
    final drive = await sharing();
    final share = idOf(drive);
    files.offline.add(share);
    await drive.checkFolders();
    expect(drive.shares.single.offline, isTrue);
    request(1, 'stat', share, '');
    await flush();
    expect(socket.response(1)['error'], 'drive_not_found');
    // Still unplugged: the retry keeps the drive in the VM and says why.
    files.failOpen[r'C:\Data'] = 'drive_not_found';
    expect(await drive.retry(share), 'drive_not_found');
    expect(drive.shares.single.offline, isTrue);
    expect(drive.shares.single.offered, isTrue);
    // Plugged in again: opened anew, the VM's requests work.
    files.failOpen.remove(r'C:\Data');
    files.offline.remove(share);
    expect(await drive.retry(share), isNull);
    expect(drive.shares.single.offline, isFalse);
    request(2, 'stat', share, 'a.txt');
    await flush();
    expect(socket.response(2)['ok'], isTrue);
  });

  test(
    'a folder that answers again is online without a retry when it only hung',
    () async {
      final drive = await sharing();
      final share = idOf(drive);
      files.offline.add(share);
      await drive.checkFolders();
      expect(drive.shares.single.offline, isTrue);
      files.offline.remove(share);
      await drive.checkFolders();
      expect(drive.shares.single.offline, isFalse);
    },
  );

  // A drive the desktop has mapped, so that a letter could be lost.
  Future<void> mapped(DriveSession drive) async {
    socket.emit({
      'type': 'drive.mounted',
      'shares': [
        for (final (index, share) in drive.shares.indexed)
          {'id': share.id, 'state': 'mapped', 'letter': 'ZYXW'[index]},
      ],
    });
    await flush();
  }

  test(
    '다시 시도 before the disk is back lets go of nothing: the folder is back by itself',
    () async {
      final drive = await sharing();
      final share = idOf(drive);
      await mapped(drive);
      files.offline.add(share);
      await drive.checkFolders();
      files.failOpen[r'C:\Data'] = 'drive_not_found';
      expect(await drive.retry(share), 'drive_not_found');
      expect(files.closed, isNot(contains(share)));
      expect(files.opened.keys, [share], reason: 'the trial left nothing open');
      expect(drive.shares.single.offline, isTrue);
      expect(drive.shares.single.offered, isTrue);
      expect(drive.shares.single.letter, 'Z');
      // The stick is in again and nobody presses anything.
      files.offline.remove(share);
      await drive.checkFolders();
      expect(drive.shares.single.offline, isFalse);
      expect(drive.shares.single.letter, 'Z');
      request(1, 'stat', share, 'a.txt');
      await flush();
      expect(socket.response(1)['ok'], isTrue);
    },
  );

  test('a folder that is back by itself while 다시 시도 tries stays as it is', () async {
    final drive = await sharing();
    final share = idOf(drive);
    files.offline.add(share);
    await drive.checkFolders();
    final gate = files.openGate = Completer<void>();
    final retry = drive.retry(share);
    await flush();
    files.offline.remove(share);
    await drive.checkFolders();
    expect(drive.shares.single.offline, isFalse);
    gate.complete();
    expect(await retry, isNull);
    expect(files.closed, isNot(contains(share)));
    expect(files.opened.keys, [share]);
    // Gone once more between the trial and the opening itself: the desktop
    // keeps the drive, and its letter is still said.
    await mapped(drive);
    files.offline.add(share);
    await drive.checkFolders();
    files.failOpen[share] = 'drive_not_found';
    expect(await drive.retry(share), 'drive_not_found');
    expect(drive.shares.single.offline, isTrue);
    expect(drive.shares.single.state, DriveShareState.mapped);
    expect(drive.shares.single.letter, 'Z');
  });

  // Three folders, two of them on one disk.
  Future<(DriveSession, String, String, String)> disks() async {
    final drive = await started(
      remembered: const [
        DriveFolder(path: r'E:\Photos', label: 'Photos'),
        DriveFolder(path: r'e:\Work\2026', label: '2026'),
        DriveFolder(path: r'\\files.example\team\plan', label: 'plan'),
      ],
    );
    final [photos, work, plan] = [for (final share in drive.shares) share.id];
    return (drive, photos, work, plan);
  }

  test('a disk that goes away is said once with its folders, and once when it is back', () async {
    final (drive, photos, work, _) = await disks();
    files.offline.addAll([photos, work]);
    await drive.checkFolders();
    // The panel has it at once. A line is for a folder that stays away.
    expect([for (final share in drive.shares) share.offline], [
      true,
      true,
      false,
    ]);
    expect(drive.awayCount, 0);
    await drive.checkFolders();
    expect(drive.awayCount, 1);
    expect(drive.lastAway, ['Photos', '2026']);
    await drive.checkFolders();
    expect(drive.awayCount, 1);
    expect(drive.backCount, 0);
    files.offline.clear();
    await drive.checkFolders();
    expect(drive.backCount, 1);
    expect(drive.lastBack, ['Photos', '2026']);
    expect(drive.shares.any((share) => share.offline), isFalse);
    // The next time it is pulled is said again.
    files.offline.addAll([photos, work]);
    await drive.checkFolders();
    await drive.checkFolders();
    expect((drive.awayCount, drive.backCount), (2, 1));
  });

  test('folders of one disk that are missed one after the other are one line', () async {
    final (drive, photos, work, _) = await disks();
    files.offline.add(photos);
    await drive.checkFolders();
    files.offline.add(work);
    await drive.checkFolders();
    expect(drive.awayCount, 1);
    expect(drive.lastAway, ['Photos', '2026']);
    await drive.checkFolders();
    expect(drive.awayCount, 1);
    files.offline.remove(work);
    await drive.checkFolders();
    expect(drive.backCount, 1);
    expect(drive.lastBack, ['2026']);
    files.offline.remove(photos);
    await drive.checkFolders();
    expect(drive.backCount, 1);
    expect(drive.shares.any((share) => share.offline), isFalse);
  });

  test('a folder that is not on its disk any more does not hide the disk going away again', () async {
    final (drive, photos, work, _) = await disks();
    files.offline.addAll([photos, work]);
    await drive.checkFolders();
    await drive.checkFolders();
    files.offline.remove(work);
    await drive.checkFolders();
    expect((drive.awayCount, drive.backCount), (1, 1));
    await drive.checkFolders();
    expect(drive.awayCount, 1);
    files.offline.add(work);
    await drive.checkFolders();
    await drive.checkFolders();
    expect(drive.awayCount, 2);
    expect(drive.lastAway, ['Photos', '2026']);
  });

  test('two disks in one look are one line, and each is said when it is back', () async {
    final (drive, photos, work, plan) = await disks();
    files.offline.addAll([photos, work, plan]);
    await drive.checkFolders();
    await drive.checkFolders();
    expect(drive.awayCount, 1);
    expect(drive.lastAway, ['Photos', '2026', 'plan']);
    files.offline.remove(plan);
    await drive.checkFolders();
    expect(drive.lastBack, ['plan']);
    files.offline.clear();
    await drive.checkFolders();
    expect(drive.backCount, 2);
    expect(drive.lastBack, ['Photos', '2026']);
  });

  test('a stutter, a deleted folder and the person\'s own 다시 시도 are not said', () async {
    final (drive, photos, work, plan) = await disks();
    files.offline.add(plan);
    await drive.checkFolders();
    files.offline.remove(plan);
    await drive.checkFolders();
    expect((drive.awayCount, drive.backCount), (0, 0));
    // A phone finds a deleted folder away at one look and gone at the next.
    files.offline.add(plan);
    await drive.checkFolders();
    files.offline.remove(plan);
    files.deleted.add(plan);
    await drive.checkFolders();
    expect((drive.awayCount, drive.goneCount), (0, 1));
    // Pressed by the person, who sees the row change.
    files.offline.addAll([photos, work]);
    await drive.checkFolders();
    await drive.checkFolders();
    expect(drive.awayCount, 1);
    files.offline.clear();
    expect(await drive.retry(photos), isNull);
    expect(await drive.retry(work), isNull);
    await drive.checkFolders();
    expect((drive.awayCount, drive.backCount), (1, 0));
    files.offline.add(photos);
    await drive.checkFolders();
    await drive.checkFolders();
    expect(drive.awayCount, 2);
    expect(drive.lastAway, ['Photos']);
  });

  test('what a folder is on: a drive, a server, a memory card, an app', () {
    for (final (path, disk) in [
      (r'E:\Photos', 'e:'),
      ('e:/Work/2026', 'e:'),
      (r'E:\', 'e:'),
      (r'\\Files.example\team\plan', r'\\files.example'),
      (r'\\files.example\other', r'\\files.example'),
      ('/storage/0A1B-2C3D/DCIM', '/storage/0a1b-2c3d'),
      ('/storage/emulated/0/Documents', '/storage/emulated'),
      ('content://com.example.docs/tree/a%3Ab', 'content://com.example.docs'),
      ('Photos', 'Photos'),
    ]) {
      expect(driveDisk(path), disk, reason: path);
    }
  });

  test('risky folders are named before they are shared', () {
    const env = {
      'SystemRoot': r'C:\Windows',
      'ProgramFiles': r'C:\Program Files',
      'ProgramData': r'C:\ProgramData',
      'SystemDrive': 'C:',
      'USERPROFILE': r'C:\Users\me',
    };
    DriveRisk risk(String path) => driveRiskOf(path, environment: env);
    expect(risk(r'D:\'), DriveRisk.driveRoot);
    expect(risk('d:'), DriveRisk.driveRoot);
    expect(risk(r'C:\'), DriveRisk.driveRoot);
    expect(risk(r'C:\Windows'), DriveRisk.system);
    expect(risk(r'c:\windows\system32\'), DriveRisk.system);
    expect(risk(r'C:\Program Files\App'), DriveRisk.system);
    expect(risk(r'C:\ProgramData'), DriveRisk.system);
    expect(risk(r'C:\Users'), DriveRisk.system);
    expect(risk(r'C:\Users\me'), DriveRisk.profile);
    expect(risk(r'C:\Users\me\AppData\Roaming'), DriveRisk.profile);
    expect(risk(r'\\server\share\team'), DriveRisk.network);
    expect(risk(r'\\?\UNC\server\share'), DriveRisk.network);
    expect(risk(r'C:\Users\me\Documents'), DriveRisk.none);
    expect(risk(r'D:\Work\한글 폴더'), DriveRisk.none);
    expect(
      risk(r'C:\WindowsApps'),
      DriveRisk.none,
      reason: 'prefix is not a parent',
    );
    for (final value in DriveRisk.values) {
      expect(driveRiskMessage(value) == null, value == DriveRisk.none);
    }
  });

  test('every code the user can meet says what to do next', () {
    for (final code in [
      'drive_not_found',
      'drive_denied',
      'drive_user_unavailable',
      'drive_webclient_unavailable',
      'drive_letter_unavailable',
      'no_interactive_session',
      'drive_unavailable',
    ]) {
      expect(driveMessage(code), isNot(driveMessage('unknown')), reason: code);
      expect(driveMessage(code).length, greaterThan(20), reason: code);
    }
    expect(driveMessage('drive_not_found'), contains('USB'));
    expect(driveMessage('drive_webclient_unavailable'), contains('WebClient'));
  });

  test('rules mirror the broker: names, paths and labels', () {
    for (final name in [
      'a',
      'Documents',
      '한글 폴더',
      'x' * 255,
      '😀',
      'COM0',
      'CONSOLE',
      '.hidden',
    ]) {
      expect(driveSafeName(name), isTrue, reason: name);
    }
    for (final name in [
      '',
      '.',
      '..',
      'a.',
      'a ',
      'a/b',
      r'a\b',
      'C:',
      'a*',
      'x' * 256,
      'CON',
      'con.txt',
      'NUL.tar.gz',
      'COM1',
      'lpt9.log',
      'COM¹',
      r'CONIN$',
      'AUX .txt',
      '\ud800',
      'a\u0001',
    ]) {
      expect(driveSafeName(name), isFalse, reason: name);
    }
    for (final path in ['', 'a', 'a/b/c', List.filled(64, 'd').join('/')]) {
      expect(driveSafePath(path), isTrue, reason: path);
    }
    for (final path in [
      '/',
      '/a',
      'a/',
      'a//b',
      '..',
      'a/../b',
      r'a\b',
      'C:/x',
      List.filled(65, 'd').join('/'),
      List.filled(5, 'y' * 250).join('/'),
      null,
      3,
    ]) {
      expect(driveSafePath(path), isFalse, reason: '$path');
    }
    expect(driveLabelFor(r'C:\Users\me\Documents'), 'Documents');
    expect(driveLabelFor(r'D:\'), 'D');
    expect(driveLabelFor(r'C:\x', 'Pictures'), 'Pictures');
    expect(driveLabelFor(r'\\server\share\team'), 'team');
    expect(driveLabelFor(r'C:\' + 'n' * 100).length, driveMaxLabel);
    expect(driveLabelFor(r'C:\CON'), '폴더');
  });

  test(
    'ready is exact; nothing is sent before it; the empty list follows',
    () async {
      final drive = session();
      await drive.start();
      expect(socket.sent, isEmpty, reason: 'nothing before drive.ready');
      socket.emit(ready);
      await flush();
      expect(drive.ready, isTrue);
      expect(socket.lastOf('drive.shares'), {
        'type': 'drive.shares',
        'shares': [],
      });
      expect(
        log.entries.any(
          (e) => e.event == LogEvent.drive && e.values['stage'] == 1,
        ),
        isTrue,
      );
    },
  );

  for (final (name, value) in [
    ('another session', {...ready, 'sessionId': 'other'}),
    ('another protocol', {...ready, 'protocol': 'drive-v2'}),
    (
      'other limits',
      {
        ...ready,
        'limits': {...ready['limits'] as Map, 'chunkBytes': 1 << 20},
      },
    ),
    ('an extra field', {...ready, 'extra': true}),
    ('a revision this app did not name', {...ready, 'fsRevision': 3}),
    ('a revision of 1', {...ready, 'fsRevision': 1}),
  ]) {
    test('a ready with $name ends sharing', () async {
      fs = true;
      final drive = session();
      await drive.start();
      socket.emit(value);
      await flush();
      expect(drive.closed, isTrue);
      expect(drive.error, 'drive_invalid_message');
      expect(socket.wasClosed, isTrue);
    });
  }

  test(
    'a URL other than this session\'s drive socket is never dialed',
    () async {
      for (final url in [
        Uri.parse('wss://fixture.invalid/api/v1/sessions/other/drive'),
        Uri.parse('ws://fixture.invalid/api/v1/sessions/$sessionId/drive'),
        Uri.parse('wss://fixture.invalid/api/v1/sessions/$sessionId/drive?x=1'),
      ]) {
        final drive = session(url: url);
        await drive.start();
        expect(drive.error, 'drive_invalid_url');
      }
      expect(dials, 0);
    },
  );

  test('no ready in time ends sharing', () async {
    final drive = session(readyTimeout: const Duration(milliseconds: 20));
    await drive.start();
    await Future<void>.delayed(const Duration(milliseconds: 60));
    expect(drive.error, 'drive_pair_timeout');
  });

  test(
    'legacy remembered folders never open or reappear on a new connection',
    () async {
      files.failOpen[r'C:\Gone'] = 'drive_not_found';
      final drive = await started(
        legacyFolders: const [
          DriveFolder(path: r'C:\Data', label: 'Data'),
          DriveFolder(path: r'C:\Gone', label: 'Gone', readOnly: true),
        ],
      );
      expect(drive.shares, isEmpty);
      expect(files.opened, isEmpty);
      expect(socket.lastOf('drive.shares')['shares'], isEmpty);
      expect(await memory.load('https://fixture.invalid', 'pve-149'), isEmpty);
      files.pick = const DrivePick(r'C:\Data', 'Data');
      expect(await drive.addFolder(), isNull);
      final id = drive.shares.single.id;
      expect(files.opened.keys, [id]);
      expect(await memory.load('https://fixture.invalid', 'pve-149'), isEmpty);
      await drive.close();
      expect(drive.shares, isEmpty);
      expect(files.closed, contains(id));
      expect(files.opened, isEmpty);
    },
  );

  test('a malformed drive.mounted ends sharing', () async {
    final drive = await sharing();
    socket.emit({
      'type': 'drive.mounted',
      'shares': [
        {'id': idOf(drive), 'state': 'mapped', 'letter': 'C'},
      ],
    });
    await flush();
    expect(drive.error, 'drive_invalid_message');
  });

  test(
    'stat, read (binary), list, create, rename, delete and touch are served',
    () async {
      final drive = await sharing();
      final share = idOf(drive);
      request(1, 'stat', share, '');
      await flush();
      expect(socket.response(1), {
        'type': 'drive.response',
        'id': 1,
        'ok': true,
        'entry': {
          'name': '',
          'dir': true,
          'size': 0,
          'modified': 5,
          'created': 4,
          'readOnly': false,
          'space': {'free': 10, 'total': 20},
        },
      });
      request(2, 'stat', share, 'docs/a.txt');
      await flush();
      expect((socket.response(2)['entry'] as Map)['name'], 'a.txt');
      expect(
        (socket.response(2)['entry'] as Map).containsKey('space'),
        isFalse,
      );

      request(3, 'read', share, 'docs/a.txt', {'offset': 6, 'length': 100});
      await flush();
      final frame = socket.binary.single;
      expect(frame[0], 1);
      expect(ByteData.sublistView(frame).getUint32(1, Endian.little), 3);
      expect(utf8.decode(frame.sublist(5)), 'world');

      request(4, 'create', share, 'new', {'dir': true, 'truncate': false});
      request(5, 'rename', share, 'new', {'to': 'old', 'replace': false});
      request(6, 'touch', share, 'docs/a.txt', {'modified': 1700000000000});
      request(7, 'delete', share, 'old');
      await flush();
      for (final id in [4, 5, 6, 7]) {
        expect(socket.response(id), {
          'type': 'drive.response',
          'id': id,
          'ok': true,
        });
      }
      expect(
        files.calls,
        containsAll([
          'create $share new true false',
          'rename $share new old false',
          'touch $share docs/a.txt 1700000000000',
          'delete $share old',
        ]),
      );
      expect(drive.requests, 7);
      expect(drive.failedRequests, 0);
    },
  );

  test('writes arrive as one binary message: header + data', () async {
    final drive = await sharing();
    final share = idOf(drive);
    socket.incoming.add(
      writeFrame(
        9,
        {
          'op': 'write',
          'share': share,
          'path': 'f.bin',
          'offset': 0,
          'truncate': true,
        },
        [1, 2, 3],
      ),
    );
    await flush();
    expect(files.writes.single.path, 'f.bin');
    expect(files.writes.single.data, [1, 2, 3]);
    expect(files.writes.single.truncate, isTrue);
    expect(socket.response(9)['ok'], isTrue);
    socket.incoming.add(
      writeFrame(
        10,
        {
          'op': 'write',
          'share': share,
          'path': 'f.bin',
          'offset': 3,
          'truncate': false,
        },
        [4],
      ),
    );
    await flush();
    expect(files.writes.last.offset, 3);
    // Refused before any file access.
    socket.incoming.add(
      writeFrame(
        11,
        {
          'op': 'write',
          'share': share,
          'path': '../x',
          'offset': 0,
          'truncate': true,
        },
        [1],
      ),
    );
    socket.incoming.add(
      writeFrame(
        12,
        {
          'op': 'write',
          'share': 'nope',
          'path': 'x',
          'offset': 0,
          'truncate': true,
        },
        [1],
      ),
    );
    await flush();
    expect(socket.response(11)['error'], 'drive_invalid_path');
    expect(socket.response(12)['error'], 'drive_share_unknown');
    expect(files.writes, hasLength(2));
    // A frame that is not a write ends sharing.
    socket.incoming.add(Uint8List.fromList([1, 0, 0, 0, 1]));
    await flush();
    expect(drive.error, 'drive_invalid_message');
  });

  test(
    'a read-only share refuses every change, here as on the relay',
    () async {
      final drive = await sharing(readOnly: true);
      final share = idOf(drive);
      expect(files.opened[share]!.readOnly, isTrue);
      request(1, 'create', share, 'x', {'dir': false, 'truncate': true});
      request(2, 'rename', share, 'a', {'to': 'b', 'replace': true});
      request(3, 'delete', share, 'a');
      request(4, 'touch', share, 'a', {'modified': 0});
      socket.incoming.add(
        writeFrame(
          5,
          {
            'op': 'write',
            'share': share,
            'path': 'a',
            'offset': 0,
            'truncate': true,
          },
          [1],
        ),
      );
      request(6, 'read', share, 'a', {'offset': 0, 'length': 5});
      await flush();
      for (final id in [1, 2, 3, 4, 5]) {
        expect(socket.response(id)['error'], 'drive_read_only', reason: '$id');
      }
      expect(socket.binary, hasLength(1), reason: 'reads still work');
      expect(files.calls, ['read $share a 0 5']);
    },
  );

  test(
    'refusals: unknown share, invalid path, file errors with fixed codes',
    () async {
      final drive = await sharing();
      final share = idOf(drive);
      request(1, 'stat', 'other', '');
      request(2, 'stat', share, '../secret');
      request(3, 'stat', share, r'a\b');
      request(4, 'rename', share, 'a', {'to': 'a', 'replace': false});
      request(5, 'read', share, 'a', {
        'offset': 0,
        'length': driveChunkBytes + 1,
      });
      await flush();
      expect(socket.response(1)['error'], 'drive_share_unknown');
      for (final id in [2, 3, 4, 5]) {
        expect(
          socket.response(id)['error'],
          'drive_invalid_path',
          reason: '$id',
        );
      }
      expect(files.calls, isEmpty);
      files.failure = const DriveFileException('drive_not_found');
      request(6, 'stat', share, 'gone.txt');
      await flush();
      expect(socket.response(6), {
        'type': 'drive.response',
        'id': 6,
        'ok': false,
        'error': 'drive_not_found',
      });
      files.failure = const DriveFileException('drive_user_unavailable');
      request(7, 'stat', share, 'a');
      await flush();
      expect(
        socket.response(7)['error'],
        'drive_denied',
        reason: 'a local-only code never reaches the VM',
      );
      files.failure = const DriveFileException('C:\\private\\path');
      request(8, 'stat', share, 'a');
      await flush();
      expect(socket.response(8)['error'], 'drive_io_failed');
      expect(drive.failedRequests, 8);
      // A request without a valid id or op ends sharing.
      socket.emit({
        'type': 'drive.request',
        'op': 'stat',
        'share': share,
        'path': '',
      });
      await flush();
      expect(drive.error, 'drive_invalid_message');
    },
  );

  test('listing: snapshot at cursor 0, pages of <= 256 entries and <= 60,000 bytes, unsafe names left out', () async {
    final drive = await sharing();
    final share = idOf(drive);
    files.listing = [
      for (var i = 0; i < 600; i++)
        DriveEntry(name: 'f$i.txt', dir: false, size: i),
      const DriveEntry(name: 'CON', dir: false),
      const DriveEntry(name: 'bad.', dir: false),
      const DriveEntry(name: 'sub', dir: true, size: 99),
    ];
    request(1, 'list', share, '', {'cursor': 0});
    await flush();
    final first = socket.response(1);
    expect((first['entries'] as List).length, 256);
    expect(first['next'], 256);
    files.listing = const []; // later pages come from the snapshot
    request(2, 'list', share, '', {'cursor': 256});
    request(3, 'list', share, '', {'cursor': 512});
    await flush();
    expect(socket.response(2)['next'], 512);
    final last = socket.response(3);
    expect((last['entries'] as List).length, 89);
    expect(last.containsKey('next'), isFalse);
    final names = [
      for (final page in [first, socket.response(2), last])
        for (final entry in page['entries'] as List) (entry as Map)['name'],
    ];
    expect(names, isNot(contains('CON')));
    expect(names, isNot(contains('bad.')));
    expect(names.last, 'sub');
    expect(
      ((last['entries'] as List).last as Map)['size'],
      0,
      reason: 'folders have no size',
    );
    expect(files.calls.where((c) => c.startsWith('list')).length, 1);

    // Long names: a page stops before 60,000 bytes.
    files.listing = [
      for (var i = 0; i < 256; i++)
        DriveEntry(name: '${'가' * 240}$i', dir: false, size: 1 << 40),
    ];
    request(4, 'list', share, 'docs', {'cursor': 0});
    await flush();
    final page = socket.response(4);
    expect((page['entries'] as List).length, lessThan(256));
    expect(page['next'], (page['entries'] as List).length);
    expect(socket.sizes.every((size) => size <= driveJsonLimit), isTrue);
  });

  test(
    'adding, read-only and removing update only the current session',
    () async {
      final drive = await started();
      files.pick = const DrivePick(r'C:\Users\me\Documents', 'Documents');
      expect(await drive.addFolder(), isNull);
      final share = drive.shares.single;
      expect(share.label, 'Documents');
      expect(socket.lastOf('drive.shares')['shares'], [
        {'id': share.id, 'name': 'Documents', 'readOnly': false},
      ]);
      expect(await memory.load('https://fixture.invalid', 'pve-149'), isEmpty);
      // The same folder again, a cancelled picker, a folder that cannot be shared.
      files.pick = const DrivePick(r'c:\users\me\documents\', 'Documents');
      expect(await drive.addFolder(), 'drive_exists');
      files.pick = null;
      expect(await drive.addFolder(), isNull);
      files.pick = const DrivePick(r'C:\Locked', 'Locked');
      files.failOpen[r'C:\Locked'] = 'drive_denied';
      expect(await drive.addFolder(), 'drive_denied');
      expect(drive.shares, hasLength(1), reason: 'not added, not remembered');

      await drive.setReadOnly(share.id, true);
      expect(files.opened[share.id]!.readOnly, isTrue);
      expect(
        (socket.lastOf('drive.shares')['shares'] as List).single['readOnly'],
        isTrue,
      );
      expect(await memory.load('https://fixture.invalid', 'pve-149'), isEmpty);

      await drive.remove(share.id);
      expect(socket.lastOf('drive.shares')['shares'], isEmpty);
      expect(files.closed, contains(share.id));
      expect(await memory.load('https://fixture.invalid', 'pve-149'), isEmpty);
    },
  );

  test(
    'manual sharing leaves fixed diagnostics without restoring old choices',
    () async {
      files.failOpen[r'C:\Gone'] = 'drive_not_found';
      final drive = await started(
        remembered: const [DriveFolder(path: r'C:\Data', label: 'Data')],
      );
      List<ProductLogEntry> drives() =>
          log.entries.where((e) => e.event == LogEvent.drive).toList();
      ProductLogEntry stage(int number) =>
          drives().lastWhere((e) => e.values['stage'] == number);
      expect(drives().any((e) => e.values['stage'] == 10), isFalse);
      files.pick = const DrivePick(r'C:\Gone', 'Gone');
      expect(await drive.addFolder(), 'drive_not_found');
      expect(stage(8).code, 'drive_not_found');

      files.pick = null;
      await drive.addFolder();
      expect(stage(5).values['ok'], isTrue);
      expect(stage(6).values['ok'], isTrue);

      files.pick = const DrivePick(r'C:\Pics', 'Pics');
      await drive.addFolder(confirm: (_) async => false);
      expect(stage(7).values['ok'], isTrue);

      files.failOpen[r'C:\Locked'] = 'drive_denied';
      files.win32[r'C:\Locked'] = 5;
      files.pick = const DrivePick(r'C:\Locked', 'Locked');
      await drive.addFolder(confirm: (_) async => true);
      expect(stage(8).code, 'drive_denied');
      expect(stage(8).values['error'], 5);

      files.pick = const DrivePick(r'C:\Pics', 'Pics');
      expect(await drive.addFolder(confirm: (_) async => true), isNull);
      expect(stage(9).values['shares'], 2);

      files.pick = const DrivePick(r'C:\Other', 'Other');
      expect(
        await drive.addFolder(
          confirm: (_) async => throw StateError('dialog gone'),
        ),
        'drive_io_failed',
        reason: 'a dialog that cannot open is reported, never silent',
      );
      expect(stage(11).code, 'drive_io_failed');
      expect(drive.adding, isFalse);

      files.pickFailure = const DriveFileException(
        'drive_io_failed',
        win32: 1400,
      );
      expect(await drive.addFolder(), 'drive_io_failed');
      expect(stage(12).values['error'], 1400);
      files.pickFailure = null;

      files.deleted.add(drive.shares.first.id);
      await drive.checkFolders();
      expect(stage(13).values['ok'], isTrue);
      expect(
        drives().every((e) => e.values.keys.every(logFields.contains)),
        isTrue,
      );
    },
  );

  test('declining the confirmation opens and offers nothing', () async {
    final drive = await started();
    files.pick = const DrivePick(r'C:\Users\me\Pics', 'Pics');
    DrivePick? asked;
    expect(
      await drive.addFolder(
        confirm: (pick) async {
          asked = pick;
          return false;
        },
      ),
      isNull,
    );
    expect(asked?.path, r'C:\Users\me\Pics');
    expect(drive.shares, isEmpty);
    expect(files.opened, isEmpty);
    expect(drive.adding, isFalse);
    expect(await drive.addFolder(confirm: (_) async => true), isNull);
    expect(drive.shares.single.path, r'C:\Users\me\Pics');
  });

  test(
    'a renamed folder is followed; a deleted one ends its share for good',
    () async {
      final drive = await started(
        remembered: const [DriveFolder(path: r'C:\Data\Old', label: 'Old')],
      );
      final share = drive.shares.single;
      // Renamed on the PC: same share, new path and name, still offered.
      files.movedTo[share.id] = r'C:\Data\New';
      await drive.checkFolders();
      expect(drive.shares.single, same(share));
      expect(share.path, r'C:\Data\New');
      expect(share.shownName, 'New');
      expect(share.label, 'Old', reason: 'the VM keeps the name it was given');
      expect(await memory.load('https://fixture.invalid', 'pve-149'), isEmpty);

      // Deleted: unmapped at the Host, released here, forgotten, said once.
      files.deleted.add(share.id);
      await drive.checkFolders();
      expect(drive.shares, isEmpty);
      expect(socket.lastOf('drive.shares')['shares'], isEmpty);
      expect(files.closed, contains(share.id));
      expect(drive.lastGone, 'New');
      expect(drive.goneCount, 1);
      expect(await memory.load('https://fixture.invalid', 'pve-149'), isEmpty);
      await drive.checkFolders();
      expect(drive.goneCount, 1);
      expect(drive.closed, isFalse, reason: 'the other shares go on');
    },
  );

  test('at most eight folders', () async {
    final drive = await started(
      remembered: [
        for (var i = 0; i < 8; i++) DriveFolder(path: 'C:\\F$i', label: 'F$i'),
      ],
    );
    expect(drive.canAdd, isFalse);
    files.pick = const DrivePick(r'C:\Ninth', 'Ninth');
    expect(await drive.addFolder(), 'drive_limit');
    expect((socket.lastOf('drive.shares')['shares'] as List).length, 8);
  });

  test(
    'revocation ends sharing once, closes the local shares and says why',
    () async {
      final drive = await sharing();
      final share = idOf(drive);
      socket.emit({'type': 'drive.error', 'reason': 'drive_policy_changed'});
      await flush();
      expect(drive.closed, isTrue);
      expect(drive.error, 'drive_policy_changed');
      expect(drive.endedUnexpectedly, isTrue);
      expect(driveEndedMessage(drive), '관리자가 공유 폴더 권한을 해제했어요.');
      expect(files.closed, [share]);
      expect(socket.wasClosed, isTrue);
      expect(drive.canAdd, isFalse);
      files.pick = const DrivePick(r'C:\Later', 'Later');
      expect(await drive.addFolder(), 'drive_session_closed');
    },
  );

  test('a lost socket ends sharing; a normal end is quiet', () async {
    var drive = await sharing();
    await socket.incoming.close();
    await flush();
    expect(drive.error, 'drive_transport_closed');
    expect(
      driveEndedMessage(drive),
      '공유 폴더 연결이 끊겼어요. 데스크톱에 다시 연결한 뒤 폴더를 다시 고르세요.',
    );

    socket = DriveSocket();
    drive = await sharing();
    socket.emit({'type': 'drive.error', 'reason': 'session_ended'});
    await flush();
    expect(driveEndedMessage(drive), isNull);
    socket = DriveSocket();
    drive = await sharing();
    await drive.close();
    expect(drive.error, 'drive_session_closed');
    expect(driveEndedMessage(drive), isNull);
    final records = log.entries
        .where((e) => e.event == LogEvent.drive)
        .toList();
    expect(
      records.every((e) => e.values.keys.every(logFields.contains)),
      isTrue,
    );
    expect(records.last.code, 'drive_session_closed');
  });

  // Tuning #7: a sharing end that is not the channel's own fault is ok, with
  // its code kept as information; a lost channel stays a failure.
  test('the end record is ok only for normal ends', () async {
    final cases = {
      'session_ended': true,
      'drive_policy_changed': true,
      'authorization_revoked': true,
      'server_stopping': true,
      'drive_pair_timeout': false,
      'drive_invalid_message': false,
    };
    for (final MapEntry(key: reason, value: ok) in cases.entries) {
      socket = DriveSocket();
      await sharing();
      socket.emit({'type': 'drive.error', 'reason': reason});
      await flush();
      final end = log.entries.lastWhere(
        (e) => e.event == LogEvent.drive && e.values['stage'] == 4,
      );
      expect(end.code, reason);
      expect(end.values['ok'], ok, reason: reason);
    }
    socket = DriveSocket();
    await sharing();
    await socket.incoming.close();
    await flush();
    final lost = log.entries.lastWhere(
      (e) => e.event == LogEvent.drive && e.values['stage'] == 4,
    );
    expect(lost.code, 'drive_transport_closed');
    expect(lost.values['ok'], isFalse);
  });

  test('concurrent requests are served independently', () async {
    final drive = await sharing();
    final share = idOf(drive);
    files.gate = Completer<void>();
    for (var id = 1; id <= 8; id++) {
      request(id, 'stat', share, 'f$id');
    }
    await flush();
    expect(drive.active, 8);
    files.gate!.complete();
    await flush();
    expect(drive.active, 0);
    for (var id = 1; id <= 8; id++) {
      expect(socket.response(id)['ok'], isTrue);
    }
  });

  test('a ninth request in flight is refused as busy, never queued', () async {
    final drive = await sharing();
    final share = idOf(drive);
    files.gate = Completer<void>();
    for (var id = 1; id <= 8; id++) {
      request(id, 'stat', share, 'f$id');
    }
    await flush();
    request(9, 'stat', share, 'f9');
    socket.incoming.add(
      writeFrame(
        10,
        {
          'op': 'write',
          'share': share,
          'path': 'w',
          'offset': 0,
          'truncate': true,
        },
        [1],
      ),
    );
    await flush();
    expect(socket.response(9)['error'], 'drive_busy');
    expect(socket.response(10)['error'], 'drive_busy');
    files.gate!.complete();
    await flush();
    expect(drive.active, 0);
  });

  test(
    'a folder that cannot be opened again when its mode changes is withdrawn',
    () async {
      final drive = await sharing();
      final share = idOf(drive);
      files.failOpen[r'C:\Data'] = 'drive_not_found';
      await drive.setReadOnly(share, true);
      expect(drive.shares.single.state, DriveShareState.unavailable);
      expect(socket.lastOf('drive.shares')['shares'], isEmpty);
      expect(files.closed, contains(share));
      expect(files.opened.containsKey(share), isFalse);
    },
  );

  test(
    'FileDriveMemory keeps one file per server and VM, through plain folders',
    () async {
      final root = await Directory.systemTemp.createTemp(
        'multitap-drive-memory',
      );
      addTearDown(() => root.delete(recursive: true));
      final store = FileDriveMemory(Directory('${root.path}/drives'));
      expect(await store.load('https://a.example', 'pve-1'), isEmpty);
      await store.save('https://a.example', 'pve-1', const [
        DriveFolder(path: r'C:\A', label: 'A', readOnly: true),
      ]);
      await store.save('https://a.example', 'pve-2', const [
        DriveFolder(path: r'C:\B', label: 'B'),
      ]);
      expect(await store.load('https://a.example', 'pve-1'), [
        const DriveFolder(path: r'C:\A', label: 'A', readOnly: true),
      ]);
      expect(await store.load('https://b.example', 'pve-1'), isEmpty);
      final files = Directory('${root.path}/drives').listSync();
      expect(files, hasLength(2));
      // A damaged or foreign file is ignored, never trusted.
      File(files.first.path)
          .writeAsStringSync('{"server":"x","desktop":"y","folders":[]}');
      File(files.last.path).writeAsStringSync('not json');
      expect(await store.load('https://a.example', 'pve-1'), isEmpty);
      expect(await store.load('https://a.example', 'pve-2'), isEmpty);
      await store.save('https://a.example', 'pve-2', const []);
      expect(await store.load('https://a.example', 'pve-2'), isEmpty);
    },
  );
}
