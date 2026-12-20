// SERVER_CLOCK_BEHIND=<hours>: the server's clock is behind the machine's, as for an app on a PC whose clock is wrong.
// node --import <this file> host.mjs: also in the server's worker threads.
const behind = Number(process.env.SERVER_CLOCK_BEHIND || 0) * 3_600_000;
if (behind) { const Real = Date; globalThis.Date = class extends Real { constructor(...a) { super(...(a.length ? a : [Real.now() - behind])); } static now() { return Real.now() - behind; } }; }
