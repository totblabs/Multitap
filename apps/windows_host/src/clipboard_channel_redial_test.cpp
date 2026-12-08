// clipboard-redial-v1 through the actual WinHTTP channel (clipboard_channel.hpp): ClipboardChannel against a
// fake broker on 127.0.0.1 over plain HTTP (the Host's consented http origin). The broker answers /healthz as a
// broker does and each clipboard dial as the script says; the test reads when the next dial comes.
//   503, 401 and 409 are "not now": dialled again after 1, 2 and 4 seconds;
//   a pair that got ready and lost its transport at once does not start the count again;
//   a failed probe of the plain-HTTP server is "not now" too, and the fourth delay is 15 seconds;
//   a pair that stayed ready for ten seconds starts the count again (1 second);
//   the relay's own "not now" (clipboard_unavailable, in its message and its close frame) is dialled again;
//   403 is final: nothing is dialled after it;
//   a probe answered by a gateway's "not now" (503) is probed again, and one answered by anything else (500) is final.
// The delays are the product's, so the test takes about a minute and a half. Loopback only: no real broker, TLS trust,
// clipboard, display or device. ClipboardReconnect alone is covered by clipboard_reconnect_test.cpp.
#include <winsock2.h>  // before windows.h
#include "clipboard_channel.hpp"
#include <cctype>
#include <iostream>
#include <vector>
#include <wincrypt.h>
#pragma comment(lib,"ws2_32.lib")
namespace {
unsigned checks=0;
void require(bool ok,const std::string& reason){++checks;if(!ok)throw std::runtime_error(reason);}
constexpr const char* testSession="12345678-1234-4234-8234-123456789abc";
struct FakeBroker {
  enum class Kind{none,health,clipboard,other};
  struct Call{Kind kind=Kind::none;SOCKET peer=INVALID_SOCKET;std::string request;ULONGLONG at=0;};
  SOCKET listener=INVALID_SOCKET;uint16_t port=0;
  FakeBroker(){WSADATA data{};require(!WSAStartup(MAKEWORD(2,2),&data),"Winsock");listener=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);sockaddr_in address{};address.sin_family=AF_INET;address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    int length=sizeof(address);require(listener!=INVALID_SOCKET&&!bind(listener,reinterpret_cast<sockaddr*>(&address),sizeof(address))&&!listen(listener,8)&&!getsockname(listener,reinterpret_cast<sockaddr*>(&address),&length),"Fake broker listen");port=ntohs(address.sin_port);}
  ~FakeBroker(){closesocket(listener);WSACleanup();}
  std::string origin()const{return "http://127.0.0.1:"+std::to_string(port);}
  static bool readable(SOCKET socket,ULONGLONG ms){fd_set set;FD_ZERO(&set);FD_SET(socket,&set);timeval wait{LONG(ms/1000),LONG(ms%1000)*1000};return select(0,&set,nullptr,nullptr,&wait)==1;}
  static void write(SOCKET socket,const std::string& bytes){require(send(socket,bytes.data(),int(bytes.size()),0)==int(bytes.size()),"Fake broker write");}
  static std::string header(const std::string& request,const std::string& name){
    std::string lower=request,key=name;for(auto& c:lower)c=char(tolower(static_cast<unsigned char>(c)));for(auto& c:key)c=char(tolower(static_cast<unsigned char>(c)));
    const auto at=lower.find("\r\n"+key+":");if(at==std::string::npos)return {};auto start=at+key.size()+3;while(request[start]==' ')++start;return request.substr(start,request.find("\r\n",start)-start);}
  static std::string accept(const std::string& key){
    HCRYPTPROV provider=0;HCRYPTHASH hash=0;BYTE digest[20]{};DWORD size=sizeof(digest);const auto text=key+"258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    require(CryptAcquireContextW(&provider,nullptr,nullptr,PROV_RSA_FULL,CRYPT_VERIFYCONTEXT)&&CryptCreateHash(provider,CALG_SHA1,0,0,&hash)&&CryptHashData(hash,reinterpret_cast<const BYTE*>(text.data()),DWORD(text.size()),0)&&CryptGetHashParam(hash,HP_HASHVAL,digest,&size,0),"Fake broker SHA-1");
    CryptDestroyHash(hash);CryptReleaseContext(provider,0);char encoded[64]{};DWORD length=sizeof(encoded);
    require(CryptBinaryToStringA(digest,size,CRYPT_STRING_BASE64|CRYPT_STRING_NOCRLF,encoded,&length),"Fake broker base64");return std::string(encoded,length);}
  // The next request within `ms` (its head only), or Kind::none.
  Call next(ULONGLONG ms){
    const auto until=GetTickCount64()+ms;
    for(;;){
      const auto now=GetTickCount64();if(now>=until)return {};
      if(!readable(listener,until-now))continue;
      Call call;call.peer=::accept(listener,nullptr,nullptr);if(call.peer==INVALID_SOCKET)continue;
      call.at=GetTickCount64();
      while(call.request.find("\r\n\r\n")==std::string::npos){if(!readable(call.peer,5000))break;char chunk[1024];const int got=recv(call.peer,chunk,sizeof(chunk),0);if(got<=0)break;call.request.append(chunk,size_t(got));}
      call.kind=call.request.rfind("GET /healthz ",0)==0?Kind::health:call.request.rfind("GET /api/v1/hosts/sessions/"+std::string(testSession)+"/clipboard ",0)==0?Kind::clipboard:Kind::other;
      return call;
    }
  }
  void healthy(const Call& call)const{
    const auto body="{\"service\":\"multitap-broker\",\"status\":\"ok\",\"authentication\":\"id-password\",\"media\":\"relay-v1\",\"transport\":{\"protocol\":\"broker-transport-v1\",\"publicOrigin\":\""+origin()+"\",\"scheme\":\"http\",\"allowInsecureHttp\":true,\"directTls\":false}}";
    write(call.peer,"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "+std::to_string(body.size())+"\r\nConnection: close\r\n\r\n"+body);shutdown(call.peer,SD_SEND);closesocket(call.peer);}
  static void refuse(const Call& call,unsigned status){write(call.peer,"HTTP/1.1 "+std::to_string(status)+" Refused\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");shutdown(call.peer,SD_SEND);closesocket(call.peer);}
  static void upgrade(const Call& call){write(call.peer,"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: "+accept(header(call.request,"Sec-WebSocket-Key"))+"\r\n\r\n");}
  static void text(SOCKET socket,const std::string& value){require(value.size()<126,"Fake frame size");write(socket,std::string{static_cast<char>(uint8_t(0x81)),static_cast<char>(uint8_t(value.size()))}+value);}
  static void close(SOCKET socket,unsigned code,const std::string& reason={}){
    require(reason.size()<120,"Fake close reason size");
    write(socket,std::string{static_cast<char>(uint8_t(0x88)),static_cast<char>(uint8_t(2+reason.size())),static_cast<char>(uint8_t(code>>8)),static_cast<char>(uint8_t(code&255))}+reason);}
  // A transport loss: the connection resets without a close frame.
  static void reset(SOCKET socket){linger value{1,0};setsockopt(socket,SOL_SOCKET,SO_LINGER,reinterpret_cast<const char*>(&value),sizeof(value));closesocket(socket);}
};
using Kind=FakeBroker::Kind;
}
int main(){
  try{
    FakeBroker broker;
    host::Credentials credentials;credentials.origin=host::wide(broker.origin());credentials.httpConsentOrigin=credentials.origin;credentials.token="synthetic-clipboard-redial-token-not-a-real-host";
    const auto url="ws://127.0.0.1:"+std::to_string(broker.port)+"/api/v1/hosts/sessions/"+testSession+"/clipboard";
    std::mutex mutex;std::condition_variable changed;std::vector<std::string> received;
    const auto count=[&](const std::string& type){std::lock_guard lock(mutex);unsigned n=0;for(const auto& value:received)if(host::JsonParser::parse(value).get("type").string()==type)++n;return n;};
    const auto until=[&](auto predicate){std::unique_lock lock(mutex);return changed.wait_for(lock,std::chrono::seconds(10),predicate);};
    host::ClipboardChannel channel;
    const host::ClipboardChannel::Receive receive=[&](const std::string& value){std::lock_guard lock(mutex);received.push_back(value);changed.notify_all();};
    channel.start(credentials,testSession,url,receive);
    unsigned probes=0,dials=0;ULONGLONG ended=0;
    // The next attempt: the probe of the plain-HTTP server, which must come `delay` ms after the last attempt ended
    // (0: the first, at once), then the clipboard dial with the Host's credential.
    const auto probe=[&](ULONGLONG delay,const char* what){
      auto call=broker.next(delay+8000);require(call.kind==Kind::health,std::string(what)+": no attempt came");++probes;
      if(delay){const auto waited=call.at-ended;
        require(waited+150>=delay,std::string(what)+": dialled after "+std::to_string(waited)+" ms, before its delay of "+std::to_string(delay));
        require(waited<=delay+2500,std::string(what)+": dialled after "+std::to_string(waited)+" ms, long after its delay of "+std::to_string(delay));}
      return call;};
    const auto dial=[&](ULONGLONG delay,const char* what){
      broker.healthy(probe(delay,what));
      auto call=broker.next(5000);require(call.kind==Kind::clipboard,std::string(what)+": the clipboard dial did not follow its probe");++dials;
      require(FakeBroker::header(call.request,"Authorization")=="Host "+credentials.token,std::string(what)+": the dial lost the Host credential");
      require(FakeBroker::header(call.request,"X-Multitap-Clipboard-Limits")=="2",std::string(what)+": the dial did not negotiate again");
      return call;};
    const auto refused=[&](const FakeBroker::Call& call,unsigned status){FakeBroker::refuse(call,status);ended=GetTickCount64();};
    const auto readyPairs=[&](unsigned expected,const char* what){require(until([&]{unsigned n=0;for(const auto& value:received)if(value=="{\"type\":\"clipboard.ready\"}")++n;return n==expected;}),std::string(what)+": clipboard.ready did not reach the worker");};

    // Not now, three times over: the relay as released relays answer it (401, 409) and as this one does (503).
    refused(dial(0,"first dial"),503);
    refused(dial(1000,"after 503"),401);
    // A pair that got ready and lost its transport at once: the count goes on.
    auto pair=dial(2000,"after 401");FakeBroker::upgrade(pair);FakeBroker::text(pair.peer,"{\"type\":\"clipboard.ready\"}");
    readyPairs(1,"first pair");Sleep(300);FakeBroker::reset(pair.peer);ended=GetTickCount64();
    // The probe of the plain-HTTP server fails (the connection is dropped): not now, and the steady delay begins.
    {const auto call=probe(4000,"after a pair that fell at once");FakeBroker::reset(call.peer);ended=GetTickCount64();}
    pair=dial(15000,"after a failed probe");FakeBroker::upgrade(pair);FakeBroker::text(pair.peer,"{\"type\":\"clipboard.ready\"}");
    readyPairs(2,"second pair");
    // This pair stays ready for the settling time; then a proxy closes it in the ordinary way (1001).
    Sleep(DWORD(host::ClipboardReconnect::settled.count())+400);FakeBroker::close(pair.peer,1001);ended=GetTickCount64();
    refused(dial(1000,"after a pair that lasted"),409);
    // The relay's own "not now": its message, then its close frame with the same reason.
    pair=dial(2000,"after 409");FakeBroker::upgrade(pair);
    FakeBroker::text(pair.peer,"{\"type\":\"clipboard.error\",\"reason\":\"clipboard_unavailable\"}");FakeBroker::close(pair.peer,1008,"clipboard_unavailable");ended=GetTickCount64();
    require(until([&]{for(const auto& value:received)if(value.find("clipboard_unavailable")!=std::string::npos)return true;return false;}),"The relay's end did not reach the worker");
    // Never in this session.
    refused(dial(4000,"after clipboard_unavailable"),403);
    const auto late=broker.next(ULONGLONG(host::ClipboardReconnect::steadyDelay.count())+3000);
    require(late.kind==Kind::none,"A dial followed the relay's 403");
    require(dials==7&&probes==8,"The attempts are not the seven dials and eight probes of the script");
    // Every attempt that ended told the worker once, and the worker heard nothing else.
    require(until([&]{unsigned n=0;for(const auto& value:received)if(value=="{\"type\":\"clipboard.channel.closed\"}")++n;return n==8;}),"The worker was not told of every ended attempt");
    require(count("clipboard.ready")==2&&count("clipboard.error")==1&&count("clipboard.channel.closed")==8,"The worker heard something else");
    channel.stop();
    require(broker.next(1500).kind==Kind::none,"A stopped channel dialled");
    // A channel started again (as a new session starts it) has its count from the start. Its probe is answered by a
    // gateway's "not now": probed again after a second. Then by something that is not this server: the channel ends.
    {std::lock_guard lock(mutex);received.clear();}
    channel.start(credentials,testSession,url,receive);
    {const auto call=probe(0,"second channel");FakeBroker::refuse(call,503);ended=GetTickCount64();}
    {const auto call=probe(1000,"after a probe answered 503");FakeBroker::refuse(call,500);ended=GetTickCount64();}
    require(broker.next(6000).kind==Kind::none,"An attempt followed a probe answered 500");
    require(until([&]{return received.size()==2;})&&count("clipboard.channel.closed")==2,"The worker was not told of the two probes that failed");
    channel.stop();
    std::cout<<"{\"kind\":\"host-clipboard-channel-redial\",\"checks\":"<<checks<<",\"dials\":"<<dials<<",\"probes\":"<<probes<<"}\n";
    return 0;
  }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
