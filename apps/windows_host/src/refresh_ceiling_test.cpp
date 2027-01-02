// The frame rate the Host says its encoder takes (refresh_ceiling.hpp). Pure rules: a clock in the test's hand, and
// the measurement, the cards, the file and the journal as the test's own.
#include "refresh_ceiling.hpp"
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using host::RefreshCeiling;
using Key = RefreshCeiling::Key;
using Saved = RefreshCeiling::Saved;
using Shapes = RefreshCeiling::Shapes;
long long checks = 0;
void require(bool value, const char* reason) { if (!value) throw std::runtime_error(reason); ++checks; }

const Key nvenc{2, {}}, automatic{1, {}};
const Shapes desk{{1920, 1080}}, wide{{2556, 1340}}, phone{{1264, 570}}, pair{{1920, 1080}, {1920, 1080}};
const std::string card = "10de:1b38:0a1b2c3d";

struct Flight {
  Key key; Shapes shapes;
  bool ready = false, fails = false, cancelled = false;
  RefreshCeiling::Answer answer;
  void finish(int rate, std::string adapters = card) { answer = {rate, std::move(adapters), false}; ready = true; }
  void absent() { answer = {60, {}, true}; ready = true; }
  void fail() { fails = true; ready = true; }
};
struct Row { uint32_t stage; bool ok; int rate, previous; bool operator==(const Row&) const = default; };

struct Bench {
  std::vector<std::shared_ptr<Flight>> flights;
  std::optional<Saved> file;
  std::string adapters = card;
  std::vector<Row> rows;
  int loads = 0, saves = 0, asked = 0;
  bool loadThrows = false, saveThrows = false, startThrows = false, startNothing = false, adaptersThrow = false, recordThrows = false;

  struct Job final : RefreshCeiling::Job {
    explicit Job(std::shared_ptr<Flight> flight) : flight_(std::move(flight)) {}
    bool ready() override { return flight_->ready; }
    RefreshCeiling::Answer take() override { if (flight_->fails) throw std::runtime_error("no answer"); return flight_->answer; }
    void cancel() override { flight_->cancelled = true; }
    bool cancelled() const override { return flight_->cancelled; }
    std::shared_ptr<Flight> flight_;
  };
  RefreshCeiling make() {
    RefreshCeiling::Hooks hooks;
    hooks.start = [this](const Key& key, const Shapes& shapes) -> std::unique_ptr<RefreshCeiling::Job> {
      ++asked;
      if (startThrows) throw std::runtime_error("no thread");
      if (startNothing) return {};
      flights.push_back(std::make_shared<Flight>()); flights.back()->key = key; flights.back()->shapes = shapes;
      return std::make_unique<Job>(flights.back());
    };
    hooks.adapters = [this](const Key&) { if (adaptersThrow) throw std::runtime_error("no inventory"); return adapters; };
    hooks.load = [this]() -> std::optional<Saved> { ++loads; if (loadThrows) throw std::runtime_error("no file"); return file; };
    hooks.save = [this](const Saved& saved) { ++saves; if (saveThrows) throw std::runtime_error("no disk"); file = saved; };
    hooks.record = [this](uint32_t stage, bool ok, int rate, int previous) { rows.push_back({stage, ok, rate, previous}); if (recordThrows) throw std::runtime_error("no journal"); };
    return RefreshCeiling(std::move(hooks));
  }
  Flight& last() { return *flights.back(); }
};
// A stream that began while the measurement ran: the measurement ends without an answer.
void interrupt(RefreshCeiling& ceiling, Flight& flight) { ceiling.yieldToStream(); flight.fail(); }

