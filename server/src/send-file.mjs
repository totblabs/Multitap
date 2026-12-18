import { createReadStream } from 'node:fs';
import { pipeline } from 'node:stream';

// Sends a file as the rest of an answer whose head was written. pipeline closes
// the file when the browser cancels or the connection drops; pipe() leaves it
// open, and a deleted file keeps its disk space while it is open.
export function sendFile(res, path) {
  const file = createReadStream(path);
  pipeline(file, res, error => { if (error) res.destroy(); });
  return file;
}
