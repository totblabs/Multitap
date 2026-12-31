#pragma once
// lock-console-v1: what lock_console_host.hpp needs of Windows. The helper is the service's own image as SYSTEM in
// the console's session on winsta0\Winlogon (secure_desktop_launch.hpp spawnSystemChild: a kill-on-close job, two
// inherited pipe ends, nothing by name), and the connection is one more of the Host's own to the broker.
#include "lock_console_host.hpp"
#include "secure_desktop_launch.hpp"
#include "signin_worker_native.hpp"
#include "pipe_packet.hpp"
#include "broker_route_dial.hpp"
#include "websocket_send.hpp"
#include <versionhelpers.h>

namespace host {

inline std::optional<LockConsoleTarget> lockedConsoleSession() {
  const DWORD session = WTSGetActiveConsoleSessionId();
  if (!session || session == 0xffffffffu) return {};
  const auto facts = signin::native::observeConsole(session);
  if (!facts.valid || facts.windows != signin::WindowsState::locked || facts.signedInSid.empty()) return {};
  return LockConsoleTarget{session, facts.signedInSid};
}

inline bool lockScreenNeedsSas() {
  const auto read = [](const wchar_t* key) -> std::optional<uint32_t> {
    DWORD value = 0, size = sizeof value;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, L"DisableCAD", RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS) return {};
    return value;
  };
  return lockAsksForSas(read(L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System"), read(L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon"), IsWindowsServer());
}

class LockConsoleProcess final : public LockConsoleHelper {
 public:
  LockConsoleProcess(WinHandle job, WinHandle process, WinHandle in, WinHandle out)
      : job_(std::move(job)), process_(std::move(process)), in_(std::move(in)), out_(std::move(out)) {}
  ~LockConsoleProcess() override { close(); (void)ended(); }
  bool write(const uint8_t* data, size_t size) override {
    std::lock_guard lock(writing_);
    return in_.value && pipeBytes(in_.value, true, const_cast<uint8_t*>(data), DWORD(size), stopped_);
  }
  // One read at a time, on one thread.
  bool read(std::vector<uint8_t>& bytes) override {
    bytes.resize(65536);
    OVERLAPPED operation{};
    operation.hEvent = arrived_.value;
    ResetEvent(arrived_.value);
    DWORD count = 0;
    if (!ReadFile(out_.value, bytes.data(), DWORD(bytes.size()), nullptr, &operation) && GetLastError() != ERROR_IO_PENDING) return false;
    // The end of the pipe is the end of the helper. One that was told to end and does not is not waited for.
    for (int late = 0; WaitForSingleObject(arrived_.value, 100) == WAIT_TIMEOUT;) if (stopped_ && ++late > 15) { CancelIoEx(out_.value, &operation); break; }
    if (!GetOverlappedResult(out_.value, &operation, &count, TRUE) || !count) return false;
    bytes.resize(count);
    return true;
  }
  // The helper sees the end of its pipe, lets go of what it holds and exits by itself.
  void close() override {
    stopped_ = true;
    std::lock_guard lock(writing_);
    in_ = WinHandle();
  }
  uint32_t ended() override {
    if (WaitForSingleObject(process_.value, 1500) != WAIT_OBJECT_0) {
      TerminateJobObject(job_.value, ERROR_TIMEOUT);
      (void)WaitForSingleObject(process_.value, 2000);
    }
    DWORD code = ERROR_TIMEOUT;
    (void)GetExitCodeProcess(process_.value, &code);
    return code;
  }

