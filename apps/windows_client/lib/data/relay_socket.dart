import 'broker_transport.dart';
import 'broker_probe.dart';
import 'connect_race.dart';
import 'windows_roots.dart';

import 'dart:async';
import 'dart:io';

// A broker session URL is validated before this call. Refuse redirects too:
// an HTTP redirect must never move its Authorization header to another target.
class _NoRedirectClient implements HttpClient {
  _NoRedirectClient(void Function(ConnectRaceResult result)? onConnected)
    : _client = brokerHttpClient(onConnected: onConnected)
        ..connectionTimeout = const Duration(seconds: 12);
  final HttpClient _client;
  @override
  Future<HttpClientRequest> openUrl(String method, Uri url) async {
    final request = await _client.openUrl(method, url);
    request.followRedirects = false;
    return request;
  }

  @override
  void close({bool force = false}) => _client.close(force: force);
  @override
  dynamic noSuchMethod(Invocation invocation) => super.noSuchMethod(invocation);
}

/// [answerWithin]: how long the server's answer may take once the connection
/// stands (12 s in all otherwise); only for a request that may be repeated.
Future<WebSocket> connectRelaySocket(
  Uri uri,
  String token, {
  int maxPayloadLength = 4 * 1024 * 1024 + 12,
  Uri? origin,
  Map<String, String> headers = const {},
  void Function(ConnectRaceResult result)? onConnected,
  Duration? answerWithin,
}) async {
  final configured = origin ?? brokerOriginForRelay(uri);
  if (!brokerRelayMatches(uri, configured)) {
    throw ArgumentError(
      'A relay origin must match the configured HTTPS broker.',
    );
  }
  final admission = BrokerTransport.token(configured);
  if (configured.scheme == 'http') {
    await ensureBrokerTransport(configured, force: true);
  }
  BrokerTransport.requireCurrent(configured, admission);
  final unanswered = Completer<WebSocket>();
  Timer? answer;
  final client = _NoRedirectClient((result) {
    onConnected?.call(result);
    if (answerWithin == null || unanswered.isCompleted) return;
    answer = Timer(
      answerWithin,
      () => unanswered.completeError(
        TimeoutException('No answer to the upgrade', answerWithin),
      ),
    );
  });
  var connected = false;
  try {
    final dial = WebSocket.connect(
      uri.toString(),
      customClient: client,
      headers: {
        for (final entry in headers.entries)
          if (entry.key.toLowerCase() != brokerWireHeader.toLowerCase())
            entry.key: entry.value,
        brokerWireHeader: brokerWireVersion,
        HttpHeaders.authorizationHeader: 'Bearer $token',
        if (origin != null) 'Origin': origin.origin,
      },
      compression: CompressionOptions.compressionOff,
      maxPayloadLength: maxPayloadLength,
    ).timeout(const Duration(seconds: 12));
    final socket = await Future.any([dial, unanswered.future]);
    connected = true;
    return socket;
  } finally {
    answer?.cancel();
    client.close(force: !connected);
  }
}
