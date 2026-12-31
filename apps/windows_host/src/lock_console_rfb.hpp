#pragma once
// lock-console-v1: the lock screen of a machine that has no console of its own (a PC, where a VM has Proxmox's),
// said as RFB 3.8 to the broker's Console page. This file is the protocol only: bytes in, events and bytes out. It
// owns no socket, no clock and no Windows object, so the tests drive it as the broker does
// (server/src/console-rfb.mjs, which checks every byte once more).
//
// Spoken: no authentication (the broker let the account in, and the bytes travel on the Host's own TLS connection),
// 32-bit true colour in the two orders the broker asks for, raw rectangles, the size of the screen (-223), the
// pointer's shape (-239), QEMU's physical keys (-258) and lock lights (-261). Anything else ends the connection.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string_view>
#include <utility>
#include <vector>

namespace host::lockconsole {

// One picture, 32 bits a pixel, blue first, rows from the top without gaps.
struct Picture {
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> bgrx;
  bool valid() const { return width && height && width <= 4096 && height <= 4096 && bgrx.size() == size_t(width) * height * 4; }
};
// The pointer's shape. mask: rows of (width + 7) / 8 bytes, the leftmost pixel in the highest bit.
struct Shape {
  uint32_t width = 0, height = 0, hotX = 0, hotY = 0;
  std::vector<uint8_t> bgrx, mask;
  bool valid() const {
    return width && height && width <= 256 && height <= 256 && hotX < width && hotY < height &&
           bgrx.size() == size_t(width) * height * 4 && mask.size() == size_t((width + 7) / 8) * height;
  }
};
struct Pointer { uint32_t x = 0, y = 0; uint8_t buttons = 0; };
// scan: a key by its place (XT set 1, 0x80 set for the extended ones), or 0 when only the character is known.
struct Key { bool down = false; uint32_t keysym = 0, scan = 0; };

class RfbServer {
 public:
  struct Events {
    std::function<void(const Pointer&)> pointer;
    std::function<void(const Key&)> key;
  };
  explicit RfbServer(Events events) : events_(std::move(events)) {}

  // The size of the first picture; the greeting leaves with the next take().
  void begin(uint32_t width, uint32_t height) {
    if (state_ != State::idle) return;
    width_ = width; height_ = height; state_ = State::version;
    static constexpr std::string_view banner = "RFB 003.008\n";
    out_.insert(out_.end(), banner.begin(), banner.end());
  }
  // What the other side said. false: not RFB as it is spoken here; the connection ends.
  bool receive(const uint8_t* data, size_t size) {
    if (failed_ || state_ == State::idle || in_.size() + size > maximumInput) return fail();
    in_.insert(in_.end(), data, data + size);
    size_t at = 0;
    while (!failed_) {
      const size_t used = one(in_.data() + at, in_.size() - at);
      if (!used) break;
      at += used;
    }
    if (failed_) return false;  // in_ is empty by then: nothing of it is left to take away
    in_.erase(in_.begin(), in_.begin() + ptrdiff_t(at));
    return true;
  }
  // Answers of the greeting that wait to be sent.
  std::vector<uint8_t> take() { return std::exchange(out_, {}); }
  // The other side is through the greeting and waits for a picture.
  bool wants() const { return state_ == State::messages && wanted_ && !failed_; }

