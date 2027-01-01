#pragma once
#include "operational_log.hpp"
#include "host_text.hpp"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <setupapi.h>
#include <devguid.h>
#include <powrprof.h>
#include <reason.h>
#include <bcrypt.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#ifdef _MSC_VER
#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "powrprof.lib")
#pragma comment(lib, "wtsapi32.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "advapi32.lib")
#endif

// Physical PC power (pc-power-v1, server/src/pc-power.mjs): power management
// for a physical PC too. The service announces 종료 and 다시 시작 and the
// PC's wired adapters for Wake-on-LAN, then answers each broker request with
// accepted or a fixed refusal code. Windows is asked for an ordinary shutdown:
// never SHUTDOWN_FORCE_OTHERS or any other flag that closes applications
// without asking. Adapter and BIOS settings are only read, never changed.
namespace host {
inline constexpr const char* hostPowerProtocol = "pc-power-v1";

// name: Windows' adapter name (its GUID, lower case), for this file only; never sent.
struct WakeAdapter { std::string mac; std::optional<bool> wakeEnabled, magicPacket; std::string name; };

// wake-relay-v1 (server/src/pc-power.mjs): a broker that cannot broadcast on a PC's network (a Docker install
// sits on its own bridge) asks a Host on that network to send the Wake-on-LAN packet. A network is named by a
// key that every Host computes alike and that tells nothing by itself: the first 32 hex digits of
// SHA-256("wake-relay-v1\n<network>/<prefix>\n<gateway MAC>"). Two machines share a key only when they sit on
// the same IPv4 network behind the same gateway. The gateway's address comes from Windows' neighbour table
// (nothing is asked on the wire) and is neither sent nor recorded.
inline constexpr const char* wakeRelayProtocol = "wake-relay-v1";
using Ipv4 = std::array<uint8_t, 4>;
using Mac = std::array<uint8_t, 6>;
// adapter: Windows' adapter name as in WakeAdapter::name. broadcast: the network's own broadcast address.
// mac: that adapter's own address as WakeAdapter::mac writes one (for this file only; never sent).
struct RelayNetwork { std::string key, adapter; Ipv4 address{}, broadcast{}; std::string mac; };
// What the hello tells: the networks this Host can send on, and those of its own wake adapters.
struct WakeRelay { std::vector<std::string> networks, own; bool operator==(const WakeRelay&) const = default; };
// Append only: the index is hostAction 288's error number (server/admin/js/labels.js).
inline const std::array<const char*, 5> wakeRelayCodes{"", "invalid_request", "networks_unavailable", "no_network", "send_failed"};

inline std::string wakeRelayKey(const Ipv4& address, unsigned prefix, const Mac& gateway) {
  if (prefix < 8 || prefix > 30) return {};
  const uint32_t mask = ~uint32_t(0) << (32 - prefix), network = (uint32_t(address[0]) << 24 | uint32_t(address[1]) << 16 | uint32_t(address[2]) << 8 | uint32_t(address[3])) & mask;
  char text[96]{};
  const int length = std::snprintf(text, sizeof(text), "%s\n%u.%u.%u.%u/%u\n%02X:%02X:%02X:%02X:%02X:%02X", wakeRelayProtocol, unsigned(network >> 24), unsigned(network >> 16 & 255), unsigned(network >> 8 & 255), unsigned(network & 255), prefix,
    unsigned(gateway[0]), unsigned(gateway[1]), unsigned(gateway[2]), unsigned(gateway[3]), unsigned(gateway[4]), unsigned(gateway[5]));
  if (length <= 0 || size_t(length) >= sizeof(text)) return {};
  BCRYPT_ALG_HANDLE algorithm = nullptr; BCRYPT_HASH_HANDLE hash = nullptr; std::array<UCHAR, 32> digest{};
  if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return {};
  NTSTATUS status = BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0);
  if (status >= 0) status = BCryptHashData(hash, reinterpret_cast<PUCHAR>(text), ULONG(length), 0);
  if (status >= 0) status = BCryptFinishHash(hash, digest.data(), ULONG(digest.size()), 0);
  if (hash) BCryptDestroyHash(hash);
  BCryptCloseAlgorithmProvider(algorithm, 0);
  if (status < 0) return {};
  std::string key; constexpr char digits[] = "0123456789abcdef";
  for (size_t i = 0; i < 16; ++i) { key += digits[digest[i] >> 4]; key += digits[digest[i] & 15]; }
  return key;
}
inline bool wakeRelayKeyValid(const std::string& key) { return key.size() == 32 && key.find_first_not_of("0123456789abcdef") == std::string::npos; }
// At most eight keys each, every one once. own: the networks of the adapters that can wake this machine, and of
// an adapter that carries such an adapter's address: a virtual switch, a bridge or a team takes the wired
// adapter's address together with its IPv4 configuration, and the wake packet is addressed to that address.
inline WakeRelay wakeRelayOf(const std::vector<RelayNetwork>& networks, const std::optional<std::vector<WakeAdapter>>& adapters) {
  WakeRelay relay;
  const auto add = [](std::vector<std::string>& list, const std::string& key) { if (list.size() < 8 && std::find(list.begin(), list.end(), key) == list.end()) list.push_back(key); };
  for (const auto& network : networks) {
    if (!wakeRelayKeyValid(network.key)) continue;
    add(relay.networks, network.key);
    if (adapters) for (const auto& adapter : *adapters) if ((!network.adapter.empty() && adapter.name == network.adapter) || (!network.mac.empty() && adapter.mac == network.mac)) add(relay.own, network.key);
  }
  return relay;
}
// The Wake-on-LAN packet: six FF bytes, then the address sixteen times.
inline std::array<uint8_t, 102> wakeMagicPacket(const Mac& mac) {
  std::array<uint8_t, 102> packet{}; std::fill(packet.begin(), packet.begin() + 6, uint8_t(0xff));
  for (size_t i = 0; i < 16; ++i) std::copy(mac.begin(), mac.end(), packet.begin() + 6 + i * 6);
  return packet;
}
// "AA:BB:CC:DD:EE:FF" as the broker writes one (upper case, colons): one adapter's own address, or nothing.
inline std::optional<Mac> wakeMac(const std::string& text) {
  if (text.size() != 17) return std::nullopt;
  Mac mac{}; bool any = false;
  for (size_t i = 0; i < 6; ++i) {
    const auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
    const int high = digit(text[i * 3]), low = digit(text[i * 3 + 1]);
    if (high < 0 || low < 0 || (i < 5 && text[i * 3 + 2] != ':')) return std::nullopt;
    mac[i] = uint8_t(high << 4 | low); any = any || mac[i] != 0;
  }
  if (!any || (mac[0] & 1)) return std::nullopt;  // All zero, or a group address: never one adapter.
  return mac;
}

