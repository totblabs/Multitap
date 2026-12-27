// update-sign-in-v1 on the phone. Android puts the new version in the app's
// place without a word to it, so the sign-in stays open at the server. The app
// takes a code for it just before, and the first start of the new version goes
// on from it by itself. Everything else is the filled sign-in screen of today.
import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_app.dart';
import 'package:multitap_client/android/android_store.dart';
import 'package:multitap_client/android/android_updates.dart';
import 'package:multitap_client/data/broker_api.dart';

import '../helpers/pump_work.dart';
import '../mfa_api_test.dart' show pending;
import '../own_sign_in_test.dart' show asked, contextAt, signedInAt;
import '../pc_login_policy_api_test.dart' show AckResponse;
import '../pc_login_replacement_lifetime_test.dart' show AuthWatch;
import '../power_api_test.dart' show ApiClient, ApiRequest, ApiResponse;
import 'android_updates_test.dart' show FakePlatform, FakeTransport;

const home = 'https://vdi.example', before = '1.1.70', after = '1.1.71';
const codeHeader = 'X-Multitap-Update-Code';

/// As the server writes it, to the millisecond.
DateTime now() => DateTime.fromMillisecondsSinceEpoch(
  DateTime.now().millisecondsSinceEpoch,
  isUtc: true,
);

typedef Answer = (int, Map<String, dynamic>);
Answer refused(int status, String code, [String? reason]) => (
  status,
  {
    'error': {
      'code': code,
      if (reason != null) 'details': {'reason': reason},
    },
  },
);

/// The server as far as signing in goes: one sign-in an account, and why each
/// one ended. The real one has its own tests (server/test/update-sign-in).
class Server {
  /// False: a server from before update-sign-in-v1.
  bool issues = true;

  /// Asked for a code, or for an automatic sign-in, it answers this instead,
  /// and not before [held] is completed.
  FutureOr<Answer> Function()? whenAsked, whenAutomatic;

  /// The answer to a person who signs in, if it is no session.
  Answer? byHandRefused;
  Completer<void>? held;
  bool listed = true;

  final requests = <ApiRequest>[];
  final codes = <String>[];
  final ends = <String, String>{};
  String? open;
  DateTime _since = now();
  int _made = 0;

  /// The person signs in, and the app by itself.
  int get byHand => _logins('confirmable-v1').length;
  List<ApiRequest> get automatic => _logins('recovery-v1');
  List<ApiRequest> _logins(String intent) => [
    for (final request in requests)
      if (request.uri.path == '/api/v1/auth/login' &&
          request.headers.values[pcLoginIntentHeader] == intent)
        request,
  ];

  Answer _signIn(String username, String? ended) {
    if (open case final token?) ends[token] = ended!;
    open = 'token-${++_made}';
    codes.clear();
    _since = now();
    return (200, {...signedInAt(_since, username: username), 'sessionToken': open});
  }

  Future<Answer> answer(ApiRequest request) async {
    requests.add(request);
    final path = request.uri.path.replaceFirst('/api/v1', '');
    final sent = request.headers.values;
    final token = '${sent[HttpHeaders.authorizationHeader]}'.split(' ').last;
    final body = request.body.isEmpty
        ? const <String, dynamic>{}
        : jsonDecode('${request.body}') as Map<String, dynamic>;
    switch (path) {
      case '/auth/login':
        final automatic = sent[pcLoginIntentHeader] == 'recovery-v1';
        if (automatic) {
          await held?.future;
          if (whenAutomatic case final instead?) return instead();
        }
        if (byHandRefused case final instead? when !automatic) return instead;
        final username = body['username'] as String;
        if (open == null) return _signIn(username, null);
        if (!automatic) return (409, asked(contextAt([_since], username: username)));
        return codes.isNotEmpty && sent[codeHeader] == codes.last
            ? _signIn(username, 'app_updated')
            : refused(409, 'pc_login_requires_interaction');
      case '/auth/login/confirm':
        return _signIn('alice', 'pc_login_replaced');
      case '/client/diagnostics':
        return (
          200,
          {
            'accepted': true,
            for (final key in ['protocol', 'runId', 'sequence']) key: body[key],
          },
        );
    }
    if (token != open) return refused(401, 'session_expired');
    switch (path) {
      case '/auth/update-code' when issues:
        if (whenAsked case final instead?) return instead();
        codes.add('${codes.length + 1}'.padLeft(43, 'c'));
        return (
          200,
          {
            'protocol': 'update-sign-in-v1',
            'code': codes.last,
            'expiresInMs': 900000,
          },
        );
      case '/auth/logout':
        ends[token] = 'logout';
        open = null;
        return (200, <String, dynamic>{});
      case '/auth/activity':
        return (200, signedInAt(now())['sessionAccess'] as Map<String, dynamic>);
      case '/desktops' when listed:
        return (200, {'desktops': <Object>[]});
    }
    return refused(404, 'not_found');
  }
}

