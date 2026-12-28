import 'dart:math' as math;

// Windows/JSON integer representation only. Device admission is separate.
const maximumGeometrySide = 0x7ffffffe;
const maximumWireInteger = 9007199254740991;
const minimumGeometryCoordinate = -0x80000000;
const maximumGeometryCoordinate = 0x7fffffff;

/// A place of the shown picture as a share of the way from its first pixel to
/// its last, which is what the Host and the runner take it for: over a picture
/// of the desktop's own size every pixel is that pixel, and a smaller or larger
/// one begins and ends where the desktop does. [at] and [extent] are logical
/// pixels. The pointer stands on whole pixels of the window, so what [at] has of
/// one is how far inside a pixel such a picture begins.
double pictureShare(double at, double extent, double pixelRatio) {
  final place = at * pixelRatio, pixel = (place + 1e-6).floor();
  final edge = math.max(0.0, place - pixel);
  final last = (extent * pixelRatio - edge + 1e-6).floor() - 1;
  return last < 1 ? 0 : (pixel / last).clamp(0.0, 1.0);
}

bool videoPlacement(int width, int height, int x, int y) =>
    width > 0 &&
    height > 0 &&
    x >= minimumGeometryCoordinate &&
    y >= minimumGeometryCoordinate &&
    x <= maximumGeometryCoordinate - width &&
    y <= maximumGeometryCoordinate - height;

bool videoGeometry(
  int width,
  int height, {
  int minimumWidth = 2,
  int minimumHeight = 2,
}) =>
    width >= minimumWidth &&
    height >= minimumHeight &&
    width <= maximumGeometrySide &&
    height <= maximumGeometrySide &&
    width.isEven &&
    height.isEven &&
    width <= maximumWireInteger ~/ height;
