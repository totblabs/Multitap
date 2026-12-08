// The frame rate a desktop's changed pictures really come at (arrival_frame_rate.hpp). Pure rules on a synthetic clock.
#include "arrival_frame_rate.hpp"
#include <cstdio>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
long long checks = 0;
void require(bool value, const char* reason) { if (!value) throw std::runtime_error(reason); ++checks; }
constexpr uint64_t second = 1000000;
// The loop's ticks a second in every scenario that does not name its own: the highest pacing there is, so a
// second shows a rate under it (the scenarios then ask what a stream paced at 113, 144 and so on is told).
constexpr int ticks = 240;
// Changed pictures at `rate` a second from `from` for `seconds`; returns the time after the last one.
uint64_t feed(host::ArrivalFrameRate& a, uint64_t from, int rate, double seconds, int paced = ticks) {
  const int frames = int(rate * seconds); uint64_t at = from;
  for (int n = 0; n < frames; ++n) { at = from + uint64_t(n) * second / uint64_t(rate); a.changed(at, paced); }
  return from + uint64_t(seconds * second);
}
// The same, for a stream paced at `paced` (its loop ticks at that): each change of the told rate, as the time of
// the picture it came with and the rate.
using Changes = std::vector<std::pair<uint64_t, int>>;
Changes changes(host::ArrivalFrameRate& a, uint64_t from, int rate, double seconds, int paced) {
  const int frames = int(rate * seconds); int told = a.rate(paced); Changes all;
  for (int n = 0; n < frames; ++n) {
    const uint64_t at = from + uint64_t(n) * second / uint64_t(rate); a.changed(at, paced);
    if (const int now = a.rate(paced); now != told) { told = now; all.push_back({at, now}); }
  }
  return all;
}
// The time of the one change, to `to` (0: none). Any other change, or a second one, fails.
uint64_t changedAt(host::ArrivalFrameRate& a, uint64_t from, int rate, double seconds, int paced, int to) {
  const auto all = changes(a, from, rate, seconds, paced);
  require(all.size() <= 1 && (all.empty() || all[0].second == to), "The told rate changed twice, or to another rate");
  return all.empty() ? 0 : all[0].first;
}
// Pictures `gap` apart from `from`, and the told rate after each.
std::vector<int> ratesOf(host::ArrivalFrameRate& a, uint64_t from, uint64_t gap, int pictures, int paced) {
  std::vector<int> rates; for (int n = 0; n < pictures; ++n) { a.changed(from + uint64_t(n) * gap, paced); rates.push_back(a.rate(paced)); }
  return rates;
}
// What a desktop that goes from `before` to `after` pictures a second costs until it is followed: the time the
// encoder budgeted for and did not get, in microseconds. Each picture is coded at the rate told before it, and
// costs what it came sooner than that rate's period after the one before.
uint64_t overBudgetUs(int before, int after) {
  host::ArrivalFrameRate a; const uint64_t t = feed(a, 0, before, 5); uint64_t over = 0, last = (uint64_t(before) * 5 - 1) * second / uint64_t(before);
  for (int n = 0; n < 2 * after; ++n) {
    const uint64_t at = t + uint64_t(n) * second / uint64_t(after), budget = second / uint64_t(a.rate(ticks)), gap = at - last;
    if (budget > gap) over += budget - gap;
    a.changed(at, ticks); last = at;
  }
  return over;
}
}