// Append only: the index is hostAction 281's error number (server/admin/js/labels.js).
inline const std::array<const char*, 7> hostPowerCodes{"", "invalid_request", "shutdown_in_progress", "privilege_unavailable", "other_users_signed_in", "machine_locked", "shutdown_failed"};

// Windows' answer to InitiateShutdownW (or to enabling the privilege) as a fixed code; "" is accepted.
inline const char* hostPowerRefusal(DWORD error) {
  switch (error) {
    case ERROR_SUCCESS: return "";
    case ERROR_ACCESS_DENIED: case ERROR_PRIVILEGE_NOT_HELD: case ERROR_NOT_ALL_ASSIGNED: return "privilege_unavailable";
    case ERROR_SHUTDOWN_IN_PROGRESS: case ERROR_SHUTDOWN_IS_SCHEDULED: return "shutdown_in_progress";
    case ERROR_SHUTDOWN_USERS_LOGGED_ON: return "other_users_signed_in";
    case ERROR_MACHINE_LOCKED: return "machine_locked";
    default: return "shutdown_failed";
  }
}

// host-awake-v1 (server/src/pc-power.mjs): "절전하지 않기". While the choice is on, the service asks Windows not
// to put this computer to sleep by itself: one power request, as a program that plays a film makes one. The
// person at the PC can still put it to sleep, its screen turns off as before, and no Windows setting is changed
// (the request is gone with the service; `powercfg /requests` lists it). Windows itself drops such a request on
// a notebook that runs on its battery with the lid closed or the screen off for a while: this is for a PC on mains. Off until somebody turns it on from an
// app. The choice is kept in the Host's private folder and holds from the service's start, whether a broker is
// connected or not: a PC that cannot be woken over its network has to stay on to be reached at all. Host settings
// shows the choice and changes it at the PC itself (settings_rpc.hpp keepAwakeRpc writes the file and tells the
// service to read it again), so a PC whose server is gone is not kept awake with nothing to turn it off.
// hostAction 289: stage 1 an app turned it on, 0 off, 2 taken at the service's start, 3 turned on in Host settings,
// 4 turned off there; error = the index of hostAwakeCodes.
inline constexpr const char* hostAwakeProtocol = "host-awake-v1";
// Append only: the index is hostAction 289's error number (server/admin/js/labels.js).
inline const std::array<const char*, 4> hostAwakeCodes{"", "invalid_request", "request_failed", "save_failed"};
// What the file holds: exactly one of these two lines.
inline std::string hostAwakeBytes(bool on) { return on ? "{\"awake\":true}" : "{\"awake\":false}"; }
inline std::optional<bool> hostAwakeParse(const std::string& bytes) {
  if (bytes == hostAwakeBytes(true)) return true;
  if (bytes == hostAwakeBytes(false)) return false;
  return std::nullopt;
}
struct HostAwakeAccess {
  // Asks Windows (true) or takes the request back (false); false when Windows refused.
  std::function<bool(bool on)> request;
  // The saved choice, or nothing. Saving throws when the file was not written.
  std::function<std::optional<bool>()> load;
  std::function<void(bool on)> save;
};
class HostAwake {
 public:
  explicit HostAwake(HostAwakeAccess access) : access_(std::move(access)) {}
  // The service's start: the saved choice, asked of Windows (hostAction 289 stage 2 when it is on).
  void start() {
    std::lock_guard lock(mutex_);
    std::optional<bool> saved;
    try { if (access_.load) saved = access_.load(); } catch (...) { saved.reset(); }
    chosen_ = saved.value_or(false);
    hold();
    if (chosen_) recordHostEvent("hostAction", {{"action", 289}, {"stage", 2}, {"error", held_ ? 0 : 2}, {"ok", held_}});
  }
  // Host settings wrote the file and told the service (control 129): the saved choice is taken as at the start.
  // A file that cannot be read now, or says what is chosen already, changes nothing.
  void reload() {
    std::lock_guard lock(mutex_);
    std::optional<bool> saved;
    try { if (access_.load) saved = access_.load(); } catch (...) { saved.reset(); }
    if (!saved || *saved == chosen_) { hold(); return; }
    chosen_ = *saved; hold();
    recordHostEvent("hostAction", {{"action", 289}, {"stage", chosen_ ? 3 : 4}, {"error", held_ == chosen_ ? 0 : 2}, {"ok", held_ == chosen_}});
  }
  // Whether Windows holds the request now. A choice Windows refused earlier is asked again here (every hello, and
  // every look of HostPower's watcher).
  bool active() { std::lock_guard lock(mutex_); hold(); return held_; }
  // "" when the choice holds now; otherwise a fixed code, and the choice is the one it was.
  const char* set(bool on) {
    std::lock_guard lock(mutex_);
    const bool before = chosen_;
    chosen_ = on; hold();
    if (held_ != on) { chosen_ = before; hold(); return "request_failed"; }
    // Written unless the file says so already (off with no file at all is off). The file, not what this process
    // chose before: Host settings writes it too, and a service that was not told of that holds the older choice.
    std::optional<bool> saved;
    try { if (access_.load) saved = access_.load(); } catch (...) { saved.reset(); }
    if (saved.value_or(false) != on) {
      try { if (!access_.save) throw std::runtime_error("host_awake_store_missing"); access_.save(on); }
      catch (...) { chosen_ = before; hold(); return "save_failed"; }
    }
    return "";
  }

