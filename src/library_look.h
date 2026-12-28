// The library's colors, light and dark (Chrono 1's src/style.css), and what its drawing shares.
#pragma once

#include "anim.h"
#include "gfx.h"

struct Pal {
  D2D1_COLOR_F text, muted, glass, glassStrong, glassLight, glassBorder, highlight, edge, hover;
  D2D1_COLOR_F accent, accentSoft, accentTop, accentBottom, accentEdge, onAccent, onAccentShadow;
  D2D1_COLOR_F wave, deep, frameShadow, shadow1, shadow2;
  float glossTop, glossMid, sheen;
  D2D1_COLOR_F bubbleA, bubbleB, bubbleBorder, bubbleShine, bubbleInset1, bubbleInset2, bubbleDrop;
  D2D1_COLOR_F debossFill, debossShade, debossLight;
  D2D1_COLOR_F sky0, sky1, sky2, glowA, glowB;
};

inline const Pal kLight{
    rgba(0x12, 0x30, 0x4a), rgba(0x58, 0x72, 0x86), rgba(255, 255, 255, .5f), rgba(244, 250, 254, .86f),
    rgba(244, 250, 254, .62f), rgba(255, 255, 255, .9f), rgba(255, 255, 255, .85f), rgba(30, 90, 140, .18f),
    rgba(255, 255, 255, .65f),
    rgba(0x0f, 0x7f, 0xcf), rgba(15, 127, 207, .14f), rgba(0x5a, 0xc6, 0xff), rgba(0x11, 0x73, 0xc4),
    rgba(5, 75, 135, .55f), rgba(255, 255, 255), rgba(0, 50, 100, .45f),
    rgba(90, 190, 255, .10f), rgba(40, 150, 240, .30f), rgba(0, 60, 120, .16f), rgba(20, 70, 110, .12f),
    rgba(20, 70, 110, .12f),
    .75f, .25f, .6f,
    rgba(255, 255, 255, .88f), rgba(235, 246, 255, .62f), rgba(255, 255, 255, .9f), rgba(255, 255, 255, .42f),
    rgba(255, 255, 255, .75f), rgba(160, 220, 255, .45f), rgba(0, 0, 0, .22f),
    rgba(30, 90, 140, .16f), rgba(15, 55, 95, .55f), rgba(255, 255, 255, .95f),
    rgba(245, 251, 255), rgba(226, 241, 251), rgba(207, 231, 246), rgba(120, 205, 255, .45f),
    rgba(150, 225, 170, .35f),
};

inline const Pal kDark{
    rgba(0xec, 0xec, 0xf1), rgba(0xa8, 0xa9, 0xb2), rgba(200, 200, 208, .07f), rgba(42, 43, 48, .86f),
    rgba(42, 43, 48, .62f), rgba(255, 236, 190, .18f), rgba(255, 255, 255, .10f), rgba(0, 0, 0, .45f),
    rgba(255, 240, 210, .11f),
    rgba(0xf2, 0xc9, 0x4c), rgba(242, 201, 76, .16f), rgba(0xfb, 0xdc, 0x7e), rgba(0xc9, 0x95, 0x26),
    rgba(90, 60, 0, .7f), rgba(0x2a, 0x20, 0x06), rgba(255, 240, 190, .55f),
    rgba(255, 220, 150, .05f), rgba(245, 150, 45, .22f), rgba(0, 0, 0, .45f), rgba(0, 0, 0, .35f),
    rgba(0, 0, 0, .30f),
    .20f, .06f, .12f,
    rgba(70, 70, 78, .85f), rgba(40, 40, 46, .70f), rgba(255, 236, 190, .26f), rgba(255, 255, 255, .22f),
    rgba(255, 255, 255, .30f), rgba(251, 220, 126, .45f), rgba(0, 0, 0, .35f),
    rgba(0, 0, 0, .42f), rgba(0, 0, 0, .70f), rgba(255, 255, 255, .13f),
    rgba(46, 46, 52), rgba(32, 32, 37), rgba(22, 22, 26), rgba(242, 190, 70, .30f), rgba(200, 200, 216, .16f),
};

inline const D2D1_COLOR_F kHeart = rgba(0xe2, 0x36, 0x6b);

// The window's strips from the top: the title bar's, then the header (11 + the logo's 38 + 11), under
// which the side bar and the photos start.
constexpr float kTitleBar = 34;
constexpr float kBodyTop = kTitleBar + 60;

constexpr float kCaptionButton = 46;  // Minimizar, Maximizar and Cerrar, each this wide, at the title bar's right
constexpr float kWaveReach = 120;     // the folding wave starts above the bar and ends below it

// A narrow window's cards are this much lower (in the mosaic, their rows).
constexpr float kSlimCards = 0.825f;
constexpr float kScrollLane = 14;  // a scroll bar's lane, at the right of the photos or of the side bar

// The dark tint over the library behind a dialog, Ajustes and "Acerca de Chrono".
inline const D2D1_COLOR_F kDialogTint = rgba(5, 20, 35, .35f);
// The danger's ink: an error's text, a refused name's field.
inline D2D1_COLOR_F dangerInk(bool dark) { return dark ? rgba(0xff, 0xb5, 0x9c) : rgba(0xa3, 0x36, 0x1c); }

// The rounded box a 1 px border is stroked along: half a pixel inside `r`, so it lies on whole pixels.
inline D2D1_ROUNDED_RECT hairline(const RectF& r, float radius) {
  return D2D1::RoundedRect(D2D1::RectF(r.x + .5f, r.y + .5f, r.right() - .5f, r.bottom() - .5f), radius - .5f, radius - .5f);
}

// What is drawn until the matching PopLayer shows at `opacity`, within `clip` when there is one.
inline void pushOpacity(ID2D1DeviceContext5* dc, float opacity, ID2D1Geometry* clip = nullptr) {
  dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), clip, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                       D2D1::IdentityMatrix(), opacity),
                nullptr);
}

inline float clamp01(float v) { return std::min(1.f, std::max(0.f, v)); }

// A card's buttons, one under another at its top right corner: the heart, Mostrar en la carpeta and
// Quitar (`at` 0, 1 and 2).
inline RectF cardButton(const RectF& card, int at) { return {card.right() - 10 - 34, card.y + 10 + at * 41.f, 34, 34}; }

// The thumbnails' size picked in the library ("small", "medium" or "large"), as one of three values.
template <class T>
T bySize(const std::wstring& size, T little, T medium, T big) {
  return size == L"small" ? little : size == L"large" ? big : medium;
}

// CSS keyframes with one easing for the whole run.
inline float keyframes(float p, std::initializer_list<std::pair<float, float>> frames) {
  auto prev = *frames.begin();
  for (auto& f : frames) {
    if (p <= f.first) {
      if (f.first <= prev.first) return f.second;
      return prev.second + (f.second - prev.second) * (p - prev.first) / (f.first - prev.first);
    }
    prev = f;
  }
  return prev.second;
}

// A CSS `cubic-bezier`'s value at progress `p`.
inline float ease(const Bezier& b, double p) { return float(b(std::fmin(1, std::fmax(0, p)))); }

inline D2D1::Matrix3x2F around(float cx, float cy, float scale, float dx = 0, float dy = 0) {
  return D2D1::Matrix3x2F::Scale(scale, scale, {cx, cy}) * D2D1::Matrix3x2F::Translation(dx, dy);
}

inline const Pal& pal(bool dark) { return dark ? kDark : kLight; }
