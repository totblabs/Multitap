// The Windows app's own sign-in, connect and relay dial against the real broker code
// (broker.mjs), on an address without a port. Run before an app release: README.md.
import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/broker_probe.dart';
import 'package:multitap_client/data/desktop_watch.dart';
import 'package:multitap_client/data/relay_socket.dart';

void main() {
  test('sign in, connect and hear the Host through the broker', () async {
    final origin = Uri.parse('http://127.0.0.1');
    await probeBroker(origin, httpConsentOrigin: 'http://127.0.0.1');
    final api = HttpBrokerApi(origin: origin);
    final login = await api.login('probe', 'Probe-desk-1267');
    try {
      final desktop = (await api.desktops(login.token)).single;
      final connection = await api.connect(login.token, desktop.id);
      expect(connection.webSocketUrl.hasPort, isFalse);
      final socket = await connectRelaySocket(
        connection.webSocketUrl,
        login.token,
      );
      final info = await socket
          .firstWhere((m) => m is String && m.contains('stream.info'))
          .timeout(const Duration(seconds: 8));
      expect((jsonDecode(info as String) as Map)['width'], 1280);
      await socket.close();
    } finally {
      await api.logout(login.token);
      api.close();
    }
  });

  // both-devices-v1, with the sign-in, the live channel and the relay dial of both apps: a PC and a phone of one account
  // side by side, a desktop that changes hands after its question, and each signed out by the other.
  test('a PC and a phone side by side, and each signs the other out', () async {
    final origin = Uri.parse('http://127.0.0.1');
    await probeBroker(origin, httpConsentOrigin: 'http://127.0.0.1');
    final pc = await _Device.start(origin, 'windows');
    final phone = await _Device.start(origin, 'android');
    addTearDown(pc.close);
    addTearDown(phone.close);
    Future<void> until(String what, bool Function() test) async {
      for (final watch = Stopwatch()..start(); !test();) {
        if (watch.elapsed > const Duration(seconds: 8)) fail(what);
        await Future<void>.delayed(const Duration(milliseconds: 10));
      }
    }

    await pc.signIn();
    await until('the PC hears that it is alone', () => pc.others.isNotEmpty);
    expect(pc.others.last, isEmpty);
    final desktop = (await pc.api.desktops(pc.token)).single.id;
    final window = await pc.open(desktop);

    // The phone signs in without a question; the PC's open desktop goes on.
    await phone.signIn();
    await until('both hear of one another', () => pc.others.last.isNotEmpty && phone.others.isNotEmpty);
    expect(pc.others.last, {OtherDevice.phone});
    expect(phone.others.last, {OtherDevice.pc});
    expect(pc.ended, isNull);
    expect(window.closeCode, isNull);
    expect((await phone.api.desktops(phone.token)).single.id, desktop);

    // One desktop is shown in one place: a question first, and then the picture moves. Both stay signed in.
    StreamTakeoverOffer? offer;
    try {
      await phone.api.connect(phone.token, desktop);
    } on BrokerException catch (error) {
      offer = error.takeoverOffer;
    }
    expect(offer, isNotNull);
    expect(window.closeCode, isNull);
    expect(await phone.api.confirmTakeover(phone.token, desktop, offer!), isTrue);
    final moved = await phone.open(desktop);
    await until('the picture at the PC has ended', () => window.closeCode != null);
    expect(pc.ended, isNull);
    expect(await pc.api.desktops(pc.token), hasLength(1));

    // The PC signs the phone out: its picture ends, and it hears why.
    expect(await pc.api.signOutOthers(pc.token), 1);
    await until('the phone hears why', () => phone.ended != null);
    expect(phone.ended, 'pc_login_replaced');
    await until('the picture at the phone has ended', () => moved.closeCode != null);
    await until('the PC hears that it is alone', () => pc.others.last.isEmpty);
    await expectLater(
      phone.api.desktops(phone.token),
      throwsA(isA<BrokerException>().having((e) => e.code, 'code', 'pc_login_replaced')),
    );
    expect(await pc.api.signOutOthers(pc.token), 0);

    // And the other way round.
    final again = await pc.open(desktop);
    await phone.signIn();
    await until('the phone hears of the PC', () => phone.others.isNotEmpty && phone.others.last.isNotEmpty);
    expect(await phone.api.signOutOthers(phone.token), 1);
    await until('the PC hears why', () => pc.ended != null);
    expect(pc.ended, 'pc_login_replaced');
    await until('the picture at the PC has ended', () => again.closeCode != null);
    expect(await phone.api.desktops(phone.token), hasLength(1));

    // Two phones are not signed in side by side: the second asks, and the PC, signed in again, stays.
    await pc.signIn();
    final second = await _Device.start(origin, 'android');
    addTearDown(second.close);
    LoginConfirmation? question;
    try {
      await second.api.loginInteractively('probe', 'Probe-desk-1267');
    } on LoginConfirmationRequired catch (required) {
      question = required.challenge;
    }
    expect(question, isNotNull);
    expect(phone.ended, isNull);
    second.adopt(await second.api.confirmLogin(question!));
    await until('the first phone hears why', () => phone.ended != null);
    expect(phone.ended, 'pc_login_replaced');
    expect(pc.ended, isNull);
    expect(await pc.api.desktops(pc.token), hasLength(1));
    expect(await second.api.desktops(second.token), hasLength(1));
  });

  // MULTITAP_QA_SERVER=https://host: the same dial over TLS. The token is made up,
  // so a reached server refuses it.
  final server = Platform.environment['MULTITAP_QA_SERVER'];
  test('a server over TLS is reached and refuses a made-up token', () async {
    final relay = Uri.parse(server!).replace(
      scheme: 'wss',
      path: '/api/v1/sessions/00000000-0000-4000-8000-000000000000',
    );
    await expectLater(
      connectRelaySocket(relay, 'made-up-token'),
      throwsA(
        isA<WebSocketException>().having(
          (e) => e.httpStatusCode,
          'status',
          401,
        ),
      ),
    );
  }, skip: server == null ? 'MULTITAP_QA_SERVER is not set' : false);
}

