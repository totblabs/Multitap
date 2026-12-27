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
//     or start; the real calls are made only for a name that does not exist);
//   - another installation is waited for before anything is stopped, and given up with a
//     reason of its own (a stand-in for the installations and the clock, and a mutex with
//     a name of this fixture's own: Windows Installer's is not opened);
//   - an update leaves the desktop's icon away where the person deleted it, and renews it under
//     the name they gave it (a folder of this fixture's own; the real desktop is not looked at).
#define wWinMain hostInstallerMain
#include "../installer/host_installer.cpp"
#undef wWinMain
#include <shobjidl.h>
#include <cstdio>
#include <fstream>
#include <thread>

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
  // The install's own steps (comments left out), whose order installInTurn keeps (turnChecks): the wait
  // for another installation; the service stops, then the session programs close; msiexec runs; the
  // service is put back. The outcome is looked at after all of them.
  std::string source;
  { std::ifstream file(MULTITAP_INSTALLER_SOURCE); std::string line;
    while (std::getline(file, line)) { const auto comment = line.find("//"); source += (comment == std::string::npos ? line : line.substr(0, comment)) + '\n'; } }
  // An update looks at the desktop's icon right before msiexec and settles it right after.
  check(source.find("return installPackage(quiet, !args.empty(), ") != std::string::npos, "a switch does not make the run an update any more");
  size_t from = source.rfind("int installPackage(bool quiet, bool update, bool foreignLock) {");
  for (const char* text : {"steps.turn = [&](bool refused) {", "waitForTurn(access, deadline, refused,", "steps.stop = [&] {", "stopHostService(kServiceStopWaitMs)", "if (serviceStop == ServiceStop::stopped) stoppedHere = true;",
         "closeSessionProcesses()", "steps.install = [&] {", "installedProduct(productCode)", "update ? desktopIconBefore(desktop, installedVersions(upgradeCode)) : DesktopIcon{};", "runMsiexec(package, log, quiet",
         "if (icon.gone && succeeded(ended)) note(folder, settleDesktopIcon(desktop, icon));", "steps.restart = [&] {", "if (!stoppedHere) return;", "startHostService(kServiceStartWaitMs)",
         "const DWORD code = installInTurn(steps);", "if (succeeded(code)) {"}) {
    if (from != std::string::npos) from = source.find(text, from);
    check(from != std::string::npos, (std::string("the install's steps changed at: ") + text).c_str());
  }
}

