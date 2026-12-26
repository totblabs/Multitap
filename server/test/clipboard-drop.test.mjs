import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { createServer } from 'node:http';
import { WebSocket } from 'ws';
import { Relay } from '../src/relay.mjs';
import { Store } from '../src/store.mjs';
import { newToken,tokenHash } from '../src/security.mjs';
import { clipboardDragProtocol, clipboardDropProtocol, maxKeptDrops, maxKeptGrabs } from '../src/clipboard.mjs';

// Files dropped on the picture (file-drop-v1, X-Multitap-Clipboard-Drop: 1 on top of the deferred manifest): clipboard.drop hands the Host
// the place; the Host asks for the list and the files as for a paste and says what became of it. Neither clipboard changes.
// And the other way round (file-drag-v1, X-Multitap-Clipboard-Drag: 1 on top of that): files the desktop drags go on at the PC.
const caps={service:true,interactiveSession:true,streaming:true,virtualDisplayReady:true,clipboard:true,clipboardSync:true};
const digest=bytes=>createHash('sha256').update(bytes).digest('hex');
const all={textToRemote:true,textToLocal:true,filesToRemote:true,filesToLocal:true};
async function socket(url,authorization,options={}){
  return new Promise((resolve,reject)=>{
    const ws=new WebSocket(url,{perMessageDeflate:false,...options,headers:{Authorization:authorization,...options.headers}}),queue=[],waiters=[];
    ws.on('message',(bytes,binary)=>{
      const value=binary?bytes:JSON.parse(bytes.toString());const index=waiters.findIndex(w=>w.test(value));
      if(index<0)queue.push(value);else{const w=waiters.splice(index,1)[0];clearTimeout(w.timer);w.resolve(value);}
      if(value.type==='clipboard.error'&&value.requestId===undefined)for(const w of waiters.splice(0)){clearTimeout(w.timer);w.reject(new Error('pair ended: '+value.reason));}
    });
    ws.on('error',()=>{});ws.once('error',reject);
    ws.json=value=>ws.send(JSON.stringify(value));ws.queue=queue;
    ws.take=(test=()=>true,ms=30000)=>{
      const index=queue.findIndex(test);if(index>=0)return Promise.resolve(queue.splice(index,1)[0]);
      return new Promise((resolve,reject)=>{const w={test,resolve,reject,timer:setTimeout(()=>reject(new Error('clipboard_message_timeout')),ms)};waiters.push(w);});
    };
    ws.closed=new Promise(resolve=>ws.once('close',(code,reason)=>resolve(reason.toString())));
    ws.once('open',()=>resolve(ws));
  });
}
const onPaste={'X-Multitap-Clipboard-Limits':'2','X-Multitap-Clipboard-Formats':'2','X-Multitap-Clipboard-Pull':'1','X-Multitap-Clipboard-Scale':'1','X-Multitap-Clipboard-OnPaste':'1','X-Multitap-Clipboard-PullQueue':'1'};
const deferred={...onPaste,'X-Multitap-Clipboard-Deferred':'1'};
const flags=side=>side==='drag'?{...deferred,'X-Multitap-Clipboard-Drop':'1','X-Multitap-Clipboard-Drag':'1'}:side==='drag-only'?{...deferred,'X-Multitap-Clipboard-Drag':'1'}:side==='drop'?{...deferred,'X-Multitap-Clipboard-Drop':'1'}:side==='deferred'?deferred:side==='drop-only'?{...onPaste,'X-Multitap-Clipboard-Drop':'1'}:undefined;
async function ready(t,{client='drop',host='drop',policy=all,relayOptions={}}={}){
  const store=new Store(':memory:'),tokens={},users={};
  for(const name of ['alice']){users[name]=store.addUser({name,passwordHash:'fixture-only'});tokens[name]=newToken();store.createSession(store.findUser(name),tokenHash(tokens[name]),Date.now(),3600000);}
  store.syncProxmox([812].map(vmid=>({vmid,node:'fixture',name:'Clipboard '+vmid,status:'running'})),'fixture');
  store.assign('alice','pve-812');store.updateAssignmentPolicy('alice','pve-812',{clipboardPolicy:policy},'fixture');
  const code=newToken(),uuid='12345678-1234-1234-1234-000000000812',hostToken=newToken();
  store.issueEnrollment('pve-812',uuid,tokenHash(code),'fixture');store.consumeEnrollment(tokenHash(code),uuid,{hostname:'Fixture host',version:'0.2.3',tokenHash:tokenHash(hostToken)});
  const relay=new Relay({store,publicOrigin:'https://clipboard-fixture.example',authorizationMs:10,heartbeatMs:1000,...relayOptions});
  const server=createServer();relay.attach(server);
  await new Promise(resolve=>server.listen(0,'127.0.0.1',resolve));
  const base='ws://127.0.0.1:'+server.address().port;relay.publicOrigin='https://127.0.0.1:'+server.address().port;
  t.after(async()=>{await new Promise(resolve=>server.close(resolve));store.close();});
  const url=path=>base+new URL(path).pathname;
  const main=await socket(base+'/api/v1/hosts/channel','Host '+hostToken);
  main.json({type:'host.capabilities',capabilities:caps});await main.take(v=>v.type==='host.capabilities.ack');
  const connection=relay.connect({id:users.alice},tokenHash(tokens.alice),'pve-812','stream');
  const media=await socket(url(connection.webSocketUrl),'Bearer '+tokens.alice);
  const start=await main.take(v=>v.type==='session.start');
  const c=await socket(url(connection.clipboardWebSocketUrl),'Bearer '+tokens.alice,{headers:flags(client)});
  const h=await socket(url(start.clipboardUrl),'Host '+hostToken,{headers:flags(host)});
  const clientReady=await c.take(v=>v.type==='clipboard.ready'),hostReady=await h.take(v=>v.type==='clipboard.ready');
  return{relay,store,client:c,host:h,clientReady,hostReady,media,connection,main};
}
async function reasonOf(ws,ms){return(await ws.take(v=>v.type==='clipboard.error',ms)).reason;}
const drop=(n,more={})=>({type:'clipboard.drop',requestId:'drop-'+n,x:0.25,y:0.75,...more});
const one=bytes=>[{path:'가나다.txt',kind:'file',size:bytes,attrs:0x20,mtime:1766600000123}];
// The Host asks for the list of drop n and for its one file, as for a paste.
async function read(p,n,pull,bytes){
  p.host.json({type:'clipboard.manifest',requestId:'pullh-'+pull,offerId:'drop-'+n});await p.client.take(v=>v.type==='clipboard.manifest'&&v.offerId==='drop-'+n);
  p.client.json({type:'clipboard.manifest.begin',requestId:'pullh-'+pull,offerId:'drop-'+n,entries:1,files:1,bytes:bytes.length,tops:1,skipped:0});
  p.client.json({type:'clipboard.entries',requestId:'pullh-'+pull,start:0,entries:one(bytes.length)});
  assert.deepEqual((await p.host.take(v=>v.type==='clipboard.entries')).entries,one(bytes.length));
  const id='pullh-'+(pull+1);p.host.json({type:'clipboard.pull',requestId:id,offerId:'drop-'+n,index:0,offset:0});await p.client.take(v=>v.type==='clipboard.pull'&&v.requestId===id);
  p.client.json({type:'clipboard.chunk',requestId:id,index:0,offset:0,data:bytes.toString('base64')});p.client.json({type:'clipboard.item.end',requestId:id,index:0,sha256:digest(bytes)});
  assert.equal((await p.host.take(v=>v.type==='clipboard.chunk'&&v.requestId===id)).data,bytes.toString('base64'));await p.host.take(v=>v.type==='clipboard.item.end'&&v.requestId===id);
}