void firstStartAndStreams() {
  Bench b; auto c = b.make();
  require(c.maximum(nvenc, desk, true, 0) == 60 && b.flights.size() == 1 && b.loads == 1, "An idle Host with nothing known did not measure at once");
  require(b.last().key == nvenc && b.last().shapes == desk, "The measurement was not of the configured choice at the displays' sizes");
  require(c.maximum(nvenc, desk, true, 100) == 60 && b.flights.size() == 1 && c.measuring(), "A second measurement began beside the first");
  b.last().finish(113);
  require(c.maximum(nvenc, desk, true, 900) == 113 && !c.measuring(), "The measured rate was not told");
  require(b.rows == std::vector<Row>{{2, true, 113, 0}}, "The first measurement after a start left no row");
  require(b.saves == 1 && b.file == Saved{2, card, 113}, "The answer was not saved with the choice and its cards");
  require(c.maximum(nvenc, desk, true, 5000) == 113 && b.flights.size() == 1, "A known size was measured again");
  // A stream at another size, a resize of it, and a moment its displays cannot be read: what is known stays told.
  require(c.maximum(nvenc, wide, false, 6000) == 113, "A stream at a size not measured was told 60");
  require(c.maximum(nvenc, pair, false, 7000) == 113 && c.maximum(nvenc, {}, false, 8000) == 113, "A resize, or unreadable displays, lost the answer");
  require(b.flights.size() == 1 && b.loads == 1, "A measurement began during a stream, or the file was read twice");
  // Idle at the size the stream left: measured, and the old answer is told while that runs.
  require(c.maximum(nvenc, wide, true, 9000) == 113 && b.flights.size() == 2 && b.last().shapes == wide, "A new idle size was not measured, or 60 was told meanwhile");
  require(c.maximum(nvenc, wide, true, 9500) == 113, "The answer in hand was dropped while another measurement ran");
  b.last().finish(90);
  require(c.maximum(nvenc, wide, true, 10000) == 90, "A new measurement did not replace the answer");
  require(b.rows.size() == 2 && b.rows[1] == Row{2, true, 90, 113} && b.saves == 2 && b.file->rate == 90, "A changed answer left no row with the rate before it, or was not saved");
  require(c.maximum(nvenc, wide, true, 20000) == 90 && b.flights.size() == 2, "The same size was measured again without cause");
  require(c.maximum(nvenc, desk, true, 21000) == 90 && b.flights.size() == 3, "A size other than the last one tried was not measured");
  b.last().finish(90);
  require(c.maximum(nvenc, desk, true, 22000) == 90 && b.rows.size() == 2 && b.saves == 2, "An unchanged answer wrote a row or the file again");
}

void streamDuringMeasurement() {
  { // Nothing known yet: the one case that still tells 60, and it is written down.
    Bench b; auto c = b.make();
    c.maximum(nvenc, desk, true, 0);
    interrupt(c, b.last());
    require(b.last().cancelled, "A stream's start did not end the measurement");
    require(c.maximum(nvenc, wide, false, 50) == 60 && b.rows == std::vector<Row>{{4, true, 0, 0}}, "An interrupted first measurement left no row saying nothing is known");
    require(c.maximum(nvenc, wide, false, 600000) == 60 && b.flights.size() == 1, "A measurement began during the stream");
    require(c.maximum(nvenc, desk, true, 600100) == 60 && b.flights.size() == 2, "The Host did not measure as soon as it was idle again");
    b.last().finish(113);
    require(c.maximum(nvenc, desk, true, 601000) == 113 && b.rows.back() == Row{2, true, 113, 0}, "The measurement after the stream gave no answer");
  }
  { // An answer in hand: the viewer who interrupts a measurement gets it.
    Bench b; auto c = b.make();
    c.maximum(nvenc, desk, true, 0); b.last().finish(113); c.maximum(nvenc, desk, true, 10);
    c.maximum(nvenc, phone, true, 1000);
    require(b.flights.size() == 2, "The new idle size was not measured");
    interrupt(c, b.last());
    require(c.maximum(nvenc, wide, false, 1004) == 113, "A stream that interrupted a measurement was told 60");
    require(b.rows.back() == Row{4, true, 113, 0} && b.saves == 1, "The interruption left no row, or wrote the file");
    require(c.maximum(nvenc, phone, true, 5000) == 113 && b.flights.size() == 3, "The interrupted size was not measured once idle");
  }
  { // Asked to yield with no measurement running: nothing happens.
    Bench b; auto c = b.make();
    c.yieldToStream();
    require(c.maximum(nvenc, desk, true, 0) == 60 && b.flights.size() == 1 && !b.last().cancelled && b.rows.empty(), "Yielding without a measurement changed something");
  }
  { // A measurement that got its answer just before the stream's start keeps it.
    Bench b; auto c = b.make();
    c.maximum(nvenc, desk, true, 0); b.last().finish(144); c.yieldToStream();
    require(c.maximum(nvenc, wide, false, 5) == 144 && b.rows == std::vector<Row>{{2, true, 144, 0}}, "A finished answer was thrown away with the stream's start");
  }
}

