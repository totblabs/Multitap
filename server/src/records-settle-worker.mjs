// The thread that carries the log of the records over into their file (records.mjs recordsSettle), with a
// connection of its own. Carrying it over waits for the disk twice, the log and then the file, and the
// thread that stores the records is the one that relays input and the streams that have no UDP.
// A passive checkpoint from a second connection holds back neither a reader nor a writer of the first.
import { parentPort, workerData } from 'node:worker_threads';
import { DatabaseSync } from 'node:sqlite';

const closed = new Int32Array(workerData.closed);
let db = null, asked = false;

function settle() {
  asked = false;
  let state;
  try {
    if (!db) { db = new DatabaseSync(workerData.path); db.exec('PRAGMA busy_timeout=2000; PRAGMA synchronous=NORMAL;'); }
    const row = db.prepare('PRAGMA wal_checkpoint(PASSIVE)').get();
    state = { busy: row.busy, log: row.log, checkpointed: row.checkpointed };
  } catch (error) { state = { error: String(error?.errcode ?? error?.code ?? 'unknown').slice(0, 40) }; }
  parentPort.postMessage(state);
}

parentPort.on('message', message => {
  if (message === 'close') {
    // The connection goes before the store's own: the files are free, and the store's is SQLite's last one.
    try { db?.close(); } catch { /* ends with the thread */ }
    db = null; Atomics.store(closed, 0, 1); Atomics.notify(closed, 0); parentPort.close();
    return;
  }
  // Several requests that waited while one was done are one.
  if (!asked) { asked = true; setImmediate(settle); }
});
