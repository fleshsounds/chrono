// The editor's state and arithmetic (Chrono 1's src/lib/edit.ts): what the user set, where each
// pixel of the edited photo comes from, the crop frame's moves and "Automático". edit_render.h
// draws it on the graphics card and edit_files.h writes the result. It needs nothing from Windows,
// and tools/edit-check.cpp checks it.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace edit {

constexpr double kPi = 3.14159265358979323846;

// JavaScript's Math.round, which Chrono 1 rounds with: halves go up.
inline double jsRound(double v) { return std::floor(v + 0.5); }

// Luz y color, each from -100 to 100; 0 leaves the photo as it is.
enum Light { Brightness, Contrast, Highlights, Shadows, Temperature, Saturation, kLights };
inline const wchar_t* const kLightNames[kLights] = {L"Brillo",  L"Contraste",   L"Luces",
                                                    L"Sombras", L"Temperatura", L"Saturación"};
using Lights = std::array<double, kLights>;

// The effects as the editor shows them. They combine, and always apply in the renderer's order
// (detail, then color, then the frame's finish), whatever order they were turned on.
enum Effect { Bw, Sepia, Warm, Cool, Sharpen, Soft, Glow, Vignette, Grain, kEffects };
inline const wchar_t* const kEffectNames[kEffects] = {L"Blanco y negro", L"Sepia",      L"Cálido",
                                                      L"Frío",           L"Nitidez",    L"Suave",
                                                      L"Resplandor",     L"Viñeta",     L"Grano"};
constexpr double kEffectStart = 70;  // the intensity an effect is turned on with

enum class Ratio { Free, Original, Square, FourThree, Wide };
constexpr int kRatios = 5;
inline const wchar_t* const kRatioNames[kRatios] = {L"Libre", L"Original", L"1:1", L"4:3", L"16:9"};

// The crop, in fractions of the frame: the photo turned and straightened.
struct Crop {
  double x = 0, y = 0, w = 1, h = 1;
  bool operator==(const Crop&) const = default;
};

struct Edit {
  int turn = 0;           // quarter turns clockwise, 0 to 3
  double straighten = 0;  // degrees clockwise, -45 to 45; the photo grows so no corner is empty
  Crop crop;
  Ratio ratio = Ratio::Free;
  Lights light{};
  std::vector<std::pair<Effect, double>> effects;  // those on, 1 to 100, in the order turned on
  bool operator==(const Edit&) const = default;

  // An effect's intensity, 0 when it is off.
  double effect(Effect e) const {
    for (auto& [key, value] : effects)
      if (key == e) return value;
    return 0;
  }
  void setEffect(Effect e, double value) {
    for (auto& [key, v] : effects)
      if (key == e) {
        v = value;
        return;
      }
    effects.emplace_back(e, value);
  }
  void dropEffect(Effect e) {
    std::erase_if(effects, [e](auto& on) { return on.first == e; });
  }
};

constexpr double kStraightenMax = 45;
constexpr double kCropMin = 0.05;  // of the frame, on a side

// Whether the edit changes the photo at all (the ratio alone does not).
inline bool changed(const Edit& e) {
  if (e.turn % 4 != 0 || e.straighten != 0 || e.crop != Crop{}) return true;
  for (double v : e.light)
    if (v != 0) return true;
  for (auto& on : e.effects)
    if (on.second != 0) return true;
  return false;
}

struct Size {
  double w = 0, h = 0;
};

// The frame's size: the photo's, turned.
inline Size frameSize(double width, double height, int turn) {
  return turn % 2 ? Size{height, width} : Size{width, height};
}

// How much a frame-sized photo grows when straightened so it still covers the whole frame.
inline double straightenScale(double width, double height, double degrees) {
  const double a = std::fabs(degrees) * kPi / 180;
  return std::cos(a) + std::max(width / height, height / width) * std::sin(a);
}

// The edited photo's size in pixels.
inline Size outputSize(const Edit& e, double width, double height) {
  const Size frame = frameSize(width, height, e.turn);
  return {std::max(1.0, jsRound(e.crop.w * frame.w)), std::max(1.0, jsRound(e.crop.h * frame.h))};
}

// A 2D affine map: (x, y) → (a·x + c·y + e, b·x + d·y + f).
struct Affine {
  double a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
  std::pair<double, double> operator()(double x, double y) const { return {a * x + c * y + e, b * x + d * y + f}; }
};
// `first`, then `then`.
inline Affine compose(const Affine& first, const Affine& then) {
  return {then.a * first.a + then.c * first.b,
          then.b * first.a + then.d * first.b,
          then.a * first.c + then.c * first.d,
          then.b * first.c + then.d * first.d,
          then.a * first.e + then.c * first.f + then.e,
          then.b * first.e + then.d * first.f + then.f};
}

