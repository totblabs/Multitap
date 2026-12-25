// Private fake HTTP and in-memory diagnostics only. No socket and no PC.
import 'dart:convert';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/client_diagnostic_codes.dart';

import 'power_api_test.dart'
    show ApiClient, ApiRequest, ApiResponse, powerResponse, taskId;

// What the app's record keeps of 절전하지 않기 (host-awake-v1) and of a
// local PC's 켜기 that failed: a request the person reports as "did not
// change" or "did not start" has a row with its own reason.
const _pc = 'pc-a1234567-89ab-cdef-8123-0123456789ab';
const _token = 'PRIVATE_SYNTHETIC_TOKEN';

class _Request extends ApiRequest {
  _Request(String method, Uri uri, this.owner)
    : super(method, uri, ApiResponse(200, {}));
  final _Client owner;
  @override
  void abort([Object? exception, StackTrace? stackTrace]) {}

  @override
  Future<HttpClientResponse> close() async {
    if (uri.path == '/api/v1/client/diagnostics') {
      final report = jsonDecode(body.toString()) as Map<String, dynamic>;
      owner.reports.add(report);
      return ApiResponse(202, {
        'accepted': true,
        'protocol': report['protocol'],
        'runId': report['runId'],
        'sequence': report['sequence'],
      });
    }
    final next = owner.responses.removeAt(0);
    return ApiResponse(next.$1, next.$2);
  }
}

class _Client extends ApiClient {
  final reports = <Map<String, dynamic>>[];
  @override
  Future<HttpClientRequest> openUrl(String method, Uri uri) async {
    final request = _Request(method, uri, this);
    requests.add(request);
    return request;
  }

  List<Map<String, dynamic>> get rows => [
    for (final report in reports)
      for (final row in report['events'] as List)
        if ((row as Map)['event'] == 'brokerRequest')
          Map<String, dynamic>.from(row),
  ];
}

Map<String, dynamic> _view(bool awake) => {
  'power': {'state': 'running', 'stale': false},
  'pcPower': {
    'protocol': 'pc-power-v1',
    'actions': ['shutdown', 'reboot'],
    'wake': true,
    'awake': awake,
  },
};

Map<String, dynamic> _refusal(String code) => {
  'error': {'code': code, 'message': 'x'},
};

HttpBrokerApi _api(_Client client) => HttpBrokerApi(
  origin: Uri.parse('https://configured.invalid'),
  client: client,
  enableDiagnostics: true,
);

void main() {
  test('A change of 절전하지 않기 is recorded with which way and why not', () async {
    final client = _Client()
      ..responses.addAll([
        (200, _view(true)),
        (409, _refusal('pc_awake_refused')),
        (504, _refusal('pc_awake_no_answer')),
        (409, _refusal('pc_awake_unavailable')),
        (429, _refusal('too_many_power_attempts')),
        (409, _refusal('power_in_progress')),
      ]);
    final api = _api(client);
    addTearDown(api.close);
    expect(await api.setPcAwake(_token, _pc, true), isTrue);
    for (final enabled in [false, true, true, false, true]) {
      await expectLater(
        api.setPcAwake(_token, _pc, enabled),
        throwsA(isA<BrokerException>()),
      );
    }
    await api.flushDiagnostics();
    final rows = client.rows;
    expect(rows.length, 6);
    expect(rows.every((row) => row['desktopId'] == _pc), isTrue);
    expect(rows.every((row) => (row['values'] as Map)['stage'] == 7), isTrue);
    expect(
      [
        for (final row in rows)
          (
            row['code'],
            (row['values'] as Map)['ok'],
            (row['values'] as Map)['action'],
          ),
      ],
      [
        (null, true, 1),
        ('pc_awake_refused', false, 0),
        ('pc_awake_no_answer', false, 1),
        ('pc_awake_unavailable', false, 1),
        ('too_many_power_attempts', false, 0),
        ('power_in_progress', false, 1),
      ],
    );
    expect((rows[1]['values'] as Map)['error'], 409);
    // Every code the record carries is one the server keeps as itself.
    for (final row in rows.skip(1)) {
      expect(diagnosticCodes, contains(row['code']));
    }
    expect(jsonEncode(client.reports), isNot(contains(_token)));
  });

  test('A local PC that did not start is recorded with the wake result', () async {
    expect(powerTaskRecordCode('wake_timeout'), 'wake_timeout');
    expect(powerTaskRecordCode('wake_send_failed'), 'wake_send_failed');
    // A VM's exit status is Proxmox's own sentence, and a PC Host's refusal
    // is told by the Host's own record: both stay the generic failure.
    for (final other in <Object?>[
      'VM is locked (backup)',
      'machine_locked',
      'OK',
      null,
      7,
    ]) {
      expect(powerTaskRecordCode(other), 'power_task_failed', reason: '$other');
    }
    final client = _Client()
      ..responses.addAll([
        (202, powerResponse(desktop: _pc)),
        (
          200,
          powerResponse(
            desktop: _pc,
            status: 'stopped',
            exitStatus: 'wake_timeout',
          ),
        ),
        (
          200,
          powerResponse(
            desktop: _pc,
            status: 'stopped',
            exitStatus: 'VM is locked (backup)',
          ),
        ),
      ]);
    final api = _api(client);
    addTearDown(api.close);
    await api.requestPower(_token, _pc, 'start');
    await api.power(_token, _pc, taskId: taskId);
    await api.power(_token, _pc, taskId: taskId);
    await api.flushDiagnostics();
    final rows = client.rows;
    expect(
      [
        for (final row in rows)
          (row['code'], (row['values'] as Map)['stage']),
      ],
      [(null, 5), ('wake_timeout', 6), ('power_task_failed', 6)],
    );
  });
}
