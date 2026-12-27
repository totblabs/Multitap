import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/client_diagnostics.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/data/stream_stats_report.dart';
import 'package:multitap_client/data/stream_telemetry.dart';

import 'remote_session_test.dart' show SessionSocket, info, packet;
import 'session_recovery_test.dart'
    show ManualClock, RecoveryMedia, selectedOptions;

const pipeline = HostPipelineMetrics(
  samples: 60,
  topologyMs: .2,
  captureMs: 3.5,
  convertMs: 1.1,
  encodeMs: 4.4,
  workMs: 9.2,
  p95Ms: 11.5,
  maxMs: 16.1,
  captureMaxMs: 9.5,
  encodeMaxMs: 12.25,
);

StreamStatsSample sample(
  double fps, {
  double? rtt,
  HostStreamTelemetry? host,
}) => StreamStatsSample(
  width: 1264,
  height: 760,
  sourceWidth: 1264,
  sourceHeight: 760,
  decodedFps: fps,
  textureFps: fps,
  receivedMbps: 18.4,
  rttMs: rtt,
  clientDecodeMs: 2.1,
  gpuConvertMs: 1.4,
  gpuWaitMs: 1.1,
  publishDelayMs: 4.6,
  decodeChoice: 4,
  clientDecodeMaxMs: 7.5,
  clientQueueMs: 3,
  skippedDecodedFrames: 2,
  appliedBitrate: 42000000,
  host: host,
);