 private:
  // Makes what Windows holds the choice. Windows counts requests: one is made once and taken back once.
  void hold() {
    if (held_ == chosen_) return;
    bool done = false;
    try { done = access_.request && access_.request(chosen_); } catch (...) { done = false; }
    if (done) held_ = chosen_;
  }
  HostAwakeAccess access_; std::mutex mutex_; bool chosen_ = false, held_ = false;
};

// pc-power-force-v1 (server/src/pc-power.mjs): the restart or shutdown of a locked PC. Windows takes no ordinary
// request while its screen is locked (ERROR_MACHINE_LOCKED), and a local PC has no Proxmox console to unlock it
// with: from afar it could be neither used nor restarted. The person is told so and asked once more, that unsaved
// work is lost; only then does the request come with force. Even then Windows is asked the ordinary way first, and
// told to close the programs only when it says again that it is locked: a PC that somebody unlocked meanwhile
// is never forced, and another refusal stays what it is.
inline constexpr char hostPowerForceProtocol[] = "pc-power-force-v1";
// lock-stream-v1 (lock_stream.hpp), told here because this is the first message a broker reads field by field: this Host
// streams the lock screen of a session that the broker marks with the same name.
inline constexpr char lockStreamProtocol[] = "lock-stream-v1";

struct HostPowerEnvironment {
  // Asks Windows to restart (true) or shut down (false); returns its Win32 answer. force: close the programs of
  // the locked session without asking them.
  std::function<DWORD(bool restart, bool force)> shutdown;
  std::function<std::vector<WakeAdapter>()> adapters;
  // wake-relay-v1: this machine's networks now, and the packets for these addresses sent on one of them
  // (returns how many the network took).
  std::function<std::vector<RelayNetwork>()> networks;
  std::function<int(const RelayNetwork&, const std::vector<Mac>&)> broadcast;
  // host-awake-v1 (HostAwake above): whether Windows holds the request now, and a changed choice ("" or a fixed code).
  std::function<bool()> awake;
  std::function<const char*(bool on)> setAwake;
};

inline std::string hostPowerHello(const std::optional<std::vector<WakeAdapter>>& adapters, const std::optional<WakeRelay>& relay = std::nullopt, const std::optional<bool>& awake = std::nullopt) {
  const auto flag = [](const std::optional<bool>& value) { return value ? (*value ? "true" : "false") : "null"; };
  // The force and lockStreamProtocol fields are ones a released broker does not read.
  std::string message = std::string("{\"type\":\"host.power.hello\",\"protocol\":\"") + hostPowerProtocol + "\",\"actions\":[\"shutdown\",\"reboot\"],\"force\":\"" + hostPowerForceProtocol + "\",\"lockStreamProtocol\":\"" + lockStreamProtocol + '"';
  // No list when the adapters could not be read: the broker keeps the last one.
  if (adapters) {
    message += ",\"wake\":[";
    for (size_t i = 0; i < adapters->size() && i < 8; ++i) {
      const auto& adapter = (*adapters)[i];
      message += std::string(i ? "," : "") + "{\"mac\":" + jsonQuote(adapter.mac) + ",\"wakeEnabled\":" + flag(adapter.wakeEnabled) + ",\"magicPacket\":" + flag(adapter.magicPacket) + '}';
    }
    message += ']';
  }
  // wake-relay-v1, beside the list and never inside it: a released broker reads only the fields it knows here,
  // but refuses a wake entry with a key it does not know. Left out when the networks could not be read.
  if (relay) {
    const auto list = [](const std::vector<std::string>& keys) { std::string text = "["; for (size_t i = 0; i < keys.size(); ++i) text += std::string(i ? "," : "") + jsonQuote(keys[i]); return text + ']'; };
    message += std::string(",\"relay\":{\"protocol\":\"") + wakeRelayProtocol + "\",\"networks\":" + list(relay->networks) + ",\"own\":" + list(relay->own) + '}';
  }
  // host-awake-v1, only from a Host that can keep its machine awake: what holds now.
  if (awake) message += std::string(",\"awake\":{\"protocol\":\"") + hostAwakeProtocol + "\",\"enabled\":" + (*awake ? "true" : "false") + '}';
  return message + '}';
}

