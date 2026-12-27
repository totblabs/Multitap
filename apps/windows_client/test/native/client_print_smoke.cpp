// print-v1 client printing on this PC's real Windows APIs, without paper or a
// dialog: a generated two-page PDF is opened with Windows.Data.Pdf, rendered
// through the Direct2D print control onto the in-box "Microsoft Print to PDF"
// printer with the job output written to a file (print to file), and the
// result is opened again and counted. The same print stopped after a page
// leaves no document and no job. Also the save path's link refusal and
// the printers listing. Prints nothing; installs and changes no printer.
// The print channel with a stand-in print job: a remote window that closes, a
// print that is stopped, a spooler that reports later.
#include "client_print.h"
#include <winspool.h>
#include "client_print_fit.h"

#include <shlwapi.h>
#include <winrt/base.h>
#include <winrt/Windows.Data.Pdf.h>
#include <winrt/Windows.Storage.Streams.h>
#include <shcore.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <regex>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "shlwapi.lib")

namespace {
int failures = 0;
void Require(bool ok, const char* what) {
  if (!ok) { ++failures; std::cerr << "FAILED: " << what << "\n"; }
}

// A small valid PDF: [pages] Letter pages, each with a line of text and a box.
std::string MakePdf(int pages) {
  std::vector<std::string> objects;
  objects.push_back("<< /Type /Catalog /Pages 2 0 R >>");
  std::string kids;
  for (int i = 0; i < pages; ++i) kids += std::to_string(4 + i * 2) + " 0 R ";
  objects.push_back("<< /Type /Pages /Kids [" + kids + "] /Count " + std::to_string(pages) + " >>");
  objects.push_back("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>");
  for (int i = 0; i < pages; ++i) {
    const std::string content = "BT /F1 24 Tf 72 700 Td (Multitap print-v1 page " + std::to_string(i + 1) + ") Tj ET 72 72 300 200 re S";
    objects.push_back("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 3 0 R >> >> /Contents " + std::to_string(5 + i * 2) + " 0 R >>");
    objects.push_back("<< /Length " + std::to_string(content.size()) + " >>\nstream\n" + content + "\nendstream");
  }
  std::string out = "%PDF-1.4\n";
  std::vector<size_t> offsets;
  for (size_t i = 0; i < objects.size(); ++i) {
    offsets.push_back(out.size());
    out += std::to_string(i + 1) + " 0 obj\n" + objects[i] + "\nendobj\n";
  }
  const size_t xref = out.size();
  out += "xref\n0 " + std::to_string(objects.size() + 1) + "\n0000000000 65535 f \n";
  for (const auto offset : offsets) { char line[32]; std::snprintf(line, sizeof(line), "%010zu 00000 n \n", offset); out += line; }
  out += "trailer\n<< /Size " + std::to_string(objects.size() + 1) + " /Root 1 0 R >>\nstartxref\n" + std::to_string(xref) + "\n%%EOF\n";
  return out;
}
}  // namespace