void main() {
  test('A window reports its longest video gap, then starts over', () {
    final window = StreamStatsWindow(firstPeriod: const Duration(seconds: 2));
    for (final (at, gap) in [(0, 12.0), (1000000, 80.5), (2000000, 30.0)]) {
      window.add(
        StreamStatsSample(width: 1280, height: 720, videoGapMaxMs: gap),
        at,
      );
    }
    expect(window.take(3000000)!['videoGapMaxMs'], 81);
    expect(streamStatsFields, contains('videoGapMaxMs'));
    window.add(const StreamStatsSample(width: 1280, height: 720), 3000000);
    expect(window.take(40000000)!['videoGapMaxMs'], isNot(81));
  });
  test('A window reports scaled averages and extremes, then starts over', () {
    final window = StreamStatsWindow(firstPeriod: const Duration(seconds: 30));
    expect(window.take(0), isNull);
    const host = HostStreamTelemetry(
      capturedFps: 60,
      encodedFps: 59,
      bitrateKbps: 41000,
      pipeline: pipeline,
      bitrateTarget: 45000000,
      automaticBitrate: true,
      networkDelayMs: 4,
    );
    window.add(sample(60, rtt: 20, host: host), 0);
    window.add(sample(50, rtt: 30), 1000000);
    window.add(
      StreamStatsSample(
        width: 1264,
        height: 760,
        decodedFps: 58,
        appliedBitrate: 42000000,
        inputHostP50Ms: 6.1,
        inputFrameP95Ms: 48.2,
      ),
      2000000,
    );
    expect(window.due(29000000), isFalse);
    expect(window.due(30000000), isTrue);
    expect(window.size, (1264, 760));
    final report = window.take(30000000)!;
    expect(report['samples'], 3);
    expect(report['windowMs'], 30000);
    expect(report['decodeFps10'], 560);
    expect(report['decodeFpsMin10'], 500);
    expect(report['rttMs'], 25);
    expect(report['rttMaxMs'], 30);
    expect(report['captureFps10'], 600);
    expect(report['encodeFps10'], 590);
    expect(report['hostWorkUs'], 9200);
    expect(report['hostP95Us'], 11500);
    expect(report['encodeUs'], 4400);
    expect(report['captureMaxUs'], 9500);
    expect(report['encodeMaxUs'], 12250);
    expect(report['convertMaxUs'], isNull, reason: 'older host field absent');
    expect(report['decodeUs'], 2100);
    expect(report['gpuConvertUs'], 1400);
    expect(report['gpuWaitUs'], 1100);
    expect(report['publishDelayUs'], 4600);
    expect(report['receiveKbps'], 18400);
    expect(report['inputHostP50Us'], 6100);
    expect(report['inputFrameP95Us'], 48200);
    expect(report['inputHostP95Us'], isNull);
    expect(report['bitrateKbps'], 42000);
    expect(report['targetKbps'], isNull, reason: 'last sample had no host');
    expect(report['auto'], isNull);
    expect(report.keys.every(streamStatsFields.contains), isTrue);
    expect(window.samples, 0);
    expect(window.take(31000000), isNull);
  });

  test('A window tells the ceiling an automatic rate had; a fixed rate has none', () {
    for (final automatic in [true, false]) {
      final window = StreamStatsWindow(firstPeriod: const Duration(seconds: 2));
      window.add(
        sample(
          30,
          host: HostStreamTelemetry.parse({
            'capturedFps': 30,
            'encodedFps': 30,
            'bitrateKbps': 5100,
            'bitrateTarget': automatic ? 5200000 : 8000000,
            'bitrateMode': automatic ? 'auto' : 'fixed',
            if (automatic) 'bitrateMax': 8000000,
          }),
        ),
        0,
      );
      final report = window.take(2000000)!;
      expect(
        (report['auto'], report['targetKbps'], report['ceilingKbps']),
        automatic ? (true, 5200, 8000) : (false, 8000, null),
      );
      expect(report.keys.every(streamStatsFields.contains), isTrue);
    }
  });

  test('A window reports texture pacing and how the client renders', () {
    final window = StreamStatsWindow(firstPeriod: const Duration(seconds: 10));
    StreamStatsSample paced(
      double wait,
      double upload,
      int queued,
      int skipped, {
      bool? gpu = false,
    }) => StreamStatsSample(
      width: 1264,
      height: 760,
      decodedFps: 37,
      textureFps: 37,
      textureWaitMs: wait,
      textureUploadMs: upload,
      textureQueuedFrames: queued,
      skippedFrames: skipped,
      gpuHardware: gpu,
      remoteSession: true,
      texturePath: 0,
      displayHz: 32,
      wlanMode: 1,
      wlanError: 0,
      wlanScans: queued > 0 ? 1 : 0,
      decodeTier: 2,
      decodeChoice: 4,
      decodeVendor: 0x8086,
    );
    window.add(paced(9.5, .18, 16, 0), 0);
    window.add(paced(16.5, .22, 18, 2), 1000000);
    window.add(
      StreamStatsSample(width: 1264, height: 760, decodedFps: 37),
      2000000,
    );
    final report = window.take(10000000)!;
    expect(report['textureWaitUs'], 13000);
    expect(report['textureUploadUs'], 200);
    expect(report['queuedFrames'], 34);
    expect(report['skippedFrames'], 2);
    // Scans of this PC's Wi-Fi are summed over the window's readings.
    expect(report['wlanScans'], 2);
    // Render facts come from the window's last reading only.
    expect(report['gpuHardware'], isNull);
    expect(report['remoteSession'], isNull);
    expect(report.keys.every(streamStatsFields.contains), isTrue);
    window.add(paced(4, .5, 0, 0, gpu: true), 11000000);
    final next = window.take(21000000)!;
    expect(next['gpuHardware'], isTrue);
    expect(next['remoteSession'], isTrue);
    expect(next['texturePath'], 0);
    expect(next['displayHz'], 32);
    expect(next['wlanMode'], 1);
    expect(next['wlanError'], 0);
    expect(next['wlanScans'], 0);
    expect(next['decodeTier'], 2);
    expect(next['decodeChoice'], 4, reason: 'the newest sample says');
    expect(next['decodeVendor'], 0x8086);
    expect(next['queuedFrames'], 0);
    expect(next['textureWaitUs'], 4000);
  });

  test('a window tells what could hold the app\'s thread, once', () {
    final window = StreamStatsWindow(firstPeriod: const Duration(seconds: 10));
    StreamStatsSample told({
      int? wlan,
      int? gpu,
      int? wait,
      int? held,
      int? kind,
      int? message,
    }) => StreamStatsSample(
          width: 1264,
          height: 760,
          decodedFps: 60,
          wlanAnswerMs: wlan,
          gpuPrepareMs: gpu,
          keyWaitMs: wait,
          heldCallMs: held,
          heldCall: kind,
          heldMessage: message,
        );
    window.add(told(gpu: 0, held: 640, kind: 1, wait: 640), 0);
    window.add(told(wait: 120, wlan: 7400, held: 300, kind: 10, message: 15), 1000000);
    window.add(told(), 2000000);
    final report = window.take(10000000)!;
    expect(report['wlanAnswerMs'], 7400);
    expect(report['gpuPrepareMs'], 0);
    expect(report['keyWaitMs'], 640, reason: 'the longest');
    expect(report['heldCallMs'], 640, reason: 'the longest');
    expect(report['heldCall'], 1, reason: 'and its own kind');
    expect(report.containsKey('heldMessage'), isFalse);
    const keys = [
      'wlanAnswerMs',
      'gpuPrepareMs',
      'keyWaitMs',
      'heldCallMs',
      'heldCall',
      'heldMessage',
    ];
    expect(streamStatsFields, containsAll(keys));
    final server = File('../../server/src/client-diagnostics.mjs').readAsStringSync();
    for (final key in keys) {
      expect(server, contains("'$key'"), reason: 'the broker keeps $key');
    }
    window.add(told(), 11000000);
    final quiet = window.take(21000000)!;
    for (final key in keys) {
      expect(quiet.containsKey(key), isFalse, reason: key);
    }
    window.add(told(held: 300, kind: 10, message: 275), 22000000);
    expect(window.take(32000000)!['heldMessage'], 275);
  });

  test('wlan-watch-v1: a window reports the Wi-Fi link and what went with its scans', () {
    final window = StreamStatsWindow(firstPeriod: const Duration(seconds: 10));
    StreamStatsSample link({
      int? channel,
      int? negDbm,
      int? mbps,
      int? links,
      int? hops,
      int? rearms,
      int? set,
      int? location,
      int? locationMs,
    }) => StreamStatsSample(
      width: 1264,
      height: 760,
      decodedFps: 60,
      wlanMode: 1,
      wlanError: 0,
      wlanScans: set == null ? 0 : 1,
      wlanChannel: channel,
      wlanNegDbm: negDbm,
      wlanLinkMbps: mbps,
      wlanLinks: links,
      wlanHops: hops,
      wlanRearms: rearms,
      wlanScanSet: set,
      wlanScanLocation: location,
      wlanScanLocationMs: locationMs,
    );
    window.add(link(channel: 149, negDbm: 52, mbps: 866, links: 0, hops: 0, rearms: 0), 0);
    window.add(
      link(channel: 36, negDbm: 71, mbps: 144, links: 1, hops: 1, set: 0, location: 2),
      1000000,
    );
    window.add(
      link(negDbm: 60, mbps: 400, links: 0, hops: 1, rearms: 1, set: 2, location: 1, locationMs: 3900),
      2000000,
    );
    window.add(link(mbps: 650, links: 0, hops: 0, set: 1, location: 0), 3000000);
    final report = window.take(10000000)!;
    expect(report['wlanScans'], 3);
    expect(report['wlanChannel'], 36, reason: 'the last one known, not a later gap');
    expect(report['wlanNegDbm'], 71, reason: 'the weakest signal of the window');
    expect(report['wlanLinkMbps'], 144, reason: 'the lowest link speed of the window');
    expect(report['wlanLinks'], 1);
    expect(report['wlanHops'], 2);
    expect(report['wlanRearms'], 1);
    expect(report['wlanScanSet'], 3, reason: 'every setting a scan found lost');
    expect(report['wlanScanLocation'], 1, reason: 'a beginning says more than a use going on');
    expect(report['wlanScanLocationMs'], 3900);
    expect(report.keys.every(streamStatsFields.contains), isTrue);

    // A window without a scan or a sample says nothing of them: no zero is made up.
    window.add(link(links: 0, hops: 0, rearms: 0), 11000000);
    final quiet = window.take(21000000)!;
    for (final key in [
      'wlanChannel',
      'wlanNegDbm',
      'wlanLinkMbps',
      'wlanScanSet',
      'wlanScanLocation',
      'wlanScanLocationMs',
    ]) {
      expect(quiet.containsKey(key), isFalse, reason: key);
    }
    expect(quiet['wlanLinks'], 0);
    expect(quiet['wlanHops'], 0);
    expect(quiet['wlanRearms'], 0);

    // A use that was only going on carries no time.
    window.add(link(channel: 6, set: 0, location: 2), 22000000);
    window.add(link(channel: 6, set: 0, location: 0), 23000000);
    final going = window.take(32000000)!;
    expect(going['wlanScanLocation'], 2);
    expect(going.containsKey('wlanScanLocationMs'), isFalse);
    expect(going['wlanScanSet'], 0);

    // The broker keeps every one of them.
    final server = File('../../server/src/client-diagnostics.mjs').readAsStringSync();
    for (final key in [
      'wlanChannel',
      'wlanNegDbm',
      'wlanLinkMbps',
      'wlanLinks',
      'wlanHops',
      'wlanRearms',
      'wlanScanSet',
      'wlanScanLocation',
      'wlanScanLocationMs',
    ]) {
      expect(server.contains("'$key'"), isTrue, reason: key);
      expect(streamStatsFields.contains(key), isTrue, reason: key);
    }
  });

  test('A window reports where input -> frame goes (latest host and client shares)', () {
    final window = StreamStatsWindow(firstPeriod: const Duration(seconds: 10));
    HostStreamTelemetry host(double capture) => HostStreamTelemetry(
      capturedFps: 60,
      encodedFps: 60,
      bitrateKbps: 4000,
      inputFrame: HostInputFrameMetrics(
        samples: 9,
        injectToCaptureP50Ms: capture,
        injectToCaptureP95Ms: capture * 2,
        captureToEncodedP50Ms: 2.25,
        captureToEncodedP95Ms: 5.5,
      ),
    );
    window.add(
      StreamStatsSample(
        width: 1264,
        height: 760,
        decodedFps: 60,
        host: host(40),
        inputFrameP50Ms: 59,
        inputPushP50Ms: .8,
        inputDecodeP50Ms: 1.6,
      ),
      0,
    );
    window.add(
      StreamStatsSample(
        width: 1264,
        height: 760,
        decodedFps: 60,
        host: host(31.5),
      ),
      1000000,
    );
    window.add(
      const StreamStatsSample(width: 1264, height: 760, decodedFps: 60),
      2000000,
    );
    final report = window.take(10000000)!;
    expect(report['hostInputCaptureP50Us'], 31500, reason: 'latest host value');
    expect(report['hostInputCaptureP95Us'], 63000);
    expect(report['hostCaptureEncodedP50Us'], 2250);
    expect(report['hostCaptureEncodedP95Us'], 5500);
    expect(report['inputPushP50Us'], 800);
    expect(report['inputDecodeP50Us'], 1600);
    expect(report['inputFrameP50Us'], 59000);
    expect(report.keys.every(streamStatsFields.contains), isTrue);
    window.add(
      const StreamStatsSample(width: 1264, height: 760, decodedFps: 60),
      11000000,
    );
    final next = window.take(21000000)!;
    expect(next.containsKey('hostInputCaptureP50Us'), isFalse);
    expect(next.containsKey('inputPushP50Us'), isFalse);
  });

  test('A window reports the Host split of input -> capture at the WGC frame arrival (latest)', () {
    final window = StreamStatsWindow(firstPeriod: const Duration(seconds: 10));
    HostStreamTelemetry host(double arrived) => HostStreamTelemetry(
      capturedFps: 60,
      encodedFps: 60,
      bitrateKbps: 4000,
      inputFrame: HostInputFrameMetrics(
        samples: 9,
        injectToCaptureP50Ms: 40,
        injectToCaptureP95Ms: 60,
        captureToEncodedP50Ms: 2.25,
        captureToEncodedP95Ms: 5.5,
        arrivedSamples: 8,
        arrivedUnknown: 1,
        injectToArrivedP50Ms: arrived,
        injectToArrivedP95Ms: arrived + 10,
        arrivedToCaptureP50Ms: 1.5,
        arrivedToCaptureP95Ms: 7.25,
      ),
    );
    window.add(StreamStatsSample(width: 1264, height: 760, decodedFps: 60, host: host(38)), 0);
    window.add(StreamStatsSample(width: 1264, height: 760, decodedFps: 60, host: host(36.5)), 1000000);
    final report = window.take(10000000)!;
    expect(report['hostInputArrivedP50Us'], 36500, reason: 'latest host value');
    expect(report['hostInputArrivedP95Us'], 46500);
    expect(report['hostArrivedCaptureP50Us'], 1500);
    expect(report['hostArrivedCaptureP95Us'], 7250);
    expect(report['hostArrivedSamples'], 8);
    expect(report['hostArrivedUnknown'], 1);
    expect(report['hostInputCaptureP95Us'], 60000);
    expect(report.keys.every(streamStatsFields.contains), isTrue);
    // A Host without the split: no fields, not zeros.
    final older = StreamStatsWindow(firstPeriod: const Duration(seconds: 10));
    older.add(
      const StreamStatsSample(
        width: 1264,
        height: 760,
        decodedFps: 60,
        host: HostStreamTelemetry(
          capturedFps: 60,
          encodedFps: 60,
          bitrateKbps: 4000,
          inputFrame: HostInputFrameMetrics(
            samples: 9,
            injectToCaptureP50Ms: 40,
            injectToCaptureP95Ms: 60,
            captureToEncodedP50Ms: 2.25,
            captureToEncodedP95Ms: 5.5,
          ),
        ),
      ),
      0,
    );
    final plain = older.take(10000000)!;
    expect(plain['hostInputCaptureP50Us'], 40000);
    expect(plain.keys.where((key) => key.contains('Arrived')), isEmpty);
  });

  test('A window reports the tagged packet after the encoder (host send, relay, transfer, size)', () {
    final window = StreamStatsWindow(firstPeriod: const Duration(seconds: 10));
    window.add(
      const StreamStatsSample(
        width: 1580,
        height: 892,
        decodedFps: 7,
        host: HostStreamTelemetry(
          capturedFps: 18,
          encodedFps: 7,
          bitrateKbps: 900,
          inputSend: SendPathMetrics(
            samples: 6,
            firstP50Ms: 1.2,
            firstP95Ms: 4.1,
            secondP50Ms: .3,
            secondP95Ms: 2.6,
          ),
          relayForward: SendPathMetrics(
            samples: 6,
            firstP50Ms: .4,
            firstP95Ms: 1.9,
          ),
        ),
        inputTransferP50Ms: 9.8,
        inputTransferP95Ms: 31,
        inputFrameBytes: 48211,
        inputDownlinkP50Ms: 11.4,
        inputDownlinkP95Ms: 52,
      ),
      0,
    );
    final report = window.take(10000000)!;
    expect(report['hostSendQueueP50Us'], 1200);
    expect(report['hostSendQueueP95Us'], 4100);
    expect(report['hostSendWriteP50Us'], 300);
    expect(report['hostSendWriteP95Us'], 2600);
    expect(report['relayForwardP50Us'], 400);
    expect(report['relayForwardP95Us'], 1900);
    expect(report['inputTransferP50Us'], 9800);
    expect(report['inputTransferP95Us'], 31000);
    expect(report['inputFrameBytes'], 48211);
    expect(report['inputDownlinkP50Us'], 11400);
    expect(report['inputDownlinkP95Us'], 52000);
    expect(report.keys.every(streamStatsFields.contains), isTrue);
    window.add(
      const StreamStatsSample(width: 1580, height: 892, decodedFps: 7),
      11000000,
    );
    final next = window.take(21000000)!;
    for (final key in [
      'hostSendQueueP50Us',
      'relayForwardP50Us',
      'inputTransferP50Us',
      'inputFrameBytes',
    ]) {
      expect(next.containsKey(key), isFalse, reason: key);
    }
  });

  test('A window reports the slowest Host leg of the ping the relay measured', () {
    // rttMaxMs is this PC -> relay -> Host and back; rttHostMaxMs is the
    // relay's own relay -> Host -> relay share of it.
    final window = StreamStatsWindow(firstPeriod: const Duration(seconds: 10));
    StreamStatsSample tick(double rtt, [int? hostRtt]) => StreamStatsSample(
      width: 1920,
      height: 1080,
      decodedFps: 60,
      rttMs: rtt,
      rttHostMaxMs: hostRtt,
    );
    window.add(tick(21, 4), 0);
    window.add(tick(3214, 3190), 1000000);
    window.add(tick(22), 2000000);
    window.add(tick(25, 6), 3000000);
    final report = window.take(10000000)!;
    expect(report['rttMaxMs'], 3214);
    expect(report['rttHostMaxMs'], 3190);
    expect(streamStatsFields, contains('rttHostMaxMs'));
    expect(report.keys.every(streamStatsFields.contains), isTrue);
    // Nothing measured in the next window (an older broker, or no pong).
    window.add(tick(20), 11000000);
    window.add(tick(1300), 12000000);
    final next = window.take(21000000)!;
    expect(next['rttMaxMs'], 1300);
    expect(next.containsKey('rttHostMaxMs'), isFalse);
    // Zero is a measurement.
    window.add(tick(20, 0), 22000000);
    expect(window.take(52000000)!['rttHostMaxMs'], 0);
  });

  test('stream.stats carries the relay Host leg only as a bounded integer', () {
    const stats = {'capturedFps': 60, 'encodedFps': 60, 'bitrateKbps': 9000};
    expect(HostStreamTelemetry.parse(stats)!.relayHostRttMaxMs, isNull);
    for (final value in [0, 1300, 60000]) {
      expect(
        HostStreamTelemetry.parse({
          ...stats,
          'relayHostRttMaxMs': value,
        })!.relayHostRttMaxMs,
        value,
      );
    }
    for (final Object? bad in [-1, 60001, 12.5, '1300', null, true]) {
      final parsed = HostStreamTelemetry.parse({
        ...stats,
        'relayHostRttMaxMs': bad,
      });
      expect(parsed, isNotNull, reason: 'the statistics themselves stay');
      expect(parsed!.relayHostRttMaxMs, isNull, reason: '$bad');
    }
  });

  test('A window reports backpressure that no longer ends the stream', () {
    final window = StreamStatsWindow(firstPeriod: const Duration(seconds: 10));
    StreamStatsSample tick({int? waits, int? dropped}) => StreamStatsSample(
      width: 1920,
      height: 1080,
      decodedFps: 60,
      mediaWaits: waits,
      audioDroppedFrames: dropped,
    );
    window.add(tick(waits: 0, dropped: 0), 0);
    window.add(tick(waits: 3, dropped: 960), 1000000);
    window.add(tick(waits: 1, dropped: 1920), 2000000);
    window.add(tick(), 3000000);
    final report = window.take(10000000)!;
    expect(report['mediaWaits'], 4);
    // 2880 frames of 48 kHz audio dropped = 60 ms.
    expect(report['audioDropMs'], 60);
    expect(report.keys.every(streamStatsFields.contains), isTrue);
    window.add(tick(), 11000000);
    final quiet = window.take(21000000)!;
    expect(quiet.containsKey('mediaWaits'), isFalse);
    expect(quiet.containsKey('audioDropMs'), isFalse);
  });

  test(
    'Diagnostics keep only the bounded integer/boolean statistics fields',
    () async {
      final sent = <Map<String, Object?>>[];
      final diagnostics = ClientDiagnostics(
        send: (report) async {
          sent.add(report);
          return DiagnosticDelivery.accepted;
        },
        desktopId: 'pve-149',
        mode: 'stream',
        version: () => '0.4.62+76',
      );
      diagnostics.record(
        'streamStats',
        values: {
          'decodeFps10': 598,
          'auto': true,
          'width': 1264,
          'secretText': 'PRIVATE_SENTINEL',
          'rttMs': -1,
          'receiveKbps': 1 << 40,
          'ok': true,
          'gpuHardware': false,
          'texturePath': 0,
          'textureWaitUs': 13000,
          'monitors': 2,
          'adapterName': 'PRIVATE_ADAPTER',
        },
        sessionId: '614c03e4-5595-4d77-a075-f6a61cfc4e8b',
      );
      await diagnostics.flush();
      diagnostics.close();
      final events = (sent.single['events'] as List)
          .cast<Map<String, Object?>>();
      final stats = events.singleWhere((e) => e['event'] == 'streamStats');
      expect(stats['values'], {
        'decodeFps10': 598,
        'auto': true,
        'width': 1264,
        'gpuHardware': false,
        'texturePath': 0,
        'textureWaitUs': 13000,
        'monitors': 2,
      });
      expect(jsonEncode(sent).contains('PRIVATE_ADAPTER'), isFalse);
      expect(jsonEncode(sent).contains('PRIVATE_SENTINEL'), isFalse);
      expect(stats['sessionId'], '614c03e4-5595-4d77-a075-f6a61cfc4e8b');
    },
  );

  testWidgets(
    'A streaming session sends its window through the sink when due and on close',
    (t) async {
      final socket = SessionSocket(), media = RecoveryMedia();
      final clock = ManualClock();
      final reports = <Map<String, Object>>[];
      final current = RemoteSession(
        connection: BrokerConnection(
          sessionId: 'qa-session',
          webSocketUrl: Uri.parse(
            'wss://cloud.example.com/api/v1/sessions/qa-session',
          ),
          options: selectedOptions,
        ),
        token: 'fixture-only-token',
        media: media,
        clock: clock,
        dialer: (_, _) async => socket,
        statsSink: reports.add,
      );
      unawaited(current.start());
      await t.pump();
      socket.incoming.add(jsonEncode(info));
      await t.pump();
      var answered = 0, second = 0;
      Future<void> advance(int seconds) async {
        for (var i = 0; i < seconds; i++) {
          clock.now = ++second * 1000000;
          expect(current.closed, isFalse, reason: current.error);
          // A live host answers each liveness ping.
          for (; answered < socket.sent.length; answered++) {
            final sent = socket.sent[answered];
            if (sent['type'] == 'ping') {
              socket.incoming.add(
                jsonEncode({'type': 'pong', 'id': sent['id']}),
              );
            }
          }
          socket.incoming.add(packet());
          await t.pump(const Duration(seconds: 1));
        }
      }

      await advance(14);
      expect(current.frameReady, isTrue, reason: current.error);
      expect(reports, hasLength(1), reason: 'a short first window');
      expect(reports.first['width'], 1280);
      expect(reports.first['samples'] as int, inInclusiveRange(9, 11));
      expect(reports.first.keys.every(streamStatsFields.contains), isTrue);
      await advance(30);
      expect(reports, hasLength(2), reason: 'then 30 s windows');
      expect(reports[1]['samples'] as int, inInclusiveRange(29, 31));
      // Closing the window flushes the partial window before diagnostics close.
      await advance(4);
      current.flushStats();
      expect(reports, hasLength(3));
      current.flushStats();
      expect(reports, hasLength(3), reason: 'nothing new to report');
      await current.close();
      expect(reports, hasLength(3));
      await media.events.close();
    },
  );

  testWidgets(
    'A session keeps the largest relay Host leg of every stream.stats in the window',
    (t) async {
      final socket = SessionSocket(), media = RecoveryMedia();
      final clock = ManualClock();
      final reports = <Map<String, Object>>[];
      final current = RemoteSession(
        connection: BrokerConnection(
          sessionId: 'qa-session',
          webSocketUrl: Uri.parse(
            'wss://cloud.example.com/api/v1/sessions/qa-session',
          ),
          options: selectedOptions,
        ),
        token: 'fixture-only-token',
        media: media,
        clock: clock,
        dialer: (_, _) async => socket,
        statsSink: reports.add,
      );
      unawaited(current.start());
      await t.pump();
      socket.incoming.add(jsonEncode(info));
      await t.pump();
      var answered = 0, second = 0;
      // One second of streaming; `hostLegs` are the relay's values of the
      // stream.stats that arrive within it (null: a message without one).
      Future<void> advance(int seconds, {List<int?> hostLegs = const []}) async {
        for (var i = 0; i < seconds; i++) {
          clock.now = ++second * 1000000;
          expect(current.closed, isFalse, reason: current.error);
          for (; answered < socket.sent.length; answered++) {
            final sent = socket.sent[answered];
            if (sent['type'] == 'ping') {
              socket.incoming.add(
                jsonEncode({'type': 'pong', 'id': sent['id']}),
              );
            }
          }
          for (final leg in i == 0 ? hostLegs : const <int?>[]) {
            socket.incoming.add(
              jsonEncode({
                'type': 'stream.stats',
                'capturedFps': 60,
                'encodedFps': 60,
                'bitrateKbps': 9000,
                'relayHostRttMaxMs': ?leg,
              }),
            );
          }
          socket.incoming.add(packet());
          await t.pump(const Duration(seconds: 1));
        }
      }

      await advance(5);
      // Three statistics within one second: the middle one is not lost, and
      // a later message without the member does not clear it.
      await advance(1, hostLegs: [12, 3190, 40, null]);
      await advance(8);
      expect(reports, hasLength(1));
      expect(reports.first['rttHostMaxMs'], 3190);
      expect(reports.first.keys.every(streamStatsFields.contains), isTrue);
      // The next window: statistics without the member (no pong was timed).
      await advance(1, hostLegs: [null]);
      await advance(29);
      expect(reports, hasLength(2));
      expect(reports[1].containsKey('rttHostMaxMs'), isFalse);
      expect(reports[1]['captureFps10'], 600, reason: 'the statistics arrived');
      await current.close();
      await media.events.close();
    },
  );

  testWidgets(
    'wlan-watch-v1: a session takes the engine readings of the Wi-Fi link inside their bounds',
    (t) async {
      final socket = SessionSocket(), media = WlanMedia();
      final clock = ManualClock();
      final reports = <Map<String, Object>>[];
      final current = RemoteSession(
        connection: BrokerConnection(
          sessionId: 'qa-session',
          webSocketUrl: Uri.parse(
            'wss://cloud.example.com/api/v1/sessions/qa-session',
          ),
          options: selectedOptions,
        ),
        token: 'fixture-only-token',
        media: media,
        clock: clock,
        dialer: (_, _) async => socket,
        statsSink: reports.add,
      );
      unawaited(current.start());
      await t.pump();
      socket.incoming.add(jsonEncode(info));
      await t.pump();
      var answered = 0, second = 0;
      Future<void> advance(int seconds, [Map<String, dynamic>? wlan]) async {
        for (var i = 0; i < seconds; i++) {
          clock.now = ++second * 1000000;
          expect(current.closed, isFalse, reason: current.error);
          for (; answered < socket.sent.length; answered++) {
            final sent = socket.sent[answered];
            if (sent['type'] == 'ping') {
              socket.incoming.add(
                jsonEncode({'type': 'pong', 'id': sent['id']}),
              );
            }
          }
          if (wlan != null) media.wlan = wlan;
          socket.incoming.add(packet());
          await t.pump(const Duration(seconds: 1));
        }
      }

      const steady = {
        'wlanMode': 1,
        'wlanError': 0,
        'wlanScans': 0,
        'wlanChannel': 149,
        'wlanNegDbm': 52,
        'wlanLinkMbps': 866,
        'wlanLinks': 0,
        'wlanHops': 0,
        'wlanRearms': 0,
      };
      await advance(4, steady);
      // The second of a scan: the signal and the link speed dip, the record follows.
      await advance(1, {
        ...steady,
        'wlanScans': 1,
        'wlanRearms': 1,
        'wlanNegDbm': 70,
        'wlanLinkMbps': 433,
        'wlanScanSet': 0,
        'wlanScanLocation': 1,
        'wlanScanLocationMs': 4100,
      });
      expect(current.wlanScanLocationTick, 1);
      expect(current.wlanScanLocationMsTick, 4100);
      // Values no engine of ours writes: each is dropped, none becomes a number.
      await advance(1, {
        'wlanMode': 1,
        'wlanError': 0,
        'wlanScans': 0,
        'wlanChannel': 0,
        'wlanNegDbm': 'x',
        'wlanLinkMbps': 1 << 40,
        'wlanLinks': -1,
        'wlanHops': 100001,
        'wlanRearms': -2,
        'wlanScanSet': 4,
        'wlanScanLocation': 3,
        'wlanScanLocationMs': 60001,
      });
      expect(current.wlanChannel, isNull);
      expect(current.wlanNegDbm, isNull);
      expect(current.wlanLinkMbps, isNull);
      expect(current.wlanLinksTick, isNull);
      expect(current.wlanHopsTick, isNull);
      expect(current.wlanRearmsTick, isNull);
      expect(current.wlanScanSetTick, isNull);
      expect(current.wlanScanLocationTick, isNull);
      expect(current.wlanScanLocationMsTick, isNull);
      await advance(8, steady);
      expect(reports, hasLength(1));
      final report = reports.first;
      expect(report['wlanScans'], 1);
      expect(report['wlanChannel'], 149);
      expect(report['wlanNegDbm'], 70);
      expect(report['wlanLinkMbps'], 433);
      expect(report['wlanLinks'], 0);
      expect(report['wlanHops'], 0);
      expect(report['wlanRearms'], 1);
      expect(report['wlanScanSet'], 0);
      expect(report['wlanScanLocation'], 1);
      expect(report['wlanScanLocationMs'], 4100);
      expect(report.keys.every(streamStatsFields.contains), isTrue);
      // A PC on a cable: the engine sends none of them, and a window of such
      // readings alone has none (the second window still began on Wi-Fi).
      const cable = {'wlanMode': 0, 'wlanError': 0, 'wlanScans': 0};
      await advance(30, cable);
      expect(reports, hasLength(2));
      await advance(30, cable);
      expect(reports, hasLength(3));
      expect(reports[2]['wlanMode'], 0);
      expect(
        reports[2].keys.where((key) => key.startsWith('wlan')).toSet(),
        {'wlanMode', 'wlanError', 'wlanScans'},
      );
      await current.close();
      await media.events.close();
    },
  );
}

class WlanMedia extends RecoveryMedia {
  Map<String, dynamic> wlan = const {};
  @override
  Future<Map<String, dynamic>> stats() async => {
    ...await super.stats(),
    ...wlan,
  };
}
