// session-resume-v1 on Android (android_app.dart androidBrokerApi): the app
// asks for it where the desktop shows it, as the Windows session window does,
// so the server keeps a phone's stream through a lost socket or a lost Host
// channel. Where the desktop does not show it the field is never sent (a
// released server refuses unknown fields).
import 'dart:convert';
import 'dart:io' show HttpClientRequest, HttpHeaders;

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_app.dart'
    show androidBrokerApi;
import 'package:multitap_client/models/stream_options.dart';

import '../power_api_test.dart'
    show ApiClient, ApiHeaders, ApiRequest, ApiResponse;

const _sessionUrl = 'wss://fixture.invalid/api/v1/sessions/android-session';

class _Headers extends ApiHeaders {
  @override
  String? value(String name) => null;
}

class _Response extends ApiResponse {
  _Response(super.statusCode, super.value);
  @override
  final HttpHeaders headers = _Headers();
}

class _Client extends ApiClient {
  @override
  Future<HttpClientRequest> openUrl(String method, Uri uri) async {
    final (status, value) = responses.removeAt(0);
    final request = ApiRequest(method, uri, _Response(status, value));
    requests.add(request);
    return request;
  }
}

Map<String, Object?> _desktops({required bool resume}) => {
  'desktops': [
    {
      'id': 'pve-149',
      'name': 'TESTER',
      'kind': 'vm',
      'description': '',
      'os': 'Windows',
      'status': 'ready',
      'canConnect': true,
      'host': {
        'connected': true,
        'capabilities': {
          'service': true,
          'streaming': true,
          if (resume) 'sessionResumeProtocol': 'session-resume-v1',
        },
      },
    },
  ],
};

Map<String, Object?> _connect({required bool resume}) => {
  'sessionId': 'android-session',
  'webSocketUrl': _sessionUrl,
  'mode': 'stream',
  'options': const StreamOptions().toJson(),
  if (resume) 'sessionResumeProtocol': 'session-resume-v1',
  if (resume) 'resumeGraceMs': 15000,
};

Map _connectBody(_Client client) =>
    jsonDecode(
          client.requests
              .singleWhere((r) => r.uri.path.endsWith('/connect'))
              .body
              .toString(),
        )
        as Map;

void main() {
  test('Android asks for session-resume-v1 where the desktop shows it and '
      'keeps the grant', () async {
    final client = _Client()
      ..responses.addAll([
        (200, _desktops(resume: true)),
        (200, _connect(resume: true)),
      ]);
    final api = androidBrokerApi(
      Uri.parse('https://fixture.invalid'),
      diagnosticsVersion: () => null,
      client: client,
    );
    await api.desktops('fixture');
    final connection = await api.connect('fixture', 'pve-149');
    expect(_connectBody(client)['sessionResumeProtocol'], 'session-resume-v1');
    expect(connection.sessionResume, isTrue);
    expect(connection.resumeGraceMs, 15000);
    api.close();
  });

  test('Android sends no resume field where the desktop does not show it',
      () async {
    final client = _Client()
      ..responses.addAll([
        (200, _desktops(resume: false)),
        (200, _connect(resume: false)),
      ]);
    final api = androidBrokerApi(
      Uri.parse('https://fixture.invalid'),
      diagnosticsVersion: () => null,
      client: client,
    );
    await api.desktops('fixture');
    final connection = await api.connect('fixture', 'pve-149');
    expect(_connectBody(client).containsKey('sessionResumeProtocol'), isFalse);
    expect(connection.sessionResume, isFalse);
    api.close();
  });
}
