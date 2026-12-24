/// show-rate-v1: how many pictures a second this PC shows.
///
/// A connection asks the desktop for the rate of the monitor it is seen on.
/// The PC still has to draw each picture: Flutter draws one frame for each,
/// and on graphics that are full (integrated graphics drawing two streams,
/// field 2026-12-24: 144 pictures a second asked, 123-130 shown) it draws
/// fewer than arrive. The rest wait, the wait grows to the present queue's
/// depth, and the oldest are dropped unevenly. A desktop that renders at a
/// rate the PC shows whole looks smoother than a faster one shown in part.
///
/// So the app measures. The runner times every take that follows a take
/// which left a picture waiting (`backlogIntervals`, `backlogIntervalMs`):
/// Flutter was asked for that frame at once, so the time between the two is
/// how often it draws at most. A free presenter answers in one refresh (the
/// monitor's rate); one that cannot draw that often takes longer, and the
/// inverse of that time is the most pictures a second the PC shows. Pictures
/// that merely arrive bunched read the monitor's rate and change nothing.
///
/// While a stream runs near the rate it asked for and its user is at it,
/// each statistics reading adds to the record of that rate
/// ([ShowRateRule.read]). The next connection reads the records
/// ([ShowRateRule.cap]): a rate the PC was behind at for half of at least
/// [ShowRateRule.enoughSeconds] is not asked for again, and the connection
/// asks for the listed rate just under what the PC really showed at the
/// faster one ([ShowRateRule.held]): at least [ShowRateRule.holdShare] of
/// those pictures, shown evenly. A PC that showed 137 of 144 stays at 144,
/// one that showed 130 of them is asked 120. Only a
/// connection whose frame rate is automatic is held; a rate the user fixed
/// is theirs. A record not added to for [ShowRateRule.forgetSeconds] is
/// forgotten, so a PC that changed (another card, a driver, one stream
/// instead of two) is measured again.
///
/// A rate is fixed for a connection (it is the desktop's display mode), so
/// what is learned applies from the next connection.
library;

/// One statistics reading, judged.
class ShowReading {
  const ShowReading(this.behind, this.capacity, [this.shown = 0]);

  /// The PC drew fewer pictures a second than the stream's rate, and
  /// pictures were lost for it.
  final bool behind;

  /// Pictures a second Flutter drew while pictures waited; null when too few
  /// waited to tell (then the PC keeps up).
  final double? capacity;

  /// Pictures the PC showed in this reading.
  final int shown;
}

/// What one rate cost on this PC, summed over the seconds it was observed.
class ShowRateRecord {
  ShowRateRecord({
    this.seconds = 0,
    this.behind = 0,
    this.drawn = 0,
    this.shown = 0,
    this.at = 0,
  });

  /// Observed time at this rate and the pictures really shown in it; the
  /// part of that time the PC was behind in and, over that part, the measured
  /// pictures a second (x seconds); when the record was last added to
  /// (seconds since 1970).
  double seconds, behind, drawn, shown;
  int at;

  double get behindShare => seconds > 0 ? behind / seconds : 0;

  /// Pictures a second the PC drew while it was behind, when work waited.
  double get capacity => behind > 0 ? drawn / behind : 0;

  /// Pictures a second the PC really showed at this rate, behind or not.
  double get shownRate => seconds > 0 ? shown / seconds : 0;

  void add(double forSeconds, ShowReading reading, int now) {
    if (!(forSeconds > 0) || !forSeconds.isFinite || reading.shown < 0) return;
    final capacity = reading.capacity;
    if (reading.behind && (capacity == null || !(capacity > 0))) return;
    seconds += forSeconds;
    shown += reading.shown;
    if (reading.behind) {
      behind += forSeconds;
      drawn += capacity! * forSeconds;
    }
    if (now > at) at = now;
    _fit();
  }

  /// Older streams count less. A behind part too small to write down is none
  /// (the file keeps three decimals: its sum would outlive it).
  void _fit() {
    while (seconds > ShowRateRule.keepSeconds) {
      seconds /= 2;
      behind /= 2;
      drawn /= 2;
      shown /= 2;
    }
    if (behind < 0.001) behind = drawn = 0;
  }