 private:
  WinHandle job_, process_, in_, out_;
  WinHandle arrived_{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
  std::atomic<bool> stopped_{false};
  std::mutex writing_;
};

inline std::shared_ptr<LockConsoleHelper> launchLockConsole(const std::wstring& image, const LockConsoleTarget& target) {
  auto in = secure::detail::createInputPipe();       // the page's bytes, to the helper
  auto out = secure::detail::createInputPipe(true);  // the picture, from the helper
  if (!in || !out) return nullptr;
  const std::wstring arguments = L"--lock-console-v1 --session " + std::to_wstring(target.session) + L" --sid " + std::wstring(target.sid.begin(), target.sid.end()) +
                                 L" --in " + secure::detail::handleText(in->read.value) + L" --out " + secure::detail::handleText(out->write.value);
  auto spawned = secure::detail::spawnSystemChild(image, target.session, L"winsta0\\Winlogon", arguments, {in->read.value, out->write.value}, service_workers::Role::lockConsole);
  if (!spawned) return nullptr;
  if (ResumeThread(spawned->thread.value) == DWORD(-1)) { secure::detail::endSpawned(*spawned); return nullptr; }
  // The service's copies of the helper's two ends close here, so each pipe ends with the helper.
  return std::make_shared<LockConsoleProcess>(std::move(spawned->job), std::move(spawned->process), std::move(in->write), std::move(out->read));
}

class LockConsoleSocket final : public LockConsoleChannel {
 public:
  LockConsoleSocket(std::unique_ptr<Internet> session, std::unique_ptr<Internet> connection, HINTERNET socket)
      : session_(std::move(session)), connection_(std::move(connection)), socket_(socket) {}
  ~LockConsoleSocket() override { abort(); }
  bool send(const uint8_t* data, size_t size) override { const auto socket = socket_.load(); return socket && sendWebSocketMessageOn(socket, false, data, size) == NO_ERROR; }
  bool receive(std::vector<uint8_t>& bytes) override {
    bytes.clear();
    for (;;) {
      BYTE buffer[16384]; DWORD count = 0; WINHTTP_WEB_SOCKET_BUFFER_TYPE type{};
      const auto socket = socket_.load();
      if (!socket || WinHttpWebSocketReceive(socket, buffer, sizeof buffer, &count, &type) != NO_ERROR) return false;
      if (type != WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE && type != WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE) return false;
      bytes.insert(bytes.end(), buffer, buffer + count);
      if (!bytes.empty()) return true;
    }
  }
  void finish(const std::string& reason) override {
    const auto socket = socket_.load();
    if (socket) (void)WinHttpWebSocketShutdown(socket, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, const_cast<char*>(reason.data()), DWORD((std::min)(reason.size(), size_t(123))));
  }
  void abort() override { if (const auto socket = socket_.exchange(nullptr)) WinHttpCloseHandle(socket); }

 private:
  std::unique_ptr<Internet> session_, connection_;
  std::atomic<HINTERNET> socket_;
};

inline std::shared_ptr<LockConsoleChannel> dialLockConsole(const Credentials& credentials, const std::string& id, const std::atomic<bool>& stopped) {
  const auto origin = verifiedCredentialOrigin(credentials);
  auto session = std::make_unique<Internet>(httpSession());
  auto connection = std::make_unique<Internet>(WinHttpConnect(session->handle, origin.hostname.c_str(), origin.port, 0));
  const auto path = L"/api/v1/hosts/consoles/" + wide(id);
  Internet request(WinHttpOpenRequest(connection->handle, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, origin.flags()));
  DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
  winCheck(WinHttpSetOption(request.handle, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects)), "Console relay redirects");
  winCheck(WinHttpSetOption(request.handle, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0), "Console relay WebSocket");
  const auto authorization = L"Authorization: Host " + wide(credentials.token) + L"\r\n";
  // The broker waits 9 s for this connection; the service's stop and the next Console wait for its end.
  winCheck(WinHttpSetTimeouts(request.handle, 3000, 3000, 3000, 4000), "Console relay timeouts");
  RoutedSideDial dial(request.handle, RouteSide::console, &stopped);
  winCheck(WinHttpSendRequest(request.handle, authorization.c_str(), DWORD(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0), "Console relay connect");
  winCheck(WinHttpReceiveResponse(request.handle, nullptr), "Console relay response"); dial.answered();
  DWORD status = 0, length = sizeof(status);
  winCheck(WinHttpQueryHeaders(request.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &length, WINHTTP_NO_HEADER_INDEX), "Console relay status");
  if (status != 101) return nullptr;
  const auto socket = WinHttpWebSocketCompleteUpgrade(request.handle, 0);
  if (!socket) return nullptr;
  return std::make_shared<LockConsoleSocket>(std::move(session), std::move(connection), socket);
}

inline LockConsoleEnvironment serviceLockConsoleEnvironment(const Credentials& credentials) {
  LockConsoleEnvironment environment;
  environment.locked = [] { try { return lockedConsoleSession(); } catch (...) { return std::optional<LockConsoleTarget>(); } };
  environment.needsSas = [] { return lockScreenNeedsSas(); };
  environment.launch = [](const LockConsoleTarget& target) { try { return launchLockConsole(executablePath(), target); } catch (...) { return std::shared_ptr<LockConsoleHelper>(); } };
  environment.dial = [credentials](const std::string& id, const std::atomic<bool>& stopped) { try { return dialLockConsole(credentials, id, stopped); } catch (...) { return std::shared_ptr<LockConsoleChannel>(); } };
  return environment;
}
}  // namespace host
