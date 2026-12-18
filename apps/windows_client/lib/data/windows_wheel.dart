import 'dart:ffi';
import 'dart:io';
import 'dart:typed_data';

/// The size of a Windows wheel message, read back from Flutter's scroll.
///
/// Flutter's Windows engine reads "lines per notch"
/// (SPI_GETWHEELSCROLLLINES) once, when its window is made. It turns a wheel
/// message of `d` units into d / 120 notches times float(lines) * 100 / 3
/// pixels, passed on as a whole number (flutter_window.cc,
/// UpdateScrollOffsetMultiplier), and the framework divides those pixels by
/// the view's pixel ratio. main() reads the same setting when the process
/// starts, so a remote view can give the desktop each message at its own
/// size: a fine wheel's quarter step stays a quarter step there.
abstract final class WindowsWheel {
  /// The engine's pixels per notch, as read at start. Null: not read (not
  /// Windows, tests) or a setting the engine cannot turn into a size (one
  /// page per notch, or no scrolling).
  static int? multiplier;

  /// Reads the setting (main(), Windows). A failure leaves it null.
  static void load() {
    try {
      multiplier = engineMultiplier(readLines());
    } catch (_) {
      multiplier = null;
    }
  }

  /// The engine's pixels per notch for [lines]: worked out in a float, then
  /// made a whole number by dropping the fraction. Null below one, and beyond
  /// an int (WHEEL_PAGESCROLL), where the engine's scroll carries no size.
  static int? engineMultiplier(int lines) {
    final value = Float32List(1)..[0] = lines.toDouble();
    value[0] = value[0] * 100.0 / 3.0;
    final pixels = value[0];
    if (!(pixels >= 1) || pixels >= 2147483648) return null;
    return pixels.truncate();
  }

  /// Windows' lines per wheel notch, read as the engine reads it: three
  /// unless Windows writes its own value.
  static int readLines() {
    final system = '${Platform.environment['SystemRoot']}\\System32';
    final kernel = DynamicLibrary.open('$system\\kernel32.dll');
    final user = DynamicLibrary.open('$system\\user32.dll');
    final allocate = kernel
        .lookupFunction<
          Pointer<Void> Function(Uint32, IntPtr),
          Pointer<Void> Function(int, int)
        >('LocalAlloc');
    final free = kernel
        .lookupFunction<
          Pointer<Void> Function(Pointer<Void>),
          Pointer<Void> Function(Pointer<Void>)
        >('LocalFree');
    final read = user
        .lookupFunction<
          Int32 Function(Uint32, Uint32, Pointer<Void>, Uint32),
          int Function(int, int, Pointer<Void>, int)
        >('SystemParametersInfoW');
    const zeroed = 0x40; // LPTR
    const wheelScrollLines = 0x68; // SPI_GETWHEELSCROLLLINES
    final block = allocate(zeroed, 4);
    if (block == nullptr) throw const OSError('LocalAlloc');
    try {
      final lines = block.cast<Uint32>()..value = 3;
      read(wheelScrollLines, 0, block, 0);
      return lines.value;
    } finally {
      free(block);
    }
  }
}
