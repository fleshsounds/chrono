// Comparing two photos in the viewer (viewer.h, Versus): «Cortina», a curtain rather than side by
// side or a grid. The other photo lies over the one on show, fitted to its box; a line across the
// stage, dragged, uncovers one or the other. Zoom, pan and the turns move both, since the other is
// laid out from the first one's box.
#include "viewer.h"

#include <algorithm>
#include <cmath>

#include "actions.h"
#include "cursors.h"
#include "viewer_look.h"

namespace {
constexpr float kGrip = 7;    // either side of the line, it takes the mouse
constexpr float kKnob = 38;   // a bubble like the toolbar's
constexpr float kNudge = 0.02f;  // what Mayús and an arrow move the line, of the stage's width
}  // namespace

bool Viewer::canCompare() const {
  return !video_ && !closing_ && loaded_ && photo_ && !editor_ && files_.size() >= 2;
}

void Viewer::toggleCompare() {
  if (versus_.on) {
    leaveCompare();
    return;
  }
  if (editor_ && !closing_) {
    leaveEditing([this] { toggleCompare(); });
    return;
  }
  if (!canCompare()) return;
  compareWith(files_[(index_ + 1) % files_.size()].path);
}

void Viewer::compareWith(const std::wstring& path) {
  if (video_ || closing_ || editor_ || samePath(path, current_.path) || isVideo(extensionOf(path))) return;
  if (playing_) toggleSlideshow();
  const float split = versus_.on ? versus_.split : 0.5f;
  versus_ = Versus{};
  versus_.on = true;
  versus_.path = path;
  versus_.split = split;
  versus_.since = now();
  versus_.knob.icon = "chevrons_left_right";
  versus_.knob.iconSize = 18;
  versus_.knob.w = versus_.knob.h = kKnob;
  showOrder_ = false;
  if (loaded_) prefetch();
  updateControls();
  wake();
}

void Viewer::leaveCompare() {
  if (!versus_.on) return;
  if (versus_.dragging) actions::freeMouse(hwnd_);
  versus_ = Versus{};
  sharpB_.clear();
  if (loaded_) prefetch();
  updateControls();
  dirty_ = true;
}

// The arrows go through the folder on the other side, past the photo on show.
void Viewer::stepCompare(int delta) {
  const int count = int(files_.size());
  if (count < 2) return;
  int at = index_;
  for (int i = 0; i < count; i++)
    if (samePath(files_[i].path, versus_.path)) at = i;
  for (int n = 0; n < count; n++) {
    at = ((at + delta) % count + count) % count;
    if (at != index_) break;
  }
  if (at == index_ || samePath(files_[at].path, versus_.path)) return;
  compareWith(files_[at].path);
}

void Viewer::nudgeCompare(int way) {
  versus_.split = std::clamp(versus_.split + way * kNudge, 0.f, 1.f);
  // (kept where the line can be, so the next press moves it at once)
  const RectF st = stage();
  if (st.w > 0) versus_.split = std::clamp((compareLine() - st.x) / st.w, 0.f, 1.f);
  dirty_ = true;
}

// The other photo comes like any read ahead of time: its light copy first, then the whole of it,
// which takes the light copy's place as it is on screen.
void Viewer::syncCompare() {
  if (versus_.on && (!versus_.photo || versus_.photo->preview)) {
    auto has = [&](auto& c) { return samePath(c->path, versus_.path); };
    auto whole = std::find_if(cache_.begin(), cache_.end(), has);
    if (whole != cache_.end()) {
      versus_.photo = *whole;
      versus_.start = now();
    } else if (!versus_.photo) {
      auto light = std::find_if(previews_.begin(), previews_.end(), has);
      if (light != previews_.end()) {
        versus_.photo = *light;
        versus_.start = now();
      }
    }
  }
  const Photo* other = versus_.on ? versus_.photo.get() : nullptr;
  syncGiant(sharpB_, other);
}

bool Viewer::comparing() const {
  return versus_.on && versus_.photo && loaded_ && photo_ && !video_ && !held_ && !flight_.active &&
         !(closing_ && leave_ == Leave::LetGo);
}

