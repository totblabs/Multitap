// The product's own data object for many virtual files, given to the shell's own drop target of a folder (the engine of an Explorer paste and
// drop): every file arrives, each with the mark that it comes from the internet. No window of Explorer, no pointer, no clipboard. Windows 11 and
// Server 2025 read one mark for each file without looking how long the block is: with one for all of them (apps up to 1.1.111, Hosts up to
// 1.1.114) the shell read past it. Under page heap (gflags or Image File Execution Options, on a throw-away machine) such a read ends the program.
//   clipboard_marks_qa <private directory> [files, 300]
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "pull.hpp"
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <fstream>
#include <iostream>
#include <stdexcept>
namespace clip = multitap::clipboard;
namespace fs = std::filesystem;
namespace {
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
std::string slurp(const fs::path& path) { std::ifstream in(path, std::ios::binary); return {std::istreambuf_iterator<char>(in), {}}; }
}

int wmain(int argc, wchar_t** argv) {
  try {
    require(argc >= 2, "usage: clipboard_marks_qa <private directory> [files]");
    const fs::path root = fs::path(argv[1]) / L"marks"; const int files = argc > 2 ? _wtoi(argv[2]) : 300;
    require(files > 0 && !fs::exists(root), "a new directory and a number of files");
    const fs::path source = root / L"source", destination = root / L"destination"; fs::create_directories(source / L"Top"); fs::create_directories(destination);
    require(SUCCEEDED(OleInitialize(nullptr)), "OleInitialize");
    std::vector<clip::TreeEntry> entries; clip::TreeEntry top; top.relative = L"Top"; top.source = source / L"Top"; top.directory = true; entries.push_back(top);
    for (int i = 0; i < files; ++i) {
      clip::TreeEntry file; file.relative = L"Top\\file " + std::to_wstring(i) + L".txt"; file.source = source / file.relative; const std::string body = "file " + std::to_string(i);
      { std::ofstream out(file.source, std::ios::binary); out << body; } file.size = body.size(); entries.push_back(file);
    }
    IDataObject* object = clip::createLocalTreeObject(entries); require(object != nullptr, "the data object");
    IShellItem* item = nullptr; require(SUCCEEDED(SHCreateItemFromParsingName(destination.c_str(), nullptr, IID_PPV_ARGS(&item))), "destination");
    IDropTarget* target = nullptr; require(SUCCEEDED(item->BindToHandler(nullptr, BHID_SFUIObject, IID_PPV_ARGS(&target))), "drop target");
    POINTL at{}; DWORD effect = DROPEFFECT_COPY; require(SUCCEEDED(target->DragEnter(object, MK_LBUTTON, at, &effect)), "DragEnter"); effect = DROPEFFECT_COPY;
    require(SUCCEEDED(target->Drop(object, 0, at, &effect)), "Drop");
    const auto pump = [](DWORD ms) { for (const auto end = GetTickCount64() + ms; GetTickCount64() < end; Sleep(10)) { MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); } } };
    const auto marked = [&](const clip::TreeEntry& entry) { return slurp((destination / entry.relative).wstring() + L":Zone.Identifier").find("ZoneId=3") != std::string::npos; };
    int arrived = 0, right = 0; 
    // As long as it takes, while files go on arriving: Windows Server 2022 needs 0.2 s for each one under page heap.
    for (auto end = GetTickCount64() + 60000; GetTickCount64() < end && arrived < files; pump(200)) {
      const int before = arrived; arrived = 0; for (const auto& entry : entries) if (!entry.directory && fs::exists(destination / entry.relative)) ++arrived;
      if (arrived > before) end = GetTickCount64() + 60000;
    }
    pump(1000); int marks = 0; std::string row;
    for (const auto& entry : entries) if (!entry.directory) { if (slurp(destination / entry.relative) == slurp(entry.source)) ++right; const bool on = marked(entry); marks += on; if (row.size() < 80) row += on ? '3' : '-'; }
    std::cout << "files " << files << ", arrived " << arrived << ", the same " << right << ", marked " << marks << "\n  " << row << std::endl;
    target->Release(); item->Release(); object->Release(); OleUninitialize();
    require(arrived == files && right == files, "not every file arrived"); require(marks == files, "a file without its mark");
    return 0;
  } catch (const std::exception& error) { std::cout << "FAILED: " << error.what() << std::endl; return 1; }
}