class _Request extends ApiRequest {
  _Request(String method, Uri uri, this.server)
    : super(method, uri, ApiResponse(0, const {}));
  final Server server;
  @override
  void abort([Object? exception, StackTrace? stackTrace]) {}
  @override
  Future<HttpClientResponse> close() async {
    final (status, value) = await server.answer(this);
    return AckResponse(status, value, windowsPcSessionPolicy);
  }
}

class _Client extends ApiClient {
  _Client(this.server);
  final Server server;
  @override
  Future<HttpClientRequest> openUrl(String method, Uri uri) async =>
      _Request(method, uri, server);
}

/// The catalog names [after], and its file is there at once.
class _Updates extends AndroidUpdates {
  _Updates(super.origin) : super(transport: FakeTransport({}));
  @override
  Future<AndroidRelease?> latest(String abi) async => AndroidRelease(
    version: after,
    abi: abi,
    size: 26214400,
    sha256: 'a' * 64,
    url: origin.resolve('/downloads/Multitap-$after-android-$abi.apk'),
  );
  @override
  Future<File> download(
    AndroidRelease release,
    Directory directory,
    void Function(int, int) progress, {
    void Function()? verifying,
    void Function(int attempt)? retrying,
  }) async => File('${directory.path}/${release.filename}');
}

class _Installer extends FakePlatform {
  _Installer(this.handed);
  final void Function() handed;
  @override
  Future<void> install(File file, AndroidRelease release) {
    handed();
    return super.install(file, release);
  }
}

/// The phone: what the app keeps on it (AndroidStore.kt), and Android itself,
/// which ends the app and starts the version that is on it now.
class Phone {
  Phone(this.t, this.server) {
    t.view.physicalSize = const Size(1080, 2400);
    t.view.devicePixelRatio = 3;
    addTearDown(t.view.reset);
    t.binding.defaultBinaryMessenger.setMockMethodCallHandler(
      AndroidStore.channel,
      _store,
    );
    addTearDown(() {
      t.binding.defaultBinaryMessenger.setMockMethodCallHandler(
        AndroidStore.channel,
        null,
      );
      installer.dir?.deleteSync(recursive: true);
    });
  }
  final WidgetTester t;
  final Server server;
  String origin = home, username = 'alice', version = before;
  String? password = 'secret-pass', note;
  final prefs = <String, String>{};

  /// The codes the app had taken when it handed the file over.
  int? codesAtHandOver;
  late final installer = _Installer(
    () => codesAtHandOver = server.codes.length,
  );
  final _apis = <HttpBrokerApi>[];
  late AuthWatch live;

  Future<Object?> _store(MethodCall call) async {
    final args = (call.arguments as Map?) ?? const {};
    switch (call.method) {
      case 'origin':
        return origin;
      case 'appVersion':
        return version;
      case 'login':
        return {'username': username, 'password': password};
      case 'saveLogin':
        username = args['username'] as String;
        password = args['password'] as String?;
      case 'forgetPassword':
        password = null;
      case 'preferences':
        return Map.of(prefs);
      case 'savePreference':
        prefs[args['key'] as String] = args['value'] as String;
      case 'saveUpdateNote':
        note = args['note'] as String?;
      case 'takeUpdateNote':
        final taken = note;
        note = null;
        return taken;
    }
    return null;
  }

  /// [pumpWork] for the app with its own HTTP class: an answer is read to its
  /// end on the real event loop, which a widget test turns only when asked.
  /// Until nothing more is requested.
  Future<void> work() async {
    for (var turn = 0, quiet = 0; turn < 30 && quiet < 3; turn++) {
      final seen = server.requests.length;
      await t.runAsync(() => Future<void>.delayed(Duration.zero));
      await pumpWork(t);
      quiet = server.requests.length == seen ? quiet + 1 : 0;
    }
  }

