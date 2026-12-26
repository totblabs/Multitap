/// direct-present-v1: when the stream's pictures can go straight to Windows.
///
/// Flutter draws the whole window again for every picture, which on weak
/// graphics costs more than decoding it. While nothing but the picture is to be
/// seen, the runner hands the pictures to Windows itself
/// (windows/runner/direct_picture.h) and Flutter draws nothing.
///
/// Whether that is so is read from what was drawn last, not from what the
/// screens say about themselves: after every frame the layers are walked, and
/// anything drawn after the picture - a menu, a notice, a tooltip, the open bar
/// - covers it. The one exception is the folded handle of the session toolbar:
/// its image goes along and lies over the picture there too.
library;

import 'dart:async';
import 'dart:ui' as ui;

import 'package:flutter/rendering.dart';
import 'package:flutter/scheduler.dart';
import 'package:flutter/widgets.dart';

import '../data/direct_picture_media.dart';

/// Around everything a session window shows.
class DirectPictureRoot extends SingleChildRenderObjectWidget {
  const DirectPictureRoot({super.key, required Widget super.child});
  @override
  RenderObject createRenderObject(BuildContext context) => _RenderRoot();

  static _RenderRoot? _current;

  /// What the window drew last; null without a [DirectPictureRoot].
  static ContainerLayer? get layer => _current?._drawn;
}

class _RenderRoot extends RenderRepaintBoundary {
  ContainerLayer? get _drawn => layer;
  @override
  void attach(PipelineOwner owner) {
    super.attach(owner);
    DirectPictureRoot._current = this;
  }

  @override
  void detach() {
    if (identical(DirectPictureRoot._current, this)) {
      DirectPictureRoot._current = null;
    }
    super.detach();
  }
}

/// Around the one thing that may lie over the picture.
class DirectPictureGrip extends SingleChildRenderObjectWidget {
  const DirectPictureGrip({super.key, required Widget super.child});

  /// How far its shadow reaches out of its box (logical pixels).
  static const reach = 16.0;
  @override
  RenderObject createRenderObject(BuildContext context) => _RenderGrip();
}

class _RenderGrip extends RenderRepaintBoundary {
  @override
  OffsetLayer updateCompositedLayer({required covariant _GripLayer? oldLayer}) =>
      (oldLayer ?? _GripLayer())..size = size;
}

class _GripLayer extends OffsetLayer {
  Size size = Size.zero;
}

/// The picture of [texture] in what was drawn last, in logical pixels of the
/// window; null when something else is drawn over it, or when it is not drawn
/// as it is (clipped, faded, turned).
({Rect rect, OffsetLayer? grip, Rect gripRect})? uncoveredPicture(
  ContainerLayer root,
  int texture,
) {
  Rect? rect;
  _GripLayer? grip;
  Offset gripAt = Offset.zero;
  var covered = false;

  void walk(Layer layer, Offset at, bool plain, List<Rect> clips) {
    if (layer is TextureLayer && layer.textureId == texture) {
      final place = layer.rect.shift(at);
      // (Drawn twice: not a picture that can be replaced.)
      if (rect != null || !plain || clips.any((c) => !_holds(c, place))) {
        covered = true;
      } else {
        rect = place;
      }
      return;
    }
    if (layer is! ContainerLayer) {
      if (rect != null && !(layer is PictureLayer && layer.picture == null)) {
        covered = true;
      }
      return;
    }
    var inside = at;
    if (layer is OffsetLayer) inside += layer.offset;
    if (rect != null) {
      // What lies under it is blurred in, without anything drawn inside.
      if (layer is BackdropFilterLayer) {
        covered = true;
        return;
      }
      if (layer is _GripLayer) {
        if (grip != null || !plain) {
          covered = true;
        } else {
          grip = layer;
          gripAt = inside;
        }
        return;
      }
    }
    final kind = layer.runtimeType;
    final asIs =
        kind == OffsetLayer ||
        kind == ContainerLayer ||
        kind == ClipRectLayer ||
        kind == _GripLayer ||
        layer is AnnotatedRegionLayer ||
        // (A route that has come in keeps the layers of its way in.)
        (layer is OpacityLayer && layer.alpha == 255) ||
        (layer is TransformLayer && layer.transform?.isIdentity() == true);
    final clip = layer is ClipRectLayer ? layer.clipRect : null;
    final inner = clip == null ? clips : [...clips, clip.shift(at)];
    for (
      Layer? child = layer.firstChild;
      child != null && !covered;
      child = child.nextSibling
    ) {
      walk(child, inside, plain && asIs, inner);
    }
  }

  walk(root, Offset.zero, true, const []);
  final found = rect;
  if (found == null || covered) return null;
  return (
    rect: found,
    grip: grip,
    gripRect: grip == null ? Rect.zero : gripAt & grip!.size,
  );
}

