import 'dart:io' show HttpDate;

import 'package:flutter/foundation.dart';

Duration _ahead = Duration.zero;

/// What the server's clock says now, for times the server sent: when a notice
/// ends, how old a report is. The clock of a PC can be minutes or hours off,
/// and by it a notice that has just come would already have ended.
DateTime serverNow() => DateTime.now().add(_ahead);

/// Reads the Date of a server's answer. It has whole seconds and was written
/// before the answer travelled here, so a few seconds are no difference.
void noteServerTime(String? date, {DateTime? now}) {
  final DateTime there;
  try {
    there = HttpDate.parse(date ?? '');
  } on Exception {
    return;
  }
  final ahead = there.difference((now ?? DateTime.now()).toUtc());
  _ahead = ahead.abs() < const Duration(seconds: 10) ? Duration.zero : ahead;
}

@visibleForTesting
void forgetServerTime() => _ahead = Duration.zero;
