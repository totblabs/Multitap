// The Host's own USB speaker (speaker_device.hpp): its descriptors, its control requests (mute, volume, the sound interface's
// settings), the isochronous packets on the wire with broken input, when each transfer is over, the kernel's side with a clock the
// test drives, the same over the loopback server with its own clock and a fake kernel, a redirected device that still gets no
// isochronous transfer, and the service's owner with a substituted controller. Nothing is installed or attached on this machine.
#include <winsock2.h>
#include "speaker_device.hpp"
#include "pointer_device.hpp"
#include <array>
#include <cstring>
#include <iostream>
using namespace host;
using namespace std::chrono_literals;
namespace {
unsigned checks = 0;
void require(bool condition, const std::string& reason) { ++checks; if (!condition) throw std::runtime_error(reason); }
bool waitFor(const std::function<bool()>& condition, int milliseconds = 3000) {
  for (int waited = 0; waited < milliseconds; waited += 5) { if (condition()) return true; Sleep(5); }
  return condition();
}
using Clock = usb::SpeakerDeviceCore::Clock;
constexpr uint32_t devid = 0x00010001u;
usb::Urb submitUrb(uint32_t seq, uint32_t direction, uint32_t endpoint, int32_t length, std::array<uint8_t, 8> setup = {}) {
  usb::Urb urb; urb.command = usb::cmdSubmit; urb.seq = seq; urb.devid = devid; urb.direction = direction; urb.endpoint = endpoint; urb.length = length; urb.packets = -1;
  std::memcpy(urb.setup, setup.data(), 8); return urb;
}
usb::Urb unlinkUrb(uint32_t seq, uint32_t target) { usb::Urb urb; urb.command = usb::cmdUnlink; urb.seq = seq; urb.devid = devid; urb.target = target; return urb; }
// A transfer of [count] milliseconds of sound.
std::vector<usb::IsoPacket> packetsOf(int count, uint32_t bytes = usb::uac::packetBytes) { std::vector<usb::IsoPacket> out; for (int i = 0; i < count; ++i) out.push_back({uint32_t(i) * bytes, bytes, 0, 0}); return out; }
usb::Urb soundUrb(uint32_t seq, int packets) { auto urb = submitUrb(seq, 0, 1, packets * usb::uac::packetBytes); urb.packets = packets; return urb; }
usb::Bytes soundOf(int packets) { return usb::Bytes(size_t(packets) * usb::uac::packetBytes, 0x11); }
uint32_t seqOf(const usb::Bytes& reply) { return usb::get32(&reply[4]); }
int32_t status(const usb::Bytes& reply) { return int32_t(usb::get32(&reply[20])); }
usb::Bytes payload(const usb::Bytes& reply) { return usb::Bytes(reply.begin() + 48, reply.end()); }

void descriptors() {
  const auto& device = usb::uac::deviceDescriptor(); const auto& config = usb::uac::configurationDescriptor();
  require(device.size() == 18 && device[0] == 18 && device[4] == 0 && device[8] == 0x09 && device[9] == 0x12 && device[10] == 3 && device[11] == 0, "The device is not 1209:0003 with its classes in the interfaces");
  require(size_t(config[2] | config[3] << 8) == config.size() && config[4] == 2, "The configuration does not say its length and two interfaces");
  // Every descriptor's length adds up to the whole, and so do the units of the control interface to its own total.
  size_t at = 0, units = 0, unitsSaid = 0, interfaces = 0, endpoints = 0, atEndpoint = 0; int within = -1, setting = -1;
  while (at < config.size()) {
    require(config[at] >= 2 && at + config[at] <= config.size(), "A descriptor overruns the configuration");
    if (config[at + 1] == 4) { ++interfaces; within = config[at + 2]; setting = config[at + 3]; require(config[at + 5] == 1 && config[at + 6] == (within == 0 ? 1 : 2) && config[at + 4] == (setting == 1 ? 1 : 0), "An interface is not an audio one, or has other endpoints than its setting"); }
    if (config[at + 1] == 0x24 && within == 0) { units += config[at]; if (config[at + 2] == 1) unitsSaid = size_t(config[at + 5] | config[at + 6] << 8); }
    if (config[at + 1] == 5) { ++endpoints; atEndpoint = at; require(within == 1 && setting == 1, "The endpoint is not in the setting that plays"); }
    at += config[at];
  }
  require(at == config.size() && interfaces == 3 && endpoints == 1 && units == unitsSaid && units == 9 + 12 + 10 + 9, "The configuration's descriptors do not add up");
  require(config[atEndpoint] == 9 && config[atEndpoint + 2] == 0x01 && (config[atEndpoint + 3] & 3) == 1 && (config[atEndpoint + 4] | config[atEndpoint + 5] << 8) == 192 && config[atEndpoint + 6] == 1, "The endpoint is not isochronous OUT with 192 bytes a millisecond");
  const auto name = usb::uac::stringDescriptor(2); std::string text; for (size_t i = 2; i < name->size(); i += 2) text += char((*name)[i]);
  require(text == "Multitap Speaker" && (*name)[0] == name->size() && !usb::uac::stringDescriptor(4), "The name is not Multitap Speaker");
}

void controls() {
  usb::uac::Level level; uint8_t setting = 0;
  const auto ask = [&](std::array<uint8_t, 8> setup, const usb::Bytes& sent = {}) { return usb::uac::control(setup.data(), sent, level, setting); };
  const auto get = [&](uint8_t request, uint8_t what, uint8_t channel, uint8_t length) { return ask({0xA1, request, channel, what, 0, 2, length, 0}); };
  const auto set = [&](uint8_t what, uint8_t channel, const usb::Bytes& sent, uint8_t request = 1) { return ask({0x21, request, channel, what, 0, 2, uint8_t(sent.size()), 0}, sent); };
  require(get(0x81, 1, 0, 1).data == usb::Bytes{0} && set(1, 0, {1}).status == 0 && level.mute && get(0x81, 1, 0, 1).data == usb::Bytes{1}, "The mute was not set and read back");
  require(get(0x82, 2, 1, 2).data == usb::Bytes{0x00, 0xC4} && get(0x83, 2, 2, 2).data == usb::Bytes{0, 0} && get(0x84, 2, 1, 2).data == usb::Bytes{0x40, 0}, "The volume's range is not -60 dB to 0 dB in quarters");
  require(set(2, 1, {0x00, 0xF6}).status == 0 && level.volume[0] == -2560 && level.volume[1] == 0 && get(0x81, 2, 1, 2).data == usb::Bytes{0x00, 0xF6}, "The left volume was not set alone and read back");
  require(set(2, 2, {0x00, 0x80}).status == 0 && level.volume[1] == usb::uac::volumeMin && set(2, 2, {0x00, 0x10}).status == 0 && level.volume[1] == usb::uac::volumeMax, "A volume outside the range was kept");
  // Everything the unit does not have stalls, and changes nothing.
  const auto before = level;
  for (const auto& bad : {get(0x81, 1, 1, 1), get(0x81, 2, 0, 2), get(0x81, 2, 3, 2), get(0x81, 7, 0, 1), get(0x85, 2, 1, 2), get(0x01, 2, 1, 2), get(0x82, 1, 0, 1), set(1, 0, {1, 1}), set(1, 0, {}), set(2, 1, {1}), set(2, 1, {0, 0}, 2), set(2, 0, {0, 0}),
                          ask({0xA1, 0x81, 0, 1, 0, 3, 1, 0}), ask({0xA1, 0x81, 0, 1, 1, 2, 1, 0}), ask({0x22, 1, 0, 1, 1, 0, 3, 0}, {0x80, 0xBB, 0}), ask({0xC0, 1, 0, 0, 0, 0, 4, 0}), ask({0x80, 6, 0, 6, 0, 0, 10, 0})})
    require(bad.status == -32 && bad.data.empty(), "A request the speaker does not have was answered");
  require(level == before, "A refused request changed the volume");
  // The sound interface has two settings, the control interface one.
  require(ask({0x01, 0x0B, 1, 0, 1, 0, 0, 0}).status == 0 && setting == 1 && ask({0x81, 0x0A, 0, 0, 1, 0, 1, 0}).data == usb::Bytes{1} && ask({0x81, 0x0A, 0, 0, 0, 0, 1, 0}).data == usb::Bytes{0}, "The sound interface's setting was not kept");
  require(ask({0x01, 0x0B, 2, 0, 1, 0, 0, 0}).status == -32 && ask({0x01, 0x0B, 1, 0, 0, 0, 0, 0}).status == -32 && ask({0x01, 0x0B, 0, 0, 2, 0, 0, 0}).status == -32 && setting == 1, "A setting that does not exist was chosen");
  require(ask({0x80, 6, 0, 2, 0, 0, 9, 0}).data.size() == 9 && ask({0x80, 6, 0, 2, 0, 0, 255, 0}).data == usb::uac::configurationDescriptor(), "The configuration did not come in the length asked for");
}

void wire() {
  const auto packets = packetsOf(10); usb::Bytes bytes; for (const auto& one : packets) { usb::put32(bytes, one.offset); usb::put32(bytes, one.length); usb::put32(bytes, one.actual); usb::put32(bytes, uint32_t(one.status)); }
  require(bytes.size() == 160 && usb::decodeIsoPackets(bytes.data(), bytes.size(), 10) == packets, "Ten packets were not read exactly");
  for (const int count : {0, -1, 9, 11, usb::usbipMaxIsoPackets + 1}) require(!usb::decodeIsoPackets(bytes.data(), bytes.size(), count), "A number of packets that the bytes do not hold was read");
  require(!usb::decodeIsoPackets(bytes.data(), bytes.size() - 1, 10), "A cut packet was read");
  require(usb::isoPacketsFill(packets, 1920, 192) && !usb::isoPacketsFill(packets, 1919, 192) && !usb::isoPacketsFill(packets, 1921, 192) && !usb::isoPacketsFill(packets, 1920, 191), "Packets that do not fill the buffer, or are too long, passed");
  auto broken = packets; broken[3].offset += 1; require(!usb::isoPacketsFill(broken, 1920, 192), "A hole between packets passed");
  broken = packets; std::swap(broken[1], broken[2]); require(!usb::isoPacketsFill(broken, 1920, 192), "Packets in another order passed");
  broken = packetsOf(2); broken[1] = {0xFFFFFF00u, 192, 0, 0}; require(!usb::isoPacketsFill(broken, 384, 192), "An offset near the end of 32 bits passed");
  auto shorter = packetsOf(3); shorter[1].length = 100; shorter[2].offset = 292; require(usb::isoPacketsFill(shorter, 484, 192), "A packet that is not full did not pass");
  // The answer: header, no buffer, each packet with the length that went out.
  const auto reply = usb::encodeRetIsoOut(77, devid, 1, 1234, shorter);
  require(reply.size() == 48 + 3 * 16 && usb::get32(&reply[0]) == usb::retSubmit && seqOf(reply) == 77 && status(reply) == 0 && usb::get32(&reply[24]) == 484 && usb::get32(&reply[28]) == 1234 && usb::get32(&reply[32]) == 3 && usb::get32(&reply[36]) == 0, "The answer's header is not that of three packets that went out");
  require(usb::get32(&reply[48 + 16]) == 192 && usb::get32(&reply[48 + 20]) == 100 && usb::get32(&reply[48 + 24]) == 100 && usb::get32(&reply[48 + 28]) == 0, "The second packet does not say what went out");
}

void pace() {
  usb::SpeakerPace pace; const Clock::time_point t{}; const auto at = [&](double ms) { return t + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(ms)); };
  require(pace.add(at(100), 10) == at(110) && pace.add(at(100), 10) == at(120) && pace.add(at(100.5), 10) == at(130), "Transfers sent ahead are not over one after the other");
  require(pace.add(at(111), 10) == at(140) && pace.add(at(139), 10) == at(150) && pace.gaps() == 0, "A transfer on time moved");
  // Up to the slack too late it is played where it belongs: what was lost is caught up.
  require(pace.add(at(245), 10) == at(160) && pace.add(at(245), 10) == at(170) && pace.gaps() == 0, "A busy moment slowed the sound down for good");
  require(pace.add(at(271), 10) == at(281) && pace.gaps() == 1, "What came later than that did not begin anew");
  require(pace.add(at(400), 10) == at(410) && pace.gaps() == 2, "After a pause the sound did not begin anew");
  pace.stop(); require(pace.add(at(412), 10) == at(422) && pace.gaps() == 2, "After a stop the sound did not begin anew, or the stop was counted as a gap");
  // What never played, and whose doing it was. Answered in time and the next one late: lost on the way through Windows. Answered late: that
  // much of it the Host's. Not answered at all yet: all of it. What is caught up is not lost.
  usb::SpeakerPace lost; const auto missed = [&](int all, int own, unsigned gaps) { return lost.lost() == std::chrono::milliseconds(all) && lost.own() == std::chrono::milliseconds(own) && lost.gaps() == gaps; };
  (void)lost.add(at(0), 10); (void)lost.add(at(150), 10, at(10)); require(missed(140, 0, 1), "A pause after a punctual answer was not Windows'");
  (void)lost.add(at(400), 10, at(230)); require(missed(380, 70, 2), "A late answer's part of a pause was not told");
  (void)lost.add(at(600), 10); require(missed(570, 260, 3), "A pause without an answer was not the Host's");
  (void)lost.add(at(800), 10, Clock::time_point{}); require(missed(760, 260, 4), "An answer from before the sound's end took something away");
  (void)lost.add(at(900), 10, at(890)); lost.stop(); (void)lost.add(at(5000), 10, at(4000)); require(missed(760, 260, 4), "What was caught up, or a stop, counts as lost");
  // An hour of it is an hour: no rounding adds up.
  usb::SpeakerPace hour; Clock::time_point end{}; for (int i = 0; i < 360000; ++i) end = hour.add(at(0), 10); require(end == t + 1h, "An hour of sound is not an hour");
}