  Future<void> start() async {
    await t.pumpWidget(
      AndroidVdiApp(
        key: UniqueKey(),
        apiFactory: (origin) {
          final api = androidBrokerApi(
            origin,
            diagnosticsVersion: () => version,
            ownSignIn: AndroidStore().ownSignIn,
            client: _Client(server),
          );
          _apis.add(api);
          return api;
        },
        desktopWatchFactory: (_, _) => live = AuthWatch(),
        updatesFactory: _Updates.new,
        updatePlatform: installer,
      ),
    );
    await work();
  }

  /// Android ends the app: no word to it, and none from it.
  Future<void> end() async {
    await t.pumpWidget(const SizedBox.shrink());
    for (final api in _apis) {
      api.close();
    }
    _apis.clear();
    await t.pump(const Duration(minutes: 1));
  }

  Future<void> restart() async {
    await end();
    await start();
  }

  Future<void> tap(String key) async {
    await t.ensureVisible(find.byKey(Key(key)));
    await t.tap(find.byKey(Key(key)));
    await work();
  }

  bool shows(String key) => find.byKey(Key(key)).evaluate().isNotEmpty;
  String typed(String key) =>
      t.widget<TextField>(find.byKey(Key(key))).controller!.text;

  /// Signed in by hand, up to Android's question about [after], which the app
  /// itself offers as soon as someone is signed in.
  Future<void> handOver() async {
    await start();
    await tap('login-submit');
    await tap('android-update-panel-install');
    expect(shows('android-update-dialog'), isTrue);
  }

  Future<void> closeUpdate() async {
    await tap('android-update-close');
    await tap('android-update-panel-close');
  }

  Future<void> signOut() async {
    for (final key in ['account-menu', 'sign-out', 'confirm-sign-out']) {
      await tap(key);
    }
  }

  void signedIn() {
    expect(shows('account-menu'), isTrue);
    expect(shows('login-submit'), isFalse);
  }

  /// The sign-in screen of today: filled in, and without a word, since nobody
  /// has asked for anything.
  void atSignIn({String filled = 'secret-pass'}) {
    expect(shows('login-submit'), isTrue);
    expect(typed('sign-in-id'), username);
    expect(typed('sign-in-password'), filled);
    expect(shows('login-error'), isFalse);
  }
}

