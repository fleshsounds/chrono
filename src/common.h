// Shared includes and small helpers for Chrono 2.
#pragma once

#include <windows.h>
#include <windowsx.h>
#include <d2d1_3.h>
#include <d2d1_3helper.h>
#include <d2d1effects_2.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dwrite_3.h>
#include <dxgi1_3.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "words.h"

using Microsoft::WRL::ComPtr;

// Messages the viewer posts to itself.
constexpr UINT WM_APP_DECODED = WM_APP + 1;  // lParam: Decoded* (the viewer takes ownership)
constexpr UINT WM_APP_SCANNED = WM_APP + 2;  // lParam: Scan* (the viewer takes ownership)

// A color from CSS-like values: rgb 0–255, alpha 0–1.
inline D2D1_COLOR_F rgba(int r, int g, int b, float a = 1.f) {
  return D2D1::ColorF(r / 255.f, g / 255.f, b / 255.f, a);
}
inline const D2D1_COLOR_F kClear{0, 0, 0, 0};
inline D2D1_COLOR_F withAlpha(D2D1_COLOR_F c, float a) {
  c.a *= a;
  return c;
}
inline D2D1_COLOR_F mix(D2D1_COLOR_F a, D2D1_COLOR_F b, float t) {
  return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
}

struct RectF {
  float x = 0, y = 0, w = 0, h = 0;
  float right() const { return x + w; }
  float bottom() const { return y + h; }
  float cx() const { return x + w / 2; }
  float cy() const { return y + h / 2; }
  bool contains(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
  D2D1_RECT_F d2d() const { return D2D1::RectF(x, y, x + w, y + h); }
};

// A photo's card in the library, where the photo flies from and back to (Chrono 1's
// "Desde la tarjeta"): its box in physical screen pixels and its corners' radius. Empty when the
// card is not on screen.
struct ScreenCard {
  RectF box;
  float radius = 0;
  bool valid() const { return box.w >= 8 && box.h >= 8; }
};

// A number with its thousands apart: 12,345 (12.345 in Spanish, as in Chrono 1).
inline std::wstring thousands(uint64_t n) {
  std::wstring s = std::to_wstring(n);
  for (int i = int(s.size()) - 3; i > 0; i -= 3) s.insert(size_t(i), say::thousandsMark());
  return s;
}

// A file's size: KB, or MB and GB with one decimal.
inline std::wstring formatSize(uint64_t bytes) {
  constexpr double kKB = 1024, kMB = 1024 * kKB, kGB = 1024 * kMB;
  if (bytes < kMB) return std::to_wstring(std::llround(bytes / kKB)) + L" KB";
  wchar_t buf[32];
  if (bytes < kGB) swprintf_s(buf, L"%.1f MB", bytes / kMB);
  else swprintf_s(buf, L"%.1f GB", bytes / kGB);
  std::wstring s = buf;
  s.replace(s.find(L'.'), 1, say::decimalMark());
  return s;
}

// (With Windows' own table: the C library's only knows A to Z, not Ñ or Á.)
inline std::wstring lower(std::wstring s) {
  const int n = int(s.size());
  if (n) LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, s.data(), n, s.data(), n, nullptr, nullptr, 0);
  return s;
}

// A line in %TEMP%\chrono2.log when CHRONO_LOG is set (for finding problems).
void logLine(const char* fmt, ...);

// What Windows says of an error, without its period.
std::wstring winError(DWORD code);

// What a second Chrono hands over with WM_COPYDATA: a photo to open (kOpenPhoto, with its
// path) or the library to bring up (kShowLibrary).
constexpr ULONG_PTR kOpenPhoto = 1, kShowLibrary = 2;
inline std::wstring copiedPath(LPARAM lp, ULONG_PTR& kind) {
  auto* cd = reinterpret_cast<COPYDATASTRUCT*>(lp);
  kind = cd->dwData;
  if (cd->cbData < sizeof(wchar_t)) return L"";
  std::wstring path(static_cast<const wchar_t*>(cd->lpData), cd->cbData / sizeof(wchar_t));
  while (!path.empty() && path.back() == L'\0') path.pop_back();
  return path;
}
// Where those requests go (set by the app; the test mode leaves it empty).
inline std::function<void(ULONG_PTR kind, const std::wstring& path)> gRequest;

// Ctrl by itself: AltGr, which writes letters of its own on many keyboards, comes as Ctrl and Alt together.
inline bool ctrlDown() { return GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) >= 0; }

// The messages of a kind left for a window that goes, with what each carries.
template <class T>
void dropPosted(HWND hwnd, UINT kind) {
  MSG msg;
  while (PeekMessageW(&msg, hwnd, kind, kind, PM_REMOVE)) {
    if (msg.message == WM_QUIT) {  // (it comes whatever is asked for)
      PostQuitMessage(int(msg.wParam));
      return;
    }
    delete reinterpret_cast<T*>(msg.lParam);
  }
}

// FNV-1a of a text: the names of the cache's files, and the shapes' keys.
inline uint64_t fnv1a(const std::wstring& s) {
  uint64_t h = 1469598103934665603ull;
  for (wchar_t c : s) {
    h ^= uint16_t(c);
    h *= 1099511628211ull;
  }
  return h;
}

// How many processors Chrono may use: the PC's, or those it was given (a test's weak PC).
inline unsigned processorCount() {
  DWORD_PTR own = 0, all = 0;
  return GetProcessAffinityMask(GetCurrentProcess(), &own, &all) && own ? unsigned(std::popcount(own))
                                                                        : std::thread::hardware_concurrency();
}

// The CRC-32 a PNG's chunks end with.
inline uint32_t crc32(const uint8_t* data, size_t size) {
  uint32_t crc = ~0u;
  for (size_t i = 0; i < size; i++) {
    crc ^= data[i];
    for (int k = 0; k < 8; k++) crc = crc >> 1 ^ (crc & 1 ? 0xedb88320u : 0);
  }
  return ~crc;
}

// UTF-8 <-> UTF-16.
std::wstring widen(const std::string& s);
std::string narrow(const std::wstring& s);