// Fit math: portrait/landscape, A4 vs Letter, margins (DIPs, 96 per inch).
bool Near(float a, float b) { return std::fabs(a - b) < 0.05f; }
void CheckFit() {
  using multitap::FitPage; using multitap::PaperArea;
  const PaperArea a4{793.7f, 1122.5f, 16.0f}, letter{816.0f, 1056.0f, 16.0f};
  // A Letter page on A4: wider than the printable width, so scaled down, centred.
  auto f = FitPage(816, 1056, a4);
  Require(f.fitted && !f.landscape && Near(f.paperWidth, 793.7f) && Near(f.paperHeight, 1122.5f), "portrait page: portrait A4");
  Require(f.scale < 1 && Near(f.scale, (793.7f - 32) / 816) && Near(f.offsetX, (793.7f - 816 * f.scale) / 2) && Near(f.offsetY, (1122.5f - 1056 * f.scale) / 2), "Letter on A4 shrinks to the printable width, centred");
  Require(f.offsetX >= 16 - 0.05f && f.offsetY >= 16 - 0.05f, "nothing falls inside the margins");
  // A4 page on Letter: the height limits it.
  f = FitPage(793.7f, 1122.5f, letter);
  Require(Near(f.scale, (1056 - 32) / 1122.5f), "A4 on Letter shrinks to the printable height");
  // A page that fits is never enlarged and sits in the middle.
  f = FitPage(400, 500, a4);
  Require(f.scale == 1 && Near(f.offsetX, (793.7f - 400) / 2) && Near(f.offsetY, (1122.5f - 500) / 2), "a small page stays 100% and centred");
  // Landscape page turns the paper.
  f = FitPage(1056, 816, letter);
  Require(f.landscape && Near(f.paperWidth, 1056) && Near(f.paperHeight, 816) && Near(f.scale, (816 - 32) / 816.0f), "landscape Letter page: landscape paper, limited by height");
  f = FitPage(1122.5f, 793.7f, a4);
  Require(f.landscape && Near(f.paperWidth, 1122.5f) && f.scale < 1, "landscape A4 page on A4 paper with margins shrinks slightly");
  // Zero margin and exact size: unchanged.
  f = FitPage(793.7f, 1122.5f, {793.7f, 1122.5f, 0});
  Require(f.scale == 1 && Near(f.offsetX, 0) && Near(f.offsetY, 0), "borderless exact fit is 1:1 at the origin");
  // Paper given long side first, or unknown: no change / 1:1.
  f = FitPage(612, 792, {1122.5f, 793.7f, 10});
  Require(f.fitted && !f.landscape && Near(f.paperWidth, 793.7f), "paper edges are ordered by size");
  f = FitPage(612, 792, {});
  Require(!f.fitted && f.scale == 1 && f.offsetX == 0 && Near(f.paperWidth, 612) && Near(f.paperHeight, 792), "unknown paper keeps the page size 1:1");
  f = FitPage(612, 792, {100, 200, 60});
  Require(!f.fitted, "margins eating the paper are not trusted");
}

// What the spooler's status bits mean for the person at the dialog.
void CheckStatus() {
  const auto code = [](DWORD status, DWORD attributes = 0) { return std::string(multitap::PrinterStatusCode(status, attributes)); };
  Require(code(0).empty() && code(PRINTER_STATUS_PRINTING).empty() && code(PRINTER_STATUS_TONER_LOW).empty() && code(PRINTER_STATUS_BUSY).empty(), "a working printer (even printing, busy or low on toner) has no warning");
  Require(code(PRINTER_STATUS_OFFLINE) == "print_printer_offline" && code(0, PRINTER_ATTRIBUTE_WORK_OFFLINE) == "print_printer_offline", "offline by status or by 'use printer offline'");
  Require(code(PRINTER_STATUS_PAUSED) == "print_printer_paused", "paused");
  Require(code(PRINTER_STATUS_PAPER_OUT) == "print_printer_attention" && code(PRINTER_STATUS_PAPER_JAM) == "print_printer_attention" && code(PRINTER_STATUS_DOOR_OPEN) == "print_printer_attention" && code(PRINTER_STATUS_NO_TONER) == "print_printer_attention" && code(PRINTER_STATUS_USER_INTERVENTION) == "print_printer_attention", "paper, jam, cover, toner and user intervention need attention");
  Require(code(PRINTER_STATUS_ERROR) == "print_printer_error" && code(PRINTER_STATUS_NOT_AVAILABLE) == "print_printer_error", "error and not available");
  Require(code(PRINTER_STATUS_OFFLINE | PRINTER_STATUS_PAPER_OUT) == "print_printer_offline" && code(PRINTER_STATUS_PAUSED | PRINTER_STATUS_PAPER_OUT) == "print_printer_paused" && code(PRINTER_STATUS_ERROR | PRINTER_STATUS_PAPER_OUT) == "print_printer_error", "the most blocking reason wins");
  Require(multitap::LocalPrinterStatus(L"Multitap no such printer").empty() && multitap::LocalPrinterStatus(L"").empty(), "an unknown printer cannot be asked: no warning, no crash");
  for (const wchar_t* port : {L"PORTPROMPT:", L"FILE:", L"SHRFAX:", L"LPT1:,FILE:", L""}) Require(multitap::PrinterPortAsks(port), "Windows asks something first, or it cannot be known");
  for (const wchar_t* port : {L"USB001", L"LPT1:", L"nul:", L"IP_192.0.2.1", L"WSD-0a1b2c3d"}) Require(!multitap::PrinterPortAsks(port), "a printer that takes the job as it comes");
  Require(multitap::LocalPrinterAsks(L"Multitap no such printer"), "an unknown printer: its report is waited for");
  for (const auto& printer : multitap::LocalPrinters()) if (printer.name == L"Microsoft Print to PDF") Require(multitap::LocalPrinterStatus(printer.name).empty() && multitap::LocalPrinterAsks(printer.name), "the in-box PDF printer is ready, and asks where to save");
}