// Where each point of the edited photo comes from in the original: from the edited photo's pixels
// (0 to its full width and height) to the original's, as it shows upright.
inline Affine sourceMap(const Edit& edit, double width, double height) {
  const Size frame = frameSize(width, height, edit.turn);
  const double s = straightenScale(frame.w, frame.h, edit.straighten);
  const double a = edit.straighten * kPi / 180;
  const double cos = std::cos(a) / s, sin = std::sin(a) / s;
  // Into the frame, then about its middle: undo the straightening (it turned the photo clockwise
  // by `a` and grew it by `s`).
  Affine map{1, 0, 0, 1, edit.crop.x * frame.w - frame.w / 2, edit.crop.y * frame.h - frame.h / 2};
  map = compose(map, {cos, -sin, sin, cos, frame.w / 2, frame.h / 2});
  // Then undo the quarter turns, from the turned photo to the original.
  const Affine turns[4] = {{1, 0, 0, 1, 0, 0}, {0, -1, 1, 0, 0, height}, {-1, 0, 0, -1, width, height},
                           {0, 1, -1, 0, width, 0}};
  return compose(map, turns[((edit.turn % 4) + 4) % 4]);
}

// Width over height of a ratio for this frame (sideways for a sideways frame), or 0 for Libre.
inline double aspect(Ratio ratio, double frameWidth, double frameHeight) {
  double a = 1, b = 1;
  switch (ratio) {
    case Ratio::Free: return 0;
    case Ratio::Original: return frameWidth / frameHeight;
    case Ratio::Square: break;
    case Ratio::FourThree: a = 4, b = 3; break;
    case Ratio::Wide: a = 16, b = 9; break;
  }
  return frameWidth >= frameHeight ? a / b : b / a;
}

inline Crop clampCrop(const Crop& c) {
  const double w = std::min(1.0, c.w), h = std::min(1.0, c.h);
  return {std::min(std::max(0.0, c.x), 1 - w), std::min(std::max(0.0, c.y), 1 - h), w, h};
}

// The crop with the ratio's shape, as large as fits in the whole frame, around the current crop's
// middle as far as the frame lets it. So picking one ratio after another never shrinks the crop.
// `wanted`: width over height, or 0 for any shape.
inline Crop shapeCropTo(const Crop& crop, double wanted, double frameWidth, double frameHeight) {
  if (!wanted) return crop;
  // In fractions of the frame: width / height = wanted · frameHeight / frameWidth.
  const double r = wanted * frameHeight / frameWidth;
  const double w = std::min(1.0, r), h = w / r;
  const double cx = crop.x + crop.w / 2, cy = crop.y + crop.h / 2;
  return clampCrop({cx - w / 2, cy - h / 2, w, h});
}
inline Crop shapeCrop(const Crop& crop, Ratio ratio, double frameWidth, double frameHeight) {
  return shapeCropTo(crop, aspect(ratio, frameWidth, frameHeight), frameWidth, frameHeight);
}

// Which part of the crop frame is being dragged: the sides it takes along (two for a corner), or
// its inside (0).
enum Handle { Move = 0, North = 1, South = 2, East = 4, West = 8 };

// The crop after dragging a handle by (dx, dy), in fractions of the frame, keeping the ratio's
// shape and staying inside the frame.
// `wanted`: width over height, or 0 for any shape.
inline Crop dragCropTo(const Crop& start, int handle, double dx, double dy, double wanted, double frameWidth,
                       double frameHeight) {
  if (handle == Move) return clampCrop({start.x + dx, start.y + dy, start.w, start.h});
  const bool n = handle & North, s = handle & South, e = handle & East, w_ = handle & West;
  double left = start.x, top = start.y, right = start.x + start.w, bottom = start.y + start.h;
  if (w_) left = std::min(std::max(0.0, left + dx), right - kCropMin);
  if (e) right = std::max(std::min(1.0, right + dx), left + kCropMin);
  if (n) top = std::min(std::max(0.0, top + dy), bottom - kCropMin);
  if (s) bottom = std::max(std::min(1.0, bottom + dy), top + kCropMin);
  if (!wanted) return {left, top, right - left, bottom - top};
  const double r = wanted * frameHeight / frameWidth;
  // The side that was not dragged stays put; a corner follows the larger of its two moves.
  double w = right - left, h = bottom - top;
  if (!e && !w_) w = h * r;
  else if (!n && !s) h = w / r;
  else if (std::fabs(w - start.w) >= std::fabs(h * r - start.w)) h = w / r;
  else w = h * r;
  // Then shrink to what fits from the corner (or side) that stays.
  const double ax = w_ ? start.x + start.w : e ? start.x : start.x + start.w / 2;
  const double ay = n ? start.y + start.h : s ? start.y : start.y + start.h / 2;
  const double roomX = w_ ? ax : e ? 1 - ax : 2 * std::min(ax, 1 - ax);
  const double roomY = n ? ay : s ? 1 - ay : 2 * std::min(ay, 1 - ay);
  const double fit = std::min({1.0, roomX / w, roomY / h});
  w *= fit;
  h *= fit;
  return {w_ ? ax - w : e ? ax : ax - w / 2, n ? ay - h : s ? ay : ay - h / 2, w, h};
}
inline Crop dragCrop(const Crop& start, int handle, double dx, double dy, Ratio ratio, double frameWidth,
                     double frameHeight) {
  return dragCropTo(start, handle, dx, dy, aspect(ratio, frameWidth, frameHeight), frameWidth, frameHeight);
}

