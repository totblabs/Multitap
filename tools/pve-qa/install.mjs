// node install.mjs <iso> <machine ...>: Proxmox's ISO to running Proxmox servers.
import { install, machines, network } from './machines.mjs';
const [iso, ...ids] = process.argv.slice(2), list = ids.map(id => machines[id]); network(list); await install(iso, list); process.exit(0);
