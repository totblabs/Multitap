// The exported launcher activity ignores Flutter's launch extras and deep
// links. Source checks only: the overrides were
// compiled against the Flutter embedding; a device run is separate.
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';

void main() {
  final manifest = File('android/app/src/main/AndroidManifest.xml').readAsStringSync();
  final activity = File(
    'android/app/src/main/kotlin/me/totb/multitap_client/MainActivity.kt',
  ).readAsStringSync();

  test('the launcher activity turns Flutter deep links off', () {
    final main = RegExp(
      r'<activity\b[^>]*android:name="\.MainActivity"[\s\S]*?</activity>',
    ).firstMatch(manifest)!.group(0)!;
    expect(main, contains('android:exported="true"'));
    expect(
      main,
      matches(RegExp(
        r'<meta-data\s+android:name="flutter_deeplinking_enabled"\s+android:value="false"\s*/>',
      )),
    );
  });

  // Android 16 with target 36 gives an activity only the press of a Back key
  // and makes its release the app's Back: a mouse's side button on a desktop
  // asked to disconnect. (tools/android-device-qa, step gameMouse, presses it.)
  test('both halves of a Back key come to the desktop and the Console', () {
    for (final name in ['MainActivity', 'ConsoleWebViewActivity']) {
      final tag = RegExp('<activity\\b[^>]*android:name="\\.$name"[^>]*>')
          .firstMatch(manifest)!.group(0)!;
      expect(tag, contains('android:enableOnBackInvokedCallback="false"'), reason: name);
    }
  });

  test('nothing is backed up or moved to another device', () {
    final application = RegExp(r'<application\b[^>]*>').firstMatch(manifest)!.group(0)!;
    expect(application, contains('android:allowBackup="false"'));
    expect(application, contains('android:fullBackupContent="@xml/backup_rules"'));
    expect(application, contains('android:dataExtractionRules="@xml/data_extraction_rules"'));
    const domains = [
      'root', 'file', 'database', 'sharedpref', 'external',
      'device_root', 'device_file', 'device_database', 'device_sharedpref',
    ];
    final rules = File('android/app/src/main/res/xml/data_extraction_rules.xml').readAsStringSync();
    for (final section in ['cloud-backup', 'device-transfer']) {
      final body = RegExp('<$section>([\\s\\S]*?)</$section>').firstMatch(rules)!.group(1)!;
      for (final domain in domains) {
        expect(body, contains('<exclude domain="$domain" path="." />'), reason: '$section $domain');
      }
      expect(body, isNot(contains('<include')));
    }
    final backup = File('android/app/src/main/res/xml/backup_rules.xml').readAsStringSync();
    for (final domain in domains) {
      expect(backup, contains('<exclude domain="$domain" path="." />'));
    }
    expect(backup, isNot(contains('<include')));
  });

  test('MainActivity ignores every Flutter launch extra', () {
    for (final line in [
      'override fun getBackgroundMode() = io.flutter.embedding.android.FlutterActivityLaunchConfigs.BackgroundMode.opaque',
      'override fun getCachedEngineId(): String? = null',
      'override fun getCachedEngineGroupId(): String? = null',
      'override fun getInitialRoute(): String? = null',
      'override fun getDartEntrypointFunctionName(): String = "main"',
      'override fun getDartEntrypointArgs(): List<String>? = null',
      'override fun shouldHandleDeeplinking(): Boolean = false',
      'override fun shouldDestroyEngineWithHost(): Boolean = true',
      'override fun getFlutterShellArgs()',
    ]) {
      expect(activity, contains(line));
    }
  });

  // A keyboard, a TV remote or another input device with a D-pad changes
  // `navigation` when it comes or goes, a touch digitizer `touchscreen`.
  // Android restarts an activity for a change it does not list, and the
  // restart ends the desktop session (the engine goes with the activity).
  test('an input device that comes or goes never restarts an activity', () {
    for (final name in ['.MainActivity', '.ConsoleWebViewActivity']) {
      final element = RegExp(
        '<activity\\b[^>]*android:name="${RegExp.escape(name)}"[^>]*>',
      ).firstMatch(manifest)!.group(0)!;
      final changes = RegExp(r'android:configChanges="([^"]*)"')
          .firstMatch(element)!
          .group(1)!
          .split('|');
      for (final change in [
        'keyboard', 'keyboardHidden', 'navigation', 'touchscreen',
        'orientation', 'screenSize', 'smallestScreenSize', 'screenLayout',
        'density', 'uiMode', 'locale', 'layoutDirection', 'fontScale',
      ]) {
        expect(changes, contains(change), reason: '$name $change');
      }
    }
  });
}