// A remote window closing while its print still renders pages: the window
// thread (every window of the app) does not wait for it. The print goes on by
// itself, at the latest until the app ends (FinishClosed); the request queued
// behind it is answered without being run, and the print as still in progress.
// Its wait for the spooler's report is told to end (the job is the spooler's).
struct Answer { bool answered = false, error = false; flutter::EncodableValue value; };
class Recorder final : public flutter::MethodResult<flutter::EncodableValue> {
 public:
  explicit Recorder(Answer* answer) : answer_(answer) {}
 protected:
  void SuccessInternal(const flutter::EncodableValue* result) override { answer_->answered = true; if (result) answer_->value = *result; }
  void ErrorInternal(const std::string&, const std::string&, const flutter::EncodableValue*) override { answer_->answered = answer_->error = true; }
  void NotImplementedInternal() override { answer_->answered = answer_->error = true; }
 private:
  Answer* answer_;
};
void CheckClosingWindow() {
  using V = flutter::EncodableValue; using M = flutter::EncodableMap;
  const HANDLE started = CreateEventW(nullptr, TRUE, FALSE, nullptr), release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  std::atomic<bool> finished{false}, stopSeen{false};
  multitap::ClientPrintChannel::test_print = [&](const std::wstring&, const std::wstring&, int, const std::wstring&, multitap::LocalPrintReport& report, const multitap::PrintProgressFn& progress) {
    SetEvent(started);
    WaitForSingleObject(release, 10000);  // pages still rendering, at most 10 s
    finished = progress(1, 1);  // nobody has stopped it
    report.asks = true;
    report.wait = [&](HANDLE stop) {
      stopSeen = stop && WaitForSingleObject(stop, 0) == WAIT_OBJECT_0;
      return multitap::LocalPrintOutcome{true, "", 1};
    };
    return multitap::LocalPrintOutcome{true, "print_in_progress", 1};
  };
  const HWND window = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
  Answer print, printers;
  auto channel = std::make_unique<multitap::ClientPrintChannel>(window);
  channel->Handle(flutter::MethodCall<V>("print", std::make_unique<V>(M{{V("path"), V(std::string("document.pdf"))}, {V("printer"), V(std::string("Multitap test printer"))},
                                                                     {V("copies"), V(1)}, {V("title"), V(std::string("closing"))}})),
                  std::make_unique<Recorder>(&print));
  Require(WaitForSingleObject(started, 10000) == WAIT_OBJECT_0, "the stand-in print started");
  channel->Handle(flutter::MethodCall<V>("printers", nullptr), std::make_unique<Recorder>(&printers));
  const auto began = std::chrono::steady_clock::now();
  channel.reset();
  const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
  Require(waited < 500, "closing the window did not wait for the running print");
  Require(!finished, "the print was still running when the window had closed");
  const auto* outcome = std::get_if<M>(&print.value);
  Require(print.answered && !print.error && outcome && outcome->at(V("ok")) == V(true) && outcome->at(V("code")) == V(std::string("print_in_progress")),
          "the running print was answered as still in progress");
  Require(printers.answered && !printers.error && printers.value.IsNull(), "the request queued behind it was answered without being run");
  SetEvent(release);
  multitap::ClientPrintChannel::FinishClosed();
  Require(finished, "the print went on to its end after the window closed");
  Require(stopSeen, "the print was told to stop waiting for the spooler");
  multitap::ClientPrintChannel::test_print = nullptr;
  DestroyWindow(window); CloseHandle(started); CloseHandle(release);
  std::cout << "{\"closingWindowWaitedMs\":" << waited << "}\n";
}

