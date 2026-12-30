// What the next update of this server needs of its disk and what the setup
// files take of it (update-space.mjs), for the command on the machine:
// `multitap status` and `multitap backup` (deploy/docker/multitap) run this in
// a container of the server's image that can only read the data volume.
//
//   node update-space-cli.mjs <data folder>
//
// Output: needed=<KB> and installers=<KB>. Nothing, and exit code 1, where one
// of them is not known.
import { join, resolve } from 'node:path';
import { dataSize } from './admin-resources.mjs';
import { updateSpace } from './update-space.mjs';

const data = resolve(process.argv[2] ?? ''), kb = bytes => Math.ceil(bytes / 1024);
const space = await dataSize(data, { maxMs: 20000 }).then(bytes => updateSpace(join(data, 'downloads'), bytes, data)).catch(() => null);
if (space) console.log(`needed=${kb(space.neededBytes)}\ninstallers=${kb(space.installerBytes)}`);
else process.exitCode = 1;
