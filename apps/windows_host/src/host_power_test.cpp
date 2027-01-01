// PC power (pc-power-v1): hello, request decisions and fixed refusal codes
// with a substituted Windows call. This fixture is compiled with
// MULTITAP_HOST_POWER_TEST, so the real shutdown path does not even exist in
// it: nothing here can restart or shut down a machine. The Windows reads are
// the read-only wired-adapter and network listings at the end; the one thing
// sent is a wake packet for an address no adapter has, on this machine's own
// network, to see that the real send leaves (wake-relay-v1), and one power request made and taken back within
// a second (host-awake-v1: what a film player holds while it plays).
#include "host_power.hpp"
#include <powrprof.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <iostream>
#include <mutex>
#include <regex>
#include <thread>

namespace {
int failures = 0, checks = 0;
void require(bool value, const char* name) { ++checks; if (!value) { ++failures; std::cout << "FAILED: " << name << '\n'; } }
const std::string id = "0b0c0d0e-1111-4222-8333-444455556666";
host::Json request(const std::string& action, const std::string& requestId = id) {
  return host::JsonParser::parse("{\"type\":\"host.power.request\",\"requestId\":\"" + requestId + "\",\"action\":\"" + action + "\"}");
}
struct Fixture {
  // calls: every question to Windows; forced: whether it was to close the programs. The answers: to an ordinary one, to a forced one.
  std::vector<bool> calls, forced; std::vector<std::string> sent; DWORD answer = ERROR_SUCCESS, answerForced = ERROR_SUCCESS; bool fail = false;
  host::HostPower power{{[this](bool restart, bool force) -> DWORD { calls.push_back(restart); forced.push_back(force); if (fail) throw std::runtime_error("fixture"); return force ? answerForced : answer; },
                         [] { return std::vector<host::WakeAdapter>{{"D8:BB:C1:12:34:56", true, std::nullopt}, {"00:11:22:33:44:55", false, false}}; }},
                        [this](const std::string& message) { sent.push_back(message); }};
};
std::string result(const std::string& state, const std::string& code) {
  return "{\"type\":\"host.power.result\",\"requestId\":\"" + id + "\",\"state\":\"" + state + "\",\"code\":\"" + code + "\"}";
}
// wake-relay-v1
const std::string keyA = "373c0959a77596d8e3462cc7cf80156f", keyB = "1aff818e6d051510df9dea12a67f978f";
const host::Mac gatewayA{0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF}, gatewayB{0x00, 0x1B, 0x21, 0x0A, 0x0B, 0x0C};
struct Relay {
  std::vector<host::RelayNetwork> networks{{keyA, "{wired}", {192, 168, 0, 5}, {192, 168, 0, 255}}, {keyB, "{wifi}", {10, 100, 3, 4}, {10, 100, 255, 255}}};
  bool unreadable = false; int taken = 6;
  std::vector<std::pair<std::string, std::vector<host::Mac>>> broadcasts; std::vector<std::string> sent;
  host::HostPower power{{[](bool, bool) -> DWORD { return ERROR_SUCCESS; },
                         [] { return std::vector<host::WakeAdapter>{{"D8:BB:C1:12:34:56", true, true, "{wired}"}}; },
                         [this] { if (unreadable) throw std::runtime_error("fixture"); return networks; },
                         [this](const host::RelayNetwork& network, const std::vector<host::Mac>& macs) { broadcasts.push_back({network.key, macs}); return taken; }},
                        [this](const std::string& message) { sent.push_back(message); }};
};
host::Json wake(const std::string& macs, const std::string& networks, const std::string& requestId = id) {
  return host::JsonParser::parse("{\"type\":\"host.wake.request\",\"requestId\":\"" + requestId + "\",\"macs\":" + macs + ",\"networks\":" + networks + "}");
}
std::string woke(int sent, const std::string& code) {
  return "{\"type\":\"host.wake.result\",\"requestId\":\"" + id + "\",\"sent\":" + std::to_string(sent) + ",\"code\":\"" + code + "\"}";
}
const std::string helloStart = "{\"type\":\"host.power.hello\",\"protocol\":\"pc-power-v1\",\"actions\":[\"shutdown\",\"reboot\"],\"force\":\"pc-power-force-v1\",\"lockStreamProtocol\":\"lock-stream-v1\",\"wake\":[{\"mac\":\"D8:BB:C1:12:34:56\",\"wakeEnabled\":true,\"magicPacket\":true}]";
}  // namespace