// Other installations as Windows Installer's mutex shows them: from .. until, on the fixture's own clock.
struct OtherInstallations {
  std::vector<std::pair<ULONGLONG, ULONGLONG>> runs; ULONGLONG clock = 1000, closedAt = ~0ull; int told = 0;
  Turn wait(ULONGLONG deadline, bool refused = false) {
    TurnAccess access;
    access.busy = [this] { for (const auto& [from, until] : runs) if (clock >= from && clock < until) return true; return false; };
    access.cancelled = [this] { return clock >= closedAt; };
    access.now = [this] { return clock; };
    access.sleep = [this](DWORD ms) { clock += ms; };
    return waitForTurn(access, deadline, refused, [this] { ++told; });
  }
};
void turnChecks(const fs::path& root) {
  {  // Nothing else installs: no wait, and nobody is told of one.
    OtherInstallations o;
    check(o.wait(601000) == Turn::ours && o.clock == 1000 && o.told == 0, "an install with nothing in its way waited");
  }
  {  // Another one runs for 40 s: said once, and this one's turn comes when it has been over for 3 s.
    OtherInstallations o; o.runs = {{0, 41000}};
    check(o.wait(601000) == Turn::ours && o.told == 1 && o.clock >= 41000 + 3000 && o.clock <= 41000 + 3000 + 2 * 250, "another installation was not waited for to its end");
  }
  {  // A setup of three packages with a second and more between them is one installation.
    OtherInstallations o; o.runs = {{0, 11000}, {12000, 30000}, {32500, 60000}};
    check(o.wait(601000) == Turn::ours && o.told == 1 && o.clock >= 60000 + 3000, "the gap between two packages of one setup was taken for its end");
  }
  {  // It never ends: given up at the limit, not before and not much later.
    OtherInstallations o; o.runs = {{0, ~0ull}};
    check(o.wait(601000) == Turn::busy && o.clock >= 601000 && o.clock <= 601000 + 250, "an installation that does not end did not end the wait at its limit");
  }
  {  // Over, but not for 3 s yet when the limit comes: tried.
    OtherInstallations o; o.runs = {{0, 600000}};
    check(o.wait(601000) == Turn::ours && o.clock <= 601000 + 250, "an install was given up with nothing in its way");
  }
  {  // A person waits: for two hours if need be, and until the window is closed.
    OtherInstallations o; o.runs = {{0, 7201000}};
    check(o.wait(kNoDeadline) == Turn::ours && o.clock >= 7201000, "an install with a person in front of it gave up by itself");
    OtherInstallations closed; closed.runs = {{0, 7201000}}; closed.closedAt = 20000;
    check(closed.wait(kNoDeadline) == Turn::cancelled && closed.clock <= 20000 + 250, "closing the window did not end the wait");
  }
  {  // msiexec said that one runs although the mutex is free: not tried again at once.
    OtherInstallations o;
    check(o.wait(601000, true) == Turn::ours && o.told == 1 && o.clock >= 1000 + 3000, "after a 1618 the install was tried again at once");
  }
  // The order, and what is never done: [turns] and [codes] are what the wait and msiexec say, in turn.
  struct Run { std::string steps; DWORD code; };
  const auto run = [](std::vector<Turn> turns, std::vector<DWORD> codes) {
    Run r{}; size_t turn = 0, code = 0;
    InstallSteps steps;
    steps.turn = [&](bool refused) { r.steps += refused ? "again " : "turn "; return turns.at(turn++); };
    steps.stop = [&] { r.steps += "stop "; };
    steps.install = [&] { r.steps += "msiexec "; return codes.at(code++); };
    steps.restart = [&] { r.steps += "restart "; };
    r.code = installInTurn(steps); return r;
  };
  const auto is = [](const Run& r, const char* steps, DWORD code) { return r.steps == steps && r.code == code; };
  check(is(run({Turn::ours}, {ERROR_SUCCESS}), "turn stop msiexec restart ", ERROR_SUCCESS), "an ordinary install's steps changed");
  check(is(run({Turn::ours}, {ERROR_INSTALL_FAILURE}), "turn stop msiexec restart ", ERROR_INSTALL_FAILURE), "a failed install did not put the service back, or was tried again");
  check(is(run({Turn::busy}, {}), "turn ", ERROR_INSTALL_ALREADY_RUNNING), "the Host was stopped although another installation was in the way");
  check(is(run({Turn::cancelled}, {}), "turn ", ERROR_INSTALL_USEREXIT), "the Host was stopped although the window was closed");
  check(is(run({Turn::ours, Turn::ours}, {ERROR_INSTALL_ALREADY_RUNNING, ERROR_SUCCESS}), "turn stop msiexec restart again stop msiexec restart ", ERROR_SUCCESS), "a 1618 was not waited for and tried again, with the service back meanwhile");
  check(is(run({Turn::ours, Turn::busy}, {ERROR_INSTALL_ALREADY_RUNNING}), "turn stop msiexec restart again ", ERROR_INSTALL_ALREADY_RUNNING), "an install refused once was not given up at the limit");
  check(is(run({Turn::ours, Turn::ours, Turn::ours, Turn::ours}, {ERROR_INSTALL_ALREADY_RUNNING, ERROR_INSTALL_ALREADY_RUNNING, ERROR_INSTALL_ALREADY_RUNNING, ERROR_INSTALL_ALREADY_RUNNING}),
    "turn stop msiexec restart again stop msiexec restart again stop msiexec restart again stop msiexec restart ", ERROR_INSTALL_ALREADY_RUNNING), "a 1618 every time did not end after four attempts");
  // The mutex itself, under a name of this fixture's own.
  {
    const std::wstring name = L"Local\\MultitapInstallerTest-" + std::to_wstring(GetCurrentProcessId());
    check(!windowsInstallerBusy(name.c_str()), "no mutex counted as another installation");
    const HANDLE lock = CreateMutexW(nullptr, FALSE, name.c_str());
    const HANDLE held = CreateEventW(nullptr, TRUE, FALSE, nullptr), done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    check(lock && held && done && !windowsInstallerBusy(name.c_str()), "a mutex nobody holds counted as another installation");
    std::thread other([&] { WaitForSingleObject(lock, INFINITE); SetEvent(held); WaitForSingleObject(done, INFINITE); ReleaseMutex(lock); });
    // Taken by the other thread at once: the look above has let go of it.
    check(WaitForSingleObject(held, 10000) == WAIT_OBJECT_0, "a look at the mutex kept it");
    check(windowsInstallerBusy(name.c_str()), "a held mutex did not count as another installation");
    SetEvent(done); other.join();
    check(!windowsInstallerBusy(name.c_str()), "a mutex let go still counted");
    std::thread gone([&] { WaitForSingleObject(lock, INFINITE); });  // ends without letting go, as a killed msiexec would
    gone.join();
    check(!windowsInstallerBusy(name.c_str()) && !windowsInstallerBusy(name.c_str()), "a mutex whose owner has ended counted for ever");
    for (const HANDLE handle : {lock, held, done}) if (handle) CloseHandle(handle);
  }
  check(std::wstring(kWindowsInstallerLock) == L"Global\\_MSIExecute" && kServiceTurnMs == 120000, "Windows Installer's mutex or the wait of an unattended update changed");
  // What the service is told: that this one waits, while it does; and why it gave up, if the service knows that word.
  {
    const fs::path stage = root / L"stage", waiting = stage / L"waiting";
    CreateDirectoryW(stage.c_str(), nullptr);
    const HANDLE file = holdWaitingFile(stage);
    check(file && fs::exists(waiting), "an installer that waits does not say so");
    const HANDLE other = CreateFileW(waiting.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    check(other == INVALID_HANDLE_VALUE, "the file of a waiting installer is not held");
    if (other != INVALID_HANDLE_VALUE) CloseHandle(other);
    if (file) CloseHandle(file);
    check(!fs::exists(waiting), "an installer that does not wait any more still says so");
    check(!holdWaitingFile(root / L"no such stage"), "a missing stage gave a file");
  }
  const auto is2 = [](DWORD code, bool knows, const char* wanted) { return std::string(serviceFailure(code, knows)) == wanted; };
  check(is2(ERROR_INSTALL_ALREADY_RUNNING, true, "installer_busy") && is2(ERROR_INSTALL_ALREADY_RUNNING, false, "install_failed") && is2(ERROR_PRODUCT_VERSION, true, "not_newer") && is2(ERROR_INSTALL_FAILURE, true, "install_failed"),
    "the service was not told why, or was told a word it does not know");
  const auto knows = [](const wchar_t* value) { SetEnvironmentVariableW(L"MULTITAP_HOST_UPDATE_WAIT", value); const bool answer = serviceKnowsWaiting(); SetEnvironmentVariableW(L"MULTITAP_HOST_UPDATE_WAIT", nullptr); return answer; };
  check(knows(L"1") && !knows(nullptr) && !knows(L"") && !knows(L"0") && !knows(L"12345678901234567890"), "the service's word about waiting was misread");
  // Without a window (service mode) there is nothing to close.
  StatusWindow none; none.show(Text::StatusTurn); none.closable(true); none.closable(false);
  check(!none.closed() && none.view().stage == Text::StatusTurn, "an unattended install could be closed");
}
}

