// Quality modes (backlog #99): what each mode asks for and how a request
// reads back as a mode. Pure model; no widgets, sockets or VMs.
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_store.dart';
import 'package:multitap_client/models/stream_options.dart';

void main() {
  const adaptive = 100000000;

  test('작업 is today\'s default: 60 fps with the automatic rate', () {
    final work = StreamPreset.work.options;
    expect(work.fps, 60);
    expect(work.automaticBitrate, isTrue);
    expect(
      StreamPreset.of(StreamOptions.recommended, adaptive),
      StreamPreset.work,
    );
    expect(StreamPreset.of(StreamOptions.recommended, null), StreamPreset.work);
    // Android's default too.
    expect(
      StreamPreset.of(AndroidStreamQuality.recommended.options, adaptive),
      StreamPreset.work,
    );
  });

  test('절약 asks for 30 fps and never more than 8 Mbps, an Android choice: '
      'automatic where the desktop follows the line, fixed elsewhere', () {
    final saver = StreamPreset.saver.options;
    expect(saver.fps, 30);
    expect(AndroidStreamQuality.bitrates, contains(8));
    final fixed = const StreamOptions(fps: 30, bitrate: 8000000).toJson();
    // The wire's automatic rate names its ceiling as `bitrate`.
    for (final ceiling in [20000000, 50000000, adaptive]) {
      expect(saver.negotiated(ceiling).toJson(), {
        ...fixed,
        'bitrateMode': 'auto',
      });
    }
    expect(
      saver
          .negotiated(adaptive, independentOutputs: true, adaptiveOutputs: true)
          .toJson(),
      {...fixed, 'bitrateMode': 'auto'},
    );
    // A released Host, and two monitors on a Host without an automatic rate
    // for them: the request 절약 always made there.
    expect(saver.negotiated(null).toJson(), fixed);
    expect(
      saver.negotiated(adaptive, independentOutputs: true).toJson(),
      fixed,
    );
  });

  test('절약 holds its 8 Mbps through every form a request takes', () {
    final saver = StreamPreset.saver.options;
    final sent = saver.negotiated(adaptive);
    for (final kept in [
      sent,
      // Refused once and asked again without the automatic rate.
      sent.negotiated(null).asAutomaticChoice(),
      sent.withBox(1920, 1080).withCodecCeiling(),
      saver.withFps(60),
      const StreamOptions(
        monitor: 'all',
      ).withBitrateCap(8000000).asAutomaticChoice().forSingleDisplay(),
    ]) {
      expect(kept.negotiated(adaptive).bitrate, 8000000);
      expect(kept.negotiated(adaptive).automaticBitrate, isTrue);
      expect(kept.negotiated(null).bitrate, 8000000);
    }
    // A manual rate of 8 Mbps is no ceiling: 자동 after it goes all the way.
    const manual = StreamOptions(fps: 30, bitrate: 8000000);
    expect(manual.asAutomaticChoice().negotiated(adaptive).bitrate, adaptive);
    // Nor does a ceiling touch a rate set by hand.
    expect(
      const StreamOptions(
        bitrate: 50000000,
        bitrateCap: 8000000,
      ).negotiated(adaptive).bitrate,
      50000000,
    );
  });

  test('No mode asks for more than the wire allows or touches sound', () {
    for (final mode in StreamPreset.values) {
      expect([30, 60], contains(mode.options.fps));
      expect(mode.options.toJson, returnsNormally);
      // Sound is the user's own switch: a mode never reads it.
      for (final audio in [true, false]) {
        final choices = StreamOptions(
          fps: mode.options.fps,
          bitrate: mode.options.bitrate,
          bitrateMode: mode.options.bitrateMode,
          bitrateCap: mode.options.bitrateCap,
          audio: audio,
        );
        expect(StreamPreset.of(choices, adaptive), mode);
      }
    }
  });

  test('A request reads as the mode it negotiates to, else 사용자 설정', () {
    StreamOptions fixed(int fps, int mbps, {String monitor = '0'}) =>
        StreamOptions(fps: fps, bitrate: mbps * 1000000, monitor: monitor);
    // A released Host turns 작업 into a fixed 20 Mbps: the same request.
    expect(StreamPreset.of(fixed(60, 20), null), StreamPreset.work);
    expect(StreamPreset.of(fixed(60, 20), adaptive), isNull);
    // The connection's echo of an automatic session (ceiling as bitrate).
    expect(
      StreamPreset.of(
        const StreamOptions(
          bitrate: adaptive,
          bitrateMode: StreamBitrateMode.auto,
        ),
        adaptive,
      ),
      StreamPreset.work,
    );
    // Independent outputs keep a fixed total rate: 작업 is 20 Mbps there.
    expect(
      StreamPreset.of(fixed(60, 20, monitor: 'all'), adaptive),
      StreamPreset.work,
    );
    // 절약 as chosen, and as its connection has it.
    for (final monitor in ['0', 'all']) {
      final saver = StreamOptions(
        fps: 30,
        bitrate: 8000000,
        bitrateMode: StreamBitrateMode.auto,
        bitrateCap: 8000000,
        monitor: monitor,
      );
      expect(StreamPreset.of(saver, adaptive), StreamPreset.saver);
      expect(StreamPreset.of(saver, null), StreamPreset.saver);
      expect(
        StreamPreset.of(saver.negotiated(adaptive), adaptive),
        StreamPreset.saver,
      );
    }
    // The same numbers set by hand are 절약 only where that is a fixed rate
    // too: on a Host that follows the line they do not follow it.
    expect(StreamPreset.of(fixed(30, 8), null), StreamPreset.saver);
    for (final custom in [
      fixed(30, 8),
      fixed(60, 8),
      fixed(30, 12),
      const StreamOptions(fps: 30, bitrateMode: StreamBitrateMode.auto),
      StreamPreset.saver.options.withFps(60),
    ]) {
      expect(StreamPreset.of(custom, adaptive), isNull);
    }
  });
}
