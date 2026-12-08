// The file a service start takes the last measured frame rate from (refresh_ceiling_store.hpp), on real files in
// a folder of this test's own. What a file may hold is refresh_ceiling_test's. A private file is one only SYSTEM
// and Administrators can touch, so the whole way (save, read back, replace) runs only when this test is started
// as an administrator; started as anyone else it shows that nothing it could plant is taken for the Host's own.
#include "refresh_ceiling_store.hpp"
#include <cstdio>
#include <fstream>

namespace {
using host::RefreshCeiling;
long long checks = 0;
void require(bool value, const char* reason) { if (!value) throw std::runtime_error(reason); ++checks; }
void plant(const std::filesystem::path& path, const std::string& bytes) { std::ofstream file(path, std::ios::binary | std::ios::trunc); file << bytes; }
std::string read(const std::filesystem::path& path) { std::ifstream file(path, std::ios::binary); return {std::istreambuf_iterator<char>(file), {}}; }
size_t entries(const std::filesystem::path& folder) { size_t count = 0; for (const auto& entry : std::filesystem::directory_iterator(folder)) { (void)entry; ++count; } return count; }
bool saves(const std::filesystem::path& path, const RefreshCeiling::Saved& saved) { try { host::saveRefreshCeilingFile(path, saved); return true; } catch (...) { return false; } }
}

int main() {
  std::filesystem::path root;
  int result = 1;
  try {
    const bool administrator = host::elevated();
    root = std::filesystem::current_path() / L".artifacts" / (L"refresh-ceiling-store-qa-" + host::temporarySuffix());
    const auto folder = root / L"private", path = folder / L"stream-refresh.json";
    std::filesystem::create_directories(folder);
    const RefreshCeiling::Saved first{2, "10de:1b38:0a1b2c3d", 113}, second{1, "1002:73bf:00000001;10de:1b38:0a1b2c3d", 144};
    const auto line = RefreshCeiling::bytes(first);

    // A folder anyone can write to is not the Host's private folder: nothing in it is read, nothing is written there.
    require(!host::loadRefreshCeilingFile(path), "A missing file was an answer");
    plant(path, line);
    require(!host::loadRefreshCeilingFile(path), "A file in a folder that is not private was taken for the Host's own");
    require(!saves(path, second) && read(path) == line && entries(folder) == 1, "A file was written into a folder that is not private, or a temporary stayed");
    std::filesystem::remove(path);

    if (administrator) {
      host::secureDirectory(folder, false);
      require(host::trustedPrivateFile(folder), "The test's private folder is not private");
      require(!host::loadRefreshCeilingFile(path), "A missing file in the private folder was an answer");
      require(saves(path, first) && host::trustedPrivateFile(path) && read(path) == line && entries(folder) == 1, "The answer was not written as one private file with the documented line");
      require(host::loadRefreshCeilingFile(path) == std::optional(first), "The Host cannot read back what it saved");
      require(saves(path, second) && host::loadRefreshCeilingFile(path) == std::optional(second) && entries(folder) == 1, "A new answer did not replace the old one, or a temporary stayed");
      // What the Host would not write is not saved, and what is there stays.
      require(!saves(path, {2, "NVIDIA", 113}) && !saves(path, {2, "10de:1b38:0a1b2c3d", 300}) && !saves(path, {0, "10de:1b38:0a1b2c3d", 113}), "An answer the reader refuses was written");
      require(host::loadRefreshCeilingFile(path) == std::optional(second) && entries(folder) == 1, "A refused save changed the file or left a temporary");
      // Bytes that are not the Host's line, in the Host's own private file: no answer.
      for (const std::string wrong : {std::string(), std::string("{}"), line + "\n", std::string(257, '{'), std::string("{\"schema\":1,\"mode\":2,\"adapters\":\"10de:1b38:0a1b2c3d\",\"rate\":999}")}) {
        require(host::writePrivateFile(path, wrong.data(), DWORD(wrong.size())) && !host::loadRefreshCeilingFile(path), "Bytes that are not the Host's line were an answer");
      }
      require(saves(path, first) && host::loadRefreshCeilingFile(path) == std::optional(first), "A good answer did not replace a bad file");
      // A folder in the file's place.
      std::filesystem::remove(path); std::filesystem::create_directory(path);
      require(!host::loadRefreshCeilingFile(path) && !saves(path, first), "A folder in the file's place was read or replaced");
    }
    std::printf("refresh ceiling store: %lld checks, %s\n", checks, administrator ? "as an administrator (real private files written and read back)" : "not as an administrator (the private file's own way was not run)");
    result = 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "refresh ceiling store test failed after %lld checks: %s\n", checks, error.what());
  }
  std::error_code ignored;
  if (!root.empty()) std::filesystem::remove_all(root, ignored);
  return result;
}
