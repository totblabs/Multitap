// Real ShellLink/filesystem and isolated HKCU test key only. Never installs,
// stops or removes a real product, service, driver, account or user profile.
#include "setup_payload_selftest.hpp"
#include "setup_uninstall.hpp"
#include <atomic>
#include <cfapi.h>
#include <iostream>
using namespace multitap::payload;
namespace qa=multitap::payload::qa;
namespace install=multitap::installation;
static void check(bool value,const char* why){if(!value)throw std::runtime_error(why);}
static void marker(const std::wstring& directory,const std::wstring& file,const std::string& product,const std::string& version){
  const auto text="{\"product\":\""+product+"\",\"version\":\""+version+"\"}";check(qa::writeBytes(directory+L"\\"+file,{text.begin(),text.end()}),"write marker");
}
template<class F> static void refused(F run,const char* why){bool failed=false;try{run();}catch(const Failure&){failed=true;}check(failed,why);}
// OneDrive's backed-up Desktop: its folders and files are cloud placeholders, reparse points that stand in for data and name no
// other place. They are made here by the same Windows filter (cldflt) under a throwaway sync root that this process serves, so a
// shortcut synced from another PC (a placeholder whose data is still online) is fetched from this test when it is read.
static std::vector<char> cloudData;static std::atomic<int> cloudFetches{0};
static void CALLBACK fetchCloudData(const CF_CALLBACK_INFO* info,const CF_CALLBACK_PARAMETERS*){
  ++cloudFetches;CF_OPERATION_INFO operation{};operation.StructSize=sizeof(operation);operation.Type=CF_OPERATION_TYPE_TRANSFER_DATA;
  operation.ConnectionKey=info->ConnectionKey;operation.TransferKey=info->TransferKey;operation.RequestKey=info->RequestKey;
  CF_OPERATION_PARAMETERS transfer{};transfer.ParamSize=ULONG(FIELD_OFFSET(CF_OPERATION_PARAMETERS,TransferData)+sizeof(transfer.TransferData));
  transfer.TransferData.Buffer=cloudData.data();transfer.TransferData.Length.QuadPart=LONGLONG(cloudData.size());
  (void)CfExecute(&operation,&transfer);
}
static const char cloudIdentity[]="multitap-qa";
static bool cloudPlaceholder(const std::wstring& path,bool directory){
  Handle item(CreateFileW(path.c_str(),GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,directory?FILE_FLAG_BACKUP_SEMANTICS:0,nullptr));
  return item&&SUCCEEDED(CfConvertToPlaceholder(item.get(),cloudIdentity,sizeof(cloudIdentity),CF_CONVERT_FLAG_MARK_IN_SYNC,nullptr,nullptr));
}
static bool reparseAttribute(const std::wstring& path){const DWORD a=GetFileAttributesW(path.c_str());return a!=INVALID_FILE_ATTRIBUTES&&(a&FILE_ATTRIBUTE_REPARSE_POINT);}
static void cloudDesktop(const Roots& base,const qa::Tree& tree,unsigned& checks){
  const auto sync=tree/L"OneDrive",desktop=sync+L"\\Desktop",link=desktop+L"\\Multitap.lnk";check(qa::makeDirectory(desktop),"cloud desktop folder");
  CF_SYNC_REGISTRATION registration{};registration.StructSize=sizeof(registration);registration.ProviderName=L"MultitapSetupQA";registration.ProviderVersion=L"1.0";
  registration.ProviderId={0x6d756c74,0x6974,0x6170,{0x51,0x41,0x63,0x6c,0x6f,0x75,0x64,0x31}};
  CF_SYNC_POLICIES policies{};policies.StructSize=sizeof(policies);policies.Hydration.Primary=CF_HYDRATION_POLICY_FULL;policies.Population.Primary=CF_POPULATION_POLICY_ALWAYS_FULL;
  policies.InSync=CF_INSYNC_POLICY_NONE;policies.HardLink=CF_HARDLINK_POLICY_NONE;policies.PlaceholderManagement=CF_PLACEHOLDER_MANAGEMENT_POLICY_DEFAULT;
  const HRESULT registered=CfRegisterSyncRoot(sync.c_str(),&registration,&policies,CF_REGISTER_FLAG_NONE);
  if(FAILED(registered)){std::cerr<<"CfRegisterSyncRoot 0x"<<std::hex<<unsigned(registered)<<std::dec<<'\n';check(false,"register the throwaway sync root");}
  // Plain folders again before the sync root goes, so that the test tree can be removed.
  struct Root{std::wstring path,desktop;CF_CONNECTION_KEY key{};bool connected=false;
    ~Root(){Handle folder(CreateFileW(desktop.c_str(),GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS,nullptr));if(folder)(void)CfRevertPlaceholder(folder.get(),CF_REVERT_FLAG_NONE,nullptr);
      if(connected)(void)CfDisconnectSyncRoot(key);(void)CfUnregisterSyncRoot(path.c_str());}}root{sync,desktop};
  const CF_CALLBACK_REGISTRATION table[]={{CF_CALLBACK_TYPE_FETCH_DATA,fetchCloudData},CF_CALLBACK_REGISTRATION_END};
  check(SUCCEEDED(CfConnectSyncRoot(sync.c_str(),table,nullptr,CF_CONNECT_FLAG_NONE,&root.key)),"connect the throwaway provider");root.connected=true;
  check(cloudPlaceholder(desktop,true)&&reparseAttribute(desktop),"the desktop is a cloud placeholder (a reparse point)");
  Roots cloud=base;cloud.desktop=desktop;Server server(cloud,"1.0.6");const std::vector<std::string> ok{"payload-v1|ok\n"};
  check(clientShortcutPreflight(cloud).empty()&&desktopRefused(desktop).empty(),"a backed-up desktop passes the preflight");++checks;
  check(qa::feed(server,"-6|shortcut-v1|client|1.0.6\n")==ok&&plainFile(link),"the shortcut is written on a backed-up desktop");++checks;
  // The shortcut OneDrive took over (in sync, its data here): an update reads and replaces it.
  check(cloudPlaceholder(link,false)&&reparseAttribute(link),"the shortcut is a cloud placeholder");
  check(clientShortcutPreflight(cloud).empty()&&qa::feed(server,"-6|shortcut-v1|client|1.0.6\n")==ok,"a synced shortcut is updated");++checks;
  // A shortcut synced from another PC, its data still online: reading it brings the data, the uninstaller removes it.
  cloudData=*qa::readBytes(link);check(DeleteFileW(link.c_str()),"remove the written shortcut");
  CF_PLACEHOLDER_CREATE_INFO online{};online.RelativeFileName=L"Multitap.lnk";online.FsMetadata.FileSize.QuadPart=LONGLONG(cloudData.size());online.FsMetadata.BasicInfo.FileAttributes=FILE_ATTRIBUTE_NORMAL;
  online.FileIdentity=cloudIdentity;online.FileIdentityLength=sizeof(cloudIdentity);online.Flags=CF_PLACEHOLDER_CREATE_FLAG_MARK_IN_SYNC;DWORD made=0;
  check(SUCCEEDED(CfCreatePlaceholders(desktop.c_str(),&online,1,CF_CREATE_FLAG_NONE,&made))&&made==1&&SUCCEEDED(online.Result)&&reparseAttribute(link),"an online-only shortcut placeholder");
  check(clientShortcutPreflight(cloud).empty()&&cloudFetches>=1,"an online-only shortcut is read, its data fetched from the provider");++checks;
  install::removeShortcut(link,[&](const auto& target,const auto&){return ownedClientTarget(target,clientShortcutRoots(cloud));});
  check(GetFileAttributesW(link.c_str())==INVALID_FILE_ATTRIBUTES,"the uninstaller removes a synced shortcut");++checks;
  // A junction is not a backed-up folder: a desktop, or a folder above it, that names another place is still refused.
  const auto real=tree/L"RealDesktop",above=tree/L"Above";check(qa::makeDirectory(real)&&qa::makeJunction(tree/L"LinkedDesktop",real)&&qa::makeJunction(above,tree.root()),"junction fixtures");
  Roots linked=base;linked.desktop=tree/L"LinkedDesktop";check(clientShortcutPreflight(linked)=="payload_link_refused","a junction desktop refused");
  linked.desktop=above+L"\\RealDesktop";check(clientShortcutPreflight(linked)=="payload_link_refused"&&desktopRefused(linked.desktop)=="desktop_link","a junction above the desktop refused");++checks;
}
// A desktop whose folder the setup cannot use ends no installation and no removal: the icon goes on everyone's desktop, which
// Windows shows on every account's too, or there is none. Never looked at here: a mapped drive this process does see.
static void desktops(const Roots& base,const qa::Tree& tree,unsigned& checks){
  using Lines=std::vector<std::string>;
  const auto at=tree/L"Desktops",real=at+L"\\Real",linked=at+L"\\Linked",gone=at+L"\\Gone",everyone=at+L"\\Everyone",menu=at+L"\\Menu",icon=everyone+L"\\Multitap.lnk",program=install::clientExecutable(base);
  check(qa::makeDirectory(real)&&qa::makeDirectory(everyone)&&qa::makeDirectory(menu)&&qa::makeJunction(linked,real),"desktop fixtures");
  std::wstring noDrive;for(wchar_t letter=L'Z';letter>L'C'&&noDrive.empty();--letter)if(!(GetLogicalDrives()&(1u<<(letter-L'A'))))noDrive=std::wstring(1,letter)+L":\\Desktop";
  const std::vector<std::pair<std::wstring,std::string>> cases{{L"\\\\server.invalid\\people\\Desktop","desktop_on_network"},{noDrive,"desktop_drive_missing"},{linked,"desktop_link"},{gone,"desktop_missing"},{L"C:\\","desktop_drive_root"},{L"","desktop_unknown"}};
  for(const auto& [own,why]:cases){
    Roots roots=base;roots.ownDesktop=own;roots.publicDesktop=everyone;roots.startMenu=menu;
    Roots shown=roots;placeIcon(shown,false);check(shown.desktop==everyone&&shown.icon==why,why.c_str());++checks;
    Server server(shown,"1.0.6");
    check(qa::feed(server,"-6|shortcut-preflight-v1|client|1.0.6\n")==Lines{"payload-v1|ok\n"}&&qa::feed(server,"-6|shortcut-v1|client|1.0.6\n")==Lines{"payload-v1|icon|public|"+why+"\n"}&&sameText(qa::readLink(icon)->target,program),("on everyone's desktop: "+why).c_str());++checks;
    Roots later=roots;placeIcon(later,false);check(later.desktop==everyone&&later.icon=="already_there",("it stays there: "+why).c_str());++checks;
    check(DeleteFileW(icon.c_str())!=FALSE,"remove the icon");
    // Everyone's desktop is no place for it either: the installation goes on, and the Start menu has its entry.
    Roots none=roots;none.publicDesktop=gone;placeIcon(none,false);check(none.desktop.empty()&&none.icon==why,("nowhere: "+why).c_str());
    Server bare(none,"1.0.6");
    check(qa::feed(bare,"-6|shortcut-preflight-v1|client|1.0.6\n")==Lines{"payload-v1|ok\n"}&&qa::feed(bare,"-6|shortcut-v1|client|1.0.6\n")==Lines{"payload-v1|icon|none|"+why+"\n"}&&
      qa::feed(bare,"-6|start-menu-v1|client|1.0.6\n")==Lines{"payload-v1|ok\n"}&&plainFile(menu+L"\\Multitap.lnk"),("no icon, and no end of the installation: "+why).c_str());++checks;
    try{install::removeIcon(none,own);}catch(const Failure&){check(false,("the removal looks for an icon there: "+why).c_str());}++checks;
  }
  check(qa::listTree(real).empty(),"nothing was written through the junction");++checks;
  // Another program's file of this name on everyone's desktop is left alone.
  {Shortcut other;other.path=icon;other.boundary=real;other.target=real+L"\\Multitap.exe";other.icon=other.target;other.directory=real;check(qa::writeBytes(other.target,qa::pattern(100,6))&&WriteShortcut(other).ok,"another program's icon");const auto bytes=*qa::readBytes(icon);
   Roots roots=base;roots.ownDesktop=gone;roots.publicDesktop=everyone;placeIcon(roots,true);Server server(roots,"1.0.6");
   check(roots.desktop.empty()&&qa::feed(server,"-6|shortcut-v1|client|1.0.6\n")==Lines{"payload-v1|icon|none|desktop_missing\n"}&&*qa::readBytes(icon)==bytes,"another program's icon was replaced");++checks;}
  // An icon of this program behind a junction (the person moved the desktop's folder there): the removal leaves it.
  {Shortcut moved;moved.path=real+L"\\Multitap.lnk";moved.boundary=base.programFiles;moved.target=program;moved.icon=program;moved.directory=base.programFiles;check(WriteShortcut(moved).ok,"the moved icon");
   try{install::removeIcon(base,linked);}catch(const Failure&){check(false,"an icon behind a junction ends the removal");}check(plainFile(moved.path),"an icon was removed through a junction");++checks;}
  // A desktop that Windows lets this setup read and not write to: told, and the installation goes on.
  {const auto closed=at+L"\\Closed";check(qa::makeDirectory(closed),"a closed desktop");
   const auto rights=[&](const wchar_t* text){PSECURITY_DESCRIPTOR value=nullptr;check(ConvertStringSecurityDescriptorToSecurityDescriptorW(text,SDDL_REVISION_1,&value,nullptr)!=FALSE,"rights");const bool set=SetFileSecurityW(closed.c_str(),DACL_SECURITY_INFORMATION,value)!=FALSE;LocalFree(value);check(set,"set the rights");};
   Roots roots=base;roots.ownDesktop=closed;roots.publicDesktop=gone;rights(L"D:P(D;;0x2;;;WD)(A;OICI;FA;;;WD)");  // no new files
   placeIcon(roots,false);Server server(roots,"1.0.6");const auto answer=qa::feed(server,"-6|shortcut-preflight-v1|client|1.0.6\n"),written=qa::feed(server,"-6|shortcut-v1|client|1.0.6\n");rights(L"D:P(A;OICI;FA;;;WD)");
   check(roots.desktop==closed&&roots.icon.empty()&&answer==Lines{"payload-v1|ok\n"}&&written==Lines{"payload-v1|icon|none|shortcut_write_failed\n"}&&qa::listTree(closed).empty(),"a desktop that cannot be written to ends the installation");++checks;
   check(qa::feed(server,"-6|shortcut-v1|client|1.0.6\n")==Lines{"payload-v1|ok\n"}&&plainFile(closed+L"\\Multitap.lnk"),"the same desktop once it can be written to");++checks;}
}
// An update leaves the desktop as the person has it: the icon they deleted stays away, one they renamed gets no second beside
// it, and another program's file under the icon's name is in nobody's way. The setup file run by hand makes the icon again.
static void updates(const Roots& base,const qa::Tree& tree,unsigned& checks){
  using Lines=std::vector<std::string>;
  const auto at=tree/L"Updates",own=at+L"\\Own",everyone=at+L"\\Everyone",menu=at+L"\\Menu",icon=own+L"\\Multitap.lnk",shared=everyone+L"\\Multitap.lnk",program=install::clientExecutable(base);
  check(qa::makeDirectory(own)&&qa::makeDirectory(everyone)&&qa::makeDirectory(menu),"update fixtures");
  Roots roots=base;roots.ownDesktop=own;roots.publicDesktop=everyone;roots.startMenu=menu;
  // What the script asks for, in its order, and the setup's answers. Then the look after the registration (removeOwnIcon).
  const auto run=[&](const Roots& where,bool another,bool update){
    Roots placed=where;placeIcon(placed,another,update);Server server(placed,"1.0.6");
    auto said=qa::feed(server,"-6|shortcut-preflight-v1|client|1.0.6\n-6|shortcut-v1|client|1.0.6\n-6|start-menu-v1|client|1.0.6\n");
    Roots after=where;placeIcon(after,another,update);install::removeOwnIcon(after);return said;
  };
  const std::string ok="payload-v1|ok\n";const Lines made{ok,ok,ok},none{ok,"payload-v1|icon|none|none_before_update\n",ok};
  check(run(roots,false,false)==made&&sameText(qa::readLink(icon)->target,program),"a first installation makes the icon");++checks;
  check(run(roots,false,true)==made&&sameText(qa::readLink(icon)->target,program)&&qa::listTree(everyone).empty(),"an update refreshes the icon where it is");++checks;
  check(DeleteFileW(icon.c_str())!=FALSE,"the person deletes the icon");
  for(const bool another:{false,true})check(run(roots,another,true)==none&&qa::listTree(own).empty()&&qa::listTree(everyone).empty()&&plainFile(menu+L"\\Multitap.lnk"),another?"approved by another account: the deleted icon came back":"the deleted icon came back with an update");
  ++checks;
  check(run(roots,false,false)==made&&plainFile(icon),"the setup file run by hand makes the icon again");++checks;
  // Under another name it still opens the app, whose folder is always the same.
  {const auto renamed=own+L"\\Work.lnk";const auto bytes=*qa::readBytes(icon);check(MoveFileW(icon.c_str(),renamed.c_str())!=FALSE,"the person renames the icon");
   check(run(roots,false,true)==none&&qa::listTree(own)==std::vector<std::wstring>{L"Work.lnk"}&&*qa::readBytes(renamed)==bytes&&sameText(qa::readLink(renamed)->target,program),"a renamed icon got a second one beside it");++checks;
   check(DeleteFileW(renamed.c_str())!=FALSE,"remove the renamed icon");}
  // Another program's file under the icon's name: an update has nothing to put there. By hand it is refused, as ever.
  {const auto other=at+L"\\Other";check(qa::makeDirectory(other)&&qa::writeBytes(other+L"\\Multitap.exe",qa::pattern(100,8)),"another program");
   Shortcut foreign;foreign.path=icon;foreign.boundary=other;foreign.target=other+L"\\Multitap.exe";foreign.icon=foreign.target;foreign.directory=other;check(WriteShortcut(foreign).ok,"another program's icon");const auto bytes=*qa::readBytes(icon);
   check(run(roots,false,true)==none&&*qa::readBytes(icon)==bytes,"an update was stopped by another program's icon, or changed it");++checks;
   Roots byHand=roots;placeIcon(byHand,false);check(clientShortcutPreflight(byHand)=="shortcut_foreign"&&*qa::readBytes(icon)==bytes,"another program's icon by hand");++checks;
   check(DeleteFileW(icon.c_str())!=FALSE,"remove another program's icon");}
  // On everyone's desktop, where another account's approval puts it: refreshed there, and away once it was deleted there.
  const Lines moved{ok,"payload-v1|icon|public|approved_by_another_account\n",ok},stays{ok,"payload-v1|icon|public|already_there\n",ok};
  check(run(roots,true,false)==moved&&run(roots,false,true)==stays&&run(roots,true,true)==stays&&plainFile(shared)&&qa::listTree(own).empty(),"an update keeps the icon on everyone's desktop");++checks;
  check(DeleteFileW(shared.c_str())&&run(roots,false,true)==none&&run(roots,true,true)==none&&qa::listTree(everyone).empty(),"the icon deleted from everyone's desktop came back");++checks;
  // An earlier setup left it on the desktop of the account that approved it: it still moves to everyone's.
  check(run(roots,false,false)==made&&run(roots,true,true)==moved&&plainFile(shared)&&!plainFile(icon),"the approving account's icon did not move to everyone's desktop");++checks;
  // The own desktop is on the network and is not looked at: an update adds nothing on everyone's, an installation does.
  check(DeleteFileW(shared.c_str())!=FALSE,"remove the icon");Roots network=roots;network.ownDesktop=L"\\\\server.invalid\\people\\Desktop";
  check(run(network,false,true)==none&&qa::listTree(everyone).empty()&&run(network,false,false)==Lines{ok,"payload-v1|icon|public|desktop_on_network\n",ok}&&plainFile(shared),"an update with the desktop on the network");++checks;
}
// setup-close-v1: the installer and the uninstaller ask a running client to close the way its own update does and wait
// for it (its remote windows end through their cleanup); an earlier client, which cannot answer, gets the plain WM_CLOSE
// at once, and one that only asks is ended after that, as before. Real processes: a stand-in copied as Multitap.exe.
static void politeClose(unsigned& checks){
  qa::Tree tree;check(tree.ready(),"close tree");Roots roots;roots.qa=true;roots.programFiles=tree/L"ProgramFiles";roots.localAppData=tree/L"LocalAppData";roots.desktop=tree/L"Desktop";roots.source=tree/L"Source";
  for(const auto& path:{roots.programFiles,roots.localAppData,roots.desktop,roots.source})check(qa::makeDirectory(path),"close root");
  const auto folder=install::rootPath(roots),client=folder+L"\\Multitap.exe";
  check(qa::makeDirectory(folder)&&CopyFileW(MULTITAP_SETUP_CLOSE_QA_CLIENT,client.c_str(),TRUE),"stand-in client");marker(folder,L"multitap-client.json","Multitap","1.0.6");
  // [closed]: the program of another account, which only SYSTEM can open (here: the same account's, with that right alone).
  const auto run=[&](const std::wstring& arguments,DWORD& code,ULONGLONG& waited,bool closed=false){
    PSECURITY_DESCRIPTOR only=nullptr;check(ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;GA;;;SY)",SDDL_REVISION_1,&only,nullptr)!=FALSE,"a program only SYSTEM can open");
    struct Free{PSECURITY_DESCRIPTOR value;~Free(){LocalFree(value);}}release{only};SECURITY_ATTRIBUTES rights{sizeof(rights),only,FALSE};
    const auto name=L"Local\\MultitapSetupCloseQa-"+std::to_wstring(GetCurrentProcessId());Handle ready(CreateEventW(nullptr,TRUE,FALSE,name.c_str()));check(bool(ready),"ready event");
    std::wstring command=L"\""+client+L"\" "+arguments+L" "+name;STARTUPINFOW startup{};startup.cb=sizeof(startup);PROCESS_INFORMATION process{};
    check(CreateProcessW(client.c_str(),command.data(),closed?&rights:nullptr,nullptr,FALSE,0,nullptr,nullptr,&startup,&process)!=FALSE,"start the stand-in client");
    Handle child(process.hProcess);CloseHandle(process.hThread);
    if(closed){Handle opened(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,process.dwProcessId));check(!opened&&GetLastError()==ERROR_ACCESS_DENIED,"the other account's program can be opened here");}
    // Never left running by a failed check (the throwaway tree is removed after).
    struct Reap{HANDLE value;~Reap(){if(WaitForSingleObject(value,0)==WAIT_TIMEOUT){TerminateProcess(value,1);WaitForSingleObject(value,5000);}}}reap{child.get()};
    check(WaitForSingleObject(ready.get(),10000)==WAIT_OBJECT_0,"the stand-in client is ready");
    const auto start=GetTickCount64();install::stopClientProcesses(roots);waited=GetTickCount64()-start;
    check(WaitForSingleObject(child.get(),0)==WAIT_OBJECT_0&&GetExitCodeProcess(child.get(),&code),"the stand-in client ended");
  };
  DWORD code=0;ULONGLONG waited=0;
  run(L"new 6500",code,waited);check(code==7&&waited>=6000,"a client ending its remote windows was terminated");++checks;
  run(L"old 0",code,waited);check(code==8&&waited<3000,"an earlier client was not sent the plain WM_CLOSE at once");++checks;
  run(L"asks 0",code,waited);check(code==0&&waited>=4500&&waited<10000,"a client that only asks was not ended after the WM_CLOSE grace");++checks;
  run(L"new 6500",code,waited,true);check(code==7&&waited>=6000,"another account's client was not asked and waited for");++checks;
  run(L"old 0",code,waited,true);check(code==8&&waited<3000,"another account's earlier client was not sent the WM_CLOSE");++checks;
  // One that stays: ended by Windows' session manager, or the setup says that it still runs. Never "gone" while it runs.
  std::string told;try{run(L"asks 0",code,waited,true);check(code==0&&waited>=4500,"another account's client ended early");}catch(const Failure& failure){told=failure.code;check(told=="uninstall_client_still_running","a client that stays was not told as such");}++checks;
  std::printf("{\"kind\":\"other-account-client\",\"stayed\":\"%s\"}\n",told.empty()?"ended":told.c_str());
  {// A copy somewhere else, of another account: none of these roots' programs is in use, so it is left alone.
    const auto elsewhere=tree/L"Elsewhere",copy=elsewhere+L"\\Multitap.exe";check(qa::makeDirectory(elsewhere)&&CopyFileW(MULTITAP_SETUP_CLOSE_QA_CLIENT,copy.c_str(),TRUE),"a copy elsewhere");
    const auto name=L"Local\\MultitapSetupCloseQa-elsewhere-"+std::to_wstring(GetCurrentProcessId());Handle ready(CreateEventW(nullptr,TRUE,FALSE,name.c_str()));
    PSECURITY_DESCRIPTOR only=nullptr;check(ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;GA;;;SY)",SDDL_REVISION_1,&only,nullptr)!=FALSE,"rights elsewhere");SECURITY_ATTRIBUTES rights{sizeof(rights),only,FALSE};
    std::wstring command=L"\""+copy+L"\" new 0 "+name;STARTUPINFOW startup{};startup.cb=sizeof(startup);PROCESS_INFORMATION process{};
    const bool started=CreateProcessW(copy.c_str(),command.data(),&rights,nullptr,FALSE,0,nullptr,nullptr,&startup,&process)!=FALSE;LocalFree(only);check(started,"start the copy elsewhere");
    Handle child(process.hProcess);CloseHandle(process.hThread);struct Reap{HANDLE value;~Reap(){TerminateProcess(value,1);WaitForSingleObject(value,5000);}}reap{child.get()};
    check(WaitForSingleObject(ready.get(),10000)==WAIT_OBJECT_0,"the copy is ready");install::stopClientProcesses(roots);
    check(WaitForSingleObject(child.get(),500)==WAIT_TIMEOUT,"a copy elsewhere was closed");++checks;}
}
// The running image is itself whatever name it was started by: Windows writes TEMP with short (8.3) names when the
// account's name is longer than eight letters or has a space, and the setup runs from there. A file put in the place of
// the running one is refused. Real processes: this test, copied, checks its own image (--running-image).
static int runningImage(const wchar_t* event){
  try{
    if(event){Handle replaced(OpenEventW(SYNCHRONIZE,FALSE,event));if(!replaced||WaitForSingleObject(replaced.get(),20000)!=WAIT_OBJECT_0)return 3;}
    auto file=install::verifiedFile(install::modulePath(),false);install::verifyMappedModule(file.get());return 0;
  }catch(const Failure& f){return std::string(f.code)=="uninstall_running_image_replaced"?7:8;}
}
static void runningImages(unsigned& checks,bool& shortNames){
  qa::Tree tree;check(tree.ready(),"image tree");const auto folder=tree/L"a long account name",program=folder+L"\\the setup program.exe";
  check(qa::makeDirectory(folder)&&CopyFileW(install::modulePath().c_str(),program.c_str(),TRUE),"a copy of this test");
  const auto run=[&](const std::wstring& path,const std::wstring& arguments,const std::function<void()>& meanwhile)->DWORD{
    std::wstring command=L"\""+path+L"\" --running-image"+arguments;STARTUPINFOW startup{};startup.cb=sizeof(startup);PROCESS_INFORMATION process{};
    check(CreateProcessW(path.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&process)!=FALSE,"start the copy");Handle child(process.hProcess);CloseHandle(process.hThread);
    if(meanwhile)meanwhile();DWORD code=99;if(WaitForSingleObject(child.get(),30000)!=WAIT_OBJECT_0){TerminateProcess(child.get(),99);WaitForSingleObject(child.get(),5000);}
    check(GetExitCodeProcess(child.get(),&code)!=FALSE,"the copy's answer");return code;
  };
  std::wstring brief(32768,L'\0');const auto size=GetShortPathNameW(program.c_str(),brief.data(),DWORD(brief.size()));check(size&&size<brief.size(),"short path");brief.resize(size);
  // A volume without 8.3 names has nothing to start it by.
  shortNames=!sameText(brief,program);if(shortNames){check(run(brief,L"",{})==0,"a setup started by a short path takes itself for another file");++checks;}
  check(run(program,L"",{})==0,"a setup started by its long path");++checks;
  const auto name=L"Local\\MultitapImageQa-"+std::to_wstring(GetCurrentProcessId());Handle replaced(CreateEventW(nullptr,TRUE,FALSE,name.c_str()));check(bool(replaced),"replaced event");
  const auto code=run(program,L" "+name,[&]{check(MoveFileW(program.c_str(),(folder+L"\\moved away.exe").c_str())&&CopyFileW(install::modulePath().c_str(),program.c_str(),TRUE),"put another file in its place");SetEvent(replaced.get());});
  check(code==7,"a file in the place of the running one was taken");++checks;
}
// --no-window: without the stand-in client, whose process has a window (never shown), on a PC that somebody is using.
int wmain(int argc,wchar_t** argv){
  const std::wstring first=argc>1?argv[1]:L"";const bool client=first!=L"--no-window";
  if(first==L"--running-image")return runningImage(argc>2?argv[2]:nullptr);
  unsigned checks=0;bool shortNames=false;try{
  runningImages(checks,shortNames);
  // The payload-v1 placement, shortcut and request rules (throwaway trees under %TEMP%).
  check(qa::Run(),"payload contract");++checks;
  qa::Tree tree;check(tree.ready(),"tree");Roots roots;roots.qa=true;roots.programFiles=tree/L"ProgramFiles";roots.localAppData=tree/L"LocalAppData";roots.desktop=tree/L"Desktop";roots.source=tree/L"Source";
  for(const auto& path:{roots.programFiles,roots.localAppData,roots.desktop,roots.source})check(qa::makeDirectory(path),"root");
  // One fixed folder: Client\Multitap.exe with its marker; Client\1.0.5 is a leftover of an earlier layout.
  const auto current=roots.programFiles+L"\\Multitap\\Client",leftover=current+L"\\1.0.5";
  check(qa::makeDirectory(current)&&qa::writeBytes(current+L"\\Multitap.exe",qa::pattern(100,1)),"current");marker(current,L"multitap-client.json","Multitap","1.0.6");
  check(qa::makeDirectory(leftover)&&qa::writeBytes(leftover+L"\\Multitap.exe",qa::pattern(100,4)),"leftover");marker(leftover,L"multitap-client.json","Multitap","1.0.5");
  check(ownedClientTarget(current+L"\\Multitap.exe",clientShortcutRoots(roots))&&ownedClientTarget(leftover+L"\\Multitap.exe",clientShortcutRoots(roots))&&!ownedClientTarget(current+L"\\Other.exe",clientShortcutRoots(roots)),"fixed and earlier layouts owned");++checks;
  // A desktop shortcut that still starts the earlier layout's Client\1.0.5.
  const auto oldTarget=leftover+L"\\Multitap.exe";
  Shortcut old;old.path=roots.desktop+L"\\Multitap.lnk";old.boundary=current;old.target=oldTarget;old.icon=oldTarget;old.directory=leftover;
  check(WriteShortcut(old).ok,"old shortcut");const auto original=*qa::readBytes(old.path);
  check(clientShortcutPreflight(roots).empty(),"earlier marked layout preflight");++checks;
  Server channel(roots,"1.0.6");check(qa::feed(channel,"-6|shortcut-preflight-v1|client|1.0.6\n")==std::vector<std::string>{"payload-v1|ok\n"},"native preflight protocol");++checks;
  check(qa::feed(channel,"-6|shortcut-v1|client|1.0.6\n")==std::vector<std::string>{"payload-v1|ok\n"},"earlier shortcut upgrade");check(sameText(qa::readLink(old.path)->target,current+L"\\Multitap.exe"),"new target");++checks;
  check(qa::feed(channel,"-6|shortcut-restore-v1|client\n")==std::vector<std::string>{"payload-v1|ok\n"}&&*qa::readBytes(old.path)==original,"exact rollback");++checks;
  // The Start menu: refused without a folder for it, written beside the desktop's, and no rollback of its own.
  check(qa::feed(channel,"-6|start-menu-v1|client|1.0.6\n")==std::vector<std::string>{"payload-v1|error|shortcut_unavailable\n"},"a Start menu that is not known refused");++checks;
  roots.startMenu=tree/L"StartMenu";roots.publicDesktop=tree/L"PublicDesktop";check(qa::makeDirectory(roots.startMenu)&&qa::makeDirectory(roots.publicDesktop),"menu folders");
  const auto menuLink=roots.startMenu+L"\\Multitap.lnk",everyones=roots.publicDesktop+L"\\Multitap.lnk";
  {Server menu(roots,"1.0.6");check(qa::feed(menu,"-6|start-menu-v1|client|1.0.6\n")==std::vector<std::string>{"payload-v1|ok\n"}&&sameText(qa::readLink(menuLink)->target,current+L"\\Multitap.exe")&&*qa::readBytes(old.path)==original,"the Start menu entry");++checks;
   check(qa::feed(menu,"-6|start-menu-v1|client|1.0.6\n")==std::vector<std::string>{"payload-v1|ok\n"}&&qa::feed(menu,"-6|shortcut-restore-v1|client\n")==std::vector<std::string>{"payload-v1|error|shortcut_restore_unavailable\n"},"written again by an update; it is not what a rollback puts back");++checks;}
  // Installed with another account's approval: the icon is on everyone's desktop.
  roots.ownDesktop=roots.desktop;
  const std::vector<std::string> onEveryones{"payload-v1|icon|public|approved_by_another_account\n"};
  {Roots shared=roots;placeIcon(shared,false);check(shared.desktop==roots.ownDesktop&&shared.icon.empty(),"approved by the person at the screen: their own desktop");++checks;
   placeIcon(shared,true);check(shared.desktop==roots.publicDesktop,"approved by another account: everyone's desktop");++checks;
   install::removeOwnIcon(shared);check(plainFile(old.path),"the own icon stays while there is none on everyone's desktop");++checks;
   Server channelShared(shared,"1.0.6");check(clientShortcutPreflight(shared).empty()&&qa::feed(channelShared,"-6|shortcut-v1|client|1.0.6\n")==onEveryones&&plainFile(everyones),"the icon on everyone's desktop");++checks;
   Roots later=roots;placeIcon(later,false);check(later.desktop==roots.publicDesktop,"an update keeps the icon on everyone's desktop");++checks;
   install::removeOwnIcon(roots);check(plainFile(old.path),"an icon of the own desktop is not removed for being there");++checks;
   install::removeOwnIcon(later);check(!plainFile(old.path)&&plainFile(everyones),"one icon is left, on everyone's desktop");++checks;
   check(qa::writeBytes(old.path,original),"the icon again on the own desktop, for the checks below and the removal");
   // Another program's icon of this name on everyone's desktop.
   const auto foreign=tree/L"Foreign";check(qa::makeDirectory(foreign)&&qa::writeBytes(foreign+L"\\Multitap.exe",qa::pattern(100,5))&&DeleteFileW(everyones.c_str()),"foreign program");
   Shortcut other;other.path=everyones;other.boundary=foreign;other.target=foreign+L"\\Multitap.exe";other.icon=other.target;other.directory=foreign;check(WriteShortcut(other).ok,"foreign icon");const auto bytes=*qa::readBytes(everyones);
   Roots kept=roots;placeIcon(kept,true);check(kept.desktop==roots.ownDesktop&&clientShortcutPreflight(kept).empty()&&*qa::readBytes(everyones)==bytes,"another program's icon is left alone and stops nothing");++checks;
   check(DeleteFileW(everyones.c_str()),"foreign icon removed");check(qa::feed(channelShared,"-6|shortcut-v1|client|1.0.6\n")==onEveryones,"the icon on everyone's desktop for the removal");}
  marker(leftover,L"multitap-client.json","OtherProduct","1.0.5");check(!clientShortcutPreflight(roots).empty()&&*qa::readBytes(old.path)==original,"foreign marker refused");++checks;
  marker(leftover,L"multitap-client.json","Multitap","1.0.4");check(!clientShortcutPreflight(roots).empty(),"wrong version refused");++checks;
  marker(leftover,L"multitap-client.json","Multitap","1.0.5");
  check(!clientOwnershipText("garbage {\"product\":\"Multitap\",\"version\":\"1.0.5\"}","Multitap","1.0.5")&&!clientOwnershipText("{\"product\":\"Multitap\",\"product\":\"Other\",\"version\":\"1.0.5\"}","Multitap","1.0.5"),"ambiguous marker refused");++checks;
  const auto hardlink=leftover+L"\\alias.exe";check(CreateHardLinkW(hardlink.c_str(),oldTarget.c_str(),nullptr)!=FALSE,"hardlink");check(!clientShortcutPreflight(roots).empty(),"hardlinked old executable refused");check(DeleteFileW(hardlink.c_str()),"remove fixture hardlink");++checks;
  const auto perUser=roots.localAppData+L"\\Multitap\\Client",outside=tree/L"Outside",linked=perUser+L"\\1.0.4";check(qa::makeDirectory(perUser)&&qa::makeDirectory(outside)&&qa::writeBytes(outside+L"\\Multitap.exe",qa::pattern(100,3)),"outside");marker(outside,L"multitap-client.json","Multitap","1.0.4");check(qa::makeJunction(linked,outside),"junction");check(!ownedClientTarget(linked+L"\\Multitap.exe",clientShortcutRoots(roots)),"junction target refused");++checks;
  const auto alias=roots.desktop+L"\\alias.lnk";check(CreateHardLinkW(alias.c_str(),old.path.c_str(),nullptr),"link hardlink");check(!clientShortcutPreflight(roots).empty(),"hardlinked shortcut refused");check(DeleteFileW(alias.c_str()),"remove link hardlink");++checks;
  check(DeleteFileW(old.path.c_str()),"remove fixture shortcut");
  cloudDesktop(roots,tree,checks);
  desktops(roots,tree,checks);
  updates(roots,tree,checks);
  const auto setup=roots.source+L"\\Setup.exe";check(qa::writeBytes(setup,qa::pattern(200,7)),"setup");
  {auto actual=install::verifiedFile(install::modulePath(),false);install::verifyMappedModule(actual.get());auto fake=install::verifiedFile(setup,false);refused([&]{install::verifyMappedModule(fake.get());},"on-disk replacement cannot become the native uninstaller");++checks;}
  refused([&]{install::verifyRemovalWorker(roots,GetCurrentProcess(),nullptr);},"untrusted child path/parent cannot trigger removal");++checks;
  install::Registration reg{HKEY_CURRENT_USER,L"SOFTWARE\\Multitap-QA-"+randomTag(),true};
  struct Cleanup{install::Registration& reg;~Cleanup(){RegDeleteTreeW(reg.hive,reg.key.c_str());}}cleanup{reg};
  {const auto foreign=install::rootPath(roots)+L"\\Uninstall.exe";const auto bytes=qa::pattern(20,73);check(qa::writeBytes(foreign,bytes),"foreign remover fixture");refused([&]{install::registerInstalled(roots,"1.0.6",setup,reg);},"unregistered existing maintenance executable refused");check(*qa::readBytes(foreign)==bytes&&DeleteFileW(foreign.c_str()),"foreign remover preserved");++checks;}
  install::registerInstalled(roots,"1.0.6",setup,reg);
  auto plan=install::preflight(roots,reg,"1.0.6");check(plan.versions.size()==1&&plan.versions[0]==L"1.0.5","registered fixed install and the leftover version folder");++checks;
  {install::Key key;check(RegOpenKeyExW(reg.hive,reg.key.c_str(),0,KEY_READ|KEY_WRITE,&key.value)==ERROR_SUCCESS,"open key");check(install::registryText(key.value,L"DisplayName")==L"Multitap"&&install::registryText(key.value,L"UninstallString")==L"\""+install::rootPath(roots)+L"\\Uninstall.exe\" --uninstall","ARP display and native command");install::registryText(key.value,L"MultitapProduct",L"foreign");}
  refused([&]{install::registerInstalled(roots,"1.0.6",setup,reg);},"foreign ARP replacement refused");++checks;
  {install::Key key;check(RegOpenKeyExW(reg.hive,reg.key.c_str(),0,KEY_READ|KEY_WRITE,&key.value)==ERROR_SUCCESS,"reopen key");install::registryText(key.value,L"MultitapProduct",L"client");}
  refused([&]{install::preflight(roots,reg,"1.0.5");},"stale uninstaller version refused");++checks;
  {const auto uninstaller=install::rootPath(roots)+L"\\Uninstall.exe";const auto originalBytes=*qa::readBytes(uninstaller);check(qa::writeBytes(setup,qa::pattern(300,71)),"next setup");refused([&]{install::registerInstalled(roots,"1.0.6",setup,reg,[]{throw Failure{"injected_registry_failure"};});},"registration failure refused");check(*qa::readBytes(uninstaller)==originalBytes&&install::preflight(roots,reg,"1.0.6").uninstaller==plan.uninstaller,"registration failure restores exact prior binary and ARP");++checks;}
  const auto personal=perUser+L"\\settings.json",unknown=roots.programFiles+L"\\Multitap\\UserNotes";check(qa::writeBytes(personal,qa::pattern(20,8))&&qa::makeDirectory(unknown)&&qa::writeBytes(unknown+L"\\keep.txt",qa::pattern(10,9)),"preserved fixtures");const auto profile=*qa::readBytes(personal);
  {Handle busy(CreateFileW((current+L"\\Multitap.exe").c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr));check(bool(busy),"busy file fixture");refused([&]{install::removeInstalled(roots,reg,plan);},"locked file fails before any version deletion");check(plainFile(current+L"\\multitap-client.json")&&plainFile(current+L"\\Multitap.exe"),"busy refusal preserves installation");++checks;}
  install::removeInstalled(roots,reg,plan);check(!plainFile(current+L"\\Multitap.exe")&&!plainFile(current+L"\\multitap-client.json")&&!plainFile(leftover+L"\\Multitap.exe")&&*qa::readBytes(personal)==profile&&plainFile(unknown+L"\\keep.txt"),"only the owned Client removed; profile and unknown folders preserved");++checks;
  check(GetFileAttributesW(menuLink.c_str())==INVALID_FILE_ATTRIBUTES&&GetFileAttributesW(everyones.c_str())==INVALID_FILE_ATTRIBUTES,"the Start menu entry and the icon on everyone's desktop removed too");++checks;
  install::Key absent;check(RegOpenKeyExW(reg.hive,reg.key.c_str(),0,KEY_READ,&absent.value)==ERROR_FILE_NOT_FOUND,"ARP removed");++checks;
  {const auto directory=install::rootPath(roots);check(qa::writeBytes(directory+L"\\Multitap.exe",qa::pattern(100,83)),"unregister failure fixture");marker(directory,L"multitap-client.json","Multitap","1.0.7");install::registerInstalled(roots,"1.0.7",setup,reg);const auto retryPlan=install::preflight(roots,reg,"1.0.7");refused([&]{install::removeInstalled(roots,reg,retryPlan,[]{throw Failure{"injected_registry_delete_failure"};});},"unregister failure is explicit partial removal");check(install::fileDigest(install::rootPath(roots)+L"\\Uninstall.exe",false)==retryPlan.uninstaller,"failed unregister restores exact verified native remover");install::checkRegistration(reg,roots,true);check(*qa::readBytes(personal)==profile,"unregister failure preserves profile");++checks;}
  if(client)politeClose(checks);
  std::cout<<"{\"kind\":\"native-client-installation\",\"checks\":"<<checks<<",\"standInClient\":"<<(client?"true":"false")<<",\"shortNames\":"<<(shortNames?"true":"false")<<",\"realProductPathsTouched\":false,\"realServicesTouched\":false,\"isolatedHKCUOnly\":true}\n";return 0;
}catch(const Failure& f){std::cerr<<f.code<<'\n';return 1;}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
