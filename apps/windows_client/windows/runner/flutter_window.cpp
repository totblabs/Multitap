#include "flutter_window.h"
#include "held_calls.h"
#include "stream_size_native.h"
#include "console_browser_target.h"
#include <shellapi.h>
#ifdef MULTITAP_SESSION_WINDOWS_QA
#include <psapi.h>
#endif

#include <optional>
#include <climits>
#include <cstdio>
#include <limits>
#include <algorithm>
#include <flutter/standard_method_codec.h>
#include <flutter/standard_message_codec.h>
#include <flutter/event_stream_handler_functions.h>
#include <flutter/method_result_functions.h>

#include "credential_store.h"
#include "remote_track_configuration.h"
#include <cmath>
#include "local_monitor_layout.h"
#include "product_update.hpp"
#include "../../../../native/windows_admin/setup_close.hpp"
#include "resource.h"
#include "window_geometry.hpp"
#include "flutter/generated_plugin_registrant.h"
#include "ui_language.h"
#include "machine_uuid.h"
#include "earlier_ends.h"

namespace {

bool AuthenticationOwnerValid(const std::string& value) {
  return value.size()==32 && std::all_of(value.begin(),value.end(),[](char c){return (c>='0'&&c<='9')||(c>='a'&&c<='f');});
}

constexpr UINT kSessionWindowsChanged = WM_APP + 184;
constexpr UINT kSessionWindowClose = WM_APP + 185;
constexpr UINT kReleaseKey = WM_APP + 180;  // posted by RemoteInput
// What is posted to this window, and its timers. Each number is used once: the first branch of MessageHandler that knows one takes it,
// and the one that was meant would never see it.
template <typename T, size_t N>
constexpr bool EachOnce(const T (&numbers)[N]) {
  for (size_t i = 0; i < N; ++i) for (size_t j = 0; j < i; ++j) if (numbers[i] == numbers[j]) return false;
  return true;
}
constexpr UINT kPosted[]{kReleaseKey, kSessionWindowsChanged, kSessionWindowClose, multitap::ClientClipboardChannel::completed_message,
    multitap::ClientClipboardChannel::pull_message, multitap::DragOut::message, multitap::ProductUpdateTask::completed_message,
    multitap::ProductUpdateTask::close_message, multitap::ThumbnailWriter::completed_message, multitap::kRelativeMouseToggleMessage,
    multitap::kGameMouseWakeMessage, multitap::kGamepadMessage, multitap::ClientDriveChannel::completed_message,
    multitap::ClientPrintChannel::completed_message, multitap::UsbCaptureChannel::completed_message,
    multitap::StreamSizeQueryChannel::completed_message, multitap::PasteTargetChannel::completed_message, multitap::kNextDesktopMessage};
static_assert(EachOnce(kPosted), "two messages of this window have the same number");
constexpr UINT_PTR kSessionCloseTimer = 19040;
constexpr UINT_PTR kAuthenticationIdleTimer = 19042;
// A streaming window also refreshes its launcher picture about once a minute,
// so a crash or forced exit still leaves a recent one.
constexpr UINT_PTR kThumbnailTimer = 19041;
constexpr UINT kThumbnailInterval = 60000;
// A quit with nothing open (the tray menu's 완전 종료, the installer, Task
// Manager, the app's own update) lets the app end its sign-in at the server
// first (QuietExit); the window closes anyway after this long.
constexpr UINT_PTR kQuietExitTimer = 19046;
constexpr UINT kQuietExitMs = 4000;
// A session window made ahead (spare-window-v1) that nobody opened goes away.
constexpr UINT_PTR kSpareWindowTimer = 19047;
constexpr UINT kSpareWindowMs = 60000;
constexpr UINT_PTR kTimers[]{kSessionCloseTimer, kAuthenticationIdleTimer, kThumbnailTimer, kQuietExitTimer, kSpareWindowTimer,
    multitap::DragOut::timer, multitap::StreamSizeQueryChannel::timeout_timer, multitap::RelativeMouse::kTimer};
static_assert(EachOnce(kTimers), "two timers of this window have the same number");
// Windows ending the session waits this long at most for the app's quiet exit
// (the ends of the open connections and of the sign-in).
constexpr DWORD kSessionEndWaitMs = 2000;

using NoticeValue=flutter::EncodableValue;
using NoticeMap=flutter::EncodableMap;
std::optional<int64_t> NoticeNumber(const NoticeMap* map,const char* key) {
  if(!map)return std::nullopt;const auto found=map->find(NoticeValue(key));if(found==map->end())return std::nullopt;
  if(const auto* value=std::get_if<int32_t>(&found->second))return int64_t(*value);
  if(const auto* value=std::get_if<int64_t>(&found->second))return *value;
  return std::nullopt;
}
std::string NoticeText(const NoticeMap* map,const char* key) {
  if(!map)return {};const auto found=map->find(NoticeValue(key));
  const auto* value=found==map->end()?nullptr:std::get_if<std::string>(&found->second);return value?*value:std::string{};
}
std::wstring NoticeWide(const std::string& value) {
  if(value.empty()||value.size()>4096)return {};
  const int size=MultiByteToWideChar(CP_UTF8,0,value.data(),int(value.size()),nullptr,0);
  std::wstring wide(size_t(size>0?size:0),L'\0');
  if(size>0)MultiByteToWideChar(CP_UTF8,0,value.data(),int(value.size()),wide.data(),size);
  return wide;
}
NoticeMap NoticePacket(const multitap::NoticeStamp& state,bool accepted) {
  using V=NoticeValue;
  return {{V("protocol"),V(multitap::kNoticePresentationProtocol)},{V("accepted"),V(accepted)},
    {V("owner"),V(state.identity.owner)},{V("generation"),V(int32_t(state.identity.generation))},
    {V("lease"),V(state.identity.lease)},{V("revision"),V(state.revision)},
    {V("visible"),V(state.visible)},{V("phase"),V(multitap::NoticePhaseName(state.phase))}};
}
NoticeMap NoticeSurfacePacket(const multitap::NoticeSurfaceStamp& state) {
  using V=NoticeValue;
  return {{V("protocol"),V(multitap::kNoticePresentationProtocol)},{V("surfaceRevision"),V(state.revision)},
    {V("inlineAllowed"),V(state.inlineAllowed)},{V("blockedByNative"),V(state.blockedByNative)}};
}
bool NoticePrepared(const NoticeValue* value,const multitap::NoticeStamp& state) {
  const auto* map=value?std::get_if<NoticeMap>(value):nullptr;
  if(!map||NoticeText(map,"owner")!=state.identity.owner||NoticeText(map,"lease")!=state.identity.lease||
      NoticeNumber(map,"generation")!=state.identity.generation||NoticeNumber(map,"revision")!=state.revision)return false;
  const auto found=map->find(NoticeValue("prepared"));
  const auto* prepared=found==map->end()?nullptr:std::get_if<bool>(&found->second);return prepared&&*prepared;
}

bool SessionCloseReason(const std::string& reason) {
  return reason == "logout" || reason == "session_expired" ||
      reason == "application_close";
}

std::wstring SessionWindowTitle(const std::string& value) {
  if (value.empty() || value.size() > 384 ||
      std::any_of(value.begin(), value.end(), [](unsigned char ch) { return ch < 32 || ch == 127; })) return {};
  const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
      value.data(), static_cast<int>(value.size()), nullptr, 0);
  if (count < 1 || count > 128) return {};
  std::wstring title(static_cast<size_t>(count), L'\0');
  if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
      static_cast<int>(value.size()), title.data(), count) != count) return {};
  return title;
}

const std::string* CredentialArgument(const flutter::EncodableMap& arguments,
                                      const char* name) {
  const auto value = arguments.find(flutter::EncodableValue(name));
  if (value == arguments.end()) return nullptr;
  return std::get_if<std::string>(&value->second);
}

// The key a desktop's window had before the desktop became a VM or a local PC
// (session_place::Carried); empty for every other.
std::string FormerKey(const flutter::EncodableMap& arguments) {
  const auto* former = CredentialArgument(arguments, "formerKey");
  return former && former->size() <= 512 ? *former : std::string();
}

// The desktops the app offers in the tray menu: at most a menu's worth, each
// with an id, its window's key and a name that can be shown.
std::optional<std::vector<multitap::tray::DesktopRow>> TrayDesktopRows(const flutter::EncodableValue* arguments) {
  const auto* list = arguments ? std::get_if<flutter::EncodableList>(arguments) : nullptr;
  if (!list || list->size() > multitap::tray::kMaxMenuDesktops) return std::nullopt;
  std::vector<multitap::tray::DesktopRow> rows;
  for (const auto& value : *list) {
    const auto* row = std::get_if<flutter::EncodableMap>(&value);
    const auto* id = row ? CredentialArgument(*row, "id") : nullptr;
    const auto* key = row ? CredentialArgument(*row, "key") : nullptr;
    const auto* name = row ? CredentialArgument(*row, "name") : nullptr;
    auto shown = name ? SessionWindowTitle(*name) : std::wstring();
    if (!id || id->empty() || id->size() > 128 || !key || key->empty() || key->size() > 512 || shown.empty())
      return std::nullopt;
    rows.push_back({*id, *key, std::move(shown)});
  }
  return rows;
}

void HandleCredentials(
    const flutter::MethodCall<flutter::EncodableValue>& call,
    std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result) {
  const multitap::HeldCalls::Span held(multitap::HeldCalls::kCredentials);
  const auto* arguments =
      std::get_if<flutter::EncodableMap>(call.arguments());
  if (!arguments) {
    result->Error("invalid_arguments", "A broker origin is required.");
    return;
  }
  const auto* origin = CredentialArgument(*arguments, "origin");
  if (!origin || !multitap::ClientTransportSyntaxValid(*origin)) {
    result->Error("invalid_arguments", "A valid broker origin is required.");
    return;
  }
  DWORD error = ERROR_SUCCESS;
  if (call.method_name() == "load") {
    std::optional<multitap::SavedCredential> credential;
    if (!multitap::ReadCredential(*origin,&credential,&error)) {
      result->Error("credential_read_failed", "Windows credential storage is unavailable.");
      return;
    }
    if (!credential) {
      result->Success();
      return;
    }
    result->Success(flutter::EncodableValue(flutter::EncodableMap{
        {flutter::EncodableValue("username"),
         flutter::EncodableValue(credential->username)},
        {flutter::EncodableValue("password"),
         flutter::EncodableValue(credential->password)}}));
    SecureZeroMemory(credential->password.data(), credential->password.size());
    return;
  }
  if (call.method_name() == "save") {
    const auto* username = CredentialArgument(*arguments, "username");
    const auto* password = CredentialArgument(*arguments, "password");
    if (!username || !password ||
        !multitap::SaveCredential(*origin, *username, *password, &error)) {
      result->Error("credential_write_failed", "Windows could not remember this password.");
      return;
    }
    result->Success();
    return;
  }
  if (call.method_name() == "delete") {
    if (!multitap::DeleteCredential(*origin, &error)) {
      result->Error("credential_delete_failed", "Windows could not remove the remembered password.");
      return;
    }
    result->Success();
    return;
  }
  result->NotImplemented();
}

}  // namespace

FlutterWindow::FlutterWindow(const flutter::DartProject& project,
                             bool allow_session_windows)
    : allow_session_windows_(allow_session_windows), project_(project) {}

FlutterWindow::FlutterWindow(const flutter::DartProject& project,
                             FlutterWindow* owner, std::string key,
                             flutter::EncodableValue payload)
    : allow_session_windows_(false), session_owner_(owner),
      session_key_(std::move(key)), session_payload_(std::move(payload)),
      project_(project) {
  waiting_for_launch_ = session_payload_.IsNull();
  // The native caption is protected even before the first Dart frame/handler.
  close_guard_.Update(false, true);
  ResolveThumbnail();
}

void FlutterWindow::ResolveThumbnail() {
  const FlutterWindow* owner = session_owner_;
  // The account key is a hash.
  const auto* launch = std::get_if<flutter::EncodableMap>(&session_payload_);
  if (const auto* name = launch ? CredentialArgument(*launch, "name") : nullptr) session_name_ = *name;
  const auto* account = launch ? CredentialArgument(*launch, "thumbnailKey") : nullptr;
  const auto* desktop = launch ? CredentialArgument(*launch, "desktopId") : nullptr;
  const auto* epoch=launch?CredentialArgument(*launch,"thumbnailEpoch"):nullptr;
  if (owner && owner->thumbnails_ && account && desktop && epoch && epoch->size()==32) {
    thumbnail_target_ = multitap::ThumbnailWriter::Resolve(*account, *desktop,{},*epoch);
    if (thumbnail_target_) thumbnails_ = owner->thumbnails_;
  }
}

FlutterWindow::~FlutterWindow() {
  Destroy();
  if (spare_) {
    spare_->session_owner_ = nullptr;
    spare_->Destroy();
  }
  for (auto& child : session_windows_) {
    child->session_owner_ = nullptr;
    child->Destroy();
  }
  Win32Window::Destroy();
}

multitap::relaunch::Product FlutterWindow::UpdateProduct() const {
  return host_settings_ ? multitap::relaunch::Product::HostSettings : multitap::relaunch::Product::Client;
}

std::string FlutterWindow::RunningUpdateVersion() const {
  if (host_settings_) {
    wchar_t path[32768]{};
    const DWORD length = GetModuleFileNameW(nullptr, path, 32768);
    if (!length || length >= 32768) return {};
    return multitap::relaunch::InstalledHostVersion(std::filesystem::path(path));
  }
  // FLUTTER_VERSION is "x.y.z+build", the value of this EXE's version resource.
  std::string version = FLUTTER_VERSION;
  const auto plus = version.find('+');
  if (plus != std::string::npos) version.resize(plus);
  return multitap::relaunch::ValidVersion(version) ? version : std::string();
}

void FlutterWindow::RestoreUpdatePlacement() {
  const multitap::relaunch::Store store;
  const auto record = store.Read(UpdateProduct());
  const auto now = multitap::relaunch::NowFileTime();
  if (!record || !multitap::relaunch::PlacementUsable(*record, now) ||
      !multitap::relaunch::PlacementSane(record->placement))
    return;
  // Only the version the installer itself relaunched: the new one after
  // success, the previous one after a failure.
  const auto decision = multitap::relaunch::Decide(*record, RunningUpdateVersion(), now);
  if (decision != multitap::relaunch::Decision::Updated && decision != multitap::relaunch::Decision::Failed) return;
  ApplyUpdatePlacement(record->placement, multitap::relaunch::ShowCommandFor(record->placement));
}

bool FlutterWindow::ApplyUpdatePlacement(const WINDOWPLACEMENT& placement, int show_command) {
  SetInitialPlacement(placement, show_command);
  // The one-shot frame callback can arrive before the update placement is
  // restored. That restoration hides the HWND while moving it; show
  // the saved placement now if the first frame has already arrived. A pending
  // first frame still owns its normal Show(), and retired authentication wins.
  if (!GetHandle() || !first_frame_completed_ ||
      !(session_owner_ ? session_owner_ : this)->CheckAuthenticationDeadline() ||
      authentication_retired_) return false;
#ifdef MULTITAP_SESSION_WINDOWS_QA
  // Exercise the same guard without exposing the isolated QA window.
  ++qa_update_reveal_requests_;
#else
  Show();
#endif
  return true;
}

bool FlutterWindow::HasSessionWindows() const {
  return (console_webviews_&&console_webviews_->Count()!=0) || session_window_opening_ || std::any_of(session_windows_.begin(), session_windows_.end(),
      [](const auto& child) {
        return child->GetHandle() != nullptr || child->flutter_controller_ || child->session_teardown_in_progress_;
      });
}

bool FlutterWindow::SessionKeyClosing(const std::string& key) const {
  return std::any_of(session_windows_.begin(), session_windows_.end(), [&](const auto& child) {
    return child->session_key_ == key && (child->session_teardown_in_progress_ ||
        (!child->GetHandle() && child->flutter_controller_));
  });
}

void FlutterWindow::CollectClosedSessionWindows() {
  session_windows_.erase(std::remove_if(session_windows_.begin(), session_windows_.end(),
      [](const auto& child) {
        return child->session_destroyed_ && !child->GetHandle() &&
            !child->flutter_controller_ && !child->session_teardown_in_progress_;
      }), session_windows_.end());
  if (spare_ && spare_->session_destroyed_ && !spare_->GetHandle() && !spare_->flutter_controller_ &&
      !spare_->session_teardown_in_progress_) spare_.reset();
}

std::unique_ptr<FlutterWindow> FlutterWindow::MakeSessionWindow(const std::string& key, const std::string& former,
                                                                const std::wstring& title, flutter::EncodableValue payload) {
  auto project = project_;
  project.set_dart_entrypoint_arguments({"--remote-session-window"});
  auto child = std::unique_ptr<FlutterWindow>(new FlutterWindow(project, this, key, std::move(payload)));
  if (!child->waiting_for_launch_) child->authentication_owner_ = authentication_owner_;
  child->SetQuitOnClose(false);
  child->SetMinimumSize(Size(640, 420));
  // Where its user left it, if that is still a place to see; otherwise over
  // the launcher, below.
  std::optional<RECT> left_at;
  if (const auto place = multitap::session_place::Carried(key, former)) {
    MONITORINFO monitor{sizeof(monitor)};
    const HMONITOR on = MonitorFromRect(&place->frame, MONITOR_DEFAULTTONULL);
    if (on && GetMonitorInfoW(on, &monitor))
      left_at = multitap::session_place::Frame(*place, monitor.rcWork, FlutterDesktopGetDpiForMonitor(on));
  }
  child->placed_by_user_ = left_at.has_value();
  if (!(left_at ? child->CreateAt(title, *left_at) : child->Create(title, Point(90, 70), Size(1280, 800))) ||
      !child->GetHandle()) return nullptr;
  CentreSessionWindow(*child);
  return child;
}

// Open over the launcher (on its monitor), not at a fixed screen corner.
// The child is still hidden; Flutter shows it after its first frame.
void FlutterWindow::CentreSessionWindow(FlutterWindow& child) {
  if (child.placed_by_user_ || IsIconic(GetHandle())) return;
  RECT owner{}, frame{}; MONITORINFO monitor{sizeof(monitor)};
  if (GetWindowRect(GetHandle(), &owner) && GetWindowRect(child.GetHandle(), &frame) &&
      GetMonitorInfoW(MonitorFromWindow(GetHandle(), MONITOR_DEFAULTTONEAREST), &monitor)) {
    if (const auto centered = multitap::centeredWindowFrame(owner, monitor.rcWork, frame.right - frame.left, frame.bottom - frame.top))
      SetWindowPos(child.GetHandle(), nullptr, centered->left, centered->top, centered->right - centered->left,
          centered->bottom - centered->top, SWP_NOZORDER | SWP_NOACTIVATE);
  }
}

bool FlutterWindow::SpareUsable() const {
  return spare_ && !spare_dropped_ && !spare_->session_destroyed_ && spare_->flutter_controller_ != nullptr;
}

bool FlutterWindow::PrepareSpare(const std::string& key, const std::string& former, const std::wstring& title) {
  if (spare_ || sessions_closing_ || session_window_opening_ || session_ending_ || quiet_exit_pending_ ||
      authentication_retired_ || (update_worker_ && update_worker_->Busy()) || OpenSessionWindowCount() >= 8) return false;
  // An open window of this desktop only comes to the front.
  for (const auto& child : session_windows_) if (child->session_key_ == key) return false;
  // Not on a PC that is short of memory: the window may never be opened.
  MEMORYSTATUSEX memory{sizeof(memory)};
  if (!GlobalMemoryStatusEx(&memory) || memory.dwMemoryLoad >= 92 || memory.ullAvailPhys < (700ull << 20)) return false;
  struct Opening { bool& flag; explicit Opening(bool& value) : flag(value) { flag = true; } ~Opening() { flag = false; } };
  Opening opening(session_window_opening_);
  spare_dropped_ = false;
  spare_ = MakeSessionWindow(key, former, title, flutter::EncodableValue());
  if (!spare_) return false;
  if (sessions_closing_ || authentication_retired_) { DropSpareSoon(); return false; }
  SetTimer(GetHandle(), kSpareWindowTimer, kSpareWindowMs, nullptr);
  return true;
}

void FlutterWindow::DropSpareSoon(UINT after) {
  if (!spare_ || !GetHandle()) return;
  spare_dropped_ = true;
  SetTimer(GetHandle(), kSpareWindowTimer, after, nullptr);
}

// Everything a window made for its own "open" had from the start.
void FlutterWindow::GiveLaunch(const std::string& owner, flutter::EncodableValue payload) {
  if (!waiting_for_launch_) return;
  authentication_owner_ = owner;
  session_payload_ = std::move(payload);
  waiting_for_launch_ = false;
  ResolveThumbnail();
  BindThumbnail();
  FocusChildContent();
  if (auto result = std::move(bootstrap_result_)) {
    session_bootstrapped_ = true;
    result->Success(session_payload_);
    session_payload_ = flutter::EncodableValue();
  }
  if (first_frame_completed_) ShowFirstFrame();
}

namespace {
// From this process's start to the first screen of its first window; -1 until then, and -2 for good where that
// window was minimized first: it draws nothing until it is restored, and that wait is the person's.
int64_t opened_ms = -1;
}  // namespace

void FlutterWindow::ShowFirstFrame() {
  if (!session_owner_ && opened_ms == -1) {
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const uint64_t at = (uint64_t(now.dwHighDateTime) << 32) | now.dwLowDateTime, made = multitap::earlier_ends::ProcessCreated(GetCurrentProcess());
    if (made && at >= made) opened_ms = static_cast<int64_t>((at - made) / 10000);
  }
  // On the screen since OnCreate; it may have been minimized or put away since.
  if (opening_.Remove()) return;
#ifndef MULTITAP_SESSION_WINDOWS_QA
  if((session_owner_?session_owner_:this)->CheckAuthenticationDeadline() && !authentication_retired_) this->Show();
#endif
}

FlutterWindow* FlutterWindow::visibility_owner_ = nullptr;

