#pragma once
// lock-console-v1: the process entry of the helper (lock_console.hpp), the SYSTEM child the service starts on
// winsta0\Winlogon while Windows is locked. Two inherited pipe ends arrive on its command line: what the page says,
// and what goes back. It opens nothing by name, has no socket, writes no file, and changes no setting of Windows:
// the picture is read with GDI, input goes in with SendInput, and Windows is only kept from turning the screen off.
// It exits when the service closes the pipe or Windows is no longer locked.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "lock_console.hpp"
#include "secure_desktop_capture.hpp"  // attachInputDesktop
#include "signin_worker_native.hpp"    // observeConsole, observeWorker

namespace host::lockconsole::entry {

struct Handle {
  HANDLE value = nullptr;
  explicit Handle(HANDLE from) : value(from) {}
  ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
  Handle(const Handle&) = delete;
  Handle& operator=(const Handle&) = delete;
};

// Everything that comes, read by a thread of its own. What waits is bounded: a helper that is held takes no more
// until it has caught up, and the service's write waits meanwhile.
class ByteReader {
 public:
  explicit ByteReader(HANDLE pipe) : pipe_(pipe) { thread_ = std::thread([this] { run(); }); }
  ~ByteReader() {
    SetEvent(stop_.value);
    if (thread_.joinable()) thread_.join();
  }
  std::vector<uint8_t> take() {
    std::lock_guard lock(mutex_);
    ResetEvent(arrived_.value);
    if (closed_) SetEvent(arrived_.value);
    SetEvent(room_.value);
    return std::exchange(bytes_, {});
  }
  bool closed() const { return closed_; }
  // Up to ms, ended early by something new.
  void wait(uint32_t ms) const { WaitForSingleObject(arrived_.value, ms); }

 private:
  static constexpr size_t most = 256 * 1024;
  void run() {
    std::vector<uint8_t> buffer(16384);
    for (;;) {
      OVERLAPPED operation{};
      operation.hEvent = done_.value;
      ResetEvent(done_.value);
      DWORD count = 0;
      BOOL ok = ReadFile(pipe_, buffer.data(), DWORD(buffer.size()), nullptr, &operation);
      if (!ok && GetLastError() != ERROR_IO_PENDING) break;
      const HANDLE waits[] = {done_.value, stop_.value};
      if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0) {
        CancelIoEx(pipe_, &operation);
        GetOverlappedResult(pipe_, &operation, &count, TRUE);
        break;
      }
      if (!GetOverlappedResult(pipe_, &operation, &count, FALSE) || !count) break;
      bool full = false;
      {
        std::lock_guard lock(mutex_);
        bytes_.insert(bytes_.end(), buffer.begin(), buffer.begin() + count);
        full = bytes_.size() >= most;
        if (full) ResetEvent(room_.value);
        SetEvent(arrived_.value);
      }
      const HANDLE room[] = {room_.value, stop_.value};
      if (full && WaitForMultipleObjects(2, room, FALSE, INFINITE) != WAIT_OBJECT_0) break;
    }
    closed_ = true;
    SetEvent(arrived_.value);
  }
  HANDLE pipe_;
  Handle stop_{CreateEventW(nullptr, TRUE, FALSE, nullptr)}, done_{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
  Handle arrived_{CreateEventW(nullptr, TRUE, FALSE, nullptr)}, room_{CreateEventW(nullptr, TRUE, TRUE, nullptr)};
  std::mutex mutex_;
  std::vector<uint8_t> bytes_;
  std::atomic<bool> closed_{false};
  std::thread thread_;
};

// One picture at a time: the next is taken only once the last has left, so a slow connection gets fewer pictures and
// never old ones, and keys do not wait behind a picture.
class ByteWriter {
 public:
  explicit ByteWriter(HANDLE pipe) : pipe_(pipe) {}
  ~ByteWriter() {
    if (!pending_) return;
    CancelIoEx(pipe_, &operation_);
    DWORD count = 0;
    GetOverlappedResult(pipe_, &operation_, &count, TRUE);
  }
  bool sent() {
    if (!pending_) return true;
    if (WaitForSingleObject(done_.value, 0) != WAIT_OBJECT_0) return false;
    DWORD count = 0;
    if (!GetOverlappedResult(pipe_, &operation_, &count, FALSE) || count != bytes_.size()) broken_ = true;
    pending_ = false;
    return true;
  }
  bool send(std::vector<uint8_t> bytes) {
    if (pending_ || broken_) return false;
    bytes_ = std::move(bytes);
    operation_ = {};
    operation_.hEvent = done_.value;
    ResetEvent(done_.value);
    if (!WriteFile(pipe_, bytes_.data(), DWORD(bytes_.size()), nullptr, &operation_) && GetLastError() != ERROR_IO_PENDING) { broken_ = true; return false; }
    pending_ = true;
    return true;
  }
  bool broken() const { return broken_; }

