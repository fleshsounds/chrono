// The side bar's moves, with Chrono 1's values (Library.svelte, src/lib/frame.ts): it draws up
// into the header and pours back down, a wave folds it to icons, it scrolls when it outgrows the
// window, and it is reordered by dragging («gelatina») or with Alt and the arrows.
#include "library.h"
#include "library_look.h"

namespace {

constexpr float kTop = kBodyTop;                  // the header's bottom, where the bar starts
constexpr float kWide = 240, kFolded = 68;        // the bar's inner edge at each width
constexpr double kHideTime = 0.55, kFoldTime = 0.6;
constexpr float kMargin = 28;                     // how far past the bar still counts as over it

float clamped(float v) { return std::min(1.f, std::max(0.f, v)); }

// 0 before `from`, 1 after `to`, an S-curve in between.
float smooth(float from, float to, float x) {
  const float t = clamped((x - from) / (to - from));
  return t * t * (3 - 2 * t);
}

// How much of a row shows while an edge passes it: none where the edge would cut it, all of it
// from 120 px of room on. `most` is the room it has when the move starts or ends, so that it is
// whole then.
float shade(float room, float most) {
  const float span = std::min(120.f, most);
  return span > 0 ? clamped(room / span) : 0;
}

// When the folding wave, eased in and out, has gone `e` of its way (0 to 1 of the move).
double whenAt(double e) {
  e = std::min(1.0, std::max(0.0, e));
  return e < 0.5 ? std::sqrt(e / 2) : 1 - std::sqrt(2 * (1 - e)) / 2;
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// Hiding and folding

void Library::initBar() {
  barHidden_ = store().navHidden;
  barFolded_ = store().navFolded;
  brand_.set(barHidden_ ? 1 : 0);
  toggleSize_.set(barHidden_ ? 0.4 : 1);
  toggleShow_.set(barHidden_ ? 0 : 1);
  tabSize_.set(barHidden_ ? 1 : 0);
  tabShow_.set(barHidden_ ? 1 : 0);
  flip_.set(barFolded_ ? 180 : 0);
}

bool Library::barBusy(double t) const { return barMove_ != BarMove::None || reordering(t); }

double Library::barProgress(double t) const {
  const double ms = barMove_ == BarMove::Hide || barMove_ == BarMove::Show ? kHideTime : kFoldTime;
  const double k = std::min(1.0, std::max(0.0, (t - barMoveAt_) / ms));
  return k < 0.5 ? 2 * k * k : 1 - (2 - 2 * k) * (2 - 2 * k) / 2;
}

float Library::barReach(double t) const {
  const float bottom = gfx_.heightDip() - 16;
  if (barMove_ != BarMove::Hide && barMove_ != BarMove::Show) return barHidden_ ? kTop : bottom;
  const float e = float(barProgress(t)), k = barMove_ == BarMove::Hide ? e : 1 - e;
  return kTop + (bottom - kTop) * std::max(0.f, 1 - k / 0.9f);
}

float Library::barRound(double t) const {
  if (barMove_ != BarMove::Hide && barMove_ != BarMove::Show) return 1;
  const float e = float(barProgress(t)), k = barMove_ == BarMove::Hide ? e : 1 - e;
  return k > 0.9f ? (k - 0.9f) / 0.1f : 0;
}

// The wave goes down from above the bar to below it: over it the bar has its new width already.
float Library::barFront(double t) const {
  const float from = kTop - kWaveReach, to = gfx_.heightDip() + kWaveReach;
  return from + (to - from) * float(barProgress(t));
}

float Library::edgeFor(float front, float y) const {
  if (barMove_ != BarMove::Fold && barMove_ != BarMove::Unfold) return 16 + barWidth();
  const float above = barMove_ == BarMove::Fold ? kFolded : kWide;
  const float below = barMove_ == BarMove::Fold ? kWide : kFolded;
  return above + (below - above) * smooth(front - 110, front + 110, y);
}

// The first place of the wave where the edge would cut something (folding), or no longer does.
float Library::foldMark(const RectF& box, float room) const {
  const float from = kTop - kWaveReach, to = gfx_.heightDip() + kWaveReach;
  const bool fold = barMove_ == BarMove::Fold;
  for (float f = from; f < to; f += 2) {
    const float left = std::min(edgeFor(f, box.y), edgeFor(f, box.bottom())) - box.right() - room;
    if ((left < 0) == fold) return f;
  }
  return to;
}

// How much of something in the bar shows while it moves: `box` is where it ends (a name's text,
// not its row) and `room` how far its shadow reaches past it. The icons stay while it folds.
float Library::barFade(double t, const RectF& box, float room, bool icon) const {
  if (barMove_ == BarMove::None) return 1;
  if (barMove_ == BarMove::Hide || barMove_ == BarMove::Show) {
    const float end = box.bottom() + room;
    return shade(barReach(t) - end, gfx_.heightDip() - 16 - end);
  }
  if (icon) return 1;
  const float from = kTop - kWaveReach, to = gfx_.heightDip() + kWaveReach, front = barFront(t), mark = foldMark(box, room);
  return barMove_ == BarMove::Fold ? shade(mark - front, mark - from) : shade(front - mark, to - mark);
}

// Hiding draws the bar up into the header, its rows fading just ahead of the edge; showing pours
// it back down.
void Library::toggleHidden() {
  if (barBusy(now())) return;
  const bool hide = !store().navHidden;
  sound(hide ? Cue::HideBar : Cue::ShowBar);
  if (edit_.active) cancelEdit();
  hideTip();
  store().navHidden = hide;
  save();
  hot_ = pressed_ = {};  // ("Esconder barra" and the tab share an id, not a place)
  // The header goes first. Hiding, the tab drops in once the bar is up in it (tickBar).
  brand_.go(hide ? 1 : 0, 0.55, kSpring);
  toggleSize_.go(hide ? 0.4 : 1, hide ? 0.2 : 0.45, hide ? kCssEase : kSpring);
  toggleShow_.go(hide ? 0 : 1, hide ? 0.15 : 0.2, kCssEase);
  if (!hide) {
    tabSize_.go(0, 0.2, kCssEase);
    tabShow_.go(0, 0.15, kCssEase);
  }
  // The keys go with it, between "Esconder barra" and the tab that brings the bar back (the same
  // id), so the same key undoes it.
  if (hide && (focus_.kind == Hot::Tab || focus_.kind == Hot::AddAlbum || focus_.kind == Hot::AddFolder))
    focus_ = {Hot::HideBar};
  pillIn_.set(1);
  if (gCalm) {
    layoutInPlace([&] { barHidden_ = hide; });
    tabSize_.set(hide ? 1 : 0);
    tabShow_.set(hide ? 1 : 0);
    indicatorReady_ = false;
    layout();
    return;
  }
  if (!hide)
    relayBar([this] {
      barHidden_ = false;
      indicatorReady_ = false;
    });
  barMove_ = hide ? BarMove::Hide : BarMove::Show;
  barMoveAt_ = now();
  dirty_ = true;
}

// Folding sweeps a wave down the bar: each name fades just before the edge would reach it, or
// comes back once the edge has passed. The highlight can't change width in place: it fades as the
// wave comes for it and pops back in with its new width; a group's line is drawn from its middle
// once its name is gone.
void Library::toggleFolded() {
  if (barBusy(now()) || slim() || store().navHidden) return;
  const bool fold = !store().navFolded;
  sound(fold ? Cue::HideBar : Cue::ShowBar);
  if (edit_.active) cancelEdit();
  hideTip();
  store().navFolded = fold;
  save();
  flip_.go(fold ? 180 : 0, 0.35, kSpring);
  if (gCalm) {
    layoutInPlace([&] { barFolded_ = fold; });
    layout();
    return;
  }
  if (!fold) relayBar([this] { barFolded_ = false; });
  layout();
  barMove_ = fold ? BarMove::Fold : BarMove::Unfold;
  barMoveAt_ = now();
  // When the wave leaves each place still, or makes room for it.
  const float from = kTop - kWaveReach, to = gfx_.heightDip() + kWaveReach;
  const float above = fold ? kFolded : kWide;
  auto delay = [&](float front) { return kFoldTime * whenAt((front - from) / (to - from)); };
  auto still = [&](const RectF& b) {
    for (float f = from; f < to; f += 2)
      if (std::fabs(edgeFor(f, b.y) - above) <= 1 && std::fabs(edgeFor(f, b.bottom()) - above) <= 1) return f;
    return to;
  };
  pillIn_.set(1);
  for (auto& r : barRows_)
    if (r.id.kind == Hot::Tab && r.tab == selected_) pillIn_.play(0, 1, 0.4, kSpring, delay(fold ? still(r.r) : foldMark(r.r, 4)));
  lineIn_.assign(barTitles_.size(), Tween(1));
  if (fold)
    for (size_t i = 0; i < barTitles_.size(); i++) {
      RectF text = barTitles_[i].r;
      text.w = std::min(text.w, gfx_.textWidth(barTitles_[i].text, 11, Weight::Semibold));
      lineIn_[i].play(0, 1, 0.4, kSpring, delay(std::max(foldMark(text, 1), still(text))));
    }
  dirty_ = true;
}

// The photos glide to where the bar leaves them, with the section's title or an empty one's words.
void Library::relayBar(const std::function<void()>& change) {
  layout();
  const auto before = cardSpots();
  const RectF was = contentRect();
  layoutInPlace(change);
  layoutBar();
  const RectF is = contentRect();
  glideCards(before, is.x);
  const float dx = was.x - is.x;
  if (was.x + 24 < is.x) {
    // It would start under the bar: it grows from its start instead.
    headSize_.play(0.92, 1, 0.5, kSpring);
    headShow_.play(0, 1, 0.25, kCssEase);
    headX_.set(0);
  } else {
    headX_.play(dx, 0, 0.5, kSpring);
  }
  emptyX_.play(was.cx() - is.cx(), 0, 0.5, kSpring);
  layout();
}

std::vector<std::pair<float, float>> Library::cardSpots() const {
  std::vector<std::pair<float, float>> spots;
  const float ox = contentRect().x + padLeft(), oy = gridTop_ - scroll_;
  const double t = now();
  for (auto& c : cards_) spots.push_back({ox + c.x + float(c.gx.value(t)), oy + c.y});
  return spots;
}

// Each photo moves from where it was along its row; one that lands on another, or that would start
// left of `edge`, which cuts it, pops in at its new place instead of crossing the grid.
void Library::glideCards(const std::vector<std::pair<float, float>>& before, float edge,
                         const std::vector<bool>* placed) {
  if (gCalm) return;
  const auto after = cardSpots();
  for (size_t i = 0; i < cards_.size() && i < before.size(); i++) {
    if (placed && !(*placed)[i]) continue;
    Card& c = cards_[i];
    const float dx = before[i].first - (after[i].first - float(c.gx.value())), dy = before[i].second - after[i].second;
    if (std::fabs(dx) < 1 && std::fabs(dy) < 1) continue;
    if (std::fabs(dy) >= 1 || before[i].first < edge) {
      c.gx.set(0);
      c.pop.play(0.92, 1, 0.5, kSpring);
      c.fade.play(0, 1, 0.25, kCssEase);
    } else {
      c.pop.set(1);
      c.fade.set(1);
      c.gx.play(dx, 0, 0.5, kSpring);
    }
  }
}

// ---------------------------------------------------------------------------------------------
// Scrolling it

void Library::barScrollTo(float y, bool smoothly) {
  y = std::min(std::max(0.f, y), barScrollMax_);
  if (smoothly && std::fabs(y - float(barScroll_.to)) >= 0.5f) barScrolledAt_ = now();
  if (smoothly) barScroll_.go(y, 0.18, kEase);
  else barScroll_.set(y);
  dirty_ = true;
}

void Library::revealBar(const HotId& id) {
  if (barScrollMax_ <= 0) return;
  const RectF r = id.kind == Hot::HideBar ? foot_ : [&] {
    for (auto& row : barRows_)
      if (row.id == id) return row.r;
    return RectF{};
  }();
  if (r.h <= 0) return;
  const float scroll = float(barScroll_.value()), bottom = gfx_.heightDip() - 16;
  if (r.y - 12 < kTop) barScrollTo(scroll + r.y - 12 - kTop, true);
  else if (r.bottom() + 8 > bottom) barScrollTo(scroll + r.bottom() + 8 - bottom, true);
}

// The bar's row of `tab`, or nothing where it has none.
HotId Library::rowOf(const Tab& tab) const {
  for (auto& r : barRows_)
    if (r.id.kind == Hot::Tab && r.tab == tab) return r.id;
  return {};
}

// The rows have changed, and a tab's id is its row: keys that were on one stay on the tab on show.
void Library::keepKeysOnTab() {
  layoutBar();
  if (focus_.kind == Hot::Tab) focus_ = rowOf(selected_);
}

// An album or a folder just added is on show: its row comes into view.
void Library::followTab() {
  keepKeysOnTab();
  revealBar(rowOf(selected_));
}

// ---------------------------------------------------------------------------------------------
// Reordering it

std::wstring Library::barId(const Tab& tab) {
  return tab.kind == TabKind::Recent ? L"recent" : tab.kind == TabKind::Favorites ? L"favorites" : tab.id;
}

std::vector<std::wstring> Library::orderedIds(const std::wstring& group) const {
  const Store& s = store();
  if (group == L"blocks") return s.blocks;
  if (group == L"library") return s.sections;
  if (group == L"folders") return s.folders;
  std::vector<std::wstring> ids;
  for (auto& a : s.albums) ids.push_back(a.id);
  return ids;
}

void Library::applyOrder(const std::wstring& group, const std::vector<std::wstring>& ids) {
  Store& s = store();
  // A tab's id is its row: what has the keys keeps them in its new place.
  const bool tabbed = focus_.kind == Hot::Tab && focus_.a >= 0 && focus_.a < int(barRows_.size());
  const Tab keep = tabbed ? barRows_[focus_.a].tab : Tab{};
  if (group == L"blocks") s.blocks = ids;
  else if (group == L"library") s.sections = ids;
  else if (group == L"folders") s.folders = ids;
  else {
    std::vector<Album> albums;
    for (auto& id : ids)
      if (Album* a = s.album(id)) albums.push_back(*a);
    s.albums = std::move(albums);
  }
  save();
  sound(Cue::Drop);
  layoutBar();
  if (tabbed)
    for (auto& r : barRows_)
      if (r.id.kind == Hot::Tab && r.tab == keep) focus_ = r.id;
}

std::vector<RectF> Library::itemBoxes(const std::wstring& group) const {
  std::vector<RectF> boxes;
  if (group == L"blocks") {
    for (auto& b : barBlocks_) boxes.push_back(b.r);
    return boxes;
  }
  for (auto& r : barRows_)
    if (r.id.kind == Hot::Tab && barBlocks_[r.block].id == group) boxes.push_back(r.r);
  return boxes;
}

// Past a few pixels a press becomes a drag: what was pressed goes on a pane of glass that follows
// the mouse, and its place stays empty.
void Library::lift(float x, float y) {
  const BarPress p = *barPress_;
  barPress_.reset();
  layoutBar();
  if (p.at < 0 || p.at >= int(p.block ? barBlocks_.size() : barRows_.size())) return;
  auto c = std::make_unique<Carry>();
  c->block = p.block;
  const int block = p.block ? p.at : barRows_[p.at].block;
  const std::wstring id = p.block ? barBlocks_[block].id : barId(barRows_[p.at].tab);
  c->group = p.block ? L"blocks" : barBlocks_[block].id;
  c->key = motionKey(p.block, id);
  c->ids = orderedIds(c->group);
  const auto boxes = itemBoxes(c->group);
  const auto it = std::find(c->ids.begin(), c->ids.end(), id);
  if (it == c->ids.end() || boxes.size() != c->ids.size()) return;
  c->start = c->at = int(it - c->ids.begin());
  for (auto& b : boxes) c->slots.push_back({b.y, b.h});
  c->box = boxes[c->start];
  c->step = c->box.h + (boxes.size() > 1 ? boxes[1].y - boxes[0].bottom() : 0);
  c->fromX = p.x;
  c->fromY = p.y;
  c->x = x;
  c->y = y;
  c->time = now();
  barMotion_.clear();
  carry_ = std::move(c);
  sound(Cue::Lift);
  closeMenu();
  hideTip();
  letGo();
  hot_ = pressed_ = {};
  hoverCard_ = -1;
  dirty_ = true;
}

// Let go: over the bar it lands in its new place with a wobble; away from it, or with Escape, it
// flies home and nothing changes.
void Library::dropCarried(bool cancel) {
  if (!carry_ || carry_->phase != Carry::Phase::Drag) return;
  Carry& c = *carry_;
  const double t = now();
  const bool home = cancel || c.out || c.at == c.start;
  std::vector<float> before;
  for (size_t i = 0; i < c.ids.size(); i++) before.push_back(c.slots[i].top + float(barMotion_[motionKey(c.block, c.ids[i])].shift.value(t)));
  const std::vector<std::wstring> ids = home ? c.ids : bar_order::moved(c.ids, c.start, c.at);
  if (!home) applyOrder(c.group, ids);
  else layoutBar();
  if (gCalm) {
    carry_.reset();
    barMotion_.clear();
    indicatorReady_ = false;
    dirty_ = true;
    return;
  }
  // The rest stand in their places, gliding from where they were drawn.
  const auto boxes = itemBoxes(c.group);
  for (size_t i = 0; i < c.ids.size(); i++) {
    const int to = int(std::find(ids.begin(), ids.end(), c.ids[i]) - ids.begin());
    if (to >= int(boxes.size())) continue;
    BarMotion& m = barMotion_[motionKey(c.block, c.ids[i])];
    m = {};
    const float dy = before[i] - boxes[to].y;
    if (int(i) != c.start && std::fabs(dy) >= 0.5f) m.shift.play(dy, 0, 0.38, kSpring);
    if (int(i) == c.start) c.goalX = boxes[to].x - c.box.x, c.goalY = boxes[to].y - c.box.y;
  }
  c.awaySize.go(1, 0.35, kSpring);
  c.awayShow.go(1, 0.2, kCssEase);
  c.since = c.time = t;
  if (home) {
    c.phase = Carry::Phase::Home;
    c.home = {c.drawX - c.goalX, c.drawY - c.goalY, c.speedX * 1000, c.speedY * 1000, c.jelly};
  } else {
    c.phase = Carry::Phase::Land;
    c.landX.play(c.drawX, c.goalX, 0.38, kSpring);
    c.landY.play(c.drawY, c.goalY, 0.38, kSpring);
  }
  dirty_ = true;
}

void Library::tickBar(double t) {
  // A bar that folds or hides gives its room to the photos once it is done; the tab that brings it
  // back drops in as the bar goes into the header.
  if (barMove_ == BarMove::Hide && barProgress(t) >= 0.9 && tabShow_.to < 1) {
    tabSize_.go(1, 0.45, kSpring);
    tabShow_.go(1, 0.2, kCssEase);
  }
  if (barMove_ != BarMove::None && barProgress(t) >= 1) {
    const BarMove done = barMove_;
    barMove_ = BarMove::None;
    if (done == BarMove::Hide) relayBar([this] { barHidden_ = true; });
    else if (done == BarMove::Fold) relayBar([this] { barFolded_ = true; });
    if (mouseX_ >= 0) mouseMove(mouseX_, mouseY_);  // what is under a still pointer now
    dirty_ = true;
  }
  if (!carry_) return;
  Carry& c = *carry_;
  const double dt = std::max(1.0, (t - c.time) * 1000);
  c.time = t;
  if (c.phase == Carry::Phase::Home) {
    const bool still = bar_order::homeward(c.home, dt, c.block);
    bar_order::jellyScale(c.home.jelly, c.scaleX, c.scaleY);
    c.drawX = float(c.goalX + c.home.x - c.home.jelly.sx * c.box.w / 2);
    c.drawY = float(c.goalY + c.home.y - c.home.jelly.sy * c.box.h / 2);
    if ((still && t - c.since >= 0.38) || t - c.since >= bar_order::kHome) carry_.reset();
  } else if (c.phase == Carry::Phase::Land) {
    c.drawX = float(c.landX.value(t));
    c.drawY = float(c.landY.value(t));
    if (t - c.since >= 0.6) carry_.reset();
  } else {
    dragCarried(c, dt, t);
  }
  if (!carry_) {
    // The highlight is back on the tab on show, at once, now that nothing moves.
    barMotion_.clear();
    indicatorReady_ = false;
    if (mouseX_ >= 0) mouseMove(mouseX_, mouseY_);
  }
  dirty_ = true;
}

// One frame of a drag, `dt` ms after the one before: the copy stretches with its speed, shrinks
// away from the bar, and the rest make way for where it would land.
void Library::dragCarried(Carry& c, double dt, double t) {
  const float dx = c.x - c.fromX, dy = c.y - c.fromY;
  c.speedX = c.speedX * 0.7 + (dx - c.movedX) / dt * 0.3;
  c.speedY = c.speedY * 0.7 + (dy - c.movedY) / dt * 0.3;
  c.movedX = dx;
  c.movedY = dy;
  // Over the bar: for a tab, over its own block.
  RectF zone{16, kTop, barWidth(), gfx_.heightDip() - 16 - kTop};
  if (!c.block)
    for (auto& b : barBlocks_)
      if (b.id == c.group) zone = {zone.x, b.r.y, zone.w, b.r.h};
  const bool out = c.x < zone.x - kMargin || c.x > zone.right() + kMargin || c.y <= zone.y - kMargin ||
                   c.y >= zone.bottom() + kMargin;
  if (out != c.out) {
    c.out = out;
    c.awaySize.go(out ? 0.86 : 1, 0.35, kSpring);
    c.awayShow.go(out ? 0.62 : 1, 0.2, kCssEase);
  }
  const int at = out ? c.start : bar_order::landing(c.slots, c.start, c.slots[c.start].top + dy + c.box.h / 2);
  if (at != c.at) {
    sound(Cue::Shift);
    for (int i = 0; i < int(c.ids.size()); i++) {
      const float was = bar_order::makeWay(i, c.start, c.at, c.step), is = bar_order::makeWay(i, c.start, at, c.step);
      if (was == is) continue;
      // Pushed, it gives a small squashed bump toward where it goes.
      BarMotion& m = barMotion_[motionKey(c.block, c.ids[i])];
      m.shift.go(is, 0.3, kSpring);
      m.bumpDown = is > was;
      m.bumpAt = gCalm ? -10 : t;
    }
    c.at = at;
  }
  if (gCalm) {
    c.drawX = dx;
    c.drawY = dy;
  } else {
    bar_order::stretch(c.jelly, c.speedX, c.speedY, dt, c.block);
    bar_order::jellyScale(c.jelly, c.scaleX, c.scaleY);
    c.drawX = float(dx - c.jelly.sx * c.box.w / 2);
    c.drawY = float(dy - c.jelly.sy * c.box.h / 2);
  }
}

// Alt with ↑ or ↓ on a tab moves it in its block; with Mayús, its block (from any of the block's
// controls). Without the keys anywhere (a tab just clicked), it is the tab on show. At either end
// it only leans that way and back.
bool Library::keyMove(bool block, int delta) {
  const double t = now();
  if (barHidden_ || barBusy(t) || edit_.active) return false;
  int at = -1;
  const bool none = focus_.kind == Hot::None && keyPath_.empty();
  for (size_t i = 0; i < barRows_.size(); i++)
    if (none ? barRows_[i].id.kind == Hot::Tab && barRows_[i].tab == selected_ : barRows_[i].id == focus_) at = int(i);
  if (at < 0 || (!block && barRows_[at].id.kind != Hot::Tab)) return false;
  const HotId moving = barRows_[at].id;
  const Tab tab = barRows_[at].tab;
  const std::wstring own = barBlocks_[barRows_[at].block].id;
  const std::wstring group = block ? L"blocks" : own, id = block ? own : barId(barRows_[at].tab);
  const auto ids = orderedIds(group);
  const auto boxes = itemBoxes(group);
  const int start = int(std::find(ids.begin(), ids.end(), id) - ids.begin()), to = start + delta;
  if (start >= int(ids.size()) || boxes.size() != ids.size()) return false;
  barMotion_.clear();
  dirty_ = true;
  if (to < 0 || to >= int(ids.size())) {
    if (gCalm) return true;
    BarMotion& m = barMotion_[motionKey(block, id)];
    m.leanAt = t;
    m.lean = delta * 4.f;
    return true;
  }
  const auto order = bar_order::moved(ids, start, to);
  applyOrder(group, order);
  for (auto& r : barRows_)
    if (moving.kind == Hot::Tab ? r.tab == tab && r.id.kind == Hot::Tab : r.id.kind == moving.kind) revealBar(r.id);
  if (gCalm) return true;
  const auto after = itemBoxes(group);
  for (size_t i = 0; i < ids.size(); i++) {
    const int now = int(std::find(order.begin(), order.end(), ids[i]) - order.begin());
    const float dy = boxes[i].y - after[now].y;
    if (std::fabs(dy) >= 0.5f) barMotion_[motionKey(block, ids[i])].shift.play(dy, 0, 0.38, kSpring);
  }
  barMotion_[motionKey(block, id)].wobbleAt = t;
  settleUntil_ = t + 0.6;
  return true;
}