test('dropping files is offered only to a pair whose peers both announced it on top of the deferred manifest',async t=>{
  const both=await ready(t);
  assert.equal(clipboardDropProtocol,'file-drop-v1');
  assert.equal(both.clientReady.clipboardDrop,clipboardDropProtocol);assert.equal(both.hostReady.clipboardDrop,clipboardDropProtocol);
  for(const [client,host] of [['drop','deferred'],['deferred','drop'],['drop-only','drop']])await t.test(client+'/'+host,async t=>{
    const p=await ready(t,{client,host});
    assert.equal(p.clientReady.clipboardDrop,undefined);assert.equal(p.hostReady.clipboardDrop,undefined);
    p.client.json(drop(1));assert.equal(await reasonOf(p.client),'clipboard_invalid_message');
  });
});

test('a drop crosses with its place, its list and files are pulled like a paste, and the answer comes back',async t=>{
  const p=await ready(t);
  p.client.json(drop(1,{track:'1'}));
  assert.deepEqual(await p.host.take(v=>v.type==='clipboard.drop'),drop(1,{track:'1'}));
  await read(p,1,1,Buffer.from('안녕'));
  p.host.json({type:'clipboard.drop.result',requestId:'drop-1',result:'taken'});
  assert.deepEqual(await p.client.take(v=>v.type==='clipboard.drop.result'),{type:'clipboard.drop.result',requestId:'drop-1',result:'taken'});
  // What a program took it may read again (it copies in the background).
  p.host.json({type:'clipboard.pull',requestId:'pullh-3',offerId:'drop-1',index:0,offset:0});assert.equal((await p.client.take(v=>v.requestId==='pullh-3')).type,'clipboard.pull');
});

