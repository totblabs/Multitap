import 'dart:async';
import 'dart:io';
import 'dart:ui' as ui;

import 'package:flutter/material.dart';
import 'package:flutter/rendering.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/desktop_watch.dart';

import '../android/android_launcher_test.dart' show FakeBroker, vm;

/// A server with both-devices-v1, for the first screens of both apps.
class BothBroker extends FakeBroker implements OtherDevicesBrokerApi {
  BothBroker() : super([vm(), vm(id: 'pve-150', name: '개발 VM')]);

  /// What the server answers; not yet while it is open.
  Completer<int>? answer;
  BrokerException? failure;
  int signIns = 0;
  List<String> get others => [
    for (final call in calls)
      if (call.startsWith('others:')) call.substring(7),
  ];

  @override
  Future<BrokerSession> login(String username, String password) async {
    calls.add('login');
    final now = DateTime.now().toUtc();
    return BrokerSession(
      token: 'synthetic-${++signIns}',
      username: username,
      expiresAt: now.add(const Duration(hours: 1)),
      sessionAccess: SessionAccess(
        idleTimeout: const Duration(minutes: 30),
        warning: const Duration(minutes: 1),
        serverTime: now,
        idleEnabled: true,
        idleDeadline: now.add(const Duration(minutes: 30)),
      ),
    );
  }

  @override
  Future<int> signOutOthers(String token) async {
    calls.add('others:$token');
    if (failure case final failure?) throw failure;
    return answer?.future ?? 1;
  }
}

/// The live channel, up from the start, with what the server says on it.
class BothWatch extends ChangeNotifier
    implements DesktopUpdates, OtherDevicesFeed, TerminalDesktopAuthFeed {
  final _changes = StreamController<void>.broadcast();
  final _others = StreamController<Set<OtherDevice>>.broadcast();
  final _terminal = StreamController<String>.broadcast();
  bool closed = false;
  void say(Set<OtherDevice> devices) => _others.add(devices);
  void end(String reason) => _terminal.add(reason);
  @override
  bool get connected => !closed;
  @override
  Stream<void> get changes => _changes.stream;
  @override
  Stream<Set<OtherDevice>> get otherDevices => _others.stream;
  @override
  Stream<String> get terminalAuthentication => _terminal.stream;
  @override
  void start() {}
  @override
  Future<void> close() async {
    closed = true;
    await Future.wait([_changes.close(), _others.close(), _terminal.close()]);
  }
}

final otherLine = find.byKey(const Key('other-device'));
final otherText = find.byKey(const Key('other-device-text'));
final otherButton = find.byKey(const Key('other-device-sign-out'));
final otherQuestion = find.byKey(const Key('other-device-question'));
final otherConfirm = find.byKey(const Key('confirm-other-device-sign-out'));

/// The product's own letters: widths are what a person sees.
Future<void> loadProductFonts() async {
  final font = FontLoader('Pretendard');
  for (final weight in ['Regular', 'Medium', 'SemiBold', 'Bold']) {
    font.addFont(rootBundle.load('assets/fonts/Pretendard-$weight.otf'));
  }
  await font.load();
  await (FontLoader(
    'MaterialIcons',
  )..addFont(rootBundle.load('fonts/MaterialIcons-Regular.otf'))).load();
}

/// A picture for a person to look at, only where BOTH_DEVICES_CAPTURE_DIR asks
/// for it.
Future<void> bothDevicesPicture(
  WidgetTester t,
  GlobalKey boundary,
  String name,
) async {
  final folder = Platform.environment['BOTH_DEVICES_CAPTURE_DIR'];
  if (folder == null) return;
  await t.runAsync(() async {
    final image =
        await (boundary.currentContext!.findRenderObject()
                as RenderRepaintBoundary)
            .toImage(pixelRatio: 2);
    final bytes = await image.toByteData(format: ui.ImageByteFormat.png);
    image.dispose();
    await Directory(folder).create(recursive: true);
    await File('$folder/$name.png').writeAsBytes(bytes!.buffer.asUint8List());
  });
}