void FlutterWindow::UpdateSessionVisibility() {
  if (session_owner_ || updating_visibility_ || session_windows_.empty()) return;
  updating_visibility_ = true;
  std::vector<HWND> edge_to_edge;
  if (GetHandle() && IsZoomed(GetHandle())) edge_to_edge.push_back(GetHandle());
  for (const auto& child : session_windows_) {
    const HWND window = child->GetHandle();
    if (window && (child->presentation_.fullscreen() || IsZoomed(window))) edge_to_edge.push_back(window);
  }
  for (const auto& child : session_windows_) {
    if (!child->GetHandle() || !child->remote_media_ || child->session_teardown_in_progress_) continue;
    const bool hidden = multitap::SessionWindowHidden(child->GetHandle(), edge_to_edge);
    if (hidden == child->media_hidden_) continue;
    child->media_hidden_ = hidden;
    child->remote_media_->SetHidden(hidden);
  }
  updating_visibility_ = false;
}

// Another virtual desktop cloaks a window without moving it.
void CALLBACK FlutterWindow::CloakChanged(HWINEVENTHOOK, DWORD, HWND window, LONG object, LONG child, DWORD, DWORD) {
  DWORD process = 0;
  if (object != OBJID_WINDOW || child != CHILDID_SELF || !visibility_owner_ || !window ||
      !GetWindowThreadProcessId(window, &process) || process != GetCurrentProcessId()) return;
  visibility_owner_->UpdateSessionVisibility();
}

void FlutterWindow::DeliverSessionClose() {
  if (session_owner_ && session_ready_ && !session_close_reason_.empty() && sessions_channel_)
    sessions_channel_->InvokeMethod("closeRequested", std::make_unique<flutter::EncodableValue>(
        flutter::EncodableMap{{flutter::EncodableValue("reason"), flutter::EncodableValue(session_close_reason_)}}));
}

void FlutterWindow::RequestSessionWindowsClose(const std::string& reason, bool close_parent) {
  sessions_closing_ = true;
  sessions_close_reason_ = reason;
  close_parent_when_sessions_closed_ = close_parent;
  sessions_close_deadline_ = GetTickCount64() + 15000;
  if(console_webviews_)console_webviews_->CloseAll();
  DropSpareSoon();
  // Retain C++ child objects until the outer message pump has unwound. Sending
  // the request only posts work; no child window is synchronously destroyed.
  for (const auto& child : session_windows_) {
    if (!child->GetHandle()) continue;
    child->session_close_reason_ = reason;
    PostMessageW(child->GetHandle(), kSessionWindowClose, 0, 0);
  }
  SetTimer(GetHandle(), kSessionCloseTimer, 100, nullptr);
  PostMessageW(GetHandle(), kSessionWindowsChanged, 0, 0);
}

void FlutterWindow::CheckSessionWindowsClosed() {
  if (!sessions_closing_) return;
  // Closed windows hand their last frame to the writer; logout deletes the
  // account's pictures only after this resolves, so wait for those files too.
  if (!HasSessionWindows() && (!thumbnails_ || thumbnails_->Idle())) {
    KillTimer(GetHandle(), kSessionCloseTimer);
    sessions_closing_ = false;
    sessions_close_reason_.clear();
    const bool close_parent = close_parent_when_sessions_closed_;
    close_parent_when_sessions_closed_ = false;
    auto result = std::move(sessions_close_result_);
    if (result) result->Success(flutter::EncodableValue(true));
    if (close_for_update_) {
      // The update asked this app to close: every remote window has finished its cleanup.
      close_for_update_ = false;
      if (!session_owner_ && update_worker_ && update_worker_->Busy()) { ShowWindow(GetHandle(), SW_HIDE); if (!QuietExit()) DestroyWindow(GetHandle()); return; }
    }
    if (close_for_setup_) {
      // The installer or the uninstaller asked this app to close: every remote window has finished its cleanup.
      close_for_setup_ = false;
      if (!quiet_exit_pending_) { ShowWindow(GetHandle(), SW_HIDE); if (!QuietExit()) DestroyWindow(GetHandle()); }
      return;
    }
    if (close_parent && close_guard_.RequestClose()) PostMessageW(GetHandle(), WM_CLOSE, 0, 0);
  } else if (sessions_close_deadline_ && GetTickCount64() >= sessions_close_deadline_) {
    sessions_close_deadline_ = 0;
    const bool report = close_parent_when_sessions_closed_;
    close_parent_when_sessions_closed_ = false;
    auto result = std::move(sessions_close_result_);
    if (result) result->Error("session_close_pending", "Remote session cleanup is still pending.");
    // Keep observing and block new opens. Do not tear down a child whose host
    // cleanup has not completed just to make the dashboard close faster.
    if (report) MessageBoxW(GetHandle(),
        multitap::Tr(L"아직 연결을 끊고 있어요. 원격 창이 닫힌 뒤 다시 종료하세요.", L"Still disconnecting. Quit again after the remote windows close."),
        L"Multitap", MB_OK | MB_ICONINFORMATION);
  }
}

void FlutterWindow::ConfigureSessionWindows() {
  using V = flutter::EncodableValue;
  using M = flutter::EncodableMap;
  if (allow_session_windows_ && !session_owner_ && !visibility_owner_) {
    visibility_owner_ = this;
    // Out of context: delivered through this thread's message queue.
    cloak_hook_ = SetWinEventHook(EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED, nullptr, CloakChanged, 0, 0, WINEVENT_OUTOFCONTEXT);
  }
  sessions_channel_ = std::make_unique<flutter::MethodChannel<V>>(
      flutter_controller_->engine()->messenger(), "multitap/session-windows",
      &flutter::StandardMethodCodec::GetInstance());
  sessions_channel_->SetMethodCallHandler([this](const auto& call, auto result) {
    const multitap::HeldCalls::Span held(multitap::HeldCalls::kSessionWindows);
    if (call.method_name() == "bootstrap") {
      if (!session_owner_) { result->Success(); return; }
      if (session_bootstrapped_ || bootstrap_result_) { result->Error("already_bootstrapped", "Session bootstrap was already consumed."); return; }
      if (waiting_for_launch_) { bootstrap_result_ = std::move(result); return; }
      session_bootstrapped_ = true;
      result->Success(session_payload_);
      session_payload_ = V();
      return;
    }
    if (call.method_name() == "ready") {
      if (!session_owner_ || !session_bootstrapped_) { result->Error("not_session_window", "A native session window is required."); return; }
      session_ready_ = true;
      result->Success();
      if (!session_close_reason_.empty()) PostMessageW(GetHandle(), kSessionWindowClose, 0, 0);
      return;
    }
    if (call.method_name() == "log") {
      const auto* args = std::get_if<M>(call.arguments());
      if (!session_owner_ || !session_owner_->GetHandle() || !session_owner_->sessions_channel_) {
        result->Error("not_session_window", "A live session owner is required."); return;
      }
      if (!args) { result->Error("invalid_arguments", "A bounded log event is required."); return; }
      const auto encoded = flutter::StandardMessageCodec::GetInstance().EncodeMessage(V(*args));
      if (!encoded || encoded->size() > 4096) { result->Error("invalid_arguments", "Log event exceeds its limit."); return; }
      // Only the dashboard writes product logs. Dart validates the fixed event
      // and boolean/numeric fields before recording; this transport never logs
      // the launch payload, broker bearer, or arbitrary exception strings.
      session_owner_->sessions_channel_->InvokeMethod("log", std::make_unique<V>(*args));
      result->Success();
      return;
    }
    if (call.method_name() == "openConsoleInLauncher") {
      // A session window cannot open the Console WebView itself (it belongs to the
      // launcher and its sign-in); it asks the launcher, which opens it for this VM
      // after its own checks (a signed out or locked VM).
      const auto* args = std::get_if<M>(call.arguments());
      if (!session_owner_ || !session_owner_->GetHandle() || !session_owner_->sessions_channel_ ||
          session_owner_->authentication_retired_) {
        result->Error("not_session_window", "A live session owner is required."); return;
      }
      const auto* desktop = args ? CredentialArgument(*args, "desktopId") : nullptr;
      if (!desktop || desktop->empty() || desktop->size() > 128 ||
          !std::all_of(desktop->begin(), desktop->end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
          })) {
        result->Error("invalid_arguments", "A desktop id is required."); return;
      }
      session_owner_->sessions_channel_->InvokeMethod("consoleRequested", std::make_unique<V>(M{{V("desktopId"), V(*desktop)}}));
      result->Success(V(true));
      return;
    }
    if (call.method_name() == "displayMode") {
      // session-mode-v1: how its user left this remote window, for the
      // launcher's next ordinary connection. The desktop and the server are
      // the ones this window was opened for (its key), never a name its own
      // engine sends.
      const auto* args = std::get_if<M>(call.arguments());
      if (!session_owner_ || !session_bootstrapped_ || !session_owner_->GetHandle() ||
          !session_owner_->sessions_channel_ || session_owner_->authentication_retired_) {
        result->Error("not_session_window", "A live session owner is required."); return;
      }
      const auto* mode = args ? CredentialArgument(*args, "mode") : nullptr;
      const auto named = multitap::session_place::Named(session_key_);
      if (!mode || (*mode != "windowed" && *mode != "fullscreen" && *mode != "allMonitors") || !named) {
        result->Error("invalid_arguments", "A display mode is required."); return;
      }
      session_owner_->sessions_channel_->InvokeMethod("displayModeChanged", std::make_unique<V>(M{
          {V("origin"), V(std::string(named->first))}, {V("desktopId"), V(std::string(named->second))},
          {V("mode"), V(*mode)}}));
      result->Success();
      return;
    }
    if (call.method_name()=="humanActivity" || call.method_name()=="idleOff" || call.method_name()=="authenticationEnded") {
      const auto* args=std::get_if<M>(call.arguments());
      const auto* owner=args?CredentialArgument(*args,"owner"):nullptr;
      if(!args || args->size()!=(call.method_name()=="authenticationEnded"?2u:1u)) {result->Error("invalid_arguments","Exact authentication event required.");return;}
      if(!session_owner_ || !owner || *owner!=authentication_owner_ || authentication_retired_ ||
          !AuthenticationOwnerValid(*owner) || session_owner_->authentication_owner_!=*owner ||
          session_owner_->authentication_retired_) {result->Error("authentication_owner_changed","Authentication owner retired.");return;}
      if(call.method_name()=="humanActivity") {AuthenticationHuman();result->Success();return;}
      if(call.method_name()=="idleOff") {
        // idle-notice-v1: the launcher turns the auto sign-out off for this sign-in; its policy comes back to every window.
        session_owner_->sessions_channel_->InvokeMethod("authenticationEvent",std::make_unique<V>(M{{V("owner"),V(*owner)},{V("kind"),V("idleOff")}}));
        result->Success();return;
      }
      const auto* reason=CredentialArgument(*args,"reason");
      if(!reason || (*reason!="pc_login_replaced"&&*reason!="session_idle_timeout"&&*reason!="session_reauthentication_required")) {result->Error("invalid_arguments","Fixed authentication reason required.");return;}
      // Hide every video synchronously, before any Dart cleanup future runs.
      session_owner_->HideAuthentication();
      session_owner_->sessions_channel_->InvokeMethod("authenticationEvent",std::make_unique<V>(M{
        {V("owner"),V(*owner)},{V("kind"),V("terminal")},{V("reason"),V(*reason)}}));
      result->Success();return;
    }
    if (session_owner_ || !allow_session_windows_) {
      result->Error("not_dashboard", "Only the client dashboard manages session windows."); return;
    }
#ifdef MULTITAP_SESSION_WINDOWS_QA
    // Compiled solely into the isolated no-network QA executable.
    if (call.method_name() == "qaSnapshot") {
      int32_t windows = 0, engines = flutter_controller_ ? 1 : 0;
      int32_t retired = 0, frames = 0, show_eligible = 0;
      for (const auto& child : session_windows_) {
        if (child->GetHandle()) ++windows;
        if (child->flutter_controller_) ++engines;
        if (!child->GetHandle()) continue;
        if (child->authentication_retired_) ++retired;
        if (child->first_frame_completed_) ++frames;
        if (child->first_frame_completed_ && !child->authentication_retired_ &&
            !authentication_retired_ && child->authentication_owner_ == authentication_owner_)
          ++show_eligible;
      }
      PROCESS_MEMORY_COUNTERS_EX memory{sizeof(memory)};
      GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory));
      result->Success(V(M{{V("childWindows"), V(windows)}, {V("engineCount"), V(engines)},
          {V("processId"), V(static_cast<int64_t>(GetCurrentProcessId()))},
          {V("dashboardAlive"), V(GetHandle() && IsWindow(GetHandle()))},
          {V("closing"), V(sessions_closing_)}, {V("opening"), V(session_window_opening_)},
          {V("teardownChecks"), V(qa_teardown_checks_)},
          {V("teardownDrainChecks"), V(qa_teardown_drain_checks_)},
          {V("teardownFailures"), V(qa_teardown_failures_)},
          {V("parentFirstFrameCompleted"), V(first_frame_completed_)},
          {V("updateRevealRequests"), V(qa_update_reveal_requests_)},
          {V("childAuthenticationRetired"), V(retired)},
          {V("childFirstFrames"), V(frames)},
          {V("childShowEligible"), V(show_eligible)},
          {V("commitMb"), V(int64_t(memory.PrivateUsage >> 20))},
          {V("spareWindow"), V(spare_ != nullptr)},
          {V("spareWaiting"), V(spare_ && spare_->bootstrap_result_ != nullptr)},
          {V("spareFirstFrame"), V(spare_ && spare_->first_frame_completed_)},
          {V("focusOnDashboard"), V(GetFocus() != nullptr && GetAncestor(GetFocus(), GA_ROOT) == GetHandle())}}));
      return;
    }
    if (call.method_name() == "qaFocusDashboard") {
      SetFocus(GetHandle());
      result->Success(); return;
    }
    if (call.method_name() == "qaExpireSpare") {
      SetTimer(GetHandle(), kSpareWindowTimer, 10, nullptr);
      result->Success(); return;
    }
    if (call.method_name() == "qaRestoreUpdatePlacement") {
      WINDOWPLACEMENT placement{sizeof(WINDOWPLACEMENT)};
      if (!GetHandle() || !GetWindowPlacement(GetHandle(), &placement)) {
        result->Success(V(false)); return;
      }
      result->Success(V(ApplyUpdatePlacement(placement, SW_SHOWNORMAL)));
      return;
    }
#endif
    const auto* args = std::get_if<M>(call.arguments());
    if (!args) { result->Error("invalid_arguments", "Session window arguments are required."); return; }
    if(call.method_name()=="bindAuthentication") {
      const auto* owner=CredentialArgument(*args,"owner");
      const auto remaining=NoticeNumber(args,"idleRemainingMs");
      const auto remainingField=args->find(V("idleRemainingMs"));
      const bool disabled=remainingField==args->end() || std::holds_alternative<std::monostate>(remainingField->second);
      if(args->size()>(remainingField==args->end()?1u:2u) || (!disabled&&(!remaining||*remaining<0||*remaining>86400000)) || !owner || !AuthenticationOwnerValid(*owner) || session_window_opening_ || sessions_closing_ ||
          (OpenSessionWindowCount()>0 && authentication_owner_!=*owner) ||
          (console_webviews_ && console_webviews_->Count()>0 && authentication_owner_!=*owner)) {
        result->Error("authentication_owner_changed","Previous authentication windows must close.");return;}
      authentication_owner_=*owner;authentication_retired_=false;authentication_activity_tick_=0;
      if(!SetAuthenticationDeadline(disabled?std::nullopt:remaining)){result->Error("authentication_clock_unverified","Authentication clock unavailable.");return;}
      result->Success();return;
    }
    if(call.method_name()=="authenticationDeadline" || call.method_name()=="hideAuthentication" || call.method_name()=="retireAuthentication") {
      const auto* owner=CredentialArgument(*args,"owner");
      if(!owner || !AuthenticationOwnerValid(*owner) || *owner!=authentication_owner_) {result->Error("authentication_owner_changed","Authentication owner changed.");return;}
      if(call.method_name()=="authenticationDeadline") {
        if(!CheckAuthenticationDeadline()){result->Error("authentication_owner_changed","Authentication owner expired.");return;}
        const auto found=args->find(V("sessionAccess"));
        const auto* policy=found==args->end()?nullptr:std::get_if<M>(&found->second);
        const auto elapsed=NoticeNumber(args,"elapsedMs");
        const auto remaining=NoticeNumber(args,"remainingMs");
        const auto remainingField=args->find(V("remainingMs"));
        const auto enabledField=policy?policy->find(V("idleEnabled")):M::const_iterator{};
        const bool* enabled=policy&&enabledField!=policy->end()?std::get_if<bool>(&enabledField->second):nullptr;
        const bool disabled=remainingField!=args->end()&&std::holds_alternative<std::monostate>(remainingField->second);
        if(authentication_retired_ || args->size()!=4 || !policy || policy->size()!=7 || NoticeText(policy,"protocol")!="session-access-v1" || !enabled ||
            (*enabled?(!remaining||*remaining<0||*remaining>86400000):!disabled) ||
            !elapsed || *elapsed<0 || *elapsed>86400000) {result->Error("invalid_arguments","Bounded session policy required.");return;}
        if(!SetAuthenticationDeadline(*enabled?remaining:std::nullopt)){result->Error("authentication_clock_unverified","Authentication clock unavailable.");return;}
        for(const auto& child:session_windows_) if(child->authentication_owner_==*owner && !child->authentication_retired_ && child->sessions_channel_)
          child->sessions_channel_->InvokeMethod("authenticationEvent",std::make_unique<V>(M{{V("owner"),V(*owner)},{V("kind"),V("deadline")},{V("sessionAccess"),V(*policy)},{V("elapsedMs"),V(*elapsed)}}));
        result->Success();return;
      }
      if(args->size()!=1) {result->Error("invalid_arguments","Exact authentication owner required.");return;}
      HideAuthentication();
      if(call.method_name()=="hideAuthentication") {result->Success();return;}
      if(sessions_close_result_) {result->Error("session_close_busy","Session cleanup is already pending.");return;}
      sessions_close_result_=std::move(result);RequestSessionWindowsClose("session_expired",false);return;
    }
    if(call.method_name()=="thumbnailInvalidate"){
      const auto* key=CredentialArgument(*args,"key");const auto* desktop=CredentialArgument(*args,"desktopId");const auto* epoch=CredentialArgument(*args,"epoch");
      if(!key||!desktop||!epoch||epoch->size()!=32){result->Error("invalid_arguments","Thumbnail identity required.");return;}
      const auto target=multitap::ThumbnailWriter::Resolve(*key,*desktop,{},*epoch);
      if(!target){result->Success(V(false));return;}
      result->Success(V(!thumbnails_||thumbnails_->InvalidateTarget(*target)));return;
    }
#ifdef MULTITAP_SESSION_WINDOWS_QA
    if (call.method_name() == "qaRequestClose") {
      const auto* key = CredentialArgument(*args, "key");
      for (const auto& child : session_windows_) {
        if (key && child->session_key_ == *key && child->GetHandle()) {
          result->Success(V(PostMessageW(child->GetHandle(), WM_CLOSE, 0, 0) != FALSE)); return;
        }
      }
      result->Success(V(false)); return;
    }
#endif
    if (call.method_name() == "closeAll") {
      const auto* reason = CredentialArgument(*args, "reason");
      if (!reason || !SessionCloseReason(*reason)) { result->Error("invalid_arguments", "A supported close reason is required."); return; }
      if (sessions_close_result_) { result->Error("session_close_busy", "Session cleanup is already pending."); return; }
      sessions_close_result_ = std::move(result);
      RequestSessionWindowsClose(*reason, false);
      return;
    }
    if (call.method_name() == "front") {
      // Connecting to a desktop whose window is open and connected is no new
      // connection: the window comes forward. Any other is the launcher's.
      const auto* key = CredentialArgument(*args, "key");
      auto* const open = key ? OpenSessionWindow(*key) : nullptr;
      const bool stands = open && open->SwitchTarget() && !open->session_over_ &&
          open->authentication_owner_ == authentication_owner_ && CheckAuthenticationDeadline();
      if (stands) LeadTo(open);
      result->Success(V(stands)); return;
    }
    if (call.method_name() == "prepare") {
      const auto* key = CredentialArgument(*args, "key");
      const auto* title = CredentialArgument(*args, "title");
      const auto wide_title = title ? SessionWindowTitle(*title) : std::wstring();
      if (!key || key->empty() || key->size() > 512 || key->find('\0') != std::string::npos || wide_title.empty()) {
        result->Error("invalid_arguments", "A bounded key and title are required."); return;
      }
      bool prepared = false;
      try { prepared = PrepareSpare(*key, FormerKey(*args), wide_title); } catch (...) { DropSpareSoon(); }
      result->Success(V(prepared)); return;
    }
    if (call.method_name() == "discardPrepared") {
      // After the question has left the screen: an engine takes a moment to end.
      DropSpareSoon(400);
      result->Success(); return;
    }
    if (call.method_name() != "open") { result->NotImplemented(); return; }
    if (sessions_closing_ || session_window_opening_ || (update_worker_ && update_worker_->Busy())) {
      result->Error("session_window_busy", "A session window or product update is being prepared."); return;
    }
    const auto* key = CredentialArgument(*args, "key");
    const auto* title = CredentialArgument(*args, "title");
    const auto payload = args->find(V("payload"));
    const auto* launch_payload = payload == args->end() ? nullptr : std::get_if<M>(&payload->second);
    const auto wide_title = title ? SessionWindowTitle(*title) : std::wstring();
    if (!key || key->empty() || key->size() > 512 || key->find('\0') != std::string::npos ||
        wide_title.empty() || !launch_payload) {
      result->Error("invalid_arguments", "A bounded key, title and session payload are required."); return;
    }
    const auto* launch_origin=CredentialArgument(*launch_payload,"origin");
    const auto* launch_owner=CredentialArgument(*launch_payload,"authenticationOwner");
    if(!authentication_owner_.empty() && (authentication_retired_ || !launch_owner || *launch_owner!=authentication_owner_)) {
      result->Error("authentication_owner_changed","Authentication owner changed.");return;
    }
    const auto* launch_consent=CredentialArgument(*launch_payload,"httpConsentOrigin");
    if (!launch_origin || !multitap::ClientLaunchTransportAllowed(*launch_origin,
        launch_consent ? *launch_consent : std::string(),
        launch_origin->rfind("http://",0)==0 ? multitap::ReadClientTransportSettings() : std::nullopt)) {
      result->Error("invalid_arguments", "The remote window needs the saved broker transport consent."); return;
    }
    if (SessionKeyClosing(*key)) {
      result->Error("session_window_busy", "The previous session window is still closing."); return;
    }
    for (const auto& child : session_windows_) {
      if (child->session_key_ != *key) continue;
      if (!child->GetHandle()) continue;
      if (child->authentication_retired_ || child->authentication_owner_ != authentication_owner_ ||
          !CheckAuthenticationDeadline()) {
        result->Error("authentication_owner_changed", "Authentication owner retired."); return;
      }
      // The user asked for a connection: a window whose own is over starts it again.
      LeadTo(child.get(), true);
      result->Success(V(M{{V("opened"), V(false)}})); return;
    }
    const auto encoded = flutter::StandardMessageCodec::GetInstance().EncodeMessage(payload->second);
    if (!encoded || encoded->size() > 128 * 1024) { result->Error("invalid_arguments", "Session payload exceeds its limit."); return; }
    const auto count = std::count_if(session_windows_.begin(), session_windows_.end(),
        [](const auto& child) { return child->GetHandle() != nullptr; });
    if (count >= 8) { result->Error("session_window_limit", "Close a session window before opening another."); return; }
    // Engine creation may pump messages. A global close must continue waiting
    // until this pending child is either owned by the registry or rolled back.
    struct Opening { bool& flag; explicit Opening(bool& value) : flag(value) { flag = true; } ~Opening() { flag = false; } };
    try {
      Opening opening(session_window_opening_);
      std::unique_ptr<FlutterWindow> child;
      const bool prepared = SpareUsable() && spare_->session_key_ == *key;
      if (prepared) {
        KillTimer(GetHandle(), kSpareWindowTimer);
        child = std::move(spare_);
        SetWindowTextW(child->GetHandle(), wide_title.c_str());
        CentreSessionWindow(*child);
      } else {
        DropSpareSoon();
        child = MakeSessionWindow(*key, FormerKey(*args), wide_title, payload->second);
      }
      if (!child) {
        result->Error("session_window_failed", "The remote session window could not be created."); return;
      }
      if (sessions_closing_) {
        child->session_close_reason_ = sessions_close_reason_;
        PostMessageW(child->GetHandle(), kSessionWindowClose, 0, 0);
      }
      session_windows_.push_back(std::move(child));
      if (prepared) session_windows_.back()->GiveLaunch(authentication_owner_, payload->second);
      UpdateTrayTooltip();
      result->Success(V(M{{V("opened"), V(true)}}));
    } catch (...) {
      result->Error("session_window_failed", "The remote session window could not be created.");
    }
  });
}

