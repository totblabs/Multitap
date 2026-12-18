import assert from 'node:assert/strict';

// Takes the relay's own heartbeat of a drive, print or USB channel (its timer no
// longer runs it) and records which side of the channel's one pair each
// heartbeat pings. check(expected): one heartbeat, once both sides answered the
// previous one, then the sides pinged so far.
export async function watchPings(channel) {
  const heartbeat = channel.heartbeat.bind(channel); channel.heartbeat = () => {};
  const [pair] = channel.pairs, pings = [];
  for (const role of ['client', 'host']) {
    const ws = pair[role], ping = ws.ping.bind(ws);
    ws.ping = (...args) => { pings.push(role); return ping(...args); };
  }
  const answered = async () => {
    for (let n = 0; n < 200 && !(pair.clientAlive && pair.hostAlive); n++) await new Promise(resolve => setTimeout(resolve, 10));
    assert.ok(pair.clientAlive && pair.hostAlive, 'a ping went unanswered');
  };
  await answered(); pair.clientTraffic = pair.hostTraffic = false;
  return { pair, pings, async check(expected) { await answered(); heartbeat(); assert.deepEqual(pings, expected); } };
}
