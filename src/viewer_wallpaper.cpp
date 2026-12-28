// The wallpaper's frame in the viewer (viewer.h, Wall): «Establecer como fondo de pantalla» opens
// it, from the toolbar, the photo's menu or the library's. A still frame in the shape of the screen
// the viewer is on shows the photo as Windows will: at first whole, with the bands Windows leaves
// beside it in the desktop's color («Toda la foto»); touched (dragged, zoomed, or «Rellenar
// pantalla»), filling the frame, moved and zoomed as anywhere in the viewer but never leaving any
// of it uncovered. Only the photo's place changes on screen: it is read from its file once, on a
// worker, when it is set (actions::setWallpaperPart).
#include "viewer.h"

#include "actions.h"
#include "cursors.h"
#include "viewer_look.h"

namespace {

constexpr float kWallRoom = 32;      // around the frame, inside the stage
constexpr float kWallShade = 0.55f;  // the black over what lies outside the frame

Bubble wallBubble(Act act, int index, const char* icon, const wchar_t* tip) {
  Bubble b;
  b.act = act;
  b.index = index;
  b.icon = icon;
  b.tip = tip;
  return b;
}

Bubble wallPill(Act act, int index, const char* icon, const wchar_t* text) {
  Bubble b = wallBubble(act, index, icon, L"");
  b.pill = true;
  b.text = text;
  b.textSize = 12;
  b.iconSize = 15;
  return b;
}

}  // namespace

bool Viewer::canWallpaper() const {
  return loaded_ && photo_ && !video_ && error_.empty() && !closing_ && !mini_ && actions::wallpaperable(current_.ext);
}

void Viewer::startWallpaper() {
  if (wall_.on || closing_) return;
  // The editor lets go first, asking about what it has unsaved.
  if (editor_) {
    leaveEditing([this] { startWallpaper(); });
    return;
  }
  if (!canWallpaper()) return;
  leaveCompare();
  land();
  stopMotion();
  if (menu_.isOpen()) menu_.close();
  if (playing_) toggleSlideshow();
  showOrder_ = showInfo_ = false;
  // The concentrated mode hides every control: the frame's bar has to show.
  alone_ = false;
  cinema_.go(onBlack() ? 1 : 0, 0.3, kEase);
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi);
  const double w = mi.rcMonitor.right - mi.rcMonitor.left, h = mi.rcMonitor.bottom - mi.rcMonitor.top;
  wall_ = Wall{};
  wall_.on = true;
  wall_.turnedBefore = rotation_;
  if (w > 0 && h > 0) wall_.shape = w / h;
  wall_.in.play(0, 1, 0.25, kEase);  // as the editor's crop frame comes
  fit();
  buildWallBubbles();
  bubblesIn();
  wake();
}

void Viewer::leaveWallpaper() {
  if (!wall_.on) return;
  stopMotion();
  rotation_ = wall_.turnedBefore;  // (a turn in the frame is the wallpaper's, not the viewer's)
  wall_ = Wall{};
  hideTip();
  fit();  // back to the middle of the whole window
  buildBubbles();
  bubblesIn();
  updateControls();
  setCursor();
  dirty_ = true;
}

void Viewer::setWallpaperNow() {
  if (!wall_.on) return;
  // The part is the one the frame comes to rest on, however soon Enter was pressed.
  dropDrag();
  settle();
  const int turn = ((rotation_ / 90) % 4 + 4) % 4;
  actions::WallPart part = wall_.fill ? framedPart() : actions::WallPart{};
  part.turn = turn;
  const bool fill = wall_.fill;
  const std::wstring path = current_.path;
  leaveWallpaper();
  notify(say::settingWallpaper(), NoticeKind::Busy);
  // The whole photo as it is goes to Windows as it is; a part (or the photo turned) is cut out.
  if (!fill && turn == 0 && !GetEnvironmentVariableW(L"CHRONO2_WALLPAPER_TO", nullptr, 0))
    actions::setWallpaper(hwnd_, path);
  else
    actions::setWallpaperPart(hwnd_, path, part, !fill);
  wake();
}

// The part of the photo the frame shows, as shares of its upright box, kept covering the frame. (The
// photo is still by then.)
actions::WallPart Viewer::framedPart() const {
  actions::WallPart part;
  const RectF f = wallFrame(), st = stage();
  const float s = std::max(target_, fitScale());
  const float w = (swapped() ? baseH() : baseW()) * s, h = (swapped() ? baseW() : baseH()) * s;
  const float lx = std::max(0.f, (w - f.w) / 2), ly = std::max(0.f, (h - f.h) / 2);
  const float px = std::clamp(pos_.x, -lx, lx), py = std::clamp(pos_.y, -ly, ly);
  const float left = st.cx() + px - w / 2, top = st.cy() + py - h / 2;
  part.w = std::min(1.0, double(f.w) / w);
  part.h = std::min(1.0, double(f.h) / h);
  part.x = std::clamp(double(f.x - left) / w, 0.0, 1 - part.w);
  part.y = std::clamp(double(f.y - top) / h, 0.0, 1 - part.h);
  return part;
}

// «Rellenar pantalla» or «Toda la foto»: the photo goes back to the middle, filling the frame or whole.
void Viewer::wallMode(bool fill) {
  wall_.fill = fill;
  stopMotion();
  fit();
  wake();
}

// R and Mayús+R (and the bar's button) turn the photo, back to the middle of the frame.
void Viewer::turnWall(int direction) {
  stopMotion();
  rotation_ += direction > 0 ? 90 : -90;
  fit(true);
  dirty_ = true;
  wake();
}

