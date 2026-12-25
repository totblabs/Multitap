// host-resume-v1 (host_resume.hpp): which lost channels keep the stream, what
// the next channel offers the Broker, and when the hold ends.
#include "host_resume.hpp"
#include "broker_reconnect.hpp"
#include <iostream>
#include <stdexcept>
#include <vector>
using namespace host;
namespace {
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
const std::string session = "0b5a8f0e-4c1f-4f7e-9c11-2f5a7d9e1c3b";
// A channel whose first ACK offered the protocol (or not).
void acknowledgedChannel(HostResumeHold& hold, bool resumable) { bool stop = false; hold.channel(); (void)hold.acknowledged(resumable, "", stop); }
}
int main() {
  try {
    int passed = 0;
    { // A transport loss of a granted stream is kept; a refusal or a deliberate end is not.
      for (const char* failure : {"transport_closed", "network_unavailable", "tls_failed", "server_unavailable"}) {
        HostResumeHold hold; acknowledgedChannel(hold, true);
        require(hold.lost(true, failure, 1000) && hold.held(), "A lost channel did not keep the stream");
      }
      for (const char* failure : {"protocol_rejected", "authorization_failed"}) {
        HostResumeHold hold; acknowledgedChannel(hold, true);
        require(!hold.lost(true, failure, 1000) && !hold.held(), "A refused channel kept the stream");
      }
      HostResumeHold idle; acknowledgedChannel(idle, true);
      require(!idle.lost(false, "transport_closed", 1000), "A Host without a stream held something");
      HostResumeHold released; acknowledgedChannel(released, false);
      require(!released.lost(true, "transport_closed", 1000), "A stream of a released Broker was kept");
      ++passed;
    }
    { // The next channel offers the kept stream once; the Broker's answer releases it.
      HostResumeHold hold; acknowledgedChannel(hold, true);
      require(hold.lost(true, "transport_closed", 1000), "Not held");
      hold.channel();
      require(hold.lost(true, "network_unavailable", 3000), "A failed reconnect ended the hold");
      hold.channel(); bool stop = true;
      const auto offer = hold.acknowledged(true, session, stop);
      require(!stop && offer && *offer == "{\"type\":\"host.session.resume\",\"sessions\":[\"" + session + "\"]}", "The kept stream was not offered");
      require(!hold.acknowledged(true, session, stop) && !stop, "A second ACK on the same channel offered it again");
      require(!hold.resumed("other", session) && hold.held(), "Another session's answer released the hold");
      require(hold.resumed(session, session) && !hold.held(), "The Broker's answer did not release the hold");
      ++passed;
    }
    { // With nothing kept the offer is empty, so a Broker ends a waiting session at once.
      HostResumeHold hold; bool stop = true;
      hold.channel();
      const auto offer = hold.acknowledged(true, session, stop);
      require(!stop && offer && *offer == "{\"type\":\"host.session.resume\",\"sessions\":[]}", "An idle Host did not say it kept nothing");
      ++passed;
    }
    { // A Broker that cannot resume ends the kept stream.
      HostResumeHold hold; acknowledgedChannel(hold, true);
      require(hold.lost(true, "transport_closed", 1000), "Not held");
      hold.channel(); bool stop = false;
      require(!hold.acknowledged(false, session, stop) && stop && !hold.held(), "A released Broker's ACK kept the stream");
      ++passed;
    }
    { // The hold ends by itself.
      HostResumeHold hold; acknowledgedChannel(hold, true);
      require(hold.lost(true, "transport_closed", 1000), "Not held");
      require(!hold.expired(1000 + HostResumeHold::holdMs - 1) && hold.expired(1000 + HostResumeHold::holdMs), "The hold did not end after holdMs");
      hold.clear();
      require(!hold.held() && !hold.expired(1000 + 2 * HostResumeHold::holdMs), "A cleared hold stayed");
      ++passed;
    }
    // Restart recovery (broker_reconnect.hpp): the waits between dials.
    { // Any end other than a broker restart keeps the released fixed 2 s.
      BrokerReconnectWait wait;
      for (uint64_t now = 0; now < 10; ++now) require(wait.next(false, now * 3000, uint32_t(now)) == 2000, "An ordinary end lost the released 2 s");
      ++passed;
    }
    { // A restart: 250 ms, 500 ms, then 1 s steps within 80-120 % (jitter), capped, then 2 s.
      for (const uint32_t random : {0u, 500u, 1000u, 123456789u}) {
        BrokerReconnectWait wait; uint64_t now = 1000;
        for (size_t step = 0; step < BrokerReconnectWait::restartMs.size(); ++step) {
          const uint32_t base = BrokerReconnectWait::restartMs[step], value = wait.next(step == 0, now, random);
          require(value >= base * 4 / 5 && value <= base * 6 / 5, "A restart step left its jitter band");
          now += value;
        }
        require(wait.next(false, now, random) == 2000 && !wait.restarting(), "The restart steps were not capped");
      }
      BrokerReconnectWait spread; require(spread.next(true, 0, 0) == 200 && BrokerReconnectWait().next(true, 0, 1000) == 300, "The jitter does not spread the first dial");
      ++passed;
    }
    { // With a stream kept for the next channel: every 250 ms for 8 s, every 500 ms while the app still waits (15 s), then 2 s.
      for (const uint32_t random : {0u, 500u, 1000u, 123456789u}) {
        BrokerReconnectWait wait; uint64_t now = 1000;
        for (size_t step = 0; step < BrokerReconnectWait::heldDials + BrokerReconnectWait::heldLateDials; ++step) {
          const uint32_t base = step < BrokerReconnectWait::heldDials ? 250 : 500, value = wait.next(step == 0, now, random, true);
          require(value >= base * 4 / 5 && value <= base * 6 / 5 && wait.connectMs() == 2000, "A step of a kept stream left its jitter band");
          now += value;
        }
        require(random != 500 || now == 16000, "The steps of a kept stream do not last as long as the app waits");
        require(wait.next(false, now, random, true) == 2000 && !wait.restarting(), "The steps of a kept stream were not capped");
      }
      require(BrokerReconnectWait().next(false, 0, 500, true) == 2000, "An ordinary end was dialled fast for a kept stream");
      // The stream ended while the broker was away: nobody waits for this Host any more.
      BrokerReconnectWait ended; for (size_t step = 0; step < 10; ++step) ended.next(step == 0, step * 250, 500, true);
      require(ended.next(false, 2500, 500, false) == 2000 && !ended.restarting(), "The close steps outlived the stream");
      ++passed;
    }
    { // A dial that got through ends the steps. A channel lost again soon after is dialled fast too, three times in
      // rearmMs: a broker that keeps closing with 1012 is not dialled faster than once per 15 s on average.
      BrokerReconnectWait wait;
      for (const uint64_t at : {0u, 1000u, 9000u}) {
        require(wait.next(true, at, 500) == 250 && wait.next(false, at + 250, 500) == 500, "A channel lost again soon did not start its steps anew");
        wait.connected();
      }
      require(wait.next(true, 14000, 500) == 2000 && wait.next(true, BrokerReconnectWait::rearmMs - 1, 500) == 2000, "A fourth loss within rearmMs was dialled fast");
      require(wait.next(true, BrokerReconnectWait::rearmMs, 500) == 250, "A later restart did not dial fast again"); wait.connected();
      require(wait.next(true, BrokerReconnectWait::rearmMs + 999, 500) == 2000 && wait.next(true, BrokerReconnectWait::rearmMs + 1000, 500) == 250, "The second loss was not counted from its own time");
      // Closed with 1012 as soon as it is back, for ten minutes.
      BrokerReconnectWait flood; unsigned fast = 0; for (uint64_t now = 0; now < 600000;) { const auto value = flood.next(true, now, 500); fast += value < 2000; flood.connected(); now += value + 20; }
      require(fast <= 600000 / 15000 + BrokerReconnectWait::sequences, "A broker that keeps closing was dialled faster than once per 15 s on average");
      ++passed;
    }
    { // A dial of a fast sequence waits less long for a connection; every other dial keeps the released 8 s.
      BrokerReconnectWait wait;
      require(wait.connectMs() == 8000, "The first dial lost the released connection wait");
      wait.next(false, 0, 500); require(wait.connectMs() == 8000, "An ordinary end shortened the connection wait");
      wait.next(true, 20000, 500); require(wait.connectMs() == 2000, "A lost channel kept the long connection wait");
      for (size_t step = 1; step < BrokerReconnectWait::restartMs.size(); ++step) { wait.next(false, 20000 + step * 1000, 500); require(wait.connectMs() == 2000, "A dial of the sequence took the long wait"); }
      wait.next(false, 30000, 500); require(wait.connectMs() == 8000, "The short wait outlasted the sequence: a slow path could never connect");
      BrokerReconnectWait back; back.next(true, 0, 500); back.connected(); require(back.connectMs() == 8000, "The short wait outlasted the connection");
      ++passed;
    }
    { // Which ends are lost channels: no close frame, and a first close that was a transport failure.
      for (const char* first : {"send_failed", "heartbeat_timeout", "send_queue_stalled"})
        require(hostChannelLost(first, 0, 0) && hostChannelLost(first, 12017, 0) && !hostChannelLost(first, 12017, 1000), "A transport failure misread");
      require(hostChannelLost("transport_closed", 12030, 0) && !hostChannelLost("transport_closed", 0, 0) && !hostChannelLost("transport_closed", 12030, 1001), "A receive end misread");
      for (const char* first : {"", "protocol_rejected", "service_stopping", "network_unavailable", "Transport_closed"})
        require(!hostChannelLost(first, 12030, 0), "A deliberate end or a failed dial was taken for a lost channel");
      ++passed;
    }
    { // Which ends are restarts: 1012, or the broker's server_stopping at most 5 s before.
      require(brokerRestartClose(1012, 0, 100) && !brokerRestartClose(1000, 0, 100) && !brokerRestartClose(1001, 0, 100) && !brokerRestartClose(0, 0, 100), "Close status misread");
      require(brokerRestartClose(0, 1000, 6000) && !brokerRestartClose(0, 1000, 6001) && !brokerRestartClose(0, 7000, 6000), "server_stopping window misread");
      ++passed;
    }
    { // Simulated (no network): the broker is down for `down` ms after it closed the
      // channel; a failed dial costs 20 ms. The dial that reaches it, released 2 s
      // steps against the restart steps (jitter at its middle).
      const auto reconnectAt = [](uint64_t down, bool fast) {
        BrokerReconnectWait wait; uint64_t now = 0; bool restart = fast;
        for (;;) { now += wait.next(restart, now, 500); restart = false; if (now >= down) return now; now += 20; }
      };
      std::string rows;
      for (const uint64_t down : {300u, 800u, 1500u, 2500u, 3500u}) {
        const uint64_t old = reconnectAt(down, false), now = reconnectAt(down, true);
        require(now <= old, "The restart steps reconnected later than the released wait");
        rows += std::string(rows.empty() ? "" : ",") + "{\"downMs\":" + std::to_string(down) + ",\"beforeMs\":" + std::to_string(old) + ",\"afterMs\":" + std::to_string(now) + "}";
      }
      // The wait after the broker is back, averaged over outages of 10 ms to 4 s.
      uint64_t lateBefore = 0, lateAfter = 0, samples = 0;
      for (uint64_t down = 10; down <= 4000; down += 10, ++samples) { lateBefore += reconnectAt(down, false) - down; lateAfter += reconnectAt(down, true) - down; }
      require(lateAfter * 10 <= lateBefore * 6, "The restart steps did not cut the wait after the broker was back");
      std::cout << "{\"simulated\":true,\"hostReconnectAfterBrokerRestart\":[" << rows << "],\"meanLateMs\":{\"before\":" << lateBefore / samples << ",\"after\":" << lateAfter / samples << "}}\n";
      ++passed;
    }
    { // Simulated (no network): a broker update with a stream kept. The broker is away for about a second (1.2.105), or as
      // long as the updates before it (3.3 s); a refused dial costs 20 ms. Jitter at its middle.
      const auto reconnectAt = [](uint64_t down, bool held) {
        BrokerReconnectWait wait; uint64_t now = 0; bool restart = true;
        for (;;) { now += wait.next(restart, now, 500, held); restart = false; if (now >= down) return now; now += 20; }
      };
      std::string rows; uint64_t late = 0, lateHeld = 0, samples = 0;
      for (const uint64_t down : {900u, 1200u, 1500u, 3300u, 6000u}) {
        const uint64_t before = reconnectAt(down, false), after = reconnectAt(down, true);
        require(after < down + 270, "A Host with a stream was late for its broker");
        rows += std::string(rows.empty() ? "" : ",") + "{\"downMs\":" + std::to_string(down) + ",\"beforeMs\":" + std::to_string(before) + ",\"afterMs\":" + std::to_string(after) + "}";
      }
      for (uint64_t down = 10; down <= 8000; down += 10, ++samples) { late += reconnectAt(down, false) - down; lateHeld += reconnectAt(down, true) - down; }
      require(lateHeld * 4 <= late, "The steps of a kept stream did not cut the wait after the broker was back");
      std::cout << "{\"simulated\":true,\"hostReconnectWithStreamKept\":[" << rows << "],\"meanLateMs\":{\"before\":" << late / samples << ",\"after\":" << lateHeld / samples << "}}\n";
      ++passed;
    }
    { // Simulated (no network): a lost channel the broker let go of `down` ms after the Host saw the end (field
      // 11-30 to 12-06: within 0.3 s, once 5.4 s); a refused dial costs 20 ms. Jitter at its middle.
      const auto reconnectAt = [](uint64_t down, bool fast) {
        BrokerReconnectWait wait; uint64_t now = 0; bool lost = fast;
        for (;;) { now += wait.next(lost, now, 500); lost = false; if (now >= down) return now; now += 20; }
      };
      std::string rows;
      for (const uint64_t down : {0u, 50u, 300u, 1500u, 5400u}) {
        const uint64_t before = reconnectAt(down, false), after = reconnectAt(down, true);
        rows += std::string(rows.empty() ? "" : ",") + "{\"brokerLateMs\":" + std::to_string(down) + ",\"beforeMs\":" + std::to_string(before) + ",\"afterMs\":" + std::to_string(after) + "}";
      }
      require(reconnectAt(0, true) == 250 && reconnectAt(50, true) == 250 && reconnectAt(300, true) < reconnectAt(300, false) / 2, "A lost channel the broker already let go of was not dialled again at once");
      std::cout << "{\"simulated\":true,\"hostReconnectAfterLostChannel\":[" << rows << "]}\n";
      ++passed;
    }
    std::cout << "Host resume checks passed: " << passed << '\n';
    return 0;
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