  ShowRateRecord plus(ShowRateRecord other) => ShowRateRecord(
    seconds: seconds + other.seconds,
    behind: behind + other.behind,
    drawn: drawn + other.drawn,
    shown: shown + other.shown,
    at: at > other.at ? at : other.at,
  ).._fit();

  Map<String, Object> toJson() => {
    'seconds': _round(seconds),
    'behind': _round(behind),
    'drawn': _round(drawn),
    'shown': _round(shown),
    'at': at,
  };

  static double _round(double value) => (value * 1000).roundToDouble() / 1000;

  /// A stored record; anything malformed is null.
  static ShowRateRecord? parse(Object? value) {
    if (value is! Map) return null;
    double? number(String key) {
      final v = value[key];
      return v is num && v.isFinite && v >= 0 && v <= 1e9 ? v.toDouble() : null;
    }

    final seconds = number('seconds'),
        behind = number('behind'),
        drawn = number('drawn'),
        shown = number('shown');
    final at = value['at'];
    if (seconds == null || behind == null || drawn == null || shown == null) {
      return null;
    }
    if (at is! int || at < 0 || at > 0xffffffff) return null;
    if (behind > seconds) return null;
    if (drawn > behind * 1000 || shown > seconds * 1000) return null;
    return ShowRateRecord(
      seconds: seconds,
      behind: behind,
      drawn: drawn,
      shown: shown,
      at: at,
    ).._fit();
  }
}

class ShowRateRule {
  /// The rates a connection can be held to, fastest first (the steps a
  /// connection tries, stream_capacity.dart, the 180 of fast monitors, and
  /// 60, below which none is).
  static const rates = [180, 165, 144, 120, 90, 75, 60];

  /// A reading counts while pictures arrive at this share of the asked rate
  /// or more: a game that renders fewer says nothing about that rate.
  static const fastShare = 0.85;

  /// The drawing rate is told from this many timed takes in a reading, and
  /// this share of all its takes, at least.
  static const enoughTakes = 8, takeShare = 0.1;

  /// Behind: the PC draws less than this share of the asked rate, and this
  /// share of the pictures or more was never shown.
  static const behindCapacity = 0.95, lostShare = 0.03;

  /// A rate is judged from this much stream at it (five minutes: a short
  /// load on the PC decides nothing), and is one the PC cannot show when it
  /// was behind in this share of that time or more.
  static const enoughSeconds = 300.0, behindShare = 0.5;

  /// A held rate brings this share of the pictures the PC showed at the
  /// faster one, at least: a tenth fewer at most, and every one shown evenly
  /// instead of some dropped at odd moments.
  static const holdShare = 0.9;

  /// A reading counts while the user sent the stream input in the last this
  /// many seconds: then they are at it, and the window is drawn for them.
  static const presentSeconds = 10;

  /// Whether the user is at the stream: it was sent input at [inputUs]
  /// (null: never), [presentSeconds] before [nowUs] at most (both by the
  /// stream's clock, microseconds).
  static bool present(int? inputUs, int nowUs) =>
      inputUs != null &&
      nowUs >= inputUs &&
      nowUs - inputUs <= presentSeconds * 1000000;

  /// A record is halved when it holds this much.
  static const keepSeconds = 1800.0;

  /// A record not added to for this long is forgotten (7 days), and so is
  /// one stamped further ahead of the clock than this (a clock that was set
  /// back: the record would otherwise outlive its week).
  static const forgetSeconds = 7 * 24 * 3600, aheadSeconds = 600;