void core() {
  usb::SpeakerDeviceCore core; auto now = Clock::time_point{} + 1000s; core.clock = [&] { return now; };
  std::vector<usb::Bytes> writes; int gone = 0; size_t heard = 0; bool takes = true;
  const auto toKernel = [&](const usb::Bytes& bytes) { writes.push_back(bytes); return takes; };
  core.onGone([&] { ++gone; }); core.heard = [&](const usb::Bytes& data) { heard += data.size(); };
  require(!core.importDevice("1-2", toKernel) && !core.submit(1, soundUrb(1, 10), soundOf(10), packetsOf(10)), "Another bus id, or a speaker nobody imported, was served");
  const auto imported = core.importDevice("1-1", toKernel);
  require(imported && imported->id == 1 && imported->exported.vendor == 0x1209 && imported->exported.product == 3 && imported->exported.interfaces == 2 && usb::deviceId(imported->exported) == devid && !core.importDevice("1-1", toKernel), "The speaker was not exported once");
  require(core.submit(1, submitUrb(1, 1, 0, 18, {0x80, 6, 0, 1, 0, 0, 18, 0}), {}) && payload(writes.back()) == usb::uac::deviceDescriptor(), "The device descriptor did not come back");
  require(!core.ready() && core.submit(1, submitUrb(2, 0, 0, 0, {0x00, 9, 1, 0, 0, 0, 0, 0}), {}) && !core.ready(), "It was ready before Windows' sound driver had asked");
  require(core.submit(1, submitUrb(3, 1, 0, 2, {0xA1, 0x82, 1, 2, 0, 2, 2, 0}), {}) && payload(writes.back()) == usb::Bytes{0x00, 0xC4} && core.ready() && !core.playing(), "It was not ready once Windows had asked for the volume");
  require(core.submit(1, submitUrb(4, 0, 0, 2, {0x21, 1, 1, 2, 0, 2, 2, 0}), {0x00, 0xFF}) && status(writes.back()) == 0 && usb::get32(&writes.back()[24]) == 2 && core.level().volume[0] == -256, "The volume was not taken");
  require(core.submit(1, submitUrb(5, 0, 0, 0, {0x01, 0x0B, 1, 0, 1, 0, 0, 0}), {}) && core.playing(), "The setting that plays was not taken");
  // Three transfers of 10 ms: nothing is answered before its time, and each at its own.
  const auto before = writes.size();
  for (uint32_t seq = 10; seq < 13; ++seq) require(core.submit(1, soundUrb(seq, 10), soundOf(10), packetsOf(10)), "A transfer was refused");
  require(writes.size() == before && core.waiting() == 3 && heard == 3 * 1920, "A transfer was answered before it was played");
  require(core.complete() == now + 10ms && writes.size() == before, "The first is not over in 10 ms");
  now += 9999us; (void)core.complete(); require(writes.size() == before, "A transfer was answered early");
  now += 1us; require(core.complete() == now + 10ms && writes.size() == before + 1 && seqOf(writes.back()) == 10 && usb::get32(&writes.back()[32]) == 10 && usb::get32(&writes.back()[24]) == 1920, "The first transfer was not answered when it was over");
  now += 25ms; require(!core.complete() && writes.size() == before + 3 && seqOf(writes[before + 1]) == 11 && seqOf(writes.back()) == 12 && core.waiting() == 0, "A late look did not answer what was over, in order");
  require(core.counted().latest == 15ms && core.counted().longestAhead == 30ms && core.counted().transfers == 3 && core.counted().completed == 3, "What was counted is not what happened");
  // A cancelled transfer is not answered as played; one already answered is 0.
  require(core.submit(1, soundUrb(20, 10), soundOf(10), packetsOf(10)) && core.unlink(1, unlinkUrb(21, 20)) && usb::get32(&writes.back()[0]) == usb::retUnlink && status(writes.back()) == -104 && core.waiting() == 0, "A waiting transfer was not cancelled");
  now += 50ms; { const auto count = writes.size(); require(!core.complete() && writes.size() == count, "A cancelled transfer was answered"); }
  require(core.unlink(1, unlinkUrb(22, 12)) && status(writes.back()) == 0, "A cancel of an answered transfer was not 0");
  // Other endpoints stall; broken input ends the connection.
  require(core.submit(1, submitUrb(30, 1, 1, 64), {}) && status(writes.back()) == -32 && core.submit(1, submitUrb(31, 0, 2, 3), {1, 2, 3}) && status(writes.back()) == -32, "An endpoint that does not exist did not stall");
  const auto refused = [&](usb::Urb urb, usb::Bytes data, std::vector<usb::IsoPacket> packets) { return !core.submit(1, urb, std::move(data), std::move(packets)); };
  { auto urb = soundUrb(40, 10); urb.packets = 0; require(refused(urb, soundOf(10), {}), "Sound without packets was accepted"); }
  require(refused(soundUrb(41, 10), soundOf(10), packetsOf(9)) && refused(soundUrb(42, 10), soundOf(9), packetsOf(10)) && refused(soundUrb(43, 10), soundOf(10), packetsOf(10, 193)), "Packets that do not agree with their transfer were accepted");
  { auto urb = submitUrb(44, 1, 0, 18, {0x80, 6, 0, 1, 0, 0, 18, 0}); urb.packets = 1; require(refused(urb, {}, packetsOf(1)), "An isochronous control request was accepted"); }
  { auto urb = submitUrb(45, 1, 1, 192); urb.packets = 1; require(refused(urb, {}, packetsOf(1)), "An isochronous read was accepted"); }
  require(refused(submitUrb(46, 1, 0, 9, {0x80, 6, 0, 1, 0, 0, 18, 0}), {}, {}) && refused(submitUrb(47, 1, 0, -1), {}, {}), "A control request with another length was accepted");
  require(!core.submit(2, soundUrb(48, 1), soundOf(1), packetsOf(1)), "Another device id was accepted");
  for (uint32_t i = 0; i < usb::SpeakerDeviceCore::maxWaiting; ++i) require(core.submit(1, soundUrb(100 + i, 1), soundOf(1), packetsOf(1)), "A transfer within the limit was refused");
  require(refused(soundUrb(900, 1), soundOf(1), packetsOf(1)) && core.waiting() == usb::SpeakerDeviceCore::maxWaiting, "Transfers wait without end");
  core.kernelClosed(1); core.kernelClosed(1); require(gone == 1 && !core.imported() && !core.ready() && !core.playing() && core.waiting() == 0 && !core.complete(), "The end of the connection was not seen once");
  require(core.importDevice("1-1", toKernel) && !core.ready() && core.level() == usb::uac::Level{} && core.counted().transfers == 0, "It did not begin anew with the next connection");
  require(core.submit(1, soundUrb(7, 1), soundOf(1), packetsOf(1)) && !core.submit(1, soundUrb(7, 1), soundOf(1), packetsOf(1)), "A repeated sequence number was accepted");
  // The connection ended under an answer: nothing more is written to it.
  takes = false; now += 1s; { const auto count = writes.size(); require(!core.complete() && writes.size() == count + 1, "It went on writing to a connection that had ended"); }
  // The sound that was lost, by its own clock: a pause of Windows' (190 ms), one with an answer that was 50 ms late, and one whose answer was
  // still due. It can be asked after the unplugging, and the next plugging in begins at nothing.
  {
    usb::SpeakerDeviceCore late; auto t = Clock::time_point{} + 1000s; late.clock = [&] { return t; }; require(late.importDevice("1-1", [](const usb::Bytes&) { return true; }).has_value(), "The speaker was not exported");
    const auto plays = [&](uint32_t seq) { require(late.submit(1, soundUrb(seq, 10), soundOf(10), packetsOf(10)), "A transfer was refused"); };
    const auto is = [&](unsigned gaps, std::chrono::milliseconds lost, std::chrono::milliseconds own) { const auto c = late.counted(); return c.gaps == gaps && c.lost == lost && c.own == own; };
    plays(1); t += 10ms; (void)late.complete(); t += 190ms; plays(2); require(is(1, 190ms, 0ms), "Windows' pause");
    t += 60ms; (void)late.complete(); t += 140ms; plays(3); require(is(2, 380ms, 50ms), "a late answer");
    t += 200ms; plays(4); require(is(3, 570ms, 240ms), "an answer that was still due");
    late.kernelClosed(1); require(is(3, 570ms, 240ms), "What was lost is forgotten with the unplugging"); require(late.importDevice("1-1", [](const usb::Bytes&) { return true; }) && is(0, 0ms, 0ms), "The next plugging in does not begin at nothing");
  }
}