 private:
  HANDLE pipe_;
  Handle done_{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
  OVERLAPPED operation_{};
  std::vector<uint8_t> bytes_;
  bool pending_ = false, broken_ = false;
};

// A bitmap in memory, 32 bits a pixel, rows from the top.
class Canvas {
 public:
  Canvas() = default;
  ~Canvas() { clear(); }
  Canvas(const Canvas&) = delete;
  Canvas& operator=(const Canvas&) = delete;
  bool size(int width, int height) {
    if (dc_ && width == width_ && height == height_) return true;
    clear();
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    dc_ = CreateCompatibleDC(nullptr);
    if (!dc_) return false;
    bitmap_ = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&bits_), nullptr, 0);
    if (!bitmap_) { clear(); return false; }
    old_ = SelectObject(dc_, bitmap_);
    width_ = width; height_ = height;
    return true;
  }
  void fill(uint8_t value) { GdiFlush(); std::fill_n(bits_, size_t(width_) * height_ * 4, value); }
  HDC dc() const { return dc_; }
  const uint8_t* bits() const { GdiFlush(); return bits_; }
  int width() const { return width_; }
  int height() const { return height_; }

 private:
  void clear() {
    if (old_) SelectObject(dc_, old_);
    if (bitmap_) DeleteObject(bitmap_);
    if (dc_) DeleteDC(dc_);
    dc_ = nullptr; bitmap_ = nullptr; old_ = nullptr; bits_ = nullptr; width_ = height_ = 0;
  }
  HDC dc_ = nullptr;
  HBITMAP bitmap_ = nullptr;
  HGDIOBJ old_ = nullptr;
  uint8_t* bits_ = nullptr;
  int width_ = 0, height_ = 0;
};

// The largest picture sent: Windows draws the lock screen for reading from a distance, and a whole picture is
// width x height x 4 bytes on the way.
inline constexpr int widest = 1280, tallest = 800;
inline SIZE pictureSize(int width, int height) {
  if (width <= widest && height <= tallest) return {width, height};
  const double scale = (std::min)(double(widest) / width, double(tallest) / height);
  return {(std::max)(1, int(std::lround(width * scale))), (std::max)(1, int(std::lround(height * scale)))};
}

// The primary display: Windows asks for the password there. No display at all is a monitor without a device.
inline bool primaryDisplay(RECT& area) {
  const HMONITOR monitor = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
  MONITORINFOEXW info{};
  info.cbSize = sizeof info;
  if (!monitor || !GetMonitorInfoW(monitor, &info) || _wcsicmp(info.szDevice, L"WinDisc") == 0) return false;
  area = info.rcMonitor;
  return area.right > area.left && area.bottom > area.top;
}

class LockScreen {
 public:
  bool picture(Picture& out) {
    RECT area{};
    if (!primaryDisplay(area)) return false;
    const int width = area.right - area.left, height = area.bottom - area.top;
    const SIZE to = pictureSize(width, height);
    const bool same = to.cx == width && to.cy == height;
    if (!whole_.size(width, height) || (!same && !scaled_.size(to.cx, to.cy))) return false;
    const HDC screen = GetDC(nullptr);
    if (!screen) return false;
    const BOOL read = BitBlt(whole_.dc(), 0, 0, width, height, screen, area.left, area.top, SRCCOPY);
    ReleaseDC(nullptr, screen);
    if (!read) return false;
    if (!same) {
      SetStretchBltMode(scaled_.dc(), HALFTONE);
      SetBrushOrgEx(scaled_.dc(), 0, 0, nullptr);
      if (!StretchBlt(scaled_.dc(), 0, 0, to.cx, to.cy, whole_.dc(), 0, 0, width, height, SRCCOPY)) return false;
    }
    const uint8_t* bits = same ? whole_.bits() : scaled_.bits();
    out.width = uint32_t(to.cx); out.height = uint32_t(to.cy);
    out.bgrx.assign(bits, bits + size_t(to.cx) * to.cy * 4);
    return true;
  }
  // The pointer's shape. A machine without a mouse shows none; the page still needs one, so it is the arrow there.
  const Shape* shape() {
    CURSORINFO info{};
    info.cbSize = sizeof info;
    HCURSOR cursor = GetCursorInfo(&info) && (info.flags & CURSOR_SHOWING) ? info.hCursor : nullptr;
    if (!cursor) cursor = LoadCursorW(nullptr, IDC_ARROW);
    if (cursor != cursor_) { cursor_ = cursor; if (!cursor || !draw(cursor)) shape_ = {}; }
    return shape_.valid() ? &shape_ : nullptr;
  }