  // The next update, or nothing when nothing changed since the last one (the request then stays open).
  // shape: the pointer's shape now, or null when it is not known. lights: bit 0 Scroll, 1 Num, 2 Caps Lock.
  // refused: the screen has another size, and the other side cannot be told.
  std::vector<uint8_t> update(const Picture& picture, const Shape* shape, uint8_t lights, bool& refused) {
    refused = false;
    if (!wants() || !picture.valid()) return {};
    std::vector<uint8_t> body;
    uint32_t rects = 0;
    const auto head = [&](uint32_t x, uint32_t y, uint32_t w, uint32_t h, int32_t encoding) {
      put16(body, x); put16(body, y); put16(body, w); put16(body, h); put32(body, uint32_t(encoding)); ++rects;
    };
    const bool resized = picture.width != width_ || picture.height != height_;
    if (resized) {
      if (!sizes_) { refused = true; return {}; }
      width_ = picture.width; height_ = picture.height;
      head(0, 0, width_, height_, -223);
    }
    const bool whole = resized || whole_ || last_.width != picture.width || last_.height != picture.height;
    if (keysAsked_) { keysAsked_ = false; keys_ = true; head(0, 0, width_, height_, -258); }
    if (lightsWanted_ && (!lightsTold_ || lights_ != lights)) {
      lightsTold_ = true; lights_ = lights;
      head(0, 0, 1, 1, -261); body.push_back(uint8_t(lights & 7));
    }
    if (shapes_ && shape && shape->valid() && (!shapeTold_ || shape->bgrx != shape_.bgrx || shape->mask != shape_.mask || shape->width != shape_.width || shape->hotX != shape_.hotX || shape->hotY != shape_.hotY)) {
      shapeTold_ = true; shape_ = *shape;
      head(shape->hotX, shape->hotY, shape->width, shape->height, -239);
      pixels(body, shape->bgrx.data(), shape->width, shape->height, size_t(shape->width) * 4);
      body.insert(body.end(), shape->mask.begin(), shape->mask.end());
    }
    // Changed tiles, neighbours of one row in one rectangle.
    const size_t pitch = size_t(width_) * 4;
    for (uint32_t top = 0; top < height_; top += tile) {
      const uint32_t rows = (std::min)(tile, height_ - top);
      uint32_t from = 0; bool open = false;
      const auto close = [&](uint32_t to) {
        if (!open) return;
        open = false;
        head(from, top, to - from, rows, 0);
        pixels(body, picture.bgrx.data() + size_t(top) * pitch + size_t(from) * 4, to - from, rows, pitch);
      };
      for (uint32_t left = 0; left < width_; left += tile) {
        const uint32_t columns = (std::min)(tile, width_ - left);
        bool changed = whole;
        for (uint32_t y = 0; y < rows && !changed; ++y) {
          const size_t offset = size_t(top + y) * pitch + size_t(left) * 4;
          changed = std::memcmp(picture.bgrx.data() + offset, last_.bgrx.data() + offset, size_t(columns) * 4) != 0;
        }
        if (changed && !open) { open = true; from = left; }
        else if (!changed) close(left);
      }
      close(width_);
    }
    if (!rects) return {};
    wanted_ = false; whole_ = false; last_ = picture;
    std::vector<uint8_t> message;
    message.reserve(4 + body.size());
    message.push_back(0); message.push_back(0); put16(message, rects);
    message.insert(message.end(), body.begin(), body.end());
    return message;
  }

