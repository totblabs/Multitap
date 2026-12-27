// direct-present-v1 (windows/runner/direct_picture.h): the pictures a stream hands straight to Windows, read back from the screen.
// The window below stands for Flutter's: it is painted red, and it "draws" when it is asked to, as Flutter would.
#include "direct_picture.h"
#include "losable_card.h"
#include <windows.h>
#include <mmsystem.h>
#include <cstdio>
#include <deque>
#include <string>
using namespace std::chrono_literals;
using multitap::DecodedFrame;
using multitap::DirectPicture;
using Clock = std::chrono::steady_clock;

static int checks = 0, failures = 0;
static void Check(bool ok, const char* what, const std::string& more = {}) { ++checks; if (!ok) { ++failures; std::printf("FAILED: %s %s\n", what, more.c_str()); } }
static void Pump(std::chrono::milliseconds time = 0ms) {
  const auto until = Clock::now() + time;
  do { MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); } if (time > 0ms) Sleep(1); } while (Clock::now() < until);
}
template <class Done> static bool Within(std::chrono::milliseconds time, Done done) { const auto until = Clock::now() + time; for (;;) { Pump(); if (done()) return true; if (Clock::now() >= until) return false; Sleep(2); } }

static constexpr COLORREF kRed = RGB(220, 20, 20), kGreen = RGB(20, 180, 60), kBlue = RGB(10, 40, 200), kWhite = RGB(250, 250, 250);
static LRESULT CALLBACK Proc(HWND w, UINT m, WPARAM a, LPARAM b) {
  if (m == WM_PAINT) { PAINTSTRUCT p; HDC dc = BeginPaint(w, &p); RECT r; GetClientRect(w, &r); HBRUSH red = CreateSolidBrush(kRed); FillRect(dc, &r, red); DeleteObject(red); EndPaint(w, &p); return 0; }
  return DefWindowProcW(w, m, a, b);
}
static COLORREF At(int x, int y) { HDC dc = GetDC(nullptr); const COLORREF c = GetPixel(dc, x, y); ReleaseDC(nullptr, dc); return c; }
static std::string Hex(COLORREF c) { char text[16]; std::snprintf(text, sizeof(text), "%06lx", c); return text; }

