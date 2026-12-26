import 'dart:async';

import 'clipboard_session.dart';
import 'file_drop.dart';

/// file-drag-v1: a press in the picture whose pointer leaves the window. The
/// desktop is asked what it drags; files go on as a drag of this PC, and
/// anything else (a selection, a scroll bar) stays the press it was.
class PictureDrag {
  PictureDrag(this._source, this._clipboard);
  final FileDragSource _source;
  final ClipboardSession? Function() _clipboard;
  bool _held = false;

  /// The desktop has been asked.
  (ClipboardSession, ClipboardGrab)? _asking;

  /// This press has become a drag of this PC.
  bool _dragged = false;

  /// The drags of this PC (owner and offer), until what takes the files has answered: a program may read them for a while inside its
  /// drop.
  final _running = <(String, String), (ClipboardSession, ClipboardGrab)>{};

  /// A drag of this PC that ended by itself with the button still down (its files could not be listed). The desktop's own stands under
  /// the Host's window, which takes nothing, until the pointer is back in the picture: a button let go of outside must drop nothing there.
  (ClipboardSession, ClipboardGrab)? _parked;

  /// The left mouse button went down in the picture.
  void pressed() {
    if (!(_clipboard()?.givesDrags ?? false)) return;
    _stop('cancelled');
    _held = true;
    _dragged = false;
    _source.arm();
  }

  /// It is up, or the press is not the picture's any more.
  void released() {
    if (!_held) return;
    _held = false;
    _source.disarm();
    _stop('cancelled');
  }

  void _stop(String result) {
    final asking = _asking, parked = _parked;
    _asking = _parked = null;
    if (parked != null) _dragged = false;
    asking?.$1.grabEnded(asking.$2, result);
    parked?.$1.grabEnded(parked.$2, result);
  }

  Future<void> outside(bool outside) async {
    if (!outside) return _stop('back');
    final clipboard = _clipboard();
    if (!_held ||
        _asking != null ||
        _dragged ||
        clipboard == null ||
        !clipboard.givesDrags) {
      return;
    }
    final grab = clipboard.grabFiles(), asked = (clipboard, grab);
    _asking = asked;
    final files = await grab.files;
    if (_asking != asked) return;
    _asking = null;
    if (!files) return;
    _dragged = true;
    _running[(clipboard.owner, grab.id)] = asked;
    final said = await _source.drag(clipboard.owner, grab.id);
    if (said != 'started') ended(clipboard.owner, grab.id, said);
  }

  void ended(String owner, String offerId, String result) {
    final running = _running.remove((owner, offerId));
    if (running == null) return;
    if (result == 'held') {
      if (_held) {
        _parked = running;
        return;
      }
      result = 'cancelled';
    }
    // The desktop's own drag goes on, and may leave the picture again.
    if (result == 'back') _dragged = false;
    running.$1.grabEnded(running.$2, result);
  }

  void dispose() {
    released();
    _stop('cancelled');
  }
}