void failureWithAnAnswer() {
  Bench b; auto c = b.make();
  c.maximum(nvenc, desk, true, 0); b.last().finish(113); c.maximum(nvenc, desk, true, 10);
  c.maximum(nvenc, wide, true, 1000); b.last().fail();
  require(c.maximum(nvenc, wide, true, 2000) == 113, "A failed measurement took the answer away");
  require(b.rows.back() == Row{3, false, 113, 0} && b.rows.size() == 2, "The failure left no row with the rate still told");
  require(c.maximum(nvenc, wide, true, 2000 + 119999) == 113 && b.flights.size() == 2, "A failed measurement was repeated before two minutes");
  require(c.maximum(nvenc, wide, true, 2000 + 120000) == 113 && b.flights.size() == 3, "A failed measurement was not repeated after two minutes");
  b.last().fail();
  require(c.maximum(nvenc, wide, true, 130000) == 113 && b.rows.size() == 2, "A second failure in a row wrote a second row");
  require(c.maximum(nvenc, wide, true, 130000 + 120000) == 113 && b.flights.size() == 4, "The second repeat did not come after two minutes");
  b.last().finish(113);
  require(c.maximum(nvenc, wide, true, 260000) == 113 && b.rows.size() == 3 && b.rows.back() == Row{2, true, 113, 113}, "The measurement that ended a failure left no row");
  require(b.saves == 1, "An unchanged answer was saved again");
  // The next failure is a new one.
  c.maximum(nvenc, desk, true, 300000); b.last().fail(); c.maximum(nvenc, desk, true, 300100);
  require(b.rows.size() == 4 && b.rows.back() == Row{3, false, 113, 0}, "A failure after a success left no row");
  // During a stream nothing is repeated, however long ago the failure was.
  require(c.maximum(nvenc, wide, false, 900000) == 113 && b.flights.size() == 5, "A repeat began during a stream");
}

void failureWithNothingKnown() {
  Bench b; auto c = b.make();
  int64_t at = 0;
  c.maximum(nvenc, desk, true, at); b.last().fail();
  require(c.maximum(nvenc, desk, true, at) == 60 && b.rows == std::vector<Row>{{3, false, 0, 0}}, "A first failure left no row saying nothing is known");
  // With nothing to tell, the Host asks again sooner: 15, 30, 60 s, then every two minutes.
  size_t flights = 1;
  for (const int64_t wait : {15000, 30000, 60000, 120000, 120000}) {
    require(c.maximum(nvenc, desk, true, at + wait - 1) == 60 && b.flights.size() == flights, "A repeat came before its time");
    require(c.maximum(nvenc, desk, true, at + wait) == 60 && b.flights.size() == ++flights, "A repeat did not come at its time");
    at += wait; b.last().fail(); c.maximum(nvenc, desk, true, at);
  }
  require(b.rows.size() == 1, "Repeated failures wrote more than one row");
  // A size not tried yet is no repeat: measured at once, and its own waits begin short again.
  require(c.maximum(nvenc, wide, true, at + 1) == 60 && b.flights.size() == ++flights, "A new size waited for the old failure's time");
  b.last().fail(); c.maximum(nvenc, wide, true, at + 2);
  require(c.maximum(nvenc, wide, true, at + 2 + 14999) == 60 && b.flights.size() == flights, "The new size's first repeat came early");
  require(c.maximum(nvenc, wide, true, at + 2 + 15000) == 60 && b.flights.size() == ++flights, "The new size's first repeat did not come after 15 s");
  b.last().finish(120);
  require(c.maximum(nvenc, wide, true, at + 20000) == 120 && b.rows.back() == Row{2, true, 120, 0} && b.rows.size() == 2, "The answer after the failures was not told and written");
}