// A stream: what RemoteEngine's queue does for the presenting thread, and Flutter's side of it.
struct Stream : std::enable_shared_from_this<Stream> {
  std::mutex mutex;
  std::deque<std::shared_ptr<DecodedFrame>> waiting;
  std::shared_ptr<DecodedFrame> latest;
  HANDLE came = nullptr;
  uint64_t takes = 0, asked = 0, shown = 0;
  bool draws = true;  // Flutter draws when it is asked
  bool ended = false;  // its texture is let go of
  void Came(std::shared_ptr<DecodedFrame> frame) {
    std::lock_guard<std::mutex> lock(mutex); latest = frame; waiting.push_back(std::move(frame)); while (waiting.size() > 3) waiting.pop_front();
    if (came) SetEvent(came); else if (draws) { ++takes; waiting.clear(); }
  }
  DirectPicture::Source Source() {
    DirectPicture::Source s; const auto self = shared_from_this();
    s.take = [self](bool newest) { std::lock_guard<std::mutex> lock(self->mutex); std::shared_ptr<DecodedFrame> f; if (newest) { self->waiting.clear(); return self->latest; } if (!self->waiting.empty()) { f = self->waiting.front(); self->waiting.pop_front(); } return f; };
    s.look = [self] { std::lock_guard<std::mutex> lock(self->mutex); return self->latest; };
    s.route = [self](void* event) { { std::lock_guard<std::mutex> lock(self->mutex); self->came = event; } if (event) SetEvent(event); else self->Ask(); };
    s.ask = [self] { self->Ask(); };
    s.flutterTakes = [self] { std::lock_guard<std::mutex> lock(self->mutex); return self->takes; };
    s.gone = [self] { std::lock_guard<std::mutex> lock(self->mutex); return self->ended; };
    s.shown = [self](double) { std::lock_guard<std::mutex> lock(self->mutex); ++self->shown; };
    return s;
  }
  void Ask() { std::lock_guard<std::mutex> lock(mutex); ++asked; if (draws) { ++takes; waiting.clear(); } }
  uint64_t Shown() { std::lock_guard<std::mutex> lock(mutex); return shown; }
  uint64_t Asked() { std::lock_guard<std::mutex> lock(mutex); return asked; }
};
static std::shared_ptr<DecodedFrame> Colour(uint32_t w, uint32_t h, COLORREF c) {
  auto f = std::make_shared<DecodedFrame>(); f->width = w; f->height = h; f->rgba.resize(size_t(w) * h * 4);
  for (size_t i = 0; i < f->rgba.size(); i += 4) { f->rgba[i] = GetRValue(c); f->rgba[i + 1] = GetGValue(c); f->rgba[i + 2] = GetBValue(c); f->rgba[i + 3] = 255; }
  return f;
}
static std::shared_ptr<DecodedFrame> OnCard(const std::shared_ptr<multitap::gpu::Device>& device, uint32_t w, uint32_t h, COLORREF c) {
  auto f = std::make_shared<DecodedFrame>(); f->width = w; f->height = h; auto g = std::make_shared<multitap::gpu::Frame>(); g->width = w; g->height = h; g->owner = device;
  std::vector<uint8_t> bgra(size_t(w) * h * 4); for (size_t i = 0; i < bgra.size(); i += 4) { bgra[i] = GetBValue(c); bgra[i + 1] = GetGValue(c); bgra[i + 2] = GetRValue(c); bgra[i + 3] = 255; }
  D3D11_TEXTURE2D_DESC d{w, h, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, 0}; D3D11_SUBRESOURCE_DATA data{bgra.data(), w * 4, 0};
  if (FAILED(device->device->CreateTexture2D(&d, &data, &g->texture))) return nullptr;
  f->gpu = g; return f;
}
static DirectPicture::Image Half(uint32_t w, uint32_t h, int left, int top) { DirectPicture::Image i; i.width = w; i.height = h; i.left = left; i.top = top; i.rgba.assign(size_t(w) * h * 4, 128); return i; }  // half white
static bool Near(COLORREF a, COLORREF b, int by = 3) { return std::abs(int(GetRValue(a)) - GetRValue(b)) <= by && std::abs(int(GetGValue(a)) - GetGValue(b)) <= by && std::abs(int(GetBValue(a)) - GetBValue(b)) <= by; }

