// The Host installer's own checks (installer/host_installer.cpp), compiled
// into this fixture with its entry point renamed. Runs
// unelevated in a new folder under %TEMP%: nothing is installed, no msiexec runs,
// ProgramData is not touched.
//   - a squatted single-instance lock is "foreign", never "another installer";
//   - a cache folder that is not exactly the installer's is moved aside with its
//     contents, never adopted (an unelevated run cannot create the replacement,
//     which needs the Administrators owner, so it reports failure);
//   - a package is written only as a new file, and while it is held nobody can
//     change, replace or delete it.
//   - the Host service is stopped before msiexec and runs again after it, whatever
//     msiexec did (a stand-in service and clock: no real service is asked to stop
//     or start; the real calls are made only for a name that does not exist).
#define wWinMain hostInstallerMain
#include "../installer/host_installer.cpp"
#undef wWinMain
#include <cstdio>
#include <fstream>

namespace {
unsigned checks = 0, failed = 0;
void check(bool value, const char* name) { ++checks; if (!value) { ++failed; std::printf("FAIL %s\n", name); } }
std::string read(const fs::path& path) { std::ifstream file(path, std::ios::binary); return std::string((std::istreambuf_iterator<char>(file)), {}); }

// A service that follows a script: each read of its state takes the next entry (the last one
// stays), a stop or start request is taken once `refusals` have been refused, and time passes
// only in sleep().
struct ScriptedService {
  std::vector<DWORD> states; size_t at = 0;
  int stopRefusals = 0, startRefusals = 0, stops = 0, starts = 0;
  bool processEnds = true; DWORD processWait = 0; int processWaits = 0;
  ULONGLONG clock = 1000;
  ServiceAccess access() {
    ServiceAccess a;
    a.state = [this] { const DWORD s = states[at]; if (at + 1 < states.size()) ++at; return s; };
    a.stop = [this] { ++stops; return stops > stopRefusals; };
    a.start = [this] { ++starts; return starts > startRefusals; };
    a.processEnded = [this](DWORD ms) { ++processWaits; processWait = ms; return processEnds; };
    a.now = [this] { return clock; };
    a.sleep = [this](DWORD ms) { clock += ms; };
    return a;
  }
};
void serviceChecks() {
  {  // Not running: nothing is asked of it, and it is not this installer's to start afterwards.
    ScriptedService s; s.states = {SERVICE_STOPPED};
    check(stopService(s.access(), 30000) == ServiceStop::idle && s.stops == 0 && s.processWaits == 0, "a service that was not running was asked to stop, or counts as stopped here");
  }
  {  // Running: asked once, waited for through its stop, and for its process after that.
    ScriptedService s; s.states = {SERVICE_RUNNING, SERVICE_STOP_PENDING, SERVICE_STOP_PENDING, SERVICE_STOPPED};
    check(stopService(s.access(), 30000) == ServiceStop::stopped && s.stops == 1 && s.processWaits == 1, "a running service was not stopped with one request and a wait for its process");
    check(s.clock == 1000 + 150 && s.processWait == 30000 - 150, "the wait for the process is not what is left of the service's time");
  }
  {  // Still starting: the request is refused and asked again until it is taken.
    ScriptedService s; s.states = {SERVICE_START_PENDING, SERVICE_START_PENDING, SERVICE_RUNNING, SERVICE_STOP_PENDING, SERVICE_STOPPED}; s.stopRefusals = 2;
    check(stopService(s.access(), 30000) == ServiceStop::stopped && s.stops == 3, "a refused stop request was not asked again, or was asked after it was taken");
  }
  {  // Someone else is already stopping it: waited for, never asked, and not ours to start again.
    ScriptedService s; s.states = {SERVICE_STOP_PENDING, SERVICE_STOP_PENDING, SERVICE_STOPPED};
    check(stopService(s.access(), 30000) == ServiceStop::idle && s.stops == 0 && s.processWaits == 1, "a stop already under way was asked for again or taken as this installer's");
  }
  {  // It never stops: msiexec goes on after exactly the wait, and nothing is started afterwards.
    ScriptedService s; s.states = {SERVICE_RUNNING, SERVICE_STOP_PENDING};
    check(stopService(s.access(), 30000) == ServiceStop::running && s.clock == 1000 + 30000 && s.stops == 1 && s.processWaits == 0, "a service that does not stop did not end the wait at its limit");
  }
  {  // Stopped, but its process (and so its files) outlives the wait.
    ScriptedService s; s.states = {SERVICE_RUNNING, SERVICE_STOPPED}; s.processEnds = false;
    check(stopService(s.access(), 30000) == ServiceStop::running, "a service whose process has not ended counts as stopped");
  }
  {  // A state that cannot be read, at once or later.
    ScriptedService first; first.states = {0};
    ScriptedService later; later.states = {SERVICE_RUNNING, 0};
    check(stopService(first.access(), 30000) == ServiceStop::running && first.stops == 0 && stopService(later.access(), 30000) == ServiceStop::running && later.clock < 1000 + 30000,
      "an unreadable service counts as stopped, or is waited for");
  }
  {  // After msiexec: a service the package started is left alone.
    ScriptedService running; running.states = {SERVICE_RUNNING};
    ScriptedService starting; starting.states = {SERVICE_START_PENDING};
    check(startService(running.access(), 30000) == ServiceStart::running && startService(starting.access(), 30000) == ServiceStart::running && running.starts == 0 && starting.starts == 0 && running.clock == 1000,
      "a service that already runs was started again");
  }
  {  // msiexec left it stopped (a failure and its rollback, a run that changed nothing): started once.
    ScriptedService s; s.states = {SERVICE_STOPPED, SERVICE_START_PENDING, SERVICE_RUNNING};
    check(startService(s.access(), 30000) == ServiceStart::started && s.starts == 1, "a service left stopped was not started with one request");
  }
  {  // Its stop is still ending: the request is refused and asked again.
    ScriptedService s; s.states = {SERVICE_STOP_PENDING, SERVICE_STOPPED, SERVICE_START_PENDING, SERVICE_RUNNING}; s.startRefusals = 1;
    check(startService(s.access(), 30000) == ServiceStart::started && s.starts == 2, "a refused start request was not asked again");
  }
  {  // It does not come up: reported after exactly the wait.
    ScriptedService s; s.states = {SERVICE_STOPPED};
    check(startService(s.access(), 30000) == ServiceStart::failed && s.clock == 1000 + 30000, "a service that does not start did not end the wait at its limit");
  }
  // The real calls, for a service that does not exist (a first install): nothing to stop, nothing to start.
  const std::wstring none = L"MultitapNoSuchService-" + std::to_wstring(GetCurrentProcessId());
  check(stopHostService(1000, none.c_str()) == ServiceStop::absent, "a service that does not exist was not reported absent");
  check(startHostService(1000, none.c_str()) == ServiceStart::failed, "a service that does not exist was reported running");
  check(std::wstring(kHostService) == L"MultitapHost" && kServiceStopWaitMs == 30000 && kServiceStartWaitMs == 30000, "the service's name or the waits changed");
  // The install's own order (comments left out): the service stops, then the session programs close,
  // then msiexec runs, and the service is put back before the outcome is looked at.
  std::string source;
  { std::ifstream file(MULTITAP_INSTALLER_SOURCE); std::string line;
    while (std::getline(file, line)) { const auto comment = line.find("//"); source += (comment == std::string::npos ? line : line.substr(0, comment)) + '\n'; } }
  const auto install = source.rfind("int installPackage(bool quiet, bool foreignLock) {");
  const auto find = [&](const char* text) { return install == std::string::npos ? std::string::npos : source.find(text, install); };
  const auto stop = find("stopHostService(kServiceStopWaitMs)"), close = find("closeSessionProcesses()"), msiexec = find("runMsiexec(package, log, quiet"),
    start = find("if (serviceStop == ServiceStop::stopped) {"), started = find("startHostService(kServiceStartWaitMs)"), outcome = find("if (succeeded(code)) {");
  check(stop != std::string::npos && close != std::string::npos && msiexec != std::string::npos && stop < close && close < msiexec, "the service is not stopped before the session programs close and msiexec runs");
  check(start != std::string::npos && started != std::string::npos && outcome != std::string::npos && msiexec < start && start < started && started < outcome,
    "the service stopped before msiexec is not put back before the outcome is looked at (so: on every outcome)");
}
}

