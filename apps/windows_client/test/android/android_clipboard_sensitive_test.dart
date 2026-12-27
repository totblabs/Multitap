// A clip marked sensitive (ClipDescription.EXTRA_IS_SENSITIVE) is never
// shared automatically, and its text is not even read. Source check of what
// AndroidClipboard asks ClipboardFound (ClipboardFoundTest.kt): the engine is
// compiled separately and the session side is played by a fake in
// android_clipboard_sync_test.dart.
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/clipboard_limits.dart';

void main() {
  test('an automatic capture looks at the mark before it reads the clip, and '
      'at the mark of the clip it read', () {
    final source = File(
      'android/app/src/main/kotlin/me/totb/multitap_client/AndroidClipboard.kt',
    ).readAsStringSync();
    expect(source, contains('getBoolean(ClipDescription.EXTRA_IS_SENSITIVE, false)'));
    expect(
      source,
      contains(
        'val clip = if (automatic && (own(seen) || sensitive(seen))) null else clipboard.primaryClip',
      ),
    );
    expect(source, contains('val about = clip?.description ?: seen'));
    expect(
      source,
      contains('ClipboardFound.of(automatic, own(about), sensitive(about),'),
    );
  });

  test('the text limit the app names is the phone\'s own', () {
    final source = File(
      'android/app/src/main/kotlin/me/totb/multitap_client/AndroidClipboardReceive.kt',
    ).readAsStringSync();
    expect(
      source,
      contains('const val MAX_TEXT_BYTES = $clipboardPhoneTextBytes'),
    );
  });
}
