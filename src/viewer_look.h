// The viewer's colors (Chrono 1's viewer.css), shared by the files that draw it.
#pragma once

#include "gfx.h"

struct Palette {
  D2D1_COLOR_F border, ink, selA, selB, orbA, orbB, orbInk, orbRing, glow, base, muted, hover,
      line, link, accent, well, danger;
  float hiA, hiB, shine;
  std::vector<BoxShadow> outer, inset;
};

inline const Palette& palette(bool dark) {
  static const Palette light = [] {
    Palette p;
    p.border = rgba(255, 255, 255, 0.6f);
    p.ink = rgba(255, 255, 255);
    p.selA = rgba(92, 200, 255, 0.45f);
    p.selB = rgba(15, 127, 207, 0.2f);
    p.orbA = rgba(120, 220, 255, 0.8f);
    p.orbB = rgba(17, 115, 196, 0.72f);
    p.orbInk = rgba(255, 255, 255);
    p.orbRing = rgba(92, 200, 255, 0.18f);
    p.glow = rgba(120, 210, 255, 0.5f);
    p.base = rgba(6, 22, 38, 0.58f);
    p.hiA = 0.18f;
    p.hiB = 0.04f;
    p.muted = rgba(255, 255, 255, 0.76f);
    p.hover = rgba(255, 255, 255, 0.2f);
    p.line = rgba(255, 255, 255, 0.3f);
    p.link = rgba(0xc4, 0xea, 0xff);
    p.accent = rgba(0x5c, 0xc8, 0xff);
    p.well = rgba(0, 20, 40, 0.22f);
    p.danger = rgba(0xff, 0xb4, 0xa4);
    p.shine = 0.42f;
    p.inset = {{0, 1, 1, 0, rgba(255, 255, 255, 0.75f), true}, {0, -6, 10, -8, rgba(160, 220, 255, 0.45f), true}};
    p.outer = {{0, 0, 0, 1, rgba(0, 0, 0, 0.16f)}, {0, 2, 5, 0, rgba(0, 0, 0, 0.22f)}, {0, 6, 18, 0, rgba(0, 0, 0, 0.28f)}};
    return p;
  }();
  static const Palette night = [] {
    Palette p = light;
    p.border = rgba(255, 255, 255, 0.26f);
    p.ink = rgba(0xec, 0xec, 0xf1);
    p.selA = rgba(251, 220, 126, 0.55f);
    p.selB = rgba(201, 149, 38, 0.25f);
    p.orbA = rgba(255, 226, 140, 0.9f);
    p.orbB = rgba(190, 135, 25, 0.8f);
    p.orbInk = rgba(0x2a, 0x20, 0x06);
    p.orbRing = rgba(251, 220, 126, 0.2f);
    p.glow = rgba(251, 220, 126, 0.5f);
    p.base = rgba(12, 12, 16, 0.66f);
    p.hiA = 0.10f;
    p.hiB = 0.02f;
    p.muted = rgba(236, 236, 241, 0.7f);
    p.line = rgba(255, 255, 255, 0.18f);
    p.link = rgba(0xf7, 0xdc, 0x8a);
    p.accent = rgba(0xf2, 0xc9, 0x4c);
    p.well = rgba(0, 0, 0, 0.30f);
    p.shine = 0.22f;
    p.inset = {{0, 1, 1, 0, rgba(255, 255, 255, 0.3f), true}, {0, -6, 10, -8, rgba(251, 220, 126, 0.45f), true}};
    p.outer = {{0, 0, 0, 1, rgba(0, 0, 0, 0.22f)}, {0, 2, 5, 0, rgba(0, 0, 0, 0.28f)}, {0, 6, 18, 0, rgba(0, 0, 0, 0.4f)}};
    return p;
  }();
  return dark ? night : light;
}

// --seek, from left to right: what a video has played, on the bar and the volume, and the editor's sliders.
inline D2D1_COLOR_F seekA(bool dark) { return dark ? rgba(255, 230, 150) : rgba(120, 220, 255); }
inline D2D1_COLOR_F seekB(bool dark) { return dark ? rgba(201, 149, 38) : rgba(17, 127, 207); }

inline const D2D1_COLOR_F kWhite = rgba(255, 255, 255);

inline float clamp01(double v) { return float(std::min(1.0, std::max(0.0, v))); }

// EXIF orientation as a turn after an optional mirror.
struct Orient {
  int degrees;
  bool mirror;
};
inline Orient orientOf(int o) {
  static const Orient table[9] = {{0, false},  {0, false},   {0, true},  {180, false}, {180, true},
                                  {270, true}, {90, false},  {90, true}, {270, false}};
  return o >= 1 && o <= 8 ? table[o] : table[1];
}