void FlutterWindow::OpenAtOnce() {
  // The caption and the picture in the colours the app is about to have.
  SetDarkAppearance(multitap::ReadDarkAppearance());
  // After an update the installer relaunched: reopen where the window was.
  RestoreUpdatePlacement();
  // Without the picture the window stays hidden until its first frame.
  if (!opening_.Show(GetHandle(), dark_appearance(), IDI_APP_ICON)) return;
  Show();
  opening_.Fit();
  opening_.Paint();
}

bool FlutterWindow::OnCreate() {
  if (!Win32Window::OnCreate()) {
    return false;
  }

#if !defined(MULTITAP_WINDOW_LAYOUT_QA) && !defined(MULTITAP_SESSION_WINDOWS_QA)
  if (!session_owner_) OpenAtOnce();
#endif

  RECT frame = GetClientArea();

  // The size here must match the window dimensions to avoid unnecessary surface
  // creation / destruction in the startup path.
  flutter_controller_ = std::make_unique<flutter::FlutterViewController>(
      frame.right - frame.left, frame.bottom - frame.top, project_);
  // Ensure that basic setup of the controller was successful.
  if (!flutter_controller_->engine() || !flutter_controller_->view()) {
    return false;
  }
  RegisterPlugins(flutter_controller_->engine());
  if (allow_session_windows_ && !session_owner_)
    thumbnails_ = std::make_shared<multitap::ThumbnailWriter>(GetHandle());
  ConfigureSessionWindows();
  ConfigureTray();
  credential_channel_ =
      std::make_unique<flutter::MethodChannel<flutter::EncodableValue>>(
          flutter_controller_->engine()->messenger(), "multitap/credentials",
          &flutter::StandardMethodCodec::GetInstance());
  credential_channel_->SetMethodCallHandler(HandleCredentials);
  if (session_owner_) credential_channel_->SetMethodCallHandler([](const auto&, auto result) {
    result->Error("not_dashboard", "Saved credentials are available only to the dashboard.");
  });
  clipboard_worker_ = std::make_unique<multitap::ClientClipboardChannel>(GetHandle());
  clipboard_channel_ = std::make_unique<flutter::MethodChannel<flutter::EncodableValue>>(
      flutter_controller_->engine()->messenger(), "multitap/clipboard",
      &flutter::StandardMethodCodec::GetInstance());
  clipboard_channel_->SetMethodCallHandler([this](const auto& call, auto result) {
    const multitap::HeldCalls::Span held(multitap::HeldCalls::kClipboard);
    if(call.method_name()=="watch") {
      using V=flutter::EncodableValue;using M=flutter::EncodableMap;
      const auto* args=std::get_if<M>(call.arguments());
      if(!args){result->Error("invalid_arguments","Clipboard watch arguments required.");return;}
      const auto owner=args->find(V("owner")),enabled=args->find(V("enabled"));
      const auto* ownerValue=owner==args->end()?nullptr:std::get_if<std::string>(&owner->second);
      const auto* enabledValue=enabled==args->end()?nullptr:std::get_if<bool>(&enabled->second);
      if(!ownerValue||!enabledValue){result->Error("invalid_arguments","Clipboard watch owner and state required.");return;}
      try {const auto sequence=clipboard_worker_->Watch(*ownerValue,*enabledValue);
        M reply{{V("sequence"),V(int64_t(sequence))}};if(*enabledValue)reply[V("own")]=V(clipboard_worker_->WatchFoundOwn());
        result->Success(V(std::move(reply)));}
      catch(...){result->Error("clipboard_not_active","Clipboard observation requires the foreground session.");}
      return;
    }
    clipboard_worker_->Enqueue(call, std::move(result));
  });
  drive_worker_ = std::make_unique<multitap::ClientDriveChannel>(GetHandle());
  drive_channel_ = std::make_unique<flutter::MethodChannel<flutter::EncodableValue>>(
      flutter_controller_->engine()->messenger(), "multitap/drive",
      &flutter::StandardMethodCodec::GetInstance());
  drive_channel_->SetMethodCallHandler([this](const auto& call, auto result) {
    const multitap::HeldCalls::Span held(multitap::HeldCalls::kDrive);
    if (drive_worker_) drive_worker_->Handle(call, std::move(result));
    else result->Error("drive_unavailable", "The window is closing.");
  });
  // usb-v1: capture of this PC's USB devices (UsbDk), only used by a session.
  usb_worker_ = std::make_unique<multitap::UsbCaptureChannel>(GetHandle());
  usb_channel_ = std::make_unique<flutter::MethodChannel<flutter::EncodableValue>>(
      flutter_controller_->engine()->messenger(), "multitap/usb",
      &flutter::StandardMethodCodec::GetInstance());
  usb_channel_->SetMethodCallHandler([this](const auto& call, auto result) {
    const multitap::HeldCalls::Span held(multitap::HeldCalls::kUsb);
    if (usb_worker_) usb_worker_->Enqueue(call, std::move(result));
    else result->Error("usb_capture_failed", "USB capture is not available.");
  });
  usb_worker_->SetGone([this](int64_t handle) {
    if (usb_channel_) usb_channel_->InvokeMethod("gone", std::make_unique<flutter::EncodableValue>(flutter::EncodableMap{
        {flutter::EncodableValue("handle"), flutter::EncodableValue(handle)}}));
  });
  usb_worker_->SetChanged([this] {
    if (usb_channel_) usb_channel_->InvokeMethod("devices_changed", std::make_unique<flutter::EncodableValue>());
  });
  usb_worker_->SetHandOver([this](const std::string& id, const std::string& window) {
    if (usb_channel_) usb_channel_->InvokeMethod("hand_over", std::make_unique<flutter::EncodableValue>(flutter::EncodableMap{
        {flutter::EncodableValue("id"), flutter::EncodableValue(id)}, {flutter::EncodableValue("window"), flutter::EncodableValue(window)}}));
  });
  clipboard_worker_->SetChanged([this](const std::string& owner,DWORD sequence) {
    if(clipboard_channel_)clipboard_channel_->InvokeMethod("changed",std::make_unique<flutter::EncodableValue>(flutter::EncodableMap{
      {flutter::EncodableValue("owner"),flutter::EncodableValue(owner)},
      {flutter::EncodableValue("sequence"),flutter::EncodableValue(int64_t(sequence))}}));
  });
  // Paste-pull: an Explorer paste of the peer's offered files (virtual files on this PC's clipboard) asks the session for bytes. The
  // clipboard thread posts pull_message; the events are handed to Dart here, on the platform thread.
  clipboard_worker_->SetPullHandler([this](const multitap::PullEvent& event) {
    if(!clipboard_channel_)return;
    using V=flutter::EncodableValue;
    clipboard_channel_->InvokeMethod("pull",std::make_unique<V>(flutter::EncodableMap{
      {V("kind"),V(event.kind)},{V("rangeId"),V(int64_t(event.rangeId))},{V("offerId"),V(event.offerId)},{V("reason"),V(event.reason)},
      {V("index"),V(int64_t(event.index))},{V("offset"),V(int64_t(event.offset))},{V("end"),V(int64_t(event.end))},{V("relayed"),V(event.relayed)}}));
  });
  // The transfer card (a small always-on-top window while this window is in the background) and this window's
  // taskbar progress. Updates use an explicit per-transfer lease, never an implicit claim.
  transfer_notice_channel_ = std::make_unique<flutter::MethodChannel<flutter::EncodableValue>>(
      flutter_controller_->engine()->messenger(), "multitap/transfer-notice",
      &flutter::StandardMethodCodec::GetInstance());
  transfer_notice_alive_=std::make_shared<std::atomic_bool>(true);
  transfer_notice_observer_=multitap::TransferNotice::Shared().Observe(GetHandle(),
    [this,weak=std::weak_ptr<std::atomic_bool>(transfer_notice_alive_)](const multitap::NoticeSurfaceStamp& proof){
      const auto alive=weak.lock();if(!alive||!alive->load()||!transfer_notice_channel_)return;
      transfer_notice_channel_->InvokeMethod("surface",std::make_unique<NoticeValue>(NoticeSurfacePacket(proof)));
    });
  transfer_notice_channel_->SetMethodCallHandler([this](const auto& call, auto result) {
    const multitap::HeldCalls::Span held(multitap::HeldCalls::kNotice);
    using V=flutter::EncodableValue;using M=flutter::EncodableMap;
    const auto* args=std::get_if<M>(call.arguments());
    const auto text=[&](const char* key)->std::wstring{
      if(!args)return {};const auto found=args->find(V(key));
      const auto* value=found==args->end()?nullptr:std::get_if<std::string>(&found->second);
      if(!value||value->empty())return {};
      const int size=MultiByteToWideChar(CP_UTF8,0,value->data(),int(value->size()),nullptr,0);
      std::wstring wide(size_t(size>0?size:0),L'\0');
      if(size>0)MultiByteToWideChar(CP_UTF8,0,value->data(),int(value->size()),wide.data(),size);
      return wide;
    };
    const auto number=[&](const char* key,int fallback)->int{
      if(!args)return fallback;const auto found=args->find(V(key));
      if(found==args->end())return fallback;
      if(const auto* i=std::get_if<int32_t>(&found->second))return int(*i);
      if(const auto* l=std::get_if<int64_t>(&found->second))return int(*l);
      return fallback;
    };
    const auto flag=[&](const char* key,bool fallback)->bool{
      if(!args)return fallback;const auto found=args->find(V(key));
      const auto* value=found==args->end()?nullptr:std::get_if<bool>(&found->second);
      return value?*value:fallback;
    };
    const auto percent=[&]()->std::optional<int64_t>{
      if(!args)return std::nullopt;const auto found=args->find(V("percent"));
      if(found==args->end())return std::nullopt;
      if(const auto* i=std::get_if<int32_t>(&found->second))return int64_t(*i);
      if(const auto* l=std::get_if<int64_t>(&found->second))return *l;
      return std::nullopt;
    };
    auto& notice=multitap::TransferNotice::Shared();
    const HWND window=GetHandle();
    const auto generation=NoticeNumber(args,"generation");
    multitap::NoticeIdentity identity{reinterpret_cast<std::uintptr_t>(window),NoticeText(args,"owner"),
      NoticeText(args,"lease"),generation&&*generation>=0&&*generation<=INT_MAX?int(*generation):-1};
    const auto respond=[&](const multitap::NoticeReply& reply) {
      // A rejected old request must never receive the newer owner's identity.
      auto state=reply.state;if(!reply.accepted){state={};state.identity=identity;state.revision=1;}
      auto packet=NoticePacket(state,reply.accepted);
      if(call.method_name()=="acquire"){
        for(const auto& field:NoticeSurfacePacket(notice.Surface()))packet[field.first]=field.second;
      }
      result->Success(V(std::move(packet)));
    };
    if(call.method_name()=="surfaceStatus"){result->Success(V(NoticeSurfacePacket(notice.SurfaceStatus())));return;}
    if(call.method_name()=="acquire") {
      if(!notice.Observes(window,transfer_notice_observer_)){respond({});return;}
      const std::weak_ptr<std::atomic_bool> weak=transfer_notice_alive_;
      const auto send=[this,weak](const char* method,const multitap::NoticeStamp& state,bool accepted) {
        const auto alive=weak.lock();if(!alive||!alive->load()||!transfer_notice_channel_)return;
        transfer_notice_channel_->InvokeMethod(method,std::make_unique<V>(NoticePacket(state,accepted)));
      };
      multitap::TransferNoticeCallbacks callbacks;
      callbacks.presentation=[send](const auto& state,bool accepted){send("presentation",state,accepted);};
      callbacks.cancel=[send](const auto& state){send("cancel",state,true);};
      callbacks.close=[send](const auto& state){send("close",state,true);};
      callbacks.open=[send](const auto& state){send("open",state,true);};
      callbacks.prepare=[this,weak](const multitap::NoticeStamp& state,std::function<void(bool)> ready) {
        const auto alive=weak.lock();if(!alive||!alive->load()||!transfer_notice_channel_){ready(false);return;}
        const auto used=std::make_shared<std::atomic_bool>(false);
        const auto finish=[ready=std::move(ready),used](bool prepared){if(used->exchange(true))return;ready(prepared);};
        auto packet=NoticePacket(state,true);packet[V("requiresFrame")]=V(state.requiresFrame);
        transfer_notice_channel_->InvokeMethod("prepare",std::make_unique<V>(std::move(packet)),
          std::make_unique<flutter::MethodResultFunctions<V>>(
            [state,finish](const V* reply){finish(NoticePrepared(reply,state));},
            [finish](const std::string&,const std::string&,const V*){finish(false);},
            [finish]{finish(false);}));
      };
      respond(notice.Acquire(window,identity.owner,identity.generation,std::move(callbacks)));return;
    }
    if(!multitap::NoticeOpaque(identity.owner)||!multitap::NoticeOpaque(identity.lease)||identity.generation<0){respond({});return;}
    if(call.method_name()=="update") {
      multitap::TransferNoticeContent content;
      const int kind=number("kind",0);
      using Kind=multitap::TransferNoticeContent::Kind;
      content.kind=kind==1?Kind::done:kind==2?Kind::failed:kind==3?Kind::cancelled:Kind::running;
      content.title=text("title");content.name=text("name");content.detail=text("detail");content.message=text("message");
      content.subtitle=text("subtitle");content.trailing=text("trailing");content.hint=text("hint");
      if(args){
        // 자세히: label, value, label, value... (at most a few rows).
        const auto found=args->find(V("details"));
        const auto* list=found==args->end()?nullptr:std::get_if<flutter::EncodableList>(&found->second);
        if(list)for(size_t i=0;i+1<list->size()&&content.details.size()<6;i+=2){
          const auto* label=std::get_if<std::string>(&(*list)[i]);const auto* value=std::get_if<std::string>(&(*list)[i+1]);
          if(label&&value)content.details.push_back({NoticeWide(*label),NoticeWide(*value)});
        }
      }
      content.percent=multitap::DecodeNoticePercent(percent());content.dark=flag("dark",true);
      content.sending=flag("sending",false);content.folder=flag("folder",false);content.openable=flag("openable",false);
      content.cancellable=flag("cancellable",true);content.cancelling=flag("cancelling",false);content.generation=identity.generation;
      respond(notice.Update(identity,content));return;
    }
    if(call.method_name()=="hide"){respond(notice.Hide(identity));return;}
    if(call.method_name()=="taskbar") {
      const auto mode=text("mode");
      respond(notice.SetTaskbar(identity,mode==L"normal"?multitap::TaskbarMode::normal:mode==L"indeterminate"?multitap::TaskbarMode::indeterminate:mode==L"error"?multitap::TaskbarMode::error:multitap::TaskbarMode::none,number("percent",0)));return;
    }
    result->NotImplemented();
  });
  paste_target_worker_ = std::make_unique<multitap::PasteTargetChannel>(GetHandle());
  paste_target_channel_ = std::make_unique<flutter::MethodChannel<flutter::EncodableValue>>(
      flutter_controller_->engine()->messenger(), "multitap/paste-target",
      &flutter::StandardMethodCodec::GetInstance());
  paste_target_channel_->SetMethodCallHandler([this](const auto& call, auto result) {
    const multitap::HeldCalls::Span held(multitap::HeldCalls::kPaste);
    if (paste_target_worker_) paste_target_worker_->Handle(call, std::move(result));
    else result->Success(flutter::EncodableValue());
  });
  ConfigureFileDrop();
  // print-v1: print or save what the VM printed (client_print.h).
  print_worker_ = std::make_unique<multitap::ClientPrintChannel>(GetHandle());
  print_channel_ = std::make_unique<flutter::MethodChannel<flutter::EncodableValue>>(
      flutter_controller_->engine()->messenger(), "multitap/print",
      &flutter::StandardMethodCodec::GetInstance());
  print_channel_->SetMethodCallHandler([this](const auto& call, auto result) {
    const multitap::HeldCalls::Span held(multitap::HeldCalls::kPrint);
    if (print_worker_) print_worker_->Handle(call, std::move(result));
    else result->Error("print_unavailable", "Printing is unavailable.");
  });
  remote_registrar_ = std::make_unique<flutter::PluginRegistrarWindows>(
      flutter_controller_->engine()->GetRegistrarForPlugin("MultitapRemoteEngine"));
  // The adapter Flutter renders this window on: hardware decoding and GPU
  // presentation (shared textures) use exactly this one, so frames do not cross
  // adapters. A separate remote window on another GPU decides on its own.
  Microsoft::WRL::ComPtr<IDXGIAdapter> render_adapter;
  // decode-path-v1: which adapter that is, for this PC's own memory of the decode path that
  // suits it (lib/data/decode_path_choice.dart). It is kept on this PC only: no diagnostics
  // field carries it (render_environment.h).
  std::string render_adapter_id;
  {
    IDXGIAdapter* adapter = nullptr;
    if (remote_registrar_->GetGraphicsAdapter(&adapter) && adapter) {
      render_environment_ = multitap::InspectRenderAdapter(adapter);
      DXGI_ADAPTER_DESC described{};
      if (SUCCEEDED(adapter->GetDesc(&described))) { char text[32]; std::snprintf(text, sizeof(text), "%04x:%04x", described.VendorId & 0xffffu, described.DeviceId & 0xffffu); render_adapter_id = text; }
      render_adapter.Attach(adapter);
    }
  }
  remote_media_ = std::make_unique<multitap::RemoteMediaSession>(remote_registrar_->texture_registrar(), multitap::RemoteMediaSession::FrameNotification{}, render_adapter);
  udp_media_ = std::make_unique<multitap::UdpMediaChannel>(flutter_controller_->engine()->messenger(), [this](const multitap::udp::TrackBinding& binding){return remote_media_?remote_media_->TrackPathGate(binding):nullptr;});
  remote_media_->UsePathGate(udp_media_->gate());
  direct_picture_ = std::make_shared<multitap::DirectPicture>();
  // (An engine may end after this window: it holds nothing of it.)
  remote_media_->OnEngineRetires([direct = std::weak_ptr<multitap::DirectPicture>(direct_picture_)] { if (const auto picture = direct.lock()) picture->Leave(); });
  BindThumbnail();
  remote_input_ = std::make_unique<multitap::RemoteInput>([this](flutter::EncodableMap event) {
    if(NoticeText(&event,"type")=="input" &&
        (NoticeText(&event,"event")=="key" || NoticeText(&event,"event")=="text")) AuthenticationHuman();
    if(authentication_retired_ && NoticeText(&event,"type")=="input")return;
    if(NoticeText(&event,"type")=="capture.released")relative_mouse_.End("focus");
    const auto lease=remote_media_?remote_media_->Lease():0;
    if (remote_sink_ && lease > 0) {
      event[flutter::EncodableValue("lease")] = flutter::EncodableValue(lease);
      remote_sink_->Success(flutter::EncodableValue(std::move(event)));
    }
  });
  // cursor-v1: presents only while keyboard capture is active, over the
  // picture whose Flutter cursor is `none` (cursor_presenter.h).
  cursor_presenter_ = std::make_unique<multitap::CursorPresenter>(
      [this] { return remote_input_ && remote_input_->captured(); });
  cursor_presenter_->Attach(flutter_controller_->view()->GetNativeWindow());
  // cursor-echo-v1: a pinned 게임 마우스 pointer stands on each echoed VM position.
  cursor_presenter_->SetPin([this](POINT screen) { return relative_mouse_.Pin(screen); });
  // cursor-compose-v1: no cursor of ours while the VM's is in the video.
  cursor_presenter_->SetConceal([this] { return relative_mouse_.concealed(); });
  remote_events_ = std::make_unique<flutter::EventChannel<flutter::EncodableValue>>(
      flutter_controller_->engine()->messenger(), "multitap/remote/input",
      &flutter::StandardMethodCodec::GetInstance());
  remote_events_->SetStreamHandler(std::make_unique<flutter::StreamHandlerFunctions<flutter::EncodableValue>>(
      [this](const auto*, auto sink) -> std::unique_ptr<flutter::StreamHandlerError<flutter::EncodableValue>> {
        remote_sink_ = std::move(sink); return nullptr;
      }, [this](const auto*) -> std::unique_ptr<flutter::StreamHandlerError<flutter::EncodableValue>> {
        remote_input_->Capture(nullptr, false); remote_sink_.reset(); return nullptr;
      }));
  remote_channel_ = std::make_unique<flutter::MethodChannel<flutter::EncodableValue>>(
      flutter_controller_->engine()->messenger(), "multitap/remote",
      &flutter::StandardMethodCodec::GetInstance());
  stream_size_queries_=std::make_unique<multitap::StreamSizeQueryChannel>(GetHandle());
  remote_channel_->SetMethodCallHandler([this,render_adapter,render_adapter_id](const auto& call, auto result) {
    using V=flutter::EncodableValue;
    const multitap::HeldCalls::Span held(multitap::HeldCalls::Media(call.method_name()));
    // decode-path-v1: null when Flutter's adapter could not be read.
    // gpu-prepare-v1: whether a start that uses the graphics card finds it ready (gpu_prepare.h).
    if (call.method_name() == "gpuPrepared") { result->Success(V(remote_media_->GpuPrepared())); return; }
    // direct-present-v1: whatever stream it is, Flutter shows it again; true once that is so. A start asks for it first.
    if (call.method_name() == "directBack") { if (direct_picture_) direct_picture_->Leave(); result->Success(V(!direct_picture_ || direct_picture_->away())); return; }
    if (call.method_name() == "renderAdapter") { if (render_adapter_id.empty()) result->Success(); else result->Success(V(render_adapter_id)); return; }
    // Compatibility tuple is ABI-only, never a decoder-supported rectangle.
    // stream-size-v2 clients must validate their actual encoded shape(s).
    if (call.method_name() == "decoderLimits") {
      result->Success(V(flutter::EncodableMap{{V("maxWidth"), V(int64_t(multitap::kMaximumVideoWidth))}, {V("maxHeight"), V(int64_t(multitap::kMaximumVideoHeight))}, {V("maxPixels"), V(int64_t(multitap::kMaximumVideoPixels))}, {V("maxPixelRate"), V(0)}, {V("exactValidation"),V("validateStreamSize")},{V("limitsKind"),V("abi-only")}}));
      return;
    }
    const auto* args = std::get_if<flutter::EncodableMap>(call.arguments());
    if (!args) { result->Error("invalid_arguments", "Remote engine arguments required."); return; }
    if(call.method_name()=="validateStreamSize"){
      int64_t schema=0;
      const auto* hardwareField=multitap::MediaField(*args,"hardware");const auto* hardware=hardwareField?std::get_if<bool>(hardwareField):nullptr;
      const auto* tracksField=multitap::MediaField(*args,"tracks");const auto* tracks=tracksField?std::get_if<flutter::EncodableList>(tracksField):nullptr;
      if(!multitap::MediaInteger(multitap::MediaField(*args,"schema"),schema)||schema!=1||!hardware||!tracks||tracks->empty()||tracks->size()>2){result->Error("invalid_arguments","Exact stream-size candidate required.");return;}
      std::array<multitap::StreamSize,2> shapes{};
      for(size_t i=0;i<tracks->size();++i){
        const auto* shape=std::get_if<flutter::EncodableMap>(&(*tracks)[i]);int64_t width=0,height=0,fps=0;
        if(!shape||!multitap::MediaInteger(multitap::MediaField(*shape,"width"),width)||!multitap::MediaInteger(multitap::MediaField(*shape,"height"),height)||!multitap::MediaInteger(multitap::MediaField(*shape,"fps"),fps)||width<1||height<1||fps<1||uint64_t(width)>UINT32_MAX||uint64_t(height)>UINT32_MAX||uint64_t(fps)>UINT32_MAX){result->Error("invalid_arguments","Exact stream-size candidate required.");return;}
        shapes[i]={uint32_t(width),uint32_t(height),uint32_t(fps)};
        const auto* sw=multitap::MediaField(*shape,"sourceWidth");const auto* sh=multitap::MediaField(*shape,"sourceHeight");
        if(sw||sh){int64_t sourceWidth=0,sourceHeight=0;if(!sw||!sh||!multitap::MediaInteger(sw,sourceWidth)||!multitap::MediaInteger(sh,sourceHeight)||sourceWidth<1||sourceHeight<1||uint64_t(sourceWidth)>UINT32_MAX||uint64_t(sourceHeight)>UINT32_MAX){result->Error("invalid_arguments","Workspace geometry required.");return;}shapes[i].sourceWidth=uint32_t(sourceWidth);shapes[i].sourceHeight=uint32_t(sourceHeight);}
      }
      if(!stream_size_queries_){result->Error("session_replaced","Decoder query observer retired.");return;}
      multitap::StreamSizeQueryChannel::Request request;request.shapes=shapes;request.count=tracks->size();request.hardware=*hardware;request.render=render_adapter;
      stream_size_queries_->Submit(std::move(request),std::move(result));return;
    }
    // decoder-prestart-v1: a session waiting for its stream info starts its CPU
    // decoder(s) now (RemoteMediaSession::Prepare); not tied to a media lease.
    if(call.method_name()=="prepareDecoder"){
      int64_t width=0,height=0,fps=0,outputs=0;
      if(!multitap::MediaInteger(multitap::MediaField(*args,"width"),width)||!multitap::MediaInteger(multitap::MediaField(*args,"height"),height)||
         !multitap::MediaInteger(multitap::MediaField(*args,"fps"),fps)||!multitap::MediaInteger(multitap::MediaField(*args,"outputs"),outputs)||
         width<1||height<1||uint64_t(width)>UINT32_MAX||uint64_t(height)>UINT32_MAX||!multitap::ValidVideoSize(uint32_t(width),uint32_t(height))||fps<1||fps>240||outputs<1||outputs>2){
        result->Error("invalid_arguments","Expected stream size, frame rate and output count required.");return;
      }
      const auto* hardwareField=multitap::MediaField(*args,"hardwareDecode");const auto* hardware=hardwareField?std::get_if<bool>(hardwareField):nullptr;
      if(hardwareField&&!hardware){result->Error("invalid_arguments","Hardware decoding flag must be boolean.");return;}
      remote_media_->Prepare(uint32_t(width),uint32_t(height),uint32_t(fps),size_t(outputs),hardware&&*hardware);result->Success();return;
    }
    int64_t lease=0;
    if(!multitap::MediaInteger(multitap::MediaField(*args,"lease"),lease)||lease<1){result->Error("invalid_arguments","Native media lease required.");return;}
    const auto streamFps=[&](uint32_t& fps){const auto* field=multitap::MediaField(*args,"fps");if(!field){fps=60;return true;}int64_t value=0;if(!multitap::MediaInteger(field,value)||value<1||uint64_t(value)>UINT32_MAX)return false;fps=uint32_t(value);return true;};
    const auto applyThumbnailStartPrivacy=[&]{
      const auto* field=multitap::MediaField(*args,"thumbnailAllowed");
      const auto* allowed=field?std::get_if<bool>(field):nullptr;
      if(field&&!allowed){result->Error("invalid_arguments","Thumbnail permission must be boolean.");return false;}
      if(!allowed||*allowed)return true;
      thumbnail_privacy_locked_=true;
      // Lock before Start can retire a held frame or start a decoder. The
      // shared generation latch also denies late timer/retired-frame writes
      // and every later Change(ticket,true) in this native window.
      if(thumbnails_&&thumbnail_target_&&thumbnail_ticket_&&
          (!multitap::ThumbnailGeneration::Lock(*thumbnail_ticket_)||
           !thumbnails_->Invalidate(*thumbnail_target_,*thumbnail_ticket_))){
        result->Error("thumbnail_privacy_unknown","Thumbnail publication could not be locked.");return false;
      }
      return true;
    };
    if(call.method_name()=="thumbnailPrivacy"||call.method_name()=="thumbnailPrivacyStatus"||call.method_name()=="thumbnailPrivacyLocked"){
      if(!remote_media_->Current(lease)){result->Error("session_replaced","Native media owner retired.");return;}
      if(call.method_name()=="thumbnailPrivacyLocked"){
        const bool noTarget=!thumbnails_||!thumbnail_target_;
        result->Success(V(thumbnail_privacy_locked_&&(noTarget||(thumbnail_ticket_&&
          multitap::ThumbnailGeneration::Locked(*thumbnail_ticket_)&&multitap::ThumbnailGeneration::DurablyRevoked(*thumbnail_ticket_)))));return;
      }
      if(call.method_name()=="thumbnailPrivacyStatus"){
        int64_t generation=0;if(!multitap::MediaInteger(multitap::MediaField(*args,"generation"),generation)||generation<1){result->Error("invalid_arguments","Thumbnail generation required.");return;}
        result->Success(V(thumbnail_ticket_&&uint64_t(generation)==thumbnail_ticket_->stamp&&multitap::ThumbnailGeneration::DurablyRevoked(*thumbnail_ticket_)));return;
      }
      if(thumbnails_&&thumbnail_target_&&thumbnail_ticket_&&!thumbnails_->Invalidate(*thumbnail_target_,*thumbnail_ticket_)){result->Error("thumbnail_privacy_unknown","Thumbnail revoke could not be acknowledged.");return;}
      result->Success(V(thumbnail_ticket_?static_cast<int64_t>(thumbnail_ticket_->stamp):int64_t(0)));return;
    }
    const auto complete=[&](HRESULT hr){
      if(hr==E_ABORT)result->Error("session_replaced","Native media owner retired.");
      else if(hr==HRESULT_FROM_WIN32(ERROR_BUSY))result->Error("engine_busy","Native media change is in progress.");
      else if(FAILED(hr))result->Error("media_backpressure","Native media operation failed.");
      else result->Success();
    };
    if(call.method_name()=="stop"){if(stream_size_queries_)stream_size_queries_->Retire();wlan_streaming_.Release();complete(remote_media_->Stop(lease,[this]{ResetRemoteInput();}));return;}
    // A resize's held picture (start with holdPrevious) is no longer shown.
    if(call.method_name()=="releaseHeld"){
      int64_t texture=-1;if(!multitap::MediaInteger(multitap::MediaField(*args,"texture"),texture)||texture<0){result->Error("invalid_arguments","Held texture required.");return;}
      result->Success(V(remote_media_->ReleaseHeld(texture)));return;
    }
    // cursor-v1 records and picture geometry of the current media lease only.
    if(call.method_name()=="cursor"||call.method_name()=="cursorView"){
      if(!remote_media_->Current(lease)||!cursor_presenter_){result->Error("session_replaced","Native media owner retired.");return;}
      if(call.method_name()=="cursor"){
        int64_t epoch=0;const auto field=multitap::MediaField(*args,"bytes");const auto bytes=field?std::get_if<std::vector<uint8_t>>(field):nullptr;
        if(!bytes||!multitap::MediaInteger(multitap::MediaField(*args,"epoch"),epoch)||epoch<0||epoch>65535){result->Error("invalid_arguments","Cursor record and epoch required.");return;}
        const HRESULT hr=cursor_presenter_->Apply(lease,uint32_t(epoch),bytes->data(),bytes->size());
        if(FAILED(hr))result->Error("invalid_cursor","Cursor record rejected.");else result->Success();return;
      }
      const auto number=[args](const char* key,double& out){const auto value=multitap::MediaField(*args,key);if(!value)return false;
        if(const auto* d=std::get_if<double>(value)){out=*d;return true;}if(const auto* i=std::get_if<int32_t>(value)){out=*i;return true;}if(const auto* l=std::get_if<int64_t>(value)){out=double(*l);return true;}return false;};
      multitap::CursorPicture picture;int64_t sourceWidth=0,sourceHeight=0;
      if(!number("left",picture.left)||!number("top",picture.top)||!number("width",picture.width)||!number("height",picture.height)||
         !multitap::MediaInteger(multitap::MediaField(*args,"sourceWidth"),sourceWidth)||!multitap::MediaInteger(multitap::MediaField(*args,"sourceHeight"),sourceHeight)||
         sourceWidth<1||uint64_t(sourceWidth)>UINT32_MAX||sourceHeight<1||uint64_t(sourceHeight)>UINT32_MAX){result->Error("invalid_arguments","Picture geometry required.");return;}
      picture.sourceWidth=uint32_t(sourceWidth);picture.sourceHeight=uint32_t(sourceHeight);
      if(FAILED(cursor_presenter_->SetPicture(lease,picture)))result->Error("invalid_arguments","Picture geometry rejected.");else result->Success();return;
    }
    // direct-present-v1. "direct": the picture's place in the view (physical pixels) and the image of the toolbar's
    // folded handle over it; false: this window cannot, not to be asked again. "directHandle": another image.
    // "directLeave": Flutter shows the stream again.
    if(call.method_name()=="directLeave"){if(direct_picture_)direct_picture_->Leave();result->Success(V(true));return;}
    if(call.method_name()=="direct"||call.method_name()=="directHandle"){
      const auto integer=[&](const char* name,int64_t least,int64_t most,int64_t& out){const auto* field=multitap::MediaField(*args,name);return field&&multitap::MediaInteger(field,out)&&out>=least&&out<=most;};
      multitap::DirectPicture::Image handle;
      if(const auto* field=multitap::MediaField(*args,"handle")){
        const auto* bytes=std::get_if<std::vector<uint8_t>>(field);int64_t w=0,h=0,x=0,y=0;
        if(!bytes||!integer("handleWidth",1,4096,w)||!integer("handleHeight",1,4096,h)||bytes->size()!=size_t(w)*size_t(h)*4||!integer("handleLeft",-4096,65535,x)||!integer("handleTop",-4096,65535,y)){result->Error("invalid_arguments","Handle image is invalid.");return;}
        handle={*bytes,uint32_t(w),uint32_t(h),int(x),int(y)};
      }
      if(!direct_picture_){result->Success(V(false));return;}
      if(call.method_name()=="directHandle"){direct_picture_->Handle(std::move(handle));result->Success(V(true));return;}
      int64_t left=0,top=0,width=0,height=0,texture=0;
      if(!integer("texture",0,INT64_MAX,texture)||!integer("left",-65535,65535,left)||!integer("top",-65535,65535,top)||!integer("width",1,65535,width)||!integer("height",1,65535,height)){result->Error("invalid_arguments","Picture place is invalid.");return;}
      auto source=remote_media_->Direct(lease,texture);
      if(!source.take){result->Error("session_replaced","Native media owner retired.");return;}
      POINT at{LONG(left),LONG(top)};
      if(flutter_controller_&&flutter_controller_->view())MapWindowPoints(flutter_controller_->view()->GetNativeWindow(),GetHandle(),&at,1);
      result->Success(V(direct_picture_->Show(GetHandle(),at,uint32_t(width),uint32_t(height),std::move(source),std::move(handle))));return;
    }
    if(call.method_name()=="stats"){
      flutter::EncodableMap stats;const HRESULT hr=remote_media_->Stats(lease,stats);
      if(FAILED(hr)){complete(hr);return;}
      // How this client renders (no adapter names): hardware GPU or WARP/basic
      // render driver, the composition rate Flutter paces frames at, and
      // whether the client itself runs inside a Remote Desktop session.
      // gpuHardware: the hardware H.264 decoder is in use (decodeTier 1 on Flutter's
      // adapter, 2 on another one). renderHardware: Flutter itself renders on a
      // hardware GPU rather than WARP / the basic render driver (what gpuHardware
      // meant before hardware decoding existed).
      {const auto hw=stats.find(V("hardwareDecode"));stats[V("gpuHardware")]=V(hw!=stats.end()&&std::get_if<bool>(&hw->second)&&std::get<bool>(hw->second));}
      if(render_environment_.known)stats[V("renderHardware")]=V(render_environment_.hardware);
      if(const auto hz=multitap::ScreenRate::Instance().Hz();hz>0)stats[V("displayHz")]=V(hz);
      // This PC's Wi-Fi while the stream runs (wlan_streaming.h): what the adapter took, the
      // Win32 code of a refusal, and the scans that completed since the last reading.
      // wlan-watch-v1, while a Wi-Fi adapter is connected: its channel, signal (dBm below zero)
      // and receive link speed as last sampled, the times it connected anew or changed channel,
      // the times the two settings were found lost and set again,
      // and for the newest scan whether the two settings were in force and what Windows'
      // location service was doing. A value Windows or the driver did not give is left out.
      wlan_streaming_.Touch();
      if(wlan_streaming_.tried()){stats[V("wlanMode")]=V(wlan_streaming_.mode());stats[V("wlanError")]=V(int64_t(wlan_streaming_.error()));stats[V("wlanScans")]=V(int64_t(wlan_streaming_.TakeScans()));}
      if(wlan_streaming_.held()){
        const auto link=wlan_streaming_.link();const auto links=wlan_streaming_.TakeLinks(),hops=wlan_streaming_.TakeHops(),rearms=wlan_streaming_.TakeRearms();
        if(link.channel>=0)stats[V("wlanChannel")]=V(link.channel);
        if(link.negDbm>=0)stats[V("wlanNegDbm")]=V(link.negDbm);
        if(link.mbps>=0)stats[V("wlanLinkMbps")]=V(link.mbps);
        if(wlan_streaming_.mode()!=multitap::WlanStreaming::kNoWifi||links||hops||rearms){stats[V("wlanLinks")]=V(int64_t(links));stats[V("wlanHops")]=V(int64_t(hops));stats[V("wlanRearms")]=V(int64_t(rearms));}
        multitap::WlanStreaming::ScanRecord scan;
        if(wlan_streaming_.TakeScanRecord(scan)){
          if(scan.set>=0)stats[V("wlanScanSet")]=V(scan.set);
          if(scan.location>=0)stats[V("wlanScanLocation")]=V(scan.location);
          if(scan.location==multitap::LocationAtScan::kBegan)stats[V("wlanScanLocationMs")]=V(int64_t(scan.locationMs));
        }
      }
      // What kept this thread, which draws the windows: the WLAN service's answer and the graphics card's
      // preparation (both on threads of their own), and the longest anything held it since the last reading (held_calls.h).
      if(const auto ms=wlan_streaming_.TakeAnswerMs();ms>=0)stats[V("wlanAnswerMs")]=V(ms);
      if(const auto ms=remote_media_->TakeGpuPrepareMs();ms>=0)stats[V("gpuPrepareMs")]=V(ms);
      if(direct_picture_){
        const auto direct=direct_picture_->stats();
        stats[V("directShowing")]=V(direct_picture_->showing());stats[V("directFrames")]=V(int64_t(direct.frames));stats[V("directEntered")]=V(int64_t(direct.entered));stats[V("directLate")]=V(int64_t(direct.late));
        stats[V("directFailure")]=V(int64_t(uint32_t(direct.failure)));stats[V("directStep")]=V(int64_t(direct.step));
        stats[V("directEnterMs")]=V(direct.enterMs);stats[V("directLeaveMs")]=V(direct.leaveMs);
      }
      // How long a key waited for this thread at most: 100 ms and more is told.
      if(const auto ms=remote_input_?remote_input_->TakeLongestWait():0;ms>=100)stats[V("keyWaitMs")]=V(int64_t(ms));
      if(const auto longest=multitap::HeldCalls::Get().Take();longest.kind){stats[V("heldCallMs")]=V(longest.ms);stats[V("heldCall")]=V(longest.kind);if(longest.message)stats[V("heldMessage")]=V(int64_t(longest.message));}
      stats[V("remoteSession")]=V(multitap::RemoteDesktopSession());
      result->Success(V(stats));return;
    }
    if(call.method_name()=="push"){
      const auto field=multitap::MediaField(*args,"bytes");const auto bytes=field?std::get_if<std::vector<uint8_t>>(field):nullptr;
      if(!bytes){result->Error("invalid_arguments","Media bytes required.");return;}
      // Optional input-latency-v1 frame watch; absent keeps the released call.
      const auto watchField=multitap::MediaField(*args,"watch");const auto watch=watchField?std::get_if<bool>(watchField):nullptr;
      if(watchField&&!watch){result->Error("invalid_arguments","Media watch flag must be boolean.");return;}
      const auto pathField=multitap::MediaField(*args,"path");const auto path=pathField?std::get_if<bool>(pathField):nullptr;
      const HRESULT hr=remote_media_->Push(lease,*bytes,watch&&*watch,path&&*path);
      // A full decode queue is backpressure: the relay reader waits and offers
      // the same packet again. Only the other outcomes end the stream.
      if(hr==multitap::kMediaQueueFull)result->Error("media_queue_full","Native media queue is full.");
      else if(hr==multitap::kMediaDecoderStopped)result->Error("decoder_failed","Native decoder stopped.");
      else if(hr==multitap::kMediaPacketInvalid)result->Error("invalid_stream_message","Native media packet rejected.");
      else complete(hr);
      return;
    }
    if (call.method_name() == "capture") {
      auto it = args->find(flutter::EncodableValue("enabled"));
      const bool* enabled = it == args->end() ? nullptr : std::get_if<bool>(&it->second);
      if (!enabled) { result->Error("invalid_arguments", "Capture state required."); return; }
      const auto* text_field = multitap::MediaField(*args, "textInput");
      const auto* text_enabled = text_field ? std::get_if<bool>(text_field) : nullptr;
      if (text_field && !text_enabled) { result->Error("invalid_arguments", "Text input flag must be boolean."); return; }
      // come-back-keys-v1: "again" for a window that is back in front with the
      // keyboard it was left with, "used" once its picture was clicked.
      const auto flag = [&](const char* name) {
        const auto* field = multitap::MediaField(*args, name);
        const auto* value = field ? std::get_if<bool>(field) : nullptr;
        return value && *value;
      };
      if (flag("used")) { remote_input_->Used(); result->Success(V(remote_input_->captured())); return; }
      const bool again = flag("again");
      bool accepted=false;const HRESULT hr=remote_media_->Capture(lease,[&]{
        // Configure only the lease admitted by the media owner. A stale call
        // must never change another session's Unicode capture policy.
        const bool text=*enabled && text_enabled && *text_enabled;
        remote_input_->SetTextInputEnabled(text);
        const bool captured=remote_input_->Capture(flutter_controller_->view()->GetNativeWindow(),*enabled,again);
        // Again: a capture that ended just before this one took the policy with it.
        remote_input_->SetTextInputEnabled(captured && text);
        return captured;
      },accepted);
      if(cursor_presenter_)cursor_presenter_->Refresh();
      if(FAILED(hr))complete(hr);else result->Success(V(accepted));return;
    }
    if(call.method_name()=="startTracks"){
      if(stream_size_queries_)stream_size_queries_->Retire();
      multitap::tracks::Configuration configuration;
      if(!multitap::TrackConfiguration(multitap::MediaField(*args,"configuration"),configuration)){result->Error("invalid_stream","Invalid independent output configuration.");return;}
      // The "hardware decoding" setting (default on); false keeps the CPU path.
      const auto hardwareField=multitap::MediaField(*args,"hardwareDecode");const auto hardwareValue=hardwareField?std::get_if<bool>(hardwareField):nullptr;
      if(hardwareField&&!hardwareValue){result->Error("invalid_arguments","Hardware decoding flag must be boolean.");return;}
      uint32_t fps=0;if(!streamFps(fps)){result->Error("invalid_arguments","Frame rate required.");return;}
      // Optional "outputBounds": {"0": [left, top, right, bottom], ...} - the physical
      // desktop rectangle of the native window that will show each output. The
      // output then decodes and converts on the adapter driving that monitor when
      // it has an H.264 decoder (zero-copy swap chain); absent = Flutter's adapter.
      multitap::RemoteMediaSession::OutputAdapters outputAdapters;
      if(const auto* boundsField=multitap::MediaField(*args,"outputBounds")){
        const auto* boundsMap=std::get_if<flutter::EncodableMap>(boundsField);
        if(!boundsMap){result->Error("invalid_arguments","Output bounds must be a map.");return;}
        for(const auto& [key,value]:*boundsMap){
          const auto* id=std::get_if<std::string>(&key);const auto* list=std::get_if<flutter::EncodableList>(&value);
          if(!id||(*id!="0"&&*id!="1")||!list||list->size()!=4){result->Error("invalid_arguments","Output bounds are invalid.");return;}
          int64_t n[4]{};for(size_t i=0;i<4;++i){if(!multitap::MediaInteger(&(*list)[i],n[i])||n[i]<std::numeric_limits<LONG>::min()||n[i]>std::numeric_limits<LONG>::max()){result->Error("invalid_arguments","Output bounds are invalid.");return;}}
          const RECT rect{LONG(n[0]),LONG(n[1]),LONG(n[2]),LONG(n[3])};
          if(rect.right<=rect.left||rect.bottom<=rect.top){result->Error("invalid_arguments","Output bounds are invalid.");return;}
          outputAdapters[(*id)[0]-'0']=multitap::gpu::AdapterForRect(rect);
        }
      }
      std::map<uint8_t,int64_t> textures;
      std::array<multitap::StreamSize,2> shapes{};size_t count=0;
      for(const auto& t:configuration.tracks)shapes[count++]={t.width,t.height,fps,t.sourceWidth,t.sourceHeight};
      multitap::StreamMemory memory{};if(!multitap::StreamMemoryNeeded(shapes.data(),count,memory)){result->Error("stream_size_abi","Invalid stream buffer layout.");return;}
      const auto available=multitap::AvailableVideoSystemMemory();if(!available||memory.systemBytes>available){result->Error(available?"stream_memory_budget":"stream_memory_unknown","Stream memory admission failed.");return;}
      if(!applyThumbnailStartPrivacy())return;
      const HRESULT hr=remote_media_->StartTracks(lease,configuration,textures,[this]{ResetRemoteInput();},!hardwareValue||*hardwareValue,outputAdapters,fps);
      if(remote_media_->LatestAttempt(lease)&&thumbnails_&&thumbnail_target_&&thumbnail_ticket_){if(SUCCEEDED(hr))*thumbnail_ticket_=multitap::ThumbnailGeneration::Change(*thumbnail_ticket_,true);else thumbnails_->Invalidate(*thumbnail_target_,*thumbnail_ticket_);}
      if(FAILED(hr)){complete(hr);return;}
      wlan_streaming_.Hold();
      flutter::EncodableMap value;for(const auto& [id,texture]:textures)value.emplace(V(std::to_string(id)),V(texture));
      result->Success(V(value));return;
    }
    if (call.method_name() == "start") {
      if(stream_size_queries_)stream_size_queries_->Retire();
      auto integer = [args](const char* key) -> int64_t {
        auto it = args->find(flutter::EncodableValue(key)); if (it == args->end()) return 0;
        if (auto* value = std::get_if<int32_t>(&it->second)) return *value;
        if (auto* value = std::get_if<int64_t>(&it->second)) return *value;
        return 0;
      };
      const int64_t width = integer("width"), height = integer("height");
      if (lease < 1 || width<1||height<1||uint64_t(width)>UINT32_MAX||uint64_t(height)>UINT32_MAX||!multitap::ValidVideoSize(uint32_t(width),uint32_t(height))) { result->Error("invalid_stream", "Unsupported remote dimensions."); return; }
      const auto audio = args->find(flutter::EncodableValue("audioEnabled"));
      if (audio != args->end() && !std::get_if<bool>(&audio->second)) { result->Error("invalid_stream", "Audio enablement must be boolean."); return; }
      const bool audio_enabled = audio == args->end() || std::get<bool>(audio->second);
      // audio-opus-v1: stream.info's audio format; absent is the released PCM.
      const auto format = args->find(flutter::EncodableValue("audioFormat"));
      const auto* format_name = format == args->end() ? nullptr : std::get_if<std::string>(&format->second);
      if (format != args->end() && (!format_name || (*format_name != "s16le" && *format_name != "opus"))) { result->Error("invalid_stream", "Unsupported audio format."); return; }
      const bool audio_opus = format_name && *format_name == "opus";
      // stream-size-v1: the Host's picture change within a session keeps the
      // input capture (same source); only cursor shapes start over.
      const auto keep = args->find(flutter::EncodableValue("keepCapture"));
      if (keep != args->end() && !std::get_if<bool>(&keep->second)) { result->Error("invalid_stream", "Capture retention must be boolean."); return; }
      const bool keep_capture = keep != args->end() && std::get<bool>(keep->second);
      // A viewport resize keeps the previous picture on screen until the new
      // decoder's first frame (RemoteMediaSession::Start `hold`).
      const auto hold = args->find(flutter::EncodableValue("holdPrevious"));
      if (hold != args->end() && !std::get_if<bool>(&hold->second)) { result->Error("invalid_stream", "Picture hold must be boolean."); return; }
      const bool hold_previous = hold != args->end() && std::get<bool>(hold->second);
      const auto hardware = args->find(flutter::EncodableValue("hardwareDecode"));
      if (hardware != args->end() && !std::get_if<bool>(&hardware->second)) { result->Error("invalid_stream", "Hardware decoding flag must be boolean."); return; }
      const bool hardware_decode = hardware == args->end() || std::get<bool>(hardware->second);
      uint32_t fps=0;if(!streamFps(fps)){result->Error("invalid_arguments","Frame rate required.");return;}
      multitap::StreamSize shape{uint32_t(width),uint32_t(height),fps};
      const auto* sw=multitap::MediaField(*args,"sourceWidth");const auto* sh=multitap::MediaField(*args,"sourceHeight");
      if(sw||sh){int64_t sourceWidth=0,sourceHeight=0;if(!sw||!sh||!multitap::MediaInteger(sw,sourceWidth)||!multitap::MediaInteger(sh,sourceHeight)||sourceWidth<1||sourceHeight<1||uint64_t(sourceWidth)>UINT32_MAX||uint64_t(sourceHeight)>UINT32_MAX){result->Error("invalid_arguments","Workspace geometry required.");return;}shape.sourceWidth=uint32_t(sourceWidth);shape.sourceHeight=uint32_t(sourceHeight);}
      multitap::StreamMemory memory{};if(!multitap::StreamMemoryNeeded(&shape,1,memory)){result->Error("stream_size_abi","Invalid stream buffer layout.");return;}
      const auto available=multitap::AvailableVideoSystemMemory();if(!available||memory.systemBytes>available){result->Error(available?"stream_memory_budget":"stream_memory_unknown","Stream memory admission failed.");return;}
      if(!applyThumbnailStartPrivacy())return;
      int64_t texture=-1;const HRESULT hr=remote_media_->Start(lease,static_cast<uint32_t>(width),static_cast<uint32_t>(height),audio_enabled,texture,[this,keep_capture]{
        if(keep_capture){
          // A decoder restart owns a new media lease even when ordinary keys
          // stay captured. Retire partial Unicode before the new lease can
          // stamp an event; its current capture RPC restores the text grant.
          remote_input_->SetTextInputEnabled(false);
          if(cursor_presenter_)cursor_presenter_->Reset();
        }else ResetRemoteInput();
      },hardware_decode,fps,shape.sourceWidth,shape.sourceHeight,hold_previous,audio_opus);
      if(remote_media_->LatestAttempt(lease)&&thumbnails_&&thumbnail_target_&&thumbnail_ticket_){if(SUCCEEDED(hr))*thumbnail_ticket_=multitap::ThumbnailGeneration::Change(*thumbnail_ticket_,true);else thumbnails_->Invalidate(*thumbnail_target_,*thumbnail_ticket_);}
      if(FAILED(hr))complete(hr);else{wlan_streaming_.Hold();result->Success(flutter::EncodableValue(texture));}
      return;
    }
    result->NotImplemented();
  });
  window_events_ = std::make_unique<flutter::EventChannel<flutter::EncodableValue>>(
      flutter_controller_->engine()->messenger(), "multitap/window/events", &flutter::StandardMethodCodec::GetInstance());
  window_events_->SetStreamHandler(std::make_unique<flutter::StreamHandlerFunctions<flutter::EncodableValue>>(
      [this](const auto*, auto sink) -> std::unique_ptr<flutter::StreamHandlerError<flutter::EncodableValue>> {
        window_sink_ = std::move(sink); told_next_.reset(); TellNextDesktop(); return nullptr;
      }, [this](const auto*) -> std::unique_ptr<flutter::StreamHandlerError<flutter::EncodableValue>> {
        window_sink_.reset(); return nullptr;
      }));
  close_channel_ = std::make_unique<flutter::MethodChannel<flutter::EncodableValue>>(
      flutter_controller_->engine()->messenger(), "multitap/window/close", &flutter::StandardMethodCodec::GetInstance());
  close_channel_->SetMethodCallHandler([this](const auto& call, auto result) {
    const multitap::HeldCalls::Span held(multitap::HeldCalls::kClose);
    using V = flutter::EncodableValue;
    if (call.method_name() == "update") {
      const auto* args = std::get_if<flutter::EncodableMap>(call.arguments());
      if (!args) { result->Error("invalid_arguments", "Expected close guard state."); return; }
      const auto busy = args->find(V("busy")), dirty = args->find(V("dirty"));
      if (busy == args->end() || dirty == args->end() || !std::get_if<bool>(&busy->second) || !std::get_if<bool>(&dirty->second)) {
        result->Error("invalid_arguments", "Expected boolean close guard state."); return;
      }
      close_guard_.Update(std::get<bool>(busy->second), std::get<bool>(dirty->second));
      result->Success(V(true)); return;
    }
    if (call.method_name() == "close") {
      // Windows is ending the session: the quiet exit is done. Nothing closes
      // inside its message; Windows ends the process after the answer.
      if (session_end_waiting_) { session_end_answered_ = true; result->Success(V(true)); return; }
      const bool allowed = close_guard_.RequestClose();
      if (allowed) PostMessageW(GetHandle(), WM_CLOSE, 0, 0);
      result->Success(V(allowed)); return;
    }
    result->NotImplemented();
  });
  window_channel_ = std::make_unique<flutter::MethodChannel<flutter::EncodableValue>>(
      flutter_controller_->engine()->messenger(), "multitap/window", &flutter::StandardMethodCodec::GetInstance());
  update_worker_=std::make_unique<multitap::ProductUpdateTask>(GetHandle());
  window_channel_->SetMethodCallHandler([this](const auto& call, auto result) {
    const multitap::HeldCalls::Span held(multitap::HeldCalls::kWindow);
    if(call.method_name()=="viewRefreshHz") {
      const auto* both=std::get_if<bool>(call.arguments());
      int rate=60;
      if(both && *both){
        const auto monitors=multitap::LocalMonitorLayout();
        if(monitors.size()==2){
          rate=240;
          for(const auto& monitor:monitors)rate=std::min(rate,multitap::localMonitorRefresh(MonitorFromRect(&monitor.bounds,MONITOR_DEFAULTTONULL)));
        }
      }else rate=multitap::localMonitorRefresh(MonitorFromWindow(GetHandle(),MONITOR_DEFAULTTONEAREST));
      result->Success(flutter::EncodableValue(rate));return;
    }
    if(call.method_name()=="fastestRefreshHz") {
      // The fastest of this PC's monitors: a desktop's window can open on another monitor than the one that asks.
      int rate=0;
      for(const auto& monitor:multitap::LocalMonitorLayout())rate=std::max(rate,multitap::localMonitorRefresh(MonitorFromRect(&monitor.bounds,MONITOR_DEFAULTTONULL)));
      if(!rate)rate=multitap::localMonitorRefresh(MonitorFromWindow(GetHandle(),MONITOR_DEFAULTTONEAREST));
      result->Success(flutter::EncodableValue(rate));return;
    }
    if(call.method_name()=="monitorLayout") {
      using V=flutter::EncodableValue;
      const auto monitors=multitap::LocalMonitorLayout();
      RECT client{};POINT origin{};
      if(monitors.size()!=2||!GetClientRect(GetHandle(),&client)||!ClientToScreen(GetHandle(),&origin)) {
        result->Error("local_display_layout_unavailable","Exactly two local monitors are required.");return;
      }
      RECT bounds=monitors.front().bounds;
      for(const auto& monitor:monitors){bounds.left=std::min(bounds.left,monitor.bounds.left);bounds.top=std::min(bounds.top,monitor.bounds.top);bounds.right=std::max(bounds.right,monitor.bounds.right);bounds.bottom=std::max(bounds.bottom,monitor.bounds.bottom);}
      // {"requireCover":false}: measure only (before the window is spread over
      // both monitors); the connection re-reads with the cover check after it.
      bool requireCover=true;
      if(const auto* args=std::get_if<flutter::EncodableMap>(call.arguments())){const auto found=args->find(V("requireCover"));if(found!=args->end())if(const auto* flag=std::get_if<bool>(&found->second))requireCover=*flag;}
      if(requireCover&&(origin.x!=bounds.left||origin.y!=bounds.top||client.right-client.left!=bounds.right-bounds.left||client.bottom-client.top!=bounds.bottom-bounds.top)) {
        result->Error("local_display_layout_unavailable","The window does not cover the measured monitor layout.");return;
      }
      flutter::EncodableList surfaces;
      for(size_t i=0;i<monitors.size();++i){const auto& monitor=monitors[i];surfaces.emplace_back(flutter::EncodableMap{
        {V("id"),V(std::to_string(i))},{V("x"),V(int32_t(monitor.bounds.left))},{V("y"),V(int32_t(monitor.bounds.top))},
        {V("width"),V(int32_t(monitor.bounds.right-monitor.bounds.left))},{V("height"),V(int32_t(monitor.bounds.bottom-monitor.bounds.top))},
        {V("primary"),V(monitor.primary)},{V("dpi"),V(int32_t(monitor.dpi))}});}
      result->Success(V(flutter::EncodableMap{{V("x"),V(int32_t(bounds.left))},{V("y"),V(int32_t(bounds.top))},{V("width"),V(int32_t(bounds.right-bounds.left))},{V("height"),V(int32_t(bounds.bottom-bounds.top))},{V("monitors"),V(surfaces)}}));return;
    }
    if(call.method_name()=="localMonitorCount") {
      // This PC's monitor count (모든 모니터 사용 needs two).
      result->Success(flutter::EncodableValue(GetSystemMetrics(SM_CMONITORS)));return;
    }
    if (call.method_name() == "productVersion") {
      result->Success(flutter::EncodableValue(FLUTTER_VERSION)); return;
    }
    if (call.method_name() == "openedMs") {
      // Null when it is not known (app_opening.dart).
      if (opened_ms < 0) result->Success(); else result->Success(flutter::EncodableValue(opened_ms));
      return;
    }
    if (call.method_name() == "machineUuid") {
      // The PC's SMBIOS UUID as the Host registers it (machine_uuid.h), or null when it cannot be read. The app
      // compares a value derived from it with each listed desktop (same_pc.dart); it is never sent anywhere.
      const auto uuid = multitap::MachineUuid();
      result->Success(uuid ? flutter::EncodableValue(*uuid) : flutter::EncodableValue()); return;
    }
    if (call.method_name() == "earlierEnds") {
      // earlier-ends-v1 (earlier_ends.h, lib/data/earlier_ends.dart): numbers only. Null while Windows' log is read.
      using V=flutter::EncodableValue;
      if(host_settings_||session_owner_){result->Error("earlier_ends_unavailable","Only the main window reads them.");return;}
      auto& history=multitap::earlier_ends::History::Get();
      const auto ends=history.Ends();
      if(!ends){result->Success();return;}
      flutter::EncodableList list;
      for(const auto& end:*ends)list.emplace_back(flutter::EncodableMap{
        {V("kind"),V(int64_t(end.kind))},{V("at"),V(end.at_ms)},{V("version"),V(int64_t(end.version))},{V("code"),V(int64_t(end.code))},
        {V("module"),V(int64_t(end.module))},{V("moduleHash"),V(int64_t(end.module_hash))},{V("moduleStamp"),V(int64_t(end.module_stamp))},{V("offset"),V(int64_t(end.offset))}});
      result->Success(V(flutter::EncodableMap{{V("lost"),history.lost()?V(*history.lost()):V()},{V("ends"),V(list)}}));return;
    }
    if (call.method_name() == "earlierEndsReported") {
      const auto* at=std::get_if<int64_t>(call.arguments());
      if(host_settings_||session_owner_||!at){result->Error("earlier_ends_unavailable","Only the main window reads them.");return;}
      multitap::earlier_ends::SetReportedMs(*at);
      result->Success();return;
    }
    if (call.method_name() == "openConsoleWebView") {
      using V=flutter::EncodableValue;
      if(host_settings_||session_owner_){result->Error("console_webview_unavailable","Open the console from the launcher.");return;}
      if(authentication_retired_){result->Error("authentication_owner_changed","Authentication owner retired.");return;}
      const auto* args=std::get_if<flutter::EncodableMap>(call.arguments());
      auto target=multitap::ConsoleWebViewDestination(NoticeText(args,"origin"),NoticeText(args,"desktopId"),NoticeText(args,"attachPath"),NoticeText(args,"code"));
      if(!target){result->Error("invalid_console_webview","Invalid console destination.");return;}
      if(!console_webviews_)console_webviews_=std::make_unique<multitap::ConsoleWebViews>(GetHandle(),[this](const std::string& origin,const std::string& desktop,const std::string& owner){
        if(window_channel_)window_channel_->InvokeMethod("consoleWebViewClosed",std::make_unique<V>(flutter::EncodableMap{{V("origin"),V(origin)},{V("desktopId"),V(desktop)},{V("ownerId"),V(owner)}}));
        UpdateTrayTooltip();PostMessageW(GetHandle(),kSessionWindowsChanged,0,0);
      });
      console_webviews_->SetHuman([this]{AuthenticationHuman();});
      const auto error=console_webviews_->Open(std::move(*target),dark_appearance());
      if(!error.empty()){result->Error(error,"Console WebView unavailable.");return;}
      UpdateTrayTooltip();result->Success(V(true));return;
    }
    if (call.method_name() == "hideConsoleWebViews") {
      if(console_webviews_)console_webviews_->HideAll();result->Success();return;
    }
    if (call.method_name() == "closeConsoleWebViews") {
      const auto* args=std::get_if<flutter::EncodableMap>(call.arguments());
      if(!args){result->Error("invalid_console_webview","Invalid console close scope.");return;}
      if(args->empty()){if(console_webviews_)console_webviews_->CloseAll();}
      else{
        const auto origin=NoticeText(args,"origin"),desktop=NoticeText(args,"desktopId");
        const auto page=multitap::ConsoleBrowserTarget(origin,desktop);
        if(args->size()!=2||!page){result->Error("invalid_console_webview","Invalid console close scope.");return;}
        const auto normalized=page->substr(0,page->size()-std::string("/console/").size()-desktop.size());
        if(console_webviews_)console_webviews_->Close(normalized,desktop);
      }
      result->Success(flutter::EncodableValue(true));return;
    }
    if (call.method_name() == "consoleWebViewCount") {
      result->Success(flutter::EncodableValue(static_cast<int32_t>(console_webviews_?console_webviews_->Count():0)));return;
    }
    if (call.method_name() == "openConsoleBrowser") {
      using V=flutter::EncodableValue;
      const auto* args=std::get_if<flutter::EncodableMap>(call.arguments());
      const auto target=multitap::ConsoleBrowserTarget(NoticeText(args,"origin"),NoticeText(args,"desktopId"));
      if(!target){result->Error("invalid_console_browser","Invalid console destination.");return;}
      const std::wstring url(target->begin(),target->end());
      SHELLEXECUTEINFOW info{sizeof(info)};
      info.fMask=SEE_MASK_FLAG_NO_UI|SEE_MASK_ASYNCOK;
      info.hwnd=GetHandle();info.lpVerb=L"open";info.lpFile=url.c_str();info.nShow=SW_SHOWNORMAL;
      result->Success(V(ShellExecuteExW(&info)!=FALSE));return;
    }
    if (call.method_name() == "appearance") {
      const auto* dark = std::get_if<bool>(call.arguments());
      if (!dark) { result->Error("invalid_arguments", "Expected appearance state."); return; }
      SetDarkAppearance(*dark);
      if (tray_) tray_->SetDark(*dark);
      if (console_webviews_) console_webviews_->SetDark(*dark);
      result->Success(); return;
    }
    if (call.method_name() == "hasSessionWindows") {
      result->Success(flutter::EncodableValue(HasSessionWindows() || sessions_closing_)); return;
    }
    if (call.method_name() == "takeUpdateHandoff") {
      // update-handoff-v1: what the installer that relaunched this app did.
      using V = flutter::EncodableValue;
      if (session_owner_) { result->Success(); return; }
      const multitap::relaunch::Store store;
      const auto product = UpdateProduct();
      const auto record = store.Read(product);
      if (!record) { result->Success(); return; }
      const auto decision = multitap::relaunch::Decide(*record, RunningUpdateVersion(), multitap::relaunch::NowFileTime());
      if (decision == multitap::relaunch::Decision::Stale) store.Clear(product);
      if (decision != multitap::relaunch::Decision::Updated && decision != multitap::relaunch::Decision::Failed) {
        result->Success(); return;
      }
      store.Clear(product);
      result->Success(V(flutter::EncodableMap{
          {V("result"), V(decision == multitap::relaunch::Decision::Updated ? "updated" : "failed")},
          {V("product"), V(host_settings_ ? "host" : "client")},
          {V("fromVersion"), V(record->fromVersion)}, {V("toVersion"), V(record->toVersion)},
          {V("code"), V(record->code)}, {V("stage"), V(int32_t(record->stage))},
          {V("attention"), V(record->attention)}, {V("restartRequired"), V(record->restartRequired)}}));
      return;
    }
    if (call.method_name() == "verifyUpdate" || call.method_name() == "installUpdate") {
      const bool install = call.method_name() == "installUpdate";
      // Open remote windows are no hindrance: Windows is asked first, and they
      // close when the installer accepted the update (close_message).
      if (session_owner_) { result->Error("invalid_update", "Only the main window installs updates."); return; }
      const auto* args=std::get_if<flutter::EncodableMap>(call.arguments());
      if(!args){result->Error("invalid_update","Update information is required.");return;}
      const auto field=[args](const char* key){const auto it=args->find(flutter::EncodableValue(key));if(it==args->end())return std::string();const auto* value=std::get_if<std::string>(&it->second);return value?*value:std::string();};
      const auto path=field("path"),filename=field("filename");
      const auto toWide=[](const std::string& value){const int length=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,value.data(),int(value.size()),nullptr,0);if(length<=0)return std::wstring();std::wstring out(size_t(length),L'\0');MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,value.data(),int(value.size()),out.data(),length);return out;};
      multitap::ProductUpdateSpec spec;spec.source=toWide(path);spec.filename=toWide(filename);spec.product=field("product");spec.version=field("version");spec.digest=field("sha256");spec.signature=field("signature");
      const auto it=args->find(flutter::EncodableValue("size"));
      if(it!=args->end()){if(const auto* v=std::get_if<int32_t>(&it->second);v&&*v>0)spec.size=uint64_t(*v);else if(const auto* n=std::get_if<int64_t>(&it->second);n&&*n>0)spec.size=uint64_t(*n);}
      // Each window updates only its own product.
      if(spec.product!=(host_settings_?"host":"client")||!multitap::ValidProductUpdate(spec)){result->Error("invalid_update","Update information is invalid.");return;}
      // The project's own release signature, before the restart is offered
      // and again before the installer starts (pinned key, no Windows trust).
      if(!multitap::ProductUpdateSignatureValid(spec)){result->Error("signature_invalid","The release signature is missing or does not match.");return;}
      if(!install){
        // The downloaded installer's own version resource, before the restart
        // is offered. The staged copy is checked again before it starts.
        if(multitap::InstallerVersionMatches(spec.source,spec.version))result->Success(flutter::EncodableValue(true));
        else result->Error("package_version_mismatch","The installer version does not match this release.");
        return;
      }
      const auto mode_name=field("mode");
      if(mode_name!="apply"&&mode_name!="manual"){result->Error("invalid_update","An update mode is required.");return;}
      const auto mode=mode_name=="manual"?multitap::InstallerMode::Manual:multitap::InstallerMode::Update;
      std::optional<multitap::relaunch::Record> handoff;
      if(mode==multitap::InstallerMode::Update){
        // A Host settings EXE outside its installation reports the Host
        // version from the service status instead of its path.
        auto running=RunningUpdateVersion();
        if(running.empty()&&host_settings_)running=field("currentVersion");
        if(!multitap::relaunch::ValidVersion(running)){result->Error("version_unknown","The running version is unknown.");return;}
        // Client and Host alike: a genuine older release is never an "update".
        if(multitap::relaunch::VersionLess(spec.version,running)){result->Error("update_not_newer","The release is older than the running client.");return;}
        multitap::relaunch::Record record;
        record.fromVersion=running;record.toVersion=spec.version;record.token=multitap::relaunch::NewToken();
        // The window reopens where it is now; a fullscreen view first returns
        // to the window it came from.
        RestorePresentation();
        record.hasPlacement=GetWindowPlacement(GetHandle(),&record.placement)!=FALSE;
        record.hasBounds=!IsIconic(GetHandle())&&GetWindowRect(GetHandle(),&record.bounds);
        if(!record.hasBounds&&record.hasPlacement){record.bounds=record.placement.rcNormalPosition;record.hasBounds=true;}
        record.dark=dark_appearance();record.processId=GetCurrentProcessId();record.created=multitap::relaunch::NowFileTime();
        if(!multitap::relaunch::ValidToken(record.token)){result->Error("handoff_unavailable","The update handoff could not be prepared.");return;}
        handoff=std::move(record);
      }
      // A Host update waits for the installer's own pre-checks (package,
      // display driver and publisher trust) before this window closes.
      update_worker_->Start(std::move(spec),mode,std::move(handoff),UpdateProduct(),host_settings_?180000:60000,std::move(result));return;
    }
    if (call.method_name() == "restore") { RestorePresentation(); result->Success(); return; }
    if (call.method_name() == "maximizeToFullscreen") {
      const auto* enabled = std::get_if<bool>(call.arguments());
      if (!enabled) { result->Error("invalid_arguments", "Expected a boolean."); return; }
      maximize_to_fullscreen_ = *enabled;
      result->Success(); return;
    }
    if (call.method_name() == "flash") {
      // Something wants the person (a document from the VM's printer): the
      // taskbar button flashes until the window is in front. Nothing is done
      // when it already is, and the window is never moved or activated.
      const HWND window = GetHandle();
      if (window && GetForegroundWindow() != window) {
        FLASHWINFO info{sizeof(info), window, FLASHW_ALL | FLASHW_TIMERNOFG, 0, 0};
        FlashWindowEx(&info);
      }
      result->Success(); return;
    }
    if (call.method_name() == "leaving") {
      const auto* leaving = std::get_if<bool>(call.arguments());
      if (!leaving) { result->Error("invalid_arguments", "Expected whether this window closes."); return; }
      session_leaving_ = *leaving;
      if (session_owner_) session_owner_->TellNextDesktops();
      result->Success(); return;
    }
    if (call.method_name() == "over") {
      const auto* over = std::get_if<bool>(call.arguments());
      if (!over) { result->Error("invalid_arguments", "Expected whether this window's connection is over."); return; }
      session_over_ = *over;
      result->Success(); return;
    }
    if (call.method_name() == "nextDesktop") {
      // desktop-switch-v1: the bar's button in full screen.
      if (!session_owner_) { result->Error("not_a_remote_window", "Only a remote window has a next one."); return; }
      result->Success();
      if (remote_input_) remote_input_->Capture(nullptr, false);
      session_owner_->SwitchSessionWindow(this); return;
    }
    if (call.method_name() == "minimize") {
      remote_input_->Capture(nullptr, false);
      ShowWindow(GetHandle(), SW_MINIMIZE);
      result->Success(); return;
    }
    const bool all_monitors = call.method_name() == "allMonitors";
    if (call.method_name() != "fullscreen" && !all_monitors) { result->NotImplemented(); return; }
    const auto* enabled = std::get_if<bool>(call.arguments());
    if (!enabled) { result->Error("invalid_arguments", "Expected fullscreen state."); return; }
    if (*enabled) {
      if (all_monitors && GetSystemMetrics(SM_CMONITORS) < 2) {
        result->Error("multiple_monitors_required", "Two local monitors are required."); return;
      }
      if (!presentation_.Set(GetHandle(), true, all_monitors)) {
        result->Error("presentation_failed", "Could not apply display mode."); return;
      }
      if (GetAncestor(GetForegroundWindow(), GA_ROOT) == GetHandle())
        RegisterHotKey(GetHandle(), 4312, MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_NOREPEAT, VK_F12);
    } else RestorePresentation();
    result->Success(flutter::EncodableValue(presentation_.fullscreen()));
  });
  input_channel_ = std::make_unique<flutter::MethodChannel<flutter::EncodableValue>>(
      flutter_controller_->engine()->messenger(), "multitap/input",
      &flutter::StandardMethodCodec::GetInstance());
  input_channel_->SetMethodCallHandler([this](const auto& call, auto result) {
    const multitap::HeldCalls::Span held(multitap::HeldCalls::kInput);
    if (call.method_name() == "inputMethodState") {
      // Asked when the sign-in ID field gets the focus: the bits of
      // PasswordIme::Observe, which also puts a missing input context back.
      result->Success(flutter::EncodableValue(
          password_ime_.Observe(flutter_controller_->view()->GetNativeWindow())));
      return;
    }
    if (call.method_name() != "passwordMode") { result->NotImplemented(); return; }
    const auto* args = std::get_if<flutter::EncodableMap>(call.arguments());
    if (!args) { result->Error("invalid_arguments", "Expected password focus state."); return; }
    auto value = args->find(flutter::EncodableValue("enabled"));
    const bool* enabled = value == args->end() ? nullptr : std::get_if<bool>(&value->second);
    if (!enabled) { result->Error("invalid_arguments", "Expected password focus state."); return; }
    // One sender per engine (PasswordInputScope's focus tracker) reports the
    // real focus, so each value applies as is.
    password_ime_.Set(flutter_controller_->view()->GetNativeWindow(), *enabled);
    result->Success();
  });
  ConfigureRelativeMouse();
  SetChildContent(flutter_controller_->view()->GetNativeWindow(), !waiting_for_launch_);
  opening_.Fit();

  flutter_controller_->engine()->SetNextFrameCallback([&]() {
    first_frame_completed_ = true;
    if (!waiting_for_launch_) ShowFirstFrame();
  });

  // Flutter can complete the first frame before the "show window" callback is
  // registered. The following call ensures a frame is pending to ensure the
  // window is shown. It is a no-op if the first frame hasn't completed yet.
  flutter_controller_->ForceRedraw();

  session_started_ = true;
  return true;
}

