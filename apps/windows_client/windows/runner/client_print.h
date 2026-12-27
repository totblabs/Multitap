#pragma once
#include <flutter/encodable_value.h>
#include <flutter/method_channel.h>
#include <windows.h>
#include <objidl.h>
#include <functional>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace multitap {
// print-v1 on this PC (lib/data/native_print.dart): the PDF a VM printed to
// its Multitap printer is opened with Windows' own PDF renderer
// (Windows.Data.Pdf) and printed through the Direct2D print control on the XPS
// print path (vector pages, the printer's own driver and defaults), or copied
// where the user saves it. No third-party PDF engine. Only fixed result codes
// leave this file; document names and paths are never logged.
struct LocalPrinterInfo { std::wstring name; bool isDefault = false; };
std::vector<LocalPrinterInfo> LocalPrinters();
// ok with print_in_progress: Windows has every page, the spooler has not said
// yet what became of the job.
struct LocalPrintOutcome { bool ok = false; std::string code; int pages = 0; };
// What the spooler says is wrong with a printer, as a fixed code (a printer
// that is offline or paused still takes the job; it waits in its queue):
// print_printer_offline, print_printer_paused, print_printer_attention (paper,
// toner, cover), print_printer_error, or "" when nothing is wrong.
const char* PrinterStatusCode(DWORD status, DWORD attributes);
// The same for the named printer, asked of the spooler; "" when it cannot be
// asked.
std::string LocalPrinterStatus(const std::wstring& printer);
// Whether Windows asks the person something of its own (where to save, a fax
// number) before the spooler gets what is printed to this port.
bool PrinterPortAsks(const std::wstring& port);
// The same for the named printer, asked of the spooler; true when it cannot be
// asked.
bool LocalPrinterAsks(const std::wstring& printer);
// The page count, or 0 when Windows cannot open the document as a PDF.
int LocalPdfPages(const std::wstring& path);
struct LocalPdfPreview {
  float width = 0, height = 0;
  int page = 0, pages = 0;
  std::vector<uint8_t> png;
};
LocalPdfPreview PreviewLocalPdf(const std::wstring& path, int page);
// [progress] (optional) is asked before the first page and after every page
// handed to the print control whether another may follow: (pages done, pages in
// all, copies included); called on the printing thread. False drops the job,
// as AbortDoc does (print_cancelled).
using PrintProgressFn = std::function<bool(int done, int total)>;
// A print whose pages are all with Windows; its document is free again.
struct LocalPrintReport {
  // [LocalPrinterAsks]: until the person has answered, it may still end as a cancel.
  bool asks = false;
  // The spooler's word on the job, or print_in_progress when it has none within
  // two minutes or [stop] (optional) is set first: the job is its own either way.
  std::function<LocalPrintOutcome(HANDLE stop)> wait;
};
// Sends the document's pages to the printer; ok when Windows has all of them,
// and then [report] is set. With [output] the printer driver's output is
// written there (print to file) instead of to the printer's port; for the
// native smoke test.
LocalPrintOutcome SendLocalPdf(const std::wstring& path, const std::wstring& printer, int copies, const std::wstring& title, LocalPrintReport& report,
                               const PrintProgressFn& progress = nullptr, IStream* output = nullptr);
// Asks where to save (Windows' save dialog over [owner]) and writes a copy
// there, never through a link or into a file with other names (hard links).
LocalPrintOutcome SaveLocalPdf(HWND owner, const std::wstring& path, const std::wstring& suggestedName);

class ClientPrintChannel {
 public:
  static constexpr UINT completed_message = WM_APP + 191;
  explicit ClientPrintChannel(HWND reply_window);
  // Answers every request on this (the UI) thread and does not wait for the
  // worker: a print still sending its pages goes on by itself (FinishClosed).
  ~ClientPrintChannel();
  // printers / pages / preview / print run on a worker thread (MTA); save shows its
  // dialog on the calling (UI) thread. "print" is answered once Windows has every
  // page (with a "job" that "spooled" is asked about later), or with the
  // spooler's report where the printer asks something first. "cancel" stops the
  // print before its next page; answered once none of its pages follows.
  void Handle(const flutter::MethodCall<flutter::EncodableValue>& call,
              std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result);
  void Complete();
  // The running print job's progress (pages done / in all), or 0/0 when none.
  void Progress(int& done, int& total) const;
  // Tests only: stands in for SendLocalPdf in "print" (the report's [stop] is set when the window closes).
  static inline std::function<LocalPrintOutcome(const std::wstring& path, const std::wstring& printer, int copies, const std::wstring& title,
                                                LocalPrintReport& report, const PrintProgressFn& progress)> test_print;
  // At the app's end: waits for the workers of closed windows (a print still
  // sending its pages; none waits for the spooler's report any longer).
  static void FinishClosed();
 private:
  struct State;
  std::shared_ptr<State> state_;
  std::thread thread_;
  // Requests waiting for their answer, by job number: the method and its result.
  std::map<uint64_t, std::pair<std::string, std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>>>> waiting_;
  uint64_t next_job_ = 0;
};
}