test('a drop nothing took ends its offer; a failed one carries its reason',async t=>{
  const p=await ready(t);
  p.client.json(drop(1));await p.host.take(v=>v.type==='clipboard.drop');
  p.host.json({type:'clipboard.drop.result',requestId:'drop-1',result:'refused'});
  assert.equal((await p.client.take(v=>v.type==='clipboard.drop.result')).result,'refused');
  p.host.json({type:'clipboard.manifest',requestId:'pullh-1',offerId:'drop-1'});
  assert.deepEqual(await p.host.take(v=>v.requestId==='pullh-1'),{type:'clipboard.error',requestId:'pullh-1',reason:'clipboard_offer_expired'});
  p.client.json(drop(2));await p.host.take(v=>v.type==='clipboard.drop');
  p.host.json({type:'clipboard.drop.result',requestId:'drop-2',result:'failed',reason:'no_interactive_session'});
  assert.deepEqual(await p.client.take(v=>v.requestId==='drop-2'),{type:'clipboard.drop.result',requestId:'drop-2',result:'failed',reason:'no_interactive_session'});
  // An answer about a drop that is already over reaches nobody.
  p.host.json({type:'clipboard.drop.result',requestId:'drop-2',result:'taken'});
  p.client.json(drop(3));await p.host.take(v=>v.type==='clipboard.drop');p.host.json({type:'clipboard.drop.result',requestId:'drop-3',result:'taken'});
  assert.equal((await p.client.take(v=>v.type==='clipboard.drop.result')).requestId,'drop-3');
});

test('drops and copies do not push each other out, and a drop goes on beside a copy',async t=>{
  const p=await ready(t),prefix='0123456789abcdef0123456789abcdef-',id=n=>prefix+n.toString(16).padStart(16,'0');
  const copy=async n=>{p.client.json({type:'clipboard.offer',requestId:id(n),format:'tree',deferred:true});await p.host.take(v=>v.type==='clipboard.offer');p.host.json({type:'clipboard.applied',requestId:id(n)});await p.client.take(v=>v.type==='clipboard.complete');};
  await copy(1);
  for(let n=1;n<=maxKeptDrops;n++){p.client.json(drop(n));await p.host.take(v=>v.requestId==='drop-'+n);}
  await copy(2);
  const asked=async(offerId,pull)=>{p.host.json({type:'clipboard.manifest',requestId:'pullh-'+pull,offerId});const v=await Promise.race([p.client.take(v=>v.requestId==='pullh-'+pull),p.host.take(v=>v.requestId==='pullh-'+pull)]);
    if(v.type==='clipboard.manifest')p.host.json({type:'clipboard.cancel',requestId:'pullh-'+pull});return v.type==='clipboard.manifest';};
  assert.equal(await asked(id(1),1),true);assert.equal(await asked(id(2),2),true);
  // One more drop takes the place of the oldest one nothing is reading.
  p.host.json({type:'clipboard.manifest',requestId:'pullh-3',offerId:'drop-1'});await p.client.take(v=>v.requestId==='pullh-3');
  p.client.json(drop(9));await p.host.take(v=>v.requestId==='drop-9');
  p.host.json({type:'clipboard.cancel',requestId:'pullh-3'});await p.client.take(v=>v.type==='clipboard.cancel');
  assert.equal(await asked('drop-1',4),true);assert.equal(await asked('drop-2',5),false);assert.equal(await asked('drop-9',6),true);
  // While a copy still waits for the Host's answer, a drop crosses at once.
  p.client.json({type:'clipboard.offer',requestId:id(3),format:'tree',deferred:true});await p.host.take(v=>v.type==='clipboard.offer');
  p.client.json(drop(10));await p.host.take(v=>v.requestId==='drop-10');p.host.json({type:'clipboard.drop.result',requestId:'drop-10',result:'taken'});await p.client.take(v=>v.requestId==='drop-10');
  p.host.json({type:'clipboard.applied',requestId:id(3)});await p.client.take(v=>v.type==='clipboard.complete');
});