namespace {
const char* DragOutName(multitap::DragOutEnd end) {
  switch (end) {
    case multitap::DragOutEnd::dropped: return "dropped";
    case multitap::DragOutEnd::back: return "back";
    case multitap::DragOutEnd::held: return "held";
    case multitap::DragOutEnd::cancelled: break;
  }
  return "cancelled";
}
}  // namespace

// file-drop-v1. Dart: watch {enabled} while it shows a desktop. To Dart: over {x, y} (physical pixels of the view), answered with
// {allowed, text, name}; left; drop {x, y, token, count}, the token naming the paths the clipboard worker holds (HoldDrop), or the files of
// another desktop's window (desktop-drag-v1; count 0, their list may still be on its way), with `from`, the name of that desktop.
// file-drag-v1. Dart: arm when the left button goes down in the picture, disarm; drag {owner, offerId}, the kept offer the press goes on
// with (answered started, back, cancelled or held). To Dart: outside {outside}; dragEnded {owner, offerId, result}.
void FlutterWindow::ConfigureFileDrop() {
  using V = flutter::EncodableValue;
  using M = flutter::EncodableMap;
  file_drop_channel_ = std::make_unique<flutter::MethodChannel<V>>(
      flutter_controller_->engine()->messenger(), "multitap/file-drop", &flutter::StandardMethodCodec::GetInstance());
  file_drop_channel_->SetMethodCallHandler([this](const auto& call, auto result) {
    const auto* args = std::get_if<M>(call.arguments());
    if (call.method_name() == "arm") { if (drag_out_) drag_out_->Arm(); result->Success(); return; }
    if (call.method_name() == "disarm") { if (drag_out_) drag_out_->Disarm(); result->Success(); return; }
    if (call.method_name() == "drag") {
      const auto text = [&](const char* key) {
        const auto found = args ? args->find(V(key)) : M::const_iterator{};
        const auto* string = args && found != args->end() ? std::get_if<std::string>(&found->second) : nullptr;
        return string ? *string : std::string();
      };
      const auto offer = text("offerId");
      auto end = std::optional(multitap::DragOutEnd::cancelled);
      if (drag_out_ && clipboard_worker_) end = drag_out_->Start(text("owner") + '/' + offer, clipboard_worker_->DragOffer(text("owner"), offer));
      result->Success(V(std::string(end ? DragOutName(*end) : "started")));
      return;
    }
    const auto value = args ? args->find(V("enabled")) : M::const_iterator{};
    const bool* enabled = args && value != args->end() ? std::get_if<bool>(&value->second) : nullptr;
    if (call.method_name() != "watch" || !enabled) { result->NotImplemented(); return; }
    if (!*enabled) { file_drop_.reset(); drag_out_.reset(); result->Success(V(false)); return; }
    if (!drag_out_) {
      multitap::DragOut::Hooks hooks;
      hooks.outside = [this](bool outside) {
        if (file_drop_channel_) file_drop_channel_->InvokeMethod("outside", std::make_unique<V>(M{{V("outside"), V(outside)}}));
      };
      hooks.ended = [this](const std::string& id, multitap::DragOutEnd end) {
        if (file_drop_channel_) file_drop_channel_->InvokeMethod("dragEnded",
            std::make_unique<V>(M{{V("owner"), V(id.substr(0, id.rfind('/')))}, {V("offerId"), V(id.substr(id.rfind('/') + 1))}, {V("result"), V(std::string(DragOutName(end)))}}));
      };
      drag_out_ = std::make_unique<multitap::DragOut>(GetHandle(), flutter_controller_->view()->GetNativeWindow(), std::move(hooks));
    }
    if (!file_drop_) {
      multitap::FileDropTarget::Hooks hooks;
      hooks.ask = [this](POINT at) {
        if (!file_drop_channel_) return;
        const auto answer = [target = std::weak_ptr<multitap::FileDropTarget>(file_drop_)](multitap::FileDropAnswer value) {
          if (const auto live = target.lock()) live->Answer(std::move(value));
        };
        file_drop_channel_->InvokeMethod("over", std::make_unique<V>(M{{V("x"), V(int64_t(at.x))}, {V("y"), V(int64_t(at.y))}}),
            std::make_unique<flutter::MethodResultFunctions<V>>(
                [answer](const V* reply) {
                  multitap::FileDropAnswer value;
                  if (const auto* map = reply ? std::get_if<M>(reply) : nullptr) {
                    const auto text = [&](const char* key) {
                      const auto found = map->find(V(key));
                      const auto* string = found == map->end() ? nullptr : std::get_if<std::string>(&found->second);
                      return string ? NoticeWide(*string) : std::wstring();
                    };
                    const auto allowed = map->find(V("allowed"));
                    if (const bool* yes = allowed == map->end() ? nullptr : std::get_if<bool>(&allowed->second)) value.allowed = *yes;
                    value.text = text("text"); value.name = text("name");
                  }
                  answer(std::move(value));
                },
                [answer](const std::string&, const std::string&, const V*) { answer({}); }, [answer] { answer({}); }));
      };
      // desktop-drag-v1: files dragged out of another desktop's window. This window's own stay its desktop's.
      hooks.dragged = [window = GetHandle()](IDataObject* data) {
        auto from = multitap::DragOut::From(data);
        multitap::FileDropTarget::Dragged dragged;
        dragged.ours = from.has_value();
        if (from && from->window != window) dragged.files = std::move(from->offer);
        return dragged;
      };
      const auto tell = [this](POINT at, int64_t token, int64_t count, const std::string& from = {}) {
        M values{{V("x"), V(int64_t(at.x))}, {V("y"), V(int64_t(at.y))}, {V("token"), V(token)}, {V("count"), V(count)}};
        if (!from.empty()) values[V("from")] = V(from);
        file_drop_channel_->InvokeMethod("drop", std::make_unique<V>(std::move(values)));
      };
      hooks.handed = [this, tell](POINT at, std::shared_ptr<multitap::clipboard::PullOffer> files) {
        if (!file_drop_channel_ || !clipboard_worker_) return;
        const auto from = files->madeIn();
        tell(at, clipboard_worker_->HoldDrop(std::move(files)), 0, from);
      };
      hooks.left = [this] { if (file_drop_channel_) file_drop_channel_->InvokeMethod("left", nullptr); };
      hooks.dropped = [this, tell](POINT at, std::vector<std::filesystem::path> paths) {
        if (!file_drop_channel_ || !clipboard_worker_) return;
        const auto count = int64_t(paths.size());
        tell(at, clipboard_worker_->HoldDrop(std::move(paths)), count);
      };
      file_drop_ = std::make_shared<multitap::FileDropTarget>(GetHandle(), flutter_controller_->view()->GetNativeWindow(),
          std::move(hooks), multitap::clipboard::maxEntries);
      if (!file_drop_->registered()) file_drop_.reset();
    }
    result->Success(V(file_drop_ != nullptr));
  });
}

