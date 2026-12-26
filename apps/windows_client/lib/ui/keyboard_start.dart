import 'dart:async';

import 'package:flutter/foundation.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

/// Where the keyboard starts on a screen of the Windows app, so that it is
/// used without a click: [node] has the focus while nothing else on the screen
/// does. `autofocus` is asked once, as a widget is built: too early for a field
/// that waits for what was saved, and spent on a button that is still off or
/// goes off and on again.
///
/// A screen under a dialog or a [KeyboardCover] is asked again when it is in
/// front, and so is one in a window behind another: a focus there would make
/// Windows activate that window. Never on a phone, where a focused field opens
/// the keyboard over the screen.
class KeyboardStart extends StatefulWidget {
  const KeyboardStart({
    super.key,
    required this.node,
    this.unasked = false,
    required this.child,
  });

  /// Null while there is nothing to type into or to press.
  final FocusNode? node;

  /// It comes up by itself, maybe while somebody types: the keyboard goes to
  /// it only once no key was pressed for [pause]. An Enter meant for the
  /// document must not press a button that nobody has seen yet.
  final bool unasked;
  static const pause = Duration(milliseconds: 700);
  final Widget child;

  @override
  State<KeyboardStart> createState() => _KeyboardStartState();
}

class _KeyboardStartState extends State<KeyboardStart>
    with WidgetsBindingObserver {
  bool _front = false;

  /// Runs while a key may still be meant for what was here before.
  Timer? _typing;

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    HardwareKeyboard.instance.addHandler(_key);
    _pause();
  }

  void _pause() {
    if (!widget.unasked || defaultTargetPlatform != TargetPlatform.windows) {
      return;
    }
    _typing?.cancel();
    _typing = Timer(KeyboardStart.pause, () {
      _typing = null;
      _ask();
    });
  }

  bool _key(KeyEvent event) {
    if (_typing != null) _pause();
    return false;
  }

  @override
  void didChangeDependencies() {
    super.didChangeDependencies();
    final cover = context.dependOnInheritedWidgetOfExactType<KeyboardCover>();
    final front =
        cover?.covered != true && ModalRoute.isCurrentOf(context) != false;
    if (front && !_front) _ask();
    _front = front;
  }

  @override
  void didUpdateWidget(KeyboardStart oldWidget) {
    super.didUpdateWidget(oldWidget);
    _ask();
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    if (state != AppLifecycleState.resumed) return;
    _pause();
    _ask();
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    HardwareKeyboard.instance.removeHandler(_key);
    _typing?.cancel();
    super.dispose();
  }

  void _ask() {
    if (widget.node == null ||
        defaultTargetPlatform != TargetPlatform.windows) {
      return;
    }
    // After the frame that builds the field or turns the button on.
    WidgetsBinding.instance
      ..addPostFrameCallback((_) => _start())
      ..ensureVisualUpdate();
  }

  void _start() {
    final node = widget.node;
    final lifecycle = WidgetsBinding.instance.lifecycleState;
    if (!mounted ||
        node == null ||
        !_front ||
        _typing != null ||
        (lifecycle != null && lifecycle != AppLifecycleState.resumed)) {
      return;
    }
    final focused = FocusScope.of(
      context,
      createDependency: false,
    ).focusedChild;
    if (focused == null || !focused.canRequestFocus) node.requestFocus();
  }

  @override
  Widget build(BuildContext context) => widget.child;
}

/// Tells a [KeyboardStart] under it that its screen is [covered], and when it
/// no longer is.
class KeyboardCover extends InheritedWidget {
  const KeyboardCover({super.key, required this.covered, required super.child});
  final bool covered;

  @override
  bool updateShouldNotify(KeyboardCover oldWidget) =>
      covered != oldWidget.covered;
}