void savedAnswer() {
  { // A viewer who is back before the Host has measured anything: the saved answer is theirs.
    Bench b; b.file = Saved{2, card, 113}; auto c = b.make();
    require(c.maximum(nvenc, wide, false, 1000) == 113, "A service start with a saved answer told 60");
    require(b.rows == std::vector<Row>{{1, true, 113, 0}} && b.flights.empty() && b.loads == 1, "Taking the saved answer left no row, or measured");
    require(c.maximum(nvenc, wide, false, 2000) == 113 && b.rows.size() == 1 && b.loads == 1, "The file was read again");
  }
  { // Idle after the start: the check of the saved answer waits a minute, then runs once.
    Bench b; b.file = Saved{2, card, 113}; auto c = b.make();
    require(c.maximum(nvenc, desk, true, 1000) == 113 && b.flights.empty(), "The saved answer was checked at once");
    require(c.maximum(nvenc, desk, true, 1000 + 59999) == 113 && b.flights.empty(), "The check came before its minute");
    require(c.maximum(nvenc, desk, true, 1000 + 60000) == 113 && b.flights.size() == 1, "The check did not come after its minute");
    b.last().finish(113);
    require(c.maximum(nvenc, desk, true, 70000) == 113 && b.rows.back() == Row{2, true, 113, 113} && b.rows.size() == 2, "The check left no row");
    require(b.saves == 0, "A confirmed answer was written again");
  }
  { // The check finds another rate.
    Bench b; b.file = Saved{2, card, 113}; auto c = b.make();
    c.maximum(nvenc, desk, true, 0); c.maximum(nvenc, desk, true, 60000); b.last().finish(144);
    require(c.maximum(nvenc, desk, true, 61000) == 144 && b.rows.back() == Row{2, true, 144, 113} && b.file == Saved{2, card, 144} && b.saves == 1, "A corrected answer was not told, written down and saved");
  }
  { // A stream in the minute: the check waits for the Host to be idle.
    Bench b; b.file = Saved{2, card, 113}; auto c = b.make();
    c.maximum(nvenc, desk, true, 0);
    require(c.maximum(nvenc, wide, false, 90000) == 113 && b.flights.empty(), "The check ran during a stream");
    require(c.maximum(nvenc, desk, true, 95000) == 113 && b.flights.size() == 1, "The check did not run once idle");
  }
  // What is not this Host's present encoder is not used, and the Host measures at once as without a file.
  const auto unused = [](const char* reason, const Key& key, auto&& prepare) {
    Bench b; prepare(b); auto c = b.make();
    require(c.maximum(key, wide, false, 0) == 60 && b.rows.empty(), reason);
    require(c.maximum(key, desk, true, 10) == 60 && b.flights.size() == 1, "A Host that could not use its file did not measure at once");
  };
  unused("An answer of another backend rule was used", automatic, [](Bench& b) { b.file = Saved{2, card, 113}; });
  unused("An answer of other cards was used", nvenc, [](Bench& b) { b.file = Saved{2, card, 113}; b.adapters = "10de:1b38:ffffffff"; });
  unused("An answer was used though the cards are gone", nvenc, [](Bench& b) { b.file = Saved{2, card, 113}; b.adapters.clear(); });
  unused("An answer without cards was used", nvenc, [](Bench& b) { b.file = Saved{2, {}, 113}; b.adapters.clear(); });
  unused("A saved 60 was told as an answer", nvenc, [](Bench& b) { b.file = Saved{2, card, 60}; });
  unused("A rate above the top was used", nvenc, [](Bench& b) { b.file = Saved{2, card, 241}; });
  unused("A file that cannot be read stopped the Host", nvenc, [](Bench& b) { b.loadThrows = true; });
  unused("An inventory that cannot be read let the file through", nvenc, [](Bench& b) { b.file = Saved{2, card, 113}; b.adaptersThrow = true; });
  unused("A missing file was an answer", nvenc, [](Bench&) { });
}