void FlutterWindow::BindThumbnail() {
  if (!thumbnails_ || !thumbnail_target_ || !remote_media_) return;
  thumbnail_ticket_=std::make_shared<multitap::ThumbnailWriter::Ticket>(thumbnails_->Own(*thumbnail_target_));
  // Ordinary ends keep their last frame. A privacy revoke retires its exact
  // ticket before this callback; stale/failure frames then cannot publish.
  remote_media_->OnRetiredFrame([writer = thumbnails_, target = *thumbnail_target_,ticket=thumbnail_ticket_](auto frame) {
    writer->Submit(target, std::move(frame),*ticket);
  });
  SetTimer(GetHandle(), kThumbnailTimer, kThumbnailInterval, nullptr);
}

void FlutterWindow::NotePlace() {
  if (presentation_.fullscreen()) return;
  if (const auto now = multitap::session_place::Now(GetHandle())) place_.Moved(*now);
}

void FlutterWindow::SavePlace() {
  if (const auto place = place_.Take()) multitap::session_place::Save(session_key_, *place);
}

void FlutterWindow::OnDestroy() {
  // Win32Window::Create() first calls Destroy() even on a virgin object. There
  // is no native lifetime to retire yet: closing authentication or console
  // input here would permanently disable the newly created session window.
  // Real/partial creation and reentrant teardown must still run cleanup, and
  // an already retired object's state must never be reset for reuse.
  if(!GetHandle() && !flutter_controller_ && !session_started_ && !session_teardown_in_progress_) return;
  if(GetHandle())KillTimer(GetHandle(),kAuthenticationIdleTimer);
  if(GetHandle())multitap::RemoteInput::WatchSwitchKeys(GetHandle(),false);
  authentication_deadline_tick_=0;authentication_retired_=true;
  if (cloak_hook_) { UnhookWinEvent(cloak_hook_); cloak_hook_ = nullptr; }
  if (visibility_owner_ == this) visibility_owner_ = nullptr;
  if(console_webviews_){console_webviews_->CloseAll();console_webviews_.reset();}
  if(stream_size_queries_){stream_size_queries_->Close();stream_size_queries_.reset();}
  if(transfer_notice_alive_)transfer_notice_alive_->store(false);
  if(GetHandle()&&transfer_notice_observer_){
    multitap::TransferNotice::Shared().Detach(GetHandle(),transfer_notice_observer_);
    transfer_notice_observer_=0;
  }
  // Before any nested teardown pump: never leave the shared cursor clipped.
  relative_mouse_.Release();
  game_mouse_usb_.reset();
  gamepad_input_.reset();
  // The notification-area icon goes first, in every exit path (a normal exit,
  // the installer closing the app, logoff), so none stays behind.
  if (tray_channel_) tray_channel_->SetMethodCallHandler(nullptr);
  tray_channel_.reset();
  if (tray_) {
    tray_->Destroy();
    tray_.reset();
  }
  if (tray_icon_) {
    DestroyIcon(tray_icon_);
    tray_icon_ = nullptr;
  }
  if (session_teardown_in_progress_) return;
  struct Teardown {
    bool& flag;
    explicit Teardown(bool& value) : flag(value) { flag = true; }
    ~Teardown() { flag = false; }
  } teardown(session_teardown_in_progress_);
  const bool was_started = session_started_;
  if (was_started) SavePlace();
  session_started_ = false;
  if (was_started) {
    session_destroyed_ = true;
    sessions_closing_ = true;
    allow_session_windows_ = false;
  }
  // Teardown can run a nested message pump. Retire all inbound method
  // handlers before releasing any native owner or iterating sibling windows.
  const auto retire = [](const auto& channel) {
    if (channel) channel->SetMethodCallHandler(nullptr);
  };
  retire(sessions_channel_); retire(close_channel_); retire(window_channel_);
  retire(clipboard_channel_); retire(remote_channel_); retire(drive_channel_); retire(usb_channel_);
  retire(input_channel_); retire(credential_channel_); retire(relative_channel_);
  retire(print_channel_); retire(transfer_notice_channel_); retire(file_drop_channel_);
  // While the window still is one: Windows refers to it by its handle.
  file_drop_.reset();
  drag_out_.reset();
  relative_channel_.reset();
  if (GetHandle()) {
    KillTimer(GetHandle(), kSessionCloseTimer);
    KillTimer(GetHandle(), kThumbnailTimer);
  }
  // Pictures still queued are written by the writer's last owner; only the
  // notifications to this closing window stop.
  if (thumbnails_ && !session_owner_) thumbnails_->Detach();
  if (GetHandle()) KillTimer(GetHandle(), kSpareWindowTimer);
  if (spare_) spare_->Destroy();
  for (const auto& child : session_windows_) child->Destroy();
  if (sessions_close_result_) {
    auto result = std::move(sessions_close_result_);
    result->Error("window_closed", "The dashboard window was closed.");
  }
  if (sessions_channel_) sessions_channel_->SetMethodCallHandler(nullptr);
  sessions_channel_.reset();
  if (was_started) session_payload_ = flutter::EncodableValue();
  if (auto result = std::move(bootstrap_result_)) result->Error("window_closed", "The window closed before it was opened.");
  if (close_channel_) close_channel_->SetMethodCallHandler(nullptr);
  close_channel_.reset();
  if(clipboard_worker_)clipboard_worker_->ForegroundLost();
  clipboard_channel_.reset(); clipboard_worker_.reset();
  // The card and the taskbar progress of this window go with it; no callback into the closed channel runs afterwards.
  transfer_notice_channel_.reset();
  paste_target_channel_.reset(); paste_target_worker_.reset();
  file_drop_channel_.reset();
  print_channel_.reset(); print_worker_.reset();
  drive_channel_.reset(); drive_worker_.reset();
  // Every captured USB device goes back to Windows with the window.
  if (usb_worker_) usb_worker_->Shutdown();
  usb_channel_.reset(); usb_worker_.reset();
  RestorePresentation();
  if (window_events_) window_events_->SetStreamHandler(nullptr);
  update_worker_.reset();
  window_sink_.reset(); window_events_.reset(); window_channel_.reset();
  if (remote_input_) remote_input_->Capture(nullptr, false);
  // Before the view and the capture probe go away: restore and unsubclass.
  if (cursor_presenter_) cursor_presenter_->Detach();
  cursor_presenter_.reset();
  udp_media_.reset();
  remote_input_.reset(); direct_picture_.reset(); remote_media_.reset(); wlan_streaming_.Release();
  if (remote_events_) remote_events_->SetStreamHandler(nullptr);
  remote_sink_.reset(); remote_events_.reset(); remote_channel_.reset(); remote_registrar_.reset();
  password_ime_.Set(nullptr, false);
  input_channel_.reset();
  credential_channel_.reset();
  if (flutter_controller_) {
    flutter_controller_ = nullptr;
  }
#ifdef MULTITAP_SESSION_WINDOWS_QA
  // Simulate a nested parent timer at the exact boundary that used to look
  // empty: the child's HWND/engine are gone but OnDestroy has not unwound.
  if (was_started && session_owner_ && session_owner_->GetHandle() && !GetHandle()) {
    auto& owner = *session_owner_;
    ++owner.qa_teardown_checks_;
    const bool draining = owner.sessions_closing_;
    if (draining) ++owner.qa_teardown_drain_checks_;
    const bool guarded = owner.HasSessionWindows() && owner.SessionKeyClosing(session_key_);
    owner.CheckSessionWindowsClosed();
    if (!guarded || (draining && !owner.sessions_closing_)) ++owner.qa_teardown_failures_;
  }
#endif

  Win32Window::OnDestroy();
  if (was_started && session_owner_ && session_owner_->GetHandle())
    PostMessageW(session_owner_->GetHandle(), kSessionWindowsChanged, 0, 0);
}