// The edit after a quarter turn (1 clockwise, -1 counterclockwise): the crop turns with it.
inline Edit turnEdit(Edit e, int direction) {
  const Crop c = e.crop;
  e.crop = direction == 1 ? Crop{1 - c.y - c.h, c.x, c.h, c.w} : Crop{c.y, 1 - c.x - c.w, c.h, c.w};
  e.turn = (((e.turn + direction) % 4) + 4) % 4;
  return e;
}

inline double toLinear(double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); }

// "Automático", like Picasa's "Voy a tener suerte": the values of Luz y color that bring a photo to
// a middle brightness, a full range of tones and neutral colors. Reads the straight BGRA pixels of a
// small copy of the photo.
inline Lights automatic(const uint8_t* bgra, size_t pixels) {
  double levels[256]{}, r = 0, b = 0, chroma = 0, count = 0;
  for (size_t i = 0; i < pixels; i++) {
    const uint8_t* p = bgra + i * 4;
    if (p[3] < 128) continue;
    levels[int(jsRound(0.2126 * p[2] + 0.7152 * p[1] + 0.0722 * p[0]))]++;
    r += toLinear(p[2] / 255.0);
    b += toLinear(p[0] / 255.0);
    chroma += (std::max({p[0], p[1], p[2]}) - std::min({p[0], p[1], p[2]})) / 255.0;
    count++;
  }
  if (!count) return {};
  auto level = [&](double fraction) {
    double seen = 0;
    for (int v = 0; v < 256; v++) {
      seen += levels[v];
      if (seen >= fraction * count) return v / 255.0;
    }
    return 1.0;
  };
  auto share = [&](double from, double to) {
    double n = 0;
    for (int v = int(jsRound(from * 255)); v <= int(jsRound(to * 255)); v++) n += levels[v];
    return n / count;
  };
  auto clamp = [](double v, double limit) { return jsRound(std::max(-limit, std::min(limit, v)) * 100); };
  const double low = level(0.01), high = level(0.99), middle = std::max(level(0.5), 0.02);
  // Brightness is exposure, 1.2 stops at 100 (edit.hlsl); a middle tone already between 0.35 and
  // 0.66 is left alone (a snowy or a night photo is bright or dark on purpose).
  const double target = std::min(std::max(middle, 0.35), 0.66);
  const double brightness = std::log2(toLinear(target) / toLinear(middle)) / 1.2;
  const double contrast = (0.85 - (high - low)) * 1.4;
  const double shadows = share(0, 0.1) > 0.2 ? 0.3 : low > 0.08 ? -0.25 : 0;
  const double highlights = share(0.92, 1) > 0.1 ? -0.3 : 0;
  // Gray world: a photo that leans blue is warmed up, one that leans orange cooled down.
  const double temperature = (b - r) / std::max(r + b, 1e-6) * 2.5;
  const double saturation = chroma / count < 0.12 ? 0.15 : 0.05;
  Lights out{};
  out[Brightness] = clamp(brightness, 0.45);
  out[Contrast] = clamp(std::max(0.0, contrast), 0.5);
  out[Highlights] = clamp(highlights, 0.5);
  out[Shadows] = clamp(shadows, 0.5);
  out[Temperature] = clamp(temperature, 0.5);
  out[Saturation] = clamp(saturation, 0.3);
  return out;
}

// Deshacer and Rehacer: each change the user made, up to a hundred back.
class History {
 public:
  explicit History(Edit start = {}) : now_(std::move(start)) {}
  const Edit& now() const { return now_; }
  // A new state; what was undone can no longer be redone.
  void push(const Edit& next) {
    if (next == now_) return;
    back_.push_back(std::move(now_));
    if (back_.size() > 100) back_.erase(back_.begin());
    ahead_.clear();
    now_ = next;
  }
  const Edit& undo() { return step(back_, ahead_); }
  const Edit& redo() { return step(ahead_, back_); }
  bool canUndo() const { return !back_.empty(); }
  bool canRedo() const { return !ahead_.empty(); }

 private:
  const Edit& step(std::vector<Edit>& from, std::vector<Edit>& to) {
    if (!from.empty()) {
      to.push_back(std::move(now_));
      now_ = std::move(from.back());
      from.pop_back();
    }
    return now_;
  }
  Edit now_;
  std::vector<Edit> back_, ahead_;
};

}  // namespace edit