// A graphics card that goes away (reset, or its driver replaced) takes with it what it shows, but not this way of showing for the window's life:
// the stream that comes after it has a card again. The window is never shown.
static void LostCard() {
  constexpr uint32_t W = 320, H = 200;
  const HWND hidden = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, W, H, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  const auto told = [](const DirectPicture& p) { const auto s = p.stats(); char text[96]; std::snprintf(text, sizeof(text), "entered %llu left %llu failure %08lx step %d", static_cast<unsigned long long>(s.entered), static_cast<unsigned long long>(s.left), static_cast<unsigned long>(s.failure), s.step); return std::string(text); };
  const auto begins = [&](DirectPicture& p, const std::shared_ptr<Stream>& s) { return p.Show(hidden, {0, 0}, W, H, s->Source(), {}) && Within(2000ms, [&] { return p.showing(); }); };
  const auto ends = [](DirectPicture& p) { return Within(2500ms, [&] { return p.away(); }); };
  { // Pictures of the CPU path. (It is looked after the card once a second.)
    DirectPicture p; p.WarpForTests();
    for (int time = 1; time <= DirectPicture::kLostMost; ++time) {
      const auto which = std::to_string(time) + ": "; auto s = std::make_shared<Stream>(); s->Came(Colour(W, H, kGreen));
      Check(begins(p, s), "a stream after a lost card", which + told(p)); Check(SUCCEEDED(p.stats().failure) && !p.stats().step, "what ended the last one is over", which + told(p));
      p.FailForTests(DirectPicture::kLost); Check(ends(p) && FAILED(p.stats().failure) && p.stats().step == DirectPicture::kLost, "the card is lost", which + told(p)); p.FailForTests(DirectPicture::kNone);
      std::lock_guard<std::mutex> lock(s->mutex); Check(s->came == nullptr && s->asked >= 2, "Flutter has the stream", which);
    }
    auto s = std::make_shared<Stream>(); s->Came(Colour(W, H, kGreen)); Check(!p.Show(hidden, {0, 0}, W, H, s->Source(), {}) && p.stats().step == DirectPicture::kLost, "not for ever", told(p));
  }
  { // The device they are uploaded with is kept for the next time, but not when it is gone by then. (The new one is not.)
    DirectPicture p; p.WarpForTests(); std::atomic<int> made{0}; p.AtForTests([&](int step) { if (step == DirectPicture::kDevice) { ++made; p.FailForTests(DirectPicture::kNone); } });
    auto s = std::make_shared<Stream>(); s->Came(Colour(W, H, kGreen));
    for (const int want : {1, 1, 2}) {
      if (want == 2) p.FailForTests(DirectPicture::kLost);
      const bool began = begins(p, s);
      Check(began && made == want && SUCCEEDED(p.stats().failure), "the device of the CPU path", std::to_string(made) + " instead of " + std::to_string(want) + ", " + told(p)); p.Leave(); Check(ends(p), "left", told(p));
    }
  }
  // The stream's own device, really gone.
  LosableCard losable; const auto healthy = multitap::gpu::Device::Create(nullptr, true);
  if (healthy && losable.Make()) {
    DirectPicture p; auto s = std::make_shared<Stream>(); s->Came(OnCard(losable.card, W, H, kGreen)); Check(begins(p, s), "a stream with a card of its own", told(p));
    losable.Lose(); Check(ends(p) && p.stats().failure == DXGI_ERROR_DEVICE_REMOVED, "the card goes away", told(p));
    // Uncovered again before the stream knows: there is nothing to show it with, and that counts for nothing.
    for (int i = 0; i <= DirectPicture::kLostMost; ++i) { Check(p.Show(hidden, {0, 0}, W, H, s->Source(), {}), "asked again", told(p)); Pump(120ms); Check(!p.showing() && p.stats().entered == 1, "not with that card", told(p)); p.Leave(); Check(ends(p), "left again", told(p)); }
    auto next = std::make_shared<Stream>(); next->Came(OnCard(healthy, W, H, kBlue)); Check(begins(p, next) && SUCCEEDED(p.stats().failure) && p.stats().entered == 2, "the next stream on the next card", told(p));
  } else std::printf("direct picture: no D3D11 on D3D12 here, a card that is really gone was not tried\n");
  DestroyWindow(hidden);
}