void FlutterWindow::AuthenticationHuman() {
  auto* parent=session_owner_?session_owner_:this;
  if(!parent->CheckAuthenticationDeadline())return;
  if(authentication_retired_ || parent->authentication_retired_ || !AuthenticationOwnerValid(authentication_owner_) ||
      authentication_owner_!=parent->authentication_owner_ || !parent->sessions_channel_) return;
  const auto now=GetTickCount64();
  if(parent->authentication_activity_tick_ && now-parent->authentication_activity_tick_<250) return;
  parent->authentication_activity_tick_=now;
  using V=flutter::EncodableValue;using M=flutter::EncodableMap;
  parent->sessions_channel_->InvokeMethod("authenticationEvent",std::make_unique<V>(M{
    {V("owner"),V(authentication_owner_)},{V("kind"),V("human")}}));
}

void FlutterWindow::HideAuthentication() {
  authentication_retired_=true;
  DropSpareSoon();
  if(GetHandle())KillTimer(GetHandle(),kAuthenticationIdleTimer);authentication_deadline_tick_=0;
  for(const auto& child:session_windows_) if(child->authentication_owner_==authentication_owner_) {
    child->authentication_retired_=true;
    if(child->remote_input_)child->remote_input_->Capture(nullptr,false);
    child->relative_mouse_.End("focus");
    if(child->GetHandle())ShowWindow(child->GetHandle(),SW_HIDE);
    child->session_close_reason_="session_expired";
    if(child->GetHandle())PostMessageW(child->GetHandle(),kSessionWindowClose,0,0);
  }
  if(console_webviews_)console_webviews_->HideAll();
}

