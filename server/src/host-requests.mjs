import { randomUUID } from 'node:crypto';
import { HttpError, fields } from './errors.mjs';
import { newToken, tokenHash, text } from './security.mjs';
import { hostRequestCode } from './verification-codes.mjs';
import { pcRegistration, approveLocalPc } from './local-pc.mjs';
import { VmLookup } from './host-vm-lookup.mjs';
import { anyConnection, connectionOf, connectionStands, openConnection, usedConnections } from './proxmox-connections.mjs';
import { addVmDesktop, assertDesktopIdle, dropDesktop, joinDesktop, leftPlace, moveVmDesktop, nowThisMachine, onlyConnection, pcDesktop, previousDesktop, trustedVm, vmDesktops, vmPlan } from './desktop-kind.mjs';

const uuid=/^[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}$/i;
const key=value=>typeof value==='string'&&/^[A-Za-z0-9_-]{43}$/.test(value);
const validUuid=value=>typeof value==='string'&&uuid.test(value)&&!/^0{8}(?:-0{4}){3}-0{12}$/.test(value)&&!/^f{8}(?:-f{4}){3}-f{12}$/i.test(value);
class Limit {
  constructor(count){this.count=count;this.entries=new Map();}
  take(id,now){let row=this.entries.get(id);if(!row||row.until<=now){if(this.entries.size>=10000)this.entries.delete(this.entries.keys().next().value);row={count:0,until:now+60000};this.entries.set(id,row);}return ++row.count<=this.count;}
}