class HostPower {
 public:
  using Send = std::function<void(const std::string&)>;
  // watch: how often the networks are looked at again once a broker reads them (wake-relay-v1).
  HostPower(HostPowerEnvironment environment, Send send, std::chrono::milliseconds watch = std::chrono::seconds(10)) : environment_(std::move(environment)), send_(std::move(send)), watch_(watch) {}
  ~HostPower() { stop(); }
  HostPower(const HostPower&) = delete;
  HostPower& operator=(const HostPower&) = delete;
  // Ends the watcher (the owner calls this before what the watcher sends through goes away). Final.
  void stop() {
    { std::lock_guard lock(relayMutex_); stopping_ = true; }
    watchWake_.notify_all();
    if (watcher_.joinable()) watcher_.join();
  }
  // First power message of every channel (after host.update.hello).
  std::string hello() {
    std::optional<std::vector<WakeAdapter>> adapters;
    try { if (environment_.adapters) adapters = environment_.adapters(); } catch (...) { adapters.reset(); }
    auto relay = readRelay(adapters);
    // Networks that could not be read now are told as none: the broker answers, and the watcher tells them
    // once they can be read. (A Host that leaves the field out is one from before wake-relay-v1 to the broker.)
    if (!relay && environment_.networks) relay = WakeRelay{};
    const auto awake = readAwake();
    std::lock_guard lock(relayMutex_);
    adapters_ = adapters; relay_ = relay; awakeTold_ = awake; told_ = true; ready_ = false; ++channel_;
    return hostPowerHello(adapters_, relay_, awake);
  }
  // host.wake.ready: this channel's broker read the relay networks. Only such a broker is told again: one from
  // before pc-power-v1 takes a hello in the middle of a session for a broken control message and drops the Host.
  // From then on a thread of its own looks at the networks (the read asks Windows for every adapter, which must
  // not hold the thread that sends the stream's messages).
  void ready() {
    std::lock_guard lock(relayMutex_);
    ready_ = told_;
    if (ready_ && !stopping_ && !watcher_.joinable() && watch_.count() > 0) watcher_ = std::thread([this] { watch(); });
  }
  // The hello once more when this machine's networks are no longer the ones it told (a cable moved, an address
  // renewed, or Windows did not know the gateway yet at the first hello), or when what it holds of 절전하지 않기
  // is no longer what it told (changed in Host settings, or a choice Windows refused before and takes now).
  // Networks that cannot be read now change nothing, and neither does a look that a new channel's hello overtook.
  std::optional<std::string> again() { return look(false); }
  // host.wake.request {requestId, macs, networks}: the packets for these addresses on each of this machine's
  // networks the broker named. Always answered: how many packets the network took, and a fixed code when none.
  void wake(const Json& message) {
    const auto id = message.get("requestId").string();
    if (id.size() != 36 || id.find_first_not_of("0123456789abcdef-") != std::string::npos) return;  // Nothing correlatable to answer.
    std::vector<Mac> macs; std::vector<std::string> keys; bool valid = true;
    const auto* macList = std::get_if<Json::Array>(&message.get("macs").value);
    const auto* keyList = std::get_if<Json::Array>(&message.get("networks").value);
    if (!macList || macList->empty() || macList->size() > 8 || !keyList || keyList->empty() || keyList->size() > 8) valid = false;
    if (valid) for (const auto& entry : *macList) { const auto mac = wakeMac(entry.string()); if (!mac) { valid = false; break; } macs.push_back(*mac); }
    if (valid) for (const auto& entry : *keyList) { if (!wakeRelayKeyValid(entry.string())) { valid = false; break; } keys.push_back(entry.string()); }
    int sent = 0; std::string code;
    if (!valid) code = "invalid_request";
    else {
      std::optional<std::vector<RelayNetwork>> networks;
      try { if (environment_.networks) networks = environment_.networks(); } catch (...) { networks.reset(); }
      if (!networks) code = "networks_unavailable";
      else {
        bool matched = false; std::vector<std::string> used;
        for (const auto& network : *networks) {
          // One send for each network: two addresses of one adapter in the same network share a key.
          if (std::find(keys.begin(), keys.end(), network.key) == keys.end() || std::find(used.begin(), used.end(), network.key) != used.end()) continue;
          matched = true; used.push_back(network.key);
          try { if (environment_.broadcast) sent += std::max(0, environment_.broadcast(network, macs)); } catch (...) { }
        }
        if (!sent) code = matched ? "send_failed" : "no_network";
      }
    }
    uint32_t index = 0;
    for (size_t i = 0; i < wakeRelayCodes.size(); ++i) if (code == wakeRelayCodes[i]) index = uint32_t(i);
    recordHostEvent("hostAction", {{"action", 288}, {"stage", uint32_t(std::min(sent, 999))}, {"error", index}, {"ok", sent > 0}});
    try { send_("{\"type\":\"host.wake.result\",\"requestId\":" + jsonQuote(id) + ",\"sent\":" + std::to_string(sent) + ",\"code\":" + jsonQuote(code) + '}'); } catch (...) { }
  }
  // host.awake.set {requestId, enabled} (host-awake-v1): always answered with what holds now, and with a fixed
  // code when that is not what was asked. Only a true or a false is a choice.
  void awake(const Json& message) {
    const auto id = message.get("requestId").string();
    if (id.size() != 36 || id.find_first_not_of("0123456789abcdef-") != std::string::npos) return;  // Nothing correlatable to answer.
    const auto* wanted = std::get_if<bool>(&message.get("enabled").value);
    std::string code;
    if (!wanted || !environment_.awake || !environment_.setAwake) code = "invalid_request";
    else { try { code = environment_.setAwake(*wanted); } catch (...) { code = "request_failed"; } }
    uint32_t index = 0;
    for (size_t i = 0; i < hostAwakeCodes.size(); ++i) if (code == hostAwakeCodes[i]) index = uint32_t(i);
    recordHostEvent("hostAction", {{"action", 289}, {"stage", wanted && *wanted ? 1 : 0}, {"error", index}, {"ok", code.empty()}});
    // From the reading to the answer in the telling order (tellMutex_). The answer tells what holds: the watcher
    // has nothing to tell again for it.
    std::lock_guard tell(tellMutex_);
    const auto held = readAwake(); const bool now = held.value_or(false);
    if (held) { std::lock_guard lock(relayMutex_); awakeTold_ = held; }
    try { send_("{\"type\":\"host.awake.result\",\"requestId\":" + jsonQuote(id) + ",\"enabled\":" + (now ? "true" : "false") + ",\"code\":" + jsonQuote(code) + '}'); } catch (...) { }
  }
  void request(const Json& message) {
    const auto id = message.get("requestId").string(), action = message.get("action").string();
    if (id.size() != 36 || id.find_first_not_of("0123456789abcdef-") != std::string::npos) return;  // Nothing correlatable to answer.
    const bool restart = action == "reboot";
    // pc-power-force-v1: only a true asks for it; anything but a true or a false is no request at all.
    const auto& forced = message.get("force").value;
    const bool force = std::holds_alternative<bool>(forced) && std::get<bool>(forced);
    bool closed = false;
    std::string code;
    if ((!restart && action != "shutdown") || (!std::holds_alternative<bool>(forced) && !std::holds_alternative<std::nullptr_t>(forced))) code = "invalid_request";
    else {
      std::lock_guard lock(mutex_);
      // Windows answers every request: ERROR_SHUTDOWN_IN_PROGRESS while it shuts down. An accepted request can
      // still end without a shutdown (an application refused to close, and Windows cancelled the restart after
      // a minute), so nothing here remembers one: that refused every later request until the service restarted.
      DWORD error = ERROR_GEN_FAILURE;
      try {
        if (environment_.shutdown) error = environment_.shutdown(restart, false);
        if (force && error == ERROR_MACHINE_LOCKED) { closed = true; error = environment_.shutdown(restart, true); }
      } catch (...) { error = ERROR_GEN_FAILURE; }
      code = hostPowerRefusal(error);
    }
    uint32_t index = 0;
    for (size_t i = 0; i < hostPowerCodes.size(); ++i) if (code == hostPowerCodes[i]) index = uint32_t(i);
    // Stage 3 and 4: the same two, the locked session's programs closed.
    recordHostEvent("hostAction", {{"action", 281}, {"stage", (restart ? 1 : 2) + (closed ? 2 : 0)}, {"error", index}, {"ok", code.empty()}});
    try { send_("{\"type\":\"host.power.result\",\"requestId\":" + jsonQuote(id) + ",\"state\":" + (code.empty() ? "\"accepted\"" : "\"refused\"") + ",\"code\":" + jsonQuote(code) + '}'); } catch (...) { }
  }