  /// Judges one statistics reading of a stream asked for [rate] pictures a
  /// second on a presenter paced at [displayHz]; null when the reading says
  /// nothing about this PC at that rate: a rate of 60 or less (nothing slower
  /// is asked for), a presenter paced slower than the stream, or a stream
  /// that was not near its rate.
  ///
  /// [pictures]: pictures that arrived (a lossless republish is none);
  /// [lost]: those never shown; [takes]: pictures Flutter took; [timed],
  /// [timedMs]: the takes that followed one which left a picture waiting,
  /// and the time between the two, summed.
  static ShowReading? read({
    required int rate,
    required int? displayHz,
    required double seconds,
    required int pictures,
    required int lost,
    required int takes,
    required int timed,
    required double timedMs,
  }) {
    if (rate <= 60 || displayHz == null || displayHz < rate) return null;
    if (!(seconds > 0) || !seconds.isFinite) return null;
    if (pictures < 0 || lost < 0 || takes < 0 || timed < 0) return null;
    if (pictures < rate * seconds * fastShare) return null;
    final shown = pictures > lost ? pictures - lost : 0;
    if (timed < enoughTakes || timed < takes * takeShare || !(timedMs > 0)) {
      return ShowReading(false, null, shown);
    }
    final capacity = timed * 1000 / timedMs;
    return ShowReading(
      capacity < rate * behindCapacity && lost >= pictures * lostShare,
      capacity,
      shown,
    );
  }

  /// Whether [record] of a rate says the PC cannot show it ([now]: seconds
  /// since 1970).
  static bool cannot(ShowRateRecord record, int now) =>
      fresh(record, now) &&
      record.seconds >= enoughSeconds &&
      record.behindShare >= behindShare;

  static bool fresh(ShowRateRecord record, int now) =>
      record.at <= now + aheadSeconds && now - record.at <= forgetSeconds;

  /// The rate that [record] of the [asked] rate holds a connection to, 0 for
  /// none: the slowest listed rate under the asked one that still brings
  /// [holdShare] of the pictures the PC showed at the asked one. None when
  /// the PC showed more than any listed rate under it would bring.
  static int held(int asked, ShowRateRecord record) {
    final needed = record.shownRate * holdShare;
    for (final rate in rates.reversed) {
      if (rate >= asked) break;
      if (rate >= needed) return rate;
    }
    return 0;
  }

  /// The rate a new connection is held to by [records] (by asked rate), 0
  /// for none: the slowest of what the rates the PC cannot show hold it to
  /// ([held]); never below 60.
  static int cap(Map<int, ShowRateRecord> records, int now) {
    var cap = 0;
    for (final entry in records.entries) {
      if (!cannot(entry.value, now)) continue;
      final rate = held(entry.key, entry.value);
      if (rate > 0 && (cap == 0 || rate < cap)) cap = rate;
    }
    return cap;
  }
}

/// The records of one graphics adapter on one decode path, by asked rate.
class ShowRateMemory {
  ShowRateMemory([Map<int, ShowRateRecord>? rates]) : rates = rates ?? {};
  final Map<int, ShowRateRecord> rates;

  /// At most this many rates are kept (the least recently added to go).
  static const _most = 8;

  bool get isEmpty => rates.isEmpty;

  void add(int rate, double seconds, ShowReading reading, int now) {
    final record = rates.putIfAbsent(rate, ShowRateRecord.new);
    record.add(seconds, reading, now);
    if (record.seconds == 0) rates.remove(rate);
  }

  /// Both memories' records; what was not added to for
  /// [ShowRateRule.forgetSeconds] is left out.
  ShowRateMemory plus(ShowRateMemory other, int now) {
    final sum = <int, ShowRateRecord>{};
    for (final memory in [this, other]) {
      memory.rates.forEach((rate, record) {
        if (!ShowRateRule.fresh(record, now)) return;
        final had = sum[rate];
        sum[rate] = had == null ? record.plus(ShowRateRecord()) : had.plus(record);
      });
    }
    while (sum.length > _most) {
      final oldest = sum.entries.reduce(
        (a, b) => a.value.at <= b.value.at ? a : b,
      );
      sum.remove(oldest.key);
    }
    return ShowRateMemory(sum);
  }

  int cap(int now) => ShowRateRule.cap(rates, now);

  Map<String, Object> toJson() => {
    for (final entry in rates.entries) '${entry.key}': entry.value.toJson(),
  };

