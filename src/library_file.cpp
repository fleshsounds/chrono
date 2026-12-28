#include "library_file.h"

namespace library_file {
namespace {

constexpr DWORD kReadAtOnce = 1 << 20;
constexpr int kMostBackups = 1000;

bool saysMissing(DWORD error) { return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND; }

DWORD writeWhole(const std::wstring& path, const std::string& text) {
  HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return GetLastError();
  DWORD written = 0, error = ERROR_SUCCESS;
  if (!WriteFile(h, text.data(), DWORD(text.size()), &written, nullptr) || !FlushFileBuffers(h)) error = GetLastError();
  else if (written != text.size()) error = ERROR_DISK_FULL;
  CloseHandle(h);
  return error;
}

}  // namespace

Found read(const std::wstring& path, std::string& text) {
  text.clear();
  HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return saysMissing(GetLastError()) ? Found::Missing : Found::Held;
  std::string piece(kReadAtOnce, '\0');
  DWORD got = 0;
  bool ok;
  while ((ok = ReadFile(h, piece.data(), kReadAtOnce, &got, nullptr) != FALSE) && got) text.append(piece, 0, got);
  CloseHandle(h);
  return ok ? Found::Whole : Found::Held;
}

DWORD write(const std::wstring& path, const std::string& text) {
  const std::wstring temp = path + L".tmp";
  DWORD error = writeWhole(temp, text);
  if (!error && !MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    error = GetLastError();
  if (error) DeleteFileW(temp.c_str());
  return error;
}

std::wstring setAside(const std::wstring& path) {
  for (int n = 1; n <= kMostBackups; n++) {
    const std::wstring kept = path + (n == 1 ? L"" : L"." + std::to_wstring(n)) + L".backup";
    if (GetFileAttributesW(kept.c_str()) != INVALID_FILE_ATTRIBUTES) continue;
    // (One that another program keeps from being moved is copied, and written over later.)
    if (MoveFileExW(path.c_str(), kept.c_str(), 0) || CopyFileW(path.c_str(), kept.c_str(), TRUE)) return kept;
    if (GetLastError() != ERROR_FILE_EXISTS && GetLastError() != ERROR_ALREADY_EXISTS) break;
  }
  return L"";
}

}  // namespace library_file