 private:
  static constexpr size_t maximumInput = 1024 * 1024;
  static constexpr uint32_t tile = 64;
  enum class State { idle, version, security, init, messages };
  static void put16(std::vector<uint8_t>& out, uint32_t value) { out.push_back(uint8_t(value >> 8)); out.push_back(uint8_t(value)); }
  static void put32(std::vector<uint8_t>& out, uint32_t value) { put16(out, value >> 16); put16(out, value & 0xffff); }
  static uint32_t get16(const uint8_t* at) { return uint32_t(at[0]) << 8 | at[1]; }
  static uint32_t get32(const uint8_t* at) { return get16(at) << 16 | get16(at + 2); }
  bool fail() { failed_ = true; in_.clear(); return false; }
  void pixels(std::vector<uint8_t>& out, const uint8_t* from, uint32_t width, uint32_t height, size_t pitch) const {
    const size_t start = out.size(), row = size_t(width) * 4;
    out.resize(start + row * height);
    uint8_t* to = out.data() + start;
    for (uint32_t y = 0; y < height; ++y, from += pitch, to += row) {
      if (!redFirst_) { std::memcpy(to, from, row); continue; }
      for (size_t x = 0; x < row; x += 4) { to[x] = from[x + 2]; to[x + 1] = from[x + 1]; to[x + 2] = from[x]; to[x + 3] = 0; }
    }
  }
  // One message of the other side; how many bytes it took, 0 while it is not whole.
  size_t one(const uint8_t* at, size_t size) {
    if (skip_) { const size_t gone = (std::min)(size, skip_); skip_ -= gone; return gone; }
    switch (state_) {
      case State::version:
        if (size < 12) return 0;
        if (std::memcmp(at, "RFB 003.008\n", 12) != 0) return fail(), 0;
        out_.push_back(1); out_.push_back(1);  // one kind of security: none
        state_ = State::security;
        return 12;
      case State::security:
        if (size < 1) return 0;
        if (at[0] != 1) return fail(), 0;
        put32(out_, 0);
        state_ = State::init;
        return 1;
      case State::init: {
        if (size < 1) return 0;
        static constexpr std::string_view name = "Multitap";
        put16(out_, width_); put16(out_, height_);
        static constexpr uint8_t format[16] = {32, 24, 0, 1, 0, 255, 0, 255, 0, 255, 16, 8, 0, 0, 0, 0};
        out_.insert(out_.end(), format, format + sizeof format);
        put32(out_, uint32_t(name.size()));
        out_.insert(out_.end(), name.begin(), name.end());
        state_ = State::messages;
        return 1;
      }
      case State::messages: return message(at, size);
      default: return fail(), 0;
    }
  }
  size_t message(const uint8_t* at, size_t size) {
    if (!size) return 0;
    switch (at[0]) {
      case 0: {  // the order of the colours
        if (size < 20) return 0;
        static constexpr uint8_t common[10] = {32, 24, 0, 1, 0, 255, 0, 255, 0, 255};
        const uint8_t* format = at + 4;
        if (std::memcmp(format, common, sizeof common) != 0) return fail(), 0;
        if (format[10] == 16 && format[11] == 8 && format[12] == 0) redFirst_ = false;
        else if (format[10] == 0 && format[11] == 8 && format[12] == 16) redFirst_ = true;
        else return fail(), 0;
        whole_ = true;
        return 20;
      }
      case 2: {  // what it can read
        if (size < 4) return 0;
        const size_t count = get16(at + 2), all = 4 + count * 4;
        if (count > 64) return fail(), 0;
        if (size < all) return 0;
        sizes_ = shapes_ = lightsWanted_ = false;
        bool keys = false;
        for (size_t i = 0; i < count; ++i) switch (int32_t(get32(at + 4 + i * 4))) {
          case -223: sizes_ = true; break;
          case -239: shapes_ = true; break;
          case -258: keys = true; break;
          case -261: lightsWanted_ = true; break;
          default: break;
        }
        keysAsked_ = keys; keys_ = false; shapeTold_ = lightsTold_ = false;
        return all;
      }
      case 3:  // a picture, please; always the whole screen's
        if (size < 10) return 0;
        if (!at[1]) whole_ = true;
        wanted_ = true;
        return 10;
      case 4:  // a key by its character
        if (size < 8) return 0;
        if (at[1] > 1) return fail(), 0;
        if (events_.key) events_.key({at[1] == 1, get32(at + 4), 0});
        return 8;
      case 5: {
        if (size < 6) return 0;
        const Pointer pointer{(std::min)(get16(at + 2), width_ - 1), (std::min)(get16(at + 4), height_ - 1), at[1]};
        if (events_.pointer) events_.pointer(pointer);
        return 6;
      }
      case 6: {  // text copied on the other side: the lock screen takes none
        if (size < 8) return 0;
        const uint32_t length = get32(at + 4);
        if (length > 65536) return fail(), 0;
        skip_ = length;
        return 8;
      }
      case 255: {  // a key by its place
        if (size < 12) return 0;
        const uint32_t down = get16(at + 2), scan = get32(at + 8);
        if (!keys_ || at[1] != 0 || down > 1 || !scan || scan > 0xfe || (scan & 0x7f) == 0 || scan == 0x7f) return fail(), 0;
        if (events_.key) events_.key({down == 1, get32(at + 4), scan});
        return 12;
      }
      default: return fail(), 0;
    }
  }

  Events events_;
  State state_ = State::idle;
  std::vector<uint8_t> in_, out_;
  size_t skip_ = 0;
  uint32_t width_ = 0, height_ = 0;
  Picture last_;
  Shape shape_;
  uint8_t lights_ = 0;
  bool failed_ = false, wanted_ = false, whole_ = true, redFirst_ = false;
  bool sizes_ = false, shapes_ = false, shapeTold_ = false, lightsWanted_ = false, lightsTold_ = false, keysAsked_ = false, keys_ = false;
};

}  // namespace host::lockconsole