  static ShowRateMemory parse(Object? value) {
    final memory = ShowRateMemory();
    if (value is! Map) return memory;
    for (final entry in value.entries) {
      final key = entry.key;
      final rate = key is String ? int.tryParse(key) : null;
      if (rate == null || rate <= 60 || rate > 1000 || '$rate' != key) continue;
      if (memory.rates.length == _most) break;
      final record = ShowRateRecord.parse(entry.value);
      if (record != null && record.seconds > 0) memory.rates[rate] = record;
    }
    return memory;
  }
}

/// The presentation counters of one statistics reading: what happened since
/// the last one.
class ShowTick {
  const ShowTick({
    required this.pictures,
    required this.takes,
    required this.lostDepth,
    required this.lostBacklog,
    required this.lostStale,
    required this.replaced,
    required this.republished,
    required this.backlogTakes,
    required this.timed,
    required this.timedMs,
    this.lostStood = 0,
  });

  /// Pictures that arrived for showing (a lossless republish is none) and
  /// pictures Flutter took.
  final int pictures, takes;

  /// Pictures never shown, by the rule that dropped them: a full queue, a
  /// standing backlog, a wait too long.
  final int lostDepth, lostBacklog, lostStale;

  /// Of [lostBacklog]: dropped because the queue had stood a quarter of a
  /// second under takes that came on time (pictures as fast as the screen),
  /// not because the PC or the screen was behind.
  final int lostStood;

  /// Waiting frames a lossless republish replaced or that were one, and
  /// publications that were a republish.
  final int replaced, republished;

  /// Takes that left a picture waiting; takes that followed such a one
  /// without a pause, and the time between the two, summed.
  final int backlogTakes, timed;
  final double timedMs;

  int get lost => lostDepth + lostBacklog + lostStale;
}

/// Turns the runner's lifetime totals (RemoteEngine::Stats) into per-reading
/// values. A new engine (a resize) starts its totals again: [reset]. The
/// first totals after that are only where the counting starts from: the
/// engine they come from may still be the one before.
class ShowCounters {
  final _last = <String, num>{};
  static const _whole = [
    'decodedFrames',
    'hiddenDeferredFrames',
    'textureFrames',
    'presentLostDepth',
    'presentLostBacklog',
    'presentLostStale',
    'presentReplaced',
    'republishedFrames',
    'backlogTakes',
    'backlogIntervals',
  ];
  static const _time = 'backlogIntervalMs';

  /// Counted by the runner from app 1.1.91 on.
  static const _stood = 'presentLostStood';

  void reset() => _last.clear();

  /// Null from an engine that does not count these (an older runner, the
  /// two-screen engine, Android), for the first totals and for a reading
  /// whose totals went back.
  ShowTick? read(Map<String, dynamic> stats) {
    final now = <String, num>{};
    for (final key in _whole) {
      final value = stats[key];
      if (value is! int || value < 0) return null;
      now[key] = value;
    }
    final time = stats[_time];
    if (time is! num || !time.isFinite || time < 0) return null;
    now[_time] = time;
    final stood = stats[_stood];
    if (stood is int && stood >= 0) now[_stood] = stood;
    var back = _last.isEmpty;
    final since = <String, num>{};
    now.forEach((key, value) {
      final delta = value - (_last[key] ?? 0);
      if (delta < 0) back = true;
      since[key] = delta;
    });
    _last
      ..clear()
      ..addAll(now);
    if (back) return null;
    int whole(String key) => since[key]!.toInt();
    return ShowTick(
      pictures:
          whole('decodedFrames') -
          whole('hiddenDeferredFrames') -
          whole('republishedFrames'),
      takes: whole('textureFrames'),
      lostDepth: whole('presentLostDepth'),
      lostBacklog: whole('presentLostBacklog'),
      lostStale: whole('presentLostStale'),
      replaced: whole('presentReplaced'),
      republished: whole('republishedFrames'),
      backlogTakes: whole('backlogTakes'),
      timed: whole('backlogIntervals'),
      timedMs: since[_time]!.toDouble(),
      lostStood: (since[_stood] ?? 0).toInt(),
    );
  }
}
