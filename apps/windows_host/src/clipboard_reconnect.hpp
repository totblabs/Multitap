#pragma once
#include <chrono>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <string>

namespace host {
class ClipboardPairGeneration {
 public:
  static constexpr uint64_t maximum=9007199254740991ULL;
  bool advance(){const auto old=value_.load();if(old>=maximum)return false;value_=old+1;return true;}
  uint64_t current()const{return value_.load();}
  bool accepts(uint64_t expected)const{return expected!=0&&expected==value_.load();}
 private:
  std::atomic<uint64_t> value_{0};
};
inline uint64_t clipboardGenerationNumber(double value){
  return std::isfinite(value)&&value>0&&value<=double(ClipboardPairGeneration::maximum)&&std::floor(value)==value?uint64_t(value):0;
}
// A streaming session keeps its clipboard for as long as it lives (clipboard-redial-v1).
// A pair that ended for a reason the session outlives is dialled again: after 1, 2 and 4
// seconds, then every `steadyDelay`, and a pair that stayed ready for `settled` starts the
// count again. One that got ready and fell at once does not: a channel that keeps falling
// is dialled four times a minute, not every second. Such reasons are the transport, a pair
// that never got ready, a relay that says "not now", and a dial that failed or was refused
// without a word against the channel.
// Never resume a transfer or relax authorization: every dial repeats the authenticated
// negotiation of a first pair. What the relay or this Host ended for a reason of its own (a
// narrower grant, a revoked login, a protocol failure, an overflow) ends the channel for the
// session, and nothing brings it back.
//
// Before, a session had three attempts in all, never given back by a pair that worked, and
// any refused dial was final. A session of hours lost its clipboard at the third transport
// loss (a TLS proxy that reloads takes every side channel with it), and one bad moment was
// enough: in the field a path paused three times in fifteen seconds, the dial one second
// after the first loss failed, and the clipboard stayed off until the next connection.
//
// host-resume-v1 (host_resume.hpp): while the stream itself is held through a lost broker
// channel, the clipboard channel is lost with it, and a failed dial says nothing about the
// channel. The channel waits instead of dialling, and the resumed stream starts it again
// from the first delay.
//
// The print, drive and USB channels (channel_redial.hpp) share the delays and the hold but not the
// steady dials: their client stops after three failures in a row and has a panel that says so, and a
// Host that kept dialling alone would pair with nobody. `steady` false is their bound: after the
// quick attempts the channel waits, until the stream resumes or a pair has worked (paired()).
// Not thread-safe: ClipboardChannel and ChannelRedial call it under their mutex.
class ClipboardReconnect {
 public:
  enum class Step { retry, wait, stop };
  explicit ClipboardReconnect(bool steady=true):steady_(steady){}
  static constexpr unsigned quickAttempts=3;
  static constexpr std::chrono::milliseconds steadyDelay{15000};
  static constexpr std::chrono::milliseconds settled{10000};
  using Time=std::chrono::steady_clock::time_point;
  // The reason of a pair the relay ended that the session outlives.
  // clipboard_stream_away: channel-resume-v1 (channel_redial.hpp), the client or this Host is away.
  // clipboard_unavailable, redirect_unavailable: the relay's own "not now" (this Host's display was not ready when it
  // looked, a side's socket was not open), as a pair's end and as the close of a socket it had just accepted.
  static bool transientReason(const std::string& reason) {
    return reason=="clipboard_transport_closed"||reason=="clipboard_pair_timeout"||reason=="clipboard_timeout"||reason=="clipboard_stream_away"||
      reason=="clipboard_unavailable"||reason=="redirect_unavailable";
  }
  // The HTTP status of a refused dial that says nothing against the channel. 401 and 409 are what released
  // relays answer while the clipboard is not available at that moment, or while they still hold this Host's
  // old socket; a session that really ended stops the channel itself (ClipboardChannel::stop). 429 and the
  // 5xx of a gateway are a proxy's "not now". 403 is the relay's "never again in this session", and
  // anything else is not an answer of the relay.
  static bool retryStatus(unsigned status) {
    return status==401||status==408||status==409||status==429||status==502||status==503||status==504;
  }
  // The probe of a server reached over plain HTTP, made before every dial, failed: no answer (the network), or an
  // answer that was not 200 and named no reason. No answer and a gateway's "not now" say as little against the
  // channel as the same from the dial itself; any other answer is not this server's and ends the channel.
  static bool probeRetry(bool network,unsigned status) {
    return network||status==408||status==429||status==502||status==503||status==504;
  }
  // The close frame of a pair, after what its messages said (`before`: false once a clipboard.error named a
  // final reason). A close that names a reason decides by it; a final reason is never made transient again.
  static bool closeRetry(bool before,const std::string& reason) { return before&&transientReason(reason); }
  // The stream is held: its broker channel is away.
  void away(){away_=true;}
  // The held stream continues. True: a waiting channel dials again (ask next()).
  bool resumed(){
    away_=false;
    if(!waiting_)return false;
    waiting_=false;attempts_=0;return true;
  }
  // The pair is ready (clipboard.ready), and it ended. One that stayed ready for `settled` starts the count again.
  void ready(Time now){if(!ready_){ready_=true;readyAt_=now;}}
  void ended(Time now){if(ready_&&now-readyAt_>=settled)attempts_=0;ready_=false;}
  // A pair of this session lived long enough (ChannelRedial measures its own): the next loss starts from the first delay.
  void paired(){attempts_=0;}
  bool waiting()const{return waiting_;}
  bool isAway()const{return away_;}
  // After a pair ended. retry: dial again after `delay`. wait: until resumed().
  // stop: never again in this session.
  Step next(bool retryable,std::chrono::milliseconds& delay) {
    if(!retryable)return Step::stop;
    if(away_||(!steady_&&attempts_>=quickAttempts)){waiting_=true;return Step::wait;}
    if(attempts_<quickAttempts)delay=std::chrono::milliseconds(1000u<<attempts_++);else delay=steadyDelay;
    return Step::retry;
  }
 private:
  bool steady_;
  unsigned attempts_=0;
  bool away_=false,waiting_=false,ready_=false;
  Time readyAt_{};
};
}
