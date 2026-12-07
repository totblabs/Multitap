// The frame rate a desktop's changed pictures really come at (arrival_frame_rate.hpp). Pure rules on a synthetic clock.
#include "arrival_frame_rate.hpp"
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
long long checks = 0;
void require(bool value, const char* reason) { if (!value) throw std::runtime_error(reason); ++checks; }
constexpr uint64_t second = 1000000;
// Changed pictures at `rate` a second from `from` for `seconds`; returns the time after the last one.
uint64_t feed(host::ArrivalFrameRate& a, uint64_t from, int rate, double seconds) {
  const int frames = int(rate * seconds); uint64_t at = from;
  for (int n = 0; n < frames; ++n) { at = from + uint64_t(n) * second / uint64_t(rate); a.changed(at); }
  return from + uint64_t(seconds * second);
}
}

int main() {
  try {
    using host::ArrivalFrameRate;
    {  // A desktop that gives 60 a second to a stream paced at 113: told 113 until three busy seconds have finished, 60 from then on.
      ArrivalFrameRate a; require(a.rate(113) == 113 && !a.shown() && a.ceiling() == 60, "A stream that has shown nothing is not told its pacing");
      uint64_t t = 0; int told = 113; uint64_t loweredAt = 0;
      for (int n = 0; n < 60 * 10; ++n) { t = uint64_t(n) * second / 60; a.changed(t); const int now = a.rate(113); require(now == 113 || now == 60, "A rate that is neither the pacing nor the desktop's"); if (now != told) { require(now == 60 && !loweredAt, "The told rate went back up, or changed twice"); told = now; loweredAt = t; } }
      // The third busy second is finished by the first picture of the fourth.
      require(told == 60 && loweredAt == 3 * second, "60 a second for three seconds did not lower a stream paced at 113 at the end of the third");
      require(a.peak() == 60 && a.fastest() >= 59 && a.fastest() <= 60 && a.shown(), "What the stream showed is not 60 a second");
      // Whatever the pacing: never above it, and a stream paced at or under the shown rate is untouched.
      require(a.rate(240) == 60 && a.rate(120) == 60 && a.rate(75) == 60 && a.rate(60) == 60 && a.rate(45) == 45 && a.rate(30) == 30, "The told rate is not the lower of the pacing and the shown rate");
    }
    {  // Not busy: a 30 a second video, typing, a still screen. Nothing changes, however long.
      ArrivalFrameRate video; feed(video, 0, 30, 120); require(video.rate(113) == 113 && !video.shown() && video.peak() == 30, "30 a second lowered the rate");
      ArrivalFrameRate just; feed(just, 0, 44, 60); require(just.rate(113) == 113, "44 a second counted as busy");
      ArrivalFrameRate busy; feed(busy, 0, 45, 4.1); require(busy.rate(113) == 60, "45 a second for three seconds did not count as busy");
      ArrivalFrameRate typing; for (uint64_t t = 0; t < 600 * second; t += 180000) typing.changed(t); require(typing.rate(113) == 113, "Typing lowered the rate");
      ArrivalFrameRate still; require(still.rate(144) == 144 && still.peak() == 0 && still.fastest() == 0, "A still screen lowered the rate");
    }
    {  // The busy seconds need not follow each other, and two are not enough.
      ArrivalFrameRate a; uint64_t t = feed(a, 0, 60, 1); a.changed(t); require(a.rate(113) == 113, "One busy second lowered the rate");
      t = feed(a, 20 * second, 60, 1); a.changed(t); require(a.rate(113) == 113, "Two busy seconds lowered the rate");
      t = feed(a, 50 * second, 60, 1); require(a.rate(113) == 113, "The third busy second counted before it finished");
      a.changed(t); require(a.rate(113) == 60, "Three busy seconds apart did not lower the rate");
    }
    {  // A desktop that delivers what it is paced at keeps its rate: 120 a second, and 113 of a stream paced there.
      ArrivalFrameRate a; feed(a, 0, 120, 10); require(a.rate(120) == 120 && a.rate(113) == 113 && a.rate(144) == 120 && a.ceiling() == 120 && a.peak() == 120, "120 a second is not budgeted for 120");
      ArrivalFrameRate b; feed(b, 0, 113, 10); require(b.rate(113) == 113 && b.ceiling() == 120, "113 a second is not budgeted for its pacing");
      ArrivalFrameRate c; feed(c, 0, 240, 5); require(c.rate(240) == 240 && c.ceiling() == 240, "240 a second is not budgeted for 240");
      ArrivalFrameRate d; feed(d, 0, 300, 5); require(d.rate(240) == 240 && d.ceiling() == 240, "More than every standard rate is not the highest");
    }
    {  // The standard rates: a tenth above one in a second is still that rate, more is the next.
      ArrivalFrameRate a; feed(a, 0, 66, 5); require(a.peak() == 66 && a.rate(113) == 60, "66 in a second is not 60");
      ArrivalFrameRate b; feed(b, 0, 67, 5); require(b.rate(113) == 75, "67 in a second is not 75");
      ArrivalFrameRate c; feed(c, 0, 75, 5); require(c.rate(113) == 75 && c.rate(240) == 75, "75 a second is not 75");
      ArrivalFrameRate d; feed(d, 0, 90, 5); require(d.rate(113) == 90 && d.rate(144) == 90, "90 a second is not 90");
      ArrivalFrameRate e; feed(e, 0, 100, 5); require(e.rate(113) == 113 && e.rate(144) == 120, "100 a second is not 120");
    }
    {  // Seen once stays seen. A tenth of a second at 120 before anything else: 60 a second afterwards never lowers the rate.
      ArrivalFrameRate a; uint64_t t = feed(a, 0, 120, 0.1); require(a.fastest() >= 118 && a.ceiling() == 120, "Eight pictures at 120 a second were not seen as 120");
      feed(a, t + second, 60, 30); require(a.rate(113) == 113 && a.rate(144) == 120 && a.shown(), "A desktop that showed 120 was budgeted for 60");
      // Seven are not a run.
      ArrivalFrameRate b; for (int n = 0; n < 7; ++n) b.changed(uint64_t(n) * second / 120); require(b.fastest() == 0, "Seven pictures made a run");
      feed(b, 5 * second, 60, 5); require(b.rate(113) == 60, "Seven fast pictures kept the rate");
      // The count of a second stays too: 67 a second once (too even for a fast run), 60 afterwards, is 75.
      ArrivalFrameRate c; t = feed(c, 0, 67, 5); require(c.fastest() <= 68 && c.rate(113) == 75, "67 a second is not 75 by its count");
      feed(c, t + second, 60, 30); require(c.peak() == 67 && c.rate(113) == 75, "The most pictures in a second were forgotten");
    }
    {  // Lowered to 60, then the desktop goes faster (120 a second): the rate rises as the run of eight fills with fast
       // pictures, 75 with the fourth, 90 with the seventh, the pacing with the eighth, and stays there for good.
      ArrivalFrameRate a; uint64_t t = feed(a, 0, 60, 5); require(a.rate(113) == 60, "Not lowered");
      std::vector<int> rates; for (int n = 0; n < 12; ++n) { a.changed(t + uint64_t(n) * 8333); rates.push_back(a.rate(113)); }
      require(rates == std::vector<int>{60, 60, 60, 75, 75, 75, 90, 113, 113, 113, 113, 113}, "A desktop that went to 120 a second was not followed within eight pictures");
      for (size_t n = 1; n < rates.size(); ++n) require(rates[n] >= rates[n - 1], "The told rate fell while the desktop went faster");
      t = feed(a, t + second, 60, 60); require(a.rate(113) == 113 && a.rate(240) == 120, "The rate was lowered again after the desktop showed more");
    }
    {  // An uneven 60 a second, and ticks that bunch after a busy moment (never closer than a 113 a second pacing allows): still 60.
      ArrivalFrameRate a; uint64_t t = 0;
      for (int n = 0; n < 60 * 20; ++n) { a.changed(t); t += n % 2 ? 21333 : 12000; }
      require(a.rate(113) == 60 && a.fastest() <= 62, "Uneven arrivals at 60 a second raised the rate");
      ArrivalFrameRate b; t = 0;
      for (int n = 0; n < 60 * 20; ++n) { b.changed(t); const int k = n % 30; t += k == 10 ? 41000 : k == 11 ? 8849 : k == 12 ? 16818 - 16667 + 16667 - 16485 + 16000 : 16667; }
      require(b.rate(113) == 60 && b.fastest() <= 75, "A late tick followed by one at the pacing's distance raised the rate");
      // Two such moments within eight pictures: still within what 60 allows.
      ArrivalFrameRate c; t = 0;
      for (int n = 0; n < 60 * 20; ++n) { c.changed(t); const int k = n % 40; t += k == 10 || k == 13 ? 30000 : k == 11 || k == 14 ? 8849 : 16667; }
      require(c.rate(113) == 60 && c.fastest() <= 75, "Two late ticks within a run raised the rate");
    }
    {  // The record: once when the stream has shown its rate, once more for each rise, with what was told and seen.
      ArrivalFrameRate a; require(!a.record(113, 113), "A stream that has shown nothing made a record");
      uint64_t t = feed(a, 0, 60, 5); const auto first = a.record(a.rate(113), 113);
      require(first && (*first & 0xff) == 60 && (*first >> 8 & 0xff) == 113 && (*first >> 16 & 0xff) == 60 && (*first >> 24) >= 59 && (*first >> 24) <= 60, "The record of a lowered rate does not carry 60 told, 113 paced, 60 in a second and the fastest run");
      require(!a.record(60, 113) && !a.record(60, 90) && !a.record(45, 45), "The same shown rate was recorded again");
      t = feed(a, t, 120, 1); const auto second_ = a.record(a.rate(113), 113);
      require(second_ && (*second_ & 0xff) == 113 && (*second_ >> 8 & 0xff) == 113 && (*second_ >> 24) >= 118, "The rise was not recorded with the pacing told");
      require(!a.record(113, 113), "The rise was recorded twice");
      ArrivalFrameRate fast; feed(fast, 0, 300, 5); const auto top = fast.record(240, 240);
      require(top && (*top & 0xff) == 240 && (*top >> 16 & 0xff) == 255 && (*top >> 24) == 255, "Counts above 255 are not held at 255");
      require(host::arrivalRateRecordStage == 54, "The record's stage moved");
    }
    std::printf("{\"kind\":\"arrival-frame-rate\",\"checks\":%lld,\"passed\":true}\n", checks);
    return 0;
  } catch (const std::exception& error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
