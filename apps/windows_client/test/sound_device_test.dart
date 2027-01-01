import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/sound_device.dart';

void main() {
  const s = 1000000;

  test('Only a device that stayed away for ten seconds is worth saying', () {
    final watch = SoundDeviceWatch()..told(false, 5 * s);
    watch.look(14 * s);
    expect(watch.missing, isFalse, reason: 'the Host may still bring one');
    // The same answer again does not begin anew.
    watch
      ..told(false, 14 * s)
      ..look(15 * s);
    expect(watch.missing, isTrue);
    watch.told(true, 16 * s);
    expect(watch.missing, isFalse, reason: 'one came after all');
    watch.look(60 * s);
    expect(watch.missing, isFalse);
  });

  test('A speaker that its Host brings within seconds is never missed, also on a desktop where nothing plays', () {
    final watch = SoundDeviceWatch()..told(false, 0);
    for (var second = 1; second <= 3; second++) {
      watch
        ..told(false, second * s)
        ..look(second * s);
    }
    watch.told(true, 4 * s);
    for (var second = 5; second < 60; second++) {
      watch.look(second * s);
      expect(watch.missing, isFalse, reason: 'silence says nothing');
    }
  });

  test('A device that goes away during the stream counts from there', () {
    final watch = SoundDeviceWatch()..told(true, 0);
    watch.look(30 * s);
    expect(watch.missing, isFalse);
    watch
      ..told(false, 30 * s)
      ..look(39 * s);
    expect(watch.missing, isFalse);
    watch.look(40 * s);
    expect(watch.missing, isTrue);
  });

  test('Sound that plays is a device; a Host that says nothing changes nothing', () {
    final watch = SoundDeviceWatch()..told(false, 0);
    for (final nothing in [null, 'true', 1, 0]) {
      watch.told(nothing, 9 * s);
    }
    watch.look(10 * s);
    expect(watch.missing, isTrue, reason: 'an older Host without a device');
    watch.told(null, 11 * s);
    expect(watch.missing, isTrue);
    watch.heard();
    expect(watch.missing, isFalse);
    watch.look(90 * s);
    expect(watch.missing, isFalse);
  });
}