bool _holds(Rect clip, Rect picture) =>
    clip.left <= picture.left + .01 &&
    clip.top <= picture.top + .01 &&
    clip.right >= picture.right - .01 &&
    clip.bottom >= picture.bottom - .01;

/// Whole physical pixels, or null.
DirectPlace? directPlace(Rect rect, double pixelRatio) {
  int? whole(double logical) {
    final physical = logical * pixelRatio, near = physical.roundToDouble();
    return (physical - near).abs() <= .02 ? near.toInt() : null;
  }

  final left = whole(rect.left), top = whole(rect.top);
  final right = whole(rect.right), bottom = whole(rect.bottom);
  if (left == null || top == null || right == null || bottom == null) {
    return null;
  }
  if (right <= left || bottom <= top) return null;
  return (left: left, top: top, width: right - left, height: bottom - top);
}

/// Watches the frames of one session window and switches its pictures over and
/// back. [wanted] names the picture that is shown now, or null while there is
/// none that could go (none yet, another size on its way, more than one).
class DirectPictureSwitch {
  DirectPictureSwitch(
    this.wanted, {
    this.settle = const Duration(milliseconds: 250),
  }) {
    _next();
  }
  final ({DirectPictureMedia media, int texture, int width, int height})?
  Function()
  wanted;

  /// Nothing may have covered the picture for this long: a menu that closes and
  /// a tooltip that follows it are one thing.
  final Duration settle;

  bool _disposed = false, _refused = false;
  Timer? _timer;
  _Shown? _waiting, _shown;
  bool _capturing = false;

  bool get active => _shown != null;

  void _next() => SchedulerBinding.instance.addPostFrameCallback((_) {
    if (_disposed) return;
    _next();
    _look();
  });

  void dispose() {
    _disposed = true;
    _timer?.cancel();
    _leave();
  }

  _Shown? _now() {
    if (_refused) return null;
    final want = wanted(), root = DirectPictureRoot.layer;
    if (want == null || root == null) return null;
    final view = uncoveredPicture(root, want.texture);
    if (view == null) return null;
    final ratio = WidgetsBinding
        .instance
        .platformDispatcher
        .views
        .first
        .devicePixelRatio;
    final place = directPlace(view.rect, ratio);
    // (A picture that is drawn larger or smaller stays Flutter's.)
    if (place == null ||
        place.width != want.width ||
        place.height != want.height) {
      return null;
    }
    return _Shown(want.media, want.texture, place, ratio, view.grip, view.gripRect);
  }

  void _look() {
    final now = _now();
    final shown = _shown;
    if (shown != null) {
      if (now != null && now.samePlace(shown)) {
        if (!now.sameGrip(shown)) {
          _shown = now;
          unawaited(_grip());
        }
        return;
      }
      _leave();
    }
    if (now == null) {
      _waiting = null;
      _timer?.cancel();
      _timer = null;
      return;
    }
    if (_waiting?.samePlace(now) == true && _timer != null) {
      _waiting = now;
      return;
    }
    _waiting = now;
    _timer?.cancel();
    _timer = Timer(settle, () {
      _timer = null;
      unawaited(_enter());
    });
  }

