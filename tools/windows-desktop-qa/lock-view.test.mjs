import assert from 'node:assert/strict';
import { test } from 'node:test';
import { tmpdir } from 'node:os';

// viewer.mjs reads what it is started with as it is loaded; nothing is asked of a server here.
process.argv.splice(2, process.argv.length, 'http://127.0.0.1:9', 'http://127.0.0.1:9', tmpdir(), 'x', 'x'); process.env.HOST_VERSION ??= '1.1.123';
const { ownAgain } = await import('./lock-view.mjs');

const host = 'Root\\SunshineVirtualDisplay', card = 'PCI\\VEN_1002&DEV_15BF', basic = 'PCI\\VEN_1234&DEV_1111';
const row = (...displays) => ({ displays: displays.map(d => d[0]), adapters: displays.map(d => d[1]) });
const mine = ['DISPLAY1 1024x768 at 0,0 first', host], monitor = ['DISPLAY1 2560x1440 at 0,0 first', card], second = ['DISPLAY2 1920x1080 at 2560,0', card], qemu = ['DISPLAY14 1280x800 at 0,0 first', basic];

test('The displays of before, also where Windows numbered one anew', () => {
  for (const own of [row(mine), row(monitor), row(monitor, second)]) assert.deepEqual(ownAgain(own, own), { left: own.displays });
  assert.ok(ownAgain(row(mine), row(['DISPLAY3 1024x768 at 0,0 first', host]))); assert.ok(ownAgain(row(monitor, second), row(second, monitor)));
});
test('A monitor on an adapter that showed none before is told; the Host\'s own may be off then', () => {
  assert.deepEqual(ownAgain(row(mine), row(qemu)).others, [`${qemu[0]} on ${basic.toLowerCase()}`]);
  assert.equal(ownAgain(row(monitor), row(monitor, ['DISPLAY14 1280x800 at 2560,0', basic])).others.length, 1);
});
test('Every display of before has to stand as it did', () => {
  const wrong = [
    [row(mine), row(['DISPLAY1 1600x900 at 0,0 first', host]), 'the size of the stream stays'],
    [row(mine), row(qemu, ['DISPLAY1 1600x900 at 1280,0', host]), 'so it does beside another'],
    [row(mine), row(qemu, ['DISPLAY1 1024x768 at 1280,0', host]), 'moved aside'],
    [row(mine), row(), 'no display at all'],
    [row(monitor), row(mine), 'the monitor of this PC stays off'],
    [row(monitor), row(qemu), 'also where another came'],
    [row(monitor, second), row(monitor), 'one of two stays off'],
    [row(monitor, second), row(['DISPLAY1 2560x1440 at 1920,0', card], ['DISPLAY2 1920x1080 at 0,0 first', card]), 'the two changed places'],
    [row(monitor), row(['DISPLAY1 1920x1080 at 0,0 first', card], ['DISPLAY14 1280x800 at 1920,0', basic]), 'another size beside a new one'],
    [row(monitor), row(monitor, ['DISPLAY2 1024x768 at 2560,0', host]), 'the Host\'s own monitor stays on'],
  ];
  for (const [own, left, why] of wrong) assert.throws(() => ownAgain(own, left), /the displays are/, why);
});
