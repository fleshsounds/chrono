// Time, CSS-like easing curves and tweens. Every motion in Chrono 2 is a tween on one of these
// curves, so the timings read like the v1 stylesheet (`--spring`, `--ease`).
#pragma once

#include <windows.h>
#include <cmath>

// Seconds since an arbitrary start, from the high-resolution counter.
inline double now() {
  static LARGE_INTEGER freq = [] {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return f;
  }();
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return double(t.QuadPart) / double(freq.QuadPart);
}

// A CSS cubic-bezier(x1, y1, x2, y2).
struct Bezier {
  double x1, y1, x2, y2;
  static double at(double a, double b, double t) {
    // Cubic with P0 = 0, P3 = 1.
    const double u = 1 - t;
    return 3 * u * u * t * a + 3 * u * t * t * b + t * t * t;
  }
  double operator()(double x) const {
    if (x <= 0) return 0;
    if (x >= 1) return 1;
    double t = x;
    for (int i = 0; i < 8; i++) {  // Newton on x(t) = x
      const double u = 1 - t;
      const double dx = 3 * u * u * x1 + 6 * u * t * (x2 - x1) + 3 * t * t * (1 - x2);
      const double err = at(x1, x2, t) - x;
      if (std::fabs(err) < 1e-6) break;
      if (std::fabs(dx) < 1e-6) break;
      t -= err / dx;
    }
    if (t < 0 || t > 1 || std::fabs(at(x1, x2, t) - x) > 1e-4) {  // bisection fallback
      double lo = 0, hi = 1;
      t = x;
      for (int i = 0; i < 40; i++) {
        const double v = at(x1, x2, t);
        if (std::fabs(v - x) < 1e-7) break;
        (v < x ? lo : hi) = t;
        t = (lo + hi) / 2;
      }
    }
    return at(y1, y2, t);
  }
};

inline const Bezier kSpring{0.34, 1.56, 0.64, 1};  // --spring: overshoots and settles
inline const Bezier kEase{0.2, 0.7, 0.2, 1};       // --ease
inline const Bezier kCssEase{0.25, 0.1, 0.25, 1};  // CSS's own `ease`
inline const Bezier kEaseOut{0, 0, 0.58, 1};       // CSS's `ease-out`
inline const Bezier kEaseInOut{0.42, 0, 0.58, 1};  // CSS's `ease-in-out`
inline const Bezier kLinear{0, 0, 1, 1};

// Reduced motion (Ajustes › Animaciones off, or Windows' own setting): tweens jump to their end.
inline bool gCalm = false;

// A value moving from `from` to `to` over `dur` seconds after `start`, like a CSS transition (it
// starts from wherever it is) or, with a delay and a fixed `from`, a CSS animation with `backwards`.
struct Tween {
  double from = 0, to = 0, start = 0, dur = 0;
  const Bezier* ease = &kLinear;

  Tween() = default;
  explicit Tween(double v) : from(v), to(v) {}

  double progress(double t = now()) const {
    if (dur <= 0) return 1;
    return std::fmin(1.0, std::fmax(0.0, (t - start) / dur));
  }
  double value(double t = now()) const {
    if (dur <= 0 || t >= start + dur) return to;
    if (t <= start) return from;
    return from + (to - from) * (*ease)(progress(t));
  }
  bool active(double t = now()) const { return dur > 0 && t < start + dur; }
  void set(double v) {
    from = to = v;
    dur = 0;
  }
  // A transition to `target` (no-op when already heading there).
  void go(double target, double duration, const Bezier& curve, double delay = 0) {
    if (target == to && (active() || value() == target)) return;
    const double t = now();
    if (gCalm || duration <= 0) {
      set(target);
      return;
    }
    from = value(t);
    to = target;
    start = t + delay;
    dur = duration;
    ease = &curve;
  }
  // An animation from a fixed start value (CSS keyframes `from { ... }`), always replayed.
  void play(double start_value, double target, double duration, const Bezier& curve, double delay = 0) {
    if (gCalm || duration <= 0) {
      set(target);
      return;
    }
    from = start_value;
    to = target;
    start = now() + delay;
    dur = duration;
    ease = &curve;
  }
  operator double() const { return value(); }
};