 private:
  // Drawn once on black and once on white: what is the same on both is the pointer's own.
  bool draw(HCURSOR cursor) {
    ICONINFO info{};
    if (!GetIconInfo(cursor, &info)) return false;
    BITMAP mask{};
    const bool known = GetObjectW(info.hbmMask, sizeof mask, &mask) != 0;
    const bool colour = info.hbmColor != nullptr;
    if (info.hbmMask) DeleteObject(info.hbmMask);
    if (info.hbmColor) DeleteObject(info.hbmColor);
    const int width = mask.bmWidth, height = colour ? mask.bmHeight : mask.bmHeight / 2;
    if (!known || width < 1 || height < 1 || width > 256 || height > 256) return false;
    if (!black_.size(width, height) || !white_.size(width, height)) return false;
    black_.fill(0); white_.fill(255);
    if (!DrawIconEx(black_.dc(), 0, 0, cursor, width, height, 0, nullptr, DI_NORMAL) || !DrawIconEx(white_.dc(), 0, 0, cursor, width, height, 0, nullptr, DI_NORMAL)) return false;
    const uint8_t *onBlack = black_.bits(), *onWhite = white_.bits();
    Shape next;
    next.width = uint32_t(width); next.height = uint32_t(height);
    next.hotX = (std::min)(uint32_t(info.xHotspot), next.width - 1); next.hotY = (std::min)(uint32_t(info.yHotspot), next.height - 1);
    next.bgrx.assign(size_t(width) * height * 4, 0);
    const size_t row = size_t((width + 7) / 8);
    next.mask.assign(row * height, 0);
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
      const size_t at = (size_t(y) * width + x) * 4;
      // How much of the background shows through; more than half: not the pointer. A pixel that turns the
      // background round (the text pointer) is black there, which is seen on the white of a password field.
      const int through = int(onWhite[at + 1]) - int(onBlack[at + 1]);
      if (through > 127) continue;
      next.mask[size_t(y) * row + size_t(x) / 8] |= uint8_t(0x80 >> (x % 8));
      if (through >= 0) for (int c = 0; c < 3; ++c) next.bgrx[at + size_t(c)] = onBlack[at + size_t(c)];
    }
    shape_ = std::move(next);
    return true;
  }
  Canvas whole_, scaled_, black_, white_;
  HCURSOR cursor_ = nullptr;
  Shape shape_;
};