void choiceChanges() {
  { // Another encoder choice: nothing is known of it, and it is measured when idle.
    Bench b; auto c = b.make();
    c.maximum(nvenc, desk, true, 0); b.last().finish(113); c.maximum(nvenc, desk, true, 10);
    require(c.maximum(automatic, wide, false, 1000) == 60, "The answer of another choice was told");
    require(c.maximum(automatic, desk, true, 2000) == 60 && b.flights.size() == 2 && b.last().key == automatic, "The new choice was not measured at a size the old one was");
    b.last().finish(144);
    require(c.maximum(automatic, desk, true, 3000) == 144 && b.rows.back() == Row{2, true, 144, 0} && b.file == Saved{1, card, 144}, "The new choice's answer was not told and saved as its own");
    require(c.maximum(nvenc, wide, false, 4000) == 60, "The first choice's answer came back unmeasured");
  }
  { // The choice changes while its measurement runs: that answer is not the new choice's.
    Bench b; auto c = b.make();
    c.maximum(nvenc, desk, true, 0);
    require(c.maximum(automatic, desk, true, 100) == 60 && b.flights.size() == 1, "A second measurement began beside the first");
    b.last().finish(113);
    require(c.maximum(automatic, desk, true, 200) == 60 && b.flights.size() == 2 && b.last().key == automatic, "The old choice's answer was told for the new one, or the new one was not measured");
  }
  { // A named card is part of the choice.
    Bench b; auto c = b.make(); const Key first{2, 11}, second{2, 12};
    c.maximum(first, desk, true, 0); b.last().finish(113); c.maximum(first, desk, true, 10);
    require(c.maximum(second, desk, false, 20) == 60 && c.maximum(second, desk, true, 30) == 60 && b.last().key == second, "Another named card was told the first one's answer");
  }
}

void noCard() {
  { // A Host without a graphics card: 60, no row, and asked again quietly.
    Bench b; auto c = b.make();
    c.maximum(automatic, desk, true, 0); b.last().absent();
    require(c.maximum(automatic, desk, true, 100) == 60 && b.rows.empty() && b.saves == 0, "A Host without a card wrote a row or a file");
    require(c.maximum(automatic, desk, true, 100 + 14999) == 60 && b.flights.size() == 1, "The next look came early");
    require(c.maximum(automatic, desk, true, 100 + 15000) == 60 && b.flights.size() == 2, "A Host whose card was not there yet did not look again");
    b.last().absent(); c.maximum(automatic, desk, true, 20000);
    b.rows.clear();
    for (int64_t at = 20000; at < 20000 + 3600000; at += 1000) { c.maximum(automatic, desk, true, at); if (b.last().ready == false) b.last().absent(); }
    require(b.rows.empty() && b.flights.size() >= 29 && b.flights.size() <= 33, "An hour without a card wrote rows, or looked far more or less often than every two minutes");
    // The card appears (a driver that started after the service).
    c.maximum(automatic, desk, true, 4000000); c.maximum(automatic, desk, true, 4000000 + 120000);
    require(c.measuring() && b.rows.empty(), "The Host stopped looking for a card");
    b.last().finish(113);
    require(c.maximum(automatic, desk, true, 4200000) == 113 && b.rows == std::vector<Row>{{2, true, 113, 0}}, "The card that came was not measured and told");
  }
  { // The cards of a Host that had an answer are gone: 60 from then on, written once.
    Bench b; auto c = b.make();
    c.maximum(nvenc, desk, true, 0); b.last().finish(113); c.maximum(nvenc, desk, true, 10);
    c.maximum(nvenc, wide, true, 1000); b.last().absent();
    require(c.maximum(nvenc, wide, true, 1100) == 60 && b.rows.back() == Row{3, false, 0, 0}, "An answer outlived its cards, or their loss left no row");
    require(c.maximum(nvenc, wide, true, 1100 + 15000) == 60 && b.flights.size() == 3, "The Host did not look for its cards again");
    b.last().finish(113);
    require(c.maximum(nvenc, wide, true, 20000) == 113 && b.rows.back() == Row{2, true, 113, 0}, "The cards' return was not measured and written");
  }
}