test('many drops: one the desktop took and reads no more gives way first, not one that waits or was read just now',async t=>{
  const p=await ready(t);
  const asked=async(offerId,pull)=>{p.host.json({type:'clipboard.manifest',requestId:'pullh-'+pull,offerId});const v=await Promise.race([p.client.take(v=>v.requestId==='pullh-'+pull),p.host.take(v=>v.requestId==='pullh-'+pull)]);
    if(v.type==='clipboard.manifest'){p.host.json({type:'clipboard.cancel',requestId:'pullh-'+pull});await p.client.take(v=>v.type==='clipboard.cancel'&&v.requestId==='pullh-'+pull);}return v.type==='clipboard.manifest';};
  for(let n=1;n<=maxKeptDrops;n++){p.client.json(drop(n));await p.host.take(v=>v.requestId==='drop-'+n);}
  // 1 has no answer yet. 2, 3 and 4 were taken; 2 was read again after them.
  for(const n of [2,3,4]){p.host.json({type:'clipboard.drop.result',requestId:'drop-'+n,result:'taken'});await p.client.take(v=>v.type==='clipboard.drop.result');}
  await new Promise(resolve=>setTimeout(resolve,20));assert.equal(await asked('drop-2',1),true);
  p.client.json(drop(9));await p.host.take(v=>v.requestId==='drop-9');p.client.json(drop(10));await p.host.take(v=>v.requestId==='drop-10');
  const left=[];for(let n=1;n<=10;n++)if(await asked('drop-'+n,n+1))left.push(n);
  assert.deepEqual(left,[1,2,5,6,7,8,9,10]);
});

test('the client takes a drop back; what the Host was reading of it ends',async t=>{
  const p=await ready(t);
  p.client.json(drop(1));await p.host.take(v=>v.type==='clipboard.drop');
  p.host.json({type:'clipboard.manifest',requestId:'pullh-1',offerId:'drop-1'});await p.client.take(v=>v.type==='clipboard.manifest');
  p.client.json({type:'clipboard.offer.withdraw',requestId:'drop-1'});
  assert.deepEqual(await p.host.take(v=>v.requestId==='pullh-1'),{type:'clipboard.error',requestId:'pullh-1',reason:'clipboard_offer_expired'});
  assert.deepEqual(await p.host.take(v=>v.type==='clipboard.offer.withdraw'),{type:'clipboard.offer.withdraw',requestId:'drop-1'});
});

test('files the administrator does not let into the desktop are not dropped there',async t=>{
  const p=await ready(t,{policy:{...all,filesToRemote:false}});
  p.client.json(drop(1));assert.equal(await reasonOf(p.client),'clipboard_policy_denied');
});