void main() {
  late Server broker;
  setUp(() => broker = Server());

  testWidgets('after its own update the app goes on where it was signed in, and nobody is asked', (
    t,
  ) async {
    final phone = Phone(t, broker);
    await phone.handOver();
    expect(phone.codesAtHandOver, 1, reason: 'taken just before, once');
    final code = broker.codes.single;
    expect(broker.open, 'token-1', reason: 'asking for it ends nothing');
    phone.installer.status.add(androidUpdateConfirmOpened);
    await phone.work();
    expect(phone.note, contains(code));

    phone.version = after;
    await phone.restart();
    phone.signedIn();
    expect(broker.ends, {'token-1': 'app_updated'});
    final login = broker.automatic.single;
    expect(login.headers.values[codeHeader], code);
    expect(jsonDecode('${login.body}'), {
      'username': 'alice',
      'password': 'secret-pass',
    });
    expect(phone.password, 'secret-pass');
    // It is in nothing else that went out, the diagnostics too, and gone here.
    for (final request in broker.requests) {
      expect(
        '${request.headers.values} ${request.body}'.contains(code),
        request == login,
        reason: request.uri.path,
      );
    }
    expect(phone.note, isNull);
    expect('${phone.prefs}', isNot(contains(code)));

    // Once: a sign-out stays signed out, now and at the next start.
    await phone.signOut();
    phone.atSignIn();
    await phone.restart();
    phone.atSignIn();
    expect(broker.automatic, hasLength(1));
    expect(broker.ends['token-2'], 'logout');
    await phone.end();
  });

  testWidgets('what was noted is for that version, server and account, and for one start', (
    t,
  ) async {
    final phone = Phone(t, broker);
    await phone.handOver();
    final noted = phone.note;
    expect(noted, isNotNull);
    for (final (what, change, filled) in [
      // Android was told no, or not asked yet: the version from before starts.
      ('the version from before', () {}, 'secret-pass'),
      ('a version from elsewhere', () => phone.version = '1.1.72', 'secret-pass'),
      ('another server', () => phone.origin = 'https://two.example', 'secret-pass'),
      ('another account', () => phone.username = 'bobby', 'secret-pass'),
      ('no remembered password', () => phone.password = null, ''),
      ('nothing readable', () => phone.note = '{"version":"$after"}', 'secret-pass'),
    ]) {
      await phone.end();
      phone
        ..note = noted
        ..version = what == 'the version from before' ? before : after
        ..origin = home
        ..username = 'alice'
        ..password = 'secret-pass';
      change();
      await phone.start();
      phone.atSignIn(filled: filled);
      expect(phone.note, isNull, reason: what);
      expect(broker.automatic, isEmpty, reason: what);
    }
    await phone.end();
  });

  testWidgets('told no, the sign-in goes on and nothing is left of the code', (
    t,
  ) async {
    final phone = Phone(t, broker);
    await phone.handOver();
    for (final said in ['aborted', 'blocked', 'timeout', 'installer_start_failed']) {
      expect(phone.note, contains(broker.codes.last));
      phone.installer.status.add(said);
      await phone.work();
      expect(phone.note, isNull, reason: said);
      await phone.tap('android-update-again');
    }
    // Refused before Android asked anything.
    phone.installer
      ..status.add('aborted')
      ..installError = 'package_mismatch';
    await phone.work();
    await phone.tap('android-update-again');
    expect(phone.note, isNull);
    expect(phone.shows('android-update-failure'), isTrue);
    await phone.tap('android-update-later');
    await phone.tap('android-update-panel-close');
    phone.signedIn();
    expect(broker.open, 'token-1');
    expect(broker.ends, isEmpty);
    await phone.end();
  });

  testWidgets('signed out before the person agrees, it stays signed out', (t) async {
    for (final by in ['the person', 'pc_login_replaced', 'session_idle_timeout']) {
      broker = Server();
      final phone = Phone(t, broker);
      await phone.handOver();
      expect(phone.note, isNotNull);
      if (by == 'the person') {
        await phone.closeUpdate();
        await phone.signOut();
      } else {
        phone.live.terminal.add(by);
        await phone.work();
        await t.tap(find.byKey(const ValueKey('session-end-ack')));
        await phone.work();
      }
      expect(phone.note, isNull, reason: by);
      phone.version = after;
      await phone.restart();
      phone.atSignIn();
      expect(broker.automatic, isEmpty, reason: by);
      await phone.end();
    }
  });

  testWidgets('signed out while the code is on its way, none is kept', (t) async {
    final phone = Phone(t, broker);
    broker.whenAsked = () {
      phone.live.terminal.add('pc_login_replaced');
      return (200, {'protocol': 'update-sign-in-v1', 'code': 'c' * 43});
    };
    await phone.start();
    await phone.tap('login-submit');
    await phone.tap('android-update-panel-install');
    expect(phone.shows('session-end-ack'), isTrue);
    expect(phone.installer.calls, contains(startsWith('install:')));
    expect(phone.note, isNull);
    await phone.end();
  });

  testWidgets('without a code the update goes on, and the new version starts as today', (
    t,
  ) async {
    for (final (what, set) in <(String, void Function(Phone))>[
      ('a server without it', (_) => broker.issues = false),
      ('no answer', (_) => broker.whenAsked = () => throw const SocketException('reset')),
      ('an answer that is none', (_) => broker.whenAsked = () => (200, {'code': 'x'})),
      ('no remembered password', (phone) => phone.password = null),
    ]) {
      broker = Server();
      final phone = Phone(t, broker);
      set(phone);
      await phone.start();
      if (phone.password == null) {
        await t.enterText(find.byKey(const Key('sign-in-password')), 'secret-pass');
      }
      await phone.tap('login-submit');
      await phone.tap('android-update-panel-install');
      expect(phone.codesAtHandOver, 0, reason: '$what: handed over all the same');
      expect(phone.shows('android-update-failure'), isFalse, reason: what);
      expect(phone.note, isNull, reason: what);

      phone.version = after;
      await phone.restart();
      phone.atSignIn(filled: phone.password ?? '');
      expect(broker.automatic, isEmpty, reason: what);
      expect(broker.open, 'token-1', reason: what);
      await phone.end();
    }
  });

  testWidgets('anything but a session leaves the sign-in screen, and a press signs in as ever', (
    t,
  ) async {
    for (final (what, instead) in <(String, FutureOr<Answer> Function())>[
      // The code is used up, too old, or from before the server restarted.
      ('another sign-in', () => refused(409, 'pc_login_requires_interaction')),
      ('a sign-out', () => refused(409, 'session_reauthentication_required')),
      ('two-step verification', () => (202, pending())),
      ('a new password', () => refused(403, 'password_change_required')),
      ('no answer', () => throw const SocketException('reset')),
      ('the password was changed', () => refused(401, 'invalid_credentials')),
      (
        'the account is disabled',
        () => refused(401, 'invalid_credentials', 'account_disabled'),
      ),
    ]) {
      broker = Server();
      final phone = Phone(t, broker);
      await phone.handOver();
      broker.whenAutomatic = instead;
      phone.version = after;
      await phone.restart();
      phone.atSignIn();
      expect(broker.automatic, hasLength(1), reason: what);
      expect(broker.open, 'token-1', reason: what);
      // Only a password that the server refused is forgotten.
      final wrong = what == 'the password was changed';
      expect(phone.password, wrong ? isNull : 'secret-pass', reason: what);

      // The sign-in this phone left behind makes way without a question.
      await phone.tap('login-submit');
      phone.signedIn();
      expect(broker.ends, {'token-1': 'pc_login_replaced'}, reason: what);
      expect(broker.automatic, hasLength(1), reason: what);
      await phone.end();
    }
  });

  testWidgets('a disabled account is told so; any other refusal is a wrong ID or password', (
    t,
  ) async {
    final phone = Phone(t, broker);
    await phone.start();
    for (final (reason, said) in [
      ('account_disabled', '사용 중지된 계정이에요. 관리자에게 문의하세요.'),
      (null, '아이디 또는 비밀번호를 확인해 주세요.'),
    ]) {
      broker.byHandRefused = refused(401, 'invalid_credentials', reason);
      await phone.tap('login-submit');
      expect(t.widget<Text>(find.byKey(const Key('login-error'))).data, said);
      expect(phone.typed('sign-in-password'), 'secret-pass');
    }
    // Enabled again, one press signs in.
    broker.byHandRefused = null;
    await phone.tap('login-submit');
    phone.signedIn();
    await phone.end();
  });

  testWidgets('signed in and no desktop list: signed out again, as after a press', (
    t,
  ) async {
    final phone = Phone(t, broker);
    await phone.handOver();
    phone.version = after;
    await phone.end();
    broker.listed = false;
    await phone.start();
    phone.atSignIn();
    expect(broker.open, isNull);
    expect(broker.ends, {'token-1': 'app_updated', 'token-2': 'logout'});
    broker.listed = true;
    await phone.tap('login-submit');
    phone.signedIn();
    await phone.end();
  });

  testWidgets('a person who begins first has the screen', (t) async {
    for (final (what, begin) in <(String, Future<void> Function(Phone))>[
      (
        'typing',
        (_) => t.enterText(find.byKey(const Key('sign-in-password')), 'another'),
      ),
      ('비밀번호 기억', (phone) => phone.tap('remember-password')),
      ('the server settings', (phone) => phone.tap('open-server-settings')),
    ]) {
      broker = Server();
      final phone = Phone(t, broker);
      await phone.handOver();
      broker.held = Completer<void>();
      phone.version = after;
      await phone.restart();
      expect(broker.automatic, hasLength(1), reason: what);
      phone.atSignIn();
      await begin(phone);
      broker.held!.complete();
      await phone.work();
      expect(phone.shows('login-submit'), isTrue, reason: what);
      expect(phone.shows('account-menu'), isFalse, reason: what);
      expect(broker.open, isNull, reason: '$what: the late sign-in is ended');
      if (what == 'typing') {
        expect(phone.typed('sign-in-password'), 'another');
      }
      await phone.end();
    }
  });

  testWidgets('a press waits for the sign-in on its way, and makes its own only without it', (
    t,
  ) async {
    for (final comes in [true, false]) {
      broker = Server();
      final phone = Phone(t, broker);
      await phone.handOver();
      final byHand = broker.byHand;
      broker.held = Completer<void>();
      if (!comes) {
        broker.whenAutomatic = () => refused(409, 'pc_login_requires_interaction');
      }
      phone.version = after;
      await phone.restart();
      await t.tap(find.byKey(const Key('login-submit')));
      await t.pump(const Duration(milliseconds: 100));
      expect(
        t.widget<FilledButton>(find.byKey(const Key('login-submit'))).onPressed,
        isNull,
        reason: 'it says that it is signing in',
      );
      expect(broker.byHand, byHand);
      broker.held!.complete();
      await phone.work();
      phone.signedIn();
      expect(broker.automatic, hasLength(1));
      expect(broker.byHand, comes ? byHand : byHand + 1);
      expect(broker.open, isNotNull);
      await phone.end();
    }
  });
}