void outsideFailures() {
  { // No measurement can be started: a failure like any other.
    Bench b; b.startNothing = true; auto c = b.make();
    require(c.maximum(nvenc, desk, true, 0) == 60 && b.rows == std::vector<Row>{{3, false, 0, 0}} && !c.measuring(), "A measurement that could not start was not a failure");
    require(c.maximum(nvenc, desk, true, 14999) == 60 && b.asked == 1 && c.maximum(nvenc, desk, true, 15000) == 60 && b.asked == 2, "The start was not tried again after 15 s");
    b.startNothing = false; b.startThrows = true;
    require(c.maximum(nvenc, desk, true, 15000 + 30000) == 60 && b.asked == 3 && b.rows.size() == 1, "A start that threw stopped the Host or wrote again");
    b.startThrows = false;
    require(c.maximum(nvenc, desk, true, 45000 + 60000) == 60 && b.flights.size() == 1, "The start was not tried a fourth time");
    b.last().finish(113);
    require(c.maximum(nvenc, desk, true, 110000) == 113, "The measurement that started at last gave no answer");
  }
  { // The file cannot be written: the answer is told all the same, and the next answer tries the file again.
    Bench b; b.saveThrows = true; auto c = b.make();
    c.maximum(nvenc, desk, true, 0); b.last().finish(113);
    require(c.maximum(nvenc, desk, true, 10) == 113 && b.saves == 1 && !b.file, "A failed save lost the answer");
    b.saveThrows = false;
    c.maximum(nvenc, wide, true, 1000); b.last().finish(113);
    require(c.maximum(nvenc, wide, true, 1010) == 113 && b.saves == 2 && b.file == Saved{2, card, 113}, "The answer was not saved once the file could be written");
  }
  { // An answer whose cards could not be named is told and not saved.
    Bench b; auto c = b.make();
    c.maximum(nvenc, desk, true, 0); b.last().finish(113, {});
    require(c.maximum(nvenc, desk, true, 10) == 113 && b.saves == 0, "An answer without its cards was saved");
  }
  { // The journal cannot be written: the rule goes on.
    Bench b; b.recordThrows = true; b.file = Saved{2, card, 113}; auto c = b.make();
    require(c.maximum(nvenc, desk, true, 0) == 113, "A journal failure took the saved answer");
    c.maximum(nvenc, desk, true, 60000); b.last().finish(120);
    require(c.maximum(nvenc, desk, true, 61000) == 120 && b.saves == 1, "A journal failure stopped the measurement's answer");
  }
  { // Nothing outside at all.
    RefreshCeiling c{RefreshCeiling::Hooks{}};
    c.yieldToStream();
    require(c.maximum(nvenc, desk, true, 0) == 60 && c.maximum(nvenc, desk, false, 200000) == 60 && !c.measuring(), "A rule without an outside did not answer 60");
  }
  { // An answer outside what the Host ever tells is brought inside.
    Bench b; auto c = b.make();
    c.maximum(nvenc, desk, true, 0); b.last().finish(500);
    require(c.maximum(nvenc, desk, true, 10) == 240 && b.file->rate == 240, "A rate above 240 was told");
    c.maximum(nvenc, wide, true, 20); b.last().finish(10);
    require(c.maximum(nvenc, wide, true, 30) == 60 && b.file->rate == 60 && b.rows.back() == Row{2, true, 60, 240}, "A rate under 60 was told");
  }
  { // Not idle from the first call on: nothing is measured.
    Bench b; auto c = b.make();
    require(c.maximum(nvenc, wide, false, 0) == 60 && c.maximum(nvenc, wide, false, 100000) == 60 && b.flights.empty() && b.rows.empty(), "A stream without an answer started a measurement");
  }
}

