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
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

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

// Spanish (Argentina) numbers, as Chrono 1 formats them with es-AR: 12.345.
inline std::wstring thousands(uint64_t n) {
  std::wstring s = std::to_wstring(n);
  for (int i = int(s.size()) - 3; i > 0; i -= 3) s.insert(size_t(i), L".");
  return s;
}

inline std::wstring lower(std::wstring s) {
  for (auto& c : s) c = (wchar_t)towlower(c);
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

// UTF-8 <-> UTF-16.
std::wstring widen(const std::string& s);
std::string narrow(const std::wstring& s);
