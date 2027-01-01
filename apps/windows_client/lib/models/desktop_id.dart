// Ids of desktops, and what becomes of them when a machine changes its kind
// (the broker's desktop-kind.mjs): a local PC whose Proxmox was connected
// goes on as a VM, and a VM whose Proxmox is gone goes on as a local PC. The
// machine, its name and its people stay; the id is a new one, because
// released apps open no desktop whose id says PC and whose kind says VM.

// pve-<up to 12 digits> for a VM, pc-<uuid> for a local PC.
final _desktopId = RegExp(
  r'^(?:pve-[0-9]{1,12}|pc-[a-f0-9]{8}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{12})$',
);

/// `formerId` of the desktop [id] in the broker's list: the id it had before.
/// Null when there is none, and for anything that is no id of another desktop.
String? formerDesktopId(Object? value, Object? id) =>
    value is String && value != id && _desktopId.hasMatch(value) ? value : null;

/// The desktop that an id kept elsewhere names (the tray menu, a shortcut on
/// the home screen, the desktop opened last): the one that has it ([has]),
/// else the one that had it before ([had]). Null when two say they had it:
/// which one was meant is then not known.
T? desktopNamed<T>(
  Iterable<T> desktops, {
  required bool Function(T desktop) has,
  required bool Function(T desktop) had,
}) {
  for (final desktop in desktops) {
    if (has(desktop)) return desktop;
  }
  final before = desktops.where(had).take(2).toList();
  return before.length == 1 ? before.single : null;
}
