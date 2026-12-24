// show-rate-v1: how many pictures a second this PC shows. The rule, its
// records and their file, the counters of a statistics reading, the rate a
// new connection asks for and the facts its first ready record carries.
// Injected files, clocks and decoder answers only: no engine, device or Host.
import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:ui' show FrameTiming;

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/connect_timing.dart';
import 'package:multitap_client/data/frame_watch.dart';
import 'package:multitap_client/data/product_log.dart';
import 'package:multitap_client/data/show_rate.dart';
import 'package:multitap_client/data/show_rate_settings.dart';
import 'package:multitap_client/data/stream_capacity.dart';
import 'package:multitap_client/data/stream_size.dart';
import 'package:multitap_client/data/stream_stats_report.dart';

/// One second of a stream asked for [rate] on a presenter that drew one
/// picture every [takeMs] while pictures waited.
ShowReading? _second({
  int rate = 144,
  int? displayHz = 180,
  int pictures = 141,
  int lost = 14,
  int takes = 127,
  int timed = 33,
  double takeMs = 7.7,
}) => ShowRateRule.read(
  rate: rate,
  displayHz: displayHz,
  seconds: 1,
  pictures: pictures,
  lost: lost,
  takes: takes,
  timed: timed,
  timedMs: timed * takeMs,
);

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();

  group('show-rate-v1 reading', () {
    test('graphics that are full: fewer pictures drawn than asked, and pictures lost', () {
      // Field 2026-12-24: 144 asked on a 180 Hz monitor, 127-130 shown.
      final reading = _second()!;
      expect(reading.behind, isTrue);
      expect(reading.capacity, closeTo(129.9, 0.1));
      expect(reading.shown, 127, reason: 'the pictures that arrived less those never shown');
    });

    test('pictures that arrive bunched on a free presenter change nothing', () {
      // The presenter answers in one refresh of the 180 Hz monitor; the queue
      // still dropped some of a burst.
      final reading = _second(lost: 10, takes: 131, timed: 43, takeMs: 1000 / 180)!;
      expect(reading.behind, isFalse);
      expect(reading.capacity, closeTo(180, 0.1));
    });

    test('too few timed takes to tell: the PC keeps up', () {
      final few = _second(lost: 0, takes: 141, timed: 7)!;
      expect(few.behind, isFalse);
      expect(few.capacity, isNull);
      expect(few.shown, 141);
      // A tenth of the takes at least.
      expect(_second(takes: 141, timed: 13)!.capacity, isNull);
      expect(_second(takes: 127, timed: 13)!.capacity, isNotNull);
      expect(_second(timed: 0, lost: 0)!.behind, isFalse);
    });

    test('slow drawing without lost pictures is not behind', () {
      final reading = _second(lost: 4)!;
      expect(reading.capacity, closeTo(129.9, 0.1));
      expect(reading.behind, isFalse, reason: 'under 3 % lost');
      expect(_second(lost: 5)!.behind, isTrue);
      // 95 % of the rate or more is the rate.
      expect(_second(takeMs: 1000 / 137)!.behind, isFalse);
      expect(_second(takeMs: 1000 / 136)!.behind, isTrue);
    });

    test('readings that say nothing about this PC at that rate', () {
      expect(_second(pictures: 100), isNull, reason: 'the game renders fewer');
      expect(_second(pictures: 122), isNull);
      expect(_second(pictures: 123), isNotNull);
      expect(_second(rate: 60, pictures: 60), isNull, reason: 'nothing slower is asked for');
      expect(_second(displayHz: 120), isNull, reason: 'a presenter paced slower than the stream');
      expect(_second(displayHz: null), isNull);
      expect(_second(displayHz: 144), isNotNull);
      expect(
        ShowRateRule.read(rate: 144, displayHz: 180, seconds: 0, pictures: 141, lost: 14, takes: 127, timed: 33, timedMs: 254),
        isNull,
      );
      expect(
        ShowRateRule.read(rate: 144, displayHz: 180, seconds: 1, pictures: 141, lost: -1, takes: 127, timed: 33, timedMs: 254),
        isNull,
      );
    });
  });

  group('show-rate-v1 someone at the stream', () {
    test('a reading counts while the user sent input in the last ten seconds', () {
      expect(ShowRateRule.present(null, 5000000), isFalse, reason: 'never: the window may be under another');
      expect(ShowRateRule.present(1000000, 1000000), isTrue);
      expect(ShowRateRule.present(1000000, 11000000), isTrue);
      expect(ShowRateRule.present(1000000, 11000001), isFalse, reason: 'a locked PC, a monitor asleep');
      expect(ShowRateRule.present(2000000, 1000000), isFalse);
      expect(ShowRateRule.presentSeconds, 10);
    });
  });

  group('show-rate-v1 record', () {
    const now = 1798000000;
    // [shown]: pictures shown in each second it was behind; [kept]: in each
    // second it kept up.
    ShowRateRecord record(double seconds, double behind, double capacity, {int shown = 122, int? kept, int at = now}) {
      final record = ShowRateRecord();
      for (var i = 0; i < seconds; i++) {
        record.add(1, ShowReading(i < behind, i < behind ? capacity : null, i < behind ? shown : kept ?? shown), at);
      }
      return record;
    }

    test('sums by time; a behind reading without a rate is ignored', () {
      final r = record(150, 130, 130);
      expect(r.seconds, 150);
      expect(r.behind, 130);
      expect(r.behindShare, closeTo(130 / 150, 1e-9));
      expect(r.capacity, closeTo(130, 1e-9));
      expect(r.shownRate, closeTo(122, 1e-9), reason: 'the pictures it showed, behind or not');
      expect(r.at, now);
      r.add(1, const ShowReading(true, null), now + 5);
      r.add(1, const ShowReading(true, 130, -1), now + 5);
      r.add(1, const ShowReading(false, null, -1), now + 5);
      r.add(double.nan, const ShowReading(false, null), now + 5);
      r.add(0, const ShowReading(false, null), now + 5);
      expect(r.seconds, 150);
      expect(r.at, now);
      r.add(1, const ShowReading(false, 180, 144), now + 9);
      expect(r.seconds, 151);
      expect(r.behind, 130);
      expect(r.shownRate, closeTo((150 * 122 + 144) / 151, 1e-9), reason: 'a reading that keeps up counts too');
      expect(r.at, now + 9);
      r.add(1, const ShowReading(false, null), now - 100);
      expect(r.at, now + 9, reason: 'an earlier reading does not make it older');
      expect(ShowRateRecord().shownRate, 0);
    });

    test('older streams count half once the record is full', () {
      final r = record(1800, 1800, 130);
      expect(r.seconds, 1800);
      r.add(1, const ShowReading(false, null), now);
      expect(r.seconds, closeTo(900.5, 1e-9));
      expect(r.behind, 900);
      expect(r.capacity, closeTo(130, 1e-9));
      expect(r.shownRate, closeTo(1800 * 122 / 1801, 1e-9));
    });

    test('a stored record is read back; a malformed one is none', () {
      final r = record(150, 130, 129.87);
      final back = ShowRateRecord.parse(jsonDecode(jsonEncode(r.toJson())))!;
      expect(back.seconds, 150);
      expect(back.behind, 130);
      expect(back.capacity, closeTo(129.87, 0.001));
      expect(back.shownRate, closeTo(122, 0.001));
      expect(back.at, now);
      expect(r.toJson().keys, ['seconds', 'behind', 'drawn', 'shown', 'at']);
      for (final bad in <Object?>[
        null,
        7,
        {'seconds': 10, 'behind': 11, 'drawn': 100, 'shown': 100, 'at': now},
        {'seconds': 10, 'behind': 5, 'drawn': 5001, 'shown': 600, 'at': now},
        {'seconds': 10, 'behind': 5, 'drawn': 600, 'shown': 10001, 'at': now},
        {'seconds': -1, 'behind': 0, 'drawn': 0, 'shown': 0, 'at': now},
        {'seconds': 10, 'behind': 5, 'drawn': 600, 'shown': 600},
        {'seconds': 10, 'behind': 5, 'shown': 600, 'at': now},
        {'seconds': 10, 'behind': 5, 'drawn': 600, 'at': now},
        {'seconds': 10, 'behind': 5, 'drawn': 600, 'shown': 600, 'at': -1},
        {'seconds': 10, 'behind': 5, 'drawn': 600, 'shown': 600, 'at': 1.5},
        {'seconds': '10', 'behind': 5, 'drawn': 600, 'shown': 600, 'at': now},
      ]) {
        expect(ShowRateRecord.parse(bad), isNull, reason: '$bad');
      }
    });

    test('a record reads its own output back however often it was halved', () {
      // One bad minute, then weeks of streams that kept up: the behind part
      // shrinks with every halving until the file's three decimals lose it.
      final r = record(60, 60, 130);
      var halvings = 0;
      for (var hours = 0; hours < 40; hours++) {
        for (var i = 0; i < 3600; i++) {
          final before = r.seconds;
          r.add(1, const ShowReading(false, null, 144), now);
          if (r.seconds < before) halvings++;
          final back = ShowRateRecord.parse(jsonDecode(jsonEncode(r.toJson())));
          if (back == null) fail('after $halvings halvings the record does not read back: ${r.toJson()}');
        }
      }
      expect(halvings, greaterThan(40));
      expect(r.behind, 0);
      expect(r.capacity, 0);
      expect(r.seconds, greaterThan(900));
      expect(r.shownRate, closeTo(144, 0.01), reason: 'what it showed is still on record');
    });

    test('a rate the PC cannot show holds the next connection under it', () {
      // 144 asked; 122 shown, and in most of the time 130 a second drawn: 120.
      expect(ShowRateRule.cap({144: record(350, 300, 130)}, now), 120);
      expect(ShowRateRule.cap({144: record(299, 299, 130)}, now), 0, reason: 'under five minutes decides nothing');
      expect(ShowRateRule.cap({144: record(300, 300, 130)}, now), 120);
      expect(ShowRateRule.cap({144: record(600, 299, 130)}, now), 0, reason: 'behind in under half of the time');
      expect(ShowRateRule.cap({144: record(600, 300, 130)}, now), 120);
      expect(ShowRateRule.cap({}, now), 0);
      expect(ShowRateRule.enoughSeconds, 300);
    });

    test('a held rate is the listed rate just under what the PC showed: nine tenths of it at least', () {
      int cap(int asked, double capacity, int shown) =>
          ShowRateRule.cap({asked: record(300, 300, capacity, shown: shown)}, now);
      // The field PC: 144 asked, 121 to 130 shown.
      expect(cap(144, 130, 121), 120);
      expect(cap(144, 130, 130), 120);
      expect(cap(144, 130, 133), 120, reason: '133 x 0.9 = 119.7');
      expect(cap(144, 130, 134), 0, reason: '120 would take more than a tenth away');
      // A PC that keeps up but for a late frame now and then is not held,
      // whatever its takes read.
      expect(cap(144, 134, 137), 0);
      expect(cap(144, 110, 101), 120, reason: '90 would take more than a tenth of 101');
      expect(cap(144, 100, 99), 90);
      expect(cap(144, 95, 94), 90);
      expect(cap(144, 50, 40), 60, reason: 'never below 60');
      expect(cap(180, 150, 150), 144);
      expect(cap(180, 170, 173), 165);
      expect(cap(240, 200, 199), 180);
      expect(cap(240, 200, 201), 0);
      expect(cap(165, 150, 150), 144, reason: 'under the rate it cannot show');
      expect(ShowRateRule.held(120, record(300, 300, 100, shown: 99)), 90);
      expect(ShowRateRule.held(120, record(300, 300, 100, shown: 101)), 0);
      expect(ShowRateRule.held(60, record(300, 300, 40, shown: 40)), 0, reason: 'nothing is listed under 60');
      expect(ShowRateRule.holdShare, 0.9);
      // Every rate it cannot show counts: the slowest answer holds.
      expect(
        ShowRateRule.cap({180: record(300, 300, 150, shown: 150), 144: record(300, 300, 130)}, now),
        120,
      );
      // A held connection that is behind again goes further only when that
      // too keeps nine tenths of what it showed.
      expect(
        ShowRateRule.cap({144: record(300, 300, 130), 120: record(300, 300, 100, shown: 94)}, now),
        90,
      );
      expect(
        ShowRateRule.cap({144: record(300, 300, 130), 120: record(300, 300, 100, shown: 105)}, now),
        120,
      );
    });

    test('what the PC showed counts over all of its time at that rate, not only when it was behind', () {
      // Behind in half of ten minutes (122 shown), whole in the other half
      // (144 shown): 133 a second on the whole, and 120 is nine tenths of it.
      expect(ShowRateRule.cap({144: record(600, 300, 130, kept: 144)}, now), 120);
      // 126 shown while behind: 135 on the whole. Holding it to 120 would
      // take more than a tenth away, so it is not held.
      expect(ShowRateRule.cap({144: record(600, 300, 130, shown: 126, kept: 144)}, now), 0);
      expect(record(600, 300, 130, kept: 144).shownRate, closeTo(133, 1e-9));
    });

    test('a record not added to for a week is forgotten', () {
      final old = {144: record(300, 300, 130)};
      const week = ShowRateRule.forgetSeconds;
      expect(ShowRateRule.cap(old, now + week), 120);
      expect(ShowRateRule.cap(old, now + week + 1), 0);
      expect(week, 604800);
    });

    test('a record stamped ahead of the clock is not kept past its week', () {
      // The clock was a day ahead when the record was written, then set right.
      final ahead = {144: record(300, 300, 130, at: now + 86400)};
      expect(ShowRateRule.cap(ahead, now), 0);
      expect(ShowRateRule.fresh(ahead[144]!, now), isFalse);
      // A few minutes (a clock correction) are no such thing.
      expect(ShowRateRule.cap({144: record(300, 300, 130, at: now + 600)}, now), 120);
      expect(ShowRateRule.cap({144: record(300, 300, 130, at: now + 601)}, now), 0);
      // Merging drops it, so the file forgets it with the next write.
      final merged = ShowRateMemory(ahead).plus(ShowRateMemory(), now);
      expect(merged.isEmpty, isTrue);
    });
  });

  group('show-rate-v1 counters of a reading', () {
    Map<String, dynamic> totals({
      int decoded = 0,
      int hidden = 0,
      int taken = 0,
      int depth = 0,
      int backlog = 0,
      int stale = 0,
      int? stood,
      int replaced = 0,
      int republished = 0,
      int backlogTakes = 0,
      int timed = 0,
      double timedMs = 0,
    }) => {
      'decodedFrames': decoded,
      'hiddenDeferredFrames': hidden,
      'textureFrames': taken,
      'presentLostDepth': depth,
      'presentLostBacklog': backlog,
      'presentLostStale': stale,
      'presentLostStood': ?stood,
      'presentReplaced': replaced,
      'republishedFrames': republished,
      'backlogTakes': backlogTakes,
      'backlogIntervals': timed,
      'backlogIntervalMs': timedMs,
    };

    test('lifetime totals become what happened since the last reading', () {
      final counters = ShowCounters();
      expect(counters.read(totals()), isNull, reason: 'the first totals are where the counting starts');
      final first = counters.read(totals(decoded: 150, taken: 127, depth: 3, backlog: 10, stale: 1, replaced: 4, republished: 6, backlogTakes: 40, timed: 33, timedMs: 254))!;
      expect(first.pictures, 144, reason: 'a republish is the same picture again');
      expect(first.takes, 127);
      expect(first.lost, 14);
      expect(first.lostStood, 0, reason: 'a runner that does not count it');
      expect(first.timed, 33);
      expect(first.timedMs, 254);
      final second = counters.read(totals(decoded: 300, hidden: 10, taken: 250, depth: 5, backlog: 21, stale: 1, replaced: 4, republished: 8, backlogTakes: 85, timed: 70, timedMs: 540.5))!;
      expect(second.pictures, 138, reason: 'pictures kept for a hidden window are not for showing');
      expect(second.takes, 123);
      expect((second.lostDepth, second.lostBacklog, second.lostStale), (2, 11, 0));
      expect(second.replaced, 0);
      expect(second.republished, 2);
      expect(second.backlogTakes, 45);
      expect(second.timed, 37);
      expect(second.timedMs, closeTo(286.5, 1e-9));
      // Of the standing backlog, what a queue cost that stood under takes on time: part of it, never added to it.
      final stood = ShowCounters()..read(totals(backlog: 5, stood: 2));
      final third = stood.read(totals(backlog: 12, stood: 5))!;
      expect((third.lostBacklog, third.lostStood, third.lost), (7, 3, 7));
    });

    test('a new engine starts its totals again', () {
      final counters = ShowCounters();
      expect(counters.read(totals(decoded: 500, taken: 400, timed: 100, timedMs: 700)), isNull);
      // Without the reset the totals went back: no reading, then from there.
      expect(counters.read(totals(decoded: 20, taken: 18)), isNull);
      expect(counters.read(totals(decoded: 164, taken: 150))!.pictures, 144);
      counters.read(totals(decoded: 500, taken: 400));
      counters.reset();
      // A reading between the reset and the new engine still has the old
      // engine's totals: they are not one reading's pictures.
      expect(counters.read(totals(decoded: 520, taken: 410)), isNull);
      expect(counters.read(totals(decoded: 20, taken: 18)), isNull);
      expect(counters.read(totals(decoded: 164, taken: 150))!.pictures, 144);
      counters.reset();
      expect(counters.read(totals(decoded: 20, taken: 18)), isNull);
      expect(counters.read(totals(decoded: 164, taken: 150))!.pictures, 144);
    });

    test('an engine that does not count these gives no reading', () {
      final counters = ShowCounters();
      expect(counters.read({'decodedFrames': 10, 'textureFrames': 10}), isNull);
      final bad = totals(decoded: 10)..['backlogIntervalMs'] = double.nan;
      expect(counters.read(bad), isNull);
      expect(counters.read(totals(decoded: 10)..['backlogTakes'] = -1), isNull);
      expect(counters.read(totals(decoded: 10)..['textureFrames'] = 2.5), isNull);
    });
  });

  group('show-rate-v1 memory of this PC', () {
    const amd = '1002:164e', nvidia = '10de:2484';
    late Directory dir;
    late ShowRateSettings store;
    var clock = 1798000000;
    setUp(() async {
      clock = 1798000000;
      ShowRateSettings.now = () => clock;
      dir = Directory.systemTemp.createTempSync('show-rate');
      store = ShowRateSettings(File('${dir.path}/showing.json'));
      await ShowRateSettings.init(store, adapter: amd);
    });
    tearDown(() async {
      await ShowRateSettings.remember();
      await ShowRateSettings.init(ShowRateSettings(File('${dir.path}/unused.json')));
      ShowRateSettings.now = () => DateTime.now().millisecondsSinceEpoch ~/ 1000;
      dir.deleteSync(recursive: true);
    });

    void watch(int seconds, {int rate = 144, bool hardwarePath = true, bool behind = true, double capacity = 130, int shown = 122}) {
      for (var i = 0; i < seconds; i++) {
        ShowRateSettings.observe(
          hardwarePath: hardwarePath,
          rate: rate,
          seconds: 1,
          reading: ShowReading(behind, behind ? capacity : null, shown),
        );
      }
    }

    Future<Map<String, dynamic>> file() async =>
        jsonDecode(await store.file.readAsString()) as Map<String, dynamic>;

    test('nothing measured holds nothing, and writes no file', () async {
      expect(ShowRateSettings.cap(hardwarePath: true), 0);
      await ShowRateSettings.remember();
      expect(store.file.existsSync(), isFalse);
    });

    test('one PC from its first game to a held rate, across restarts', () async {
      watch(250);
      expect(ShowRateSettings.cap(hardwarePath: true), 0, reason: 'under five minutes');
      await ShowRateSettings.remember();
      // The app starts again and the game goes on.
      await ShowRateSettings.init(store, adapter: amd);
      expect(ShowRateSettings.record(144, hardwarePath: true)!.seconds, 250);
      watch(60);
      expect(ShowRateSettings.cap(hardwarePath: true), 120, reason: 'what waits to be written counts');
      await ShowRateSettings.remember();
      await ShowRateSettings.init(store, adapter: amd);
      expect(ShowRateSettings.cap(hardwarePath: true), 120);
      final written = await file();
      expect(written.keys, ['shows']);
      final rate = written['shows'][amd]['hardware']['144'] as Map;
      expect(rate['seconds'], 310);
      expect(rate['behind'], 310);
      expect(rate['drawn'], 310 * 130);
      expect(rate['shown'], 310 * 122);
      expect(rate['at'], clock);
      expect((written['shows'][amd] as Map).containsKey('cpu'), isFalse);
      expect(dir.listSync(), hasLength(1), reason: 'the file written beside it took its place');
    });

    test('each decode path has its own records', () async {
      watch(310);
      expect(ShowRateSettings.cap(hardwarePath: true), 120);
      expect(ShowRateSettings.cap(hardwarePath: false), 0);
      watch(310, hardwarePath: false, capacity: 100, shown: 94);
      expect(ShowRateSettings.cap(hardwarePath: false), 90);
      expect(ShowRateSettings.cap(hardwarePath: true), 120);
      await ShowRateSettings.remember();
      final shows = (await file())['shows'][amd] as Map;
      expect(shows.keys, unorderedEquals(['hardware', 'cpu']));
    });

    test('a held connection that shows whole stays held; one that does not goes further', () async {
      watch(310);
      watch(600, rate: 120, behind: false, shown: 120);
      expect(ShowRateSettings.cap(hardwarePath: true), 120);
    });

    test('a held connection that is behind again is held further', () async {
      watch(310);
      watch(310, rate: 120, capacity: 100, shown: 94);
      expect(ShowRateSettings.cap(hardwarePath: true), 90);
    });

    test('a PC that shows nearly all of its rate is never held, however long it is watched', () async {
      // 144 asked: late takes read 134 a second and 5 % of the pictures are
      // dropped (137 shown) in every second of an hour.
      watch(3600, capacity: 134, shown: 137);
      expect(ShowRateSettings.record(144, hardwarePath: true)!.behindShare, 1);
      expect(ShowRateSettings.cap(hardwarePath: true), 0);
    });

    test('an unknown adapter learns nothing and holds nothing', () async {
      await ShowRateSettings.init(store);
      watch(400);
      expect(ShowRateSettings.cap(hardwarePath: true), 0);
      await ShowRateSettings.remember();
      expect(store.file.existsSync(), isFalse);
    });

    test('two windows add to the same records', () async {
      // The launcher read the file before any session window wrote to it.
      watch(70);
      await ShowRateSettings.remember();
      // Another window (a process of its own) adds its game to the file.
      final other = jsonDecode(await store.file.readAsString()) as Map;
      final rate = other['shows'][amd]['hardware']['144'] as Map;
      rate['seconds'] = 300;
      rate['behind'] = 300;
      rate['drawn'] = 300 * 130;
      rate['shown'] = 300 * 122;
      await store.file.writeAsString(jsonEncode(other));
      expect(ShowRateSettings.cap(hardwarePath: true), 0, reason: 'as last read');
      await ShowRateSettings.refresh();
      expect(ShowRateSettings.cap(hardwarePath: true), 120);
      // What this window measures next is added to what the other wrote.
      watch(10);
      await ShowRateSettings.remember();
      expect((await file())['shows'][amd]['hardware']['144']['seconds'], 310);
    });

    test('a week without a stream at that rate forgets it, in the file too', () async {
      watch(310);
      await ShowRateSettings.remember();
      clock += ShowRateRule.forgetSeconds + 1;
      expect(ShowRateSettings.cap(hardwarePath: true), 0);
      // The next stream at the monitor's rate starts a new record.
      watch(5, behind: false);
      await ShowRateSettings.remember();
      final rate = (await file())['shows'][amd]['hardware']['144'] as Map;
      expect(rate['seconds'], 5);
      expect(rate['behind'], 0);
      // Another adapter's old records go with the same write.
      await ShowRateSettings.init(store, adapter: nvidia);
      watch(3, behind: false);
      await ShowRateSettings.remember();
      clock += ShowRateRule.forgetSeconds + 1;
      await ShowRateSettings.init(store, adapter: amd);
      watch(3, behind: false);
      await ShowRateSettings.remember();
      expect(((await file())['shows'] as Map).keys, [amd]);
    });

    test('readings are written every half minute of them, and at most eight adapters', () async {
      watch(29);
      await Future<void>.delayed(Duration.zero);
      expect(store.file.existsSync(), isFalse);
      watch(1);
      await ShowRateSettings.remember();
      expect((await file())['shows'][amd]['hardware']['144']['seconds'], 30);
      for (var i = 0; i < 9; i++) {
        await ShowRateSettings.init(store, adapter: '10de:000$i');
        watch(1, behind: false);
        await ShowRateSettings.remember();
      }
      final adapters = ((await file())['shows'] as Map).keys.toList();
      expect(adapters, hasLength(8));
      expect(adapters, isNot(contains(amd)), reason: 'the adapter used longest ago goes');
      expect(adapters.last, '10de:0008');
    });

    test('a damaged file is no records', () async {
      await store.file.writeAsString('{"shows": {"1002:164e": {"hardware": {"144": {"seconds": 1');
      await ShowRateSettings.init(store, adapter: amd);
      expect(ShowRateSettings.cap(hardwarePath: true), 0);
      Map<String, Object> full(int rate) => {'seconds': 400, 'behind': 400, 'drawn': 400 * (rate - 14), 'shown': 400 * (rate - 22), 'at': clock};
      await store.file.writeAsString(jsonEncode({
        'shows': {
          'not an adapter': {'hardware': {'144': full(144)}},
          amd: {
            'hardware': {
              '144': full(144),
              '60': full(60),
              '0144': full(100),
              '120': 'nothing',
              '165': {'seconds': 400, 'behind': 400, 'shown': 400 * 100, 'at': clock},
            },
            'elsewhere': {'144': full(100)},
          },
        },
      }));
      await ShowRateSettings.init(store, adapter: amd);
      expect(ShowRateSettings.cap(hardwarePath: true), 120, reason: 'only the well-formed record counts');
      expect(ShowRateSettings.cap(hardwarePath: false), 0);
    });

    test('a file cut short for good is replaced by what this window measured', () async {
      await store.file.writeAsString('{"shows": {"1002:164e": {"hard');
      await ShowRateSettings.init(store, adapter: amd);
      watch(310);
      await ShowRateSettings.remember();
      final rate = (await file())['shows'][amd]['hardware']['144'] as Map;
      expect(rate['seconds'], 310);
      await ShowRateSettings.init(store, adapter: amd);
      expect(ShowRateSettings.cap(hardwarePath: true), 120);
    });

    test('a file another window is writing is read again, not taken for empty', () async {
      watch(310);
      await ShowRateSettings.remember();
      final whole = await store.file.readAsString();
      // The other window has cut the file and not written it yet. A window
      // that starts now knows nothing but the file.
      await store.file.writeAsString('');
      Timer(const Duration(milliseconds: 20), () => store.file.writeAsStringSync(whole));
      await ShowRateSettings.init(store, adapter: amd);
      expect(ShowRateSettings.cap(hardwarePath: true), 120);
      // The same while this window adds its own: the records are not lost.
      await store.file.writeAsString(whole.substring(0, whole.length ~/ 2));
      Timer(const Duration(milliseconds: 20), () => store.file.writeAsStringSync(whole));
      watch(40);
      await ShowRateSettings.remember();
      expect((await file())['shows'][amd]['hardware']['144']['seconds'], 350);
    });

    test('a file that cannot be read is left as it is, and what was measured waits', () async {
      watch(310);
      await ShowRateSettings.remember();
      // A folder where the file was: nothing can be read from it or written to it.
      final whole = await store.file.readAsString();
      store.file.deleteSync();
      Directory(store.file.path).createSync();
      watch(40);
      await ShowRateSettings.remember();
      expect(ShowRateSettings.record(144, hardwarePath: true)!.seconds, 350, reason: 'kept in this window');
      Directory(store.file.path).deleteSync(recursive: true);
      store.file.writeAsStringSync(whole);
      await ShowRateSettings.remember();
      expect((await file())['shows'][amd]['hardware']['144']['seconds'], 350);
    });

    test('a file that is no text at all is replaced too', () async {
      store.file.writeAsBytesSync([0xff, 0xfe, 0x00, 0xc3, 0x28, 0x80]);
      await ShowRateSettings.init(store, adapter: amd);
      expect(ShowRateSettings.cap(hardwarePath: true), 0);
      watch(310);
      await ShowRateSettings.remember();
      expect((await file())['shows'][amd]['hardware']['144']['seconds'], 310);
    });

    test('nothing is left beside the file, and two stores never share a name there', () async {
      watch(310);
      await ShowRateSettings.remember();
      watch(40);
      await ShowRateSettings.remember();
      expect(dir.listSync().map((entry) => entry.uri.pathSegments.last), ['showing.json']);
    });

    test('a record from a clock that was ahead goes with the next write', () async {
      clock += 86400;
      watch(310);
      await ShowRateSettings.remember();
      clock -= 86400;
      await ShowRateSettings.init(store, adapter: amd);
      expect(ShowRateSettings.cap(hardwarePath: true), 0);
      watch(5, behind: false);
      await ShowRateSettings.remember();
      final rate = (await file())['shows'][amd]['hardware']['144'] as Map;
      expect(rate['seconds'], 5);
      expect(rate['at'], clock);
    });
  });

  group('show-rate-v1 at a new connection', () {
    const screen = [StreamSourceSize(1920, 1080)];
    Future<DecoderAdmission> all(List<StreamSourceSize> sizes, int hz) async =>
        DecoderAdmission(DecoderLimits.safeDefault, sizes);

    test('an automatic frame rate is held to what the PC shows; a fixed one is the user\'s', () async {
      final held = await admitDisplayRefresh(screen, 60, 240, 180, all, learned: 120);
      expect(held.$1, 120);
      expect(held.$2.facts, {'rateDisplay': 180, 'rateCeiling': 240, 'rateCap': 0, 'rateLearned': 120, 'rateAsked': 120});
      expect(heldShowRate(held.$2.facts), 120);
      final free = await admitDisplayRefresh(screen, 60, 240, 180, all);
      expect(free.$1, 180);
      expect(free.$2.facts, {'rateDisplay': 180, 'rateCeiling': 240, 'rateCap': 0, 'rateLearned': 0, 'rateAsked': 180});
      expect(heldShowRate(free.$2.facts), isNull);
      final fixed = await admitDisplayRefresh(screen, 60, 240, 180, all, cap: 144, learned: 120);
      expect(fixed.$1, 144);
      expect(fixed.$2.facts['rateLearned'], 0, reason: 'it did not hold this connection');
      expect(heldShowRate(fixed.$2.facts), isNull);
      // A monitor or a desktop that is not faster anyway: nothing was held.
      final slow = await admitDisplayRefresh(screen, 60, 240, 120, all, learned: 120);
      expect(slow.$1, 120);
      expect(heldShowRate(slow.$2.facts), isNull);
      final ceiling = await admitDisplayRefresh(screen, 60, 90, 180, all, learned: 120);
      expect(ceiling.$1, 90);
      expect(heldShowRate(ceiling.$2.facts), isNull);
      expect((await admitDisplayRefresh(screen, 30, 240, 180, all, learned: 120)).$1, 30);
      expect(heldShowRate(const {}), isNull);
      // The decoder refuses the learned rate: the line names the rate asked.
      final lower = await admitDisplayRefresh(screen, 60, 240, 180, (sizes, hz) async {
        if (hz > 90) throw const StreamCapacityException('unsupported_rate');
        return DecoderAdmission(DecoderLimits.safeDefault, sizes);
      }, learned: 120);
      expect(lower.$1, 90);
      expect(lower.$2.facts['rateLearned'], 120);
      expect(heldShowRate(lower.$2.facts), 90);
      // A learned 180 on a 240 Hz monitor is asked as it is.
      expect((await admitDisplayRefresh(screen, 60, 240, 240, all, learned: 180)).$1, 180);
    });

    test('the first ready record says which rate was refused and where', () async {
      Future<DecoderAdmission> query(List<StreamSourceSize> sizes, int hz) async {
        if (hz > 165) {
          throw const StreamCapacityException(
            'decoder_unsupported',
            refusal: StreamRefusal('decoder_unsupported', hresult: -1072875852, stage: 'input_type'),
          );
        }
        if (hz > 144) {
          return const DecoderAdmission(
            DecoderLimits.safeDefault,
            [StreamSourceSize(1440, 810)],
            refusal: StreamRefusal('unsupported_rate', hresult: -2147024809, stage: 'output_type'),
          );
        }
        return DecoderAdmission(DecoderLimits.safeDefault, sizes);
      }

      final (hz, admission) = await admitDisplayRefresh(screen, 60, 240, 180, query);
      expect(hz, 144);
      expect(admission.facts, {
        'rateDisplay': 180,
        'rateCeiling': 240,
        'rateCap': 0,
        'rateLearned': 0,
        'rateRefused': 180,
        'rateRefusedReason': 11,
        'rateRefusedHr': 0xc00d36b4,
        'rateRefusedStage': 12,
        'rateAsked': 144,
      }, reason: 'the fastest refused rate, not the ones after it');
      // Admitted only smaller: the reason of the full-size refusal.
      final (_, smaller) = await admitDisplayRefresh(screen, 60, 165, 180, query);
      expect(smaller.facts['rateRefused'], 165);
      expect(smaller.facts['rateShrunk'], 1);
      expect(smaller.facts['rateRefusedReason'], 3);
      expect(smaller.facts['rateRefusedHr'], 0x80070057);
      expect(smaller.facts['rateRefusedStage'], 16);
      // A refusal that says nothing more still names the rate and the reason.
      final (_, bare) = await admitDisplayRefresh(screen, 60, 240, 180, (sizes, hz) async {
        if (hz > 120) throw const StreamCapacityException('memory_budget');
        return DecoderAdmission(DecoderLimits.safeDefault, sizes);
      });
      expect(bare.facts['rateRefused'], 180);
      expect(bare.facts['rateRefusedReason'], 6);
      expect(bare.facts['rateRefusedStage'], 0);
      expect(bare.facts.containsKey('rateRefusedHr'), isFalse);
      expect(bare.facts['rateAsked'], 120);
      expect(connectRateFields.containsAll(admission.facts.keys), isTrue);
      expect(connectRateFields.containsAll(smaller.facts.keys), isTrue);
      expect(capacityReasonCode('nothing known'), 0);
      expect(decoderStageCode('types_negotiated'), 20);
      expect(decoderStageCode('not_queried'), 1);
      expect(decoderStageCode(null), 0);
      expect(decoderStageCode('a step of a later runner'), 0);
    });

    test('the decoder check hands on what the runner said of a refusal', () async {
      Map<String, Object?> reply(Map<String, Object> request, bool accepted) => {
        'schema': 1,
        'validation': 'exact-candidate',
        'accepted': accepted,
        'reason': accepted ? null : 'stream_decoder_type',
        'hresult': accepted ? 0 : -1072875852,
        'stage': accepted ? 'types_negotiated' : 'input_type',
        'tracks': [
          for (final raw in request['tracks'] as List)
            {...raw as Map, 'accepted': accepted},
        ],
      };
      Object? caught;
      try {
        await nativeStreamAdmission(screen, 180, hardware: true, fullSizeOnly: true, probe: (request) async => reply(request, false));
      } catch (error) {
        caught = error;
      }
      final refused = caught as StreamCapacityException;
      expect(refused.reason, 'decoder_unsupported');
      expect(refused.refusal!.hresult, -1072875852);
      expect(refused.refusal!.stage, 'input_type');
      // Admitted smaller: the refusal of the full size goes with the answer.
      var calls = 0;
      final smaller = await nativeStreamAdmission(screen, 180, hardware: true, probe: (request) async => reply(request, calls++ > 0));
      expect(smaller.pictures.single.width, lessThan(1920));
      expect(smaller.refusal!.stage, 'input_type');
      expect(smaller.refusal!.reason, 'decoder_unsupported');
      // Admitted whole: no refusal.
      final whole = await nativeStreamAdmission(screen, 120, hardware: true, probe: (request) async => reply(request, true));
      expect(whole.refusal, isNull);
      // An older runner says no stage: the reason alone.
      Object? old;
      try {
        await nativeStreamAdmission(screen, 180, hardware: true, fullSizeOnly: true, probe: (request) async => reply(request, false)..remove('stage')..remove('hresult'));
      } catch (error) {
        old = error;
      }
      expect((old as StreamCapacityException).refusal!.stage, isNull);
      expect(old.refusal!.hresult, isNull);
    });

    test('the facts go into the connection\'s first ready record, once', () {
      final timing = ConnectTiming()
        ..mark('start', 0)
        ..facts.addAll({
          'rateDisplay': 180,
          'rateAsked': 144,
          'rateRefusedHr': 0xc00d36b4,
          'rateCap': -1,
          'rateRefused': 0x100000000,
          'rateOfSomethingElse': 5,
        });
      final ready = timing.ready(1000000);
      expect(ready['rateDisplay'], 180);
      expect(ready['rateAsked'], 144);
      expect(ready['rateRefusedHr'], 0xc00d36b4, reason: 'not a time: no 10 min bound');
      expect(ready.containsKey('rateCap'), isFalse);
      expect(ready.containsKey('rateRefused'), isFalse);
      expect(ready.containsKey('rateOfSomethingElse'), isFalse);
      expect(timing.ready(2000000), isEmpty);
    });

    test('every rate fact is kept by the product log and by the broker', () {
      final kept = ProductLogEntry.safeValues({
        for (final field in connectRateFields) field: 7,
      });
      final server = File('../../server/src/client-diagnostics.mjs').readAsStringSync();
      for (final field in connectRateFields) {
        expect(kept[field], 7, reason: field);
        expect(server, contains("'$field'"), reason: 'the broker keeps $field');
      }
    });
  });

  group('show-rate-v1 in the statistics', () {
    FrameTiming frame(int startUs, int rasterUs, int spanUs) => FrameTiming(
      vsyncStart: startUs,
      buildStart: startUs + 100,
      buildFinish: startUs + 100,
      rasterStart: startUs + spanUs - rasterUs,
      rasterFinish: startUs + spanUs,
      rasterFinishWallTime: startUs + spanUs,
    );

    test('a tally holds the frames reported since the last take', () {
      final tally = FrameTally()
        ..add(frame(0, 2000, 5000))
        ..add(frame(7000, 7700, 9000))
        ..add(frame(14000, 3000, 4000));
      final taken = tally.take();
      expect(taken.frames, 3);
      expect(taken.rasterUs, 12700);
      expect(taken.rasterMaxUs, 7700);
      expect(taken.spanUs, 18000);
      expect(taken.spanMaxUs, 9000);
      expect(tally.take().frames, 0);
      // A frame whose times are out of order is no cost.
      tally.add(frame(0, -5, 100));
      tally.add(frame(0, 100, 70000000));
      expect(tally.take().frames, 0);
    });

    test('a window reports what the presenter did and what Flutter\'s frames cost', () {
      final window = StreamStatsWindow(firstPeriod: const Duration(seconds: 10));
      StreamStatsSample second({ShowTick? show, ShowReading? reading, FrameTally? frames, int? depth}) =>
          StreamStatsSample(width: 1920, height: 1080, show: show, showReading: reading, frames: frames, presentDepth: depth);
      const full = ShowTick(pictures: 141, takes: 127, lostDepth: 2, lostBacklog: 11, lostStale: 1, replaced: 0, republished: 3, backlogTakes: 40, timed: 33, timedMs: 254.1, lostStood: 4);
      const free = ShowTick(pictures: 144, takes: 144, lostDepth: 0, lostBacklog: 0, lostStale: 0, replaced: 1, republished: 0, backlogTakes: 10, timed: 9, timedMs: 50);
      final busy = FrameTally()..add(frame(0, 7700, 8000))..add(frame(8000, 7300, 9000));
      window.add(second(show: full, reading: const ShowReading(true, 129.9, 127), frames: busy, depth: 3), 1000000);
      window.add(second(show: free, reading: const ShowReading(false, 180, 144), frames: FrameTally()..add(frame(0, 1000, 2000)), depth: 3), 2000000);
      // A reading the rule did not judge, and one from an engine without the counters.
      window.add(second(show: full, depth: 3), 3000000);
      window.add(second(frames: FrameTally(), depth: 2), 4000000);
      final report = window.take(11000000)!;
      expect(report['shownPictures'], 426);
      expect(report['presentLostDepth'], 4);
      expect(report['presentLostBacklog'], 22);
      expect(report['presentLostStood'], 8, reason: 'of the 22');
      expect(report['presentLostStale'], 2);
      expect(report['presentReplaced'], 1);
      expect(report['republishedFrames'], 6);
      expect(report['backlogTakes'], 90);
      expect(report['takeIntervals'], 75);
      expect(report['takeIntervalUs'], ((254.1 * 2 + 50) * 1000 / 75).round());
      expect(report['showReadings'], 2);
      expect(report['showBehind'], 1);
      expect(report['presentDepth'], 2, reason: 'the latest');
      expect(report['rasterFrames'], 3);
      expect(report['rasterUs'], (16000 / 3).round());
      expect(report['rasterMaxUs'], 7700);
      expect(report['frameSpanUs'], (19000 / 3).round());
      expect(report['frameSpanMaxUs'], 9000);
      expect(report.keys.every(streamStatsFields.contains), isTrue);
      // The broker keeps every one of them.
      final server = File('../../server/src/client-diagnostics.mjs').readAsStringSync();
      for (final key in ['shownPictures', 'presentLostDepth', 'presentLostBacklog', 'presentLostStood', 'presentLostStale', 'presentReplaced', 'republishedFrames', 'backlogTakes', 'takeIntervals', 'takeIntervalUs', 'showReadings', 'showBehind', 'presentDepth', 'rasterFrames', 'rasterUs', 'rasterMaxUs', 'frameSpanUs', 'frameSpanMaxUs']) {
        expect(server, contains("'$key'"), reason: 'the broker keeps $key');
        expect(streamStatsFields, contains(key));
        expect(report.containsKey(key), isTrue, reason: key);
      }
      // An engine that counts none of it (Android, two screens) reports none of it.
      window.add(const StreamStatsSample(width: 1920, height: 1080), 12000000);
      final quiet = window.take(22000000)!;
      for (final key in ['shownPictures', 'presentLostDepth', 'takeIntervals', 'takeIntervalUs', 'showReadings', 'showBehind', 'presentDepth', 'rasterFrames', 'rasterUs', 'frameSpanMaxUs']) {
        expect(quiet.containsKey(key), isFalse, reason: key);
      }
    });
  });
}