 private:
  // Nothing from a Host that cannot keep its machine awake (no service around it), or when the look failed.
  std::optional<bool> readAwake() {
    try { if (environment_.awake && environment_.setAwake) return environment_.awake(); } catch (...) { }
    return std::nullopt;
  }
  std::optional<WakeRelay> readRelay(const std::optional<std::vector<WakeAdapter>>& adapters) {
    try { if (environment_.networks) return wakeRelayOf(environment_.networks(), adapters); } catch (...) { }
    return std::nullopt;
  }
  // One look. With send, the hello leaves here, before anything read later can be told (the watcher's way).
  std::optional<std::string> look(bool send) {
    std::optional<std::vector<WakeAdapter>> adapters; uint64_t channel = 0;
    { std::lock_guard lock(relayMutex_); if (!told_ || !ready_) return std::nullopt; adapters = adapters_; channel = channel_; }
    // Asks Windows for every adapter: outside every lock.
    const auto relay = readRelay(adapters);
    std::lock_guard tell(tellMutex_);
    const auto awake = readAwake();
    std::optional<std::string> message;
    {
      std::lock_guard lock(relayMutex_);
      if (!ready_ || channel != channel_) return std::nullopt;
      const bool networks = relay && relay != relay_, held = awake && awake != awakeTold_;
      if (!networks && !held) return std::nullopt;
      if (networks) relay_ = relay;
      if (awake) awakeTold_ = awake;
      message = hostPowerHello(adapters_, relay_, awake ? awake : awakeTold_);
    }
    if (send) send_(*message);
    return message;
  }
  void watch() {
    std::unique_lock lock(relayMutex_);
    while (!watchWake_.wait_for(lock, watch_, [this] { return stopping_; })) {
      lock.unlock();
      try { (void)look(true); } catch (...) { }
      lock.lock();
    }
  }
  HostPowerEnvironment environment_; Send send_; std::mutex mutex_;
  // What the last hello of this channel told (hello, ready, again and the watcher run on different threads).
  // channel_ counts the hellos, so a look that began before a new channel's hello tells nothing.
  // The telling order of 절전하지 않기: held from the reading of what Windows holds until that reading has been
  // sent (the watcher's hello, an answer to host.awake.set). Without it a look that read "off" just before an
  // app's request was answered "on" told the broker "off" after the answer. Taken before relayMutex_, never inside.
  std::mutex tellMutex_;
  std::mutex relayMutex_; std::optional<std::vector<WakeAdapter>> adapters_; std::optional<WakeRelay> relay_; std::optional<bool> awakeTold_; bool told_ = false, ready_ = false, stopping_ = false; uint64_t channel_ = 0;
  std::chrono::milliseconds watch_; std::condition_variable watchWake_; std::thread watcher_;
};

