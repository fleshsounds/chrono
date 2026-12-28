// The mosaic (Ajustes › Biblioteca › Miniaturas, "Mostrar las fotos enteras", on unless the user
// turns it off): the photos in rows as wide as the page, each one in its own shape, in place of
// cards all one size with their photos cut to fit.
#include "library.h"
#include "library_look.h"

namespace {

constexpr float kGap = 10;  // between the mosaic's photos
constexpr float kUnknownPhoto = 1.5f, kUnknownVideo = 16.f / 9;  // until its own shape is read
// How much taller than the size picked a row may stay rather than take one more photo and be lower.
constexpr float kTallRow = 1.35f;

// A photo's width for its height, in the mosaic: its own, kept between a tall strip and a wide one.
float shapeOf(const Card& c) {
  const float own = c.shape > 0 ? c.shape : isVideo(c.file.ext) ? kUnknownVideo : kUnknownPhoto;
  return std::clamp(own, kTallestCard, kWidestCard);
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// The mosaic

void Library::readShapes() {
  for (auto& c : cards_) c.shape = shapes_.of(c.file);
}

void Library::onShapes(Shapes::News* news) {
  shapes_.take(news);
  if (!mosaic() || !hwnd_) return;
  readShapes();
  relayMosaic();
}

// The rows laid out again once a shape is known.
void Library::relayMosaic() {
  layoutInPlace([] {});
  followPress();
  dirty_ = true;
}

// Rows as wide as the page: each takes photos until, at the size picked, they fill it, and then
// all of them are made the height that fits them exactly. The last row keeps the size picked.
void Library::layoutMosaic() {
  const RectF content = contentRect();
  const std::wstring& size = store().thumbs;
  const float target = bySize(size, 150.f, 215.f, 290.f) * (slim() ? kSlimCards : 1);
  const float scale = gfx_.scale();
  auto snap = [&](float v) { return std::round(v * scale) / scale; };  // to whole pixels
  // (What asks how large a card usually is: the first photos' rise, a page of the keys.)
  cardHeight_ = target;
  colWidth_ = target * 1.4f;
  auto rows = [&](float avail) {
    cols_ = std::max(1, int((avail + kGap) / (colWidth_ + kGap)));
    float y = 0;
    size_t from = 0;
    auto place = [&](size_t to, float h, bool whole) {
      h = snap(h);
      float x = 0;
      for (size_t i = from; i < to; i++) {
        Card& c = cards_[i];
        // (The last one of a whole row ends at the page's edge, whatever the rounding left.)
        const float end = whole && i + 1 == to ? avail : x + shapeOf(c) * h;
        c.x = snap(x);
        c.y = y;
        c.w = std::max(1.f, snap(end) - c.x);
        c.h = h;
        c.placed = true;
        x = end + kGap;
      }
      y += h + kGap;
      from = to;
    };
    float sum = 0, last = 0;  // the row's shapes added up, and its height before its last photo
    for (size_t i = 0; i < cards_.size(); i++) {
      sum += shapeOf(cards_[i]);
      const float h = (avail - float(i - from) * kGap) / sum;
      if (h > target) {
        last = h;
        continue;
      }
      // With this photo the row is lower than the size picked, without it taller: whichever is closer.
      if (i > from && last - target < target - h && last < target * kTallRow) {
        place(i, last, true);
        sum = shapeOf(cards_[i]);
        last = avail / sum;
        if (last <= target) {
          place(i + 1, last, true);
          sum = last = 0;
        }
      } else {
        place(i + 1, h, true);
        sum = last = 0;
      }
    }
    if (from < cards_.size()) place(cards_.size(), target, false);
    gridHeight_ = cards_.empty() ? 0 : y - kGap;
  };
  const float avail = std::max(120.f, content.w - padLeft() - padRight());
  rows(avail);
  bannerH_ = bannerHeight();
  const float above = titleEnd() + bannerRoom();
  overflow_ = above + gridHeight_ + padBottom() > content.h;
  if (overflow_) rows(avail - kScrollLane);  // the scroll bar takes its lane
  gridTop_ = content.y + above;
}

// The card an arrow goes to from `at`: its neighbor on the row, or the one closest across on the
// row above or below (-1: none that way).
int Library::cardToward(int at, WPARAM vk) const {
  const int n = int(cards_.size());
  if (at < 0 || at >= n) return -1;
  if (!mosaic()) {
    const int cols = std::max(1, cols_);
    switch (vk) {
      case VK_LEFT: return at % cols > 0 ? at - 1 : -1;
      case VK_RIGHT: return at % cols < cols - 1 && at + 1 < n ? at + 1 : -1;
      case VK_UP: return at - cols;
      case VK_DOWN: return at + cols < n ? at + cols : -1;
    }
    return -1;
  }
  auto row = [&](int i, int j) { return std::fabs(cards_[i].y - cards_[j].y) < 0.5f; };
  if (vk == VK_LEFT) return at > 0 && row(at, at - 1) ? at - 1 : -1;
  if (vk == VK_RIGHT) return at + 1 < n && row(at, at + 1) ? at + 1 : -1;
  if (vk != VK_UP && vk != VK_DOWN) return -1;
  const int step = vk == VK_UP ? -1 : 1;
  int i = at + step;
  while (i >= 0 && i < n && row(i, at)) i += step;
  if (i < 0 || i >= n) return -1;
  const float middle = cards_[at].x + cards_[at].w / 2;
  int best = i;
  for (int j = i; j >= 0 && j < n && row(j, i); j += step) {
    const Card& c = cards_[j];
    if (middle >= c.x && middle <= c.x + c.w) return j;
    if (std::fabs(c.x + c.w / 2 - middle) < std::fabs(cards_[best].x + cards_[best].w / 2 - middle)) best = j;
  }
  return best;
}

bool Library::rowStart(int at) const { return at >= 0 && at < int(cards_.size()) && cards_[at].x < 0.5f; }
bool Library::topRow(int at) const { return at >= 0 && at < int(cards_.size()) && cards_[at].y < 0.5f; }