int main() {
  try {
    using host::ArrivalFrameRate;
    {  // A desktop that gives 60 a second to a stream paced at 113: told 113 until three busy seconds have finished, 60 from then on.
      ArrivalFrameRate a; require(a.rate(113) == 113 && !a.shown() && a.ceiling() == 60, "A stream that has shown nothing is not told its pacing");
      uint64_t t = 0; int told = 113; uint64_t loweredAt = 0;
      for (int n = 0; n < 60 * 60; ++n) { t = uint64_t(n) * second / 60; a.changed(t, 113); const int now = a.rate(113); require(now == 113 || now == 60, "A rate that is neither the pacing nor the desktop's"); if (now != told) { require(now == 60 && !loweredAt, "The told rate went back up, or changed twice"); told = now; loweredAt = t; } }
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
      ArrivalFrameRate typing; for (uint64_t t = 0; t < 600 * second; t += 180000) typing.changed(t, ticks); require(typing.rate(113) == 113, "Typing lowered the rate");
      ArrivalFrameRate still; require(still.rate(144) == 144 && still.peak() == 0 && still.fastest() == 0, "A still screen lowered the rate");
    }
    {  // The busy seconds need not follow each other, and two are not enough.
      ArrivalFrameRate a; uint64_t t = feed(a, 0, 60, 1); a.changed(t, ticks); require(a.rate(113) == 113, "One busy second lowered the rate");
      t = feed(a, 20 * second, 60, 1); a.changed(t, ticks); require(a.rate(113) == 113, "Two busy seconds lowered the rate");
      t = feed(a, 50 * second, 60, 1); require(a.rate(113) == 113, "The third busy second counted before it finished");
      a.changed(t, ticks); require(a.rate(113) == 60, "Three busy seconds apart did not lower the rate");
    }
    {  // A desktop that delivers what it is paced at keeps its rate: 120 a second, and 113 of a stream paced there.
      ArrivalFrameRate a; feed(a, 0, 120, 10); require(a.rate(120) == 120 && a.rate(113) == 113 && a.rate(144) == 120 && a.ceiling() == 120 && a.peak() == 120, "120 a second is not budgeted for 120");
      ArrivalFrameRate b; feed(b, 0, 113, 10); require(b.rate(113) == 113 && b.ceiling() == 120, "113 a second is not budgeted for its pacing");
      ArrivalFrameRate c; feed(c, 0, 240, 5); require(c.rate(240) == 240 && c.ceiling() == 240, "240 a second is not budgeted for 240");
      ArrivalFrameRate d; feed(d, 0, 300, 5); require(d.rate(240) == 240 && d.ceiling() == 240, "More than every standard rate is not the highest");
      // However long: an hour at 120 is 120 in every second of it.
      ArrivalFrameRate e; require(changedAt(e, 0, 120, 3600, 144, 120) == 3 * second && e.rate(144) == 120 && e.peak() == 120, "An hour at 120 a second was not told 120 from its third second on");
    }
    {  // The standard rates: a tenth above one in a second is still that rate, more is the next.
      ArrivalFrameRate a; feed(a, 0, 66, 5); require(a.peak() == 66 && a.rate(113) == 60, "66 in a second is not 60");
      ArrivalFrameRate b; feed(b, 0, 67, 5); require(b.rate(113) == 75, "67 in a second is not 75");
      ArrivalFrameRate c; feed(c, 0, 75, 5); require(c.rate(113) == 75 && c.rate(240) == 75, "75 a second is not 75");
      ArrivalFrameRate d; feed(d, 0, 90, 5); require(d.rate(113) == 90 && d.rate(144) == 90, "90 a second is not 90");
      ArrivalFrameRate e; feed(e, 0, 100, 5); require(e.rate(113) == 113 && e.rate(144) == 120, "100 a second is not 120");
      // 67 pictures in a second, 15 ms apart: every run of them reads as 66 a second, the second's count says 75.
      ArrivalFrameRate f; for (int n = 0; n < 67 * 5; ++n) f.changed(uint64_t(n) * 15000, ticks);
      require(f.peak() == 67 && f.fastest() == 66 && f.rate(113) == 75, "67 pictures in a second that no run shows are not 75 by the second's count");
      require(host::arrivalCeiling(0, 0) == 60 && host::arrivalCeiling(66, 75) == 60 && host::arrivalCeiling(67, 0) == 75 && host::arrivalCeiling(0, 76) == 75 && host::arrivalCeiling(132, 150) == 120 && host::arrivalCeiling(133, 0) == 144 && host::arrivalCeiling(0, 151) == 144 && host::arrivalCeiling(1000, 1000) == 240, "The lowest standard rate that holds a count and a run is another");
    }
    {  // A fast run is remembered with the next busy second and for three more. A tenth of a second at 120 before
       // anything else, then 60 a second from 1.1 s: the pacing while that is remembered, 60 from the picture that
       // finishes the fourth busy second.
      ArrivalFrameRate a; uint64_t t = feed(a, 0, 120, 0.1); require(a.fastest() >= 118 && a.ceiling() == 120, "Twelve pictures at 120 a second were not seen as 120");
      const uint64_t from = t + second;
      require(changedAt(a, from, 60, 3.9, 113, 0) == 0 && a.shown() && a.rate(113) == 113 && a.rate(144) == 120, "A desktop that had just shown 120 was budgeted for 60");
      require(changedAt(a, from + 4 * second, 60, 30, 113, 60) == from + 4 * second, "A run of 120 a second was not forgotten with the fourth busy second after it");
      require(a.rate(144) == 60 && a.fastest() <= 60 && a.peak() == 60, "What is remembered after four seconds at 60 is not 60");
      // Three are not a run.
      ArrivalFrameRate b; for (int n = 0; n < 3; ++n) b.changed(uint64_t(n) * second / 120, ticks); require(b.fastest() == 0, "Three pictures made a run");
      feed(b, 5 * second, 60, 5); require(b.rate(113) == 60, "Three fast pictures kept the rate");
      // A run inside a busy second is forgotten when three further busy seconds have finished.
      ArrivalFrameRate c; t = feed(c, 0, 60, 5); for (int n = 0; n < 8; ++n) c.changed(t + uint64_t(n) * 8333, ticks); require(c.rate(113) == 113, "A run of 120 a second inside a busy second was not followed");
      // The second it came in began at 5 s and finishes with the first picture at or after 6 s; three more finish at 9 s.
      const uint64_t fell = changedAt(c, t + 8 * 8333 + 8333, 60, 30, 113, 60);
      require(fell >= 9 * second && fell < 9 * second + 20000, "A run inside a busy second was not forgotten three busy seconds after that second");
    }
    {  // The count of a second is remembered the same way: 67 a second (too even for a fast run) is 75, and three
       // busy seconds at 60 after its last second make it 60.
      ArrivalFrameRate a; uint64_t t = feed(a, 0, 67, 5); require(a.fastest() <= 68 && a.rate(113) == 75, "67 a second is not 75 by its count");
      // Its fifth second is finished by the first picture of the next feed, at 6 s; three more are finished at 9 s.
      require(changedAt(a, t + second, 60, 2.9, 113, 0) == 0 && a.peak() == 67 && a.rate(113) == 75, "The most pictures in a second were forgotten before three busy seconds");
      require(changedAt(a, t + 4 * second, 60, 5, 113, 60) == t + 4 * second && a.peak() <= 60, "The most pictures in a second were not forgotten after three busy seconds");
    }
    {  // Only busy seconds age what is remembered. 120 a second, then ten minutes of typing and an hour of
       // nothing: still 120. Then a video at 60: 60 once three of its seconds have finished after the last of the 120.
      ArrivalFrameRate a; uint64_t t = feed(a, 0, 120, 5);
      for (uint64_t n = 0; n < 3333; ++n) a.changed(t + second + n * 180000, ticks);
      require(a.rate(144) == 120, "Typing made a desktop's 120 a second forgotten");
      t += 4600 * second; a.changed(t, ticks); require(a.rate(144) == 120, "An hour of nothing made a desktop's 120 a second forgotten");
      require(changedAt(a, t + second, 60, 2.9, 144, 0) == 0, "A video at 60 was budgeted for 60 before three of its seconds");
      require(changedAt(a, t + 4 * second, 60, 5, 144, 60) == t + 4 * second, "A video at 60 after a desktop's 120 was not budgeted for 60 after three of its seconds");
      // And the desktop's 120 again is followed with its fourth picture.
      const auto rates = ratesOf(a, t + 9 * second, 8333, 12, 144);
      require(rates == std::vector<int>{60, 60, 75, 120, 120, 120, 120, 120, 120, 120, 120, 120}, "120 a second after a video at 60 was not followed within four pictures");
    }
    {  // Lowered to 60, then the desktop goes faster (120 a second): the rate rises as the run of four fills with fast
       // pictures, 75 with the third, the pacing with the fourth. It falls back with the fourth busy second at 60
       // after that, and the next time is followed just as fast. (Falls fourteen seconds apart: the limit on them
       // does not come into it.)
      ArrivalFrameRate a; uint64_t t = feed(a, 0, 60, 5); require(a.rate(113) == 60, "Not lowered");
      for (int round = 0; round < 3; ++round) {
        const auto rates = ratesOf(a, t, 8333, 12, 113);
        require(rates == std::vector<int>{60, 60, 75, 113, 113, 113, 113, 113, 113, 113, 113, 113}, "A desktop that went to 120 a second was not followed within four pictures");
        require(a.rate(240) == 120, "Twelve pictures at 120 a second are not 120");
        const uint64_t from = t + second;
        require(changedAt(a, from, 60, 3.9, 113, 0) == 0, "The rate was lowered again before three busy seconds had finished");
        require(changedAt(a, from + 4 * second, 60, 10, 113, 60) == from + 4 * second, "The rate was not lowered again after three busy seconds at 60");
        t = from + 14 * second;
      }
    }
    {  // Falls are ten remembered seconds apart at least. The first fall, a faster moment two seconds after it, and
       // 60 a second again: without the limit the rate would fall four seconds on; with it, when ten seconds have
       // been remembered since the first fall.
      ArrivalFrameRate a; uint64_t t = feed(a, 0, 60, 5); (void)ratesOf(a, t, 8333, 12, 113);
      uint64_t from = t + second;
      require(changedAt(a, from, 60, 3.9, 113, 0) == 0 && changedAt(a, from + 4 * second, 60, 2, 113, 60) == from + 4 * second, "The first fall waited");
      t = from + 6 * second; require(ratesOf(a, t, 8333, 12, 113) == std::vector<int>{60, 60, 75, 113, 113, 113, 113, 113, 113, 113, 113, 113}, "A rise soon after a fall was not followed at once");
      from = t + second;
      require(changedAt(a, from, 60, 7.9, 113, 0) == 0, "A second fall came sooner than ten remembered seconds after the first");
      require(changedAt(a, from + 8 * second, 60, 3, 113, 60) == from + 8 * second, "A second fall did not come when ten seconds had been remembered since the first");
      // One fall may take several seconds: 120 a second in one moment and 90 a second later leave one after the
      // other, and the second step is not a new fall. The rate is 75 for a second on its way down.
      ArrivalFrameRate b; t = feed(b, 0, 60, 5); (void)ratesOf(b, t, 8333, 12, 113);
      from = t + second; t = feed(b, from, 60, 1); for (int n = 0; n < 4; ++n) b.changed(t + uint64_t(n) * 11111, ticks);
      require(b.rate(113) == 113 && b.fastest() >= 118, "Two faster moments are not the faster of them");
      const auto steps = changes(b, t + 50000, 60, 9, 113);
      require(steps == Changes{{from + 4 * second, 75}, {from + 5 * second, 60}}, "A fall in two steps did not take its second step a second after the first");
      // The steps of one fall do not move the limit: it counts from the first. A faster moment eleven seconds
      // after the one above leaves when ten seconds have been remembered since that first step, which is nine
      // since the second.
      t = from + 11 * second; (void)ratesOf(b, t, 8333, 12, 113); from = t + second;
      require(changedAt(b, from, 60, 6, 113, 60) == from + 4 * second, "The limit on falls counted from a fall's last step");
      // The longest a fall takes: the slower moment is remembered with the very second that makes the faster one
      // forgotten, and leaves three remembered seconds after the fall's first step.
      ArrivalFrameRate c; t = feed(c, 0, 60, 5); (void)ratesOf(c, t, 8333, 12, 113);
      from = t + second; t = feed(c, from, 60, 3); for (int n = 0; n < 4; ++n) c.changed(t + uint64_t(n) * 11111, ticks);
      require(changes(c, t + 50000, 60, 6, 113) == Changes{{from + 4 * second, 75}, {from + 7 * second, 60}}, "A fall's second step did not come three remembered seconds after its first");
      // A faster moment in the second after a fall is no part of that fall: it is a rise, and is forgotten four
      // remembered seconds after the fall, but the rate stays until the limit lets it down.
      ArrivalFrameRate d; t = feed(d, 0, 60, 5); (void)ratesOf(d, t, 8333, 12, 113); from = t + second;
      require(changedAt(d, from, 60, 3.9, 113, 0) == 0 && changedAt(d, from + 4 * second, 60, 0.5, 113, 60) == from + 4 * second, "The first fall waited");
      t = from + 4 * second + 500000; require(ratesOf(d, t, 11111, 4, 113) == std::vector<int>{60, 60, 75, 75}, "Four pictures at 90 a second after a fall were not followed to 75");
      require(changedAt(d, t + 50000, 60, 11, 113, 60) == from + 14 * second, "A rise in the second after a fall was followed down before the limit allowed");
    }
    {  // What a rise costs: the time the encoder budgeted for and did not get until the faster desktop is followed.
      // 60 to 120 and to 240 are followed with the fourth picture, 60 to 75 with about the eighth; the most is
      // 60 to 144, told 120 with its fourth picture and 144 with its sixteenth.
      const uint64_t to75 = overBudgetUs(60, 75), to120 = overBudgetUs(60, 120), to144 = overBudgetUs(60, 144), to240 = overBudgetUs(60, 240);
      require(to75 >= 25000 && to75 <= 28000, "60 to 75 a second costs another time than about 27 ms");
      require(to120 >= 20000 && to120 <= 23000, "60 to 120 a second costs another time than about 22 ms");
      require(to240 >= 24000 && to240 <= 27000, "60 to 240 a second costs another time than about 26 ms");
      require(to144 >= 38000 && to144 <= 42000, "60 to 144 a second costs another time than about 40 ms");
      for (const int before : host::arrivalFrameRates) for (const int after : host::arrivalFrameRates) if (after > before) require(overBudgetUs(before, after) <= to144, "A rise costs more than 60 to 144 a second does");
      require(overBudgetUs(60, 60) == 0 && overBudgetUs(120, 120) == 0, "A desktop at the told rate costs something");
      // 60 to 144 picture by picture: 90 with the third, 120 with the fourth (a run of four at 144 is within what
      // 120 allows), 144 when all sixteen of the long run are fast.
      ArrivalFrameRate s; const uint64_t t = feed(s, 0, 60, 5); const auto rates = ratesOf(s, t, second / 144, 20, 144);
      for (size_t n = 0; n < rates.size(); ++n) require(rates[n] == (n < 2 ? 60 : n == 2 ? 90 : n < 15 ? 120 : 144), "60 to 144 a second was not told 90, 120 and, with the sixteenth picture, 144");
    }
    {  // A desktop that goes a little faster, 60 to 75 a second: a run of four at 75 is still within what 60 allows, so
       // it is the run of sixteen that says so, after about half of it has filled with faster pictures, long before
       // the second's count would.
      ArrivalFrameRate a; uint64_t t = feed(a, 0, 60, 5); require(a.rate(113) == 60, "Not lowered");
      const auto rates = ratesOf(a, t, second / 75, 40, 113);
      size_t rose = 0; while (rose < rates.size() && rates[rose] == 60) ++rose;
      require(rose >= 6 && rose <= 10, "75 a second after 60 was not followed by the long run within ten pictures");
      for (size_t n = rose; n < rates.size(); ++n) require(rates[n] == 75, "75 a second was told another rate, or the rate fell back at once");
      require(a.fastest() <= 75, "A run of four at 75 a second read as faster");
      // A long run inside a busy second of fewer pictures is remembered with that second: forty pictures at 100 a
      // second and ten slow ones are fifty in the second, and 120 for three busy seconds after it.
      ArrivalFrameRate g; t = feed(g, 0, 60, 5);
      for (int n = 0; n < 40; ++n) g.changed(t + uint64_t(n) * 10000, ticks);
      for (int n = 0; n < 10; ++n) g.changed(t + 400000 + uint64_t(n) * 55000, ticks);
      require(g.rate(144) == 120 && g.peak() == 100, "Forty pictures at 100 a second were not followed");
      require(changedAt(g, t + second, 60, 2.9, 144, 0) == 0 && g.peak() == 100, "A long run inside a busy second was lost to the second's count");
      require(changedAt(g, t + 4 * second, 60, 3, 144, 60) == t + 4 * second, "A long run inside a busy second was not forgotten after three more");
      // 66 a second is still 60: nothing rises.
      ArrivalFrameRate b; t = feed(b, 0, 60, 5); for (const int rate : ratesOf(b, t, second / 66 + 1, 400, 113)) require(rate == 60, "66 a second after 60 raised the rate");
    }
    {  // A second whose pictures came as fast as the loop ticked shows no rate under its pacing. A stream that delivers
       // its pacing never shows one and makes no record: 113 of 113, 60 of 60, 45 of 45 (the path's lowest steps).
      ArrivalFrameRate a; feed(a, 0, 113, 60, 113); require(!a.shown() && a.rate(113) == 113 && a.peak() == 113 && !a.record(113, 113), "A stream that delivers its pacing of 113 showed a rate under it");
      ArrivalFrameRate b; feed(b, 0, 60, 60, 60); require(!b.shown() && b.rate(60) == 60 && b.peak() == 60 && !b.record(60, 60), "A stream that delivers its pacing of 60 showed a rate under it");
      ArrivalFrameRate c; feed(c, 0, 45, 60, 45); require(!c.shown() && c.rate(45) == 45 && !c.record(45, 45), "A stream that delivers its pacing of 45 showed a rate under it");
      // A desktop that showed 120, paced at 60 for a minute (the path's rule, or the load): its 120 is not forgotten,
      // and the pacing that comes back is told from the first picture. A video at 60 under the pacing of 144 after
      // that is the desktop's own 60, and is told after three of its seconds.
      ArrivalFrameRate d; uint64_t t = feed(d, 0, 120, 5, 144); require(d.rate(144) == 120, "120 a second of a stream paced at 144 is not 120");
      t = feed(d, t, 60, 60, 60); require(d.rate(60) == 60 && d.rate(144) == 120 && d.peak() == 120, "A minute paced at 60 made the desktop's 120 forgotten");
      for (const int rate : ratesOf(d, t, 8333, 24, 144)) require(rate == 120, "The pacing that came back was met with a budget for 60");
      t += second; require(changedAt(d, t, 60, 3.9, 144, 0) == 0 && changedAt(d, t + 4 * second, 60, 3, 144, 60) == t + 4 * second, "A video at 60 after a minute paced at 60 was not told after three of its seconds");
      // The same minute at 60 a second while the loop ticked 144 times a second is the desktop's own, and forgotten.
      ArrivalFrameRate e; t = feed(e, 0, 120, 5, 144); feed(e, t, 60, 60, 144); require(e.rate(144) == 60 && e.peak() == 60, "A minute at 60 under a pacing of 144 did not lower the rate");
      // A desktop held at 60 on a stream the path paces at 90: 60 is under 90, and told.
      ArrivalFrameRate f; feed(f, 0, 60, 5, 90); require(f.shown() && f.rate(90) == 60, "60 a second under a pacing of 90 was not told");
      // A second is one of the slowest pacing in it: one tick at 60 among those at 144 makes it a second paced at 60.
      ArrivalFrameRate g; t = feed(g, 0, 120, 5, 144);
      for (int n = 0; n < 60 * 20; ++n) g.changed(t + uint64_t(n) * second / 60, n % 60 == 30 ? 60 : 144);
      require(g.rate(144) == 120, "A second with a tick paced at 60 counted as the desktop's own 60");
      // Under the pacing is as the rates go: 100 a second of a pacing of 113 is held by no standard rate under 113,
      // so it ages nothing (a desktop's 144 is still there when the pacing comes back); 99 is held by 90, and does.
      ArrivalFrameRate i; t = feed(i, 0, 60, 4, 144); require(i.shown() && i.rate(144) == 60, "Not lowered");
      t = feed(i, t, 144, 5, 144); require(i.rate(144) == 144, "A desktop's 144 was not followed");
      t = feed(i, t + second, 100, 20, 113); require(i.rate(144) == 144 && i.rate(113) == 113, "100 a second of a pacing of 113 aged what was remembered");
      t = feed(i, t + second, 99, 20, 113); require(i.rate(144) == 90 && i.rate(113) == 90, "99 a second of a pacing of 113 did not age what was remembered");
      // What a second at the pacing shows is carried to the next one under it: told 60, then 113 a second of a
      // pacing of 113 (followed at once), then 60 again: 113 until three more seconds under the pacing have finished.
      ArrivalFrameRate h; t = feed(h, 0, 60, 5, 113); require(h.rate(113) == 60, "Not lowered");
      const auto rates = ratesOf(h, t, second / 113, 16, 113); require(rates[1] == 60 && rates[2] == 75 && rates[3] == 113 && rates[15] == 113, "113 a second after 60 was not followed with its fourth picture");
      t = feed(h, t + 16 * (second / 113), 113, 5, 113); require(h.rate(113) == 113 && h.peak() >= 113 && h.peak() <= 114, "A stream at its pacing was told another rate");
      t += second; require(changedAt(h, t, 60, 3.9, 113, 0) == 0 && changedAt(h, t + 4 * second, 60, 3, 113, 60) == t + 4 * second, "What the seconds at the pacing showed was not carried to the next one under it, or not forgotten after three more");
    }
    {  // An uneven 60 a second, and ticks that bunch after a busy moment (never closer than a 113 a second pacing allows): still 60.
      ArrivalFrameRate a; uint64_t t = 0;
      for (int n = 0; n < 60 * 20; ++n) { a.changed(t, 113); t += n % 2 ? 21333 : 12000; }
      require(a.rate(113) == 60 && a.fastest() <= 66, "Uneven arrivals at 60 a second raised the rate");
      ArrivalFrameRate b; t = 0;
      for (int n = 0; n < 60 * 20; ++n) { b.changed(t, 113); const int k = n % 30; t += k == 10 ? 41000 : k == 11 ? 8849 : k == 12 ? 16333 : 16667; }
      require(b.rate(113) == 60 && b.fastest() <= 75, "A late tick followed by one at the pacing's distance raised the rate");
      // Two such moments close together: still within what 60 allows.
      ArrivalFrameRate c; t = 0;
      for (int n = 0; n < 60 * 20; ++n) { c.changed(t, 113); const int k = n % 40; t += k == 10 || k == 13 ? 30000 : k == 11 || k == 14 ? 8849 : 16667; }
      require(c.rate(113) == 60 && c.fastest() <= 75, "Two late ticks close together raised the rate");
      // Two ticks at the pacing's distance after a late one, and the next at its own time, are a run of four at
      // 87 a second: that reads as 75 for the seconds it is remembered. The price of following a faster desktop
      // with its fourth picture.
      ArrivalFrameRate d; t = feed(d, 0, 60, 5, 113) - second / 60; require(d.rate(113) == 60, "Not lowered");
      for (const uint64_t gap : {uint64_t(50000), uint64_t(8849), uint64_t(8849)}) { t += gap; d.changed(t, 113); require(d.rate(113) == 60, "A late tick and those bunched after it raised the rate before a run of four was fast"); }
      t += 16667; d.changed(t, 113);
      require(d.rate(113) == 75 && d.fastest() >= 85 && d.fastest() <= 88, "Two bunched ticks after a late one are not read as 75");
      const uint64_t back = changedAt(d, t + 16667, 60, 8, 113, 60);
      require(back >= 9 * second && back < 9 * second + 60000, "Two bunched ticks kept the rate longer than the seconds they are remembered");
    }
    {  // The record: when the stream has shown its rate, and each time the rate this rule gives changes, with what was told and seen.
      ArrivalFrameRate a; require(!a.record(113, 113), "A stream that has shown nothing made a record");
      uint64_t t = feed(a, 0, 60, 5); const auto first = a.record(a.rate(113), 113);
      require(first && (*first & 0xff) == 60 && (*first >> 8 & 0xff) == 113 && (*first >> 16 & 0xff) == 60 && (*first >> 24) >= 59 && (*first >> 24) <= 60, "The record of a lowered rate does not carry 60 told, 113 paced, 60 in a second and the fastest run");
      // A pacing the path's rule lowered is not a change of this rule's.
      require(!a.record(60, 113) && !a.record(60, 90) && !a.record(45, 45) && !a.record(60, 113), "The same rate was recorded again");
      t = feed(a, t, 120, 1); const auto rise = a.record(a.rate(113), 113);
      require(rise && (*rise & 0xff) == 113 && (*rise >> 8 & 0xff) == 113 && (*rise >> 24) >= 118, "The rise was not recorded with the pacing told");
      require(!a.record(113, 113), "The rise was recorded twice");
      // More above the stream's pacing is no change either (165 a second of a stream paced at 113).
      t = feed(a, t, 165, 1); require(!a.record(a.rate(113), 113), "A rate above the pacing was recorded as a change");
      t = feed(a, t + second, 60, 13); const auto fall = a.record(a.rate(113), 113);
      require(fall && (*fall & 0xff) == 60 && (*fall >> 8 & 0xff) == 113 && (*fall >> 16 & 0xff) == 60 && (*fall >> 24) <= 60, "The fall was not recorded with 60 told and what is remembered");
      // A stream paced at 60 records what it showed once, and nothing after it: no rate is under its pacing.
      ArrivalFrameRate p; t = feed(p, 0, 60, 5); const auto only = p.record(p.rate(60), 60);
      require(only && (*only & 0xff) == 60 && (*only >> 8 & 0xff) == 60, "A stream paced at 60 did not record what it showed");
      for (int round = 0; round < 4; ++round) { t = feed(p, t, 120, 1); require(!p.record(p.rate(60), 60), "A stream paced at 60 recorded a faster desktop"); t = feed(p, t + second, 60, 13); require(!p.record(p.rate(60), 60), "A stream paced at 60 recorded a slower desktop"); }
      // Eight pictures at 120 a second and then 60 a second: the record names 60 in a second and the run of 120.
      ArrivalFrameRate r; for (int n = 0; n < 8; ++n) r.changed(uint64_t(n) * 8333, ticks); feed(r, second, 60, 3.5); const auto mixed = r.record(r.rate(113), 113);
      require(mixed && (*mixed & 0xff) == 113 && (*mixed >> 8 & 0xff) == 113 && (*mixed >> 16 & 0xff) == 60 && (*mixed >> 24) >= 118 && (*mixed >> 24) <= 120, "The record does not carry the second's count and the fastest run each in its place");
      // More than 255 a second (no rate under a pacing of 240, so no record), then the seconds at 60 that make the first.
      ArrivalFrameRate fast; t = feed(fast, 0, 300, 5); require(!fast.record(fast.rate(240), 240), "A stream at its pacing made a record");
      feed(fast, t + second, 60, 3.5); const auto top = fast.record(fast.rate(240), 240);
      require(top && (*top & 0xff) == 240 && (*top >> 8 & 0xff) == 240 && (*top >> 16 & 0xff) == 255 && (*top >> 24) == 255, "Counts above 255 are not held at 255");
      require(host::arrivalRateRecordStage == 54, "The record's stage moved");
    }
    {  // A stream whose rate keeps changing: the first sixteen records as they happen, later ones five minutes apart.
      ArrivalFrameRate a; uint64_t t = feed(a, 0, 60, 5); std::vector<uint64_t> at; std::vector<uint32_t> told;
      const auto note = [&](uint64_t now) { if (const auto value = a.record(a.rate(113), 113)) { at.push_back(now); told.push_back(*value & 0xff); } };
      note(t);
      for (int round = 0; round < 80; ++round) { t = feed(a, t, 120, 1); note(t); t = feed(a, t + second, 60, 13); note(t); }
      require(at.size() > 18, "A changing stream stopped recording after its first records");
      for (size_t n = 0; n < at.size(); ++n) require(told[n] == (n % 2 ? 113u : 60u), "The records do not alternate between the fall and the rise");
      for (size_t n = 1; n < 16; ++n) require(at[n] - at[n - 1] <= 14 * second, "One of the first sixteen records waited");
      for (size_t n = 16; n < at.size(); ++n) require(at[n] - at[n - 1] >= 300 * second, "A later record came sooner than five minutes after the one before");
      // 80 rounds of 15 s are 1200 s: sixteen at once (the first 111 s), then one for each five minutes left.
      require(at.size() == 19, "Another number of records than sixteen and three");
      // The edge: the sixteenth record is a rise, made with a picture at `last`. The fall after it waits, and is
      // recorded with the first picture five minutes after `last`, not with one a microsecond sooner.
      ArrivalFrameRate b; t = feed(b, 0, 60, 5); int records = b.record(b.rate(113), 113) ? 1 : 0;
      for (int round = 0; round < 7; ++round) { t = feed(b, t, 120, 1); records += b.record(b.rate(113), 113) ? 1 : 0; t = feed(b, t + second, 60, 13); records += b.record(b.rate(113), 113) ? 1 : 0; }
      require(records == 15, "Seven rounds did not make fifteen records");
      const uint64_t last = t + uint64_t(119) * second / 120; t = feed(b, t, 120, 1);
      require(b.record(b.rate(113), 113).has_value(), "The sixteenth record was not made at once");
      t = feed(b, t + second, 60, 13); require(b.rate(113) == 60 && !b.record(60, 113), "The seventeenth record did not wait");
      b.changed(last + 300 * second - 1, ticks); require(b.rate(113) == 60 && !b.record(60, 113), "A record came a microsecond under five minutes after the one before");
      b.changed(last + 300 * second, ticks); const auto late = b.record(b.rate(113), 113);
      require(late && (*late & 0xff) == 60 && !b.record(60, 113), "The waiting record was not made five minutes after the one before");
    }
    std::printf("{\"kind\":\"arrival-frame-rate\",\"checks\":%lld,\"passed\":true}\n", checks);
    return 0;
  } catch (const std::exception& error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
