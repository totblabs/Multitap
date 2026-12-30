// update-space-v1: how much free disk the next update of a Docker server needs,
// and how much of the disk its app and Host setup files take. 홈 says so when
// the update would not fit (admin/js/overview.js), and `multitap status` and
// `multitap backup` read the same numbers (update-space-cli.mjs).
//
// An update holds these at the same time:
//  - the image of the new release, as it comes and unpacked. Most of it are its
//    setup files, which no packing makes smaller; the rest (Debian, Node.js,
//    the server) is at most about 400 MB for both, when all of it is new;
//  - the setup files once more, in the data volume (download-bundle.mjs);
//  - the copy of the data without the setup files and without the records
//    (records.mjs: a file of their own that such a copy leaves out), as it is
//    and made small (copy_ready in deploy/docker/multitap).
// The setup files of the next release are about as large as the ones this
// server offers now. A server that offers none cannot tell: null.
import { lstat, readdir } from 'node:fs/promises';
import { join } from 'node:path';
import { readReleases } from './downloads.mjs';
import { latestAndroid, latestWindows } from '../admin/download-choices.js';
import { recordsFileName } from './records.mjs';

const restOfImage = 400 * 1024 * 1024;

// `dataBytes`: the size of the whole data folder (dataSize in admin-resources.mjs), null when it is not known.
// `dataDir`: that folder, for the size of the records in it.
export async function updateSpace(downloads, dataBytes, dataDir = null) {
  if (!Number.isSafeInteger(dataBytes)) return null;
  const releases = await readReleases(downloads);
  const offered = [latestWindows(releases, 'client'), latestWindows(releases, 'host'), ...latestAndroid(releases)?.files ?? []].reduce((sum, entry) => sum + (entry?.size ?? 0), 0);
  if (!offered) return null;
  let installerBytes = 0;
  for (const name of await readdir(downloads)) if (/\.(?:exe|apk)$/.test(name)) {
    try { installerBytes += (await lstat(join(downloads, name))).size; } catch (error) { if (error.code !== 'ENOENT') throw error; /* It has just left (removeLeaving). */ }
  }
  let recordBytes = 0;
  if (dataDir) for (const name of await readdir(dataDir)) if (name.startsWith(recordsFileName)) {
    try { recordBytes += (await lstat(join(dataDir, name))).size; } catch (error) { if (error.code !== 'ENOENT') throw error; /* SQLite has just taken its log away. */ }
  }
  return { neededBytes: restOfImage + 3 * offered + 2 * Math.max(0, dataBytes - installerBytes - recordBytes), installerBytes };
}