// Read only: wired adapters on a hardware bus (PCI or USB), their MAC, whether
// Windows has armed the device to wake the computer (what `powercfg
// /devicequery wake_armed` lists) and the driver's standard
// *WakeOnMagicPacket setting (null when the driver has none).
inline std::vector<WakeAdapter> windowsWakeAdapters() {
  const auto lower = [](std::wstring text) { for (auto& c : text) c = wchar_t(towlower(c)); return text; };
  struct Device { std::wstring name; std::optional<bool> magicPacket; };
  std::map<std::wstring, Device> devices;
  {
    const HDEVINFO set = SetupDiGetClassDevsW(&GUID_DEVCLASS_NET, nullptr, nullptr, DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE) throw std::runtime_error("wake_adapters_unavailable");
    struct Set { HDEVINFO value; ~Set() { SetupDiDestroyDeviceInfoList(value); } } owner{set};
    SP_DEVINFO_DATA info{}; info.cbSize = sizeof(info);
    for (DWORD index = 0; index < 1024 && SetupDiEnumDeviceInfo(set, index, &info); ++index) {
      wchar_t instance[512]{};
      if (!SetupDiGetDeviceInstanceIdW(set, &info, instance, DWORD(std::size(instance)), nullptr)) continue;
      if (_wcsnicmp(instance, L"PCI\\", 4) != 0 && _wcsnicmp(instance, L"USB\\", 4) != 0) continue;
      const HKEY key = SetupDiOpenDevRegKey(set, &info, DICS_FLAG_GLOBAL, 0, DIREG_DRV, KEY_QUERY_VALUE);
      if (key == INVALID_HANDLE_VALUE) continue;
      wchar_t guid[64]{}, magic[8]{}; DWORD type = 0, size = DWORD(sizeof(guid) - sizeof(wchar_t));
      const bool named = RegQueryValueExW(key, L"NetCfgInstanceId", nullptr, &type, reinterpret_cast<BYTE*>(guid), &size) == ERROR_SUCCESS && type == REG_SZ;
      std::optional<bool> magicPacket; type = 0; size = DWORD(sizeof(magic) - sizeof(wchar_t));
      if (RegQueryValueExW(key, L"*WakeOnMagicPacket", nullptr, &type, reinterpret_cast<BYTE*>(magic), &size) == ERROR_SUCCESS && type == REG_SZ) magicPacket = std::wstring(magic) != L"0";
      RegCloseKey(key);
      if (!named) continue;
      wchar_t name[256]{};
      if (!SetupDiGetDeviceRegistryPropertyW(set, &info, SPDRP_FRIENDLYNAME, nullptr, reinterpret_cast<BYTE*>(name), DWORD(sizeof(name) - sizeof(wchar_t)), nullptr))
        SetupDiGetDeviceRegistryPropertyW(set, &info, SPDRP_DEVICEDESC, nullptr, reinterpret_cast<BYTE*>(name), DWORD(sizeof(name) - sizeof(wchar_t)), nullptr);
      devices[lower(guid)] = {name, magicPacket};
    }
  }
  std::optional<std::set<std::wstring>> armed;
  if (DevicePowerOpen(0)) {
    std::set<std::wstring> names;
    for (ULONG index = 0; index < 4096; ++index) {
      wchar_t name[512]{}; ULONG size = ULONG(sizeof(name) - sizeof(wchar_t));
      if (!DevicePowerEnumDevices(index, DEVICEPOWER_FILTER_DEVICES_PRESENT | DEVICEPOWER_FILTER_WAKEENABLED,
            PDCAP_WAKE_FROM_D0_SUPPORTED | PDCAP_WAKE_FROM_D1_SUPPORTED | PDCAP_WAKE_FROM_D2_SUPPORTED | PDCAP_WAKE_FROM_D3_SUPPORTED, reinterpret_cast<PBYTE>(name), &size)) break;
      names.insert(name);
    }
    DevicePowerClose();
    armed = std::move(names);
  }
  ULONG bytes = 16384; std::vector<BYTE> buffer; ULONG result = ERROR_BUFFER_OVERFLOW;
  for (int attempt = 0; attempt < 4 && result == ERROR_BUFFER_OVERFLOW; ++attempt) {
    buffer.assign(bytes, 0);
    result = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_UNICAST | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()), &bytes);
  }
  if (result == ERROR_NO_DATA) return {};
  if (result != NO_ERROR) throw std::runtime_error("wake_adapters_unavailable");
  std::vector<WakeAdapter> adapters;
  for (auto* adapter = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()); adapter && adapters.size() < 8; adapter = adapter->Next) {
    if (adapter->IfType != IF_TYPE_ETHERNET_CSMACD || adapter->PhysicalAddressLength != 6 || !adapter->AdapterName) continue;
    const auto device = devices.find(lower(wide(adapter->AdapterName)));
    if (device == devices.end()) continue;
    const auto* a = adapter->PhysicalAddress;
    char mac[18]{}; std::snprintf(mac, sizeof(mac), "%02X:%02X:%02X:%02X:%02X:%02X", a[0], a[1], a[2], a[3], a[4], a[5]);
    std::string name(adapter->AdapterName); for (auto& c : name) c = char(std::tolower(static_cast<unsigned char>(c)));
    adapters.push_back({mac, armed ? std::optional<bool>(armed->count(device->second.name) > 0) : std::nullopt, device->second.magicPacket, name});
  }
  return adapters;
}

