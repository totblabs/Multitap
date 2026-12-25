// The file the service's start takes the "절전하지 않기" choice from (host_awake_store.hpp), on real files in a
// folder of this test's own. A private file is one only SYSTEM and Administrators can touch, so the whole way
// (save, read back, replace) runs only when this test is started as an administrator; started as anyone else it
// shows that nothing it could plant is taken for the Host's own.
#include "host_awake_store.hpp"
#include <cstdio>
#include <fstream>

namespace {
long long checks = 0;
void require(bool value, const char* reason) { if (!value) throw std::runtime_error(reason); ++checks; }
void plant(const std::filesystem::path& path, const std::string& bytes) { std::ofstream file(path, std::ios::binary | std::ios::trunc); file << bytes; }
std::string read(const std::filesystem::path& path) { std::ifstream file(path, std::ios::binary); return {std::istreambuf_iterator<char>(file), {}}; }
size_t entries(const std::filesystem::path& folder) { size_t count = 0; for (const auto& entry : std::filesystem::directory_iterator(folder)) { (void)entry; ++count; } return count; }
bool saves(const std::filesystem::path& path, bool on) { try { host::saveHostAwakeFile(path, on); return true; } catch (...) { return false; } }
}

int main() {
  std::filesystem::path root;
  int result = 1;
  try {
    const bool administrator = host::elevated();
    root = std::filesystem::current_path() / L".artifacts" / (L"host-awake-store-qa-" + host::temporarySuffix());
    const auto folder = root / L"private", path = folder / L"host-awake.json";
    std::filesystem::create_directories(folder);
    const std::string on = "{\"awake\":true}", off = "{\"awake\":false}";
    require(host::hostAwakeBytes(true) == on && host::hostAwakeBytes(false) == off, "The two lines changed");
    require(host::hostAwakeParse(on) == std::optional(true) && host::hostAwakeParse(off) == std::optional(false), "The Host cannot read its own lines");
    for (const std::string wrong : {std::string(), std::string("{}"), on + "\n", std::string("{\"awake\":1}"), std::string("{\"awake\": true}"), std::string("true"), std::string(65, '{')}) require(!host::hostAwakeParse(wrong), "Bytes that are not the Host's line were a choice");

    // A folder anyone can write to is not the Host's private folder: nothing in it is read, nothing is written there.
    require(!host::loadHostAwakeFile(path), "A missing file was a choice");
    plant(path, on);
    require(!host::loadHostAwakeFile(path), "A file in a folder that is not private was taken for the Host's own");
    require(!saves(path, false) && read(path) == on && entries(folder) == 1, "A file was written into a folder that is not private, or a temporary stayed");
    std::filesystem::remove(path);

    if (administrator) {
      host::secureDirectory(folder, false);
      require(host::trustedPrivateFile(folder), "The test's private folder is not private");
      require(!host::loadHostAwakeFile(path), "A missing file in the private folder was a choice");
      require(saves(path, true) && host::trustedPrivateFile(path) && read(path) == on && entries(folder) == 1, "The choice was not written as one private file with the documented line");
      require(host::loadHostAwakeFile(path) == std::optional(true), "The Host cannot read back what it saved");
      require(saves(path, false) && host::loadHostAwakeFile(path) == std::optional(false) && read(path) == off && entries(folder) == 1, "A new choice did not replace the old one, or a temporary stayed");
      for (const std::string wrong : {std::string(), std::string("{}"), on + "\n", std::string(65, '{')}) {
        require(host::writePrivateFile(path, wrong.data(), DWORD(wrong.size())) && !host::loadHostAwakeFile(path), "Bytes that are not the Host's line were a choice");
      }
      require(saves(path, true) && host::loadHostAwakeFile(path) == std::optional(true), "A good choice did not replace a bad file");
      // A folder in the file's place.
      std::filesystem::remove(path); std::filesystem::create_directory(path);
      require(!host::loadHostAwakeFile(path) && !saves(path, true), "A folder in the file's place was read or replaced");
      // The whole class on the real file, with a request that only counts: the choice outlives the object.
      std::filesystem::remove(path);
      int held = 0;
      const auto access = [&] { return host::HostAwakeAccess{[&](bool want) { held += want ? 1 : -1; return true; }, [&] { return host::loadHostAwakeFile(path); }, [&](bool want) { host::saveHostAwakeFile(path, want); }}; };
      { host::HostAwake first(access()); first.start(); require(!first.active() && held == 0, "A Host without a file kept its machine awake"); require(std::string(first.set(true)).empty() && first.active() && held == 1 && read(path) == on, "The choice was not asked of Windows and saved"); }
      held = 0;
      { host::HostAwake second(access()); second.start(); require(second.active() && held == 1, "A new service start did not take the saved choice"); require(std::string(second.set(false)).empty() && !second.active() && held == 0 && read(path) == off, "Turning it off did not take the request back and save"); }
      held = 0;
      { host::HostAwake third(access()); third.start(); require(!third.active() && held == 0, "A choice turned off came back with the next start"); }
    }
    std::printf("host awake store: %lld checks, %s\n", checks, administrator ? "as an administrator (real private files written and read back)" : "not as an administrator (the private file's own way was not run)");
    result = 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "host awake store test failed after %lld checks: %s\n", checks, error.what());
  }
  std::error_code ignored;
  if (!root.empty()) std::filesystem::remove_all(root, ignored);
  return result;
}