// The line stays where it was put across the stage, but never leaves the photo.
float Viewer::compareLine() const {
  const RectF box = photoBox(), st = stage();
  const float lo = std::max(st.x, box.x), hi = std::min(st.right(), box.right());
  float x = st.x + st.w * versus_.split;
  if (lo < hi) x = std::clamp(x, lo, hi);
  const float s = gfx_.scale();
  return std::round(x * s) / s;
}

bool Viewer::compareSpan(float& top, float& bottom) const {
  const RectF box = photoBox();
  top = std::max(0.f, box.y);
  bottom = std::min(gfx_.heightDip(), box.bottom());
  return bottom > top;
}

RectF Viewer::compareKnob() const {
  float top = 0, bottom = 0;
  compareSpan(top, bottom);
  return {compareLine() - kKnob / 2, (top + bottom) / 2 - kKnob / 2, kKnob, kKnob};
}

bool Viewer::overCompare(float x, float y) const {
  if (!comparing()) return false;
  float top = 0, bottom = 0;
  if (!compareSpan(top, bottom)) return false;
  if (chrome_.to > 0.5 && compareKnob().contains(x, y)) return true;
  return std::fabs(x - compareLine()) <= kGrip && y >= top && y <= bottom;
}

bool Viewer::compareDown(float x, float y, bool doubleClick) {
  if (!overCompare(x, y)) return false;
  if (doubleClick) {
    versus_.split = 0.5f;  // back to the middle
    dirty_ = true;
    return true;
  }
  versus_.dragging = true;
  versus_.grab = x - compareLine();
  actions::holdMouse(hwnd_);
  dirty_ = true;
  return true;
}

bool Viewer::compareMove(float x, float, bool leftDown) {
  if (!versus_.dragging) return false;
  if (!leftDown) {
    compareUp();
    return true;
  }
  const RectF box = photoBox(), st = stage();
  const float lo = std::max(st.x, box.x), hi = std::min(st.right(), box.right());
  float at = x - versus_.grab;
  if (lo < hi) at = std::clamp(at, lo, hi);
  if (st.w > 0) versus_.split = std::clamp((at - st.x) / st.w, 0.f, 1.f);
  dirty_ = true;
  return true;
}

bool Viewer::compareUp() {
  if (!versus_.dragging) return false;
  versus_.dragging = false;
  actions::freeMouse(hwnd_);
  dirty_ = true;
  return true;
}