  Future<void> _enter() async {
    final waiting = _waiting;
    if (_disposed || waiting == null) return;
    // It counts from here on: a menu that opens while this is on its way is
    // answered with a leave after it.
    _waiting = null;
    _shown = waiting;
    try {
      final grip = await waiting.image();
      if (!identical(_shown, waiting)) {
        // The handle looks different already, or the picture is covered.
        final shown = _shown;
        if (shown == null || !shown.samePlace(waiting)) return;
        _shown = null;
        _waiting = shown;
        return await _enter();
      }
      if (await waiting.media.direct(waiting.texture, waiting.place, grip)) {
        return;
      }
      _refused = true;
    } catch (_) {
      // The stream was replaced meanwhile; the next one is looked at again.
    }
    if (_shown?.samePlace(waiting) == true) _shown = null;
  }

  /// The handle looks different: its image follows, one at a time.
  Future<void> _grip() async {
    if (_capturing) return;
    _capturing = true;
    try {
      for (_Shown? done; !_disposed && _shown != null && !identical(done, _shown);) {
        final shown = done = _shown!;
        final image = await shown.image();
        if (identical(shown, _shown)) await shown.media.directGrip(image);
      }
    } catch (_) {
      // (The next frame of the handle brings another one.)
    } finally {
      _capturing = false;
    }
  }

  void _leave() {
    final shown = _shown;
    _shown = null;
    if (shown == null) return;
    unawaited(shown.media.directLeave().catchError((Object _) {}));
  }
}

class _Shown {
  _Shown(
    this.media,
    this.texture,
    this.place,
    this.pixelRatio,
    this.grip,
    this.gripRect,
  ) : drawn = grip == null ? const [] : _pictures(grip);
  final DirectPictureMedia media;
  final int texture;
  final DirectPlace place;
  final double pixelRatio;
  final OffsetLayer? grip;
  final Rect gripRect;

  /// What the handle was drawn with: other pictures, another image.
  final List<Object> drawn;

  static List<Object> _pictures(ContainerLayer layer) => [
    for (Layer? at = layer.firstChild; at != null; at = at.nextSibling)
      if (at is PictureLayer)
        at.picture ?? 0
      else if (at is ContainerLayer) ...[
        at,
        ..._pictures(at),
      ] else
        at,
  ];

  bool samePlace(_Shown other) =>
      identical(media, other.media) &&
      texture == other.texture &&
      place == other.place;
  bool sameGrip(_Shown other) {
    if (!identical(grip, other.grip) ||
        gripRect != other.gripRect ||
        pixelRatio != other.pixelRatio ||
        drawn.length != other.drawn.length) {
      return false;
    }
    for (var i = 0; i < drawn.length; i++) {
      if (!identical(drawn[i], other.drawn[i])) return false;
    }
    return true;
  }

  /// The handle with its shadow, on the picture's own pixels.
  Future<DirectGripImage?> image() async {
    final grip = this.grip;
    if (grip == null || !grip.attached) return null;
    final far = gripRect.inflate(DirectPictureGrip.reach);
    final left = (far.left * pixelRatio).floor().clamp(
      place.left,
      place.left + place.width,
    );
    final top = (far.top * pixelRatio).floor().clamp(
      place.top,
      place.top + place.height,
    );
    final right = (far.right * pixelRatio).ceil().clamp(
      left,
      place.left + place.width,
    );
    final bottom = (far.bottom * pixelRatio).ceil().clamp(
      top,
      place.top + place.height,
    );
    final width = right - left, height = bottom - top;
    if (width == 0 || height == 0) return null;
    // (toImage rounds the size up: a hair less than whole stays whole.)
    final image = await grip.toImage(
      Rect.fromLTWH(
        left / pixelRatio - gripRect.left,
        top / pixelRatio - gripRect.top,
        (width - .01) / pixelRatio,
        (height - .01) / pixelRatio,
      ),
      pixelRatio: pixelRatio,
    );
    try {
      final data = await image.toByteData(format: ui.ImageByteFormat.rawRgba);
      if (data == null || image.width != width || image.height != height) {
        throw StateError('The handle cannot be read.');
      }
      return (
        rgba: data.buffer.asUint8List(data.offsetInBytes, data.lengthInBytes),
        width: width,
        height: height,
        left: left - place.left,
        top: top - place.top,
      );
    } finally {
      image.dispose();
    }
  }
}