// amf-rate-v1: what a Host with AMD cards alone tells is what a stream has shown; every other card as before.
void amdCards() {
  const std::string amd = "1002:15bf:0a1b2c3d", two = amd + ";1002:744c:00000001", mixed = amd + ";" + card;
  require(RefreshCeiling::onlyAmd(amd) && RefreshCeiling::onlyAmd(two) && !RefreshCeiling::onlyAmd(mixed) && !RefreshCeiling::onlyAmd(card + ";" + amd) && !RefreshCeiling::onlyAmd(card) && !RefreshCeiling::onlyAmd("") && !RefreshCeiling::onlyAmd("10de:1002:00000001"), "Which cards are AMD's");
  { // An answer above 60 that an earlier Host saved for such a card is not used, and the next one is 60.
    Bench b; b.adapters = amd; b.file = Saved{1, amd, 240}; auto c = b.make();
    require(c.maximum(automatic, desk, true, 0) == 60 && b.flights.size() == 1 && b.rows.empty(), "A rate saved for an AMD card was told");
    b.last().finish(60, amd); require(c.maximum(automatic, desk, true, 10) == 60 && b.file == Saved{1, amd, 60}, "The saved rate was not replaced");
  }
  { // A stream whose pictures the card made: 120 from then on, kept in the file, and the cards are looked for once.
    Bench b; b.adapters = amd; auto c = b.make();
    require(c.maximum(automatic, desk, true, 0) == 60, "An AMD card was believed before it had coded a picture"); b.last().finish(60, amd); require(c.maximum(automatic, desk, false, 10) == 60, "60 was not told"); const auto rows = b.rows.size();
    c.coded(automatic, true); require(c.maximum(automatic, desk, false, 20) == 120 && b.file == Saved{1, amd, 120} && b.rows.size() == rows + 1 && b.rows.back() == Row{5, true, 120, 60}, "What a stream showed was not told, kept and recorded");
    b.adaptersThrow = true; c.coded(automatic, true); c.coded(automatic, true); require(b.rows.size() == rows + 1 && b.saves == 2, "A second stream asked for the cards again"); b.adaptersThrow = false;
    // Other display sizes are measured without asking the card anything (supportedRate answers 60): what was shown stays.
    require(c.maximum(automatic, wide, true, 100) == 120 && b.flights.size() == 2, "Other sizes were not looked at"); b.last().finish(60, amd); require(c.maximum(automatic, wide, true, 110) == 120 && b.file == Saved{1, amd, 120}, "A measurement that asks nothing took the rate back");
    // Another card, or none of AMD's alone any more: shown of these is nothing.
    require(c.maximum(automatic, desk, true, 200) == 120, "The rate was lost while a measurement ran"); b.last().finish(60, two); require(c.maximum(automatic, desk, true, 210) == 60, "What one card showed was told of two");
  }
  { // The processor made the pictures because the card did not: 60 again, and the file says so.
    Bench b; b.adapters = amd; b.file = Saved{1, amd, 120}; auto c = b.make();
    require(c.maximum(automatic, desk, true, 0) == 120 && b.rows == std::vector<Row>{{1, true, 120, 0}} && b.flights.empty(), "A rate that a stream had shown was not told after a service start");
    require(c.maximum(automatic, desk, true, 60000) == 120 && b.flights.size() == 1, "It was not looked at later"); b.last().finish(60, amd); require(c.maximum(automatic, desk, true, 60010) == 120, "The look after a service start took it back");
    c.coded(automatic, false); require(c.maximum(automatic, desk, false, 60020) == 60 && b.file == Saved{1, amd, 60} && b.rows.back() == Row{5, true, 60, 120}, "A card that gave no picture is still told at 120");
    const auto rows = b.rows.size(); c.coded(automatic, false); require(b.rows.size() == rows, "The second stream of a card that gives none wrote again");
    c.coded(automatic, true); require(c.maximum(automatic, desk, false, 60030) == 120 && b.file == Saved{1, amd, 120}, "A card that works again is not told again");
  }
  { // Before the first question of a service start, and a file that cannot be written.
    Bench b; b.adapters = amd; b.saveThrows = true; auto c = b.make(); c.coded(automatic, true); require(c.maximum(automatic, desk, false, 0) == 120, "A stream before the first report taught nothing");
    require(c.maximum(automatic, desk, true, 5) == 120, "It was lost"); b.last().finish(60, amd); require(c.maximum(automatic, desk, true, 10) == 120, "Without the file a measurement took it back"); }
  for (const auto& cards : {mixed, card, std::string()}) { // With a card of another vendor the answer is that card's.
    Bench b; b.adapters = cards; auto c = b.make(); c.coded(automatic, true); c.coded(automatic, false); require(c.maximum(automatic, desk, false, 0) == 60 && b.rows.empty() && !b.saves, "A stream answered for another vendor's card"); }
  { Bench b; b.adapters = mixed; b.file = Saved{1, mixed, 144}; auto c = b.make(); require(c.maximum(automatic, desk, true, 0) == 144, "A saved rate of a Host with another card beside it was lost"); }
  // The measurement: what the other cards' encoders were asked, in the same order, and what was told of them.
  for (const int takes : {240, 239, 165, 144, 113, 61, 60}) {
    std::vector<int> asked, before; const auto accepts = [&](int fps) { before.push_back(fps); return fps <= takes; };
    const int old = [&] { if (accepts(240)) return 240; int low = 60, high = 239; while (low < high) { const int middle = (low + high + 1) / 2; if (accepts(middle)) low = middle; else high = middle - 1; } return low; }();
    const int now = RefreshCeiling::highest([&](int fps) { asked.push_back(fps); return fps <= takes; });
    require(now == old && now == takes && asked == before, "Another card's rate is measured otherwise");
  }
  bool thrown = false; try { (void)RefreshCeiling::highest([](int fps) { if (fps > 60) throw std::runtime_error("busy"); return false; }); } catch (...) { thrown = true; } require(thrown, "A failure that is no refusal became an answer");
}

