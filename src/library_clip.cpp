// "Reproducir los videos al pasar el mouse": once the mouse has rested 0.35 s on a video's card, it
// plays there, muted and over and over, until the mouse leaves. One that does not play stays its
// thumbnail (Chrono 1's Thumbnail.svelte).
#include "library.h"

namespace {

constexpr UINT kRestMs = 350;  // the mouse rests this long on a video's card before it plays

}  // namespace

// Each frame: the mouse reached a card, or left it.
void Library::restOnCard() {
  std::wstring path;
  if (settings_.hoverVideos && hot_.kind == Hot::Card && hot_.a >= 0 && hot_.a < int(cards_.size()) &&
      dialog_.kind == DialogKind::None && !menu_.isOpen() && outPath_.empty()) {
    const auto& file = cards_[hot_.a].file;
    if (isVideo(file.ext)) path = file.path;
  }
  if (path == restPath_) return;
  stopClip();
  restPath_ = path;
  if (!path.empty()) SetTimer(hwnd_, kTimerClip, kRestMs, nullptr);
}

void Library::clipTimer() {
  KillTimer(hwnd_, kTimerClip);
  if (restPath_.empty() || !visible()) return;
  clipPath_ = restPath_;
  clip_.silent = true;
  clip_.onReady = [this] {
    clip_.setLoop(true);
    clip_.play();
    clipIn_.play(0, 1, 0.25, kEase);
    dirty_ = true;
  };
  // It is tried again once the mouse comes back to it, not while it rests there.
  clip_.onFailed = [this](const std::wstring&) { clipPath_.clear(); };
  clip_.load(hwnd_, gfx_, clipPath_, 0, offscreen_);
}

void Library::stopClip() {
  KillTimer(hwnd_, kTimerClip);
  restPath_.clear();
  if (clipPath_.empty()) return;
  clipPath_.clear();
  clip_.stop();
  dirty_ = true;
}

// Over its thumbnail, covering the card as it does.
void Library::drawClip(const RectF& r) {
  const double w = clip_.width, h = clip_.height;
  const double k = std::min(1.0, std::max(r.w / w, r.h / h) * gfx_.scale());
  clip_.setTarget(UINT(std::lround(w * k)), UINT(std::lround(h * k)), 0);
  ID2D1Bitmap1* frame = clip_.frame(gfx_);
  if (!frame) return;
  auto* dc = gfx_.dc();
  ComPtr<ID2D1BitmapBrush1> brush;
  dc->CreateBitmapBrush(frame,
                        D2D1::BitmapBrushProperties1(D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP,
                                                     D2D1_INTERPOLATION_MODE_LINEAR),
                        &brush);
  if (!brush) return;
  const D2D1_SIZE_F size = frame->GetSize();
  const float s = std::max(r.w / size.width, r.h / size.height);
  brush->SetTransform(D2D1::Matrix3x2F::Scale(s, s) *
                      D2D1::Matrix3x2F::Translation(r.cx() - size.width * s / 2, r.cy() - size.height * s / 2));
  brush->SetOpacity(float(clipIn_.value()));
  dc->FillRoundedRectangle(D2D1::RoundedRect(r.d2d(), 10, 10), brush.Get());
}
