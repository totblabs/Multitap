import { test } from 'node:test';
import assert from 'node:assert/strict';
import { WebSocket } from 'ws';
import { Relay } from '../src/relay.mjs';
import { Store } from '../src/store.mjs';

// A drive, print or USB peer that sent anything since the previous heartbeat is
// alive and is not pinged, as on the clipboard and the Host channel: an installed
// Host's WinHTTP writes its pong from its receiving thread, inside a 256 KiB
// drive write or a print chunk it is sending, and the relay's ws parser then
// drops the pair (apps/windows_host/src/websocket_send.hpp). Silent peers are
// still pinged and closed when they do not answer.
for (const [name, reason] of [['drive', 'drive_transport_closed'], ['print', 'print_transport_closed'], ['usb', 'usb_transport_closed']]) {
  test(`${name}: peers with traffic since the last heartbeat are not pinged; silent ones still are`, () => {
    const relay = new Relay({ store: new Store(':memory:'), publicOrigin: 'https://side-channel-fixture.example', authorizationMs: 3600000, heartbeatMs: 3600000 });
    try {
      const channel = relay[name], pings = [], closed = [];
      const peer = role => ({ readyState: WebSocket.OPEN, ping: () => pings.push(role) });
      channel.closePair = (pair, why) => closed.push(why);
      const pair = { client: peer('client'), host: peer('host'), clientAlive: true, hostAlive: true, hostTraffic: true };
      channel.pairs.add(pair);
      channel.heartbeat();
      assert.deepEqual(pings, ['client']); assert.equal(pair.hostAlive, true); assert.equal(pair.hostTraffic, false);
      pair.clientAlive = true; // its pong
      channel.heartbeat();
      assert.deepEqual(pings, ['client', 'client', 'host']); assert.deepEqual(closed, []);
      channel.heartbeat(); // neither answered
      assert.deepEqual(closed, [reason]);
    } finally { relay.close(); relay.store.close(); }
  });
}
