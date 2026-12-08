// ClipboardReconnect (clipboard_reconnect.hpp, clipboard-redial-v1): a session keeps
// its clipboard for as long as it lives. Fresh pairs after 1, 2 and 4 seconds, then
// every 15 seconds; a pair that stayed ready for ten seconds starts the count again and
// one that fell at once does not; nothing is dialled while the stream is held
// (host-resume-v1) and the resumed stream starts from the first delay; a final end is
// never dialled, whatever comes later.
#include "clipboard_reconnect.hpp"
#include <iostream>
#include <stdexcept>
#include <vector>
using namespace host;
namespace {
using Step = ClipboardReconnect::Step;
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
// The delays of `count` retries in a row (ms); throws when one is not granted.
std::vector<long long> delays(ClipboardReconnect& reconnect, int count) {
  std::vector<long long> out;
  for (int n = 0; n < count; ++n) {
    std::chrono::milliseconds delay{};
    require(reconnect.next(true, delay) == Step::retry, "A retry was not granted");
    out.push_back(delay.count());
  }
  return out;
}
}
int main() {
  try {
    int passed = 0;
    { // 1, 2 and 4 seconds, then every 15 seconds for as long as the session lives.
      ClipboardReconnect reconnect;
      require(delays(reconnect, 3) == std::vector<long long>{1000, 2000, 4000}, "The first three retries are not after 1, 2 and 4 s");
      for (int n = 0; n < 500; ++n) {
        std::chrono::milliseconds delay{};
        require(reconnect.next(true, delay) == Step::retry && delay == ClipboardReconnect::steadyDelay && delay.count() == 15000, "A later retry is not after 15 s");
      }
      require(!reconnect.waiting(), "A channel that keeps dialling is waiting");
      ++passed;
    }
    { // A pair that stayed ready for the settling time starts the count again: the fourth loss of a long session is
      // dialled after one second, like the first.
      using namespace std::chrono_literals;
      require(ClipboardReconnect::settled == 10000ms, "The settling time is not ten seconds");
      ClipboardReconnect reconnect;
      ClipboardReconnect::Time now{};
      for (int loss = 0; loss < 40; ++loss) {
        reconnect.ended(now);
        require(delays(reconnect, 1) == std::vector<long long>{1000}, "A loss after a working pair did not start from the first delay");
        now += 1000ms; reconnect.ready(now);
        now += ClipboardReconnect::settled;
      }
      // Dials that fail in a row are not a working pair: the count goes on, and one pair that lasted ends it.
      reconnect.ended(now);
      require(delays(reconnect, 1) == std::vector<long long>{1000}, "The loss after the last working pair was not dialled after 1 s");
      for (long long expected : {2000, 4000, 15000, 15000}) {
        now += 20000ms; reconnect.ended(now);
        require(delays(reconnect, 1) == std::vector<long long>{expected}, "Failures in a row did not back off");
      }
      now += 15000ms; reconnect.ready(now); now += 10000ms; reconnect.ended(now);
      require(delays(reconnect, 1) == std::vector<long long>{1000}, "A pair that lasted after the steady dials did not start the count again");
      now += 1000ms; reconnect.ended(now);
      require(delays(reconnect, 1) == std::vector<long long>{2000}, "A dial that got no pair started the count again");
      ++passed;
    }
    { // A pair that got ready and fell before the settling time does not start the count again: a channel that
      // keeps falling is dialled every 15 seconds, not every second. The time counts from the first ready of a pair.
      using namespace std::chrono_literals;
      ClipboardReconnect reconnect;
      ClipboardReconnect::Time now{};
      std::vector<long long> seen;
      for (int loss = 0; loss < 8; ++loss) {
        reconnect.ended(now);
        seen.push_back(delays(reconnect, 1).front());
        now += 1000ms; reconnect.ready(now);
        now += ClipboardReconnect::settled - 1ms;
      }
      require(seen == std::vector<long long>({1000, 2000, 4000, 15000, 15000, 15000, 15000, 15000}), "A pair that fell at once started the count again");
      reconnect.ended(now);
      require(delays(reconnect, 1) == std::vector<long long>{15000}, "The ninth pair that fell at once started the count again");
      // The settling time itself is enough, counted from the first ready of the pair.
      now += 15000ms; reconnect.ready(now); now += 6000ms; reconnect.ready(now); now += 4000ms; reconnect.ended(now);
      require(delays(reconnect, 1) == std::vector<long long>{1000}, "A second ready of the same pair moved the start of its time");
      // An end without a ready pair before it never counts, however late it comes.
      now += 3600s; reconnect.ended(now);
      require(delays(reconnect, 1) == std::vector<long long>{2000}, "A pair that was never ready started the count again");
      ++passed;
    }
    { // A final end (a narrower grant, a protocol failure, an overflow) ends the channel at once, and nothing brings it back.
      ClipboardReconnect reconnect;
      std::chrono::milliseconds delay{};
      require(reconnect.next(false, delay) == Step::stop && !reconnect.waiting(), "A final end was retried");
      require(!reconnect.resumed(), "A resume restarted a channel that ended for good");
      ClipboardReconnect held;
      held.away();
      require(held.next(false, delay) == Step::stop && !held.waiting(), "A final end during the hold was kept waiting");
      require(!held.resumed(), "A resume restarted a channel that ended for good during the hold");
      ++passed;
    }
    { // While the stream is held nothing is dialled: the channel waits, however often it ends.
      ClipboardReconnect reconnect;
      std::chrono::milliseconds delay{};
      reconnect.away();
      for (int i = 0; i < 8; ++i) require(reconnect.next(true, delay) == Step::wait, "A dial was granted while the stream was away");
      require(reconnect.waiting(), "The held channel is not waiting");
      // The stream continues: from the first delay.
      require(reconnect.resumed() && !reconnect.waiting(), "The resumed stream did not restart the waiting channel");
      require(delays(reconnect, 4) == std::vector<long long>({1000, 2000, 4000, 15000}), "The resumed channel did not start from the first delay");
      ++passed;
    }
    { // Dials that failed before the hold was noticed do not slow the resumed stream down.
      ClipboardReconnect reconnect;
      std::chrono::milliseconds delay{};
      require(delays(reconnect, 5).back() == 15000, "Five failures were not at the steady delay");
      reconnect.away();
      require(reconnect.next(true, delay) == Step::wait, "A dial was granted while the stream was away");
      require(reconnect.resumed(), "The resumed stream did not restart the channel");
      require(delays(reconnect, 1) == std::vector<long long>{1000}, "The resumed channel kept the count from before the hold");
      ++passed;
    }
    { // A resume with nothing waiting changes nothing: a live channel keeps its own count.
      ClipboardReconnect reconnect;
      require(delays(reconnect, 1) == std::vector<long long>{1000}, "The first retry was not granted");
      reconnect.away();
      require(!reconnect.resumed(), "A resume restarted a channel that was not waiting");
      require(delays(reconnect, 1) == std::vector<long long>{2000}, "A resume without a waiting channel changed the count");
      ++passed;
    }
    { // The reasons of a pair the relay ended: the transport, the absent stream and its own "not now" are outlived.
      for (const char* reason : {"clipboard_transport_closed", "clipboard_pair_timeout", "clipboard_timeout", "clipboard_stream_away", "clipboard_unavailable", "redirect_unavailable"})
        require(ClipboardReconnect::transientReason(reason), "An end the session outlives was final");
      for (const char* reason : {"clipboard_policy_changed", "authorization_revoked", "session_ended", "clipboard_invalid_message", "clipboard_session_limit", "clipboard_commit_uncertain", "server_stopping", "", "clipboard_unavailable2", "CLIPBOARD_UNAVAILABLE"})
        require(!ClipboardReconnect::transientReason(reason), "A final end was retried");
      ClipboardReconnect reconnect;
      std::chrono::milliseconds delay{};
      require(!reconnect.isAway(), "A fresh channel is away");
      // The client left: the pair ends with the reason, and the channel waits for it instead of dialling.
      reconnect.away();
      require(reconnect.isAway() && reconnect.next(ClipboardReconnect::transientReason("clipboard_stream_away"), delay) == Step::wait, "The channel dialled while the client was away");
      require(reconnect.resumed() && !reconnect.isAway() && delays(reconnect, 1) == std::vector<long long>{1000}, "The returned client did not restart the channel");
      ++passed;
    }
    { // A refused dial. "Not now" in every form a relay answers it is dialled again; "never again" and what is no answer of the relay are not.
      for (const unsigned status : {401u, 408u, 409u, 429u, 502u, 503u, 504u}) require(ClipboardReconnect::retryStatus(status), "A dial refused for the moment was final");
      for (const unsigned status : {0u, 101u, 200u, 301u, 302u, 400u, 403u, 404u, 405u, 410u, 426u, 500u, 501u, 505u}) require(!ClipboardReconnect::retryStatus(status), "A final refusal was dialled again");
      ++passed;
    }
    { // The probe of a plain-HTTP server before a dial: no answer and a gateway's "not now" are dialled again, any other answer is final.
      for (const unsigned status : {0u, 200u, 404u, 500u, 503u}) require(ClipboardReconnect::probeRetry(true, status), "A probe that got no answer was final");
      for (const unsigned status : {408u, 429u, 502u, 503u, 504u}) require(ClipboardReconnect::probeRetry(false, status), "A probe answered \"not now\" was final");
      for (const unsigned status : {0u, 301u, 400u, 401u, 403u, 404u, 409u, 500u, 501u}) require(!ClipboardReconnect::probeRetry(false, status), "A probe answered by something else was dialled again");
      ++passed;
    }
    { // The close frame after the pair's messages: its reason decides, and a final reason said earlier stays final.
      require(ClipboardReconnect::closeRetry(true, "clipboard_transport_closed") && ClipboardReconnect::closeRetry(true, "clipboard_unavailable"), "A transient close was final");
      require(!ClipboardReconnect::closeRetry(true, "clipboard_policy_changed") && !ClipboardReconnect::closeRetry(true, ""), "A final close was retried");
      require(!ClipboardReconnect::closeRetry(false, "clipboard_transport_closed") && !ClipboardReconnect::closeRetry(false, "clipboard_stream_away"), "A close frame took back a final end");
      ++passed;
    }
    { // Without the steady dials (the print, drive and USB channels): three, then it waits for a resume or a pair that worked.
      ClipboardReconnect bounded{false};
      std::chrono::milliseconds delay{};
      require(delays(bounded, 3) == std::vector<long long>({1000, 2000, 4000}), "The bounded three are not after 1, 2 and 4 s");
      for (int n = 0; n < 4; ++n) require(bounded.next(true, delay) == Step::wait && bounded.waiting(), "A fourth attempt was granted");
      require(bounded.resumed() && delays(bounded, 3) == std::vector<long long>({1000, 2000, 4000}) && bounded.next(true, delay) == Step::wait, "The resumed stream did not give exactly one fresh set");
      // A pair that worked gives the set back without a resume.
      ClipboardReconnect lived{false};
      for (int loss = 0; loss < 12; ++loss) { require(delays(lived, 1) == std::vector<long long>{1000}, "A loss after a working pair was not dialled"); lived.paired(); }
      require(delays(lived, 3).back() == 4000 && lived.next(true, delay) == Step::wait, "Failures in a row were not bounded");
      require(lived.next(false, delay) == Step::stop, "A final end was kept waiting");
      ++passed;
    }
    std::cout << "{\"kind\":\"host-clipboard-reconnect\",\"passed\":" << passed << "}\n";
    return 0;
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
