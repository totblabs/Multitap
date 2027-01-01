#pragma once
// crash-place-v1: the files a Host program can crash in, as numbers for its records (crash_report.hpp, crash_stack.hpp).
// A record names no file, so the server knows the same list (server/admin/js/labels.js hostCrashModules; its test
// compares both). The places never change: a new name only at the end. A name that ends in * stands for every file that
// begins like it and has no place of its own. 0 is another file.
#include <cstddef>
#include <cstdint>
#include <iterator>

namespace host {
inline constexpr const wchar_t* crashModules[]{
  L"MultitapHost.exe", L"ntdll.dll", L"KERNELBASE.dll", L"kernel32.dll", L"ucrtbase.dll", L"msvcp140.dll", L"vcruntime140.dll", L"vcruntime140_1.dll",
  L"combase.dll", L"d3d11.dll", L"dxgi.dll", L"amfrt64.dll", L"atidxx64.dll", L"amdxx64.dll", L"nvwgf2umx.dll", L"nvEncodeAPI64.dll",
  L"igd10*", L"AudioSes.dll", L"MMDevAPI.dll", L"mfplat.dll", L"mf.dll", L"mfcore.dll", L"GraphicsCapture.dll", L"win32u.dll",
  L"user32.dll", L"rpcrt4.dll", L"ws2_32.dll", L"MultitapHostSettings.exe", L"MultitapHostTool.exe", L"MultitapDisplay.exe", L"flutter_windows.dll", L"msvcp140*",
  L"concrt140.dll", L"msvcp_win.dll", L"msvcrt.dll", L"ole32.dll", L"oleaut32.dll", L"clbcatq.dll", L"WinTypes.dll", L"CoreMessaging.dll",
  L"CoreUIComponents.dll", L"twinapi.appcore.dll", L"kernel.appcore.dll", L"Windows.Graphics.dll", L"Windows.UI.dll", L"d3d10warp.dll", L"D3D12.dll", L"D3D12Core.dll",
  L"dxcore.dll", L"dcomp.dll", L"dwmapi.dll", L"gdi32.dll", L"gdi32full.dll", L"mfreadwrite.dll", L"mfh264enc.dll", L"msmpeg2vdec.dll",
  L"msvproc.dll", L"RTWorkQ.dll", L"avrt.dll", L"mswsock.dll", L"winhttp.dll", L"webio.dll", L"iphlpapi.dll", L"crypt32.dll",
  L"bcrypt.dll", L"bcryptPrimitives.dll", L"SspiCli.dll", L"schannel.dll", L"advapi32.dll", L"sechost.dll", L"shell32.dll", L"windows.storage.dll",
  L"shcore.dll", L"shlwapi.dll", L"uxtheme.dll", L"msctf.dll", L"imm32.dll", L"TextInputFramework.dll", L"oleacc.dll", L"UIAutomationCore.dll",
  L"InputHost.dll", L"wtsapi32.dll", L"winsta.dll", L"userenv.dll", L"cfgmgr32.dll", L"setupapi.dll", L"powrprof.dll", L"pdh.dll",
  L"wevtapi.dll", L"winspool.drv", L"hid.dll", L"winfsp-x64.dll", L"WindowsCodecs.dll", L"nvldumdx.dll", L"nvapi64.dll", L"nvcuda.dll",
  L"amdxc64.dll", L"amdihk64.dll", L"nv*", L"amd*", L"ati*", L"ig*", L"mfx*", L"libmfx*", L"libvpl*", L"d3d*", L"mf*", L"msmpeg2*"};
// The ones that stand between the place where something went wrong and the end of the process, whatever it was: an
// exception nobody takes walks through them (crash_stack.hpp).
inline constexpr bool crashModuleIsRuntime(uint32_t module) { return (module >= 2 && module <= 8) || module == 32; }

// The number of a file's name. Takes no lock, allocates nothing and asks no language setting: a thread that crashed calls it.
inline constexpr uint32_t crashModule(const wchar_t* name, size_t length) {
  const auto lower = [](wchar_t letter) { return letter >= L'A' && letter <= L'Z' ? wchar_t(letter + (L'a' - L'A')) : letter; };
  uint32_t family = 0;
  for (uint32_t n = 0; n < std::size(crashModules); ++n) {
    const wchar_t* one = crashModules[n]; size_t at = 0;
    while (one[at] && at < length && lower(one[at]) == lower(name[at])) ++at;
    if (!one[at] && at == length) return n + 1;
    if (!family && one[at] == L'*') family = n + 1;
  }
  return family;
}
template <size_t Size> constexpr uint32_t crashModule(const wchar_t (&name)[Size]) { return crashModule(name, Size - 1); }
static_assert(crashModule(L"MultitapHost.exe") == 1 && crashModule(L"NTDLL.DLL") == 2 && crashModule(L"msvcp140.dll") == 6 && crashModule(L"msvcp140_atomic_wait.dll") == 32);
}