// A window's print channel; its own messages bring the answers, as in the app.
struct PrintView {
  using V = flutter::EncodableValue; using M = flutter::EncodableMap;
  const HWND window = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
  std::unique_ptr<multitap::ClientPrintChannel> channel = std::make_unique<multitap::ClientPrintChannel>(window);
  ~PrintView() { channel.reset(); DestroyWindow(window); }
  void Ask(const char* method, Answer& answer, M args = {}) {
    channel->Handle(flutter::MethodCall<V>(method, std::make_unique<V>(std::move(args))), std::make_unique<Recorder>(&answer));
  }
  void Print(Answer& answer) {
    Ask("print", answer, M{{V("path"), V(std::string("document.pdf"))}, {V("printer"), V(std::string("Multitap test printer"))}, {V("copies"), V(1)}, {V("title"), V(std::string("stopping"))}});
  }
  // Whether [answer] comes within [milliseconds].
  bool Comes(const Answer& answer, DWORD milliseconds = 10000) {
    for (const ULONGLONG until = GetTickCount64() + milliseconds; !answer.answered && GetTickCount64() < until;) {
      MSG message;
      while (PeekMessageW(&message, window, 0, 0, PM_REMOVE)) if (message.message == multitap::ClientPrintChannel::completed_message) channel->Complete();
      if (!answer.answered) MsgWaitForMultipleObjects(0, nullptr, FALSE, 20, QS_ALLINPUT);
    }
    return answer.answered;
  }
};
bool Is(const Answer& print, bool ok, const char* code) {
  using V = flutter::EncodableValue;
  const auto* outcome = std::get_if<flutter::EncodableMap>(&print.value);
  return print.answered && !print.error && outcome && outcome->at(V("ok")) == V(ok) && outcome->at(V("code")) == V(std::string(code));
}
void CheckStoppedAndSpooled() {
  using V = flutter::EncodableValue; using M = flutter::EncodableMap;
  // A print of three pages, each let go by the test, and then the spooler's word on it.
  const HANDLE page = CreateEventW(nullptr, FALSE, FALSE, nullptr), started = CreateEventW(nullptr, FALSE, FALSE, nullptr), spooler = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  std::atomic<int> pages{0}; std::atomic<bool> asks{false}, waited{false}; std::string said;
  multitap::ClientPrintChannel::test_print = [&](const std::wstring&, const std::wstring&, int, const std::wstring&, multitap::LocalPrintReport& report, const multitap::PrintProgressFn& progress) {
    pages = 0;
    if (!progress(0, 3)) return multitap::LocalPrintOutcome{false, "print_cancelled"};
    for (int done = 1; done <= 3; ++done) {
      SetEvent(started);
      WaitForSingleObject(page, 10000);
      pages = done;
      if (!progress(done, 3)) return multitap::LocalPrintOutcome{false, "print_cancelled"};
    }
    report.asks = asks;
    report.wait = [&](HANDLE stop) {
      const HANDLE both[2] = {spooler, stop};
      if (WaitForMultipleObjects(2, both, FALSE, 10000) == WAIT_OBJECT_0) return multitap::LocalPrintOutcome{said.empty(), said, 3};
      waited = WaitForSingleObject(stop, 0) != WAIT_OBJECT_0;
      return multitap::LocalPrintOutcome{true, "print_in_progress", 3};
    };
    return multitap::LocalPrintOutcome{true, "print_in_progress", 3};
  };
  const auto let = [&](int count) { for (int i = 0; i < count; ++i) { Require(WaitForSingleObject(started, 10000) == WAIT_OBJECT_0, "the next page began"); SetEvent(page); } };
  const auto job = [](const Answer& print) { const auto& outcome = std::get<M>(print.value); const auto found = outcome.find(V("job")); return found == outcome.end() ? V() : found->second; };
  {
    PrintView view;
    Answer nothing, print, stop, again;
    view.Ask("cancel", nothing);
    Require(nothing.answered && !nothing.error, "with no print to stop the answer comes at once");
    view.Print(print);
    let(1);
    Require(WaitForSingleObject(started, 10000) == WAIT_OBJECT_0, "the second page began");
    view.Ask("cancel", stop);
    Require(!view.Comes(stop, 200) && !print.answered, "a page is on its way: neither has an answer yet");
    SetEvent(page);
    Require(view.Comes(stop) && Is(print, false, "print_cancelled"), "the print ended as cancelled, and says so first");
    Require(pages == 2, "no page followed the one that was on its way");
    // The stop was for that print only.
    view.Print(again);
    let(3);
    Require(view.Comes(again) && Is(again, true, "print_in_progress") && pages == 3, "the next print sends all its pages, and is answered before the spooler reports");
    Answer unknown, late, report;
    view.Ask("cancel", late);
    Require(late.answered, "nothing is left to stop: the answer comes at once");
    view.Ask("spooled", unknown, M{{V("job"), V(99)}});
    Require(unknown.answered && unknown.value == V(std::string()), "nothing is known of another job");
    view.Ask("spooled", report, M{{V("job"), job(again)}});
    Require(!view.Comes(report, 200), "the spooler has not reported yet");
    said = "print_failed";
    SetEvent(spooler);
    Require(view.Comes(report) && report.value == V(std::string("print_failed")), "a failure after the last page is told later");
  }
  {
    // Fine, and known before it is asked about.
    PrintView view;
    Answer print, report;
    said.clear();
    view.Print(print);
    let(3);
    Require(view.Comes(print), "answered with its last page");
    SetEvent(spooler);
    Sleep(200);
    view.Ask("spooled", report, M{{V("job"), job(print)}});
    Require(view.Comes(report) && report.value == V(std::string()), "nothing went wrong with it");
  }
  {
    // The printer asks where to save: closing that is a cancel, so it is waited for.
    PrintView view;
    Answer print, stop;
    asks = true; said = "print_cancelled";
    view.Print(print);
    let(3);
    Require(!view.Comes(print, 200), "the person has the printer's own dialog up");
    int done = 0, total = 0;
    view.channel->Progress(done, total);
    Require(done == 3 && total == 3, "every page is with the printer");
    view.Ask("cancel", stop);
    Require(stop.answered && !view.Comes(print, 200), "there is no page left to stop");
    SetEvent(spooler);
    Require(view.Comes(print) && Is(print, false, "print_cancelled") && job(print).IsNull(), "closing the printer's dialog is a cancel");
  }
  {
    // The window goes while the spooler still works.
    PrintView view;
    Answer print, report;
    asks = false;
    view.Print(print);
    let(3);
    Require(view.Comes(print), "answered with its last page");
    view.Ask("spooled", report, M{{V("job"), job(print)}});
    const ULONGLONG began = GetTickCount64();
    view.channel.reset();
    multitap::ClientPrintChannel::FinishClosed();
    Require(GetTickCount64() - began < 2000 && !waited, "nobody waits for the spooler any more");
    Require(report.answered && report.value.IsNull(), "and what asked for its report is answered");
  }
  multitap::ClientPrintChannel::test_print = nullptr;
  for (const HANDLE event : {page, started, spooler}) CloseHandle(event);
}

