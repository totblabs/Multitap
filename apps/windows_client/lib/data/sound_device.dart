/// Whether the desktop's Windows has a sound device to take sound from, as the
/// Host tells it: `audio.available` of stream.info as a stream begins, and
/// `soundDevice` of each stream.stats from Host 1.1.123 on
/// (docs/remote-session-protocol.md).
///
/// A desktop without one gets a speaker from that Host (virtual-speaker-v1)
/// within a few seconds, and a device may go away and come back while the
/// displays change. So "no sound device" is said only of one that stayed away
/// for [waitUs]: a Host that could not bring a speaker, or an older one.
class SoundDeviceWatch {
  static const waitUs = 10000000;
  int? _awayUs;

  /// It is worth saying that the desktop has no sound device.
  bool missing = false;

  /// What the Host said at [nowUs] (session µs). Anything but true or false
  /// (an older Host, one that does not know yet) says nothing new.
  void told(Object? device, int nowUs) {
    if (device == true) {
      heard();
    } else if (device == false) {
      _awayUs ??= nowUs;
    }
  }

  /// There is one: the Host says so, or sound plays.
  void heard() {
    _awayUs = null;
    missing = false;
  }

  /// One reading of the clock. A silent desktop sends no sound, so silence
  /// alone never counts.
  void look(int nowUs) {
    if (_awayUs case final since? when nowUs - since >= waitUs) missing = true;
  }
}