test('a malformed drop or answer ends the pair',async t=>{
  for(const [side,value] of [['client',{...drop(1),x:1.01}],['client',{...drop(1),y:-0.1}],['client',{...drop(1),x:'0.5'}],['client',{...drop(1),x:null}],['client',{...drop(1),track:1}],['client',{...drop(1),track:'../1'}],['client',{...drop(1),files:['C:\\x']}],['client',{...drop(1),requestId:'drop-0'}],['client',{type:'clipboard.drop',requestId:'drop-1',x:0.5}],['host',drop(1)],
    ['client',{type:'clipboard.drop.result',requestId:'drop-1',result:'taken'}],['host',{type:'clipboard.drop.result',requestId:'drop-1',result:'maybe'}],['host',{type:'clipboard.drop.result',requestId:'drop-1',result:'taken',reason:'clipboard_busy'}],['host',{type:'clipboard.drop.result',requestId:'drop-1',result:'failed'}],['host',{type:'clipboard.drop.result',requestId:'drop-1',result:'failed',reason:'C:\\secret'}]])
    await t.test(side+' '+JSON.stringify(value),async t=>{
      const p=await ready(t);if(side==='host'&&value.type==='clipboard.drop.result'){p.client.json(drop(1));await p.host.take(v=>v.type==='clipboard.drop');}
      p[side].json(value);assert.equal(await reasonOf(p[side]),'clipboard_invalid_message');
    });
  await t.test('a number that does not rise',async t=>{const p=await ready(t);p.client.json(drop(2));await p.host.take(v=>v.type==='clipboard.drop');p.client.json(drop(2));assert.equal(await reasonOf(p.client),'clipboard_invalid_message');});
});

const grab=n=>({type:'clipboard.grab',requestId:'grab-'+n}),grabbed=(n,result,more={})=>({type:'clipboard.grab.result',requestId:'grab-'+n,result,...more}),grabEnd=(n,result)=>({type:'clipboard.grab.end',requestId:'grab-'+n,result});
const drag=(t,more={})=>ready(t,{client:'drag',host:'drag',...more});
// The desktop drags one file, and the client hears of it.
async function dragged(p,n,count=1){p.client.json(grab(n));assert.deepEqual(await p.host.take(v=>v.type==='clipboard.grab'),grab(n));p.host.json(grabbed(n,'files',{count}));assert.deepEqual(await p.client.take(v=>v.type==='clipboard.grab.result'),grabbed(n,'files',{count}));}
// Whether the list of the grabbed set may still be asked for; the question is taken back.
async function readable(p,n,pull){
  p.client.json({type:'clipboard.manifest',requestId:'pullc-'+pull,offerId:'grab-'+n});const v=await Promise.race([p.host.take(v=>v.requestId==='pullc-'+pull),p.client.take(v=>v.requestId==='pullc-'+pull)]);
  if(v.type==='clipboard.manifest'){p.client.json({type:'clipboard.cancel',requestId:'pullc-'+pull});await p.host.take(v=>v.type==='clipboard.cancel');}else assert.equal(v.reason,'clipboard_offer_expired');
  return v.type==='clipboard.manifest';
}

test('dragging out is offered only to a pair whose peers both announced it on top of dropping',async t=>{
  const both=await drag(t);
  assert.equal(clipboardDragProtocol,'file-drag-v1');
  for(const value of [both.clientReady,both.hostReady]){assert.equal(value.clipboardDrag,clipboardDragProtocol);assert.equal(value.clipboardDrop,clipboardDropProtocol);}
  for(const [client,host] of [['drag','drop'],['drop','drag'],['drag-only','drag']])await t.test(client+'/'+host,async t=>{
    const p=await ready(t,{client,host});
    assert.equal(p.clientReady.clipboardDrag,undefined);assert.equal(p.hostReady.clipboardDrag,undefined);
    p.client.json(grab(1));assert.equal(await reasonOf(p.client),'clipboard_invalid_message');
  });
});