// The other photo, to the right of the line. `box` is the box of the photo on show and E its
// entrance, which the other shares.
void Viewer::drawOther(const RectF& box, const D2D1::Matrix3x2F& E, float opacity, double t, bool entering) {
  Photo& b = *versus_.photo;
  auto* dc = gfx_.dc();
  const float W = gfx_.widthDip(), H = gfx_.heightDip(), line = compareLine();
  if (line >= W) return;
  // Fitted to the upright box of the photo on show, before the viewer's turn.
  const float aw = swapped() ? box.h : box.w, ah = swapped() ? box.w : box.h;
  const Orient o = orientOf(b.orientation);
  const bool lying = b.orientation >= 5;
  const float bw = b.svg ? b.svgW : float(lying ? b.ph : b.pw), bh = b.svg ? b.svgH : float(lying ? b.pw : b.ph);
  if (bw <= 0 || bh <= 0 || aw <= 0 || ah <= 0) return;
  const float k = std::min(aw / bw, ah / bh);  // DIPs per stored pixel (per unit, for an SVG)
  const float sw = (b.svg ? b.svgW : float(b.pw)) * k, sh = (b.svg ? b.svgH : float(b.ph)) * k;
  const D2D1_POINT_2F c{box.cx(), box.cy()};
  const int turn = o.degrees + rotation_;
  const auto world = D2D1::Matrix3x2F::Translation(-sw / 2, -sh / 2) * D2D1::Matrix3x2F::Scale(o.mirror ? -1.f : 1.f, 1) *
                     D2D1::Matrix3x2F::Rotation(float(turn)) * D2D1::Matrix3x2F::Translation(c.x, c.y) * E;
  // Its own box on screen.
  const float uw = bw * k, uh = bh * k;
  const RectF own{c.x - (swapped() ? uh : uw) / 2, c.y - (swapped() ? uw : uh) / 2, swapped() ? uh : uw, swapped() ? uw : uh};

  dc->SetTransform(D2D1::Matrix3x2F::Identity());
  dc->PushAxisAlignedClip(D2D1::RectF(line, -1, W + 1, H + 1), D2D1_ANTIALIAS_MODE_ALIASED);
  if (!oversized_ && !b.alpha) {
    const float lift = clamp01(lift_.value(t));
    dc->SetTransform(E);
    if (lift < 0.99f) gfx_.rectShadow({own.x, own.y + 5, own.w, own.h}, 12, rgba(0, 0, 0, 0.4f), (1 - lift) * opacity);
    if (lift > 0.01f) gfx_.rectShadow({own.x, own.y + 16, own.w, own.h}, 34, rgba(0, 0, 0, 0.55f), lift * opacity);
  }
  if (checker_ && b.alpha) drawChecker(own, E, opacity);
  if (b.svg) {
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
    if (opacity < 1)
      dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                           D2D1::IdentityMatrix(), opacity),
                    nullptr);
    dc->SetTransform(D2D1::Matrix3x2F::Scale(k, k) * world);
    dc->DrawSvgDocument(b.svg.Get());
    if (opacity < 1) dc->PopLayer();
  } else if (!b.frames.empty()) {
    int frame = 0;
    if (b.frames.size() > 1 && b.totalDelay > 0) {
      double into = std::fmod((t - versus_.start) * 1000, double(b.totalDelay)), acc = 0;
      for (size_t i = 0; i < b.delays.size(); i++) {
        acc += b.delays[i];
        if (into < acc) {
          frame = int(i);
          break;
        }
      }
    }
    auto& levels = b.frames[frame];
    const float device = k * gfx_.scale();  // screen pixels per stored pixel
    const float shown = b.giant ? device * b.pw / float(b.ow) : device;
    size_t level = 0;
    while (level + 1 < levels.size() && shown <= 1.f / float(1 << (level + 1)) + 1e-6f) level++;
    const bool exact = !entering && std::fabs(device - 1) < 1e-4f && (rotation_ % 90) == 0 && !b.preview && !b.giant;
    if (ID2D1Bitmap1* bmp = bitmapOf(levels[exact ? 0 : level])) {
      dc->SetTransform(world);
      dc->DrawBitmap(bmp, D2D1::RectF(0, 0, sw, sh), opacity,
                     exact ? D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR
                     : late_ < 3 ? D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC
                                 : D2D1_INTERPOLATION_MODE_LINEAR);
      if (b.giant && sharpB_.giant && sharpB_.giant->levels())
        drawPieces(sharpB_, b, device, world, sw / b.pw, opacity, !closing_, line, W);
    }
  }
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
  dc->PopAxisAlignedClip();
}

// The line and, on it, its bubble: white over a dark rim, so it reads over any photo.
void Viewer::drawCompareLine(double t) {
  auto* dc = gfx_.dc();
  // (a moment with nothing of the other photo: the spinner, as for a slow photo)
  if (versus_.on && !versus_.photo && loaded_ && !held_ && !flight_.active && !closing_ && t - versus_.since > 0.25)
    drawSpinner(t);
  if (!comparing()) return;
  float top = 0, bottom = 0;
  if (!compareSpan(top, bottom)) return;
  const float x = compareLine(), entry = clamp01(float(enter_.value(t)));
  const float opacity = entrance_ == Entrance::Pop ? entry : 1;
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
  dc->FillRectangle(D2D1::RectF(x - 2, top, x + 2, bottom), gfx_.solid(rgba(0, 0, 0, 0.28f * opacity)));
  dc->FillRectangle(D2D1::RectF(x - 1, top, x + 1, bottom), gfx_.solid(rgba(255, 255, 255, 0.95f * opacity)));
  // The bubble goes with the close button; the concentrated mode leaves the line alone.
  Bubble& knob = versus_.knob;
  knob.rect = compareKnob();
  const bool over = !drag_ && !versus_.dragging && hovered_ == nullptr && overCompare(mouseX_, mouseY_);
  knob.sc.go(versus_.dragging ? 0.88f : over ? 1.07f : 1, 0.35, kSpring);
  knob.sel.go(versus_.dragging ? 1 : 0, 0.16, kCssEase);
  const float chrome = clamp01(float(chrome_.value(t))) * opacity;
  if (chrome > 0.003f) drawBubble(knob, t, chrome, 0);
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}