// Keys and the pointer, on the desktop this thread is on.
class Hands {
 public:
  void pointer(const Pointer& at, uint32_t width, uint32_t height) {
    if (!width || !height) return;
    INPUT move{};
    move.type = INPUT_MOUSE;
    // The middle of the pixel's share of the primary display.
    move.mi.dx = LONG((int64_t(at.x) * 2 + 1) * 65536 / (int64_t(width) * 2));
    move.mi.dy = LONG((int64_t(at.y) * 2 + 1) * 65536 / (int64_t(height) * 2));
    move.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
    put(move);
    static constexpr struct { uint8_t bit; DWORD down, up; } buttons[] = {
      {1, MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP}, {2, MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_MIDDLEUP}, {4, MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP}};
    for (const auto& button : buttons) if ((at.buttons ^ buttons_) & button.bit) button_(at.buttons & button.bit ? button.down : button.up, 0);
    static constexpr struct { uint8_t bit; DWORD flag; int delta; } wheels[] = {
      {8, MOUSEEVENTF_WHEEL, WHEEL_DELTA}, {16, MOUSEEVENTF_WHEEL, -WHEEL_DELTA}, {32, MOUSEEVENTF_HWHEEL, -WHEEL_DELTA}, {64, MOUSEEVENTF_HWHEEL, WHEEL_DELTA}};
    for (const auto& wheel : wheels) if (at.buttons & ~buttons_ & wheel.bit) button_(wheel.flag, DWORD(wheel.delta));
    buttons_ = at.buttons;
  }
  void key(const Key& key) {
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    if (key.scan == 0x45) {
      // Num Lock: by its place alone Windows would take it for Pause.
      input.ki.wVk = VK_NUMLOCK; input.ki.wScan = 0x45; input.ki.dwFlags = KEYEVENTF_EXTENDEDKEY;
    } else if (key.scan) {
      input.ki.wScan = WORD(key.scan & 0x7f);
      input.ki.dwFlags = KEYEVENTF_SCANCODE | (key.scan & 0x80 ? KEYEVENTF_EXTENDEDKEY : 0);
    } else {
      const auto known = named(key.keysym);
      if (!known) return;
      if (known->text) {
        // A character has no place on the keyboard: a press and a release for each half of it.
        WORD halves[2] = {WORD(known->text), 0};
        int count = 1;
        if (known->text > 0xffff) { halves[0] = WORD(0xd800 + ((known->text - 0x10000) >> 10)); halves[1] = WORD(0xdc00 + ((known->text - 0x10000) & 0x3ff)); count = 2; }
        for (int i = 0; i < count; ++i) { input.ki.wScan = halves[i]; input.ki.dwFlags = KEYEVENTF_UNICODE | (key.down ? 0 : KEYEVENTF_KEYUP); put(input); }
        return;
      }
      input.ki.wVk = known->virtualKey;
      input.ki.wScan = WORD(MapVirtualKeyW(known->virtualKey, MAPVK_VK_TO_VSC));
      input.ki.dwFlags = known->extended ? KEYEVENTF_EXTENDEDKEY : 0;
    }
    const uint32_t id = uint32_t(input.ki.wVk) << 16 | input.ki.wScan << 1 | (input.ki.dwFlags & KEYEVENTF_EXTENDEDKEY ? 1u : 0u);
    if (key.down) held_[id] = input;
    else { held_.erase(id); input.ki.dwFlags |= KEYEVENTF_KEYUP; }
    put(input);
  }
  // The screen may be off: Windows turns it on for input and for nothing else.
  void wake() {
    for (const LONG step : {1L, -1L}) {
      INPUT move{};
      move.type = INPUT_MOUSE;
      move.mi.dx = step;
      move.mi.dwFlags = MOUSEEVENTF_MOVE;
      put(move);
    }
  }
  void release() {
    if (held_.empty() && !(buttons_ & 7)) return;
    (void)secure::attachInputDesktop();  // after the unlock that is the user's desktop, which waits for the release
    for (auto& [id, input] : held_) { input.ki.dwFlags |= KEYEVENTF_KEYUP; put(input); }
    held_.clear();
    if (buttons_ & 1) button_(MOUSEEVENTF_LEFTUP, 0);
    if (buttons_ & 2) button_(MOUSEEVENTF_MIDDLEUP, 0);
    if (buttons_ & 4) button_(MOUSEEVENTF_RIGHTUP, 0);
    buttons_ = 0;
  }

 private:
  static void put(INPUT& input) { (void)SendInput(1, &input, sizeof input); }
  void button_(DWORD flag, DWORD data) {
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = flag;
    input.mi.mouseData = data;
    put(input);
  }
  std::map<uint32_t, INPUT> held_;
  uint8_t buttons_ = 0;
};

inline Seen look(uint32_t session) noexcept {
  Seen seen;
  try {
    const auto self = signin::native::observeWorker();
    seen.system = self.localSystem; seen.ownSession = self.session; seen.winSta0 = self.stationWinSta0;
    seen.threadWinlogon = self.threadWinlogon; seen.inputWinlogon = self.inputWinlogon; seen.inputDefault = self.inputDefault;
    const auto console = signin::native::observeConsole(session);
    seen.session = console.session;
    if (console.valid) {
      seen.sid = console.signedInSid;
      seen.state = console.windows == signin::WindowsState::locked ? Session::locked : console.windows == signin::WindowsState::unlocked ? Session::unlocked : console.windows == signin::WindowsState::noUser ? Session::nobody : Session::unknown;
    }
  } catch (...) { }
  return seen;
}

