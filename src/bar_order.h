// Reordering the library's side bar by dragging («gelatina»): Chrono 1's src/lib/barOrder.ts, the
// arithmetic apart from the window (library_bar.cpp moves it, library_draw.cpp draws it).
#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

namespace bar_order {

// The list with the item at `from` moved to `to`.
template <class T>
std::vector<T> moved(std::vector<T> list, int from, int to) {
  T item = list[from];
  list.erase(list.begin() + from);
  list.insert(list.begin() + to, std::move(item));
  return list;
}

struct Slot {
  float top = 0, height = 0;
};

// Where what was dragged from `start` lands with its middle at `middle`: past the middle of each
// other slot it goes after it.
inline int landing(const std::vector<Slot>& slots, int start, float middle) {
  int at = 0;
  for (int i = 0; i < int(slots.size()); i++)
    if (i != start && slots[i].top + slots[i].height / 2 < middle) at++;
  return at;
}

// How far item `i` moves aside (down positive) while the one from `start` hovers at `at`: by the
// dragged one's height plus the gap (`step`).
inline float makeWay(int i, int start, int at, float step) {
  if (i == start) return 0;
  if (start < at && i > start && i <= at) return -step;
  if (at < start && i >= at && i < start) return step;
  return 0;
}

// The jelly: how far it is stretched on each axis, how fast that changes, and its size (it grows
// a little as it is lifted).
struct Jelly {
  double sx = 0, sy = 0, vx = 0, vy = 0, base = 1;
};

// The jelly's spring: how hard it pulls toward its stretch and how much that is damped (less on the
// way home, where it wobbles more).
constexpr double kJellyPull = 320, kJellyDamping = 13, kHomeJellyDamping = 10;
// The speeds (px per ms) at which it is stretched all it can be, across and along.
constexpr double kFullStretchX = 1.4, kFullStretchY = 1.1;
constexpr double kLifted = 1.03;      // its size while dragged
constexpr double kLongestStepMs = 32;  // a late frame moves it no further than this

struct Reach {
  double x, y;
};
// A block is heavier: it stretches less.
inline Reach reach(bool block) { return block ? Reach{0.07, 0.1} : Reach{0.12, 0.3}; }
inline double within(double v, double m) { return std::max(-m, std::min(m, v)); }

// One frame of the jelly while dragged at `speedX`, `speedY` (px per ms): it stretches along the
// move, its tail lagging, and wobbles when it stops. `dt` in ms.
inline void stretch(Jelly& j, double speedX, double speedY, double dt, bool block) {
  const double k = std::min(dt, kLongestStepMs) / 1000;
  const Reach m = reach(block);
  const double tx = within(speedX * m.x / kFullStretchX, m.x), ty = within(speedY * m.y / kFullStretchY, m.y);
  j.vy += (kJellyPull * (ty - j.sy) - kJellyDamping * j.vy) * k;
  j.sy += j.vy * k;
  j.vx += (kJellyPull * (tx - j.sx) - kJellyDamping * j.vx) * k;
  j.sx += j.vx * k;
  j.base += (kLifted - j.base) * 0.25;
}

// Its scale on each axis: longer where it stretches, thinner across.
inline void jellyScale(const Jelly& j, float& x, float& y) {
  const double ax = std::fabs(j.sx), ay = std::fabs(j.sy);
  x = float(j.base * (1 + ax - ay * 0.4));
  y = float(j.base * (1 + ay - ax * 0.4));
}

// Let go away from the bar (or Escape), it flies home on a spring, starting with the speed it was
// let go with and stretching along its flight. At most kHome seconds, then it is home.
constexpr double kHome = 0.6;
constexpr double kHomePull = 200, kHomeDamping = 20;  // the way home's spring
struct Home {
  double x = 0, y = 0, vx = 0, vy = 0;  // where it is, from home (px), and how fast it goes (px/s)
  Jelly jelly;
};
// One frame of the way home (`dt` in ms); true once it is still at home.
inline bool homeward(Home& h, double dt, bool block) {
  const double k = std::min(kLongestStepMs, dt) / 1000;
  h.vx += (-kHomePull * h.x - kHomeDamping * h.vx) * k;
  h.vy += (-kHomePull * h.y - kHomeDamping * h.vy) * k;
  h.x += h.vx * k;
  h.y += h.vy * k;
  const Reach m = reach(block);
  const double tx = within(h.vx / 1000 * m.x / kFullStretchX, m.x), ty = within(h.vy / 1000 * m.y / kFullStretchY, m.y);
  Jelly& j = h.jelly;
  j.vx += (kJellyPull * (tx - j.sx) - kHomeJellyDamping * j.vx) * k;
  j.sx += j.vx * k;
  j.vy += (kJellyPull * (ty - j.sy) - kHomeJellyDamping * j.vy) * k;
  j.sy += j.vy * k;
  j.base += (1 - j.base) * 0.1;
  return std::hypot(h.x, h.y) < 0.5 && std::hypot(h.vx, h.vy) < 15 && std::fabs(j.sx) + std::fabs(j.sy) < 0.003 &&
         std::fabs(j.vx) + std::fabs(j.vy) < 0.05;
}

}  // namespace bar_order