SOCKET connectLoopback(uint16_t port) {
  SOCKET socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in address{}; address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(INADDR_LOOPBACK); address.sin_port = htons(port);
  if (connect(socket, reinterpret_cast<sockaddr*>(&address), sizeof(address))) { closesocket(socket); return INVALID_SOCKET; }
  DWORD timeout = 3000; setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
  return socket;
}
bool sendAll(SOCKET socket, const usb::Bytes& bytes) { return send(socket, reinterpret_cast<const char*>(bytes.data()), int(bytes.size()), 0) == int(bytes.size()); }
bool readAll(SOCKET socket, usb::Bytes& out, size_t size) {
  out.resize(size); size_t at = 0;
  while (at < size) { const int count = recv(socket, reinterpret_cast<char*>(out.data() + at), int(size - at), 0); if (count <= 0) return false; at += size_t(count); }
  return true;
}
bool importOver(SOCKET socket, const std::string& busId = "1-1") {
  auto out = usb::encodeOpCommon(usb::opReqImport, 0); usb::Bytes field(32, 0), reply; std::memcpy(field.data(), busId.data(), busId.size()); out.insert(out.end(), field.begin(), field.end());
  return sendAll(socket, out) && readAll(socket, reply, 8 + 312) && usb::get32(&reply[4]) == usb::stOk;
}
// What the driver writes for an OUT transfer: the header, the buffer, then the packets.
usb::Bytes onTheWire(const usb::Urb& urb, const usb::Bytes& data = {}, const std::vector<usb::IsoPacket>& packets = {}) {
  usb::Bytes out; usb::put32(out, urb.command); usb::put32(out, urb.seq); usb::put32(out, urb.devid); usb::put32(out, urb.direction); usb::put32(out, urb.endpoint);
  usb::put32(out, urb.flags); usb::put32(out, uint32_t(urb.length)); usb::put32(out, 0); usb::put32(out, uint32_t(urb.packets)); usb::put32(out, 0); out.insert(out.end(), urb.setup, urb.setup + 8);
  out.insert(out.end(), data.begin(), data.end()); for (const auto& one : packets) { usb::put32(out, one.offset); usb::put32(out, one.length); usb::put32(out, 0); usb::put32(out, 0); } return out;
}

