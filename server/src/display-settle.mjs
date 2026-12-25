// display-settle-v1. Windows rebuilds its screens when a monitor is added or
// removed, and for that moment (0.7 s on a fresh desktop, 2026-12-26) the Host
// reports a virtual display that is not ready. The first connection to a new
// desktop asks for exactly that change, one monitor instead of two, and then
// for the stream: a request that fell into the moment was refused with "the
// virtual display isn't ready" although it was a moment later.
// So a display that stopped being ready less than settleMs ago holds a request
// until the Host reports it again, at most to the end of that time. A display
// that has been away longer is refused at once, as before.
// Memory only; every wait ends when the broker closes or the client goes away.
// Called for every report of the Host. Without a signed-in Windows session no
// display is read at all, so the time begins when there is one.
export function observeDisplayReady(host, capabilities, now = Date.now()) {
  if (!capabilities || capabilities.virtualDisplayReady || !capabilities.interactiveSession) host.displayUnreadyAt = undefined;
  else host.displayUnreadyAt ??= now;
}

export class DisplaySettleWaits {
  // unreadySince(desktopId): when the display of this desktop's connected Host
  // stopped being ready, or null when a stream is not refused for that.
  constructor({ unreadySince, settleMs = 5000, maxWaits = 256, maxPerUser = 8, now = Date.now }) {
    Object.assign(this, { unreadySince, settleMs, maxWaits, maxPerUser, now });
    this.waits = new Set(); this.closed = false;
  }
  get size() { return this.waits.size; }
  left(desktopId) {
    const since = this.unreadySince(desktopId);
    return since === null ? 0 : Math.max(0, Math.min(this.settleMs, since + this.settleMs - this.now()));
  }
  // Resolves when there is nothing (more) to wait for: true after a wait, false
  // when there was none. The caller then asks for the stream and gets its real
  // answer. `abandoned`: the request's response.
  wait(desktopId, userId, abandoned = null) {
    const left = this.closed ? 0 : this.left(desktopId);
    if (!left || this.waits.size >= this.maxWaits) return Promise.resolve(false);
    let mine = 0;
    for (const wait of this.waits) if (wait.userId === userId) ++mine;
    if (mine >= this.maxPerUser) return Promise.resolve(false);
    return new Promise(resolve => {
      const wait = { desktopId, userId, end: () => { if (!this.waits.delete(wait)) return; clearTimeout(wait.timer); abandoned?.off?.('close', wait.end); resolve(true); } };
      wait.timer = setTimeout(wait.end, left); wait.timer.unref?.();
      abandoned?.once?.('close', wait.end);
      this.waits.add(wait);
    });
  }
  // Something about this desktop's Host changed (Relay.hostEvent).
  wake(desktopId) {
    if (!this.waits.size || this.left(desktopId)) return;
    for (const wait of [...this.waits]) if (wait.desktopId === desktopId) wait.end();
  }
  close() {
    this.closed = true;
    for (const wait of [...this.waits]) wait.end();
  }
}
