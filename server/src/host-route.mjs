import { isIPv4 } from 'node:net';
import { HttpError } from './errors.mjs';

// host-route-v1: the address Hosts inside this server's own network reach it at, so a router that loops traffic
// for its own public address back (hairpin NAT) is skipped. The Broker offers it in host.capabilities.ack (a Host
// resolves the public name to it for its channel, and keeps checking the public name's certificate) and lists it
// first among a Host's UDP relays (udp-relay.mjs relaysFor). A Host that cannot reach it falls back to the public
// name: its channel after a failed attempt, its UDP media because it binds the first relay that answers.
//
// MULTITAP_HOST_ROUTE in the server's .env decides where it is set (config.mjs); otherwise the administrator saves
// it in the console (settings.host_route, PUT /api/v1/admin/host-route). Saved, it applies at once: sessions that
// start from then on list it for the Host, and a Host channel gets it when it next connects.
//
// The channel's own address (settings.host_channel_route, MULTITAP_HOST_CHANNEL_ROUTE): where another machine takes
// HTTPS for this server (a proxy such as nginx in front of it), the Host's channel has to reach that machine, while
// its UDP media comes to this server. Set, the channel is offered that address; unset, the route above, as before.
// Without it, a route set to this server's own address sent the channel to a machine with no HTTPS: the Host's
// routed attempt failed and it went round the router again for the next ten minutes (broker_route.hpp).
export const hostRouteSetting = 'host_route';
export const hostChannelRouteSetting = 'host_channel_route';

// An IPv4 address a Host could be sent to, or null for none ('' clears). Not 0.0.0.0/8, loopback, link-local,
// multicast or broadcast: none of those is this server as a Host in its network sees it.
export function hostRouteAddress(value) {
  if (value === null || value === undefined || value === '') return null;
  if (typeof value !== 'string' || !isIPv4(value)) throw new HttpError(400, 'invalid_host_route');
  const [a, b] = value.split('.').map(Number);
  if (a === 0 || a === 127 || a >= 224 || (a === 169 && b === 254)) throw new HttpError(400, 'invalid_host_route');
  return value;
}

export class HostRoute {
  // fixed, fixedChannel: what .env sets (null: none). apply(udp, channel): hands the routes in force to the relay.
  constructor({ store, fixed = null, fixedChannel = null, apply = () => {} }) {
    Object.assign(this, { store, fixed: fixed ?? null, fixedChannel: fixedChannel ?? null, apply });
  }
  read(key) {
    try { return hostRouteAddress(this.store.setting(key) ?? null); } catch { return null; }
  }
  saved() { return this.read(hostRouteSetting); }
  // The route: first among a Host's UDP relays, and its channel's address unless the channel has its own.
  current() { return this.fixed ?? this.saved(); }
  savedChannel() { return this.read(hostChannelRouteSetting); }
  // What a Host channel is offered in host.capabilities.ack.
  channel() { return this.fixedChannel ?? this.savedChannel() ?? this.current(); }
  describe() {
    return { fixed: this.fixed, saved: this.saved(), current: this.current(),
      channel: { fixed: this.fixedChannel, saved: this.savedChannel(), current: this.fixedChannel ?? this.savedChannel() } };
  }
  // input: {address?, channel?}; each one given is saved ('' clears it). Both are checked before either is saved.
  save(input, actor) {
    const given = key => input && Object.hasOwn(input, key);
    if (!given('address') && !given('channel')) throw new HttpError(400, 'invalid_host_route');
    if ((given('address') && this.fixed) || (given('channel') && this.fixedChannel)) throw new HttpError(409, 'host_route_fixed');
    const address = given('address') ? hostRouteAddress(input.address) : undefined;
    const channel = given('channel') ? hostRouteAddress(input.channel) : undefined;
    if (address !== undefined) this.store.saveSetting(hostRouteSetting, address ?? '', actor);
    if (channel !== undefined) this.store.saveSetting(hostChannelRouteSetting, channel ?? '', actor);
    this.apply(this.current(), this.channel());
    return this.describe();
  }
}