// Read only (wake-relay-v1): each IPv4 network of a connected wired or wireless adapter whose gateway Windows
// already knows. An adapter without a gateway, or whose gateway is not in the neighbour table yet, names no
// network; the watcher looks again (HostPower::again).
inline std::vector<RelayNetwork> windowsRelayNetworks() {
  ULONG bytes = 16384; std::vector<BYTE> buffer; ULONG result = ERROR_BUFFER_OVERFLOW;
  for (int attempt = 0; attempt < 4 && result == ERROR_BUFFER_OVERFLOW; ++attempt) {
    buffer.assign(bytes, 0);
    result = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()), &bytes);
  }
  if (result == ERROR_NO_DATA) return {};
  if (result != NO_ERROR) throw std::runtime_error("relay_networks_unavailable");
  const auto bytesOf = [](const SOCKET_ADDRESS& entry) -> std::optional<Ipv4> {
    if (!entry.lpSockaddr || entry.lpSockaddr->sa_family != AF_INET || entry.iSockaddrLength < int(sizeof(sockaddr_in))) return std::nullopt;
    Ipv4 value{}; std::memcpy(value.data(), &reinterpret_cast<const sockaddr_in*>(entry.lpSockaddr)->sin_addr, 4); return value;
  };
  const auto number = [](const Ipv4& value) { return uint32_t(value[0]) << 24 | uint32_t(value[1]) << 16 | uint32_t(value[2]) << 8 | uint32_t(value[3]); };
  std::vector<RelayNetwork> networks;
  for (auto* adapter = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()); adapter && networks.size() < 8; adapter = adapter->Next) {
    if ((adapter->IfType != IF_TYPE_ETHERNET_CSMACD && adapter->IfType != IF_TYPE_IEEE80211) || adapter->OperStatus != IfOperStatusUp || !adapter->AdapterName) continue;
    std::string name(adapter->AdapterName); for (auto& c : name) c = char(std::tolower(static_cast<unsigned char>(c)));
    char own[18]{};
    if (adapter->PhysicalAddressLength == 6) { const auto* a = adapter->PhysicalAddress; std::snprintf(own, sizeof(own), "%02X:%02X:%02X:%02X:%02X:%02X", a[0], a[1], a[2], a[3], a[4], a[5]); }
    for (auto* gateway = adapter->FirstGatewayAddress; gateway; gateway = gateway->Next) {
      const auto via = bytesOf(gateway->Address);
      if (!via) continue;
      MIB_IPNET_ROW2 row{}; row.InterfaceLuid = adapter->Luid; row.Address.Ipv4.sin_family = AF_INET; std::memcpy(&row.Address.Ipv4.sin_addr, via->data(), 4);
      if (GetIpNetEntry2(&row) != NO_ERROR || row.PhysicalAddressLength != 6 || row.State == NlnsUnreachable || row.State == NlnsIncomplete) continue;
      Mac mac{}; std::memcpy(mac.data(), row.PhysicalAddress, 6);
      if (std::all_of(mac.begin(), mac.end(), [](uint8_t byte) { return byte == 0; })) continue;
      for (auto* unicast = adapter->FirstUnicastAddress; unicast && networks.size() < 8; unicast = unicast->Next) {
        const auto address = bytesOf(unicast->Address); const unsigned prefix = unicast->OnLinkPrefixLength;
        if (!address || prefix < 8 || prefix > 30) continue;
        const uint32_t mask = ~uint32_t(0) << (32 - prefix);
        if ((number(*address) & mask) != (number(*via) & mask)) continue;  // Another network's gateway.
        const auto key = wakeRelayKey(*address, prefix, mac);
        if (key.empty()) continue;
        const uint32_t last = number(*address) | ~mask;
        networks.push_back({key, name, *address, Ipv4{uint8_t(last >> 24), uint8_t(last >> 16), uint8_t(last >> 8), uint8_t(last)}, own});
      }
    }
  }
  return networks;
}