// Windows' lock app (the clock) is a window on the user's own desktop, and that desktop has the input while it lies there: the lock
// screen under it has neither a picture nor input.
inline bool lockAppInFront() {
  DWORD id = 0;
  const HWND front = GetForegroundWindow();
  if (!front || !GetWindowThreadProcessId(front, &id) || !id) return false;
  Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id));
  wchar_t image[MAX_PATH] = {}, windows[MAX_PATH] = {};
  DWORD length = MAX_PATH;
  if (!process.value || !QueryFullProcessImageNameW(process.value, 0, image, &length) || !GetSystemWindowsDirectoryW(windows, MAX_PATH)) return false;
  return _wcsicmp(image, (std::wstring(windows) + L"\\SystemApps\\Microsoft.LockApp_cw5n1h2txyewy\\LockApp.exe").c_str()) == 0;
}
// A person presses a key to see the lock screen, and so does this: Ctrl, which types nothing, and Space where Ctrl did nothing.
// Only while the session is locked and the lock app itself is in front. A thread of its own: a thread has one desktop.
inline bool lift(uint32_t session, unsigned tries) noexcept {
  bool pressed = false;
  try {
    std::thread([&] {
      // What Windows does not answer (a sign-out in this moment) is no key, not the end of this process.
      try {
        if (!secure::attachInputDesktop(L"Default") || !lockAppInFront()) return;
        const auto console = signin::native::observeConsole(session);
        if (!console.valid || console.windows != signin::WindowsState::locked || !lockAppInFront()) return;
        INPUT key[2]{};
        key[0].type = key[1].type = INPUT_KEYBOARD;
        key[0].ki.wVk = key[1].ki.wVk = tries < 3 ? VK_CONTROL : VK_SPACE;
        key[0].ki.wScan = key[1].ki.wScan = WORD(MapVirtualKeyW(key[0].ki.wVk, MAPVK_VK_TO_VSC));
        key[1].ki.dwFlags = KEYEVENTF_KEYUP;
        pressed = SendInput(2, key, sizeof(INPUT)) == 2;
      } catch (...) { }
    }).join();
  } catch (...) { }
  return pressed;
}

inline int command(int argc, const wchar_t* const* argv) noexcept {
  try {
    const auto parsed = parseCommand(argc, argv);
    if (!parsed) return ERROR_INVALID_PARAMETER;
    Handle in(reinterpret_cast<HANDLE>(uintptr_t(parsed->in))), out(reinterpret_cast<HANDLE>(uintptr_t(parsed->out)));
    if (GetFileType(in.value) != FILE_TYPE_PIPE || GetFileType(out.value) != FILE_TYPE_PIPE) return ERROR_INVALID_HANDLE;
    (void)SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    (void)secure::attachInputDesktop(L"Winlogon");
    ByteReader reader(in.value);
    ByteWriter writer(out.value);
    LockScreen screen;
    Hands hands;
    (void)SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
    if (scopeOf({parsed->session, parsed->sid}, look(parsed->session)) == Scope::allowed) hands.wake();
    Io io;
    io.look = [&] {
      auto seen = look(parsed->session);
      // The desktop may have been another one for a moment (Ctrl+Alt+Del, a changed screen): this thread goes back.
      if (seen.inputWinlogon && !seen.threadWinlogon && secure::attachInputDesktop(L"Winlogon")) seen.threadWinlogon = true;
      return seen;
    };
    bool covered = false, lifted = false;
    io.lift = [&](unsigned tries) { covered = true; const bool pressed = lift(parsed->session, tries); lifted = lifted || pressed; return pressed; };
    io.nowMs = [] { return uint64_t(GetTickCount64()); };
    bool tried = false;
    io.capture = [&](Picture& picture) {
      if (screen.picture(picture)) return true;
      RECT area{};
      // Not one display is on (a machine without a monitor): Windows is asked once to use what is connected.
      // Nothing is saved, and a machine with a display on is never touched.
      if (!tried && !primaryDisplay(area)) { tried = true; (void)SetDisplayConfig(0, nullptr, 0, nullptr, SDC_APPLY | SDC_TOPOLOGY_EXTEND); }
      return false;
    };
    io.shape = [&] { return screen.shape(); };
    io.lights = [] { return uint8_t((GetKeyState(VK_SCROLL) & 1) | (GetKeyState(VK_NUMLOCK) & 1) << 1 | (GetKeyState(VK_CAPITAL) & 1) << 2); };
    io.read = [&] { return reader.take(); };
    io.sent = [&] { return writer.sent(); };
    io.send = [&](std::vector<uint8_t> bytes) { return writer.send(std::move(bytes)); };
    io.pointer = [&](const Pointer& at, uint32_t width, uint32_t height) { hands.pointer(at, width, height); };
    io.key = [&](const Key& key) { hands.key(key); };
    io.release = [&] { hands.release(); };
    io.closed = [&] { return reader.closed() || writer.broken(); };
    io.wait = [&](uint32_t ms) { reader.wait(ms); };
    const End end = run({parsed->session, parsed->sid}, io);
    (void)SetThreadExecutionState(ES_CONTINUOUS);
    return int(exitBase + uint32_t(end) + (lifted ? liftedBit : 0) + (covered ? coveredBit : 0));
  } catch (...) {
    return ERROR_INVALID_DATA;
  }
}

}  // namespace host::lockconsole::entry