void server() {
  usb::UsbIpAccess anybody; anybody.trusted = [](SOCKET) { return true; };
  {
    usb::SpeakerDeviceCore core; std::atomic<int> priority{0}; core.heard = [&](const usb::Bytes&) { priority = GetThreadPriority(GetCurrentThread()); };
    usb::BasicUsbIpServer<usb::SpeakerDeviceCore> server; const uint16_t port = server.start(core, anybody);
    SOCKET kernel = connectLoopback(port); require(port && kernel != INVALID_SOCKET && importOver(kernel), "The speaker was not imported over the loopback");
    // Its own clock: 300 ms of sound, three transfers ahead as Windows keeps them, take 300 ms.
    const auto began = Clock::now(); uint32_t sent = 0, back = 0; usb::Bytes reply; Clock::time_point first{};
    while (sent < 3) { ++sent; require(sendAll(kernel, onTheWire(soundUrb(sent, 10), soundOf(10), packetsOf(10))), "A transfer was not sent"); }
    while (back < 30) {
      require(readAll(kernel, reply, 48 + 160) && seqOf(reply) == ++back && usb::get32(&reply[32]) == 10, "The answers did not come back whole and in order");
      const auto took = Clock::now() - began; if (back == 1) first = Clock::now(); require(took >= back * 10ms - 1ms, "An answer came before its sound was over");
      if (sent < 30) { ++sent; require(sendAll(kernel, onTheWire(soundUrb(sent, 10), soundOf(10), packetsOf(10))), "A transfer was not sent"); }
    }
    const auto whole = Clock::now() - began; std::cout << "  300 ms of sound took " << std::chrono::duration<double, std::milli>(whole).count() << " ms, its first 10 ms " << std::chrono::duration<double, std::milli>(first - began).count() << " ms" << std::endl;
    require(priority == THREAD_PRIORITY_TIME_CRITICAL, "The thread that takes the sound stands behind a busy desktop");
    require(whole < 400ms && first - began < 60ms, "300 ms of sound took far longer");
    // Broken input ends the connection: packets that do not fill the buffer, and more packets than a transfer has.
    require(sendAll(kernel, onTheWire(soundUrb(99, 10), soundOf(10), packetsOf(10, 191))) && !readAll(kernel, reply, 48) && waitFor([&] { return !core.imported(); }), "Broken packets did not end the connection");
    closesocket(kernel); kernel = connectLoopback(port); require(importOver(kernel), "It could not be imported again");
    auto many = submitUrb(1, 0, 1, 0); many.packets = usb::usbipMaxIsoPackets + 1; require(sendAll(kernel, onTheWire(many)) && !readAll(kernel, reply, 48) && waitFor([&] { return !core.imported(); }), "Too many packets did not end the connection");
    closesocket(kernel); server.stop();
  }
  {
    // Any other device of this server still refuses an isochronous transfer by its number of packets.
    usb::PointerDeviceCore pointer; usb::BasicUsbIpServer<usb::PointerDeviceCore> server; const uint16_t port = server.start(pointer, anybody); SOCKET kernel = connectLoopback(port); usb::Bytes reply;
    require(importOver(kernel), "The mouse was not imported"); auto iso = submitUrb(1, 1, 1, 64); iso.packets = 1;
    require(sendAll(kernel, onTheWire(iso, {}, packetsOf(1))) && !readAll(kernel, reply, 48) && waitFor([&] { return !pointer.imported(); }), "Another device took an isochronous transfer"); closesocket(kernel); server.stop();
  }
}