test('files dragged out are read by the PC like a paste and stay readable once dropped',async t=>{
  const p=await drag(t),bytes=Buffer.from('안녕');
  await dragged(p,1);
  p.client.json(grabEnd(1,'dropped'));assert.deepEqual(await p.host.take(v=>v.type==='clipboard.grab.end'),grabEnd(1,'dropped'));
  p.client.json({type:'clipboard.manifest',requestId:'pullc-1',offerId:'grab-1'});await p.host.take(v=>v.type==='clipboard.manifest'&&v.offerId==='grab-1');
  p.host.json({type:'clipboard.manifest.begin',requestId:'pullc-1',offerId:'grab-1',entries:1,files:1,bytes:bytes.length,tops:1,skipped:0});p.host.json({type:'clipboard.entries',requestId:'pullc-1',start:0,entries:one(bytes.length)});
  assert.deepEqual((await p.client.take(v=>v.type==='clipboard.entries')).entries,one(bytes.length));
  p.client.json({type:'clipboard.pull',requestId:'pullc-2',offerId:'grab-1',index:0,offset:0});await p.host.take(v=>v.type==='clipboard.pull');
  p.host.json({type:'clipboard.chunk',requestId:'pullc-2',index:0,offset:0,data:bytes.toString('base64')});p.host.json({type:'clipboard.item.end',requestId:'pullc-2',index:0,sha256:digest(bytes)});
  assert.equal((await p.client.take(v=>v.type==='clipboard.chunk')).data,bytes.toString('base64'));await p.client.take(v=>v.type==='clipboard.item.end');
});

test('files that came back or were let go of are nobody\'s any more, also while they are being read',async t=>{
  const p=await drag(t);
  await dragged(p,1);p.client.json(grabEnd(1,'back'));await p.host.take(v=>v.type==='clipboard.grab.end');assert.equal(await readable(p,1,1),false);
  await dragged(p,2);p.client.json({type:'clipboard.manifest',requestId:'pullc-2',offerId:'grab-2'});await p.host.take(v=>v.type==='clipboard.manifest');
  p.client.json(grabEnd(2,'cancelled'));assert.deepEqual(await p.client.take(v=>v.requestId==='pullc-2'),{type:'clipboard.error',requestId:'pullc-2',reason:'clipboard_offer_expired'});await p.host.take(v=>v.type==='clipboard.grab.end');
  await dragged(p,3);assert.equal(await readable(p,3,3),true);
});

test('the desktop hears that nobody reads a dragged set any more that ended on the PC, and only the reader of one it withdrew itself',async t=>{
  const p=await drag(t);await dragged(p,1);
  p.client.json({type:'clipboard.manifest',requestId:'pullc-1',offerId:'grab-1'});await p.host.take(v=>v.type==='clipboard.manifest');
  p.host.json({type:'clipboard.manifest.begin',requestId:'pullc-1',offerId:'grab-1',entries:2,files:2,bytes:200000,tops:2,skipped:0});p.host.json({type:'clipboard.entries',requestId:'pullc-1',start:0,entries:[...one(100000),{...one(100000)[0],path:'b.txt'}]});await p.client.take(v=>v.type==='clipboard.entries');
  for(const n of [2,3]){p.client.json({type:'clipboard.pull',requestId:'pullc-'+n,offerId:'grab-1',index:n-2,offset:0});await p.host.take(v=>v.type==='clipboard.pull');}
  const data=Buffer.alloc(30000).toString('base64');p.host.json({type:'clipboard.chunk',requestId:'pullc-2',index:0,offset:0,data});await p.client.take(v=>v.type==='clipboard.chunk');
  p.client.json(grabEnd(1,'back'));
  const heard=[];for(let i=0;i<3;i++)heard.push(await p.host.take(v=>v.type==='clipboard.cancel'||v.type==='clipboard.grab.end'));
  assert.deepEqual(heard,[{type:'clipboard.cancel',requestId:'pullc-2'},{type:'clipboard.cancel',requestId:'pullc-3'},grabEnd(1,'back')]);
  for(const n of [2,3])assert.deepEqual(await p.client.take(v=>v.requestId==='pullc-'+n),{type:'clipboard.error',requestId:'pullc-'+n,reason:'clipboard_offer_expired'});
  // What was on its way when it heard changes nothing.
  p.host.json({type:'clipboard.chunk',requestId:'pullc-2',index:0,offset:30000,data});
  await dragged(p,2);assert.equal(await readable(p,2,4),true);
});

