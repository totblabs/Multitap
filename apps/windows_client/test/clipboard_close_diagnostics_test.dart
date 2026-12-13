import 'dart:async';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/clipboard_policy.dart';
import 'package:multitap_client/data/clipboard_session.dart';
import 'package:multitap_client/data/product_log.dart';

import 'clipboard_session_test.dart'
    show ClipboardSocket, MemoryClipboard, ready, sessionId;

// Keep the subscription alive during cleanup, as when Windows is still
// retiring the clipboard owner as the relay closes its end of the socket.
class _HeldRelease extends MemoryClipboard {
  final releasing = Completer<void>();
  final resume = Completer<void>();

  @override
  Future<void> release(String owner) async {
    releasing.complete();
    await resume.future;
    await super.release(owner);
  }
}

void main() {
  const transport = 'clipboard_transport_closed';
  const invalid = 'clipboard_invalid_message';
  for (final (first, socketError, code, kind) in [
    ('relay', false, transport, 6),
    ('relay', true, transport, 6),
    ('protocol', false, invalid, 1),
    ('socket', false, transport, 4),
    ('socket', true, transport, 4),
  ]) {
    final end = socketError ? 'error' : 'EOF';
    test('clipboard records $first first with socket $end', () async {
      final socket = ClipboardSocket();
      final bridge = _HeldRelease();
      final session = ClipboardSession(
        policy: const ClipboardPolicy.all(),
        url: Uri.parse(
          'wss://fixture.invalid/api/v1/sessions/$sessionId/clipboard',
        ),
        token: 'fixture',
        sessionId: sessionId,
        bridge: bridge,
        dialer: (_, _) async => socket,
      );
      final records = <ProductLogEntry>[];
      final recording = ProductLog.instance.localRecords
          .where(
            (e) => e.event == LogEvent.clipboard && e.values['action'] == 3,
          )
          .listen(records.add);
      addTearDown(recording.cancel);
      try {
        final opened = session.start();
        socket.emit(ready);
        await opened;

        if (first != 'socket') {
          // The relay sends a channel error without a request id before EOF.
          // A duplicate ready instead exercises a local protocol refusal.
          socket.emit(
            first == 'relay'
                ? {'type': 'clipboard.error', 'reason': transport}
                : ready,
          );
          await bridge.releasing.future.timeout(const Duration(seconds: 3));
          expect(session.closed, isTrue);
          expect(session.error, code);
        }
        if (socketError) {
          socket.incoming.addError(const SocketException('fixture'));
        }
        await socket.incoming.close().timeout(const Duration(seconds: 3));
        await bridge.releasing.future.timeout(const Duration(seconds: 3));
      } finally {
        bridge.resume.complete();
        await session.close();
      }
      expect(records, hasLength(1));
      expect(records.single.code, code);
      expect(records.single.values['error'], kind);
      expect(records.single.values, isNot(contains('stage')));
      expect(session.canReconnect, code == transport);
    });
  }
}