// The installed version's installer run again repairs it: a plain /i of an installed product
// is an empty maintenance run. A package's own ProductCode is read from a database made here;
// no product is installed or asked about but one that does not exist.
void repairChecks(const fs::path& root) {
  const fs::path package = L"C:\\p\\package.msi", log = L"C:\\p\\install.log";
  check(msiexecArguments(package, log, false, false) == L"/i \"C:\\p\\package.msi\" /qb /norestart REBOOT=ReallySuppress /l*v \"C:\\p\\install.log\"", "a new install's msiexec line changed");
  check(msiexecArguments(package, log, true, true) == L"/i \"C:\\p\\package.msi\" /qn REINSTALL=ALL REINSTALLMODE=amus /norestart REBOOT=ReallySuppress /l*v \"C:\\p\\install.log\"",
    "a repair does not write every file again and put back the registry, the service and the shortcuts");
  const fs::path made = root / L"product.msi";
  MSIHANDLE database = 0;
  check(MsiOpenDatabaseW(made.c_str(), MSIDBOPEN_CREATE, &database) == ERROR_SUCCESS, "fixture database");
  const auto run = [&](const wchar_t* sql) { MSIHANDLE view = 0; const bool ok = MsiDatabaseOpenViewW(database, sql, &view) == ERROR_SUCCESS && MsiViewExecute(view, 0) == ERROR_SUCCESS;
    if (view) { MsiViewClose(view); MsiCloseHandle(view); } return ok; };
  check(run(L"CREATE TABLE `Property` (`Property` CHAR(72) NOT NULL, `Value` CHAR(0) NOT NULL LOCALIZABLE PRIMARY KEY `Property`)") &&
        run(L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('ProductCode', '{6D756C74-6974-6170-5141-726570616972}')") && MsiDatabaseCommit(database) == ERROR_SUCCESS, "fixture ProductCode");
  if (database) MsiCloseHandle(database);
  check(packageProductCode(made) == L"{6D756C74-6974-6170-5141-726570616972}", "a package's ProductCode was not read");
  const fs::path other = root / L"other.msi"; { std::ofstream file(other); file << "no package"; }
  check(packageProductCode(other).empty() && packageProductCode(root / L"missing.msi").empty(), "a file that is no package gave a ProductCode");
  check(!installedProduct(L"{6D756C74-6974-6170-5141-726570616972}") && !installedProduct(L""), "a product that is not installed counted as installed");
}

int wmain() {
  // The real lock name, held for a moment (an installer started meanwhile would see a foreign owner and go on).
  {
    HANDLE first = nullptr, second = nullptr;
    const auto a = takeSingleInstance(first), b = takeSingleInstance(second);
    check(a == SingleInstance::ours, "the first installer owns the lock");
    // This fixture is not elevated: the lock it holds is owned by its own account, as a squatter's would be.
    check(elevated() ? b == SingleInstance::running : b == SingleInstance::foreign, "a lock owned by a standard account counted as another installer");
    if (first) CloseHandle(first);
    if (second) CloseHandle(second);
  }
  const fs::path root = fs::temp_directory_path() / (L"multitap-installer-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
  check(CreateDirectoryW(root.c_str(), nullptr) != FALSE, "fixture folder");
  // A folder someone else made first is moved aside with what is in it.
  {
    const fs::path cache = root / L"Installer";
    check(CreateDirectoryW(cache.c_str(), nullptr) != FALSE, "planted folder");
    { std::ofstream planted(cache / L"package.msi", std::ios::binary); planted << "planted"; }
    check(!exactProtectedFolder(cache), "a user's folder looked like the installer's");
    const bool made = protectedFolder(cache);
    size_t aside = 0;
    for (const auto& entry : fs::directory_iterator(root))
      if (entry.path().filename().wstring().rfind(L"Installer.untrusted-{", 0) == 0) { ++aside; check(read(entry.path() / L"package.msi") == "planted", "a moved-aside folder lost its contents"); }
    check(aside == 1, "the planted folder was not moved aside once");
    if (!elevated()) check(!made && !fs::exists(cache / L"package.msi"), "a planted folder was adopted");
    else check(made && exactProtectedFolder(cache) && fs::is_empty(cache), "the replacement folder is not exactly protected");
  }
  // New files only; a held package cannot be written, replaced or deleted.
  {
    const fs::path package = root / L"package.msi";
    const char bytes[] = "package";
    check(writeNewFile(package, bytes, DWORD(sizeof(bytes) - 1), nullptr), "a new package was not written");
    check(!writeNewFile(package, bytes, DWORD(sizeof(bytes) - 1), nullptr), "an existing package was overwritten");
    const HANDLE held = holdPackage(package);
    check(held != nullptr, "the package could not be held");
    const HANDLE writer = CreateFileW(package.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    check(writer == INVALID_HANDLE_VALUE, "the held package could be opened for writing");
    if (writer != INVALID_HANDLE_VALUE) CloseHandle(writer);
    const fs::path other = root / L"other.msi"; { std::ofstream file(other, std::ios::binary); file << "other"; }
    check(!MoveFileExW(other.c_str(), package.c_str(), MOVEFILE_REPLACE_EXISTING) && !DeleteFileW(package.c_str()), "the held package was replaced or deleted");
    const HANDLE reader = CreateFileW(package.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    check(reader != INVALID_HANDLE_VALUE, "msiexec could not read the held package");
    if (reader != INVALID_HANDLE_VALUE) CloseHandle(reader);
    if (held) CloseHandle(held);
    check(read(package) == "package", "the package changed");
  }
  // The bar of the status window is the bytes written, in order, up to exactly the package's size.
  {
    const fs::path package = root / L"measured.msi";
    const std::vector<char> bytes(2 * 1024 * 1024 + 512 * 1024, 'm');
    std::vector<DWORD> seen; DWORD total = 0;
    check(writeNewFile(package, bytes.data(), DWORD(bytes.size()), nullptr, [&](DWORD done, DWORD size) { seen.push_back(done); total = size; }), "a measured package was not written");
    check(seen.size() == 3 && seen[0] == 1024 * 1024 && seen[1] == 2 * 1024 * 1024 && seen[2] == bytes.size() && total == bytes.size(), "the bytes written were not reported megabyte by megabyte up to the size");
    check(read(package).size() == bytes.size(), "the measured package is not complete");
    // A package that cannot be written reports nothing as written.
    seen.clear();
    check(!writeNewFile(package, bytes.data(), DWORD(bytes.size()), nullptr, [&](DWORD done, DWORD) { seen.push_back(done); }) && seen.empty(), "an unwritten package reported progress");
  }
  // The status window's bar: a measured fraction fills from the left and nothing else does;
  // without a measure a piece runs along the track and never leaves it.
  {
    StatusView view; int left = -1, right = -1;
    view.measured = true; view.fraction = 0.5; statusBarSpan(view, 400, 123456, left, right);
    check(left == 0 && right == 200, "half the bytes is half the bar");
    view.fraction = 0; statusBarSpan(view, 400, 999, left, right); check(left == 0 && right == 0, "no byte written is an empty bar");
    view.fraction = 7; statusBarSpan(view, 400, 0, left, right); check(left == 0 && right == 400, "the bar never passes its end");
    statusBarSpan(view, 400, 700, left, right); check(left == 0 && right == 400, "a measured bar moved with time");
    view.measured = false; bool inside = true, moved = false; int previous = -1;
    for (ULONGLONG tick = 0; tick < 1400; tick += 35) {
      statusBarSpan(view, 400, tick, left, right);
      inside = inside && left >= 0 && right <= 400 && left <= right;
      if (previous >= 0 && right != previous) moved = true;
      previous = right;
    }
    check(inside && moved, "the running piece left the track or stood still");
    // No window (service mode): every call is harmless and the state is still kept.
    StatusWindow none; none.stage(Text::StatusClosing); none.bytes(1, 4); none.hide();
    check(none.view().stage == Text::StatusClosing && none.view().measured && none.view().fraction == 0.25, "the status without a window lost its state");
    none.show(Text::StatusOpening);
    check(none.view().stage == Text::StatusOpening && !none.view().measured, "a new step kept the previous step's measure");
  }
  repairChecks(root);
  std::error_code ignored; fs::remove_all(root, ignored);
  serviceChecks();
  // --render <folder>: the status window's picture of every step, in both languages, drawn off
  // screen into <folder>\host-installer-<language>-<step>.bmp. No window is shown.
  int count = 0; wchar_t** values = CommandLineToArgvW(GetCommandLineW(), &count);
  if (values && count == 3 && std::wstring(values[1]) == L"--render") {
    const fs::path out = values[2];
    const struct { Text stage; bool measured; double fraction; const wchar_t* name; } steps[] = {
      {Text::StatusUnpacking, true, 0.42, L"1-unpacking"}, {Text::StatusClosing, false, 0, L"2-closing"}, {Text::StatusStarting, false, 0, L"3-starting"},
      {Text::StatusFinishing, false, 0, L"4-finishing"}, {Text::StatusOpening, false, 0, L"5-opening"}};
    for (const auto language : {multitap::ui::Language::korean, multitap::ui::Language::english}) {
      multitap::ui::forceLanguageForTest(language);
      for (const auto& step : steps) {
        const UINT dpi = 144; const int width = MulDiv(kStatusWidth, dpi, 96), height = MulDiv(kStatusHeight, dpi, 96);
        BITMAPINFO info{}; info.bmiHeader.biSize = sizeof(info.bmiHeader); info.bmiHeader.biWidth = width; info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1; info.bmiHeader.biBitCount = 32; info.bmiHeader.biCompression = BI_RGB;
        void* pixels = nullptr; const HDC dc = CreateCompatibleDC(nullptr); const HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        const HGDIOBJ before = SelectObject(dc, bitmap);
        StatusView view; view.stage = step.stage; view.measured = step.measured; view.fraction = step.fraction;
        paintStatus(dc, RECT{0, 0, width, height}, view, dpi, 500);
        GdiFlush();
        BITMAPFILEHEADER file{}; file.bfType = 0x4D42; file.bfOffBits = sizeof(file) + sizeof(info.bmiHeader); file.bfSize = file.bfOffBits + DWORD(width) * DWORD(height) * 4;
        std::ofstream image(out / (std::wstring(L"host-installer-") + (language == multitap::ui::Language::korean ? L"ko-" : L"en-") + step.name + L".bmp"), std::ios::binary);
        image.write(reinterpret_cast<const char*>(&file), sizeof(file)); image.write(reinterpret_cast<const char*>(&info.bmiHeader), sizeof(info.bmiHeader));
        image.write(static_cast<const char*>(pixels), std::streamsize(width) * height * 4);
        check(image.good(), "a status picture was not written");
        SelectObject(dc, before); DeleteObject(bitmap); DeleteDC(dc);
      }
    }
    multitap::ui::forceLanguageForTest(std::nullopt);
  }
  // --window <folder>: the real status window for about a second (asked for by hand only; the
  // ordinary run shows nothing). The work runs on its own thread as an install does, and the
  // window must answer Windows the whole time: every step asks it and gets an answer at once.
  // Its picture as Windows draws it (title bar included) goes to <folder>\host-installer-window.bmp.
  if (values && count == 3 && std::wstring(values[1]) == L"--window") {
    const fs::path out = values[2];
    StatusWindow status; statusWindow = &status;
    bool answered = true, pictured = false;
    const int result = status.run([&]() -> int {
      const auto answers = [&] {
        const HWND window = FindWindowW(L"MultitapHostInstallerStatus", nullptr); DWORD_PTR ignored = 0;
        answered = answered && window && IsWindowVisible(window) && SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 500, &ignored) != 0;
      };
      status.stage(Text::StatusUnpacking);
      for (DWORD done = 0; done <= 40; ++done) { status.bytes(done, 40); Sleep(10); }
      answers();
      status.stage(Text::StatusClosing); Sleep(250); answers();
      status.hide();
      { const HWND window = FindWindowW(L"MultitapHostInstallerStatus", nullptr); answered = answered && window && !IsWindowVisible(window); }
      status.show(Text::StatusOpening); Sleep(250); answers();
      if (const HWND window = FindWindowW(L"MultitapHostInstallerStatus", nullptr)) {
        RECT frame{}; GetWindowRect(window, &frame); const int width = frame.right - frame.left, height = frame.bottom - frame.top;
        BITMAPINFO info{}; info.bmiHeader.biSize = sizeof(info.bmiHeader); info.bmiHeader.biWidth = width; info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1; info.bmiHeader.biBitCount = 32; info.bmiHeader.biCompression = BI_RGB;
        void* pixels = nullptr; const HDC dc = CreateCompatibleDC(nullptr); const HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        const HGDIOBJ before = SelectObject(dc, bitmap);
        if (PrintWindow(window, dc, 2 /* PW_RENDERFULLCONTENT */)) {
          GdiFlush();
          BITMAPFILEHEADER file{}; file.bfType = 0x4D42; file.bfOffBits = sizeof(file) + sizeof(info.bmiHeader); file.bfSize = file.bfOffBits + DWORD(width) * DWORD(height) * 4;
          std::ofstream image(out / L"host-installer-window.bmp", std::ios::binary);
          image.write(reinterpret_cast<const char*>(&file), sizeof(file)); image.write(reinterpret_cast<const char*>(&info.bmiHeader), sizeof(info.bmiHeader));
          image.write(static_cast<const char*>(pixels), std::streamsize(width) * height * 4);
          pictured = image.good();
        }
        SelectObject(dc, before); DeleteObject(bitmap); DeleteDC(dc);
      }
      return 7;
    });
    statusWindow = nullptr;
    check(result == 7, "the status window did not return what the work returned");
    check(answered, "the status window did not answer while the work ran, or was not shown and hidden when asked");
    check(pictured, "the status window's picture was not written");
    check(FindWindowW(L"MultitapHostInstallerStatus", nullptr) == nullptr, "the status window stayed after the work ended");
  }
  if (values) LocalFree(values);
  std::printf("checks=%u failed=%u\n", checks, failed);
  return failed ? 1 : 0;
}
