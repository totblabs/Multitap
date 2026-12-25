import {test} from 'node:test';
import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
import {parseHTML} from 'linkedom';

// update-check-answer-v1: a pressed 업데이트 확인 is answered in words. With nothing new the page looks the same
// after the check as before it, so the one who pressed could not tell that anything had happened.
// The unchanged console page and its DOM, with import resolution and read-only test exports appended in memory
// (as admin-session-ownership.test.mjs). No real fetch, server or browser.
const appUrl = new URL('../admin/app.js', import.meta.url);
const response = (body,status=200) => ({ok:status<400,status,json:async()=>body});
const administrator = id => ({id,username:id,role:'admin',mustChangeCredentials:false});
const inventory = owner => ({owner,users:[],desktops:[],assignments:[],audit:[],proxmox:{configured:false},onboarding:{complete:true,proxmoxRequired:false}});
const info = update => ({service:'multitap-broker',version:'1.2.103',deployment:{kind:'docker',configured:true},update:{feedConfigured:true,applySupported:false,channel:'docker-release-feed',currentVersion:'1.2.103',...update},checkedAt:new Date().toISOString()});
const latest = version => ({version,releasedAt:'2026-12-25T00:00:00.000Z',changelog:'notes'});
let serial=0;
async function app(t){
 const window=parseHTML(await readFile(new URL('../admin/index.html',import.meta.url),'utf8'));
 const previous=Object.fromEntries(['document','Node','fetch','FormData','location','sessionStorage','matchMedia','addEventListener'].map(k=>[k,globalThis[k]]));
 globalThis.document=window.document;globalThis.Node=window.Node;globalThis.location=new URL('https://admin.fixture.invalid/admin/');
 globalThis.sessionStorage={getItem:()=>null,setItem(){}};globalThis.matchMedia=()=>({matches:false,addEventListener(){}});globalThis.addEventListener=()=>{};
 const formProto=Object.getPrototypeOf(document.querySelector('form'));
 formProto.reset=function(){for(const n of this.querySelectorAll('input,textarea'))n.value='';};
 Object.defineProperty(formProto,'elements',{configurable:true,get(){return Object.fromEntries([...this.querySelectorAll('[name]')].map(n=>[n.name,n]));}});
 globalThis.FormData=class{constructor(form){this.rows=[...form.querySelectorAll('[name]')].map(n=>[n.name,n.value]);}*[Symbol.iterator](){yield* this.rows;}};
 const dialog=document.querySelector('#modal');dialog.showModal=()=>{dialog.open=true;};dialog.close=()=>{dialog.open=false;};
 const user=administrator('admin-a'),requests=[];let current=info({state:'current',latest:latest('1.2.103')}),checkStatus=202;
 globalThis.fetch=async(url,options={})=>{
  const path=url.replace('/api/v1/admin','');requests.push({path,method:options.method??'GET'});
  if(url==='/healthz')return response({service:'multitap-broker',version:'1.2.103'});
  if(url==='/api/v1/downloads')return response({releases:[]});
  if(path==='/session')return response({user,csrfToken:'fixture-csrf'});
  if(path==='/inventory')return response(inventory(user.id));
  if(path==='/server-info')return response(typeof current==='function'?await current():current);
  if(path==='/server-update/check')return response(checkStatus===202?{accepted:true}:{error:'server_update_unavailable'},checkStatus);
  if(path==='/proxmox/status'||path==='/proxmox/sync')return response({proxmox:{configured:false}});
  return response({sessions:[],hosts:[],events:[],requests:[],pendingCount:0});
 };
 const source=(await readFile(appUrl,'utf8')).replace(/from '(\.[^']+)'/g,(_,path)=>`from '${new URL(path,appUrl).href}'`);
 const instrumented=source+`\nexport const qa={state,showLogin,enter,checkServerUpdate,loadServerInfo,notice,t};\n//# sourceURL=admin-update-check-fixture-${++serial}.js`;
 const {qa}=await import('data:text/javascript;base64,'+Buffer.from(instrumented).toString('base64'));
 t.after(()=>{qa.showLogin();for(const [key,value]of Object.entries(previous))globalThis[key]=value;});
 const settle=async()=>{for(let n=0;n<8;n++)await new Promise(r=>setImmediate(r));};await settle();
 const said=()=>{const node=document.querySelector('#notice');return node.hidden?null:{text:node.querySelector('.notice-text')?.textContent??'',error:node.className==='is-error'};};
 const login=async who=>{await qa.enter({user:who,csrfToken:'fixture-csrf'});await settle();qa.notice('');};
 await login(user);
 return {qa,user,requests,settle,said,login,setInfo:value=>{current=value;},setCheckStatus:value=>{checkStatus=value;},checks:()=>requests.filter(r=>r.path==='/server-update/check').length};
}

