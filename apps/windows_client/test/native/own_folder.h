#pragma once
// The preview writer takes a folder only when it belongs to the signed-in user.
// A folder that an administrator's full token makes can belong to the group of
// administrators instead (the machines of GitHub), so a test says whose its is.
#include <windows.h>
#include <aclapi.h>
#include <filesystem>
#include <vector>
#pragma comment(lib, "advapi32.lib")

inline bool OwnFolder(const std::filesystem::path& folder) {
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
  DWORD size = 0;
  GetTokenInformation(token, TokenUser, nullptr, 0, &size);
  std::vector<BYTE> user(size);
  const bool read = size && GetTokenInformation(token, TokenUser, user.data(), size, &size);
  CloseHandle(token);
  std::wstring name = folder.wstring();
  return read && SetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION,
                                       reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
}