/// One device with the app's own sign-in and live channel.
class _Device {
  _Device._(this.origin, this.api);
  final Uri origin;
  final HttpBrokerApi api;
  BrokerSession? _session;
  BrokerDesktopWatch? _watch;

  /// What it was told since its last sign-in.
  final others = <Set<OtherDevice>>[];
  String? ended;
  String get token => _session!.token;

  static Future<_Device> start(Uri origin, String platform) async => _Device._(
    origin,
    HttpBrokerApi(
      origin: origin,
      requestPcLoginReplacement: true,
      requestStreamTakeoverContext: true,
      clientPlatform: platform,
    ),
  );

  Future<void> signIn() async =>
      adopt(await api.loginInteractively('probe', 'Probe-desk-1267'));

  void adopt(BrokerSession session) {
    _watch?.close();
    _session = session;
    others.clear();
    ended = null;
    _watch = BrokerDesktopWatch(origin: origin, token: session.token)
      ..otherDevices.listen(others.add)
      ..terminalAuthentication.listen((code) => ended = code)
      ..start();
  }

  /// Its picture, once the Host has said what it is.
  Future<WebSocket> open(String desktop) async {
    final connection = await api.connect(token, desktop);
    final socket = await connectRelaySocket(connection.webSocketUrl, token);
    final told = Completer<void>();
    socket.listen((message) {
      if (message is String &&
          message.contains('stream.info') &&
          !told.isCompleted) {
        told.complete();
      }
    });
    await told.future.timeout(const Duration(seconds: 8));
    return socket;
  }

  Future<void> close() async {
    await _watch?.close();
    final session = _session;
    if (session != null) {
      try {
        await api.logout(session.token);
      } on BrokerException catch (_) {} // signed out already
    }
    api.close();
  }
}