bool FlutterWindow::SetAuthenticationDeadline(std::optional<int64_t> remaining) {
  if(!GetHandle())return false;
  KillTimer(GetHandle(),kAuthenticationIdleTimer);authentication_deadline_tick_=0;
  if(remaining) {
    authentication_deadline_tick_=GetTickCount64()+static_cast<ULONGLONG>(*remaining);
    if(!SetTimer(GetHandle(),kAuthenticationIdleTimer,static_cast<UINT>(std::max<int64_t>(1,*remaining)),nullptr)) {
      HideAuthentication();
      using V=flutter::EncodableValue;using M=flutter::EncodableMap;
      if(sessions_channel_)sessions_channel_->InvokeMethod("authenticationEvent",std::make_unique<V>(M{
        {V("owner"),V(authentication_owner_)},{V("kind"),V("terminal")},{V("reason"),V("session_reauthentication_required")}}));
      return false;
    }
  }
  return true;
}

bool FlutterWindow::CheckAuthenticationDeadline() {
  if(authentication_retired_)return false;
  if(authentication_deadline_tick_ && GetTickCount64()>=authentication_deadline_tick_) {
    HideAuthentication();
    using V=flutter::EncodableValue;using M=flutter::EncodableMap;
    if(sessions_channel_)sessions_channel_->InvokeMethod("authenticationEvent",std::make_unique<V>(M{
      {V("owner"),V(authentication_owner_)},{V("kind"),V("terminal")},{V("reason"),V("session_idle_timeout")}}));
    return false;
  }
  return true;
}

LRESULT
FlutterWindow::MessageHandler(HWND hwnd, UINT const message,
                              WPARAM const wparam,
                              LPARAM const lparam) noexcept {
  // A window being moved or sized, an open menu and a message box run a loop of their own.
  if(message==WM_ENTERSIZEMOVE||message==WM_ENTERMENULOOP||message==WM_ENTERIDLE)multitap::HeldCalls::Get().Modal();
  if(!GetHandle()&&session_destroyed_)return 0;
  if(message==WM_TIMER && wparam==kAuthenticationIdleTimer){CheckAuthenticationDeadline();return 0;}
  if(message==WM_TIMER && wparam==kSpareWindowTimer){KillTimer(hwnd,kSpareWindowTimer);spare_dropped_=true;if(spare_)spare_->Destroy();return 0;}
  if(message==WM_TIMER && wparam==kQuietExitTimer){KillTimer(hwnd,kQuietExitTimer);if(close_guard_.RequestClose())PostMessageW(hwnd,WM_CLOSE,0,0);return 0;}
  if(message==WM_ACTIVATE || message==WM_ACTIVATEAPP || message==WM_SHOWWINDOW)
    (session_owner_?session_owner_:this)->CheckAuthenticationDeadline();
  // Also drain completion on the next window message if PostMessage hit a full
  // queue. No worker thread calls Flutter or keeps a window/engine pointer.
  if(update_worker_)update_worker_->Complete();
  // Logoff and shutdown are never blocked and never ask anything; the tray
  // icon goes quietly, the connections and the sign-in end at the server
  // within kSessionEndWaitMs (Windows ends the process itself).
  {
    LRESULT end_result = 0;
    if (multitap::close::HandleSessionEnd(message, wparam, session_ending_, end_result,
        [this] {
          if (tray_) tray_->RemoveIcon();
          (session_owner_ ? session_owner_ : this)->FinishBeforeSessionEnds();
        })) return end_result;
    // A close that arrives while Windows ends the session passes every question.
    if (message == WM_CLOSE && session_ending_) close_guard_.RequestClose();
  }
  if (message == WM_SIZE) opening_.Fit();
  if (message == WM_SIZE && wparam == SIZE_MINIMIZED && !session_owner_ && opened_ms == -1) opened_ms = -2;
  // Hidden windows (backlog #62): any move, resize, minimize, show, z-order or
  // activation change of this client's windows can hide or reveal a session.
  if (message == WM_WINDOWPOSCHANGED || message == WM_SIZE || message == WM_SHOWWINDOW ||
      message == WM_ACTIVATE || message == WM_DISPLAYCHANGE) {
    (session_owner_ ? session_owner_ : this)->UpdateSessionVisibility();
  }
  if (tray_enabled_) {
    if (message == WM_ACTIVATE) {
      // Clicking the tray icon moves the foreground to the taskbar: remember
      // that, so the same click can put this window away (TrayToggle).
      wchar_t activated[64]{};
      const bool by_tray = LOWORD(wparam) == WA_INACTIVE && lparam &&
          GetClassNameW(reinterpret_cast<HWND>(lparam), activated, 64) &&
          multitap::tray::IsShellTrayClass(activated);
      tray_deactivated_tick_ = by_tray ? GetTickCount64() : 0;
    }
    if (message == WM_SHOWWINDOW && !lparam) {
      // Shown by anyone (the second launch, a balloon click, the tray): it is
      // out of the tray, and Flutter paints again.
      hidden_to_tray_ = wparam == FALSE;
      if (wparam && flutter_controller_) flutter_controller_->ForceRedraw();
    }
    // X, Alt+F4, the system menu: rest in the tray (or ask, without a tray icon).
    if (message == WM_SYSCOMMAND && (wparam & 0xFFF0) == SC_CLOSE) {
      switch (multitap::close::Decide(multitap::close::Origin::kUserClose, CloseState())) {
        case multitap::close::Action::kHideToTray: HideToTray(); return 0;
        case multitap::close::Action::kAskApp: AskToExit(); return 0;
        default: break;
      }
    }
    // A plain WM_CLOSE is a request to exit: 완전 종료, the installer, Task
    // Manager. Nothing open: exit now. Connections that would end: confirm.
    if (message == WM_CLOSE && !session_owner_) {
      switch (multitap::close::Decide(multitap::close::Origin::kQuitRequest, CloseState())) {
        case multitap::close::Action::kExit: if (QuietExit()) return 0; close_guard_.RequestClose(); break;
        case multitap::close::Action::kAskApp: AskToExit(); return 0;
        default: break;
      }
    }
  }
  // First, so deactivation and modal loops release the clip before anyone else.
  if(message==WM_INPUT && relative_mouse_.engaged() &&
      GetAncestor(GetForegroundWindow(),GA_ROOT)==GetHandle()) {
    RAWINPUT input{};UINT size=sizeof(input);
    if(GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam),RID_INPUT,&input,&size,sizeof(RAWINPUTHEADER))!=UINT(-1) &&
        size>=sizeof(RAWINPUTHEADER)+sizeof(RAWMOUSE) && input.header.dwType==RIM_TYPEMOUSE && input.header.hDevice &&
        (input.data.mouse.lLastX || input.data.mouse.lLastY || input.data.mouse.usButtonFlags)) AuthenticationHuman();
  }
  if (relative_mouse_.HandleMessage(hwnd, message, wparam, lparam)) return 0;
  if (game_mouse_usb_ && game_mouse_usb_->HandleMessage(message)) return 0;
  // gamepad-v1: a pad moved while this window is in front is input for the idle sign-out, as a key or the mouse.
  if (bool human = false; gamepad_input_ && gamepad_input_->HandleMessage(message, &human)) {
    if (human && GetAncestor(GetForegroundWindow(), GA_ROOT) == GetHandle()) AuthenticationHuman();
    return 0;
  }
  if (message == multitap::kRelativeMouseToggleMessage) {
    // A queued chord belongs to the capture/arming epoch that posted it.
    // Never release or toggle a successor session after focus or ownership
    // changed while the message waited in the native queue.
    if (!remote_input_ || !remote_input_->RelativeTogglePending(wparam) ||
        GetAncestor(GetForegroundWindow(), GA_ROOT) != GetHandle()) return 0;
    // Here first: the release key must work even if Dart does not answer.
    if (relative_mouse_.engaged()) {
      relative_mouse_.Release();
      PointerBack();
    }
    if (relative_channel_) relative_channel_->InvokeMethod("toggle", nullptr);
    return 0;
  }
  if (message == WM_DISPLAYCHANGE) {
    presentation_.Refresh(hwnd);
    if (window_sink_) window_sink_->Success(flutter::EncodableValue(
      flutter::EncodableMap{{flutter::EncodableValue("type"), flutter::EncodableValue("displayLayoutChanged")}}));
    // Its place was chosen for the screens that were there.
    DropSpareSoon();
  }
  if (session_owner_) {
    if (message == WM_WINDOWPOSCHANGED) NotePlace();
    if (message == WM_DISPLAYCHANGE) place_.DisplaysChanged();
    if (message == WM_EXITSIZEMOVE) {
      place_.Placed();
      NotePlace();
      SavePlace();
    }
  }
  // A border/caption drag: the remote view asks for the final size once it
  // ends instead of renegotiating on every pause of the drag.
  if ((message == WM_ENTERSIZEMOVE || message == WM_EXITSIZEMOVE) && window_sink_) {
    window_sink_->Success(flutter::EncodableValue(flutter::EncodableMap{
      {flutter::EncodableValue("type"), flutter::EncodableValue("sizeMove")},
      {flutter::EncodableValue("active"), flutter::EncodableValue(message == WM_ENTERSIZEMOVE)}}));
  }
  if (message == kSessionWindowsChanged || (message == WM_TIMER && wparam == kSessionCloseTimer)) {
    UpdateTrayTooltip();
    CheckSessionWindowsClosed(); return 0;
  }
  if (message == kSessionWindowClose) { DeliverSessionClose(); return 0; }
  if (message == WM_TIMER && wparam == kThumbnailTimer) { CaptureThumbnail(); return 0; }
  if (message == multitap::ThumbnailWriter::completed_message) {
    DeliverThumbnails();
    CheckSessionWindowsClosed();
    return 0;
  }
  // The app asks in its own dialog (every exit is confirmed) and
  // is told whether remote windows would close too.
  if (message == WM_CLOSE && !session_owner_ && close_guard_.BlocksClose()) {
    if (close_channel_) {
      flutter::EncodableMap request{{flutter::EncodableValue("sessions"), flutter::EncodableValue(HasSessionWindows())}};
      close_channel_->InvokeMethod("requested", std::make_unique<flutter::EncodableValue>(std::move(request)));
    }
    return 0;
  }
  if (message == WM_CLOSE && !session_owner_ && HasSessionWindows()) {
    if (sessions_closing_) return 0;
    // Confirmed in the app already; the native question only when the app
    // does not ask (for example before it started).
    if (close_guard_.Dirty() || MessageBoxW(hwnd, multitap::Tr(L"열려 있는 연결을 모두 끊고 Multitap을 종료할까요?", L"Disconnect all open connections and quit Multitap?"),
        multitap::Tr(L"Multitap 종료", L"Quit Multitap"), MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES)
      RequestSessionWindowsClose("application_close", true);
    return 0;
  }
  if (message == WM_CLOSE && session_owner_ && close_guard_.BlocksClose()) {
    if (close_channel_) close_channel_->InvokeMethod("requested", nullptr);
    return 0;
  }
  if (message == multitap::UsbCaptureChannel::completed_message) {
    if (usb_worker_) usb_worker_->Complete();
    return 0;
  }
  if (message == multitap::ClientDriveChannel::completed_message) {
    if (drive_worker_) drive_worker_->Complete();
    return 0;
  }
  if (message == multitap::ClientClipboardChannel::completed_message) {
    if (clipboard_worker_) clipboard_worker_->Complete();
    return 0;
  }
  if (message == multitap::ClientClipboardChannel::pull_message) {
    if (clipboard_worker_) clipboard_worker_->DeliverPullEvents();
    return 0;
  }
  if (message == multitap::DragOut::message) {
    if (drag_out_) drag_out_->Finished();
    return 0;
  }
  if (message == WM_TIMER && wparam == multitap::DragOut::timer) {
    if (drag_out_) drag_out_->Tick();
    return 0;
  }
  if (message == multitap::ClientPrintChannel::completed_message) {
    if (print_worker_) print_worker_->Complete();
    return 0;
  }
  if (message == multitap::PasteTargetChannel::completed_message) {
    if (paste_target_worker_) paste_target_worker_->Complete();
    return 0;
  }
  if(message==multitap::StreamSizeQueryChannel::completed_message){if(stream_size_queries_)stream_size_queries_->Complete();return 0;}
  if(message==WM_TIMER&&wparam==multitap::StreamSizeQueryChannel::timeout_timer){if(stream_size_queries_)stream_size_queries_->Expire();return 0;}
  if(message==WM_CLIPBOARDUPDATE) {
    if(clipboard_worker_)clipboard_worker_->ClipboardChanged();
    return 0;
  }
  if(message==multitap::ProductUpdateTask::completed_message){if(update_worker_)update_worker_->Complete();return 0;}
  // The installer accepted the update: close now, without the close
  // questions (the update was the confirmed step, and it said that open
  // connections end). It asks this app itself too (setup-close-v1, below), and
  // that can come first: an exit under way is left to finish.
  if(message==multitap::ProductUpdateTask::close_message){
    if(!session_owner_&&update_worker_&&update_worker_->Busy()&&!quiet_exit_pending_){
      // With a remote window open, staying open would let the installer
      // terminate the app mid-stream (mouse lock, cursor and pending
      // clipboard left behind for the relaunched version). So every remote
      // window closes through its normal cleanup first; the dashboard
      // closes when the last one is gone (CheckSessionWindowsClosed).
      if(HasSessionWindows()){close_for_update_=true;if(!sessions_closing_)RequestSessionWindowsClose("application_close",false);}
      else{ShowWindow(hwnd,SW_HIDE);if(!QuietExit())DestroyWindow(hwnd);}
    }
    return 0;
  }
  // setup-close-v1: the installer or the uninstaller closes the app; its own
  // page already said that open windows close and connections end. Like the
  // app's own update, every remote window ends through its normal cleanup first
  // and nothing is asked; the answer tells the setup to wait for that.
  if (const UINT setup_close = multitap::setup_close::Message(); setup_close && message == setup_close) {
    switch (multitap::close::Decide(multitap::close::Origin::kSetupClose, CloseState())) {
      case multitap::close::Action::kCloseSessions:
        close_for_setup_ = true;
        if (!sessions_closing_) RequestSessionWindowsClose("application_close", false);
        return multitap::setup_close::kAccepted;
      case multitap::close::Action::kExit:
        if (!quiet_exit_pending_) { ShowWindow(hwnd, SW_HIDE); if (!QuietExit()) DestroyWindow(hwnd); }
        return multitap::setup_close::kAccepted;
      default: return 0;
    }
  }
  // Alt let go of after Ctrl+Alt+Shift+Tab, with the Tab kept from Windows,
  // looks like Alt alone: Windows would open the window's own menu for it and
  // give that the next keys. Alt+Space still opens it.
  if (message == WM_SYSCOMMAND && (wparam & 0xFFF0) == SC_KEYMENU && lparam == 0) return 0;
  if (message == multitap::kNextDesktopMessage) {
    // Ctrl+Alt+Shift+Tab; a second one can come from the window left first.
    (session_owner_ ? session_owner_ : this)->SwitchSessionWindow(this);
    return 0;
  }
  if ((message == WM_HOTKEY && wparam == 4312) || message == kReleaseKey) {
    if (remote_input_) remote_input_->Capture(nullptr, false);
    if (cursor_presenter_) cursor_presenter_->Refresh();
    // Over every monitor the window stays as it is: one of any other size
    // cannot show this connection's two screens. Dart hears that the picture
    // had the keyboard, so that the window has it again once it comes back.
    if (presentation_.all_monitors()) {
      if (message == kReleaseKey && window_sink_) {
        using V = flutter::EncodableValue;
        window_sink_->Success(V(flutter::EncodableMap{{V("type"), V("keyboardReleased")}}));
      }
      return 0;
    }
    // session-mode-v1: only here did the user leave full screen; the restore
    // of a closing window says nothing about how they want it next time.
    const bool left_fullscreen = presentation_.fullscreen();
    RestorePresentation();
    if (left_fullscreen && !presentation_.fullscreen() && window_sink_) {
      using V = flutter::EncodableValue;
      window_sink_->Success(V(flutter::EncodableMap{{V("type"), V("restoredByUser")}}));
    }
    return 0;
  }
  if (message == WM_ACTIVATEAPP && flutter_controller_) {
    const bool foreground = wparam && GetAncestor(GetForegroundWindow(), GA_ROOT) == hwnd;
    password_ime_.Activate(flutter_controller_->view()->GetNativeWindow(), foreground);
    if (!foreground) ReleaseForegroundOwnership();
    else if (presentation_.fullscreen())
      RegisterHotKey(hwnd, 4312, MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_NOREPEAT, VK_F12);
  }
  if (message == WM_ACTIVATE && flutter_controller_) {
    const bool foreground = LOWORD(wparam) != WA_INACTIVE &&
        GetAncestor(GetForegroundWindow(), GA_ROOT) == hwnd;
    password_ime_.Activate(flutter_controller_->view()->GetNativeWindow(), foreground);
    multitap::RemoteInput::WatchSwitchKeys(hwnd, foreground && (session_owner_ || LatestSessionWindow()));
    if (!foreground) ReleaseForegroundOwnership();
    else if (presentation_.fullscreen())
      RegisterHotKey(hwnd, 4312, MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_NOREPEAT, VK_F12);
    // Win32Window's default WM_ACTIVATE always focuses its child, including
    // WA_INACTIVE; that would steal focus back from a sibling session window.
    if (!foreground) {
      flutter_controller_->HandleTopLevelWindowProc(hwnd, message, wparam, lparam);
      return 0;
    }
  }
  // Maximize of a remote view (button, caption double-click) means fullscreen,
  // like a remote desktop client; Dart applies it through its normal display
  // mode path so viewport resolution, confinement and hotkeys follow.
  if (maximize_to_fullscreen_ && !presentation_.fullscreen() && window_sink_) {
    const bool maximize = message == WM_SYSCOMMAND && (wparam & 0xFFF0) == SC_MAXIMIZE;
    // Win+Up and snapping to the top edge maximize without SC_MAXIMIZE.
    const bool maximized = message == WM_SIZE && wparam == SIZE_MAXIMIZED;
    if (maximize || maximized) {
      using V = flutter::EncodableValue;
      window_sink_->Success(V(flutter::EncodableMap{{V("type"), V("maximizeRequested")}}));
      if (maximize) return 0;
    }
  }
  // Give Flutter, including plugins, an opportunity to handle window messages.
  if (flutter_controller_) {
    std::optional<LRESULT> result =
        flutter_controller_->HandleTopLevelWindowProc(hwnd, message, wparam,
                                                      lparam);
    if (result) {
      return *result;
    }
  }

  switch (message) {
    case WM_DPICHANGED:
      if (presentation_.fullscreen() && presentation_.Refresh(hwnd)) return 0;
      break;
    case WM_FONTCHANGE:
      if (flutter_controller_) flutter_controller_->engine()->ReloadSystemFonts();
      break;
  }

  return Win32Window::MessageHandler(hwnd, message, wparam, lparam);
}