// A substituted controller; the plug-in is played by a fake kernel over the socket.
struct FakeController {
  std::mutex lock; std::atomic<bool> supported{true}, present{true}, verified{true}, slow{false}, answers{true}, blocks{false}, endsAtOnce{false}, restart{false}; std::atomic<int> state{1}, attaches{0}, prepares{0}, sweeps{0}, cancels{0}, refusals{0}; int nextPort = 7; std::vector<int> detached; std::map<int, SOCKET> kernels; bool detaches = true; std::atomic<bool> under{false}, cancelled{false}; const usb::SpeakerDeviceCore* core = nullptr;
  ~FakeController() { for (auto& [port, s] : kernels) closesocket(s); }
  void drop(int port) { std::lock_guard g(lock); if (const auto it = kernels.find(port); it != kernels.end()) { closesocket(it->second); kernels.erase(it); } }
  usb::SpeakerDevice::Options options() {
    usb::SpeakerDevice::Options o;
    o.driver.platformSupported = [this] { return supported.load(); }; o.driver.packagePresent = [this] { return present.load(); };
    o.driver.packageVerified = [this] { ++prepares; return verified.load(); }; o.driver.controllerState = [this] { return state.load(); }; o.driver.adopt = {};
    o.driver.install = [this](bool& again) { again = restart; return restart ? DWORD(0) : DWORD(5); }; o.driver.protect = [] { return true; }; o.driver.protectionProven = [] { return true; }; o.driver.detachAll = [this] { ++sweeps; return 0; };
    o.attach = [this](const std::string& host, uint16_t port, const std::string& busId) -> int {
      ++attaches; if (slow) Sleep(150); if (!answers || host != "127.0.0.1") return 0;
      if (refusals > 0) { --refusals; return 0; }
      // The controller stands in it until it is told to stop; what was said before it had begun it does not hear.
      if (blocks) { Sleep(30); cancelled = false; under = true; for (int i = 0; i < 1000 && !cancelled; ++i) Sleep(5); under = false; if (!detaches) return 0; }
      SOCKET s = connectLoopback(port); if (s == INVALID_SOCKET || !importOver(s, busId)) { if (s != INVALID_SOCKET) closesocket(s); return 0; }
      if (endsAtOnce) { closesocket(s); waitFor([&] { return !core->imported(); }); std::lock_guard g(lock); return nextPort++; }
      std::lock_guard g(lock); const int assigned = nextPort++; kernels[assigned] = s; return assigned;
    };
    o.detach = [this](int port) { bool ok; { std::lock_guard g(lock); detached.push_back(port); ok = detaches; } if (ok) drop(port); return ok; };
    o.cancelAttach = [this] { ++cancels; if (under) cancelled = true; };
    o.server.trusted = [](SOCKET) { return true; };
    return o;
  }
};

