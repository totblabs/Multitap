// What a person hears of a trace of size-sound.mjs: the packets go, at the moments they came, through the Windows app's own sound buffer, Opus decoder and path gate, and the sound that
// would have left the speaker is listened to. For every change of the size: how long it was silent, where that time went, which moment of the program was heard before and after (nothing
// twice, nothing late) and how far the sound is from the picture.
//   size-sound-heard.exe <trace-*.jsonl> <app> [pcm file]
// app: pc (Windows app up to 1.1.118: it keeps the sound of before until the new stream.info, then starts a new player), phone (Android app up to 1.1.86: it stops at the relay's word that
// the size changes), pc-kept and phone-kept (the apps after them: one player over every size, told of the new stream at its stream.info). The times of an app's own work are assumptions, the same
// for every trace: 30 ms until the new size can be taken (another number: pc:80, phone-kept:150), and for a new player 30 ms more until Windows gives it the device.
// What UDP brings for the new size before that is lost, as at the app's gate; what the WebSocket brings waits.
// Built from a Host build tree: cmake --build <tree> --target MultitapSizeSoundHeard.
#include "../../apps/windows_client/windows/runner/audio_jitter.h"
#include "../../apps/windows_client/windows/runner/opus_audio_decoder.h"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <numeric>
#include <string>
namespace {
using multitap::AudioJitterBuffer; using multitap::OpusAudioDecoder;
constexpr double rate = 48000;
struct Row { std::string kind; double t = 0; int epoch = 0; int64_t pts = 0; bool udp = false, key = false, again = false, opus = true; std::vector<uint8_t> bytes; std::map<std::string, double> stages; };
std::string text(const std::string& line, const char* name) { const auto at = line.find('"' + std::string(name) + "\":\""); if (at == std::string::npos) return {}; const auto from = at + std::string(name).size() + 4; return line.substr(from, line.find('"', from) - from); }
std::optional<double> number(const std::string& line, const char* name) { const auto at = line.find('"' + std::string(name) + "\":"); if (at == std::string::npos) return {}; const char* from = line.c_str() + at + std::string(name).size() + 3; char* end = nullptr; const double v = std::strtod(from, &end); return end == from ? std::nullopt : std::optional(v); }
std::vector<uint8_t> base64(const std::string& in) {
  static const auto table = [] { std::array<int, 256> t; t.fill(-1); const char* all = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"; for (int i = 0; i < 64; ++i) t[uint8_t(all[i])] = i; return t; }();
  std::vector<uint8_t> out; uint32_t bits = 0; int have = 0; for (const char c : in) { const int v = table[uint8_t(c)]; if (v < 0) continue; bits = bits << 6 | uint32_t(v); if ((have += 6) >= 8) { have -= 8; out.push_back(uint8_t(bits >> have)); } } return out;
}
std::vector<Row> read(const char* name) {
  std::vector<Row> rows; std::ifstream file(name); std::string line; static const char* const stages[] = {"suspendMs", "displayMs", "sdkMs", "settleMs", "confirmMs", "startMs", "captureMs", "encoderMs", "audioMs"};
  while (std::getline(file, line)) {
    if (line.empty()) continue; Row row; row.kind = text(line, "e"); row.t = number(line, "t").value_or(0); row.epoch = int(number(line, "ep").value_or(0)); row.pts = int64_t(number(line, "pts").value_or(0)); row.udp = text(line, "p") == "u"; row.key = number(line, "k").value_or(0) == 1; row.again = number(line, "again").value_or(1) > 1;
    if (row.kind == "s") row.bytes = base64(text(line, "d"));
    if (row.kind == "info") { row.opus = text(line, "format") != "s16le"; for (const char* s : stages) if (const auto v = number(line, s)) row.stages[s] = *v; }
    rows.push_back(std::move(row));
  }
  return rows;
}
double median(std::vector<double> v) { if (v.empty()) return NAN; std::sort(v.begin(), v.end()); return v.size() % 2 ? v[v.size() / 2] : (v[v.size() / 2 - 1] + v[v.size() / 2]) / 2; }
std::string show(double v) { if (std::isnan(v)) return "null"; char s[32]; std::snprintf(s, sizeof s, "%.1f", v); return s; }

// One player of the app: RemoteAudio (remote_audio.cpp), its render thread and the shared-mode device, in the trace's time.
struct Player {
  OpusAudioDecoder decoder; AudioJitterBuffer buffer; bool opus = true; double from = 0, deviceAt = 0, looked = 0; bool woken = false, anew = false, refills; std::deque<std::array<int16_t, 2>> device;
  // refills: a packet that is on time is played after what was concealed for it (the Windows app after 1.1.118).
  Player(bool opusStream, double at, double openMs, bool refill) : opus(opusStream), from(at), deviceAt(at + openMs), refills(refill) { if (!decoder.Open()) throw std::runtime_error("Opus"); }
  void packet(const Row& row, double now) {
    const uint64_t us = uint64_t(now * 1000); const auto accept = [&](uint64_t pts, const uint8_t* pcm, size_t size) { buffer.Push(pts, pcm, size, us); woken = true; };
    if (!opus) { buffer.Arrived(uint64_t(row.pts), us); accept(uint64_t(row.pts), row.bytes.data(), row.bytes.size()); return; }
    if (std::exchange(anew, false) && !decoder.Open()) throw std::runtime_error("Opus");
    bool onTime = false; if (!decoder.Stale(row.bytes.data(), row.bytes.size())) onTime = OpusAudioDecoder::OnTime(buffer.Arrived(uint64_t(row.pts), us)) && refills;
    const auto before = decoder.counters(); decoder.Decode(uint64_t(row.pts), row.bytes.data(), row.bytes.size(), accept, onTime); const auto& after = decoder.counters();
    if (after.late_concealed != before.late_concealed) buffer.NoteLate(); if (after.pauses != before.pauses) buffer.NotePause();
  }
  // The same player goes on in the next stream (RemoteAudio::Continue): its Opus begins anew with the first packet.
  void renew() { buffer.NewStream(); anew = true; }
  void look(double now) {
    if (now < deviceAt || (!woken && now - looked < 5)) return; woken = false; looked = now; const uint32_t padding = uint32_t(device.size());
    if (opus) while (buffer.Starving(padding) && decoder.Conceal([&](uint64_t pts, const uint8_t* pcm, size_t size) { buffer.PushConcealed(pts, pcm, size); })) {}
    std::vector<uint8_t> out(4800 * 4); const uint32_t n = buffer.Pull(out.data(), 4800 - std::min(4800u, padding), padding, uint64_t(now * 1000)); const auto* pcm = reinterpret_cast<const int16_t*>(out.data()); for (uint32_t i = 0; i < n; ++i) device.push_back({pcm[2 * i], pcm[2 * i + 1]});
  }
};
struct Change { double ask = 0, word = NAN, info = NAN, key = NAN, lastOld = NAN, firstNew = NAN; int epoch = 0; std::map<std::string, double> stages; };
}
int main(int argc, char** argv) {
  if (argc < 3) return 2; const std::string app = argv[2], name = app.substr(0, app.find(':')); const bool phone = name.starts_with("phone"), kept = name.ends_with("-kept"); const double playerMs = app.size() > name.size() ? std::atof(app.c_str() + name.size() + 1) : 30; constexpr double deviceMs = 30;
  if (name != "pc" && name != "phone" && name != "pc-kept" && name != "phone-kept") return 2;
  try {
    const auto rows = read(argv[1]); if (rows.empty()) throw std::runtime_error("an empty trace"); const double begin = rows.front().t, end = rows.back().t + 300;
    std::vector<Change> changes; double plays = NAN;
    std::unique_ptr<Player> player; int epoch = rows.front().epoch; bool opus = rows.front().opus, delivered = true, held = false, gone = false; double ready = begin; std::deque<const Row*> waiting;
    std::vector<int16_t> heard(size_t((end - begin) * 48) + 480); struct Pass { double t; int64_t pts; int epoch; }; std::vector<Pass> passes; std::map<int, double> pictureFloor; double nextPass = begin; size_t at = 0; uint64_t underruns = 0, overruns = 0, concealed = 0;
    const auto close = [&] { if (player) { underruns += player->buffer.counters().underruns; overruns += player->buffer.counters().overruns; concealed += player->buffer.counters().concealed_frames; } player.reset(); };
    player = std::make_unique<Player>(opus, begin, 0, kept);
    for (double now = begin; now < end; now += 0.25) {
      for (; at < rows.size() && rows[at].t <= now; ++at) {
        const Row& r = rows[at];
        if (r.kind == "ask") { if (!r.again) { changes.push_back({}); changes.back().ask = r.t; } held = true; }
        else if (r.kind == "stream.resizing" || r.kind == "stream.tracks.resizing") { if (!changes.empty() && std::isnan(changes.back().word)) changes.back().word = r.t; if ((phone && !kept) || r.kind == "stream.tracks.resizing") { close(); waiting.clear(); gone = true; } }
        else if (r.kind == "info") { if (r.epoch == epoch) continue; epoch = r.epoch; const bool same = kept && player && opus == r.opus; opus = r.opus; delivered = gone = false; waiting.clear(); if (same) player->renew(); else close(); ready = r.t + playerMs; if (!changes.empty()) { auto& c = changes.back(); if (std::isnan(c.info)) { c.info = r.t; c.epoch = epoch; c.stages = r.stages; } } }
        else if (r.kind == "v") { if (r.epoch == epoch && r.key) { if (!delivered && !changes.empty() && changes.back().epoch == epoch && std::isnan(changes.back().key)) changes.back().key = r.t; delivered = true; held = false; } const double floor = r.t - double(r.pts) / 1000; const auto f = pictureFloor.find(r.epoch); if (f == pictureFloor.end()) pictureFloor[r.epoch] = floor; else f->second = std::min(f->second, floor); }
        else if (r.kind == "plays") plays = number(std::string("\"at\":") + "0", "at").value_or(0), plays = r.t;
        else if (r.kind == "s") {
          if (!changes.empty()) { auto& c = changes.back(); if (std::isnan(c.info)) c.lastOld = r.t; else if (std::isnan(c.firstNew) && r.epoch == c.epoch) c.firstNew = r.t; }
          if (r.epoch != epoch || !delivered || gone || (!r.udp && held) || (r.udp && now < ready)) continue;
          waiting.push_back(&r);
        }
      }
      if (!player && now >= ready && ready >= begin && delivered) { player = std::make_unique<Player>(opus, ready, std::max(0.0, ready + deviceMs - now), kept); }
      if (player) { if (now >= ready) for (; !waiting.empty(); waiting.pop_front()) player->packet(*waiting.front(), now); player->look(now); }
      if (now >= nextPass) {
        const size_t out = size_t((nextPass - begin) * 48); if (player && !player->device.empty()) { const auto pts = player->buffer.PlayingPtsUs(uint64_t(now * 1000)); passes.push_back({now, pts ? *pts : -1, epoch}); for (size_t i = 0; i < 480 && !player->device.empty(); ++i) { heard[out + i] = player->device.front()[0]; player->device.pop_front(); } }
        nextPass += 10;
      }
    }
    close();
    if (argc > 3) { std::ofstream pcm(argv[3], std::ios::binary); pcm.write(reinterpret_cast<const char*>(heard.data()), std::streamsize(heard.size() * 2)); }
    // Loud or silent, by the millisecond.
    const size_t total = heard.size() / 48; std::vector<double> level(total); for (size_t m = 0; m < total; ++m) { double sum = 0; for (size_t i = 0; i < 48; ++i) sum += double(heard[m * 48 + i]) * heard[m * 48 + i]; level[m] = std::sqrt(sum / 48); }
    std::vector<double> loud; for (const double v : level) if (v > 50) loud.push_back(v); const double normal = loud.empty() ? 1e9 : median(loud), silent = normal / 10; const auto index = [&](double t) { return size_t(std::clamp((t - begin), 0.0, double(total - 1))); };
    // The moment of the program that is heard at a millisecond: the tone rises from 1 to 5 kHz within 4 s (sound.cs), so its frequency says it. Over 12 ms, from one upward crossing to the last.
    const auto moment = [&](double t) { const size_t from = index(t) * 48; double first = NAN, last = NAN; int waves = -1; for (size_t i = from + 1; i < from + 576 && i < heard.size(); ++i) if (heard[i - 1] < 0 && heard[i] >= 0) { const double x = double(i) - double(heard[i]) / (double(heard[i]) - heard[i - 1]); if (std::isnan(first)) first = x; last = x; ++waves; } if (waves < 8 || level[index(t)] < silent || level[index(t + 11)] < silent) return double(NAN); const double hz = waves * rate / (last - first), middle = ((first + last) / 2 - double(from)) / 48; return hz - 1000 - middle; };
    // How long after its moment the program is heard, but for a constant: the same number means in time. Within the 4 s the tone takes.
    const auto delay = [&](double from, double to) { std::vector<double> all; double reference = NAN; for (double t = from; t < to; t += 7) { const double m = moment(t), after = moment(t + 12); if (std::isnan(m) || m < 30 || m > 3950 || !(std::abs(after - m - 12) < 4)) continue; double d = std::fmod(t - begin - m, 4000); if (std::isnan(reference)) reference = d; while (d - reference > 2000) d -= 4000; while (d - reference < -2000) d += 4000; all.push_back(d); } return median(all); };
    const auto apart = [](double later, double earlier) { double d = std::fmod(later - earlier, 4000); if (d > 2000) d -= 4000; if (d < -2000) d += 4000; return d; };
    const auto behindPicture = [&](double from, double to, int of) { std::vector<double> all; const auto floor = pictureFloor.find(of); if (floor == pictureFloor.end()) return double(NAN); for (const auto& p : passes) if (p.t >= from && p.t < to && p.epoch == of && p.pts >= 0) all.push_back(p.t - double(p.pts) / 1000 - floor->second); return median(all); };
    std::vector<double> longest, sum, pictures, infos, late, sync, backs, rounds, roundSums; int back = 0, n = 0;
    for (size_t i = 0; i < changes.size(); ++i) {
      const auto& c = changes[i]; if (std::isnan(c.key)) { std::cout << "{\"change\":" << i << ",\"unfinished\":true}\n"; continue; }
      const double next = i + 1 < changes.size() ? changes[i + 1].ask : end - 300, until = std::min(next, c.key + 2500); double run = 0, most = 0, mostAt = NAN, all = 0, lastLoud = NAN, firstLoud = NAN;
      for (double t = c.ask; t < until; ++t) { if (level[index(t)] < silent) { ++run; ++all; if (run > most) { most = run; mostAt = t - run + 1; } } else run = 0; }
      // The nearest 75 ms before and after it that sound all the time: a machine whose own sound breaks up has short pieces of sound between silences, which say nothing.
      double hushed = 0;
      if (most > 0) {
        const auto sounds = [&](double from) { for (double t = from; t < from + 75; ++t) if (level[index(t)] < silent) return false; return true; };
        lastLoud = mostAt - 75; firstLoud = mostAt + most + 1; for (int k = 0; k < 600 && !sounds(lastLoud); ++k) --lastLoud; for (int k = 0; k < 600 && !sounds(firstLoud); ++k) ++firstLoud;
        lastLoud += 75; for (double t = lastLoud; t < firstLoud; ++t) hushed += level[index(t)] < silent;
      }
      // Twice or left out: how far the program went on over the silence, against the clock.
      const double before = delay(c.ask - 700, c.ask), after = delay(c.key + 400, until), over = most > 15 ? apart(delay(firstLoud, firstLoud + 60), delay(lastLoud - 74, lastLoud - 14)) : NAN; const int old = i ? changes[i - 1].epoch : rows.front().epoch; const double syncBefore = behindPicture(c.ask - 700, c.ask, old), syncAfter = behindPicture(c.key + 400, until, c.epoch);
      const bool twice = !std::isnan(over) && hushed + 1 - over < -5; back += twice; ++n; longest.push_back(most); sum.push_back(all); pictures.push_back(c.key - c.ask); infos.push_back(c.info - c.ask); if (!std::isnan(after) && !std::isnan(before)) late.push_back(apart(after, before)); if (!std::isnan(syncAfter)) sync.push_back(syncAfter); if (!std::isnan(syncBefore)) backs.push_back(syncBefore);
      std::cout << "{\"change\":" << i << ",\"silentMs\":" << show(most) << ",\"silentAllMs\":" << show(all) << ",\"silentFromMs\":" << show(mostAt - c.ask) << ",\"wordMs\":" << show(c.word - c.ask) << ",\"lastOldMs\":" << show(c.lastOld - c.ask) << ",\"infoMs\":" << show(c.info - c.ask) << ",\"keyMs\":" << show(c.key - c.ask) << ",\"firstNewMs\":" << show(c.firstNew - c.ask)
                << ",\"programOverMs\":" << show(std::isnan(over) ? NAN : hushed + 1 - over) << ",\"laterByMs\":" << show(apart(after, before)) << ",\"behindPictureMs\":[" << show(syncBefore) << ',' << show(syncAfter) << "]";
      for (const auto& [name, v] : c.stages) std::cout << ",\"" << name << "\":" << show(v); std::cout << "}\n";
    }
    // Changes that follow each other at once are one time of silence to a person.
    for (size_t i = 0; i < changes.size();) {
      size_t last = i; while (last + 1 < changes.size() && !(changes[last + 1].ask - changes[last].key > 1500)) ++last;
      const double until = std::min(last + 1 < changes.size() ? changes[last + 1].ask : end - 300, (std::isnan(changes[last].key) ? end - 2800 : changes[last].key) + 2500); double run = 0, most = 0, all = 0;
      for (double t = changes[i].ask; t < until; ++t) if (level[index(t)] < silent) { ++all; most = std::max(most, ++run); } else run = 0;
      rounds.push_back(most); roundSums.push_back(all); i = last + 1;
    }
    const auto max = [](const std::vector<double>& v) { return v.empty() ? NAN : *std::max_element(v.begin(), v.end()); }; const auto min = [](const std::vector<double>& v) { return v.empty() ? NAN : *std::min_element(v.begin(), v.end()); };
    // Outside the changes: nothing of this is theirs.
    double quietElsewhere = 0; for (size_t m = 0; m < total; ++m) { const double t = begin + double(m); if (level[m] >= silent || t < begin + 700 || t > end - 700) continue; bool of = false; for (const auto& c : changes) of = of || (t >= c.ask && t < (std::isnan(c.key) ? end : c.key + 2500)); if (!of) ++quietElsewhere; }
    std::cout << "{\"summary\":\"" << app << "\",\"changes\":" << n << ",\"silentMs\":{\"median\":" << show(median(longest)) << ",\"longest\":" << show(max(longest)) << ",\"shortest\":" << show(min(longest)) << "},\"silentAllMs\":{\"median\":" << show(median(sum)) << ",\"longest\":" << show(max(sum)) << "},\"rounds\":{\"count\":" << rounds.size() << ",\"silentMs\":" << show(median(rounds)) << ",\"longest\":" << show(max(rounds)) << ",\"allMs\":" << show(median(roundSums)) << ",\"allLongest\":" << show(max(roundSums)) << "},\"infoMs\":{\"median\":" << show(median(infos)) << ",\"longest\":" << show(max(infos)) << "},\"pictureMs\":{\"median\":" << show(median(pictures)) << ",\"longest\":" << show(max(pictures))
              << "},\"laterByMs\":{\"median\":" << show(median(late)) << ",\"most\":" << show(max(late)) << ",\"least\":" << show(min(late)) << "},\"behindPictureMs\":{\"before\":" << show(median(backs)) << ",\"after\":" << show(median(sync)) << ",\"most\":" << show(max(sync)) << "},\"heardTwice\":" << back << ",\"quietElsewhereMs\":" << show(quietElsewhere) << ",\"underruns\":" << underruns << ",\"overruns\":" << overruns << ",\"concealedMs\":" << show(double(concealed) / 48) << "}\n";
    return 0;
  } catch (const std::exception& error) { std::cerr << "size-sound-heard: " << error.what() << "\n"; return 1; }
}