// A request's SMBIOS UUID/hostname are unverified claims until an administrator
// explicitly approves it after a fresh Proxmox identity check. Never auto-enroll.
// Anyone who can read a VM's SMBIOS UUID can file a request claiming it, so
// the console shows each request's verification code (host-request-code-v1)
// to compare with the Host's own settings window, and a VM claimed by more
// than one live request cannot be approved until the extra ones are rejected.
// A request from a VM that never had a Host is placed by looking its UUID up
// in Proxmox (host-vm-lookup.mjs); that only fills in node and VM ID for the
// administrator, it proves nothing about who sent the request.
const maxClaimsPerMachine=4;
// Live pending requests one address may hold by default (as many as it may
// file in a minute): a single address cannot fill the server-wide pending limit.
const defaultPendingPerAddress=20;
// A waiting Host asks every 3 s. Quiet for longer than this, its machine may be off.
const quietMs=10000;
const desktopIdShape=/^(?:pve-[0-9]{1,12}|pc-[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12})$/;
export class HostRequests {
  constructor({store,vault,proxmox,changed=()=>{},now=Date.now,ttlMs=600000,maxPending=100,maxRows=1000,createLimit=20,statusLimit=60,statusAddressLimit=600,pendingPerAddress=defaultPendingPerAddress,code=hostRequestCode,lookup,lookupOptions={},lookupWaitMs=2500,hostOnline=()=>false,assertIdle=id=>assertDesktopIdle({store},id,now())}) {
    // hostOnline(desktopId): its registered Host is connected now. assertIdle(desktopId): refuses while it is in use.
    Object.assign(this,{store,vault,proxmox,changed,now,ttlMs,code,hostOnline,assertIdle,lookupWaitMs,pendingPerAddress,maxPending:Math.min(100,maxPending),maxRows:Math.min(1000,maxRows)});
    this.lookup=lookup??new VmLookup({store,vault,proxmox,now,...lookupOptions});
    this.creates=new Limit(createLimit);this.polls=new Limit(statusLimit);this.addressPolls=new Limit(statusAddressLimit);
    // Requests whose Host declared (X-Multitap-Host-Request-Code) that it shows
    // the code. Self-reported and kept in memory: Hosts poll every 3 s, so a
    // restart relearns it at once. A Host that does not show the code never sends it.
    // id -> { since, at }: heard last at `at`, without a pause since `since`.
    this.codeHosts=new Map();
    // The requests each address filed (in memory; a restart forgets them).
    this.byAddress=new Map();
  }
  showsCode(id,shows){if(!shows)return;const at=this.now(),since=this.alive(id)?.since??at;this.codeHosts.delete(id);this.codeHosts.set(id,{since,at});if(this.codeHosts.size>2*this.maxRows)this.codeHosts.delete(this.codeHosts.keys().next().value);}
  // While the Host that asks is being heard, its machine is on.
  alive(id){const heard=this.codeHosts.get(id);return heard&&this.now()-heard.at<=quietMs?heard:null;}
  // Other live pending requests that claim the same machine (and so the same VM).
  rivalRows(row,now=this.now()){return this.store.db.prepare("SELECT id,key_hash FROM host_requests WHERE machine_uuid=? AND status='pending' AND expires_at>? AND id<>? ORDER BY created_at,id").all(row.machine_uuid,now,row.id);}
  rivals(row,now=this.now()){return this.rivalRows(row,now).map(value=>value.id);}
  // With rival claims the administrator must state that this request's code
  // matches the Host's own window. That is impossible to check for a Host that
  // shows no code, and meaningless when a rival carries the same code.
  assertSingleClaim(row,acknowledged,now=this.now()){
    const rivals=this.rivalRows(row,now);if(!rivals.length)return;
    if(!this.codeHosts.has(row.id))throw new HttpError(409,'host_request_duplicate_unverifiable');
    const code=this.code(row.key_hash);if(rivals.some(value=>this.code(value.key_hash)===code))throw new HttpError(409,'host_request_code_collision');
    if(acknowledged!==true)throw new HttpError(409,'host_request_duplicate');
  }
  commissioned(){if(!this.vault)throw new HttpError(503,'admin_unavailable');if(this.store.setting('proxmox_initialized')!=='1'||!anyConnection(this.store))throw new HttpError(428,'proxmox_setup_required');}
  prune(){const now=this.now();this.store.db.prepare("UPDATE host_requests SET status='expired',credentials_sealed=NULL WHERE expires_at<=? AND status IN ('pending','approved')").run(now);this.store.db.prepare('DELETE FROM host_requests WHERE expires_at<=?').run(now-86400000);}
  public(row){return {requestId:row.id,status:row.status,expiresAt:new Date(row.expires_at).toISOString(),retryAfterSeconds:3};}
  create(input,address='unknown',showsCode=false){
    this.commissioned();if(!this.creates.take(address,this.now()))throw new HttpError(429,'too_many_host_requests');
    fields(input,['requestKey','hostname','machineUuid','version']);
    if(!key(input.requestKey)||!validUuid(input.machineUuid))throw new HttpError(400,'invalid_host_request');
    let hostname,version;try{hostname=text(input.hostname,128);version=text(input.version,32);}catch{throw new HttpError(400,'invalid_host_metadata');}
    if(!/^\d+\.\d+\.\d+$/.test(version))throw new HttpError(400,'invalid_host_metadata');
    const hash=tokenHash(input.requestKey),machineUuid=input.machineUuid.toLowerCase();this.prune();
    const existing=this.store.db.prepare('SELECT * FROM host_requests WHERE key_hash=?').get(hash);
    if(existing){if(existing.machine_uuid!==machineUuid||existing.hostname!==hostname||existing.version!==version)throw new HttpError(409,'host_request_conflict');this.showsCode(existing.id,showsCode);return this.public(existing);}
    // A second claim on the same machine is accepted and flagged instead of
    // refused: refusing let whoever asked first (possibly not the real Host)
    // hold the only request the administrator could see.
    if(this.store.db.prepare("SELECT count(*) AS n FROM host_requests WHERE machine_uuid=? AND status='pending' AND expires_at>?").get(machineUuid,this.now()).n>=maxClaimsPerMachine)throw new HttpError(409,'host_request_pending');
    // Finished requests (expired, rejected) are kept a day only so that their
    // Host can read the outcome. Past the row limit the oldest of them go first,
    // instead of every new request being refused until that day is over.
    const total=this.store.db.prepare('SELECT count(*) AS n FROM host_requests').get().n;
    if(total>=this.maxRows)this.store.db.prepare("DELETE FROM host_requests WHERE id IN (SELECT id FROM host_requests WHERE status IN ('expired','rejected') ORDER BY created_at,id LIMIT ?)").run(total-this.maxRows+1);
    const filed=[...(this.byAddress.get(address)??[])];
    const live=filed.length?this.store.db.prepare(`SELECT id FROM host_requests WHERE status='pending' AND expires_at>? AND id IN (${filed.map(()=>'?').join(',')})`).all(this.now(),...filed).map(row=>row.id):[];
    if(live.length)this.byAddress.set(address,new Set(live));else this.byAddress.delete(address);
    if(live.length>=this.pendingPerAddress)throw new HttpError(429,'too_many_host_requests');
    if(this.store.db.prepare("SELECT count(*) AS n FROM host_requests WHERE status='pending'").get().n>=this.maxPending||this.store.db.prepare('SELECT count(*) AS n FROM host_requests').get().n>=this.maxRows)throw new HttpError(429,'host_request_capacity');
    const id=randomUUID(),now=this.now(),expiresAt=now+this.ttlMs;
    this.store.db.prepare("INSERT INTO host_requests(id,key_hash,hostname,machine_uuid,version,status,created_at,expires_at) VALUES(?,?,?,?,?,'pending',?,?)").run(id,hash,hostname,machineUuid,version,now,expiresAt);
    this.store.audit('host_request_created','unverified-host',id,now);this.showsCode(id,showsCode);
    const mine=this.byAddress.get(address)??new Set();mine.add(id);this.byAddress.delete(address);this.byAddress.set(address,mine);
    if(this.byAddress.size>this.maxRows)this.byAddress.delete(this.byAddress.keys().next().value);
    return this.public(this.store.db.prepare('SELECT * FROM host_requests WHERE id=?').get(id));
  }
  claimed(input,address){
    fields(input,['requestId','requestKey']);
    if(!key(input.requestKey)||typeof input.requestId!=='string'||!uuid.test(input.requestId))throw new HttpError(400,'invalid_host_request');
    const hash=tokenHash(input.requestKey),now=this.now();
    if(!this.addressPolls.take(address,now)||!this.polls.take(hash,now))throw new HttpError(429,'too_many_host_request_polls');
    this.prune();const row=this.store.db.prepare('SELECT * FROM host_requests WHERE id=? AND key_hash=?').get(input.requestId,hash);
    if(!row)throw new HttpError(404,'host_request_not_found');return row;
  }
  currentCredentials(row){
    if(!row.credentials_sealed||!this.vault)throw new HttpError(503,'host_request_credentials_unavailable');
    let sealed;try{sealed=this.vault.open(row.credentials_sealed);}catch{throw new HttpError(503,'host_request_credentials_unavailable');}
    const value=sealed?.credentials;
    if(sealed?.kind!=='host-request-v1'||sealed.requestId!==row.id||!value||!key(value.hostToken)||value.hostId!==row.host_id||value.desktopId!==row.desktop_id)throw new HttpError(503,'host_request_credentials_unavailable');
    const host=this.store.authenticateHost(tokenHash(value.hostToken));
    return host?.id===value.hostId&&host.desktop_id===value.desktopId?value:null;
  }
  status(input,address='unknown',showsCode=false){
    const row=this.claimed(input,address);this.showsCode(row.id,showsCode);
    if(row.status==='approved'){
      const credentials=this.currentCredentials(row);
      if(!credentials){this.store.db.prepare("UPDATE host_requests SET status='rejected',credentials_sealed=NULL WHERE id=? AND status='approved'").run(row.id);return this.public({...row,status:'rejected'});}
      return {...this.public(row),credentials};
    }
    return this.public(row);
  }
  cancel(input,address='unknown'){
    const row=this.claimed(input,address);
    if(row.status==='approved')throw new HttpError(409,'host_request_already_approved');
    if(row.status==='pending'){this.store.db.prepare("UPDATE host_requests SET status='rejected',decided_at=?,decision_actor='request-owner' WHERE id=? AND status='pending'").run(this.now(),row.id);this.store.audit('host_request_cancelled','request-owner',row.id,this.now());return this.public({...row,status:'rejected'});}
    return this.public(row);
  }
  // Proxmox can be asked at all (the first setup is done).
  ready(){try{this.commissioned();return true;}catch{return false;}}
  view(row){return this.lookup.view(row.machine_uuid,row.created_at,this.alive(row.id));}
  // The request's machine is no longer where this desktop's row says. What its own Proxmox says decides. Only when the machine
  // was found in ANOTHER one (found: { connection }) two more things count: that one cannot be read or is not used any more (a
  // server that died), and the VM there is off while the Host that asks is on (the original, kept after the move).
  // now: what approval has just read there itself (stands), by desktop id; else the last read of it.
  left(row,vm,found=null,now=null){
    if(leftPlace(vm,this.lookup.places(vm.pve_conn,row.machine_uuid)))return true;
    return !!found&&found.connection!==vm.pve_conn&&(now?.get(vm.id)??this.lookup.stands(vm,row.machine_uuid,this.alive(row.id)))!=='there';
  }
  // Where the lookup found the machine, or one of several places where it may be.
  found(lookup){return lookup.state==='matched'?lookup.vm:lookup.state==='ambiguous'?lookup.places.find(place=>!place.copy)??null:null;}
  // The same as lookup.stands, read from the desktop's own Proxmox right now: approval moves it to another one on that.
  // used: the settings that were read with (connection -> revision), which must still hold when that is written.
  async standsNow(row,vm,used){
    const last=()=>this.lookup.stands(vm,row.machine_uuid,this.alive(row.id));let open;
    try{open=openConnection(this,vm.pve_conn);}catch{return 'unread';}
    used.set(vm.pve_conn,open.revision);
    try{await this.proxmox.machineIdentity(open.value,vm.pve_vmid,{node:vm.pve_node,expectedUuid:row.machine_uuid});}
    // Not in its place: on another node or under another number of the same Proxmox it goes on being that one's (vm-relocate.mjs).
    catch(error){return ['proxmox_request_failed','proxmox_vm_not_found','proxmox_machine_uuid_mismatch','proxmox_machine_uuid_missing'].includes(error.code)&&last()==='there'?'there':'unread';}
    if(typeof this.proxmox.vmStatus!=='function')return 'there';
    try{return (await this.proxmox.vmStatus(open.value,vm.pve_node,vm.pve_vmid)).status==='stopped'&&this.alive(row.id)?'copy':'there';}catch{return 'unread';}
  }
  // The connection of a place, with the name the administrator gave it.
  named(conn){return {connection:conn,connectionName:connectionOf(this.store,conn)?.name??null};}
  // Nothing has to be looked up: with a single Proxmox what it last said of this row holds. With several, a copy of the
  // machine may be in another one, and only looking there tells.
  trusted(rows){const used=usedConnections(this.store);return used.length===1&&rows.some(vm=>vm.pve_conn===used[0].n&&trustedVm(vm));}
  // Where Proxmox says this request's machine is, for a request the desktops
  // table cannot place. state: known (the table places it) | matched | copy |
  // ambiguous | not_found | unavailable | searching (host-vm-lookup.mjs).
  // rows: the VM desktops of this machine; candidates: those of them that may
  // still be where the table says. unread: in every state, what was not read.
  vmLookup(row,candidates,rows=candidates){
    if(this.trusted(rows))return {state:'known',unread:[]};
    if(!this.ready())return candidates.length?{state:'known',unread:[]}:{state:'unavailable',errorCode:'proxmox_setup_required',unread:[]};
    const {vm,...view}=this.view(row),one=usedConnections(this.store).length===1,isOne=place=>candidates.some(own=>own.pve_conn===place.connection&&own.pve_vmid===place.vmid&&own.pve_node===place.node);
    // Several VMs carry the UUID and only one of them can be this machine, in the place the table has for it: as if it was the only one.
    const on=view.state==='ambiguous'?view.places.filter(place=>!place.copy):[];
    if(candidates.length&&((one&&['searching','ambiguous'].includes(view.state))||(view.state==='matched'&&isOne(vm))||(on.length===1&&isOne(on[0]))))return {state:'known',unread:view.unread};
    const shown=vm&&{...vm,name:vm.name??`VM ${vm.vmid}`};
    if(view.state==='copy')return {...view,vm:shown};
    if(view.state!=='matched')return view;
    // desktopId: the desktop that is this machine, or the row of another
    // machine under that number (replacesName: a registered one, which goes).
    const {plan:{keep,here,drop},...replaced}=this.replaced(row,vm);
    return {...view,vm:{...shown,desktopId:(keep??here)?.id??null,...replaced,...(drop?.host_id?{replacesName:drop.name}:{})}};
  }
  // The Host that approving this machine as the VM at `place` ({ connection, vmid }) ends, on whichever of its desktops that is (the VM row
  // can be without one while the local PC beside it has one). hasExistingHost: approve() wants replaceExisting.
  // hostname, online: the registered one and whether it is connected right now. A clone asks with the identity of its
  // original, so the administrator has to see that the original is on; this server cannot tell which of them asks.
  replaced(row,place){
    let plan;try{plan=vmPlan(this.store,row.machine_uuid,{conn:place.connection,vmid:place.vmid},vm=>this.left(row,vm,place));}catch{plan={};}
    const rows=[plan.keep,plan.drop,...(plan.taken??[])].filter(Boolean),hosts=rows.filter(value=>value.host_id),host=hosts.find(value=>this.hostOnline(value.id))??hosts[0];
    return {plan,hasExistingHost:rows.some(value=>!!value.had_host),...(host?{hostname:host.host_name,online:this.hostOnline(host.id)}:{})};
  }
  // The desktop this machine already is, where that is not simply the VM row
  // Proxmox finds it under: a local PC, or a VM that left its place. `another`:
  // its own Host is connected right now and was registered under another Windows
  // name: two machines with one UUID, or one that was renamed since (no Host
  // tells its present name), which can be approved once that Host is off.
  sameMachine(row,rows,lookup){
    const same=pcDesktop(this.store,row.machine_uuid)??rows.find(value=>!(value.pve_conn===lookup.vm?.connection&&value.pve_vmid===lookup.vm?.vmid)&&this.left(row,value,this.found(lookup)));
    if(!same)return null;
    return {desktopId:same.id,name:same.name,kind:same.kind,...(same.kind==='vm'?this.named(same.pve_conn):{connection:null,connectionName:null}),vmid:same.pve_vmid??null,node:same.pve_node??null,hostname:same.host_name??null,lastSeenAt:same.host_seen_at?new Date(same.host_seen_at).toISOString():null,online:!!same.host_id&&this.hostOnline(same.id),another:this.another(same,row)};
  }
  another(desktop,row){return !!desktop?.host_id&&desktop.host_name.toLowerCase()!==row.hostname.toLowerCase()&&this.hostOnline(desktop.id);}
  // The console's request list: first let Proxmox place the requests the
  // table cannot (bounded and rate-limited there), waiting only briefly. A
  // read that takes longer shows as 'searching'; the next poll picks it up.
  async pendingResolved(){
    if(this.ready()){
      this.prune();
      const wanted=this.store.db.prepare("SELECT id,machine_uuid AS uuid,created_at AS createdAt FROM host_requests WHERE status='pending' ORDER BY created_at,id LIMIT ?").all(this.maxPending)
        .filter(row=>!this.trusted(vmDesktops(this.store,row.uuid))).map(({id,...row})=>({...row,since:this.alive(id)?.since??null}));
      const running=this.lookup.refresh(wanted);
      if(running){let timer;await Promise.race([running,new Promise(resolve=>{timer=setTimeout(resolve,this.lookupWaitMs);timer.unref?.();})]);clearTimeout(timer);}
    }
    return this.pending();
  }
  pending(){
    this.prune();
    const requests=this.store.db.prepare("SELECT * FROM host_requests WHERE status='pending' ORDER BY created_at,id LIMIT ?").all(this.maxPending).map(row=>{
      const rows=vmDesktops(this.store,row.machine_uuid),there=rows.filter(vm=>vm.pve_available===1&&vm.pve_machine_checked_at!==null&&!this.left(row,vm));
      const vmLookup=this.vmLookup(row,there,rows);
      // A VM that is a copy of the machine that asks is no candidate, and none that the machine has left for another Proxmox.
      const candidates=(vmLookup.state==='copy'?[]:there.filter(vm=>!this.left(row,vm,this.found(vmLookup)))).sort((a,b)=>a.pve_vmid-b.pve_vmid).map(vm=>{const place={...this.named(vm.pve_conn),vmid:vm.pve_vmid},{plan,...replaced}=this.replaced(row,place);return {desktopId:vm.id,...place,name:vm.name,node:vm.pve_node,...replaced};});
      // codeDisplay: 'shown' when this Host declared that its settings window
      // shows the same code; 'unavailable' for released Hosts that cannot.
      const rivals=this.rivals(row);
      return {...this.public(row),hostname:row.hostname,machineUuid:row.machine_uuid,version:row.version,createdAt:new Date(row.created_at).toISOString(),matchState:candidates.length===1?'matched':candidates.length?'ambiguous':'unknown',suggestedDesktopId:candidates.length===1?candidates[0].desktopId:null,candidates,
        verificationCode:this.code(row.key_hash),codeDisplay:this.codeHosts.has(row.id)?'shown':'unavailable',duplicateRequestIds:rivals,vmLookup,sameMachine:this.sameMachine(row,rows,vmLookup),localPcRegistration:pcRegistration(this,row,vmLookup)};
    });return {requests,pendingCount:requests.length};
  }
  request(id){if(typeof id!=='string'||!uuid.test(id))throw new HttpError(400,'invalid_host_request');this.prune();const row=this.store.db.prepare('SELECT * FROM host_requests WHERE id=?').get(id);if(!row)throw new HttpError(404,'host_request_not_found');return row;}
  approved(row,desktopId,replaceExisting){
    if(!row)throw new HttpError(409,'host_request_conflict');
    if(row.expires_at<=this.now())throw new HttpError(409,'host_request_expired');
    if(row.status!=='approved')return null;
    if(row.desktop_id!==desktopId||!!row.replace_existing!==replaceExisting||!this.currentCredentials(row))throw new HttpError(409,'host_request_conflict');
    return {ok:true,requestId:row.id,status:'approved',desktopId:row.desktop_id};
  }
  async approve(id,input,authorize){
    this.commissioned();fields(input,['desktopId','connection','node','vmid','acknowledgeCode','replaceExisting','acknowledgeDuplicates','serverMatch','sameDesktopId','previousDesktopId']);
    const known=input.desktopId!==undefined,previous=input.previousDesktopId??null;
    if((known ? typeof input.desktopId!=='string'||!/^pve-[0-9]+$/.test(input.desktopId)||input.node!==undefined||input.vmid!==undefined||input.connection!==undefined : (input.connection!==undefined&&(!Number.isSafeInteger(input.connection)||input.connection<1))||typeof input.node!=='string'||!/^[A-Za-z0-9_.-]{1,128}$/.test(input.node)||!Number.isSafeInteger(input.vmid)||input.vmid<100)||
      (input.replaceExisting!==undefined&&typeof input.replaceExisting!=='boolean')||(input.acknowledgeDuplicates!==undefined&&typeof input.acknowledgeDuplicates!=='boolean')||(input.acknowledgeCode!==undefined&&typeof input.acknowledgeCode!=='boolean')||(input.serverMatch!==undefined&&(typeof input.serverMatch!=='boolean'||known))||(input.sameDesktopId!==undefined&&(typeof input.sameDesktopId!=='string'||!desktopIdShape.test(input.sameDesktopId)))||
      (input.previousDesktopId!==undefined&&(typeof input.previousDesktopId!=='string'||!desktopIdShape.test(input.previousDesktopId)||known||input.sameDesktopId!==undefined)))throw new HttpError(400,'invalid_host_approval');
    // connection: which Proxmox the node and VM ID are of. With more than one it has to be said (onlyConnection); the lowest
    // number would be a guess, and the same number there is another machine.
    // previousDesktopId: a desktop this machine was before it got another UUID (a PC that is a VM now, a VM whose UUID was
    // changed). Nothing but the administrator's word connects the two, so nothing is ever offered as one.
    // serverMatch: the console sends back the node and VM ID that this server
    // found for the request's UUID (vmLookup 'matched'). The client cannot
    // choose the VM this way: see assertServerMatch.
    // Every path (a VM the table knows, the server's match, typed node/VM, and
    // replacing a registered Host) needs the administrator's explicit tick that
    // the code on the Host screen is the same: anyone who knows a VM's SMBIOS
    // UUID can file a request, and only the code shows it came from that VM.
    const replaceExisting=input.replaceExisting===true||previous!==null,auto=!known&&input.serverMatch===true;authorize();const first=this.request(id);
    this.assertCodeVerified(id,input);
    if(auto)this.assertServerMatch(first,input);
    const row=known?this.store.db.prepare("SELECT * FROM desktops WHERE id=? AND kind='vm' AND pve_vmid IS NOT NULL").get(input.desktopId):null;
    if(known&&!row)throw new HttpError(404,'desktop_not_found');
    const vmid=row?.pve_vmid??input.vmid,node=known?row.pve_node:input.node,conn=known?row.pve_conn:input.connection??onlyConnection(this.store);
    const repeated=request=>{
      if(request?.status!=='approved')return null;
      const bound=this.store.db.prepare('SELECT id,pve_conn,pve_node,pve_vmid FROM desktops WHERE id=?').get(request.desktop_id);
      return this.approved(request,bound&&bound.pve_conn===conn&&bound.pve_vmid===vmid&&bound.pve_node===node&&(!known||bound.id===row.id)?bound.id:null,replaceExisting);
    };
    // sameDesktopId: a desktop this machine already is (sameMachine) goes on as
    // this VM, so the administrator has to have seen which one it is. Without
    // it nothing is approved, and no second desktop appears beside the first.
    const stands=new Map(),used=new Map(),named=input.sameDesktopId??previous??undefined;
    const planned=()=>{
      const plan=vmPlan(this.store,first.machine_uuid,{conn,vmid},vm=>this.left(first,vm,{connection:conn},stands),previous);
      if(previous!==null){
        // Of the machine it was: nobody may be there any more. And this machine must not have a desktop of its own.
        if(previousDesktop(this.store,previous).host_id&&this.hostOnline(previous))throw new HttpError(409,'host_request_previous_online');
        if([...plan.joins,...(plan.keep?.host_id?[plan.keep]:[])].some(desktop=>desktop.id!==previous))throw new HttpError(409,'host_request_same_desktop_required');
      }
      if(plan.joins.some(desktop=>this.another(desktop,first)))throw new HttpError(409,'local_pc_uuid_shared');
      if(plan.joins.length?named!==plan.joins[0].id:named!==undefined&&named!==plan.keep?.id)throw new HttpError(409,'host_request_same_desktop_required');
      // Another machine is registered there. Only the dialog of a VM this server found names it (replacesName); with a
      // typed number, or beside a desktop that joins, nobody has been asked about it.
      if(plan.drop?.host_id&&(!auto||plan.joins.length))throw new HttpError(409,'host_vm_number_in_use');
      if([plan.keep,plan.drop,...plan.taken].some(desktop=>desktop?.had_host)&&!replaceExisting)throw new HttpError(409,'host_already_registered');
      return plan;
    };
    const duplicate=this.store.db.prepare("SELECT count(*) AS n FROM desktops WHERE kind='vm' AND pve_conn=? AND pve_vmid=?").get(conn,vmid).n>1;
    if(duplicate)throw new HttpError(409,'desktop_changed');
    if(typeof node!=='string'||!/^[A-Za-z0-9_.-]{1,128}$/.test(node))throw new HttpError(409,'host_vm_mapping_required');
    const idempotent=repeated(first);if(idempotent)return idempotent;
    if(first.status!=='pending')throw new HttpError(409,'host_request_'+first.status);
    this.assertSingleClaim(first,input.acknowledgeDuplicates);
    const {revision,value:config}=openConnection(this,conn);used.set(conn,revision);
    // Desktops of this machine in another Proxmox: whether the machine is still there is asked there, before anything moves.
    await Promise.all(vmDesktops(this.store,first.machine_uuid).filter(vm=>vm.pve_conn!==conn).map(async vm=>{stands.set(vm.id,await this.standsNow(first,vm,used));}));
    const before=planned();
    const identity=await this.proxmox.machineIdentity(config,vmid,{node,expectedUuid:first.machine_uuid});
    await this.assertNoCopy(first,config,node,vmid);
    const actor=authorize();this.commissioned();
    const same=()=>{if([...used].some(([n,read])=>!connectionStands(this.store,n,read)))throw new HttpError(409,'proxmox_settings_changed');};
    same();
    if(!validUuid(identity?.machineUuid)||identity.machineUuid.toLowerCase()!==first.machine_uuid)throw new HttpError(409,'host_machine_mismatch');
    const gone=[],result=this.store.transaction(()=>{
      authorize();this.commissioned();const now=this.now(),row=this.store.db.prepare('SELECT * FROM host_requests WHERE id=?').get(id);
      same();
      const again=repeated(row);if(again)return again;
      if(!row||row.status!=='pending'||row.expires_at<=now)throw new HttpError(409,row?.expires_at<=now?'host_request_expired':'host_request_conflict');
      if(['key_hash','machine_uuid','hostname','version','created_at','expires_at'].some(key=>row[key]!==first[key]))throw new HttpError(409,'host_request_conflict');
      this.assertCodeVerified(id,input);
      if(auto)this.assertServerMatch(row,input);
      this.assertSingleClaim(row,input.acknowledgeDuplicates,now);
      const plan=planned();if(plan.key!==before.key)throw new HttpError(409,'desktop_changed');
      // An ordinary installation of the Host anew ends the old Host's sessions; a desktop that changes its place or id
      // does not do that to people.
      for(const desktop of [...plan.joins,plan.drop,plan.swap])if(desktop)this.assertIdle(desktop.id);
      if(previous!==null){this.assertIdle(previous);nowThisMachine(this.store,previous,row.machine_uuid,actor,now);}
      let targetId=plan.keep?.id;const context={store:this.store,vault:this.vault};
      if(plan.drop)dropDesktop(this.store,plan.drop.id,actor,now);
      if(plan.moves)moveVmDesktop(this.store,plan.keep,{conn,node,vmid},plan.swap,actor,now);
      targetId??=addVmDesktop(this.store,{name:this.vmName(identity.name)??((auto&&this.matchedName(row))||`VM ${vmid}`),conn,vmid,node,now});
      plan.taken.forEach((desktop,index)=>joinDesktop(context,desktop.id,targetId,{take:index===0&&!plan.keep?.host_id,actor,now}));
      for(const desktop of [...plan.joins,plan.drop,plan.swap])if(desktop)gone.push(desktop.id);
      this.store.db.prepare('UPDATE desktops SET pve_available=1,pve_node=?,pve_os_type=?,pve_os_family=?,pve_os_source=? WHERE id=?').run(node,identity.pveOsType??null,identity.osFamily??'unknown',identity.osSource??'unknown',targetId);
      const hostId=randomUUID(),hostToken=newToken(),credentials={hostId,hostToken,desktopId:targetId};
      const sealed=this.vault.seal({kind:'host-request-v1',requestId:id,credentials});
      this.store.db.prepare("UPDATE host_requests SET status='rejected',credentials_sealed=NULL WHERE desktop_id=? AND status='approved'").run(targetId);
      // Same machine (a reinstall) keeps the assignments; another machine does not inherit them.
      this.store.replacingHost(targetId,row.machine_uuid,actor,now);
      this.store.db.prepare('DELETE FROM hosts WHERE desktop_id=?').run(targetId);
      this.store.db.prepare('INSERT INTO hosts(id,desktop_id,token_hash,hostname,machine_uuid,version,created_at) VALUES(?,?,?,?,?,?,?)').run(hostId,targetId,tokenHash(hostToken),row.hostname,row.machine_uuid,row.version,now);
      this.store.db.prepare('DELETE FROM host_enrollments WHERE desktop_id=?').run(targetId);
      this.store.bindMachineIdentity(targetId,row.machine_uuid,actor,now);
      this.store.db.prepare("UPDATE host_requests SET status='approved',desktop_id=?,host_id=?,credentials_sealed=?,decision_actor=?,decided_at=?,replace_existing=? WHERE id=? AND status='pending'").run(targetId,hostId,sealed,actor,now,replaceExisting?1:0,id);
      this.store.audit('host_request_approved',actor,id,now);this.store.audit('host_enrolled',hostId,targetId,now);
      return {ok:true,requestId:id,status:'approved',desktopId:targetId};
    });this.changed(gone);return result;
  }
  // The Host that asks is on. A VM that is off at this moment is not its
  // machine but a copy of it, whatever its UUID says.
  async assertNoCopy(row,config,node,vmid){
    if(!this.alive(row.id)||typeof this.proxmox.vmStatus!=='function')return;
    const {status}=await this.proxmox.vmStatus(config,node,vmid);
    if(status==='stopped'&&this.alive(row.id))throw new HttpError(409,'host_request_vm_stopped');
  }
  // The Host showed this request's code (host-request-code-v1) and the
  // administrator ticked that it matches. A Host too old to show the code
  // cannot be approved: it is updated first.
  assertCodeVerified(id,input){if(input.acknowledgeCode!==true||!this.codeHosts.has(id))throw new HttpError(409,'host_request_code_required');}
  // The place of a serverMatch approval must be the single VM this
  // server itself found for the request's UUID under the current settings.
  assertServerMatch(row,input){
    const view=this.view(row);
    if(view.state!=='matched'||view.vm.connection!==(input.connection??onlyConnection(this.store))||view.vm.node!==input.node||view.vm.vmid!==input.vmid)throw new HttpError(409,'host_request_match_changed');
  }
  vmName(name){try{return typeof name==='string'&&name.trim()?text(name.trim().slice(0,80),80):null;}catch{return null;}}
  // Proxmox's name of the matched VM, for a desktop row this approval creates.
  matchedName(row){return this.vmName(this.view(row).vm?.name);}
  // Whether Proxmox places this request's machine on a VM (so it is no local PC).
  liveVm(row){return this.ready()&&['matched','ambiguous'].includes(this.view(row).state);}
  approveLocalPc(id,input,authorize){return approveLocalPc(this,id,input,authorize);}
  reject(id,authorize){
    const actor=authorize();this.commissioned();const row=this.request(id);
    if(row.status==='approved'||row.status==='expired')throw new HttpError(409,'host_request_'+row.status);
    if(row.status==='pending'){this.store.db.prepare("UPDATE host_requests SET status='rejected',decided_at=?,decision_actor=? WHERE id=? AND status='pending'").run(this.now(),actor,id);this.store.audit('host_request_rejected',actor,id,this.now());}
    return {ok:true,requestId:id,status:'rejected'};
  }
}