test('a check that finds nothing new says so', async t => {
 const h=await app(t);
 assert.equal(h.said(),null,'nothing is said before a press');
 await h.qa.checkServerUpdate();await h.settle();
 assert.equal(h.checks(),1);
 assert.deepEqual(h.said(),{text:h.qa.t('app.checkedCurrent'),error:false});
 assert.equal(h.qa.state.serverUpdatePending,false);
});

test('a check that finds a new version names it', async t => {
 const h=await app(t);h.setInfo(info({state:'available',latest:latest('1.2.104'),releaseId:'a'.repeat(64)}));
 await h.qa.checkServerUpdate();await h.settle();
 assert.deepEqual(h.said(),{text:h.qa.t('app.checkedNew',{version:'1.2.104'}),error:false});
 assert.match(h.said().text,/1\.2\.104/);
});

test('a check that could not be made says that, as an error', async t => {
 const h=await app(t);h.setInfo(info({state:'failed',errorCode:'update_feed_unreachable'}));
 await h.qa.checkServerUpdate();await h.settle();
 assert.deepEqual(h.said(),{text:h.qa.t('system.39'),error:true});
});

test('a failed installation that is still shown is not called a failed check', async t => {
 const h=await app(t);h.setInfo(info({state:'failed',errorCode:'update_health_check_failed',operationId:'11111111-2222-3333-4444-555555555555',latest:latest('1.2.104'),releaseId:'a'.repeat(64)}));
 await h.qa.checkServerUpdate();await h.settle();
 assert.equal(h.said(),null);
});

test('the answer waits for a check that is still under way and is said once', async t => {
 const h=await app(t);let reads=0;
 h.setInfo(()=>++reads<2?info({state:'checking'}):info({state:'current',latest:latest('1.2.103')}));
 t.mock.timers.enable({apis:['setTimeout']});
 await h.qa.checkServerUpdate();await h.settle();
 assert.equal(h.said(),null,'not while the server still checks');
 assert.equal(h.qa.state.serverUpdatePending,true);
 t.mock.timers.tick(1500);await h.settle();
 assert.deepEqual(h.said(),{text:h.qa.t('app.checkedCurrent'),error:false});
 h.qa.notice('');await h.qa.loadServerInfo();await h.settle();
 assert.equal(h.said(),null,'a later read of the page says nothing');
 t.mock.timers.reset();
});

test('a read that was under way when the check was asked for is not its answer', async t => {
 const h=await app(t);let answerOld,reads=0;
 h.setInfo(()=>++reads<2?new Promise(done=>{answerOld=done;}):info({state:'available',latest:latest('1.2.104'),releaseId:'a'.repeat(64)}));
 const old=h.qa.loadServerInfo();await h.settle();
 assert.equal(reads,1);assert.equal(h.qa.state.serverInfoLoading,true);
 await h.qa.checkServerUpdate();await h.settle();
 assert.equal(reads,2,'the page is read again after the check was accepted');
 const found={text:h.qa.t('app.checkedNew',{version:'1.2.104'}),error:false};
 assert.deepEqual(h.said(),found);
 answerOld(info({state:'current',latest:latest('1.2.103')}));await old;await h.settle();
 assert.deepEqual(h.said(),found,'the older read says nothing');
 assert.equal(h.qa.state.serverInfo.update.state,'available');assert.equal(h.qa.state.serverInfoLoading,false);
});

test('reading the page without a press says nothing', async t => {
 const h=await app(t);
 await h.qa.loadServerInfo();await h.settle();
 assert.equal(h.said(),null);
});

test('a refused check says the refusal and leaves no answer waiting', async t => {
 const h=await app(t);h.setCheckStatus(503);
 await h.qa.checkServerUpdate();await h.settle();
 assert.equal(h.said()?.error,true);
 h.qa.notice('');await h.qa.loadServerInfo();await h.settle();
 assert.equal(h.said(),null);
});

test('an answer that was still waiting is not said to the next one who signs in', async t => {
 const h=await app(t);
 h.setInfo(info({state:'checking'}));
 t.mock.timers.enable({apis:['setTimeout']});
 await h.qa.checkServerUpdate();await h.settle();
 assert.equal(h.qa.state.serverUpdatePending,true);
 h.qa.showLogin();h.setInfo(info({state:'current',latest:latest('1.2.103')}));
 await h.login(administrator('admin-b'));
 await h.qa.loadServerInfo();await h.settle();
 assert.equal(h.said(),null);
 t.mock.timers.reset();
});
