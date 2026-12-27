// A VM's keyboard is QEMU's 101-key one. Windows' Korean layout on it (kbd101a) has 한/영 on the right Alt and 한자 on
// the right Ctrl, and ignores the scan codes of the two keys only a Korean keyboard has (Lang1, Lang2). So one of those
// two is pressed there as the key that does its work. Of these keys Windows can deliver the release alone, and noVNC
// drops a release without its press.
const works = {HangulMode: [0xffea, 'AltRight'], HanjaMode: [0xffe4, 'ControlRight']};
const places = new Map([['Lang1', 'HangulMode'], ['Lang2', 'HanjaMode']]);
const virtualKeys = new Map([[0x15, 'HangulMode'], [0x19, 'HanjaMode']]);
export function createHangulKeyAdapter({getRfb, canSend, platform = globalThis.navigator?.userAgentData?.platform || globalThis.navigator?.platform || ''}) {
  const windows = /^Win/i.test(platform);
  // passed: keys whose press went to noVNC. Their release does too, whatever Windows calls it then: swallowed, it left
  // the right Alt down in the VM. tapped: the Korean keyboard's own keys, whose press was a whole one in the VM.
  const passed = new Set(), tapped = new Set();
  function reset() { passed.clear(); tapped.clear(); }
  function handle(event) {
    const canvas = event.target, press = event.type === 'keydown';
    if (!windows || !event.isTrusted || !['keydown','keyup'].includes(event.type) ||
        canvas?.tagName !== 'CANVAS' || canvas.ownerDocument?.activeElement !== canvas) return false;
    const rfb = getRfb();
    if (!rfb || !canSend() || rfb.viewOnly) { reset(); return false; }
    const code = event.code === 'Unidentified' ? '' : event.code || '';
    // The PC's input method can take the press: it is called Process then, and only the place says which key it was.
    const unnamed = !event.key || event.key === 'Unidentified' || (press && event.key === 'Process');
    const name = Object.hasOwn(works, event.key ?? '') ? event.key : unnamed ? (code ? places.get(code) : virtualKeys.get(event.keyCode)) : undefined;
    if (code && !places.has(code)) {
      if (press) { passed.add(code); return false; }
      if (passed.delete(code) || !name) return false;
      rfb.sendKey(...works[name]);
    } else if (press) {
      if (!name) return false;
      if (!event.repeat) rfb.sendKey(...works[name]);
      tapped.add(code || name);
    } else if (!tapped.delete(code || name)) {
      if (!name) return false;
      rfb.sendKey(...works[name]);
    }
    event.preventDefault(); event.stopImmediatePropagation();
    return true;
  }
  return {handle, reset};
}