void owner() {
  usb::keptPorts().clearForTesting(); FakeController fake; usb::SpeakerDevice speaker(fake.options());
  require(speaker.possible() && !speaker.plugged() && fake.attaches == 0 && fake.prepares == 0, "Asking whether it is possible did something");
  require(speaker.plug() && waitFor([&] { return speaker.plugged(); }) && speaker.failure() == 0 && !speaker.ready(), "It was not plugged in, or was ready before Windows had asked anything");
  const int port = [&] { std::lock_guard g(fake.lock); return fake.nextPort - 1; }();
  require(usb::keptPorts().contains(port) && fake.sweeps == 0, "Its port is not kept, or its preparation swept another device's");
  for (int i = 0; i < 20; ++i) require(speaker.plug(), "A speaker that is there refused"); Sleep(30); require(fake.attaches == 1, "A speaker that is there was plugged in again");
  speaker.unplug(); require(!speaker.plugged() && usb::keptPorts().empty() && !speaker.core().imported(), "Something of it was left when unplug() returned");
  { std::lock_guard g(fake.lock); require(fake.detached == std::vector<int>{port}, "It was not unplugged once"); }
  speaker.unplug(); { std::lock_guard g(fake.lock); require(fake.detached.size() == 1, "A speaker that is away was unplugged again"); }
  // Windows lets go of it: the next ask plugs it in again.
  require(speaker.plug() && waitFor([&] { return speaker.plugged(); }), "It was not plugged in again"); fake.drop(port + 1);
  require(waitFor([&] { return !speaker.plugged() && usb::keptPorts().empty(); }) && speaker.plug() && waitFor([&] { return speaker.plugged(); }) && fake.attaches == 3, "A speaker Windows let go of was not replaced");
  // The controller does not unplug it: its connection is ended here.
  { std::lock_guard g(fake.lock); fake.detaches = false; } const auto asked = Clock::now(); speaker.unplug(); require(!speaker.plugged() && !speaker.core().imported(), "It stayed where the controller did not unplug it");
  require(Clock::now() - asked < 3s, "unplug() waited for a controller that does not answer");
  { std::lock_guard g(fake.lock); fake.detaches = true; }
  // Unplugged while it is on its way: it is gone when that returns, and does not come later.
  fake.slow = true; const int attaches = fake.attaches; require(speaker.plug() && waitFor([&] { return fake.attaches == attaches + 1; }), "It was not on its way"); speaker.unplug();
  require(!speaker.plugged() && speaker.idle() && !speaker.core().imported() && usb::keptPorts().empty(), "A speaker unplugged on its way was there afterwards"); Sleep(200); require(!speaker.plugged() && usb::keptPorts().empty(), "A speaker unplugged on its way came later");
  fake.slow = false;
  // Again and again: nothing adds up.
  DWORD before = 0, after = 0; for (int i = 0; i < 40; ++i) { require(speaker.plug() && waitFor([&] { return speaker.plugged(); }), "A round did not plug it in"); speaker.unplug(); if (i == 9) GetProcessHandleCount(GetCurrentProcess(), &before); } GetProcessHandleCount(GetCurrentProcess(), &after);
  require(after <= before + 2, "Handles grew from " + std::to_string(before) + " to " + std::to_string(after));
  { usb::SpeakerDevice other(fake.options()); require(other.plug() && waitFor([&] { return other.plugged(); }), "A second owner could not plug in"); } require(usb::keptPorts().empty(), "The end of its owner left it plugged in");
}