void file() {
  const Saved saved{2, "10de:1b38:0a1b2c3d", 113};
  const auto bytes = RefreshCeiling::bytes(saved);
  require(bytes == "{\"schema\":1,\"mode\":2,\"adapters\":\"10de:1b38:0a1b2c3d\",\"rate\":113}", "The saved line is not the documented one");
  require(RefreshCeiling::parse(bytes) == std::optional(saved), "The Host cannot read what it writes");
  const Saved two{4, "1002:73bf:00000001;8086:4680:ffffffff", 240}, low{1, "8086:4680:12345678", 60};
  require(RefreshCeiling::parse(RefreshCeiling::bytes(two)) == std::optional(two) && RefreshCeiling::parse(RefreshCeiling::bytes(low)) == std::optional(low), "Two cards, or the ends of the range, do not read back");
  for (const char* wrong : {
      "", "{}", "{\"schema\":2,\"mode\":2,\"adapters\":\"10de:1b38:0a1b2c3d\",\"rate\":113}",
      "{\"schema\":1,\"mode\":0,\"adapters\":\"10de:1b38:0a1b2c3d\",\"rate\":113}",
      "{\"schema\":1,\"mode\":5,\"adapters\":\"10de:1b38:0a1b2c3d\",\"rate\":113}",
      "{\"schema\":1,\"mode\":2,\"adapters\":\"\",\"rate\":113}",
      "{\"schema\":1,\"mode\":2,\"adapters\":\"10DE:1B38\",\"rate\":113}",
      "{\"schema\":1,\"mode\":2,\"adapters\":\"NVIDIA GRID\",\"rate\":113}",
      "{\"schema\":1,\"mode\":2,\"adapters\":\"10de:1b38:0a1b2c3d\",\"rate\":59}",
      "{\"schema\":1,\"mode\":2,\"adapters\":\"10de:1b38:0a1b2c3d\",\"rate\":241}",
      "{\"schema\":1,\"mode\":2,\"adapters\":\"10de:1b38:0a1b2c3d\",\"rate\":0113}",
      "{\"schema\":1,\"mode\":2,\"adapters\":\"10de:1b38:0a1b2c3d\",\"rate\":113.5}",
      "{\"schema\":1,\"mode\":2,\"adapters\":\"10de:1b38:0a1b2c3d\",\"rate\":-113}",
      "{\"schema\":1,\"mode\":2,\"adapters\":\"10de:1b38:0a1b2c3d\",\"rate\":113}\n",
      "{\"schema\":1,\"mode\":2,\"adapters\":\"10de:1b38:0a1b2c3d\",\"rate\":113,\"more\":1}",
      "{\"schema\":1,\"mode\":2,\"adapters\":\"10de:1b38:0a1b2c3d\",\"rate\":113",
      "{\"schema\":1,\"mode\":2,\"adapters\":\"10de:1b38:0a1b2c3d",
      " {\"schema\":1,\"mode\":2,\"adapters\":\"10de:1b38:0a1b2c3d\",\"rate\":113}",
      "{\"mode\":2,\"schema\":1,\"adapters\":\"10de:1b38:0a1b2c3d\",\"rate\":113}"})
    require(!RefreshCeiling::parse(wrong), wrong);
  require(!RefreshCeiling::parse("{\"schema\":1,\"mode\":2,\"adapters\":\"" + std::string(129, 'a') + "\",\"rate\":113}") &&
          RefreshCeiling::parse("{\"schema\":1,\"mode\":2,\"adapters\":\"" + std::string(128, 'a') + "\",\"rate\":113}"), "The cards' text has no length limit, or the wrong one");
  require(!RefreshCeiling::parse(std::string(300, '{')), "A long file was read");
}
}

int main() {
  try {
    firstStartAndStreams();
    streamDuringMeasurement();
    failureWithAnAnswer();
    failureWithNothingKnown();
    savedAnswer();
    choiceChanges();
    noCard();
    outsideFailures();
    amdCards();
    file();
    std::printf("refresh ceiling: %lld checks\n", checks);
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "refresh ceiling test failed after %lld checks: %s\n", checks, error.what());
    return 1;
  }
}
