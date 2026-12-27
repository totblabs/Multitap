import test from 'node:test';
import assert from 'node:assert/strict';
import {createHangulKeyAdapter} from '../admin/console/hangul-key.js';

// The unchanged noVNC keyboard stands behind the adapter, as in the page. What its modules read while they load:
const quiet={addEventListener(){},removeEventListener(){}};
globalThis.MutationObserver=class{observe(){}disconnect(){}};
Object.defineProperty(globalThis,'navigator',{configurable:true,value:{platform:'Win32',userAgent:'Fixture browser',maxTouchPoints:0}});
globalThis.window={...quiet,devicePixelRatio:1};
globalThis.document={...quiet,documentElement:{},body:{appendChild(){}},createElement:()=>({style:{},appendChild(){},parentNode:{removeChild(){}}})};
const {default:Keyboard}=await import('../admin/console/vendor/novnc/1.7.0/core/input/keyboard.js');

function fixture(platform='Win32') {
  const sent=[], canvas={tagName:'CANVAS',ownerDocument:{}};
  canvas.ownerDocument.activeElement=canvas;
  const rfb={viewOnly:false,sendKey:(...args)=>sent.push(args)};
  let active=true;
  const adapter=createHangulKeyAdapter({getRfb:()=>rfb,canSend:()=>active,platform});
  const event=(type,extra={})=>({type,key:'HangulMode',code:'Lang1',keyCode:0x15,isTrusted:true,target:canvas,repeat:false,
    prevented:false,stopped:false,preventDefault(){this.prevented=true;},stopImmediatePropagation(){this.stopped=true;},...extra});
  return {sent,canvas,rfb,adapter,event,setActive:value=>active=value};
}
// What the VM's keyboard gets from the page: + a press, - a release.
function vm() {
  const f=fixture(),keys=[],listeners={};
  const send=(keysym,code,down)=>{if(down===undefined){send(keysym,code,true);send(keysym,code,false);}else keys.push((down?'+':'-')+code);};
  f.rfb.sendKey=send;
  const keyboard=new Keyboard({addEventListener:(type,listener)=>{listeners[type]=listener;}});keyboard.onkeyevent=send;keyboard.grab();
  const type=event=>{const e=f.event(event.type,{timeStamp:0,location:0,stopPropagation(){},getModifierState:()=>false,...event});if(!f.adapter.handle(e))listeners[e.type](e);};
  return {...f,keys,type};
}
const down=(key,code,keyCode,extra)=>({type:'keydown',key,code,keyCode,...extra}),up=(key,code,keyCode)=>({type:'keyup',key,code,keyCode});
// Which keyboard and which setting of the PC's Windows gives which events (`code` is the place of the key, `key` and
// `keyCode` are what Windows makes of it). The VM's keyboard is always QEMU's 101-key one: 한/영 is its right Alt and
// 한자 its right Ctrl, and it does not know the two keys of the Korean keyboard.
// Seen by the Windows app (remote_input.cpp, remote_keyboard_test.cpp): the Korean keyboard's own keys as a release
// alone (scan codes F2 and F1), the right Alt and Ctrl as a pair. Not seen, but known of Chromium, which Chrome, Edge
// and the app's Console window (WebView2) share: its names for these keys, and that a press the PC's own input method
// took is called `Process` with the key code 229 while its release keeps its name.
const keyboards=[
  ['Korean 103/106-key keyboard, 한/영: its release alone',[up('HangulMode','Lang1',21)],['+AltRight','-AltRight']],
  ['Korean 103/106-key keyboard, 한자: its release alone',[up('HanjaMode','Lang2',25)],['+ControlRight','-ControlRight']],
  ['the same 한/영 as a pair (a keyboard or a remote tool that sends both), with its repeats',[down('HangulMode','Lang1',21),down('HangulMode','Lang1',21,{repeat:true}),up('HangulMode','Lang1',21)],['+AltRight','-AltRight']],
  ['the same 한자 as a pair',[down('HanjaMode','Lang2',25),up('HanjaMode','Lang2',25)],['+ControlRight','-ControlRight']],
  ['한/영 as a pair whose press the PC\'s input method took',[down('Process','Lang1',229),up('HangulMode','Lang1',21)],['+AltRight','-AltRight']],
  ['101-key keyboard, "type 1" (kbd101a, what a new Windows has): the right Alt is 한/영',[down('HangulMode','AltRight',21),up('HangulMode','AltRight',21)],['+AltRight','-AltRight']],
  ['the same right Alt whose press the PC\'s input method took',[down('Process','AltRight',229),up('HangulMode','AltRight',21)],['+AltRight','-AltRight']],
  ['101-key keyboard, "type 1": the right Ctrl is 한자',[down('HanjaMode','ControlRight',25),up('HanjaMode','ControlRight',25)],['+ControlRight','-ControlRight']],
  ['the same right Ctrl whose press the PC\'s input method took',[down('Process','ControlRight',229),up('HanjaMode','ControlRight',25)],['+ControlRight','-ControlRight']],
  ['101-key keyboard, "type 2" (kbd101b), the two the other way round: the keys stay the keys they are',[down('HangulMode','ControlRight',21),up('HangulMode','ControlRight',21),down('HanjaMode','AltRight',25),up('HanjaMode','AltRight',25)],['+ControlRight','-ControlRight','+AltRight','-AltRight']],
  ['another layout: a plain right Alt',[down('Alt','AltRight',18),up('Alt','AltRight',18)],['+AltRight','-AltRight']],
  ['another layout: AltGr (Ctrl and Alt at once)',[down('Control','ControlLeft',17),down('AltGraph','AltRight',18),up('Control','ControlLeft',17),up('AltGraph','AltRight',18)],['+AltRight','-AltRight']],
  ['a key without a place (a program that sends the Korean key alone)',[down('HangulMode','',21),up('HangulMode','',21),up('HanjaMode','',25)],['+AltRight','-AltRight','+ControlRight','-ControlRight']],
];
for(const [name,events,keys] of keyboards)test('to the VM: '+name,()=>{const f=vm();for(const event of events)f.type(event);assert.deepEqual(f.keys,keys);});
test('to the VM: no key stays down, whatever came before, and the next key is itself',()=>{
  const f=vm();for(const [,events] of [...keyboards,...keyboards])for(const event of events)f.type(event);
  const held=new Set();for(const key of f.keys)if(key[0]==='+')held.add(key.slice(1));else assert.ok(held.delete(key.slice(1)),'a release has its press');
  assert.deepEqual([...held],[]);
  f.keys.length=0;f.type(down('a','KeyA',65));f.type(up('a','KeyA',65));assert.deepEqual(f.keys,['+KeyA','-KeyA']);
});
test('Windows identified orphan Korean release emits one public Right Alt tap',()=>{
  const f=fixture(),e=f.event('keyup'); assert.equal(f.adapter.handle(e),true);
  assert.deepEqual(f.sent,[[0xffea,'AltRight']]); assert.equal(e.prevented,true); assert.equal(e.stopped,true);
  f.adapter.handle(f.event('keyup')); assert.equal(f.sent.length,2);
});
test('of a pair the press is the whole tap: a press without a release leaves no key down, repeats and the release add none',()=>{
  const f=fixture();
  for(const [type,taps] of [['keydown',1],['keydown',2],['keyup',2]]){assert.equal(f.adapter.handle(f.event(type)),true);assert.equal(f.sent.length,taps);}
  // Held since before the picture had the keyboard: that press was not for the VM.
  for(const event of [f.event('keydown',{repeat:true}),f.event('keyup')]){assert.equal(f.adapter.handle(event),true);assert.equal(f.sent.length,2);}
  assert.deepEqual(f.sent,Array.from({length:2},()=>[0xffea,'AltRight']));
});
test('lifecycle reset sends no fake key and never discards the first new orphan release',()=>{
  const f=fixture();f.adapter.handle(f.event('keydown'));f.sent.length=0;f.adapter.reset();f.adapter.reset();assert.equal(f.sent.length,0);
  f.adapter.handle(f.event('keyup'));assert.equal(f.sent.length,1);
  f.adapter.handle(f.event('keyup'));assert.equal(f.sent.length,2);
});
test('physical Lang1 observations: a mixed Process down and identified release are one press, and the next release alone is another',()=>{
  const f=fixture();
  assert.equal(f.adapter.handle(f.event('keydown',{key:'Process',keyCode:229,isComposing:true})),true);
  assert.equal(f.adapter.handle(f.event('keyup')),true);assert.deepEqual(f.sent,[[0xffea,'AltRight']]);
  assert.equal(f.adapter.handle(f.event('keyup')),true);assert.equal(f.sent.length,2);
  f.adapter.handle(f.event('keydown',{key:'Process',keyCode:229,isComposing:true}));
  assert.equal(f.adapter.handle(f.event('keyup',{key:'Process',keyCode:229,isComposing:true})),true);assert.equal(f.sent.length,3);
  assert.equal(f.adapter.handle(f.event('keyup')),true);assert.equal(f.sent.length,4);
});
test('missing-code identified VK_HANGUL and unidentified Lang1 retain physical identity',()=>{
  const f=fixture();for(const extra of [{key:'Unidentified',code:'',keyCode:0x15},{key:'Unidentified',code:'Lang1',keyCode:0},{key:'HangulMode',code:'AltRight',keyCode:0x15}])assert.equal(f.adapter.handle(f.event('keyup',extra)),true);
  assert.deepEqual(f.sent,Array.from({length:3},()=>[0xffea,'AltRight']));
  f.sent.length=0;for(const extra of [{key:'Unidentified',code:'',keyCode:0x19},{key:'Unidentified',code:'Lang2',keyCode:0}])assert.equal(f.adapter.handle(f.event('keyup',extra)),true);
  assert.deepEqual(f.sent,Array.from({length:2},()=>[0xffe4,'ControlRight']));
});
test('ordinary Unicode/composition, Alt/Ctrl/F2/Kana and unrelated releases pass untouched',()=>{
  const f=fixture();for(const extra of [{key:'한',code:'KeyA',keyCode:229,isComposing:true},{key:'Process',code:'',keyCode:229},{key:'Process',code:'Lang1',keyCode:229,isComposing:true},{key:'Alt',code:'AltRight',keyCode:18},{key:'Control',code:'ControlRight',keyCode:17},{key:'Control',code:'ControlLeft',keyCode:17},{key:'F2',code:'F2',keyCode:113},{key:'KanaMode',code:'Lang1',keyCode:21},{key:'a',code:'KeyA',keyCode:21}]){
    const e=f.event('keyup',extra);assert.equal(f.adapter.handle(e),false);assert.equal(e.prevented,false);
  }assert.equal(f.sent.length,0);
});
test('login fields, unfocused canvas, synthetic lifecycle events, non-Windows and viewOnly do not repair',()=>{
  for(const extra of [{target:{tagName:'INPUT'}},{isTrusted:false},{type:'keypress'}]){const f=fixture();assert.equal(f.adapter.handle(f.event('keyup',extra)),false);assert.equal(f.sent.length,0);}
  const f=fixture();f.canvas.ownerDocument.activeElement=null;assert.equal(f.adapter.handle(f.event('keyup')),false);
  const linux=fixture('Linux x86_64');assert.equal(linux.adapter.handle(linux.event('keyup')),false);
  const view=fixture();view.rfb.viewOnly=true;assert.equal(view.adapter.handle(view.event('keyup')),false);
  const paused=fixture();paused.setActive(false);assert.equal(paused.adapter.handle(paused.event('keyup')),false);
});