int main() {
  {
    Fixture f;
    require(f.power.hello() == "{\"type\":\"host.power.hello\",\"protocol\":\"pc-power-v1\",\"actions\":[\"shutdown\",\"reboot\"],\"force\":\"pc-power-force-v1\",\"lockStreamProtocol\":\"lock-stream-v1\",\"wake\":[{\"mac\":\"D8:BB:C1:12:34:56\",\"wakeEnabled\":true,\"magicPacket\":null},{\"mac\":\"00:11:22:33:44:55\",\"wakeEnabled\":false,\"magicPacket\":false}]}", "hello announces both actions and the wired adapters");
    host::HostPower unreadable({[](bool, bool) -> DWORD { return ERROR_SUCCESS; }, []() -> std::vector<host::WakeAdapter> { throw std::runtime_error("fixture"); }}, [](const std::string&) {});
    require(unreadable.hello() == "{\"type\":\"host.power.hello\",\"protocol\":\"pc-power-v1\",\"actions\":[\"shutdown\",\"reboot\"],\"force\":\"pc-power-force-v1\",\"lockStreamProtocol\":\"lock-stream-v1\"}", "unreadable adapters omit the list so the broker keeps the last one");
    require(host::hostPowerHello(std::vector<host::WakeAdapter>{}).ends_with(",\"wake\":[]}"), "no wired adapter is an empty list");
  }
  {
    Fixture f;
    f.power.request(request("reboot"));
    require(f.calls == std::vector<bool>{true}, "다시 시작 asks Windows to restart once");
    require(f.sent == std::vector<std::string>{result("accepted", "")}, "accepted is reported");
    // While Windows shuts down it answers a second request itself.
    f.answer = ERROR_SHUTDOWN_IN_PROGRESS; f.power.request(request("shutdown"));
    require(f.calls == std::vector<bool>{true, false}, "a request after an accepted one asks Windows again");
    require(f.sent.back() == result("refused", "shutdown_in_progress"), "a second request during the shutdown is refused as in progress");
    // An application refused to close and Windows cancelled the restart: the PC runs on, and Windows answers the next request.
    f.answer = ERROR_SUCCESS; f.power.request(request("reboot"));
    require(f.calls.size() == 3 && f.sent.back() == result("accepted", ""), "a request after a cancelled restart is accepted");
  }
  {
    Fixture f;
    f.power.request(request("shutdown"));
    require(f.calls == std::vector<bool>{false}, "종료 asks Windows to power off, not restart");
  }
  {
    const std::vector<std::pair<DWORD, const char*>> answers{{ERROR_ACCESS_DENIED, "privilege_unavailable"}, {ERROR_PRIVILEGE_NOT_HELD, "privilege_unavailable"}, {ERROR_NOT_ALL_ASSIGNED, "privilege_unavailable"},
      {ERROR_SHUTDOWN_IN_PROGRESS, "shutdown_in_progress"}, {ERROR_SHUTDOWN_IS_SCHEDULED, "shutdown_in_progress"}, {ERROR_SHUTDOWN_USERS_LOGGED_ON, "other_users_signed_in"},
      {ERROR_MACHINE_LOCKED, "machine_locked"}, {ERROR_INVALID_PARAMETER, "shutdown_failed"}, {ERROR_NOT_READY, "shutdown_failed"}};
    for (const auto& [answer, code] : answers) {
      Fixture f; f.answer = answer;
      f.power.request(request("reboot"));
      require(f.sent == std::vector<std::string>{result("refused", code)}, code);
      f.answer = ERROR_SUCCESS; f.power.request(request("reboot"));
      require(f.calls.size() == 2 && f.sent.back() == result("accepted", ""), "a refused request does not block a later one");
    }
    Fixture thrown; thrown.fail = true; thrown.power.request(request("reboot"));
    require(thrown.sent == std::vector<std::string>{result("refused", "shutdown_failed")}, "an exception is a fixed failure, never its text");
  }
  {
    Fixture f;
    for (const auto* action : {"stop", "reset", "", "Reboot"}) f.power.request(request(action));
    require(f.calls.empty(), "unknown actions never reach Windows");
    require(f.sent.size() == 4 && f.sent[0] == result("refused", "invalid_request"), "unknown actions are refused as invalid_request");
    f.power.request(request("reboot", "not-a-request-id"));
    f.power.request(request("reboot", "0B0C0D0E-1111-4222-8333-444455556666"));
    require(f.calls.empty() && f.sent.size() == 4, "a request without a valid id is neither run nor answered");
  }
  {
    // pc-power-force-v1: the programs of a locked PC are closed only for a request that says so, and only after
    // Windows itself said that it is locked.
    const auto ask = [](const std::string& action, const std::string& force) { return host::JsonParser::parse("{\"type\":\"host.power.request\",\"requestId\":\"" + id + "\",\"action\":\"" + action + "\",\"force\":" + force + "}"); };
    for (const auto* action : {"reboot", "shutdown"}) {
      const bool restart = std::string(action) == "reboot";
      Fixture locked; locked.answer = ERROR_MACHINE_LOCKED; locked.power.request(ask(action, "true"));
      require(locked.calls == std::vector<bool>{restart, restart} && locked.forced == std::vector<bool>{false, true}, "a locked PC: asked the ordinary way first, then forced");
      require(locked.sent == std::vector<std::string>{result("accepted", "")}, "the forced request is told as accepted, once");
      Fixture open; open.power.request(ask(action, "true"));
      require(open.forced == std::vector<bool>{false} && open.sent == std::vector<std::string>{result("accepted", "")}, "a PC unlocked meanwhile is never forced");
      Fixture plain; plain.answer = ERROR_MACHINE_LOCKED; plain.power.request(request(action)); plain.power.request(ask(action, "false"));
      require(plain.forced == std::vector<bool>{false, false} && plain.sent == std::vector<std::string>{result("refused", "machine_locked"), result("refused", "machine_locked")}, "without the word nothing is forced");
    }
    for (const auto& [answer, code] : std::vector<std::pair<DWORD, const char*>>{{ERROR_SHUTDOWN_USERS_LOGGED_ON, "other_users_signed_in"}, {ERROR_PRIVILEGE_NOT_HELD, "privilege_unavailable"}, {ERROR_SHUTDOWN_IN_PROGRESS, "shutdown_in_progress"}, {ERROR_GEN_FAILURE, "shutdown_failed"}}) {
      Fixture other; other.answer = answer; other.power.request(ask("reboot", "true"));
      require(other.forced == std::vector<bool>{false} && other.sent == std::vector<std::string>{result("refused", code)}, "another refusal is not answered with force");
      Fixture still; still.answer = ERROR_MACHINE_LOCKED; still.answerForced = answer; still.power.request(ask("reboot", "true"));
      require(still.forced == std::vector<bool>{false, true} && still.sent == std::vector<std::string>{result("refused", code)}, "what Windows answers to the forced one is what is told");
    }
    Fixture wrong; for (const auto* word : {"1", "\"true\"", "[]", "{}"}) wrong.power.request(ask("reboot", word));
    require(wrong.calls.empty() && wrong.sent == std::vector<std::string>(4, result("refused", "invalid_request")), "a force that is no true or false is no request");
  }
  {
    // The real request path: an ordinary shutdown or restart, and the flag that closes the locked session's
    // programs only for force. Nobody else's session is ever closed.
    std::ifstream file(MULTITAP_HOST_POWER_SOURCE); std::string line, code;
    while (std::getline(file, line)) { const auto at = line.find("//"); code += (at == std::string::npos ? line : line.substr(0, at)) + '\n'; }
    require(code.find("InitiateShutdownW(nullptr, message, 0, flags, reason)") != std::string::npos, "the source was read");
    for (const auto* flag : {"SHUTDOWN_FORCE_OTHERS", "SHUTDOWN_GRACE_OVERRIDE", "SHUTDOWN_INSTALL_UPDATES", "EWX_FORCE"}) require(code.find(flag) == std::string::npos, flag);
    require(code.find("(restart ? SHUTDOWN_RESTART : SHUTDOWN_POWEROFF) | (force ? SHUTDOWN_FORCE_SELF : 0)") != std::string::npos, "only restart or power off, forced only when asked");
    const auto once = code.find("SHUTDOWN_FORCE_SELF"); require(once != std::string::npos && code.find("SHUTDOWN_FORCE_SELF", once + 1) == std::string::npos, "the force flag stands in one place");
    require(code.find("SHTDN_REASON_FLAG_PLANNED") != std::string::npos, "a planned reason code");
  }
  {
    // wake-relay-v1: the key of a network. The values are SHA-256 of the text the comment in host_power.hpp gives,
    // computed apart from this code.
    require(host::wakeRelayKey({192, 168, 0, 5}, 24, gatewayA) == keyA, "the key of a network is the fixed digest of network, prefix and gateway");
    require(host::wakeRelayKey({192, 168, 0, 200}, 24, gatewayA) == keyA, "two addresses of one network share its key");
    require(host::wakeRelayKey({10, 100, 3, 4}, 16, gatewayB) == keyB, "another network, another key");
    require(host::wakeRelayKey({192, 168, 0, 5}, 24, gatewayB) != keyA, "the same network numbers behind another gateway are another network");
    require(host::wakeRelayKey({192, 168, 0, 5}, 25, gatewayA) != keyA && host::wakeRelayKey({192, 168, 1, 5}, 24, gatewayA) != keyA, "another prefix or another network is another key");
    require(host::wakeRelayKey({192, 168, 0, 5}, 31, gatewayA).empty() && host::wakeRelayKey({192, 168, 0, 5}, 7, gatewayA).empty() && host::wakeRelayKey({192, 168, 0, 5}, 0, gatewayA).empty(), "a prefix that names no ordinary network has no key");
    require(host::wakeRelayKeyValid(keyA) && !host::wakeRelayKeyValid(keyA.substr(1)) && !host::wakeRelayKeyValid("373C0959A77596D8E3462CC7CF80156F") && !host::wakeRelayKeyValid(keyA + "0"), "a key is 32 lower-case hex digits");
    const auto packet = host::wakeMagicPacket({0xD8, 0xBB, 0xC1, 0x12, 0x34, 0x56});
    bool shaped = packet.size() == 102;
    for (size_t i = 0; i < 6; ++i) shaped = shaped && packet[i] == 0xff;
    for (size_t i = 0; i < 16; ++i) shaped = shaped && packet[6 + i * 6] == 0xD8 && packet[6 + i * 6 + 5] == 0x56;
    require(shaped, "the wake packet is six FF bytes and the address sixteen times");
    require(host::wakeMac("D8:BB:C1:12:34:56") == host::Mac{0xD8, 0xBB, 0xC1, 0x12, 0x34, 0x56}, "an address as the broker writes it");
    for (const auto* bad : {"d8:bb:c1:12:34:56", "D8-BB-C1-12-34-56", "D8:BB:C1:12:34", "D8:BB:C1:12:34:56:", "00:00:00:00:00:00", "01:00:5E:00:00:01", "FF:FF:FF:FF:FF:FF", "", "D8:BB:C1:12:34:5G"})
      require(!host::wakeMac(bad), bad);
  }
  {
    // What the hello tells of the networks: every network once, and as its own those of the adapters that wake it.
    Relay f;
    require(f.power.hello() == helloStart + ",\"relay\":{\"protocol\":\"wake-relay-v1\",\"networks\":[\"" + keyA + "\",\"" + keyB + "\"],\"own\":[\"" + keyA + "\"]}}", "the hello names the networks and the wake adapter's own");
    f.networks.push_back({keyA, "{wired}", {192, 168, 0, 6}, {192, 168, 0, 255}});
    f.networks.push_back({"not-a-key", "{wired}", {}, {}});
    const auto relay = host::wakeRelayOf(f.networks, std::vector<host::WakeAdapter>{{"D8:BB:C1:12:34:56", true, true, "{wired}"}});
    require(relay.networks == std::vector<std::string>{keyA, keyB} && relay.own == std::vector<std::string>{keyA}, "a second address in one network and a broken key add nothing");
    require(host::wakeRelayOf(f.networks, std::nullopt).own.empty(), "unreadable wake adapters have no network of their own");
    std::vector<host::RelayNetwork> many;
    for (int i = 0; i < 12; ++i) many.push_back({host::wakeRelayKey({10, uint8_t(i), 0, 1}, 24, gatewayA), "{wired}", {}, {}});
    require(host::wakeRelayOf(many, std::nullopt).networks.size() == 8, "at most eight networks");
    Relay empty; empty.networks.clear();
    require(empty.power.hello() == helloStart + ",\"relay\":{\"protocol\":\"wake-relay-v1\",\"networks\":[],\"own\":[]}}", "no network with a known gateway is an empty list");
    Relay unreadable; unreadable.unreadable = true;
    require(unreadable.power.hello() == helloStart + ",\"relay\":{\"protocol\":\"wake-relay-v1\",\"networks\":[],\"own\":[]}}", "networks that cannot be read at the hello are told as none, so the broker answers and they are told later");
    unreadable.power.ready(); unreadable.unreadable = false;
    const auto later = unreadable.power.again();
    require(later && *later == helloStart + ",\"relay\":{\"protocol\":\"wake-relay-v1\",\"networks\":[\"" + keyA + "\",\"" + keyB + "\"],\"own\":[\"" + keyA + "\"]}}", "and are told once they can be read");
    Fixture plain;
    require(plain.power.hello().find("\"relay\"") == std::string::npos, "a Host without the network read names no relay at all");
    // A virtual switch, a bridge or a team: the IPv4 network is on an adapter of another name that carries the
    // wired adapter's own address.
    const std::vector<host::RelayNetwork> switched{{keyB, "{switch}", {10, 100, 3, 4}, {10, 100, 255, 255}, "D8:BB:C1:12:34:56"}, {keyA, "{other}", {192, 168, 0, 5}, {192, 168, 0, 255}, "00:15:5D:00:00:01"}};
    const auto carried = host::wakeRelayOf(switched, std::vector<host::WakeAdapter>{{"D8:BB:C1:12:34:56", true, true, "{wired}"}});
    require(carried.networks == std::vector<std::string>{keyB, keyA} && carried.own == std::vector<std::string>{keyB}, "the network of an adapter that carries the wake adapter's address is its own; another adapter's is not");
  }
  {
    // The hello again, only to a broker that said it reads the networks and only when they changed.
    Relay f;
    require(!f.power.again(), "nothing is told again before the first hello");
    (void)f.power.hello();
    f.networks.pop_back();
    require(!f.power.again(), "a broker that did not answer the networks is never told again");
    f.power.ready();
    const auto again = f.power.again();
    require(again && *again == helloStart + ",\"relay\":{\"protocol\":\"wake-relay-v1\",\"networks\":[\"" + keyA + "\"],\"own\":[\"" + keyA + "\"]}}", "changed networks are told with the whole hello");
    require(!f.power.again(), "unchanged networks are not told twice");
    f.unreadable = true;
    require(!f.power.again(), "networks that cannot be read now change nothing");
    f.unreadable = false; f.networks.clear();
    require(f.power.again().has_value(), "losing every network is told");
    (void)f.power.hello(); f.networks.push_back({keyB, "{wifi}", {}, {}});
    require(!f.power.again(), "a new channel's broker must answer again first");
    Relay early; early.power.ready(); (void)early.power.hello(); early.networks.clear();
    require(!early.power.again(), "an answer from before this hello does not count");
  }
  {
    // The watcher: once the broker answered, changed networks are told without anybody asking (here every 20 ms).
    std::mutex guard; std::vector<host::RelayNetwork> networks{{keyA, "{wired}", {192, 168, 0, 5}, {192, 168, 0, 255}}}; std::vector<std::string> sent;
    const auto count = [&] { std::lock_guard lock(guard); return sent.size(); };
    {
      host::HostPower power{{[](bool, bool) -> DWORD { return ERROR_SUCCESS; }, [] { return std::vector<host::WakeAdapter>{{"D8:BB:C1:12:34:56", true, true, "{wired}"}}; },
                             [&] { std::lock_guard lock(guard); return networks; }, [](const host::RelayNetwork&, const std::vector<host::Mac>&) { return 0; }},
                            [&](const std::string& message) { std::lock_guard lock(guard); sent.push_back(message); }, std::chrono::milliseconds(20)};
      (void)power.hello();
      std::this_thread::sleep_for(std::chrono::milliseconds(120));
      require(count() == 0, "the watcher does not run before the broker answered");
      power.ready();
      std::this_thread::sleep_for(std::chrono::milliseconds(120));
      require(count() == 0, "unchanged networks are not told by the watcher");
      { std::lock_guard lock(guard); networks.push_back({keyB, "{wifi}", {10, 100, 3, 4}, {10, 100, 255, 255}}); }
      for (int i = 0; i < 250 && count() == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
      std::this_thread::sleep_for(std::chrono::milliseconds(120));
      bool told = false;
      { std::lock_guard lock(guard); told = sent.size() == 1 && sent[0] == helloStart + ",\"relay\":{\"protocol\":\"wake-relay-v1\",\"networks\":[\"" + keyA + "\",\"" + keyB + "\"],\"own\":[\"" + keyA + "\"]}}"; }
      require(told, "changed networks are told by the watcher, once");
      power.stop();
      { std::lock_guard lock(guard); networks.clear(); }
      std::this_thread::sleep_for(std::chrono::milliseconds(120));
      require(count() == 1, "a stopped watcher tells nothing");
      power.ready();
      std::this_thread::sleep_for(std::chrono::milliseconds(120));
      require(count() == 1, "and does not start again");
    }
  }
  {
    // host.wake.request: the packets on the named networks of this machine, each network once.
    Relay f;
    f.networks.push_back({keyA, "{wired}", {192, 168, 0, 6}, {192, 168, 0, 255}});
    f.power.wake(wake("[\"D8:BB:C1:12:34:56\",\"00:11:22:33:44:54\"]", "[\"" + keyA + "\"]"));
    require(f.broadcasts.size() == 1 && f.broadcasts[0].first == keyA && f.broadcasts[0].second == std::vector<host::Mac>{{0xD8, 0xBB, 0xC1, 0x12, 0x34, 0x56}, {0x00, 0x11, 0x22, 0x33, 0x44, 0x54}}, "one send on the named network with both addresses");
    require(f.sent == std::vector<std::string>{woke(6, "")}, "the answer counts the packets the network took");
    f.power.wake(wake("[\"D8:BB:C1:12:34:56\"]", "[\"" + keyB + "\",\"" + keyA + "\"]"));
    require(f.broadcasts.size() == 3 && f.sent.back() == woke(12, ""), "two named networks are two sends");
    const auto other = host::wakeRelayKey({172, 16, 0, 1}, 24, gatewayA);
    f.power.wake(wake("[\"D8:BB:C1:12:34:56\"]", "[\"" + other + "\"]"));
    require(f.broadcasts.size() == 3 && f.sent.back() == woke(0, "no_network"), "a network this machine is not on sends nothing");
    f.taken = 0; f.power.wake(wake("[\"D8:BB:C1:12:34:56\"]", "[\"" + keyA + "\"]"));
    require(f.broadcasts.size() == 4 && f.sent.back() == woke(0, "send_failed"), "a network that took no packet is a failure");
    f.taken = -3; f.power.wake(wake("[\"D8:BB:C1:12:34:56\"]", "[\"" + keyA + "\"]"));
    require(f.sent.back() == woke(0, "send_failed"), "a negative count is no packet");
    f.taken = 6; f.unreadable = true; f.power.wake(wake("[\"D8:BB:C1:12:34:56\"]", "[\"" + keyA + "\"]"));
    require(f.broadcasts.size() == 5 && f.sent.back() == woke(0, "networks_unavailable"), "unreadable networks send nothing");
    f.unreadable = false;
    const size_t before = f.broadcasts.size(), answers = f.sent.size();
    const std::string nine = "[\"02:00:00:00:00:01\",\"02:00:00:00:00:02\",\"02:00:00:00:00:03\",\"02:00:00:00:00:04\",\"02:00:00:00:00:05\",\"02:00:00:00:00:06\",\"02:00:00:00:00:07\",\"02:00:00:00:00:08\",\"02:00:00:00:00:09\"]";
    const std::string keys9 = "[\"" + keyA + "\",\"" + keyA + "\",\"" + keyA + "\",\"" + keyA + "\",\"" + keyA + "\",\"" + keyA + "\",\"" + keyA + "\",\"" + keyA + "\",\"" + keyA + "\"]";
    for (const auto& [macs, networks] : std::vector<std::pair<std::string, std::string>>{{"[]", "[\"" + keyA + "\"]"}, {"[\"D8:BB:C1:12:34:56\"]", "[]"}, {"[\"d8:bb:c1:12:34:56\"]", "[\"" + keyA + "\"]"},
           {"[\"FF:FF:FF:FF:FF:FF\"]", "[\"" + keyA + "\"]"}, {"[\"D8:BB:C1:12:34:56\",7]", "[\"" + keyA + "\"]"}, {"[\"D8:BB:C1:12:34:56\"]", "[\"192.168.0.0/24\"]"}, {"\"D8:BB:C1:12:34:56\"", "[\"" + keyA + "\"]"},
           {"[\"D8:BB:C1:12:34:56\"]", "\"" + keyA + "\""}, {nine, "[\"" + keyA + "\"]"}, {"[\"D8:BB:C1:12:34:56\"]", keys9}})
      f.power.wake(wake(macs, networks));
    require(f.broadcasts.size() == before && f.sent.size() == answers + 10 && std::all_of(f.sent.begin() + std::ptrdiff_t(answers), f.sent.end(), [](const std::string& text) { return text == woke(0, "invalid_request"); }), "a request that is not exactly addresses and keys sends nothing and says so");
    f.power.wake(wake("[\"D8:BB:C1:12:34:56\"]", "[\"" + keyA + "\"]", "not-a-request-id"));
    require(f.broadcasts.size() == before && f.sent.size() == answers + 10, "a request without a valid id is neither run nor answered");
    Fixture plain; plain.power.wake(wake("[\"D8:BB:C1:12:34:56\"]", "[\"" + keyA + "\"]"));
    require(plain.sent == std::vector<std::string>{woke(0, "networks_unavailable")}, "a Host that cannot read its networks answers so");
  }
  {
    // host-awake-v1: the choice, with a counted request and a file in memory.
    struct Awake {
      int held = 0, asks = 0, saves = 0; bool refuse = false, failSave = false, failLoad = false; std::optional<bool> file;
      host::HostAwake awake{{[this](bool on) { ++asks; if (refuse) return false; held += on ? 1 : -1; return true; },
                             [this]() -> std::optional<bool> { if (failLoad) throw std::runtime_error("fixture"); return file; },
                             [this](bool on) { ++saves; if (failSave) throw std::runtime_error("fixture"); file = on; }}};
    };
    require(std::string(host::hostAwakeCodes[0]).empty() && std::string(host::hostAwakeCodes[1]) == "invalid_request" && std::string(host::hostAwakeCodes[2]) == "request_failed" && std::string(host::hostAwakeCodes[3]) == "save_failed", "the codes keep their numbers");
    require(host::hostAwakeBytes(true) == "{\"awake\":true}" && host::hostAwakeParse("{\"awake\":false}") == std::optional(false) && !host::hostAwakeParse("{\"awake\":true}\n") && !host::hostAwakeParse(""), "the file is one of two exact lines");
    Awake fresh; fresh.awake.start();
    require(!fresh.awake.active() && fresh.asks == 0 && fresh.held == 0 && fresh.saves == 0, "a Host nobody asked keeps nothing awake and asks Windows nothing");
    require(std::string(fresh.awake.set(false)).empty() && fresh.asks == 0 && fresh.saves == 0 && !fresh.file, "turning off what is off asks and writes nothing");
    require(std::string(fresh.awake.set(true)).empty() && fresh.awake.active() && fresh.held == 1 && fresh.asks == 1 && fresh.file == std::optional(true), "turning it on asks Windows once and saves the choice");
    require(std::string(fresh.awake.set(true)).empty() && fresh.held == 1 && fresh.asks == 1 && fresh.saves == 1, "turning on what is on asks and writes nothing more");
    require(fresh.awake.active() && fresh.asks == 1, "looking at a held request asks nothing");
    require(std::string(fresh.awake.set(false)).empty() && !fresh.awake.active() && fresh.held == 0 && fresh.asks == 2 && fresh.file == std::optional(false), "turning it off takes the request back once and saves");
    Awake saved; saved.file = true; saved.awake.start();
    require(saved.awake.active() && saved.held == 1 && saved.asks == 1 && saved.saves == 0, "a service start takes the saved choice");
    Awake savedOff; savedOff.file = false; savedOff.awake.start();
    require(!savedOff.awake.active() && savedOff.asks == 0, "a saved off asks nothing");
    Awake unreadable; unreadable.failLoad = true; unreadable.file = true; unreadable.awake.start();
    require(!unreadable.awake.active() && unreadable.asks == 0, "a choice that cannot be read is no choice");
    Awake refused; refused.refuse = true;
    require(std::string(refused.awake.set(true)) == "request_failed" && !refused.awake.active() && refused.saves == 0 && !refused.file, "a request Windows refuses is not saved as a choice");
    refused.refuse = false;
    require(!refused.awake.active() && refused.held == 0, "and is not asked again behind the person's back");
    Awake later; later.file = true; later.refuse = true; later.awake.start();
    require(!later.awake.active() && later.held == 0, "a saved choice Windows refuses at the start does not hold");
    later.refuse = false;
    require(later.awake.active() && later.held == 1, "and is asked again at the next look");
    Awake unsaved; unsaved.failSave = true;
    require(std::string(unsaved.awake.set(true)) == "save_failed" && !unsaved.awake.active() && unsaved.held == 0 && unsaved.asks == 2 && !unsaved.file, "a choice that cannot be saved is taken back from Windows");
    Awake stuck; stuck.file = true; stuck.awake.start(); stuck.refuse = true;
    require(std::string(stuck.awake.set(false)) == "request_failed" && stuck.awake.active() && stuck.held == 1 && stuck.file == std::optional(true), "a request Windows does not take back stays the choice");
    stuck.refuse = false; stuck.failSave = true;
    require(std::string(stuck.awake.set(false)) == "save_failed" && stuck.awake.active() && stuck.held == 1 && stuck.file == std::optional(true), "an off that cannot be saved leaves it on");
    // Host settings writes the file too: the service reads it again when told, and a choice asked by an app is
    // written whenever the file does not say it.
    Awake local; local.awake.start();
    local.awake.reload();
    require(!local.awake.active() && local.asks == 0, "nothing written, nothing taken");
    local.file = true; local.awake.reload();
    require(local.awake.active() && local.held == 1 && local.asks == 1 && local.saves == 0, "a choice written at the PC is taken without a restart, and not written back");
    local.awake.reload();
    require(local.held == 1 && local.asks == 1, "the same file again asks nothing");
    local.failLoad = true; local.awake.reload();
    require(local.awake.active() && local.held == 1, "a file that cannot be read now changes nothing");
    local.failLoad = false; local.file = false; local.awake.reload();
    require(!local.awake.active() && local.held == 0 && local.asks == 2, "turned off at the PC: the request is given back");
    Awake untold; untold.file = true; untold.awake.start(); untold.file = false;
    require(std::string(untold.awake.set(true)).empty() && untold.file == std::optional(true) && untold.saves == 1 && untold.held == 1 && untold.asks == 1, "a file changed behind a service that was not told is written again when an app asks for what the service holds");
    Awake stale; stale.awake.start(); stale.file = true;
    require(std::string(stale.awake.set(false)).empty() && stale.file == std::optional(false) && stale.saves == 1 && stale.asks == 0, "and an off is written over a file that says on");
    Awake late; late.refuse = true; late.file = true; late.awake.reload();
    require(!late.awake.active() && late.held == 0, "a choice written at the PC that Windows refuses does not hold");
    late.refuse = false;
    require(late.awake.active() && late.held == 1, "and is asked again at the next look");
    host::HostAwake bare{{}}; bare.start();
    require(!bare.active() && std::string(bare.set(true)) == "request_failed" && std::string(bare.set(false)).empty(), "a HostAwake without Windows refuses on and has nothing to turn off");

    // host.awake.set through HostPower, and the hello.
    struct Messages {
      bool on = false; const char* answer = ""; bool fail = false; std::vector<bool> asked; std::vector<std::string> sent;
      host::HostPower power{[this] { host::HostPowerEnvironment environment{[](bool, bool) -> DWORD { return ERROR_SUCCESS; }, [] { return std::vector<host::WakeAdapter>{{"D8:BB:C1:12:34:56", true, true, "{wired}"}}; }};
                                     environment.awake = [this] { return on; };
                                     environment.setAwake = [this](bool want) -> const char* { asked.push_back(want); if (fail) throw std::runtime_error("fixture"); if (!*answer) on = want; return answer; };
                                     return environment; }(),
                            [this](const std::string& message) { sent.push_back(message); }};
    };
    const auto set = [](const std::string& enabled, const std::string& requestId = id) { return host::JsonParser::parse("{\"type\":\"host.awake.set\",\"requestId\":\"" + requestId + "\"" + (enabled.empty() ? "" : ",\"enabled\":" + enabled) + "}"); };
    const auto answered = [](bool enabled, const std::string& code) { return "{\"type\":\"host.awake.result\",\"requestId\":\"" + id + "\",\"enabled\":" + (enabled ? "true" : "false") + ",\"code\":\"" + code + "\"}"; };
    Messages m;
    require(m.power.hello() == helloStart + ",\"awake\":{\"protocol\":\"host-awake-v1\",\"enabled\":false}}", "the hello tells that this Host can keep its machine awake, and that it does not now");
    m.power.awake(set("true"));
    require(m.asked == std::vector<bool>{true} && m.sent == std::vector<std::string>{answered(true, "")}, "a true turns it on and is answered with what holds");
    require(m.power.hello() == helloStart + ",\"awake\":{\"protocol\":\"host-awake-v1\",\"enabled\":true}}", "the next hello tells it");
    m.power.awake(set("false"));
    require(m.asked == std::vector<bool>{true, false} && m.sent.back() == answered(false, ""), "a false turns it off");
    for (const std::string wrong : {std::string(), std::string("1"), std::string("\"true\""), std::string("null"), std::string("[true]")}) {
      const auto asks = m.asked.size(), answers = m.sent.size();
      m.power.awake(set(wrong));
      require(m.asked.size() == asks && m.sent.size() == answers + 1 && m.sent.back() == answered(false, "invalid_request"), "only a true or a false is a choice");
    }
    m.answer = "request_failed"; m.power.awake(set("true"));
    require(m.sent.back() == answered(false, "request_failed"), "a refusal is answered with its code and with what holds");
    m.answer = "save_failed"; m.power.awake(set("true"));
    require(m.sent.back() == answered(false, "save_failed"), "so is a failed save");
    m.answer = ""; m.fail = true; m.power.awake(set("true"));
    require(m.sent.back() == answered(false, "request_failed"), "a failure inside is a refusal");
    const auto answers = m.sent.size(), asks = m.asked.size();
    m.power.awake(set("true", "not-an-id")); m.power.awake(set("true", ""));
    require(m.sent.size() == answers && m.asked.size() == asks, "a request without a valid id is neither run nor answered");
    // What it holds is told again when it is no longer what was told (changed in Host settings, or taken by
    // Windows after a refusal), only to a broker that answered the hello. No watcher thread in these: again() is
    // what the watcher calls.

    {
      bool on = false; std::vector<std::string> sent;
      host::HostPowerEnvironment environment{[](bool, bool) -> DWORD { return ERROR_SUCCESS; }, [] { return std::vector<host::WakeAdapter>{{"D8:BB:C1:12:34:56", true, true, "{wired}"}}; }};
      environment.awake = [&on] { return on; };
      environment.setAwake = [&on](bool want) -> const char* { on = want; return ""; };
      host::HostPower power{environment, [&sent](const std::string& message) { sent.push_back(message); }, std::chrono::milliseconds(0)};
      require(!power.again(), "nothing is told again before the first hello");
      (void)power.hello();
      on = true;
      require(!power.again(), "a broker that did not answer the hello is not told again");
      power.ready();
      const auto told = power.again();
      require(told && *told == helloStart + ",\"awake\":{\"protocol\":\"host-awake-v1\",\"enabled\":true}}", "a choice changed at the PC is told with the whole hello");
      require(!power.again(), "and told once");
      power.awake(set("false"));
      require(sent.size() == 1 && !power.again(), "what an answer told is not told again");
      on = true;
      require(power.again().has_value() && !power.again(), "a later change is told again, once");
      (void)power.hello(); on = false;
      require(!power.again(), "a new channel's broker must answer again first");
    }
    // The telling order, with the real watcher thread: a look that read "off" while an app's request was being
    // answered "on" must not tell the broker "off" after that answer.
    {
      std::atomic<bool> on{false}, armed{false}, entered{false}, answeredOn{false}; std::mutex guard; std::vector<std::string> sent;
      const auto here = std::this_thread::get_id();
      host::HostPowerEnvironment environment{[](bool, bool) -> DWORD { return ERROR_SUCCESS; }, [] { return std::vector<host::WakeAdapter>{{"D8:BB:C1:12:34:56", true, true, "{wired}"}}; }};
      environment.awake = [&] {
        const bool value = on.load();
        if (std::this_thread::get_id() != here && armed.exchange(false)) {
          // The watcher has read "off": the answer to "on" may pass it now, if anything lets it.
          entered = true;
          for (int i = 0; i < 300 && !answeredOn; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return value;
      };
      environment.setAwake = [&on](bool want) -> const char* { on = want; return ""; };
      host::HostPower power{environment, [&](const std::string& message) { std::lock_guard lock(guard); sent.push_back(message); }, std::chrono::milliseconds(5)};
      (void)power.hello(); power.ready();
      armed = true;
      for (int i = 0; i < 3000 && !entered; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      require(entered, "the watcher looks by itself");
      power.awake(set("true")); answeredOn = true;
      std::this_thread::sleep_for(std::chrono::milliseconds(80));
      power.stop();
      std::lock_guard lock(guard);
      require(!sent.empty() && sent.front() == answered(true, ""), "the request is answered with what holds");
      require(std::none_of(sent.begin(), sent.end(), [](const std::string& message) { return message.find("\"enabled\":false") != std::string::npos; }), "nothing read before the answer is told after it");
    }
    Fixture plain;
    require(plain.power.hello().find("\"awake\"") == std::string::npos, "a Host that cannot keep its machine awake does not say it can");
    plain.power.awake(set("true"));
    require(plain.sent == std::vector<std::string>{answered(false, "invalid_request")}, "and refuses the request");
    Relay both;
    require(both.power.hello().find("\"awake\"") == std::string::npos && both.power.hello().ends_with("\"own\":[\"" + keyA + "\"]}}"), "the relay networks alone add no awake field");
  }
  {
    // The real request to Windows, made and taken back at once. Windows' own execution state must show it while
    // it holds (another program may hold one of its own before and after: those two values are only printed).
    const auto state = [] { ULONG flags = 0; return CallNtPowerInformation(SystemExecutionState, nullptr, 0, &flags, sizeof flags) == 0 ? std::optional<ULONG>(flags) : std::nullopt; };
    const auto before = state();
    const bool made = host::windowsAwakeRequest(true);
    const auto during = state();
    const bool takenBack = host::windowsAwakeRequest(false);
    const auto after = state();
    require(made && takenBack, "Windows takes the power request and gives it back");
    require(during && (*during & ES_SYSTEM_REQUIRED), "while it holds, Windows' execution state says the system is required");
    std::cout << "system required (Windows' execution state) before, during, after the request: " << (before ? int((*before & ES_SYSTEM_REQUIRED) != 0) : -1) << ' ' << (during ? int((*during & ES_SYSTEM_REQUIRED) != 0) : -1) << ' ' << (after ? int((*after & ES_SYSTEM_REQUIRED) != 0) : -1) << '\n';
    const bool second = host::windowsAwakeRequest(true) && host::windowsAwakeRequest(false);
    require(second, "and a second time with the same request object");
  }
  {
    // Read only: this machine's networks, then one real send on each for an address no adapter has (locally
    // administered 02:..): the packets must leave through Windows.
    const auto networks = host::windowsRelayNetworks();
    bool valid = networks.size() <= 8;
    for (const auto& network : networks) valid = valid && host::wakeRelayKeyValid(network.key) && !network.adapter.empty() && network.address != host::Ipv4{} && network.broadcast != host::Ipv4{} && network.address != network.broadcast;
    require(valid, "real networks are at most eight, each with a key, an adapter and a broadcast address");
    std::cout << "networks with a known gateway on this machine: " << networks.size() << '\n';
    const auto wired = host::windowsWakeAdapters();
    const auto told = host::wakeRelayOf(networks, wired);
    std::cout << "of them the wake adapters' own: " << told.own.size() << '\n';
    // HostPower::again reads the networks with each heartbeat on the thread that sends: what one read costs here.
    double longest = 0, total = 0; const int reads = 50;
    for (int i = 0; i < reads; ++i) {
      const auto started = std::chrono::steady_clock::now();
      const auto again = host::windowsRelayNetworks();
      const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
      longest = std::max(longest, ms); total += ms;
      if (i == 0) require(again.size() == networks.size(), "a second read names as many networks");
    }
    std::cout << "one read of the networks: " << total / reads << " ms on average, " << longest << " ms at most (" << reads << " reads)\n";
    for (const auto& network : networks) {
      const int taken = host::windowsWakeBroadcast(network, {host::Mac{0x02, 0x00, 0x00, 0x00, 0x00, 0x01}});
      std::cout << "real send: " << taken << " of 6 packets\n";
      require(taken == 6, "the real send hands all six packets to the network");
    }
  }
  {
    // Read only: this machine's wired adapters (no setting is changed).
    const auto adapters = host::windowsWakeAdapters();
    const std::regex mac("[0-9A-F]{2}(:[0-9A-F]{2}){5}");
    bool valid = adapters.size() <= 8;
    for (const auto& adapter : adapters) valid = valid && std::regex_match(adapter.mac, mac);
    require(valid, "real wired adapters are at most eight upper-case MACs");
    std::cout << "wired adapters on this machine: " << adapters.size() << '\n';
    require(host::hostPowerHello(adapters).starts_with("{\"type\":\"host.power.hello\""), "the real list forms a hello");
  }
  std::cout << checks << " checks, " << failures << " failures\n";
  return failures ? 1 : 0;
}