// The toolbar gives way to the frame's own: the two ways the photo fills the screen, the turn,
// then Cancelar and the orb that sets it.
void Viewer::buildWallBubbles() {
  hovered_ = pressed_ = nullptr;
  focus_ = -1;
  hideTip();
  bubbles_ = {wallPill(Act::WallFill, 0, "scan", say::fillScreen()),
              wallPill(Act::WallWhole, 1, "image", say::wholePhoto()),
              wallBubble(Act::WallTurn, 2, "rotate_cw", say::turnTip()),
              wallBubble(Act::WallCancel, 3, "x", say::cancelTip()),
              wallPill(Act::WallSet, 4, "monitor", say::setIt())};
  // A pill fits its icon and its label, 6 px apart, with its padding either side.
  for (auto& b : bubbles_) {
    if (!b.pill) continue;
    b.h = 34;
    b.w = 2 * 15 + gfx_.textWidth(b.text, b.textSize, Weight::Semibold) + b.iconSize + 6;
  }
  Bubble& orb = bubbles_[4];
  orb.orb = true;
  orb.h = 44;
  orb.textSize = 13;
  orb.iconSize = 17;
  orb.w = 2 * 20 + gfx_.textWidth(orb.text, orb.textSize, Weight::Semibold) + orb.iconSize + 6;
  bubbles_[3].iconSize = 17;
}

// The screen's shape, as large as fits in the stage with room around it, in its middle (so the
// photo centered on the stage is centered in it).
RectF Viewer::wallFrame() const {
  const RectF st = stage();
  const float aw = std::max(1.f, st.w - 2 * kWallRoom), ah = std::max(1.f, st.h - 2 * kWallRoom);
  const float shape = float(wall_.shape);
  const float w = std::min(aw, ah * shape), h = w / shape;
  const float s = gfx_.scale();
  auto snap = [s](float v) { return std::round(v * s) / s; };
  const float x = snap(st.cx() - w / 2), y = snap(st.cy() - h / 2);
  return {x, y, snap(st.cx() + w / 2) - x, snap(st.cy() + h / 2) - y};
}

void Viewer::layoutWall() {
  for (auto& b : bubbles_) {
    if (b.act == Act::WallFill) b.selected = wall_.fill;
    if (b.act == Act::WallWhole) b.selected = !wall_.fill;
  }
  wall_.frame = wallFrame();
}

// A press in the frame or on the photo moves it (filling the frame from then on); anywhere else
// it does nothing, and never closes the viewer.
bool Viewer::wallDown(float x, float y) {
  if (!wall_.on) return false;
  if (overPanel(x, y) || spotAt(x, y)) return false;
  if (!wall_.frame.contains(x, y) && !(wall_.fill && overPhoto(x, y))) return true;
  if (!wall_.fill) {
    // The photo grows to fill the frame around the press, while it is held.
    wall_.fill = true;
    anchor_ = {x - stage().cx(), y - stage().cy()};
    target_ = fitScale();
    fitted_ = false;
  }
  return false;
}

// Escape cancels, Enter sets it (or presses the bar's button the keys are on); the keys that would
// move the photo or go to another one do nothing while the frame is out.
bool Viewer::wallKey(WPARAM vk, bool repeat) {
  if (!wall_.on) return false;
  switch (vk) {
    case VK_ESCAPE:
      if (!repeat) leaveWallpaper();
      return true;
    case VK_RETURN:
      if (repeat) return true;
      if (focus_ >= 0 && focus_ < int(bubbles_.size())) activate(bubbles_[focus_].act);
      else setWallpaperNow();
      return true;
    case VK_TAB:
    case VK_F11: return false;
  }
  return true;
}

// The hand over what a press moves, or null to leave it to the rest.
HCURSOR Viewer::wallCursor() const {
  if (!wall_.on || drag_ || hovered_ || overPanel(mouseX_, mouseY_)) return nullptr;
  if (wall_.frame.contains(mouseX_, mouseY_) || (wall_.fill && overPhoto(mouseX_, mouseY_)))
    return pointerFor(Pointer::Hand, hwnd_);
  return pointerFor(Pointer::Normal, hwnd_);
}

// Under the photo, the frame in the desktop's own color: the bands Windows leaves beside a whole
// photo of another shape.
void Viewer::drawWallUnder(double t) {
  if (!wall_.on || !loaded_ || !photo_) return;
  auto* dc = gfx_.dc();
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
  const COLORREF c = GetSysColor(COLOR_DESKTOP);
  const float in = clamp01(float(wall_.in.value(t)));
  dc->FillRectangle(wall_.frame.d2d(), gfx_.solid(rgba(GetRValue(c), GetGValue(c), GetBValue(c), in)));
}

// Over it, everything outside the frame darker, and the frame's edge.
void Viewer::drawWall(double t) {
  if (!wall_.on || !loaded_ || !photo_) return;
  auto* dc = gfx_.dc();
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
  const float in = clamp01(float(wall_.in.value(t)));
  const RectF& f = wall_.frame;
  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  auto fill = [&](float x0, float y0, float x1, float y1) {
    if (x1 > x0 && y1 > y0) dc->FillRectangle(D2D1::RectF(x0, y0, x1, y1), gfx_.solid(rgba(0, 0, 0, kWallShade * in)));
  };
  fill(0, 0, W, f.y);
  fill(0, f.bottom(), W, H);
  fill(0, f.y, f.x, f.bottom());
  fill(f.right(), f.y, W, f.bottom());
  auto outline = [&](const RectF& r, D2D1_COLOR_F c) {
    dc->DrawRectangle(D2D1::RectF(r.x + .5f, r.y + .5f, r.right() - .5f, r.bottom() - .5f),
                      gfx_.solid(withAlpha(c, in)), 1);
  };
  outline({f.x - 1, f.y - 1, f.w + 2, f.h + 2}, rgba(0, 0, 0, .3f));
  outline(f, rgba(255, 255, 255, .9f));
}