test('nothing dragged, and an answer that comes too late',async t=>{
  const p=await drag(t);
  p.client.json(grab(1));await p.host.take(v=>v.type==='clipboard.grab');p.host.json(grabbed(1,'none'));assert.deepEqual(await p.client.take(v=>v.type==='clipboard.grab.result'),grabbed(1,'none'));
  p.client.json(grab(2));await p.host.take(v=>v.type==='clipboard.grab');p.host.json(grabbed(2,'failed',{reason:'clipboard_busy'}));assert.deepEqual(await p.client.take(v=>v.type==='clipboard.grab.result'),grabbed(2,'failed',{reason:'clipboard_busy'}));
  // The button was let go of before the desktop answered; then a newer question.
  p.client.json(grab(3));await p.host.take(v=>v.type==='clipboard.grab');p.client.json(grabEnd(3,'cancelled'));await p.host.take(v=>v.type==='clipboard.grab.end');p.host.json(grabbed(3,'files',{count:1}));
  p.client.json(grab(4));await p.host.take(v=>v.type==='clipboard.grab');p.client.json(grab(5));await p.host.take(v=>v.requestId==='grab-5');p.host.json(grabbed(4,'files',{count:1}));p.host.json(grabbed(5,'files',{count:2}));
  assert.deepEqual(await p.client.take(v=>v.type==='clipboard.grab.result'),grabbed(5,'files',{count:2}));
  assert.equal(await readable(p,3,1),false);assert.equal(await readable(p,4,2),false);assert.equal(await readable(p,5,3),true);
});

test('dragged sets and copies do not push each other out',async t=>{
  const p=await drag(t),prefix='0123456789abcdef0123456789abcdef-',id=n=>prefix+n.toString(16).padStart(16,'0');
  const copy=async n=>{p.client.json({type:'clipboard.read',requestId:id(n)});await p.host.take(v=>v.type==='clipboard.read');p.host.json({type:'clipboard.offer',requestId:id(n),format:'tree',deferred:true});await p.client.take(v=>v.type==='clipboard.offer');p.client.json({type:'clipboard.applied',requestId:id(n)});await p.host.take(v=>v.type==='clipboard.complete');};
  await copy(1);for(let n=1;n<=maxKeptGrabs+1;n++){await dragged(p,n);p.client.json(grabEnd(n,'dropped'));await p.host.take(v=>v.type==='clipboard.grab.end');}await copy(2);
  const left=[];for(let n=1;n<=maxKeptGrabs+1;n++)if(await readable(p,n,n))left.push(n);assert.deepEqual(left,[2,3,4,5]);
  for(const [n,pull] of [[1,20],[2,21]]){p.client.json({type:'clipboard.manifest',requestId:'pullc-'+pull,offerId:id(n)});assert.equal((await p.host.take(v=>v.requestId==='pullc-'+pull)).type,'clipboard.manifest');p.client.json({type:'clipboard.cancel',requestId:'pullc-'+pull});await p.host.take(v=>v.type==='clipboard.cancel');}
});

test('files the administrator does not let out of the desktop are not dragged out',async t=>{
  const p=await drag(t,{policy:{...all,filesToLocal:false}});
  p.client.json(grab(1));assert.equal(await reasonOf(p.client),'clipboard_policy_denied');
});

test('a malformed question, answer or end ends the pair',async t=>{
  for(const [side,value] of [['client',{...grab(1),x:0.5}],['client',grab(0)],['host',grab(1)],['client',grabbed(1,'none')],['client',grabEnd(1,'taken')],['host',grabEnd(1,'dropped')],
    ['host',grabbed(1,'files')],['host',grabbed(1,'files',{count:0})],['host',grabbed(1,'files',{count:1.5})],['host',grabbed(1,'none',{count:1})],['host',grabbed(1,'failed')],['host',grabbed(1,'failed',{reason:'because'})],['host',grabbed(1,'maybe')]])
    await t.test(side+' '+JSON.stringify(value),async t=>{
      const p=await drag(t);if(side==='host'&&value.type==='clipboard.grab.result'){p.client.json(grab(1));await p.host.take(v=>v.type==='clipboard.grab');}
      p[side].json(value);assert.equal(await reasonOf(p[side]),'clipboard_invalid_message');
    });
  await t.test('a number that does not rise',async t=>{const p=await drag(t);p.client.json(grab(2));await p.host.take(v=>v.type==='clipboard.grab');p.client.json(grab(2));assert.equal(await reasonOf(p.client),'clipboard_invalid_message');});
});