constexpr wchar_t kJobTitle[] = L"Multitap print smoke";
// This test's jobs in the printer's queue, or -1 when it cannot be read.
int QueuedJobs(const std::wstring& printer) {
  std::wstring name = printer; HANDLE handle = nullptr;
  if (!OpenPrinterW(name.data(), &handle, nullptr)) return -1;
  DWORD needed = 0, count = 0;
  EnumJobsW(handle, 0, 100, 1, nullptr, 0, &needed, &count);
  std::vector<BYTE> buffer(needed);
  int found = 0;
  if (needed) {
    if (!EnumJobsW(handle, 0, 100, 1, buffer.data(), needed, &needed, &count)) found = -1;
    const auto* jobs = reinterpret_cast<const JOB_INFO_1W*>(buffer.data());
    for (DWORD i = 0; found >= 0 && i < count; ++i) if (jobs[i].pDocument && std::wstring(jobs[i].pDocument) == kJobTitle) ++found;
  }
  ClosePrinter(handle);
  return found;
}
// The driver's output in a file. Its buffered writes reach the file when the stream is released.
IStream* OutputFile(const std::filesystem::path& path) {
  IStream* stream = nullptr;
  Require(SUCCEEDED(SHCreateStreamOnFileEx(path.c_str(), STGM_CREATE | STGM_READWRITE | STGM_SHARE_DENY_NONE, FILE_ATTRIBUTE_NORMAL, TRUE, nullptr, &stream)), "output stream");
  return stream;
}
// A print that is stopped after [pages] of its four: no more of them is sent, no
// document comes out, and the spooler does not keep the job.
void CheckStoppedPrint(const std::wstring& input, const std::wstring& printer, const std::filesystem::path& output, int pages) {
  IStream* stream = OutputFile(output);
  if (!stream) return;
  int last = -1;
  multitap::LocalPrintReport report;
  const auto outcome = multitap::SendLocalPdf(input, printer, 2, kJobTitle, report, [&](int done, int) { last = done; return done < pages; }, stream);
  stream->Release();
  Require(!outcome.ok && outcome.code == "print_cancelled" && !report.wait, "a stopped print is a cancel, with nothing to wait for");
  Require(last == pages, "it was stopped before its next page");
  int left = -1;
  for (int i = 0; i < 100 && (left = QueuedJobs(printer)) != 0; ++i) Sleep(100);
  Require(left == 0, "the spooler dropped the stopped job");
  Require(multitap::LocalPdfPages(output.wstring()) == 0, "no document came of it");
  std::cout << "{\"stoppedAfterPages\":" << pages << ",\"jobsLeft\":" << left << ",\"outputPages\":" << multitap::LocalPdfPages(output.wstring()) << "}\n";
}