void failures() {
  usb::keptPorts().clearForTesting();
  { FakeController fake; fake.supported = false; usb::SpeakerDevice speaker(fake.options()); require(!speaker.possible() && !speaker.plug() && fake.prepares == 0, "It was asked for on a Windows that cannot have it"); }
  { FakeController fake; fake.present = false; usb::SpeakerDevice speaker(fake.options()); require(!speaker.possible() && !speaker.plug(), "It was asked for without its driver"); }
  { FakeController fake; fake.answers = false; usb::SpeakerDevice speaker(fake.options()); require(speaker.plug() && waitFor([&] { return speaker.idle(); }) && speaker.failure() == usb::speakerAttachFailed && !speaker.plugged() && speaker.possible(), "A plug-in that failed did not say so"); require(fake.attaches == 2, "A plug-in that failed was not tried twice");
    fake.answers = true; fake.slow = true; require(speaker.plug() && speaker.failure() == 0 && !speaker.idle(), "The next try still showed the failure of the one before"); require(waitFor([&] { return fake.attaches == 3; }) && speaker.failure() == 0 && !speaker.plugged(), "A try on its way showed a failure");
    require(waitFor([&] { return speaker.plugged(); }) && speaker.failure() == 0, "A plug-in that failed once could not be tried again"); }
  { FakeController fake; fake.state = 3; usb::SpeakerDevice speaker(fake.options()); require(speaker.plug() && waitFor([&] { return speaker.idle(); }) && speaker.failure() == uint32_t(usb::Prepare::otherInstallation) && !speaker.possible() && !speaker.plug(), "Another product's controller was asked again");
    speaker.reconsider(); fake.state = 1; require(speaker.possible() && speaker.plug() && waitFor([&] { return speaker.plugged(); }), "A controller that was replaced was not asked again"); }
  { FakeController fake; fake.verified = false; usb::SpeakerDevice speaker(fake.options()); require(speaker.plug() && waitFor([&] { return speaker.idle(); }) && speaker.failure() == uint32_t(usb::Prepare::signatureInvalid) && !speaker.possible(), "Driver files that are not the pinned ones were asked again"); }
  // One failed read says "another's controller" too: after some time it is asked again. Only a restart of Windows ends the wait for one.
  { FakeController fake; fake.state = 3; auto options = fake.options(); options.refusedFor = 300ms; usb::SpeakerDevice speaker(options); require(speaker.plug() && waitFor([&] { return speaker.idle(); }) && !speaker.possible(), "A refusal was not kept");
    fake.state = 1; require(waitFor([&] { return speaker.possible(); }) && speaker.plug() && waitFor([&] { return speaker.plugged(); }), "A refusal never ended"); }
  { FakeController fake; fake.state = 2; fake.restart = true; auto options = fake.options(); options.refusedFor = 50ms; usb::SpeakerDevice speaker(options); require(speaker.plug() && waitFor([&] { return speaker.idle(); }) && speaker.failure() == uint32_t(usb::Prepare::restartRequired), "A driver that waits for a restart did not say so");
    Sleep(150); require(!speaker.possible() && !speaker.plug() && fake.prepares == 1, "A driver that waits for a restart of Windows was asked again");
    speaker.reconsider(); require(!speaker.possible() && !speaker.plug() && fake.prepares == 1, "A change in Host settings ended the wait for a restart of Windows"); }
  // Somebody else's cancel ends the first try (a USB session that ends stops every plug-in of the machine).
  { FakeController fake; fake.refusals = 1; usb::SpeakerDevice speaker(fake.options()); require(speaker.plug() && waitFor([&] { return speaker.plugged(); }) && fake.attaches == 2 && speaker.failure() == 0, "A plug-in that somebody cancelled was not tried once more"); }
  // The connection ends before the port is known: the number is not ours any more, and is never unplugged.
  { FakeController fake; fake.endsAtOnce = true; usb::SpeakerDevice speaker(fake.options()); fake.core = &speaker.core(); require(speaker.plug() && waitFor([&] { return speaker.idle(); }) && speaker.failure() == usb::speakerAttachFailed && !speaker.plugged() && usb::keptPorts().empty(), "A speaker whose connection had ended counted as plugged in");
    speaker.unplug(); std::lock_guard g(fake.lock); require(fake.detached.empty(), "A port that was another device's by then was unplugged"); }
}

