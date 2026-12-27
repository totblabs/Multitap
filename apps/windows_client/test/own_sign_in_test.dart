// own-sign-in-v1: the sign-in an ended run of this app left behind is replaced
// without asking; every other one is asked about as before.
import 'dart:convert';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_store.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/own_sign_in.dart';

import 'account_login_context_parse_test.dart'
    show loginChallengeFixture, loginContextFixture;
import 'mfa_api_test.dart' show pending, signedIn;
import 'pc_login_policy_api_test.dart' show AckClient;

final origin = Uri.parse('https://own.fixture.invalid');
final started = DateTime.utc(2026, 11, 6, 4, 30);

String iso(DateTime at) => at.toIso8601String();

Map<String, dynamic> signedInAt(DateTime server, {String username = 'alice'}) =>
    {
      ...signedIn(),
      'user': {'username': username},
      'sessionAccess': {
        'protocol': sessionAccessProtocol,
        'idleTimeoutMs': 1800000,
        'warningMs': 60000,
        'idleEnabled': true,
        'serverTime': iso(server),
        'idleDeadline': iso(server.add(const Duration(minutes: 30))),
        'warningAt': iso(server.add(const Duration(minutes: 29))),
      },
    };

Map<String, dynamic> asked(Object? context) => {
  'error': {
    'code': 'login_confirmation_required',
    'details': loginChallengeFixture(context: context),
  },
};

Map<String, Object?> contextAt(
  List<DateTime> createdAt, {
  String username = 'alice',
}) => {
  'username': username,
  'sessionCount': createdAt.length,
  'sessions': [
    for (final at in createdAt)
      {
        ...((loginContextFixture()['sessions'] as List).single as Map),
        'createdAt': iso(at),
      },
  ],
};

ExistingLoginContext existing(
  List<DateTime> createdAt, {
  String username = 'alice',
}) => ExistingLoginContext.parse(contextAt(createdAt, username: username));

class Kept {
  String? value;
  bool broken = false;
  int writes = 0;
  OwnSignIn open() => OwnSignIn(
    read: () async => broken ? throw const FileSystemException() : value,
    write: (next) async {
      if (broken) throw const FileSystemException();
      writes++;
      value = next;
    },
  );
}