int main() {
  CheckFit();
  CheckStatus();
  CheckClosingWindow();
  CheckStoppedAndSpooled();
  winrt::init_apartment(winrt::apartment_type::multi_threaded);
  const auto root = std::filesystem::temp_directory_path() / (L"multitap-client-print-" + std::to_wstring(GetCurrentProcessId()));
  std::error_code ignored; std::filesystem::remove_all(root, ignored); std::filesystem::create_directories(root);
  const auto input = root / L"document.pdf", output = root / L"printed.pdf";
  { std::ofstream file(input, std::ios::binary); const auto pdf = MakePdf(2); file.write(pdf.data(), std::streamsize(pdf.size())); }

  Require(multitap::LocalPdfPages(input.wstring()) == 2, "Windows.Data.Pdf opens the document with its 2 pages");
  { std::ofstream file(root / L"not.pdf", std::ios::binary); file << "hello"; }
  Require(multitap::LocalPdfPages((root / L"not.pdf").wstring()) == 0, "a file that is not a PDF is refused");
  const auto printers = multitap::LocalPrinters();
  std::wstring target;
  for (const auto& printer : printers) if (printer.name == L"Microsoft Print to PDF") target = printer.name;
  multitap::LocalPrintReport report;
  const auto refused = multitap::SendLocalPdf(input.wstring(), L"Multitap no such printer", 1, L"smoke", report);
  Require(!refused.ok && refused.code == "print_printer_unavailable", "an unknown printer is refused before anything is sent");
  Require(!multitap::SendLocalPdf(input.wstring(), target.empty() ? L"x" : target, 0, L"smoke", report).ok && !report.wait, "zero copies are refused");

  int images = -1, fonts = -1; std::string boxes; bool printed = false; int outputPages = 0; uint64_t outputBytes = 0;
  if (target.empty()) {
    std::cout << "{\"printToPdfAvailable\":false}\n";
  } else {
    for (const int pages : {0, 1, 4}) CheckStoppedPrint(input.wstring(), target, root / (L"stopped" + std::to_wstring(pages) + L".pdf"), pages);
    IStream* stream = OutputFile(output);
    if (stream) {
      std::vector<std::pair<int, int>> reported;
      const auto sent = multitap::SendLocalPdf(input.wstring(), target, 2, kJobTitle, report, [&](int done, int total) { reported.emplace_back(done, total); return true; }, stream);
      Require(sent.ok && report.wait && !report.asks, "every page is with Windows; into a file nobody is asked");
      // The app deletes its copy of the document when the dialog closes.
      Require(std::filesystem::remove(input, ignored), "the document is free again before the spooler has reported");
      const auto outcome = report.wait ? report.wait(nullptr) : sent;
      report.wait = nullptr;  // It holds the print, and the print the output.
      std::cout << "{\"printOk\":" << (outcome.ok ? "true" : "false") << ",\"code\":\"" << outcome.code << "\",\"pages\":" << outcome.pages << "}\n";
      Require(outcome.ok && outcome.code.empty() && outcome.pages == 2, "the job was handed over completely (package completion)");
      // Real page callbacks: 0/4 first, then 1..4 of 4 (2 pages x 2 copies).
      Require(reported.size() == 5 && reported.front() == std::make_pair(0, 4) && reported.back() == std::make_pair(4, 4), "progress was reported per page");
      for (size_t i = 1; i < reported.size(); ++i) Require(reported[i].first == static_cast<int>(i) && reported[i].second == 4, "progress counts up one page at a time");
      stream->Release();
      std::ifstream file(output, std::ios::binary); std::stringstream all; all << file.rdbuf();
      const auto text = all.str();
      if (text.rfind("%PDF-", 0) == 0 && text.find("%%EOF", text.size() > 64 ? text.size() - 64 : 0) != std::string::npos) outputBytes = text.size();
      file.close();
      outputPages = outputBytes ? multitap::LocalPdfPages(output.wstring()) : 0;
      printed = outputBytes > 0;
      // Vector path: text stays text (fonts) and no page is one image.
      const auto count = [&](const char* needle) { int n = 0; for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) ++n; return n; };
      images = count("/Subtype/Image") + count("/Subtype /Image"); fonts = count("/FontFile") + count("/Type/Font") + count("/Type /Font");
      // Page boxes of the driver output (points), when stored uncompressed.
      const std::regex mediaBox("/MediaBox\\s*\\[([^\\]]*)\\]");
      for (std::sregex_iterator it(text.begin(), text.end(), mediaBox), end; it != end; ++it) boxes += "[" + (*it)[1].str() + "]";
      Require(printed, "the printer driver produced a complete PDF");
      Require(images == 0 && fonts > 0, "output is vector: fonts present, no page image");
      Require(outputPages == 4, "two collated copies of two pages came out (4 pages)");
    }
  }
  std::cout << "{\"kind\":\"client-print-v1\",\"failures\":" << failures << ",\"printers\":" << printers.size() << ",\"printToPdf\":" << (target.empty() ? "false" : "true")
            << ",\"printedToFile\":" << (printed ? "true" : "false") << ",\"outputPages\":" << outputPages << ",\"outputBytes\":" << outputBytes << ",\"images\":" << images << ",\"fonts\":" << fonts << ",\"mediaBoxes\":\"" << boxes << "\",\"paper\":false}\n";
  std::filesystem::remove_all(root, ignored);
  return failures ? 1 : 0;
}