// UDP port 9 (discard), three rounds, from this machine's own address on that network: to the network's
// broadcast address and to the limited broadcast (as the broker does on its own networks, server/src/pc-power.mjs).
// Returns the packets the network took.
inline int windowsWakeBroadcast(const RelayNetwork& network, const std::vector<Mac>& macs) {
  WSADATA data{};
  if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return 0;
  struct Started { ~Started() { WSACleanup(); } } started;
  const SOCKET handle = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (handle == INVALID_SOCKET) return 0;
  struct Closed { SOCKET value; ~Closed() { closesocket(value); } } closed{handle};
  const BOOL on = TRUE;
  if (setsockopt(handle, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&on), sizeof(on)) != 0) return 0;
  sockaddr_in local{}; local.sin_family = AF_INET; std::memcpy(&local.sin_addr, network.address.data(), 4);
  if (bind(handle, reinterpret_cast<const sockaddr*>(&local), sizeof(local)) != 0) return 0;
  int sent = 0;
  for (int round = 0; round < 3; ++round) for (const auto& mac : macs) {
    const auto packet = wakeMagicPacket(mac);
    for (const Ipv4& target : {network.broadcast, Ipv4{255, 255, 255, 255}}) {
      sockaddr_in to{}; to.sin_family = AF_INET; to.sin_port = htons(9); std::memcpy(&to.sin_addr, target.data(), 4);
      if (sendto(handle, reinterpret_cast<const char*>(packet.data()), int(packet.size()), 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to)) == int(packet.size())) ++sent;
    }
  }
  return sent;
}

// host-awake-v1: the one power request of this process. Windows lists it under SYSTEM in `powercfg /requests`
// with this reason; it keeps the computer from going to sleep by itself and nothing else (the display may turn
// off, a person may still choose 절전). Called under HostAwake's lock, one request made once and taken back once.
inline bool windowsAwakeRequest(bool on) {
  static HANDLE request = INVALID_HANDLE_VALUE;
  if (request == INVALID_HANDLE_VALUE || !request) {
    static wchar_t reason[] = L"Multitap Host: kept awake for remote connections";
    REASON_CONTEXT context{}; context.Version = POWER_REQUEST_CONTEXT_VERSION; context.Flags = POWER_REQUEST_CONTEXT_SIMPLE_STRING; context.Reason.SimpleReasonString = reason;
    request = PowerCreateRequest(&context);
    if (request == INVALID_HANDLE_VALUE || !request) return false;
  }
  return (on ? PowerSetRequest(request, PowerRequestSystemRequired) : PowerClearRequest(request, PowerRequestSystemRequired)) != 0;
}

#ifndef MULTITAP_HOST_POWER_TEST
// The power fixture does not compile this, and only the service wires it
// (service.hpp): no test can restart or shut down a machine.
inline DWORD enableShutdownPrivilege(HANDLE token) {
  TOKEN_PRIVILEGES requested{}; requested.PrivilegeCount = 1;
  if (!LookupPrivilegeValueW(nullptr, SE_SHUTDOWN_NAME, &requested.Privileges[0].Luid)) return GetLastError();
  requested.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED; SetLastError(ERROR_SUCCESS);
  if (!AdjustTokenPrivileges(token, FALSE, &requested, 0, nullptr, nullptr)) { const DWORD error = GetLastError(); return error ? error : ERROR_PRIVILEGE_NOT_HELD; }
  return GetLastError();  // ERROR_NOT_ALL_ASSIGNED: the account may not shut down
}
// An ordinary Windows shutdown or restart with a planned reason, no grace
// period and, unless force (pc-power-force-v1), no force flag. With someone
// signed in at the console it is that
// user's own request (Windows asks their applications, which may refuse);
// a grace period would require SHUTDOWN_FORCE_SELF, which closes that user's
// applications without asking. Nobody signed in: the service's own request.
// force closes the locked console session of that same user and no other:
// with somebody else signed in too, Windows still refuses (no SHUTDOWN_FORCE_OTHERS).
inline DWORD initiateWindowsShutdown(bool restart, bool force) {
  // Windows shows it to whoever is signed in: their language, not SYSTEM's.
  std::wstring notice = ui_text::get(ui_text::Id::PowerMessage, multitap::ui::consoleLanguage());
  wchar_t* message = notice.data();
  const DWORD flags = (restart ? SHUTDOWN_RESTART : SHUTDOWN_POWEROFF) | (force ? SHUTDOWN_FORCE_SELF : 0);
  const DWORD reason = SHTDN_REASON_MAJOR_APPLICATION | SHTDN_REASON_MINOR_MAINTENANCE | SHTDN_REASON_FLAG_PLANNED;
  const DWORD session = WTSGetActiveConsoleSessionId();
  HANDLE user = nullptr;
  if (session != 0xFFFFFFFF && WTSQueryUserToken(session, &user)) {
    WinHandle primary(user); HANDLE raw = nullptr;
    if (!DuplicateTokenEx(primary.value, TOKEN_QUERY | TOKEN_IMPERSONATE | TOKEN_ADJUST_PRIVILEGES, nullptr, SecurityImpersonation, TokenImpersonation, &raw)) return GetLastError();
    WinHandle impersonation(raw);
    if (const DWORD error = enableShutdownPrivilege(impersonation.value); error != ERROR_SUCCESS) return error;
    if (!SetThreadToken(nullptr, impersonation.value)) return GetLastError();
    const DWORD result = InitiateShutdownW(nullptr, message, 0, flags, reason);
    RevertToSelf();
    return result;
  }
  HANDLE process = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &process)) return GetLastError();
  WinHandle token(process);
  if (const DWORD error = enableShutdownPrivilege(token.value); error != ERROR_SUCCESS) return error;
  return InitiateShutdownW(nullptr, message, 0, flags, reason);
}
inline HostPowerEnvironment serviceHostPowerEnvironment() { return {initiateWindowsShutdown, windowsWakeAdapters, windowsRelayNetworks, windowsWakeBroadcast}; }
#endif
}  // namespace host