void main() {
  test('covers only the one sign-in this device made, by the server clock', () async {
    final own = Kept().open();
    expect(await own.covers(origin, existing([started])), isFalse);
    await own.remember(
      origin,
      'alice',
      started.add(const Duration(milliseconds: 40)),
    );
    expect(await own.covers(origin, existing([started])), isTrue);
    expect(await own.covers(origin, null), isFalse, reason: 'an older server');
    expect(
      await own.covers(origin, existing([started], username: 'bob')),
      isFalse,
    );
    expect(
      await own.covers(Uri.parse('https://other.invalid'), existing([started])),
      isFalse,
    );
    for (final (offset, own5) in [
      (const Duration(milliseconds: 41), false),
      (const Duration(milliseconds: 40), true),
      (const Duration(milliseconds: -4960), true),
      (const Duration(milliseconds: -4961), false),
      (const Duration(minutes: 3), false),
    ]) {
      expect(
        await own.covers(origin, existing([started.add(offset)])),
        own5,
        reason: '$offset',
      );
    }
    expect(
      await own.covers(
        origin,
        existing([started, started.add(const Duration(hours: 1))]),
      ),
      isFalse,
      reason: 'another sign-in would end with it',
    );
  });

  test('the next run reads what this one wrote; names stay out of it', () async {
    final kept = Kept();
    await kept.open().remember(origin, 'alice', started);
    expect(kept.value, matches(RegExp(r'^[0-9a-f]{24}:[0-9]+$')));
    expect(await kept.open().covers(origin, existing([started])), isTrue);

    // A later sign-in takes its place; an account without a time is dropped.
    final later = started.add(const Duration(hours: 9));
    await kept.open().remember(origin, 'alice', later);
    expect(await kept.open().covers(origin, existing([started])), isFalse);
    expect(await kept.open().covers(origin, existing([later])), isTrue);
    await kept.open().remember(origin, 'alice', null);
    expect(kept.value, isEmpty);
  });

  test('the newest three fit an Android preference', () async {
    final kept = Kept();
    for (final name in ['a1', 'b1', 'c1', 'd1']) {
      await kept.open().remember(origin, name, started);
    }
    expect(kept.value!.length, lessThanOrEqualTo(128));
    for (final (name, known) in [('a1', false), ('b1', true), ('d1', true)]) {
      expect(
        await kept.open().covers(origin, existing([started], username: name)),
        known,
        reason: name,
      );
    }
  });

  test('open until the server has ended it, and nobody else\'s', () async {
    final kept = Kept();
    expect(await kept.open().open(origin, 'alice'), isFalse);
    await kept.open().remember(origin, 'bob', started);
    await kept.open().remember(origin, 'alice', started);
    // The next run, with the ID as the person writes it.
    expect(await kept.open().open(origin, ' Alice '), isTrue);
    expect(await kept.open().open(origin, 'carol'), isFalse);
    expect(
      await kept.open().open(Uri.parse('https://other.invalid'), 'alice'),
      isFalse,
    );

    // The end of an earlier sign-in, told late, leaves the one after it.
    final later = started.add(const Duration(hours: 1));
    await kept.open().remember(origin, 'alice', later);
    await kept.open().forget(origin, 'alice', started);
    expect(await kept.open().open(origin, 'alice'), isTrue);

    await kept.open().forget(origin, 'alice', later);
    expect(await kept.open().open(origin, 'alice'), isFalse);
    expect(await kept.open().open(origin, 'bob'), isTrue);
    expect(kept.value, matches(RegExp(r'^[0-9a-f]{24}:[0-9]+$')));
  });

  test('a damaged or unwritable copy only means the question is asked', () async {
    for (final value in ['', 'x', 'zz:1', '${'a' * 24}:', '${'a' * 24}:${'9' * 40}']) {
      final own = (Kept()..value = value).open();
      expect(await own.covers(origin, existing([started])), isFalse);
    }
    final broken = (Kept()..broken = true).open();
    await broken.remember(origin, 'alice', started);
    expect(
      await broken.covers(origin, existing([started])),
      isTrue,
      reason: 'the same run still knows',
    );
  });

  test('the Windows file lives in plain folders and is read back', () async {
    final folder = await Directory.systemTemp.createTemp('own_sign_in_');
    addTearDown(() => folder.delete(recursive: true));
    addTearDown(OwnSignIn.release);
    final file = File(
      '${await folder.resolveSymbolicLinks()}/Client/own-sign-in.txt',
    );
    expect(
      await OwnSignIn.file(file).covers(origin, existing([started])),
      isFalse,
    );
    await OwnSignIn.file(file).remember(origin, 'alice', started);
    expect(
      await OwnSignIn.file(file).covers(origin, existing([started])),
      isTrue,
    );
  });

  test('while another run of the app holds it, the question is asked', () async {
    final kept = Kept();
    var other = false;
    OwnSignIn open() => OwnSignIn(
      read: () async => kept.value,
      write: (next) async => kept.value = next,
      claim: () async => !other,
    );
    await open().remember(origin, 'alice', started);
    expect(await open().covers(origin, existing([started])), isTrue);
    expect(await open().open(origin, 'alice'), isTrue);
    other = true;
    expect(await open().covers(origin, existing([started])), isFalse);
    expect(await open().open(origin, 'alice'), isFalse);
  });

  test('the lock is held until the run that has it ends', () async {
    final folder = await Directory.systemTemp.createTemp('own_sign_in_');
    addTearDown(() => folder.delete(recursive: true));
    addTearDown(OwnSignIn.release);
    final file = File(
      '${await folder.resolveSymbolicLinks()}/Client/own-sign-in.txt',
    );
    // Another process signed in, and is still running.
    await file.parent.create();
    final holder = await File('${file.path}.lock').open(mode: FileMode.append);
    await holder.lock(FileLock.exclusive, 0, 1);
    await OwnSignIn.file(file).remember(origin, 'alice', started);
    expect(
      await OwnSignIn.file(file).covers(origin, existing([started])),
      isFalse,
    );
    await holder.close(); // ended
    // It is started again: the sign-in made beside it is somebody's.
    expect(
      await OwnSignIn.file(file).covers(origin, existing([started])),
      isFalse,
    );
    await OwnSignIn.file(file).remember(origin, 'alice', started);
    // This run has had it since it signed in, however often it asks.
    final late = await File('${file.path}.lock').open(mode: FileMode.append);
    await expectLater(
      late.lock(FileLock.exclusive, 0, 1),
      throwsA(isA<FileSystemException>()),
    );
    await late.close();
    for (var n = 0; n < 2; n++) {
      expect(
        await OwnSignIn.file(file).covers(origin, existing([started])),
        isTrue,
      );
    }
  }, skip: Platform.isWindows ? false : 'Locks between handles are Windows\'s');

  test('Android keeps it among its preferences', () async {
    TestWidgetsFlutterBinding.ensureInitialized();
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    final saved = <String, String>{};
    messenger.setMockMethodCallHandler(AndroidStore.channel, (call) async {
      if (call.method == 'preferences') return saved;
      expect(call.method, 'savePreference');
      final entry = call.arguments as Map;
      saved[entry['key'] as String] = entry['value'] as String;
      return null;
    });
    addTearDown(
      () => messenger.setMockMethodCallHandler(AndroidStore.channel, null),
    );
    await AndroidStore().ownSignIn.remember(origin, 'alice', started);
    expect(saved.keys, ['signin.own']);
    expect(
      await AndroidStore().ownSignIn.covers(origin, existing([started])),
      isTrue,
    );
  });

  HttpBrokerApi opened(AckClient client, OwnSignIn? own) {
    final api = HttpBrokerApi(
      origin: origin,
      client: client,
      requestPcLoginReplacement: true,
      ownSignIn: own,
    );
    addTearDown(api.close);
    return api;
  }

  test('a killed run: its sign-in is replaced with one sign-in, no question', () async {
    final kept = Kept();
    final first = AckClient()
      ..queue.add((200, signedInAt(started), windowsPcSessionPolicy));
    await opened(first, kept.open()).loginInteractively('alice', 'fixture-pw');
    await pumpEventQueue();
    expect(kept.writes, 1);

    final again = started.add(const Duration(minutes: 2));
    final second = AckClient()
      ..queue.addAll([
        (409, asked(contextAt([started])), null),
        (200, signedInAt(again), windowsPcSessionPolicy),
      ]);
    final session = await opened(
      second,
      kept.open(),
    ).loginInteractively('alice', 'fixture-pw');
    expect(session.sessionAccess!.serverTime, again);
    expect(
      [for (final request in second.requests) request.uri.path],
      ['/api/v1/auth/login', '/api/v1/auth/login/confirm'],
    );
    expect(jsonDecode(second.requests.last.body.toString()), {
      'challengeToken': 'synthetic_context_challenge_00001',
      'confirm': true,
    });
    await pumpEventQueue();
    expect(
      await kept.open().covers(origin, existing([again])),
      isTrue,
      reason: 'the confirmed sign-in is the one to find next',
    );
  });

  test('a silent sign-in is remembered too', () async {
    final kept = Kept();
    final client = AckClient()
      ..queue.add((200, signedInAt(started), windowsPcSessionPolicy));
    await opened(client, kept.open()).login('alice', 'fixture-pw');
    await pumpEventQueue();
    expect(await kept.open().covers(origin, existing([started])), isTrue);
  });

  test('a sign-in from elsewhere is still asked about', () async {
    for (final (own, context) in [
      (Kept().open(), contextAt([started])),
      (null, contextAt([started])),
    ]) {
      final client = AckClient()..queue.add((409, asked(context), null));
      await expectLater(
        opened(client, own).loginInteractively('alice', 'fixture-pw'),
        throwsA(
          isA<LoginConfirmationRequired>().having(
            (required) => required.challenge.forgotten,
            'the question can still be answered',
            isFalse,
          ),
        ),
      );
      expect(client.requests, hasLength(1));
    }
  });

  test('a failed replacement is told, not asked or repeated', () async {
    final kept = Kept();
    await kept.open().remember(origin, 'alice', started);
    final client = AckClient()
      ..queue.addAll([
        (409, asked(contextAt([started])), null),
        (
          410,
          {
            'error': {'code': 'login_confirmation_expired'},
          },
          null,
        ),
      ]);
    await expectLater(
      opened(client, kept.open()).loginInteractively('alice', 'fixture-pw'),
      throwsA(
        isA<BrokerException>().having(
          (error) => error.code,
          'code',
          'login_confirmation_expired',
        ),
      ),
    );
    expect(client.requests, hasLength(2));
  });

  test('after the second factor the same rule holds', () async {
    final kept = Kept();
    await kept.open().remember(origin, 'alice', started);
    for (final mine in [true, false]) {
      final again = started.add(const Duration(minutes: 2));
      final client = AckClient()
        ..queue.addAll([
          (202, pending(), null),
          (
            409,
            asked(contextAt([mine ? started : started.add(const Duration(hours: 1))])),
            null,
          ),
          if (mine) (200, signedInAt(again), windowsPcSessionPolicy),
        ]);
      final api = opened(client, (Kept()..value = kept.value).open());
      late MfaChallenge challenge;
      try {
        await api.loginInteractively('alice', 'fixture-pw');
      } on MfaRequiredException catch (required) {
        challenge = required.challenge;
      }
      final verified = api.verifyMfa(challenge, code: '123456');
      if (mine) {
        expect((await verified).sessionAccess!.serverTime, again);
        expect(
          client.requests.last.uri.path,
          '/api/v1/auth/login/confirm',
        );
      } else {
        await expectLater(verified, throwsA(isA<LoginConfirmationRequired>()));
        expect(client.requests, hasLength(2));
      }
    }
  });
}
