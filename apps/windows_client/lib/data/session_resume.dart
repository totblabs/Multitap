import 'dart:io';

import 'connect_race.dart';

/// session-resume-v1 (Broker server/src/session-resume.mjs): a short loss of
/// the stream's socket no longer ends the session. The broker keeps it for a
/// grace window and this client continues it on a new socket with the
/// single-use token the broker gave the previous one; the picture restarts at
/// an IDR. The token is never logged or stored.
///
/// resume-retry-v1: a token counts as spent once the next one is known to have
/// arrived here (the broker's WebSocket ping behind it was answered). A path
/// that fails again before that (a phone between two networks) loses the
/// answer, not the session: the same token is asked with again. A broker that
/// can says so with `retry` beside the token; its answer is then waited for no
/// longer than [resumeAnswerWithin], while connecting and on the new socket.
const sessionResumeProtocol = 'session-resume-v1';

/// From the moment the connection stands: the broker answers in one round trip.
const resumeAnswerWithin = Duration(seconds: 4);

/// The pause between two dials of a resume, [since] its window began. The
/// picture stands still until the broker answers again. A server update leaves
/// about a second without one since 1.2.105, and pauses that grow to a second
/// themselves would add half of that again (0.4 to 0.7 s, field 12-24).
Duration resumeDialPause(Duration since) =>
    Duration(milliseconds: since < const Duration(seconds: 8) ? 250 : 500);

/// Whether [error] is the broker's word that the session is gone. A proxy
/// without its server (502, 503, 504) says nothing about it.
bool resumeRefused(Object error) =>
    error is WebSocketException &&
    error.httpStatusCode != null &&
    error.httpStatusCode! < HttpStatus.internalServerError;

/// The request header that carries the resume token.
const sessionResumeHeader = 'X-Multitap-Resume';

/// The desktop list shows the marker where its broker can resume (a Host that
/// codes an IDR on request); a released broker never shows it and refuses the
/// connect field.
bool sessionResumeAdvertised(Object? capabilities) =>
    capabilities is Map &&
    capabilities['sessionResumeProtocol'] == sessionResumeProtocol;

final _token = RegExp(r'^[A-Za-z0-9_-]{43}$');

/// The token of a `session.resume.token` or `session.resumed` message, or null.
String? resumeToken(Object? value) =>
    value is String && _token.hasMatch(value) ? value : null;

/// A grace window the broker may announce: 1 s to 2 min.
int? validResumeGraceMs(Object? value) =>
    value is int && value >= 1000 && value <= 120000 ? value : null;

/// What the resumes since the last statistics row took (numbers only). Nothing
/// where there was none. With more than one, the longest is described:
///  * `resumeGapMs`: from the last message on the lost socket to the new one,
///    the time the mouse and keyboard reached nobody;
///  * `resumeDials`: the dials it took, the refused ones included;
///  * `resumeConnects`, `resumeConnectMs`: in the dial that worked, the
///    connection attempts (connect_race.dart) and the time until one was
///    through.
class ResumeTally {
  int _resumes = 0, _gapMs = -1, _dials = 0;
  ConnectRaceResult? _connected;

  void resumed({
    required int gapMs,
    required int dials,
    ConnectRaceResult? connected,
  }) {
    _resumes++;
    if (gapMs <= _gapMs) return;
    _gapMs = gapMs;
    _dials = dials;
    _connected = connected;
  }

  Map<String, Object> take() {
    if (_resumes == 0) return const {};
    final connected = _connected;
    final values = <String, Object>{
      'resumes': _resumes,
      'resumeGapMs': _gapMs.clamp(0, 600000),
      'resumeDials': _dials,
      if (connected != null) ...{
        'resumeConnects': connected.attempts,
        'resumeConnectMs': connected.elapsed.inMilliseconds.clamp(0, 600000),
      },
    };
    _resumes = _dials = 0;
    _gapMs = -1;
    _connected = null;
    return values;
  }
}