// unplug() never waits for the controller: not for a plug-in on its way, not for another device's, not for sound on its way.
void leaving() {
  usb::keptPorts().clearForTesting(); const auto took = [](usb::SpeakerDevice& speaker) { const auto from = Clock::now(); speaker.unplug(); return Clock::now() - from; };
  { FakeController fake; fake.blocks = true; fake.detaches = false; usb::SpeakerDevice speaker(fake.options()); require(speaker.plug() && waitFor([&] { return fake.under.load(); }), "The plug-in did not begin");
    require(took(speaker) < 1s && fake.cancels >= 1 && fake.attaches == 1 && speaker.idle() && speaker.failure() == 0 && usb::keptPorts().empty(), "unplug() waited for a plug-in on its way, or that counted as a failure"); }
  // At its very beginning the controller does not hear the first word.
  { FakeController fake; fake.blocks = true; fake.detaches = false; usb::SpeakerDevice speaker(fake.options()); require(speaker.plug() && waitFor([&] { return fake.attaches == 1; }), "The plug-in did not begin");
    require(took(speaker) < 1s && fake.cancels >= 2, "A plug-in that did not hear the first word was waited for"); }
  // It comes all the same: it is unplugged at once.
  { FakeController fake; fake.blocks = true; usb::SpeakerDevice speaker(fake.options()); require(speaker.plug() && waitFor([&] { return fake.under.load(); }), "The plug-in did not begin");
    require(took(speaker) < 2s && !speaker.plugged() && usb::keptPorts().empty(), "A speaker that came during unplug() stayed"); std::lock_guard g(fake.lock); require(fake.detached == std::vector<int>{7}, "A port that came during unplug() was not unplugged"); }
  { FakeController fake; usb::SpeakerDevice speaker(fake.options()); std::atomic<bool> held{false}, enough{false}; std::thread other([&] { std::lock_guard serial(usb::controllerLock()); held = true; while (!enough) Sleep(5); });
    const bool begun = waitFor([&] { return held.load(); }) && speaker.plug(); Sleep(60); const auto waited = took(speaker); enough = true; other.join();
    require(begun && waited < 1s && fake.attaches == 0 && fake.cancels == 0 && speaker.idle(), "unplug() waited for another device's plug-in, or stopped it"); }
  // Sound on its way, on the real clock: nothing waits for its end, whether the controller unplugs the port or not.
  for (const bool detaches : {true, false}) {
    FakeController fake; fake.detaches = detaches; usb::SpeakerDevice speaker(fake.options()); require(speaker.plug() && waitFor([&] { return speaker.plugged(); }), "It was not plugged in"); SOCKET kernel; { std::lock_guard g(fake.lock); kernel = fake.kernels.begin()->second; }
    for (uint32_t seq = 1; seq <= 20; ++seq) require(sendAll(kernel, onTheWire(soundUrb(seq, 100), soundOf(100), packetsOf(100))), "A transfer was not sent");
    require(waitFor([&] { return speaker.core().counted().transfers == 20; }) && speaker.core().waiting() >= 15, "The sound did not wait"); const auto waited = took(speaker);
    require(waited < 1s && !speaker.plugged() && !speaker.core().imported() && speaker.core().waiting() == 0 && usb::keptPorts().empty(), "unplug() waited for the sound, or left some of it");
  }
}

// The speaker's own clock: what goes wrong on its thread ends the connection, and a new connection gets a new clock.
void clockThread() {
  { usb::SpeakerDeviceCore core; std::atomic<bool> closed{false}; require(core.importDevice("1-1", [](const usb::Bytes&) -> bool { throw std::bad_alloc(); }, [&] { closed = true; }).has_value(), "It was not imported");
    require(core.submit(1, soundUrb(1, 10), soundOf(10), packetsOf(10)) && waitFor([&] { return closed.load(); }), "An answer that could not be made did not end the connection"); core.kernelClosed(1); require(!core.imported(), "It was still imported"); }
  // While the clock of the connection that ended still stands in its last answer, nobody else gets the speaker.
  { usb::SpeakerDeviceCore core; std::atomic<bool> within{false}, enough{false}; const auto slow = [&](const usb::Bytes&) { within = true; while (!enough) Sleep(5); return true; };
    require(core.importDevice("1-1", slow).has_value() && core.submit(1, soundUrb(1, 1), soundOf(1), packetsOf(1)) && waitFor([&] { return within.load(); }), "The answer was not on its way");
    std::thread ending([&] { core.kernelClosed(1); }); Sleep(60); const bool early = core.importDevice("1-1", [](const usb::Bytes&) { return true; }).has_value(); enough = true; ending.join();
    require(!early && !core.imported() && core.importDevice("1-1", [](const usb::Bytes&) { return true; }).has_value(), "A second connection was let in before the first one's clock had ended"); core.kernelClosed(1); }
  usb::UsbIpAccess anybody; anybody.trusted = [](SOCKET) { return true; }; usb::SpeakerDeviceCore core; usb::BasicUsbIpServer<usb::SpeakerDeviceCore> server; const uint16_t port = server.start(core, anybody); usb::Bytes reply;
  for (uint32_t round = 0; round < 40; ++round) {
    SOCKET kernel = INVALID_SOCKET; require(waitFor([&] { kernel = connectLoopback(port); if (kernel != INVALID_SOCKET && importOver(kernel)) return true; if (kernel != INVALID_SOCKET) closesocket(kernel); return false; }), "A new connection was refused for good");
    require(sendAll(kernel, onTheWire(soundUrb(1, 2), soundOf(2), packetsOf(2))) && readAll(kernel, reply, 48 + 32) && seqOf(reply) == 1, "The new connection's clock does not run"); require(sendAll(kernel, onTheWire(soundUrb(2, 50), soundOf(50), packetsOf(50))), "A transfer was not sent"); closesocket(kernel);
  }
  server.stop();
}
}  // namespace

int main() {
  try {
    WSADATA wsa{}; if (WSAStartup(MAKEWORD(2, 2), &wsa)) throw std::runtime_error("Winsock");
    const std::pair<const char*, void (*)()> steps[] = {{"descriptors", descriptors}, {"controls", controls}, {"wire", wire}, {"pace", pace}, {"core", core}, {"server", server}, {"owner", owner}, {"failures", failures}, {"leaving", leaving}, {"clock", clockThread}};
    for (const auto& [name, step] : steps) { std::cout << name << std::endl; step(); }
    WSACleanup();
    std::cout << "Multitap Host speaker regression passed (" << checks << " checks)\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "Multitap Host speaker regression failed: " << error.what() << '\n';
    return 1;
  }
}
