// Recheck live channels after a successful HTTP mutation. An explicit
// revocation must always be observed before the next I/O callback.
export function responseChecks({ relay, desktopEvents, logger }) {
  let queued = false, wake = false, closed = false;
  let grantTurn = null, trailing = false;
  function changed(notify = true) {
    if (closed) return;
    wake ||= notify || trailing;
    trailing = false;
    if (queued) return;
    queued = true;
    queueMicrotask(() => {
      const notifyNow = wake;
      queued = wake = false;
      if (closed) return;
      try {
        relay.revalidate();
        if (notifyNow) desktopEvents.notify();
      } catch (error) {
        logger.error(JSON.stringify({ event: 'revalidate_error', type: error?.name }));
      }
    });
  }
  // An ordinary stream grant reserves an unoccupied desktop. It revokes
  // nothing. Keep the first check and merge only subsequent grants until
  // the check phase. Every ordinary mutation still takes the fast path
  // above, including one arriving in the middle of the same burst.
  function reserved() {
    if (closed) return;
    if (grantTurn !== null) {
      trailing = true;
      return;
    }
    changed();
    grantTurn = setImmediate(() => {
      grantTurn = null;
      if (trailing) changed();
    });
  }
  function close() {
    closed = true;
    if (grantTurn !== null) clearImmediate(grantTurn);
    grantTurn = null;
  }
  return { changed, reserved, close };
}