// --- the notification-area icon (main client window) ---------------------------

int FlutterWindow::OpenSessionWindowCount() const {
  return static_cast<int>(console_webviews_?console_webviews_->Count():0)+static_cast<int>(std::count_if(session_windows_.begin(), session_windows_.end(),
      [](const auto& child) { return child->GetHandle() != nullptr; }));
}

multitap::close::State FlutterWindow::CloseState() const {
  multitap::close::State state;
  state.tray_enabled = tray_enabled_;
  state.tray_ready = tray_ && tray_->icon_added();
  state.allowed = !close_guard_.BlocksClose();
  state.sessions = HasSessionWindows();
  state.session_ending = session_ending_;
  return state;
}

void FlutterWindow::ConfigureTray() {
#if !defined(MULTITAP_WINDOW_LAYOUT_QA) && !defined(MULTITAP_SESSION_WINDOWS_QA)
  // Only the client's main window: not remote session windows, not Host settings.
  if (session_owner_ || !allow_session_windows_ || host_settings_ || !GetHandle()) return;
  tray_enabled_ = true;
  const UINT dpi = GetDpiForWindow(GetHandle());
  tray_icon_ = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
      GetSystemMetricsForDpi(SM_CXSMICON, dpi ? dpi : 96), GetSystemMetricsForDpi(SM_CYSMICON, dpi ? dpi : 96),
      LR_DEFAULTCOLOR));
  if (!tray_icon_) tray_icon_ = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
  // (Delegate is a private base: the conversion has to happen in this member.)
  tray_.reset(new multitap::tray::Host(tray_shell_, *this, tray_icon_, dark_appearance()));
  // No icon (Explorer is not running yet) is not fatal: the window keeps
  // asking before it closes, and the icon is added when the taskbar appears.
  tray_->Create(multitap::tray::Tooltip(0));
  tray_channel_ = std::make_unique<flutter::MethodChannel<flutter::EncodableValue>>(
      flutter_controller_->engine()->messenger(), "multitap/tray", &flutter::StandardMethodCodec::GetInstance());
  tray_channel_->SetMethodCallHandler([this](const auto& call, auto result) {
    const multitap::HeldCalls::Span held(multitap::HeldCalls::kTray);
    using V = flutter::EncodableValue;
    if (call.method_name() == "balloon") {
      // Only while the window rests in the tray: a visible window needs no balloon.
      const auto* args = std::get_if<flutter::EncodableMap>(call.arguments());
      const auto* title = args ? CredentialArgument(*args, "title") : nullptr;
      const auto* text = args ? CredentialArgument(*args, "text") : nullptr;
      const auto wide_title = title ? SessionWindowTitle(*title) : std::wstring();
      const auto wide_text = text ? SessionWindowTitle(*text) : std::wstring();
      if (wide_title.empty() || wide_text.empty() || wide_title.size() > 63 || wide_text.size() > 127) {
        result->Error("invalid_arguments", "A short title and text are required."); return;
      }
      const bool show = tray_ && hidden_to_tray_ && tray_->icon_added();
      if (show) tray_->Balloon(wide_title, wide_text);
      result->Success(V(show)); return;
    }
    if (call.method_name() == "desktops") {
      // tray-desktops-v1: the desktops the menu offers. A list this cannot
      // read leaves none in the menu, never the previous account's.
      auto rows = TrayDesktopRows(call.arguments());
      const bool taken = rows.has_value();
      if (tray_) tray_->SetDesktops(taken ? std::move(*rows) : std::vector<multitap::tray::DesktopRow>());
      if (taken) result->Success();
      else result->Error("invalid_arguments", "A short list of desktops is required.");
      return;
    }
    result->NotImplemented();
  });
#endif
}

void FlutterWindow::UpdateTrayTooltip() {
  TellNextDesktops();
  if (tray_) tray_->SetTooltip(multitap::tray::Tooltip(OpenSessionWindowCount()));
}

void FlutterWindow::HideToTray() {
  if (!GetHandle()) return;
  hidden_to_tray_ = true;
  ShowWindow(GetHandle(), SW_HIDE);
  UpdateTrayTooltip();
  if (tray_channel_) tray_channel_->InvokeMethod("hidden", nullptr);
}

void FlutterWindow::RestoreFromTray() {
  const HWND window = GetHandle();
  if (!window) return;
  ShowWindow(window, IsIconic(window) ? SW_RESTORE : SW_SHOW);
  BringWindowToTop(window);
  SetForegroundWindow(window);
}

void FlutterWindow::AskToExit() {
  if (sessions_closing_ || !GetHandle()) return;
  // Before the app is listening there is nothing to ask in: close as the
  // window always did.
  if (!close_guard_.Dirty() || !close_channel_) {
    if (close_guard_.RequestClose()) PostMessageW(GetHandle(), WM_CLOSE, 0, 0);
    return;
  }
  RestoreFromTray();
  flutter::EncodableMap request{{flutter::EncodableValue("sessions"), flutter::EncodableValue(HasSessionWindows())}};
  close_channel_->InvokeMethod("requested", std::make_unique<flutter::EncodableValue>(std::move(request)));
}

// A quit with nothing open: the app ends its sign-in at the server first
// (left alive, the next sign-in on this PC would ask to sign out "another
// place"), without a question, and then closes through the close channel.
// Only while the app listens (it set the guard dirty), once per quit, and
// never longer than kQuietExitMs. False: close as before.
bool FlutterWindow::QuietExit() {
  const HWND window = GetHandle();
  if (!window || quiet_exit_pending_ || !close_guard_.Dirty() || !close_channel_) return false;
  quiet_exit_pending_ = true;
  if (leaving_) leaving_();
  flutter::EncodableMap request{{flutter::EncodableValue("sessions"), flutter::EncodableValue(false)},
                                {flutter::EncodableValue("quiet"), flutter::EncodableValue(true)}};
  close_channel_->InvokeMethod("requested", std::make_unique<flutter::EncodableValue>(std::move(request)));
  SetTimer(window, kQuietExitTimer, kQuietExitMs, nullptr);
  return true;
}

// Windows is logging off or shutting down, and whichever of this app's windows
// hears it first runs this for the main window: the app's quiet exit (each
// remote window ends its connection, then the sign-in ends) while this
// thread's messages are pumped, for at most kSessionEndWaitMs. Child objects
// are only collected by the outer loop, so a window that closes meanwhile
// stays valid; this window is not closed here.
void FlutterWindow::FinishBeforeSessionEnds() {
  multitap::close::WaitBeforeSessionEnds(
      session_end_started_,
      [this] {
        if (!GetHandle() || !close_channel_ || !close_guard_.Dirty()) return false;
        session_end_waiting_ = true;
        flutter::EncodableMap request{{flutter::EncodableValue("sessions"), flutter::EncodableValue(HasSessionWindows())},
                                      {flutter::EncodableValue("quiet"), flutter::EncodableValue(true)},
                                      {flutter::EncodableValue("ending"), flutter::EncodableValue(true)}};
        close_channel_->InvokeMethod("requested", std::make_unique<flutter::EncodableValue>(std::move(request)));
        return true;
      },
      [this] { return session_end_answered_; }, kSessionEndWaitMs);
  session_end_waiting_ = false;
}

void FlutterWindow::TrayToggle() {
  const HWND window = GetHandle();
  if (!window) return;
  const bool recent = tray_deactivated_tick_ != 0 && GetTickCount64() - tray_deactivated_tick_ < 1500;
  if (multitap::tray::DecideToggle(IsWindowVisible(window) != FALSE, IsIconic(window) != FALSE, recent) ==
      multitap::tray::Toggle::kHide)
    HideToTray();
  else
    RestoreFromTray();
}

void FlutterWindow::TrayOpen() { RestoreFromTray(); }

bool FlutterWindow::SessionUsable() const {
  return GetHandle() && !session_teardown_in_progress_ && !authentication_retired_;
}

FlutterWindow* FlutterWindow::OpenSessionWindow(const std::string& key) const {
  for (const auto& child : session_windows_)
    if (child->session_key_ == key && child->SessionUsable()) return child.get();
  return nullptr;
}

void FlutterWindow::BringForward(HWND window) {
#ifndef MULTITAP_SESSION_WINDOWS_QA
  ShowWindow(window, IsIconic(window) ? SW_RESTORE : SW_SHOW);
  // A window behind its own dialog (Windows' folder picker) takes no keys.
  const HWND dialog = IsWindowEnabled(window) ? nullptr : GetLastActivePopup(window);
  const HWND front = dialog ? dialog : window;
  BringWindowToTop(front);
  SetForegroundWindow(front);
#else
  (void)window;
#endif
}

FlutterWindow* FlutterWindow::NextSessionWindow(const FlutterWindow* from) const {
  const auto at = std::find_if(session_windows_.begin(), session_windows_.end(),
      [&](const auto& child) { return child.get() == from; });
  if (at == session_windows_.end()) return nullptr;
  const size_t here = static_cast<size_t>(at - session_windows_.begin());
  const size_t next = multitap::NextWindow(session_windows_.size(), here,
      [&](size_t i) { return session_windows_[i]->SwitchTarget(); });
  return next == here ? nullptr : session_windows_[next].get();
}

FlutterWindow* FlutterWindow::LatestSessionWindow() const {
  struct Search { const FlutterWindow* dashboard; FlutterWindow* found; } search{this, nullptr};
  // Windows lists the windows from the front to the back, minimized ones last.
  EnumThreadWindows(GetCurrentThreadId(), [](HWND window, LPARAM data) -> BOOL {
    auto& search = *reinterpret_cast<Search*>(data);
    for (const auto& child : search.dashboard->session_windows_)
      if (child->GetHandle() == window && child->SwitchTarget()) search.found = child.get();
    return !search.found;
  }, reinterpret_cast<LPARAM>(&search));
  return search.found;
}

// desktop-switch-v1. The keys can be pressed again before the first press is
// done with: they go on from the window of this app that is in front by then.
// With no other remote window the list of desktops comes up, where one is
// opened, and from the list the keys go back to the remote window used last.
void FlutterWindow::SwitchSessionWindow(const FlutterWindow* from) {
  // Behind its own dialog a window counts as in front.
  const HWND front = GetAncestor(GetForegroundWindow(), GA_ROOTOWNER);
  if (front && front == GetHandle()) from = this;
  for (const auto& child : session_windows_)
    if (child->GetHandle() && child->GetHandle() == front) from = child.get();
#ifndef MULTITAP_SESSION_WINDOWS_QA
  // Another program is in front by now: it stays there.
  if (from->GetHandle() != front) return;
#endif
  auto* const next = from == this ? LatestSessionWindow() : NextSessionWindow(from);
  if (!next) { if (from != this) RestoreFromTray(); return; }
  LeadTo(next);
}

// The user asked for this window (the shortcut, its card, the tray menu): the
// keyboard goes along, also when it was outside the picture as it was left.
void FlutterWindow::LeadTo(FlutterWindow* window, bool connect) {
  BringForward(window->GetHandle());
  if (window->window_sink_) {
    using V = flutter::EncodableValue;
    window->window_sink_->Success(V(flutter::EncodableMap{{V("type"), V("switchedTo")}, {V("connect"), V(connect)}}));
  }
}

void FlutterWindow::TellNextDesktops() {
  for (const auto& child : session_windows_) child->TellNextDesktop();
  // The list may be in front while a remote window opens or closes.
  if (GetHandle() && GetAncestor(GetForegroundWindow(), GA_ROOT) == GetHandle())
    multitap::RemoteInput::WatchSwitchKeys(GetHandle(), LatestSessionWindow() != nullptr);
}

void FlutterWindow::TellNextDesktop() {
  if (!session_owner_ || !window_sink_ || !SessionUsable()) return;
  const auto* const next = session_owner_->NextSessionWindow(this);
  const std::string name = next ? next->session_name_ : std::string();
  if (told_next_ == name) return;
  told_next_ = name;
  using V = flutter::EncodableValue;
  window_sink_->Success(V(flutter::EncodableMap{{V("type"), V("nextDesktop")}, {V("name"), name.empty() ? V() : V(name)}}));
}

bool FlutterWindow::TrayDesktopOpen(const std::string& key) { return OpenSessionWindow(key) != nullptr; }

// A desktop's row in the tray menu. Its open window comes to the front; for
// any other the app's window does, and the app asks there before it connects.
void FlutterWindow::TrayDesktop(const multitap::tray::DesktopRow& desktop) {
  if (auto* const open = OpenSessionWindow(desktop.key)) return LeadTo(open);
  RestoreFromTray();
  if (tray_channel_)
    tray_channel_->InvokeMethod("desktop", std::make_unique<flutter::EncodableValue>(desktop.id));
}

// 완전 종료 from the tray menu: a quit request like any other (exits at once
// when nothing is open, asks first when remote connections would end).
void FlutterWindow::TrayExit() {
  if (GetHandle()) PostMessageW(GetHandle(), WM_CLOSE, 0, 0);
}

void FlutterWindow::CaptureThumbnail() {
  if (!thumbnails_ || !thumbnail_target_ || !remote_media_) return;
  int64_t lease = 0;
  uint64_t serial = 0;
  auto frame = remote_media_->Latest(lease, serial);
  // An idle stream that published nothing new is not encoded again.
  if (!frame || (lease == thumbnail_lease_ && serial == thumbnail_serial_)) return;
  if (thumbnail_ticket_&&thumbnails_->Submit(*thumbnail_target_, std::move(frame),*thumbnail_ticket_)) {
    thumbnail_lease_ = lease;
    thumbnail_serial_ = serial;
  }
}

void FlutterWindow::DeliverThumbnails() {
  if (session_owner_ || !thumbnails_) return;
  using V = flutter::EncodableValue;
  // Only identifiers cross to Dart; the pictures stay in the files.
  for (auto& notice : thumbnails_->TakeNotices()) {
    if (sessions_channel_)
      sessions_channel_->InvokeMethod("thumbnailUpdated", std::make_unique<V>(flutter::EncodableMap{
          {V("key"), V(std::move(notice.key))}, {V("desktopId"), V(std::move(notice.desktop))},
          {V("epoch"),V(std::move(notice.epoch))},
          {V("generation"),V(static_cast<int64_t>(notice.ticket.stamp))},{V("invalidated"),V(notice.invalidated)}}));
  }
}

void FlutterWindow::ReleaseForegroundOwnership() {
  if (clipboard_worker_) clipboard_worker_->ForegroundLost();
  if (remote_input_) remote_input_->Leave();
  if (cursor_presenter_) cursor_presenter_->Refresh();
  UnregisterHotKey(GetHandle(), 4312);
}

// A media start/stop releases input capture and retires every cursor shape.
void FlutterWindow::ResetRemoteInput() {
  relative_mouse_.End("focus");
  if (remote_input_) remote_input_->Capture(nullptr, false);
  if (cursor_presenter_) cursor_presenter_->Reset();
}

void FlutterWindow::RestorePresentation() {
  if (!GetHandle()) return;
  UnregisterHotKey(GetHandle(), 4312);
  presentation_.Set(GetHandle(), false);
  if (window_sink_) window_sink_->Success(flutter::EncodableValue(false));
}

void FlutterWindow::PointerBack() {
  if (!cursor_presenter_) return;
  if (relative_mouse_.stays()) cursor_presenter_->Refresh();
  else cursor_presenter_->MoveToRemote();
}

// "engage": capture now, or false when this window cannot be sure of it.
// "hold", "stand" (pointer-hold-v1): the pointer held in the picture as it is,
// and movement while the desktop's application takes nothing else.
// "release": Dart ended it. "armKey" {bool}: Ctrl+Alt+Shift+Z stays local.
// Native "released" {reason}: capture ended here. Native "toggle": the key.
void FlutterWindow::ConfigureRelativeMouse() {
  using V = flutter::EncodableValue;
  relative_channel_ = std::make_unique<flutter::MethodChannel<V>>(
      flutter_controller_->engine()->messenger(), "multitap/relative-mouse",
      &flutter::StandardMethodCodec::GetInstance());
  relative_mouse_.Bind(
      [this](int dx, int dy) {
        const auto lease = remote_media_ ? remote_media_->Lease() : 0;
        if (!remote_sink_ || lease <= 0) return;
        remote_sink_->Success(V(flutter::EncodableMap{
            {V("type"), V("input")}, {V("event"), V("moveRelative")},
            {V("dx"), V(dx)}, {V("dy"), V(dy)}, {V("lease"), V(lease)}}));
      },
      [this](const char* reason) {
        PointerBack();
        if (relative_channel_) relative_channel_->InvokeMethod("released", std::make_unique<V>(reason));
      });
  relative_channel_->SetMethodCallHandler([this](const auto& call, auto result) {
    const multitap::HeldCalls::Span held(multitap::HeldCalls::kRelativeMouse);
    if (call.method_name() == "release") {
      if (relative_mouse_.engaged()) {
        relative_mouse_.Release();
        PointerBack();
      }
      result->Success();
      return;
    }
    if (call.method_name() == "armKey") {
      const auto* armed = std::get_if<bool>(call.arguments());
      if (!armed) { result->Error("invalid_arguments", "Expected a boolean."); return; }
      if (remote_input_) remote_input_->SetRelativeToggle(*armed);
      result->Success();
      return;
    }
    const auto* args = std::get_if<flutter::EncodableMap>(call.arguments());
    const auto flag = [args](const char* key) {
      if (!args) return false;
      const auto found = args->find(V(key));
      const auto* value = found == args->end() ? nullptr : std::get_if<bool>(&found->second);
      return value && *value;
    };
    const auto number = [args](const char* key, double& out) {
      if (!args) return false;
      const auto found = args->find(V(key));
      if (found == args->end()) return false;
      if (const auto* value = std::get_if<double>(&found->second)) { out = *value; return true; }
      if (const auto* value = std::get_if<int32_t>(&found->second)) { out = *value; return true; }
      return false;
    };
    // The picture of the arguments {left, top, width, height}, logical pixels of
    // this window's client area, on the screen.
    const auto picture = [&](double margin) -> std::optional<RECT> {
      multitap::LogicalRect rect;
      RECT client{};
      POINT origin{};
      if (!number("left", rect.left) || !number("top", rect.top) || !number("width", rect.width) || !number("height", rect.height) ||
          !GetHandle() || !GetClientRect(GetHandle(), &client) || !ClientToScreen(GetHandle(), &origin)) return std::nullopt;
      return multitap::ConfinementRect(rect, GetDpiForWindow(GetHandle()), origin, SIZE{client.right - client.left, client.bottom - client.top}, margin);
    };
    const bool ready = session_owner_ && GetHandle() && remote_input_ && remote_input_->captured() &&
        remote_media_ && remote_media_->Lease() > 0 && !multitap::RemoteDesktopSession();
    if (call.method_name() == "hold") {
      // The whole picture, to its last pixel: a game scrolls there.
      const auto area = picture(0);
      result->Success(V(ready && area && relative_mouse_.Hold(GetHandle(), flutter_controller_->view()->GetNativeWindow(), *area)));
      return;
    }
    if (call.method_name() == "stand") {
      // "movement": true: the desktop's application takes movement. false: places again, from {x, y}. The room it
      // leaves the pointer, {roomLeft, roomTop, roomRight, roomBottom}, may change meanwhile. All of these are shares
      // of the picture as the Host names them.
      const auto area = picture(0);
      double x = 0, y = 0, left = 0, top = 0, right = 1, bottom = 1;
      number("roomLeft", left); number("roomTop", top); number("roomRight", right); number("roomBottom", bottom);
      const bool placed = number("x", x) && number("y", y);
      bool stands = false;
      if (area && relative_mouse_.holds()) {
        const POINT at = multitap::PictureSpot(*area, x, y);
        stands = relative_mouse_.Stand(flag("movement"), multitap::PictureRoom(*area, left, top, right, bottom), placed ? &at : nullptr);
        if (stands && cursor_presenter_) cursor_presenter_->Refresh();
      }
      result->Success(V(stands));
      return;
    }
    if (call.method_name() != "engage") { result->NotImplemented(); return; }
    // 0: refused; 1: movement as moveRelative (SendInput on the Host); 2: the
    // virtual USB mouse takes movement, buttons and wheel (game_mouse_usb.h).
    // Arguments: the picture {left, top, width, height} in logical pixels of
    // this window's client area, where the pointer is held; none: parked.
    // "pin": true (cursor-echo-v1 granted): parked, then moved only to each
    // VM cursor position the Host echoes (relative_mouse.h Pin).
    // "conceal": true (cursor-compose-v1 granted, preferred): parked and shown
    // as nothing; the Host draws the VM's cursor into the video.
    int32_t path = 0;
    if (ready) {
      const auto area = picture(multitap::kConfinementMarginLogical);
      const bool pin = flag("pin"), conceal = flag("conceal");
      if (!relative_mouse_.engaged() && game_mouse_usb_) {
        if (auto sink = game_mouse_usb_->Engage()) relative_mouse_.Route(std::move(*sink));
      }
      if (relative_mouse_.Engage(GetHandle(), flutter_controller_->view()->GetNativeWindow(), area ? &*area : nullptr, pin, conceal)) {
        path = relative_mouse_.routed() ? 2 : 1;
        // cursor-compose-v1: hide this PC's cursor now, not at the next move.
        if (conceal && cursor_presenter_) cursor_presenter_->Refresh();
      } else relative_mouse_.Route({});
    }
    result->Success(V(path));
  });
  game_mouse_usb_ = std::make_unique<multitap::GameMouseUsbChannel>(flutter_controller_->engine()->messenger(), GetHandle());
  gamepad_input_ = std::make_unique<multitap::GamepadInput>(flutter_controller_->engine()->messenger(), GetHandle());
}