int wmain() {
  // What needs no screen: nothing to show, given up, closed, a card that goes away.
  {
    DirectPicture p; auto s = std::make_shared<Stream>();
    Check(!p.Show(nullptr, {}, 10, 10, s->Source(), {}), "no window");
    Check(!p.Show(GetDesktopWindow(), {}, 0, 10, s->Source(), {}), "no size");
    Check(!p.Show(GetDesktopWindow(), {}, 10, 10, {}, {}), "no stream");
    p.Leave(); p.Handle({}); Check(!p.showing() && p.away() && p.stats().entered == 0, "never shown"); p.Close(); Check(!p.Show(GetDesktopWindow(), {}, 10, 10, s->Source(), {}), "closed");
  }
  LostCard();
  wchar_t throwaway[8]{}; if (!GetEnvironmentVariableW(L"MULTITAP_THROWAWAY_MACHINE", throwaway, 8) || wcscmp(throwaway, L"yes")) { std::printf("direct picture: %d checks, %d failures (nothing was shown)\n", checks, failures); return failures ? 1 : 0; }

  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  timeBeginPeriod(1);  // as the app has it: a screen without hardware counts its refreshes by this clock
  WNDCLASSW c{}; c.lpfnWndProc = Proc; c.hInstance = GetModuleHandleW(nullptr); c.lpszClassName = L"direct"; c.hCursor = LoadCursorW(nullptr, IDC_ARROW); RegisterClassW(&c);
  const uint32_t W = 640, H = 400; const POINT o{100, 80};
  HWND top = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"direct", L"direct", WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN, o.x, o.y, W + 40, H + 40, nullptr, nullptr, c.hInstance, nullptr);
  HWND view = CreateWindowExW(0, L"direct", L"view", WS_CHILD | WS_VISIBLE, 0, 0, W + 40, H + 40, top, nullptr, c.hInstance, nullptr); Pump(300ms);
  const auto seen = [&](int x, int y) { return At(o.x + x, o.y + y); };
  Check(seen(200, 200) == kRed, "the window under it", Hex(seen(200, 200)));
  const auto shows = [&](int x, int y, COLORREF want) { return [=, &seen] { return Near(seen(x, y), want); }; };

  for (const bool card : {false, true}) {
    const char* const kind = card ? "card" : "processor";
    const auto device = card ? multitap::gpu::Device::Create(nullptr, true) : nullptr; if (card && !device) { Check(false, "a device"); break; }
    const auto make = [&](uint32_t w, uint32_t h, COLORREF colour) { return card ? OnCard(device, w, h, colour) : Colour(w, h, colour); };
    auto s = std::make_shared<Stream>(); DirectPicture p; p.WarpForTests();
    // Nothing to show yet: Flutter's window stays, and the first picture brings it.
    Check(p.Show(top, {20, 10}, W, H, s->Source(), Half(80, 20, 100, 0)), kind); Pump(150ms); Check(!p.showing() && seen(200, 200) == kRed, "no picture yet", kind);
    s->Came(make(W, H, kGreen)); Check(Within(2000ms, shows(200, 200, kGreen)), "the first picture", std::string(kind) + " " + Hex(seen(200, 200)) + " step " + std::to_string(p.stats().step));
    Check(p.showing() && !p.away(), "showing", kind);
    // Its place, to the pixel; the handle over it; the pointer below it.
    Check(seen(19, 200) == kRed && Near(seen(20, 200), kGreen) && Near(seen(20 + W - 1, 200), kGreen) && seen(20 + W, 200) == kRed && seen(200, 9) == kRed && seen(200, 10 + H) == kRed, "its place", kind);
    const COLORREF half = RGB((20 * 127 + 128 * 255) / 255, (180 * 127 + 128 * 255) / 255, (60 * 127 + 128 * 255) / 255);
    Check(Near(seen(20 + 100, 10), half) && Near(seen(20 + 179, 10 + 19), half) && Near(seen(20 + 99, 12), kGreen) && Near(seen(20 + 180, 12), kGreen) && Near(seen(20 + 110, 10 + 20), kGreen), "the handle", std::string(kind) + " " + Hex(seen(20 + 100, 10)));
    Check(WindowFromPoint({o.x + 200, o.y + 200}) == view, "the pointer meets the view", kind);
    // Another image of the handle, somewhere else, and none.
    p.Handle(Half(40, 30, 300, 5)); Check(Within(1000ms, shows(20 + 310, 10 + 10, half)) && Near(seen(20 + 110, 12), kGreen), "another handle", kind);
    p.Handle({}); Check(Within(1000ms, shows(20 + 310, 10 + 10, kGreen)), "no handle", kind);
    // Two seconds at 60: each one is shown, and Flutter is never asked.
    { const auto asked = s->Asked(), before = s->Shown(); const auto began = Clock::now(); int sent = 0;
      for (; sent < 120; ++sent) { s->Came(make(W, H, sent % 2 ? kGreen : kBlue)); while (Clock::now() - began < (sent + 1) * 16667us) Pump(1ms); }
      Pump(100ms); const auto shown = s->Shown() - before; Check(shown >= 114 && shown <= 120, "two seconds at 60", std::string(kind) + " " + std::to_string(shown)); Check(s->Asked() == asked, "Flutter draws nothing meanwhile", kind);
      std::printf("%s: %llu of 120 shown, entered in %.1f ms\n", kind, static_cast<unsigned long long>(shown), p.stats().enterMs); }
    // Away: Flutter draws first (twice), then this goes; and back.
    { const auto asked = s->Asked(); p.Leave(); Check(Within(1000ms, [&] { return p.stats().left == 1; }), "left", kind); Check(s->Asked() - asked >= 2 && p.stats().late == 0, "Flutter drew first", std::string(kind) + " " + std::to_string(s->Asked() - asked));
      Check(p.away() && p.stats().frames == s->Shown(), "it says so", kind); Check(Within(500ms, shows(200, 200, kRed)), "away", kind); Check(!p.showing(), "not showing", kind); std::printf("%s: left in %.1f ms\n", kind, p.stats().leaveMs); }
    s->Came(make(W, H, kBlue)); Pump(100ms); Check(seen(200, 200) == kRed, "a picture for Flutter", kind);
    Check(p.Show(top, {20, 10}, W, H, s->Source(), {}) && Within(1000ms, shows(200, 200, kBlue)), "the newest picture at once", std::string(kind) + " " + Hex(seen(200, 200)));
    // Flutter does not draw: gone all the same.
    { std::lock_guard<std::mutex> lock(s->mutex); s->draws = false; }
    { const auto began = Clock::now(); p.Leave(); Pump(40ms); Check(Near(seen(200, 200), kBlue), "it stays until Flutter drew", kind); Check(Within(1000ms, shows(200, 200, kRed)) && Clock::now() - began >= 100ms, "not for ever", kind); Check(p.stats().late == 1, "late", kind); }
    { std::lock_guard<std::mutex> lock(s->mutex); s->draws = true; }
    // Another size: such a picture goes to Flutter; the new place takes it.
    Check(p.Show(top, {20, 10}, W, H, s->Source(), {}) && Within(1000ms, shows(200, 200, kBlue)), "back", kind);
    s->Came(make(320, 200, kGreen)); Check(Within(1000ms, shows(200, 200, kRed)) && !p.showing(), "another size is Flutter's", kind);
    s->Came(make(W, H, kBlue)); Check(Within(1000ms, shows(200, 200, kBlue)) && p.showing(), "it is back when a picture fits again", kind); s->Came(make(320, 200, kGreen)); Check(Within(1000ms, shows(200, 200, kRed)), "and away", kind);
    Check(p.Show(top, {0, 0}, 320, 200, s->Source(), {}) && Within(1000ms, shows(5, 5, kGreen)) && seen(321, 100) == kRed, "the new size", std::string(kind) + " " + Hex(seen(5, 5)));
    // Another stream in the same window.
    auto next = std::make_shared<Stream>(); next->Came(make(W, H, kBlue)); Check(p.Show(top, {0, 0}, W, H, next->Source(), {}) && Within(1000ms, shows(5, 5, kBlue)), "another stream", kind);
    { std::lock_guard<std::mutex> lock(s->mutex); Check(s->came == nullptr, "the first one is let go of", kind); }
    // The window moves and hides.
    SetWindowPos(top, nullptr, o.x + 50, o.y + 30, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE); Check(Within(1000ms, [&] { return Near(At(o.x + 55, o.y + 35), kBlue); }), "it moves with the window", kind);
    ShowWindow(top, SW_HIDE); Pump(200ms); Check(!Near(At(o.x + 55, o.y + 35), kBlue), "it hides with the window", kind); for (int i = 0; i < 5; ++i) { next->Came(make(W, H, kGreen)); Pump(20ms); }
    ShowWindow(top, SW_SHOWNOACTIVATE); SetWindowPos(top, HWND_TOPMOST, o.x, o.y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE); Check(Within(1500ms, shows(5, 5, kGreen)), "and comes back with the newest", std::string(kind) + " " + Hex(seen(5, 5)));
    p.Close(); Check(Within(1000ms, shows(5, 5, kRed)), "closed", kind);

    // A picture that comes while this begins is the one that stays: before the pictures come here Flutter took it, after that it waits here.
    for (const int when : {int(DirectPicture::kPresent), int(DirectPicture::kVisual)}) {
      auto still = std::make_shared<Stream>(); DirectPicture q; q.WarpForTests(); still->Came(make(W, H, kGreen)); int once = 0; q.AtForTests([&](int step) { if (step == when && !once++) still->Came(make(W, H, kBlue)); });
      q.Show(top, {0, 0}, W, H, still->Source(), {}); Check(Within(2000ms, shows(200, 200, kBlue)), "the last picture stays", std::string(kind) + " " + std::to_string(when) + " " + Hex(seen(200, 200))); Pump(100ms); Check(Near(seen(200, 200), kBlue), "and stays", kind);
      q.Close(); Pump(50ms);
    }
    // Covered while it begins: it does not go up at all, and Flutter has the stream.
    for (const int when : {int(DirectPicture::kPresent), int(DirectPicture::kVisual)}) {
      auto covered = std::make_shared<Stream>(); DirectPicture q; q.WarpForTests(); covered->Came(make(W, H, kGreen)); std::atomic<int> once{0}; q.AtForTests([&](int step) { if (step == when && !once++) q.Leave(); });
      q.Show(top, {0, 0}, W, H, covered->Source(), {}); bool never = true; const auto until = Clock::now() + 300ms; while (Clock::now() < until) { Pump(2ms); never = never && seen(200, 200) == kRed; }
      Check(once == 1 && never && q.stats().entered == 0 && q.away(), "covered while it begins", std::string(kind) + " " + std::to_string(when)); { std::lock_guard<std::mutex> lock(covered->mutex); Check(covered->came == nullptr, "Flutter has it", kind); }
      covered->Came(make(W, H, kBlue)); Check(q.Show(top, {0, 0}, W, H, covered->Source(), {}) && Within(1000ms, shows(200, 200, kBlue)), "and the next time it does", kind); q.Close(); Pump(50ms);
    }
    // The stream ends: soon away, which is no fault of Flutter's. Nothing of the stream is kept, its device neither.
    { auto last = std::make_shared<Stream>(); std::weak_ptr<Stream> kept = last; DirectPicture q; q.WarpForTests(); last->Came(make(W, H, kGreen)); q.Show(top, {0, 0}, W, H, last->Source(), {}); Check(Within(2000ms, shows(200, 200, kGreen)), "a stream that ends", kind);
      { std::lock_guard<std::mutex> lock(last->mutex); last->ended = true; last->draws = false; } q.Leave(); Check(Within(150ms, [&] { return q.away(); }) && q.stats().late == 0 && q.stats().left == 1, "it goes with its stream", std::string(kind) + " " + std::to_string(q.stats().leaveMs));
      last.reset(); Check(Within(500ms, [&] { return kept.expired(); }), "nothing of it is kept", kind); }
  }
  // The stream's own device is not kept alive after it.
  { std::weak_ptr<multitap::gpu::Device> device; DirectPicture q; q.WarpForTests();
    { auto own = multitap::gpu::Device::Create(nullptr, true); device = own; auto s = std::make_shared<Stream>(); s->Came(OnCard(own, W, H, kGreen)); q.Show(top, {0, 0}, W, H, s->Source(), {}); Check(Within(2000ms, shows(200, 200, kGreen)), "a card of its own"); }
    q.Leave(); Check(Within(500ms, [&] { return device.expired(); }), "the card is let go of"); }
  // Whatever fails, Flutter shows the stream, for good.
  for (int step = DirectPicture::kDevice; step <= DirectPicture::kHandle; ++step) {
    auto s = std::make_shared<Stream>(); DirectPicture p; p.WarpForTests(); p.FailForTests(step); s->Came(Colour(W, H, kGreen));
    p.Show(top, {0, 0}, W, H, s->Source(), Half(40, 20, 0, 0)); Check(Within(2000ms, [&] { return FAILED(p.stats().failure); }), "fails", std::to_string(step)); Check(p.stats().step == step && !p.showing(), "the step", std::to_string(p.stats().step));
    Check(Within(1000ms, shows(200, 200, kRed)), "nothing stays", std::to_string(step)); Check(!p.Show(top, {0, 0}, W, H, s->Source(), {}), "not again", std::to_string(step)); { std::lock_guard<std::mutex> lock(s->mutex); Check(s->came == nullptr, "Flutter's again", std::to_string(step)); }
  }
  // Fails while it shows.
  { auto s = std::make_shared<Stream>(); DirectPicture p; p.WarpForTests(); s->Came(Colour(W, H, kGreen)); p.Show(top, {0, 0}, W, H, s->Source(), {}); Check(Within(1000ms, shows(200, 200, kGreen)), "shows"); const auto asked = s->Asked(); p.FailForTests(DirectPicture::kPresent); s->Came(Colour(W, H, kBlue));
    Check(Within(1000ms, shows(200, 200, kRed)) && s->Asked() - asked >= 2 && p.stats().step == DirectPicture::kPresent, "a failure in between"); }
  // The card is reset while the picture stands still: nobody presents, so nobody is told. Flutter has the stream again all the same.
  { auto s = std::make_shared<Stream>(); DirectPicture p; p.WarpForTests(); s->Came(Colour(W, H, kGreen)); p.Show(top, {0, 0}, W, H, s->Source(), {}); Check(Within(1000ms, shows(200, 200, kGreen)), "stands still"); Pump(1300ms); Check(Near(seen(200, 200), kGreen) && SUCCEEDED(p.stats().failure), "and stays while the card is there");
    p.FailForTests(DirectPicture::kLost); Check(Within(2000ms, shows(200, 200, kRed)) && p.stats().step == DirectPicture::kLost, "a card that is gone", std::to_string(p.stats().step)); }
  // Fifty times on and off, with pictures coming all the time.
  { auto s = std::make_shared<Stream>(); DirectPicture p; p.WarpForTests(); std::atomic<bool> stop{false}; std::thread pictures([&] { const auto a = Colour(W, H, kGreen), b = Colour(W, H, kBlue); for (int i = 0; !stop; ++i) { s->Came(i % 2 ? a : b); Sleep(4); } });
    for (int i = 0; i < 50; ++i) { p.Show(top, {0, 0}, W, H, s->Source(), Half(40 + i, 20, i, 0)); Pump(std::chrono::milliseconds(i * 7 % 60)); if (i % 3) p.Leave(); Pump(std::chrono::milliseconds(i * 5 % 40)); }
    p.Show(top, {0, 0}, W, H, s->Source(), {}); Check(Within(1000ms, [&] { return p.showing(); }), "shows after fifty times"); p.Leave(); Check(Within(1000ms, shows(200, 200, kRed)), "and goes"); stop = true; pictures.join(); Check(SUCCEEDED(p.stats().failure), "nothing failed"); std::printf("on and off: entered %llu, left %llu, late %llu\n", static_cast<unsigned long long>(p.stats().entered), static_cast<unsigned long long>(p.stats().left), static_cast<unsigned long long>(p.stats().late)); }
  DestroyWindow(top); Pump(); std::printf("direct picture: %d checks, %d failures\n", checks, failures); return failures ? 1 : 0;
}