// A GUID as Windows Installer packs it into a shortcut: 85 characters stand for four numbers of 32 bits, five for each.
std::wstring packed(const wchar_t* code) {
  static const char digits[] = "!$%&'()*+,-.0123456789=?@ABCDEFGHIJKLMNOPQRSTUVWXYZ[]^_`abcdefghijklmnopqrstuvwxyz{}~";
  GUID guid{}; DWORD numbers[4]{}; std::wstring out;
  if (FAILED(CLSIDFromString(code, &guid))) return out;
  memcpy(numbers, &guid, sizeof(guid));
  for (DWORD number : numbers) for (int digit = 0; digit < 5; ++digit) { out += wchar_t(digits[number % 85]); number /= 85; }
  return out;
}
// A shortcut as the package makes it: it names [product] and this Host's feature, and no file.
bool advertisedLink(const fs::path& path, const wchar_t* product) {
  const std::wstring descriptor = packed(product) + L"HostFeature>" + packed(L"{A256CDE0-A65C-5957-BCB6-2596039F53A7}");
  EXP_DARWIN_LINK block{}; block.dbh.cbSize = sizeof(block); block.dbh.dwSignature = EXP_DARWIN_ID_SIG;
  for (size_t i = 0; i < descriptor.size() && i + 1 < MAX_PATH; ++i) { block.szDarwinID[i] = char(descriptor[i]); block.szwDarwinID[i] = descriptor[i]; }
  if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return false;
  IShellLinkW* link = nullptr; IShellLinkDataList* data = nullptr; IPersistFile* file = nullptr; DWORD flags = 0;
  const bool ok = SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) && SUCCEEDED(link->SetArguments(L"--host-settings")) &&
      SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&data))) && SUCCEEDED(data->GetFlags(&flags)) && SUCCEEDED(data->SetFlags(flags | SLDF_HAS_DARWINID)) && SUCCEEDED(data->AddDataBlock(&block)) &&
      SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file))) && SUCCEEDED(file->Save(path.c_str(), FALSE));
  if (file) file->Release();
  if (data) data->Release();
  if (link) link->Release();
  CoUninitialize();
  return ok;
}
// The icon on everyone's desktop over an update. "msiexec" here is the new version's shortcut, written where the package's goes.
void iconChecks(const fs::path& root) {
  const wchar_t* const before = L"{6D756C74-6974-6170-5141-6265666F7265}", * const now = L"{6D756C74-6974-6170-5141-6E6F77000000}", * const other = L"{6D756C74-6974-6170-5141-6F7468657200}";
  const std::vector<std::wstring> installed{before};
  const fs::path desktop = root / L"desktop", icon = desktop / kDesktopIcon, renamed = desktop / L"My Host.LNK", foreign = desktop / L"Other.lnk", plain = desktop / L"Plain.lnk";
  CreateDirectoryW(desktop.c_str(), nullptr);
  // The look, as the installer does it: on a thread of its own, which has nothing to do with COM.
  const auto look = [&](const fs::path& folder, const std::vector<std::wstring>& versions) { DesktopIcon seen; std::thread([&] { seen = desktopIconBefore(folder, versions); }).join(); return seen; };
  const auto msiexec = [&] { return advertisedLink(icon, now); };
  check(advertisedLink(icon, before) && shortcutProduct(icon) == before, "the product of an advertised shortcut was not read");
  check(!look(desktop, installed).gone, "an icon that is there counted as gone");
  check(DeleteFileW(icon.c_str()) != FALSE, "the person deletes the icon");
  check(!look(desktop, {}).gone && !look(desktop / L"missing", installed).gone && !look(fs::path(), installed).gone, "a first installation, or a desktop that is not known, would lose its icon");
  // Deleted: other programs' shortcuts are none of its business, and the new one goes again.
  check(advertisedLink(foreign, other), "another product's shortcut"); { std::ofstream file(plain); file << "no shortcut"; }
  const std::string foreignBytes = read(foreign);
  {
    const DesktopIcon seen = look(desktop, installed);
    check(seen.gone && seen.renamed.empty(), "a deleted icon was not seen as gone, or another product's shortcut was taken for it");
    check(msiexec() && std::string(settleDesktopIcon(desktop, seen)) == "desktop icon: there was none before, none now" && !fs::exists(icon), "the icon the person deleted came back with the update");
  }
  // Renamed: it would open nothing once its version is gone. It becomes the new one, and there is no second.
  check(advertisedLink(renamed, before), "the person renames the icon");
  {
    const DesktopIcon seen = look(desktop, installed);
    check(seen.gone && seen.renamed == std::vector<fs::path>{renamed}, "an icon under another name was not found");
    check(msiexec() && std::string(settleDesktopIcon(desktop, seen)) == "desktop icon: renewed under the name it had" && !fs::exists(icon) && shortcutProduct(renamed) == now, "a renamed icon got a second one beside it, or opens the version that is gone");
  }
  // One that cannot be renewed: the person keeps the new one, never only an icon that opens nothing.
  check(advertisedLink(renamed, before) && SetFileAttributesW(renamed.c_str(), FILE_ATTRIBUTE_READONLY), "a renamed icon that cannot be written");
  {
    const DesktopIcon seen = look(desktop, installed);
    check(seen.renamed.size() == 1 && msiexec() && std::string(settleDesktopIcon(desktop, seen)).find("the new one stays") != std::string::npos && fs::exists(icon) && shortcutProduct(icon) == now, "the only icon that works was taken away");
  }
  SetFileAttributesW(renamed.c_str(), FILE_ATTRIBUTE_NORMAL);
  check(read(foreign) == foreignBytes && read(plain) == "no shortcut", "another program's shortcut was changed");
  check(installedVersions(L"{6D756C74-6974-6170-5141-6E6F6E650000}").empty() && installedVersions(L"").empty(), "a product that is not installed has installed versions");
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
        run(L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('ProductCode', '{6D756C74-6974-6170-5141-726570616972}')") &&
        run(L"INSERT INTO `Property` (`Property`, `Value`) VALUES ('UpgradeCode', '{6D756C74-6974-6170-5141-757067726164}')") && MsiDatabaseCommit(database) == ERROR_SUCCESS, "fixture ProductCode and UpgradeCode");
  if (database) MsiCloseHandle(database);
  check(packageCode(made, L"ProductCode") == L"{6D756C74-6974-6170-5141-726570616972}" && packageCode(made, L"UpgradeCode") == L"{6D756C74-6974-6170-5141-757067726164}", "a package's ProductCode or UpgradeCode was not read");
  const fs::path other = root / L"other.msi"; { std::ofstream file(other); file << "no package"; }
  check(packageCode(other, L"ProductCode").empty() && packageCode(root / L"missing.msi", L"ProductCode").empty() && packageCode(made, L"NoSuchCode").empty(), "a file that is no package gave a ProductCode");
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
  iconChecks(root);
  turnChecks(root);
  std::error_code ignored; fs::remove_all(root, ignored);
  serviceChecks();
  // --render <folder>: the status window's picture of every step, in both languages, drawn off
  // screen into <folder>\host-installer-<language>-<step>.bmp. No window is shown.
  int count = 0; wchar_t** values = CommandLineToArgvW(GetCommandLineW(), &count);
  if (values && count == 3 && std::wstring(values[1]) == L"--render") {
    const fs::path out = values[2];
    const struct { Text stage; bool measured; double fraction; const wchar_t* name; } steps[] = {
      {Text::StatusUnpacking, true, 0.42, L"1-unpacking"}, {Text::StatusClosing, false, 0, L"2-closing"}, {Text::StatusStarting, false, 0, L"3-starting"},
      {Text::StatusFinishing, false, 0, L"4-finishing"}, {Text::StatusOpening, false, 0, L"5-opening"}, {Text::StatusTurn, false, 0, L"6-another-installation"}};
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
    bool answered = true, pictured = false, closing = false;
    const int result = status.run([&]() -> int {
      const auto answers = [&] {
        const HWND window = FindWindowW(L"MultitapHostInstallerStatus", nullptr); DWORD_PTR ignored = 0;
        answered = answered && window && IsWindowVisible(window) && SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 500, &ignored) != 0;
      };
      status.stage(Text::StatusUnpacking);
      for (DWORD done = 0; done <= 40; ++done) { status.bytes(done, 40); Sleep(10); }
      answers();
      // A close counts only while another installation is waited for, and only then is there a button for it.
      const auto button = [] { const HWND window = FindWindowW(L"MultitapHostInstallerStatus", nullptr); return window && (GetWindowLongPtrW(window, GWL_STYLE) & WS_SYSMENU) != 0; };
      const auto close = [] { if (const HWND window = FindWindowW(L"MultitapHostInstallerStatus", nullptr)) SendMessageW(window, WM_CLOSE, 0, 0); };
      close(); closing = !status.closed() && !button();
      status.show(Text::StatusTurn); status.closable(true); Sleep(250); answers(); closing = closing && button();
      status.closable(false); closing = closing && !button(); close(); closing = closing && !status.closed();
      status.closable(true); close(); closing = closing && status.closed(); status.closable(false); answers();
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
    check(closing, "the status window can be closed at the wrong time, or not while another installation is waited for");
    check(pictured, "the status window's picture was not written");
    check(FindWindowW(L"MultitapHostInstallerStatus", nullptr) == nullptr, "the status window stayed after the work ended");
  }
  if (values) LocalFree(values);
  std::printf("checks=%u failed=%u\n", checks, failed);
  return failed ? 1 : 0;
}
