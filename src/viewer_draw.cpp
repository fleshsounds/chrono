// The viewer's drawing: the darkened desktop, the photo, and the glass chrome (the toolbar's
// bubbles, the close button and its corner glow, the panels, the tooltip). Colors and sizes follow
// Chrono 1's viewer.css.
#include "viewer.h"

#include "measure.h"
#include "store.h"
#include "viewer_edit.h"
#include "viewer_look.h"

#include <ctime>

namespace {

// A photo's toolbar: where the orb is, and the button that trades places with it (Editar or the
// slideshow); the zoom value's pill is at least this wide.
constexpr int kOrb = 6, kOrbPartner = 8;
constexpr float kZoomPillMin = 62;
constexpr double kHeldMost = 15;  // seconds the viewer waits for the photo with nothing on screen
// Seconds before a photo, or a video that waits, shows the spinner; and its turn.
constexpr double kPhotoSpinnerAfter = 0.25, kVideoSpinnerAfter = 0.3, kSpinTurn = 0.8;

std::wstring decimal(double v) {  // at most one decimal
  const double r = std::round(v * 10) / 10;
  if (std::fabs(r - std::round(r)) < 1e-9) return thousands(uint64_t(std::llround(r)));
  wchar_t buf[32];
  swprintf_s(buf, L"%.1f", r);
  std::wstring s = buf;
  for (auto& c : s)
    if (c == L'.') c = say::decimalMark()[0];
  return s;
}

const say::Text kMonths[] = {say::january, say::february, say::march,     say::april,   say::may,      say::june,
                             say::july,    say::august,   say::september, say::october, say::november, say::december};

std::wstring formatDay(int year, int month, int day) {
  const std::wstring d = std::to_wstring(day), m = kMonths[(month - 1) % 12](), y = std::to_wstring(year);
  return say::language == Language::Spanish ? d + L" de " + m + L" de " + y : m + L" " + d + L", " + y;
}

std::wstring formatDate(int64_t seconds) {
  const time_t t = time_t(seconds);
  tm local{};
  if (localtime_s(&local, &t)) return L"";
  return formatDay(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
}

// EXIF dates have no time zone: "2024:05:01 14:32:10" is the camera's local time.
std::wstring formatTaken(const std::wstring& raw) {
  int y, mo, d, h, mi;
  if (swscanf_s(raw.c_str(), L"%4d:%2d:%2d %2d:%2d", &y, &mo, &d, &h, &mi) != 5 || y == 0 || mo < 1 ||
      mo > 12)
    return L"";
  wchar_t buf[16];
  if (say::language == Language::Spanish) swprintf_s(buf, L"%02d:%02d", h, mi);
  else swprintf_s(buf, L"%d:%02d %s", h % 12 ? h % 12 : 12, mi, h < 12 ? L"AM" : L"PM");
  return formatDay(y, mo, d) + L", " + buf;
}

// Many cameras repeat the brand in the model ("Canon" + "Canon EOS R6").
std::wstring cameraName(const Camera& c) {
  if (c.make.empty() || c.model.empty()) return c.model.empty() ? c.make : c.model;
  std::wstring brand = lower(c.make.substr(0, c.make.find(L' ')));
  return lower(c.model).rfind(brand, 0) == 0 ? c.model : c.make + L" " + c.model;
}

std::wstring formatExposure(const Camera& c) {
  std::vector<std::wstring> parts;
  if (c.aperture > 0) parts.push_back(L"f/" + decimal(c.aperture));
  if (c.exposure > 0) {
    const double fraction = 1 / c.exposure;
    if (c.exposure < 1 && std::fabs(fraction - std::round(fraction)) < 0.05)
      parts.push_back(L"1/" + std::to_wstring(std::llround(fraction)) + L" s");
    else
      parts.push_back(decimal(c.exposure) + L" s");
  }
  if (c.iso > 0) parts.push_back(L"ISO " + std::to_wstring(c.iso));
  if (c.focal > 0) parts.push_back(decimal(c.focal) + L" mm");
  std::wstring s;
  for (size_t i = 0; i < parts.size(); i++) s += (i ? L" · " : L"") + parts[i];
  return s;
}

// The parts that say something, with " · " between them.
std::wstring joined(std::initializer_list<std::wstring> parts) {
  std::wstring s;
  for (auto& p : parts)
    if (!p.empty()) s += (s.empty() ? L"" : L" · ") + p;
  return s;
}

std::wstring upper(std::wstring s) {
  for (auto& c : s) c = (wchar_t)towupper(c);
  return s;
}

// A spinner's lit part: the arc of a ring, clockwise from one point to the other.
ComPtr<ID2D1PathGeometry> ringArc(ID2D1Factory* factory, D2D1_POINT_2F from, D2D1_POINT_2F to, float radius) {
  ComPtr<ID2D1PathGeometry> arc;
  factory->CreatePathGeometry(&arc);
  ComPtr<ID2D1GeometrySink> sink;
  arc->Open(&sink);
  sink->BeginFigure(from, D2D1_FIGURE_BEGIN_HOLLOW);
  sink->AddArc(D2D1::ArcSegment(to, D2D1::SizeF(radius, radius), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
  sink->EndFigure(D2D1_FIGURE_END_OPEN);
  sink->Close();
  return arc;
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// The toolbar, laid out as Chrono 1's: zoom and framing on the left,
// ‹ the orb › in the middle, then the turns, the slideshow with full screen, and Información with
// Ajustes. The orb is Editar; for a GIF, an SVG or a photo that moves, which the editor doesn't take,
// it is the slideshow and Editar sits off in the slideshow's place: the bar keeps its shape.

void Viewer::buildBubbles() {
  hovered_ = pressed_ = nullptr;
  focus_ = -1;
  barVideo_ = video_;
  if (video_) {
    buildVideoBubbles();
    return;
  }
  const BubbleDef defs[] = {
      // Zoom and the turns on the left, ‹ the orb › in the middle, then the slideshow with the
      // order and, last as in a video's bar, full screen and Información. The percentage is a
      // button: it goes between fitting and the real size (0, 1 and C stay as keys).
      {Act::ZoomOut, "minus", 18, say::zoomOutTip(), 0},
      {Act::ZoomValue, nullptr, 0, say::realSizeTip(), 1},
      {Act::ZoomIn, "plus", 18, say::zoomInTip(), 2},
      {Act::RotateLeft, "rotate_ccw", 17, say::turnLeftTip(), 3},
      {Act::RotateRight, "rotate_cw", 17, say::turnRightTip(), 4},
      {Act::Prev, "chevron_left", 22, say::previousPictureTip(), 5},
      {Act::Slideshow, "play", 22, say::slideshowTip(), kOrb},
      {Act::Next, "chevron_right", 22, say::nextPictureTip(), 7},
      {Act::Edit, "pencil", 17, say::editTip(), kOrbPartner},
      {Act::Versus, "square_split_horizontal", 17, say::compareTip(), 9},
      {Act::Wallpaper, "wallpaper", 17, say::setWallpaper(), 10},
      {Act::Settings, "arrow_down_up", 17, say::sortBy(), 11},
      {Act::Fullscreen, "maximize", 16, say::fullScreenTip(), 12},
      {Act::Info, "info", 17, say::informationTip(), 13},
  };
  bubbles_.clear();
  for (auto& d : defs) {
    Bubble b = toolbarBubble(d);
    if (d.act == Act::Slideshow) b.orb = true, b.w = b.h = kOrbSide;
    if (d.act == Act::ZoomValue) b.pill = true, b.w = kZoomPillMin;
    bubbles_.push_back(b);
  }
  orbKind_ = -1;
  dressOrb();
  buildCloseBubble();
}

Bubble Viewer::toolbarBubble(const BubbleDef& d) {
  Bubble b;
  b.act = d.act;
  b.index = d.index;
  b.icon = d.icon;
  b.iconSize = d.iconSize;
  b.tip = d.tip;
  if (d.act == Act::Prev || d.act == Act::Next) b.w = b.h = kBigBubbleSide;
  return b;
}

void Viewer::buildCloseBubble() {
  close_ = Bubble{};
  close_.act = Act::Close;
  close_.icon = "x";
  close_.iconSize = 17;
  close_.tip = say::closeTip();
}

void Viewer::dressOrb() {
  const int kind = editKind();
  if (barVideo_ || wall_.on || kind == orbKind_) return;
  const bool built = orbKind_ < 0;
  orbKind_ = kind;
  Bubble &orb = bubbles_[kOrb], &other = bubbles_[kOrbPartner];
  orb.act = kind ? Act::Edit : Act::Slideshow;
  other.act = kind ? Act::Slideshow : Act::Edit;
  for (Bubble* b : {&orb, &other}) {
    b->icon = b->act == Act::Edit ? "pencil" : "play";
    b->filledIcon = b == &orb && b->act == Act::Slideshow;
    b->tip = say::editTip();
    b->selected = b->disabled = false;
    if (!built && !held_) b->in.play(0, 1, 0.5, kSpring, b->index * 0.022 + 0.08);  // the other button comes in (bub-in)
  }
}

void Viewer::settleBubble(Bubble& b, bool focused) {
  // Pressed squishes, the keyboard's focus grows it, the mouse lifts it.
  const bool pressed = pressed_ == &b, hovered = hovered_ == &b;
  float ty = 0, sc = 1;
  if (!b.disabled) {
    if (pressed) sc = 0.88f;
    else if (focused) sc = 1.1f;
    else if (hovered) ty = -2, sc = 1.07f;
  }
  b.ty.go(ty, 0.35, kSpring);
  b.sc.go(sc, 0.35, kSpring);
  b.sel.go(b.selected ? 1 : 0, 0.16, kCssEase);
  b.focus.go(focused ? 1 : 0, 0.2, kCssEase);
}

void Viewer::layout() {
  dressOrb();
  updateBubbles();
  placeBubbles();
  if (barVideo_) layoutVideo();
  if (editor_) layoutEdit();
  if (wall_.on) layoutWall();
  settleBubbles();
  layoutPanels();
}

// Each bubble's icon, tooltip and state, from what the viewer shows.
void Viewer::updateBubbles() {
  const double t = now();
  const bool few = files_.size() < 2;
  const int zoomPercent = int(std::lround(scale_ * 100));
  for (auto& b : bubbles_) {
    switch (b.act) {
      case Act::Prev:
      case Act::Next: b.disabled = few; break;
      case Act::Mute:
        b.icon = player_.muted || player_.volume == 0 ? "volume_x" : player_.volume < 0.5 ? "volume_1" : "volume_2";
        b.tip = player_.muted ? say::unmuteTip() : say::muteTip();
        break;
      case Act::Play: {
        // It pops as it changes (icon-pop).
        const char* icon = player_.playing ? "pause" : player_.ended ? "rotate_ccw" : "play";
        if (b.selected != player_.playing) b.iconPop.play(0, 1, 0.4, kSpring), breatheStart_ = t;
        b.selected = player_.playing;
        b.icon = icon;
        b.filledIcon = player_.playing || !player_.ended;
        b.tip = player_.playing ? say::pauseTip() : player_.ended ? say::playAgain() : say::playTip();
        break;
      }
      case Act::Slideshow:
        b.disabled = few || editor_ != nullptr;
        b.selected = playing_;
        b.icon = playing_ ? "pause" : "play";
        b.tip = playing_ ? say::pauseTip() : say::slideshowTip();
        break;
      case Act::Edit:
        b.selected = editor_ != nullptr;
        b.disabled = !editor_ && !canEdit();
        b.tip = editor_ ? say::leaveEditorTip() : say::editTip();
        break;
      case Act::Versus:
        b.selected = versus_.on;
        b.disabled = !versus_.on && (few || editor_ != nullptr);
        b.tip = versus_.on ? say::stopComparingTip() : say::compareTip();
        break;
      case Act::Wallpaper: b.disabled = editor_ != nullptr || !canWallpaper(); break;
      case Act::Info: b.selected = showInfo_; break;
      case Act::Settings: b.selected = showOrder_ && !subtitlePanel_; break;
      case Act::Subtitles: b.selected = showOrder_ && subtitlePanel_; break;
      case Act::Fullscreen: b.icon = fullscreen_ ? "minimize" : "maximize"; break;
      case Act::Mini:
        b.selected = mini_;
        b.tip = mini_ ? say::backToViewerTip() : say::miniPlayerTip();
        break;
      case Act::ZoomValue: {
        b.text = std::to_wstring(zoomPercent);
        b.tip = fitted_ ? say::realSizeTip() : say::fitTip();
        const float tw = gfx_.textWidth(b.text, 12, Weight::Semibold, true) + 1 +
                         gfx_.textWidth(L"%", 12, Weight::Semibold);
        b.w = std::max(kZoomPillMin, std::ceil(tw) + 24);
        break;
      }
      default: break;
    }
  }
}

// The toolbar's row and the close button; the mini player keeps only the orb and the way back.
void Viewer::placeBubbles() {
  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  // Groups of bubbles, 14 px apart; 6 px between the bubbles of a group.
  static const int photoGroups[] = {3, 2, 3, 4, 2}, videoGroups[] = {1, 3, 5}, wallGroups[] = {2, 1, 2};
  const int* groups = wall_.on ? wallGroups : barVideo_ ? videoGroups : photoGroups;
  const int count = wall_.on ? 3 : barVideo_ ? 3 : 5;
  // A video's volume rail goes with its first button.
  const float volume = barVideo_ ? 6 + 76.f : 0;
  float total = 0;
  size_t k = 0;
  for (int g = 0; g < count; g++) {
    if (g) total += 14;
    for (int j = 0; j < groups[g]; j++, k++) total += bubbles_[k].w + (j ? 6 : 0);
  }
  total += volume;
  const float rowH = kOrbSide, rowY = H - 18 - rowH;
  float x = std::round((W - total) / 2);
  k = 0;
  for (int g = 0; g < count; g++) {
    if (g) x += 14 + (g == 1 ? volume : 0);
    for (int j = 0; j < groups[g]; j++, k++) {
      Bubble& b = bubbles_[k];
      if (j) x += 6;
      b.rect = {x, rowY + (rowH - b.h) / 2, b.w, b.h};
      x += b.w;
    }
  }
  toolbar_ = {std::round((W - total) / 2), rowY, total, rowH};
  close_.w = close_.h = mini_ ? 28.f : kBubbleSide;
  close_.rect = {W - (mini_ ? 6 : 14) - close_.w, mini_ ? 6.f : 12.f, close_.w, close_.h};
  if (wall_.on) close_.rect = {};  // the wallpaper's frame has Cancelar, and no second cross
  if (mini_) {
    // .mini: only the orb and the way back, smaller, under the seek bar.
    toolbar_ = {std::round((W - 78) / 2), H - 8 - 40, 78, 40};
    for (auto& b : bubbles_)
      b.rect = b.act == Act::Play   ? RectF{toolbar_.x, toolbar_.y, 40, 40}
               : b.act == Act::Mini ? RectF{toolbar_.x + 46, toolbar_.y + 4, 32, 32}
                                    : RectF{};
  }
}

// Each bubble's motion: the keys' focus, the mouse, pressed.
void Viewer::settleBubbles() {
  for (size_t i = 0; i <= bubbles_.size(); i++) {
    Bubble& b = i < bubbles_.size() ? bubbles_[i] : close_;
    const bool focused = focus_ == int(i);
    if (b.act == Act::Close) settleClose(b, focused);
    else settleBubble(b, focused);
  }
}

void Viewer::settleClose(Bubble& b, bool focused) {
  // Hover turns it a quarter and reddens it; pressed it shrinks too.
  const bool pressed = pressed_ == &b, hovered = hovered_ == &b;
  b.ty.go(hovered || pressed ? 90 : 0, 0.45, kSpring);
  b.sc.go(pressed ? 0.85f : focused ? 1.1f : 1, 0.45, kSpring);
  b.sel.go(hovered || pressed ? 1 : 0, 0.16, kCssEase);
  b.focus.go(focused ? 1 : 0, 0.2, kCssEase);
}

// The panels and what can be clicked in them.
void Viewer::layoutPanels() {
  spots_.clear();
  if (showOrder_) layoutPanel(panelMiddle(), (barVideo_ ? seekBar_.y : toolbar_.y) - 10);
  if (showInfo_) {
    // Laid out in drawInfo (the text decides its height); its spots come from the last frame.
    for (auto& s : infoSpots_) spots_.push_back(s);
  }
}

// ---------------------------------------------------------------------------------------------
// The frame

void Viewer::render() {
  if (!IsWindow(hwnd_)) return;
  FramePhases& phases = framePhases();
  phases.start();
  const double t = now();
  tick();
  pieceFrame_++;
  syncGiant(sharp_, loaded_ ? photo_.get() : nullptr);
  syncReel(strip_, loaded_ ? photo_ : nullptr, gifStart_);
  syncCompare();
  if (!gfx_.lost()) {
    takePieces(sharp_);
    takePieces(sharpB_);
  }
  // The pointer that waits turns: its next picture, while the mouse is here.
  if (!gCalm && ((noticeShown_ && noticeKind_ == NoticeKind::Busy) || (editor_ && editor_->saving))) {
    POINT at;
    if (GetCursorPos(&at) && WindowFromPoint(at) == hwnd_) setCursor();
  }
  stepWhatIsDue(t);
  if (closing_ && finishClosing(t)) return;
  layout();
  if (editor_ && !gfx_.lost()) paintEdit();
  if (!gfx_.beginFrame()) {
    startOver();
    return;
  }
  phases.end("viewer layout", gfx_);
  gfx_.beginScene();
  drawScene(t);
  phases.end("viewer scene", gfx_);
  if (dialog_.kind != DialogKind::None) drawUnderDialog(t);
  else drawOverScene(t);
  drawMenu(t);
  drawZones();
  phases.end("viewer chrome", gfx_);
  if (!gfx_.endFrame()) startOver();
  phases.end("viewer end", gfx_);
  phases.frameDone();
  dirty_ = false;
}

// What waits for its moment: the move between the library and the viewer, the editor or the
// wallpaper's frame once the photo has landed, and what comes after a video that ended.
void Viewer::stepWhatIsDue(double t) {
  if (arriveAt_ > 0 && t >= arriveAt_) {
    arriveAt_ = 0;
    if (onArrived) onArrived();
  }
  if (editSoon_ && landed()) {
    editSoon_ = false;
    if (canEdit()) startEditing();
  }
  if (wallSoon_ && landed()) {
    wallSoon_ = false;
    startWallpaper();
  }
  if (held_ && t - heldSince_ > kHeldMost) showWithoutCard();
  if (ended_ && !closing_ && !heldTrack_ && !menu_.isOpen() && dialog_.kind == DialogKind::None) moveOn();
  if (flight_.active) stepFlight(t);
}

// The photo is on show and the move from its card is over.
bool Viewer::landed() const { return loaded_ && !held_ && !entering_ && !flight_.active && arriveAt_ == 0; }

// Closing, the window goes once faded, landed on its card, or let go. True when it is gone.
bool Viewer::finishClosing(double t) {
  const bool done = leave_ == Leave::Fade ? !fade_.active(t)
                    : leave_ == Leave::Fly ? !flight_.active
                                           : !letGo_.active(t);
  if (leave_ == Leave::Fade) gfx_.setOpacity(float(fade_.value(t)));
  if (done) DestroyWindow(hwnd_);
  return done;
}

// Under a dialog everything (the bubbles too) blurs a little and darkens (.modal-backdrop: 22 %
// black, blur(3px)), fading in.
void Viewer::drawUnderDialog(double t) {
  gfx_.blurScene();
  drawChrome(t);
  drawNotice(t);
  gfx_.endScene(true, 3, 1);
  auto* dc = gfx_.dc();
  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  const float fade = gCalm ? 1.f : clamp01((t - dialog_.in.start) / 0.2);
  ID2D1BitmapBrush1* blurred = gfx_.backdrop();
  blurred->SetOpacity(fade);
  dc->FillRectangle(D2D1::RectF(0, 0, W, H), blurred);
  blurred->SetOpacity(1);
  dc->FillRectangle(D2D1::RectF(0, 0, W, H), gfx_.solid(rgba(0, 0, 0, 0.22f * fade)));
  drawDialog(t);
}

// The chrome over the scene: held until the photo flies, and fading as the viewer closes.
void Viewer::drawOverScene(double t) {
  gfx_.endScene(true);
  framePhases().end("viewer blur", gfx_);
  const float chrome = held_ ? 0.f : closing_ ? clamp01(chromeOut_.value(t)) : 1.f;
  if (chrome <= 0.003f) return;
  auto* dc = gfx_.dc();
  if (chrome < 1)
    dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                         D2D1::IdentityMatrix(), chrome),
                  nullptr);
  drawChrome(t);
  drawNotice(t);
  if (chrome < 1) dc->PopLayer();
}

// The graphics card was reset (a driver update, the PC waking up): everything on it is made again,
// and the photo read again (or the edit drawn again from its pixels).
void Viewer::startOver() {
  if (!gfx_.restart()) return;
  cache_.clear();
  previews_.clear();
  for (Sharp* s : {&sharp_, &sharpB_}) {
    s->pieces.clear();
    s->in.clear();
    if (s->giant) s->giant->forget();
  }
  strip_.clear();
  stripB_.clear();
  versus_.photo.reset();
  if (editor_ && editor_->ready) {
    loseEdit();
    return;
  }
  photo_.reset();
  keepPlace();
  player_.deviceLost();
  if (!files_.empty()) load(entrance_);
}

void Viewer::drawScene(double t) {
  auto* dc = gfx_.dc();
  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
  // On black for the concentrated mode (or when Ajustes hides the desktop), and the darkening
  // over the desktop (65 % unless Ajustes says otherwise) that fades in as the viewer opens.
  const float cinema = cinemaNow(t);
  if (cinema > 0) dc->FillRectangle(D2D1::RectF(0, 0, W, H), gfx_.solid(rgba(0, 0, 0, cinema)));
  const float scrim = scrimNow(t);
  const float dim = settings_.dim * scrim;
  dc->FillRectangle(D2D1::RectF(0, 0, W, H), gfx_.solid(rgba(0, 0, 0, dim)));
  // Its last row is fully dark (a library next to an auto-hidden taskbar leaves it white).
  dc->FillRectangle(D2D1::RectF(0, H - 1, W, H), gfx_.solid(rgba(0, 0, 0, scrim)));
  if (editor_) {
    // Beside the editor's controls, never under them (.image-stage).
    dc->PushAxisAlignedClip(stage().d2d(), D2D1_ANTIALIAS_MODE_ALIASED);
    if (editor_->ready) drawEdit(t);
    else drawPhoto(t);
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
    dc->PopAxisAlignedClip();
    drawCrop(t);
  } else {
    drawWallUnder(t);
    drawPhoto(t);
    if (versus_.on) drawCompareLine(t);
    drawWall(t);
  }
  if (video_ && loaded_) drawSubtitles(t);
  // Most of a video's waits (a seek) are shorter than this; a photo that comes within a quarter of
  // a second shows no spinner on its way.
  const bool waits = video_ && loaded_ && player_.waitingSince > 0 && t - player_.waitingSince > kVideoSpinnerAfter;
  const bool slow = !loaded_ && (video_ || t - waitSince_ > kPhotoSpinnerAfter);
  if ((slow || waits) && error_.empty() && !held_) drawSpinner(t);
}

void Viewer::drawSpinner(double t) {
  auto* dc = gfx_.dc();
  const float cx = stage().cx(), cy = stage().cy();
  const float turn = gCalm ? 0.f : float(std::fmod(t, kSpinTurn) / kSpinTurn * 360);
  dc->SetTransform(D2D1::Matrix3x2F::Rotation(turn, {cx, cy}));
  dc->DrawEllipse(D2D1::Ellipse({cx, cy}, 10, 10), gfx_.solid(rgba(255, 255, 255, 0.25f)), 2);
  // The top border of a round box: a quarter of the ring.
  const float a0 = 225 * 3.14159265f / 180, a1 = 315 * 3.14159265f / 180;
  const auto arc = ringArc(gfx_.factory(), {cx + 10 * std::cos(a0), cy + 10 * std::sin(a0)},
                           {cx + 10 * std::cos(a1), cy + 10 * std::sin(a1)}, 10);
  dc->DrawGeometry(arc.Get(), gfx_.solid(kWhite), 2);
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

// How the photo on show lies this frame: its box on screen, the entrance's or the flight's motion
// around it, and its stored rectangle (as large as it shows, turned and mirrored) in the box.
struct Viewer::PhotoPose {
  RectF box;
  D2D1::Matrix3x2F motion;
  float opacity = 1;
  bool entering = false;  // coming in or flying: drawn as a photo that moves
  float w = 0, h = 0;     // the stored rectangle, DIPs
  int turn = 0;
  bool mirror = false;

  // From the stored rectangle's top left corner to the screen. Mirroring flips around its middle.
  D2D1::Matrix3x2F world() const {
    return D2D1::Matrix3x2F::Translation(-w / 2, -h / 2) * D2D1::Matrix3x2F::Scale(mirror ? -1.f : 1.f, 1) *
           D2D1::Matrix3x2F::Rotation(float(turn)) * D2D1::Matrix3x2F::Translation(box.cx(), box.cy()) * motion;
  }
};

void Viewer::drawPhoto(double t) {
  if (!loaded_ || !photo_) return;
  auto* dc = gfx_.dc();
  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  PhotoPose pose = entrancePose(t);
  oversized_ = pose.box.w > W || pose.box.h > H;
  const bool flying = flight_.active || (closing_ && leave_ == Leave::LetGo);
  if (flying) pushFlight(t, pose);

  // Compared with another, it keeps to the left of the line.
  const bool versus = comparing() && !flying;
  const float line = versus ? compareLine() : W;
  if (versus) {
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
    dc->PushAxisAlignedClip(D2D1::RectF(-1, -1, line, H + 1), D2D1_ANTIALIAS_MODE_ALIASED);
  }

  layStored(pose);
  const int frame = photo_->frameAt((t - gifStart_) * 1000);
  ID2D1Bitmap1* bmp = photoBitmap(pose, frame);
  // (no frame of the video yet, or the graphics card was reset between two frames of an animation)
  if (!photo_->svg && !bmp) {
    if (versus) dc->PopAxisAlignedClip();
    if (flying) dc->PopLayer();
    return;
  }
  if (!oversized_ && !flying) drawPhotoShadow(t, pose, bmp);

  // Mostrar transparencia: a checkerboard behind the photo.
  if (checker_ && !photo_->video) drawChecker(pose.box, pose.motion, pose.opacity);

  dc->SetTransform(pose.world());
  if (photo_->svg) drawSvgPhoto(pose);
  else drawPhotoPixels(pose, bmp, frame, !flying && !closing_, line);
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
  if (versus) {
    dc->PopAxisAlignedClip();
    drawOther(pose.box, pose.motion, pose.opacity, t, pose.entering);
  }
  if (flying) dc->PopLayer();
}

// A new photo pops in; after a switch it slides in from the side it came from. The motion is
// around the stage's middle, so the photo's own zoom and pan are never touched.
Viewer::PhotoPose Viewer::entrancePose(double t) const {
  PhotoPose pose;
  pose.box = photoBox();
  const float e = float(enter_.value(t));
  float grow = 1, shift = 0;
  switch (entrance_) {
    case Entrance::Pop: pose.opacity = clamp01(e), grow = 0.94f + 0.06f * e; break;
    case Entrance::Next: pose.opacity = clamp01(0.4 + 0.6 * e), shift = 48 * (1 - e); break;
    case Entrance::Prev: pose.opacity = clamp01(0.4 + 0.6 * e), shift = -48 * (1 - e); break;
  }
  pose.motion = D2D1::Matrix3x2F::Scale(grow, grow, {stage().cx(), gfx_.heightDip() / 2}) *
                D2D1::Matrix3x2F::Translation(shift, 0);
  pose.entering = enter_.active(t);
  return pose;
}

// Flying from its card or back to it (or let go on its way in), the photo covers the flight's box,
// clipped to its round corners: the clip is pushed here, and popped once the photo is drawn.
void Viewer::pushFlight(double t, PhotoPose& pose) {
  const bool letting = closing_ && leave_ == Leave::LetGo;
  const RectF& box = pose.box;
  D2D1::Matrix3x2F letScale = D2D1::Matrix3x2F::Identity();
  float radius = 0;
  const RectF fb = letting ? letBox_ : flightBox(radius);
  const float cover = std::max(fb.w / box.w, fb.h / box.h);
  pose.motion = D2D1::Matrix3x2F::Translation(-box.cx(), -box.cy()) * D2D1::Matrix3x2F::Scale(cover, cover) *
                D2D1::Matrix3x2F::Translation(fb.cx(), fb.cy());
  pose.opacity = 1;
  if (letting) {
    const float q = float(letGo_.value(t));
    letScale = D2D1::Matrix3x2F::Scale(1 - 0.08f * q, 1 - 0.08f * q, {fb.cx(), fb.cy()});
    pose.motion = pose.motion * letScale;
    pose.opacity = 1 - q;
  }
  pose.entering = true;
  auto* dc = gfx_.dc();
  ComPtr<ID2D1RoundedRectangleGeometry> clip;
  gfx_.factory()->CreateRoundedRectangleGeometry(D2D1::RoundedRect(fb.d2d(), radius, radius), &clip);
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
  dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), clip.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                       letScale, 1),
                nullptr);
}

// The stored rectangle as large as it shows, turned as its EXIF and the viewer say.
void Viewer::layStored(PhotoPose& pose) const {
  const Orient o = orientOf(photo_->orientation);
  const float dipsPerPixel = scale_ / gfx_.scale();
  pose.w = photo_->svg ? photo_->svgW * scale_ : photo_->video ? baseW() * scale_ : photo_->pw * dipsPerPixel;
  pose.h = photo_->svg ? photo_->svgH * scale_ : photo_->ph * dipsPerPixel;
  pose.turn = o.degrees + rotation_;
  pose.mirror = o.mirror;
}

// What to draw the photo from: the video's frame (null while it has none), or the smallest copy
// still at least as large as it shows (none for an SVG).
ID2D1Bitmap1* Viewer::photoBitmap(PhotoPose& pose, int frame) {
  if (photo_->video) {
    videoTarget();
    ID2D1Bitmap1* bmp = player_.frame(gfx_);
    if (!bmp) return nullptr;
    // mpv may have made the turn, for its subtitles.
    pose.turn -= player_.frameTurn();
    if (player_.frameTurn() % 180) std::swap(pose.w, pose.h);
    return bmp;
  }
  if (photo_->svg) return nullptr;
  auto& levels = photo_->frames[frame];
  size_t level = 0;
  // (a giant photo's copy is smaller than the photo: its own scale on screen counts)
  const float shown = photo_->giant ? scale_ * photo_->pw / float(photo_->ow) : scale_;
  while (level + 1 < levels.size() && shown <= 1.f / float(1 << (level + 1)) + 1e-6f) level++;
  return bitmapOf(levels[level]);
}

// The drop shadow (none on a photo larger than the screen; deeper while held).
void Viewer::drawPhotoShadow(double t, const PhotoPose& pose, ID2D1Bitmap1* bmp) {
  auto* dc = gfx_.dc();
  const RectF& box = pose.box;
  const float lift = clamp01(lift_.value(t));
  if (photo_->video) {
    // .is-video: a plain box shadow, which holding it leaves alone.
    dc->SetTransform(pose.motion);
    if (!locked()) gfx_.rectShadow({box.x, box.y + 5, box.w, box.h}, 14, rgba(0, 0, 0, 0.45f), pose.opacity);
    return;
  }
  if (!photo_->alpha) {
    dc->SetTransform(pose.motion);
    for (int pass = 0; pass < 2; pass++) {
      const BoxShadow& s = pass ? kHeldShadow : kPhotoShadow;
      const float amount = (pass ? lift : 1 - lift) * pose.opacity;
      if (amount > 0.01f) gfx_.rectShadow({box.x + s.x, box.y + s.y, box.w, box.h}, s.blur, s.color, amount);
    }
    return;
  }
  // A see-through photo's shadow follows its shape (CSS drop-shadow).
  const ComPtr<ID2D1Image> shape = photoShape(pose, bmp);
  ComPtr<ID2D1Effect> fx;
  dc->CreateEffect(CLSID_D2D1Shadow, &fx);
  fx->SetInput(0, shape.Get());
  for (int pass = 0; pass < 2; pass++) {
    const BoxShadow& s = pass ? kHeldShadow : kPhotoShadow;
    const float amount = (pass ? lift : 1 - lift) * pose.opacity;
    if (amount <= 0.01f) continue;
    fx->SetValue(D2D1_SHADOW_PROP_BLUR_STANDARD_DEVIATION, s.blur / 2);
    fx->SetValue(D2D1_SHADOW_PROP_COLOR, D2D1::Vector4F(0, 0, 0, s.color.a * amount));
    // The offset stays down the screen whatever the turn.
    dc->SetTransform(pose.world() * D2D1::Matrix3x2F::Translation(s.x, s.y));
    dc->DrawImage(fx.Get());
  }
}

// The photo's shape in its stored rectangle, for its shadow: the SVG drawn apart, or the bitmap
// stretched over the rectangle.
ComPtr<ID2D1Image> Viewer::photoShape(const PhotoPose& pose, ID2D1Bitmap1* bmp) {
  auto* dc = gfx_.dc();
  ComPtr<ID2D1Image> shape;
  if (photo_->svg) {
    ComPtr<ID2D1CommandList> list;
    dc->CreateCommandList(&list);
    ComPtr<ID2D1Image> old;
    dc->GetTarget(&old);
    dc->SetTarget(list.Get());
    dc->SetTransform(D2D1::Matrix3x2F::Scale(scale_, scale_));
    dc->DrawSvgDocument(photo_->svg.Get());
    dc->SetTarget(old.Get());
    list->Close();
    shape = list;
  } else {
    ComPtr<ID2D1Effect> fit;
    dc->CreateEffect(CLSID_D2D12DAffineTransform, &fit);
    fit->SetInput(0, bmp);
    const auto size = bmp->GetPixelSize();
    fit->SetValue(D2D1_2DAFFINETRANSFORM_PROP_TRANSFORM_MATRIX,
                  D2D1::Matrix3x2F::Scale(pose.w / size.width, pose.h / size.height));
    fit->GetOutput(&shape);
  }
  return shape;
}

void Viewer::drawSvgPhoto(const PhotoPose& pose) {
  auto* dc = gfx_.dc();
  if (pose.opacity < 1)
    dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                         D2D1::IdentityMatrix(), pose.opacity),
                  nullptr);
  dc->SetTransform(D2D1::Matrix3x2F::Scale(scale_, scale_) * pose.world());
  dc->DrawSvgDocument(photo_->svg.Get());
  if (pose.opacity < 1) dc->PopLayer();
}

// The photo's pixels, in the transform of its stored rectangle, and a giant photo's pieces over
// them, between the window's left edge and `right` (`ask`: the pieces missing are asked for).
void Viewer::drawPhotoPixels(const PhotoPose& pose, ID2D1Bitmap1* bmp, int frame, bool ask, float right) {
  const D2D1_INTERPOLATION_MODE mode = photoMode(pose, bmp);
  if (mode == D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR && !photo_->video) bmp = bitmapOf(photo_->frames[frame][0]);
  gfx_.dc()->DrawBitmap(bmp, D2D1::RectF(0, 0, pose.w, pose.h), pose.opacity, mode);
  if (photo_->giant && sharp_.giant && sharp_.giant->levels())
    drawPieces(sharp_, *photo_, scale_, pose.world(), pose.w / photo_->pw, pose.opacity, ask, 0, right);
}

// In high quality, moving too (as long as the card keeps up); at exactly 100 % every pixel is
// copied as it is.
D2D1_INTERPOLATION_MODE Viewer::photoMode(const PhotoPose& pose, ID2D1Bitmap1* bmp) const {
  if (photo_->video) {
    // Its frames usually come in the very size it takes on screen.
    const bool still = !moving_ && !drag_ && !pose.entering;
    const D2D1_SIZE_U px = bmp->GetPixelSize();
    const bool exact = std::lround(pose.w * gfx_.scale()) == long(px.width) && std::lround(pose.h * gfx_.scale()) == long(px.height);
    return still && exact && rotation_ % 90 == 0 ? D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR : D2D1_INTERPOLATION_MODE_LINEAR;
  }
  return !pose.entering && std::fabs(scale_ - 1) < 1e-4f && (rotation_ % 90) == 0 && !photo_->preview && !photo_->giant
             ? D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR
         : late_ < kLateFrames ? D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC
                               : D2D1_INTERPOLATION_MODE_LINEAR;
}

// ---------------------------------------------------------------------------------------------
// A giant photo's pieces (giant.h)

constexpr size_t kPieces = 384;  // on the card at once: a 4K screen shows up to some 170

// The pieces follow their photo.
void Viewer::syncGiant(Sharp& s, const Photo* photo) {
  const bool need = photo && photo->giant && !photo->preview && photo->ok;
  if (s.giant && (!need || s.giant->path() != photo->path)) s.clear();
  if (need && !s.giant)
    s.giant = std::make_unique<Giant>(hwnd_, photo->path, photo->pw, photo->ph, std::max(photo->ow, photo->oh));
}

void Viewer::Strip::clear() {
  if (photo && photo->frames.size() > 1) photo->frames.pop_back();  // (its first frame stays)
  photo.reset();
  reel.reset();
}

// A long animation's next frame, once the one on show has had its time. None is left out: when they come
// late, each stays its own time all the same.
void Viewer::syncReel(Strip& s, const std::shared_ptr<Photo>& photo, double start) {
  const bool need = photo && photo->streamed && !photo->frames.empty();
  if (s.reel && (!need || s.photo != photo || s.start != start)) s.clear();
  if (!need) return;
  if (!s.reel) {
    s.photo = photo;
    s.start = start;
    s.due = start + photo->totalDelay / 1000.0;
    s.reel = std::make_unique<Reel>(hwnd_, photo->path, loader_->card());
  }
  const double t = now();
  if (t < s.due) return;
  const std::unique_ptr<Decoded> next = s.reel->next();
  if (!next) return;
  const std::shared_ptr<Photo> frame = upload(*next);
  if (frame->frames.empty()) {
    s.reel->inMemory();
    return;
  }
  if (photo->frames.size() > 1) photo->frames.pop_back();
  photo->frames.push_back(std::move(frame->frames[0]));
  const double stays = frame->totalDelay / 1000.0;
  s.due = (t < s.due + stays ? s.due : t) + stays;
}

// Those that came go to the card a few a frame, so no frame waits for them.
void Viewer::takePieces(Sharp& s) {
  auto* dc = gfx_.dc();
  const auto props = D2D1::BitmapProperties1(
      D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
  for (int n = 0; n < 6 && !s.in.empty(); n++) {
    std::unique_ptr<Tile> t = std::move(s.in.front());
    s.in.pop_front();
    if (s.giant) s.giant->taken(t->key);
    Piece p;
    if (FAILED(dc->CreateBitmap(D2D1::SizeU(t->w, t->h), t->bgra.data(), t->w * 4, props, &p.bitmap))) continue;
    p.left = t->left;
    p.top = t->top;
    p.cols = std::min(kTile, t->w - t->left);
    p.rows = std::min(kTile, t->h - t->top);
    p.used = pieceFrame_;
    s.pieces[t->key] = std::move(p);
  }
  if (!s.in.empty()) dirty_ = true;
  // The least recently drawn make room.
  if (s.pieces.size() > kPieces) {
    std::vector<std::pair<uint64_t, TileKey>> old;
    for (auto& [key, p] : s.pieces)
      if (p.used + 1 < pieceFrame_) old.push_back({p.used, key});
    std::sort(old.begin(), old.end());
    for (size_t i = 0; i < old.size() && s.pieces.size() > kPieces * 3 / 4; i++) s.pieces.erase(old[i].second);
  }
}

// Over the small copy, already drawn: the pieces in view, from the level that shows at its own size
// or a little smaller, and under them those of coarser levels still on the card, so the photo never
// goes back to the small copy while the finer ones come. `world` takes the photo's box, k DIPs per
// stored pixel, to the screen.
void Viewer::drawPieces(Sharp& s, const Photo& photo, float shown, const D2D1::Matrix3x2F& world, float k,
                        float opacity, bool ask, float left, float right) {
  auto* dc = gfx_.dc();
  Giant* giant = s.giant.get();
  const int count = giant->levels();
  // The small copy is sharp enough while it shows no larger than it is.
  if (shown * photo.pw <= photo.ow + 0.5f) {
    if (ask) giant->want({});
    return;
  }
  int level = 0;
  while (level + 1 < count && shown <= 1.f / float(1 << (level + 1)) + 1e-6f) level++;
  // What of the photo is in the window, in stored pixels.
  D2D1::Matrix3x2F back = world;
  if (!back.Invert()) return;
  const float H = gfx_.heightDip();
  if (right <= left) return;
  float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
  for (const D2D1_POINT_2F corner :
       {D2D1::Point2F(left, 0), D2D1::Point2F(right, 0), D2D1::Point2F(left, H), D2D1::Point2F(right, H)}) {
    const D2D1_POINT_2F p = back.TransformPoint(corner);
    x0 = std::min(x0, p.x), x1 = std::max(x1, p.x), y0 = std::min(y0, p.y), y1 = std::max(y1, p.y);
  }
  const float pw = float(photo.pw), ph = float(photo.ph);
  x0 = std::max(0.f, x0 / k), y0 = std::max(0.f, y0 / k), x1 = std::min(pw, x1 / k), y1 = std::min(ph, y1 / k);
  if (x1 <= x0 || y1 <= y0) return;
  dc->SetTransform(world);
  // Edges snapped to the screen's pixels: two pieces side by side leave no line between them.
  const D2D1_ANTIALIAS_MODE edges = dc->GetAntialiasMode();
  dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
  const bool exact = std::fabs(shown - 1) < 1e-4f && (rotation_ % 90) == 0;
  std::vector<TileKey> missing;
  for (int l = count - 1; l >= level; l--) {
    const float step = float(kTile << l);  // stored pixels a piece covers
    const int lastX = int((giant->widthOf(l) - 1) / kTile), lastY = int((giant->heightOf(l) - 1) / kTile);
    const int tx0 = std::min(lastX, int(x0 / step)), tx1 = std::min(lastX, int(std::ceil(x1 / step)) - 1);
    const int ty0 = std::min(lastY, int(y0 / step)), ty1 = std::min(lastY, int(std::ceil(y1 / step)) - 1);
    for (int ty = ty0; ty <= ty1; ty++)
      for (int tx = tx0; tx <= tx1; tx++) {
        const TileKey key{l, tx, ty};
        auto it = s.pieces.find(key);
        if (it == s.pieces.end()) {
          if (l == level) missing.push_back(key);
          continue;
        }
        Piece& p = it->second;
        p.used = pieceFrame_;
        const float left = float(UINT(tx) * kTile << l), top = float(UINT(ty) * kTile << l);
        const D2D1_RECT_F to{left * k, top * k, std::min(pw, left + float(p.cols << l)) * k,
                             std::min(ph, top + float(p.rows << l)) * k};
        const D2D1_RECT_F from{float(p.left), float(p.top), float(p.left + p.cols), float(p.top + p.rows)};
        dc->DrawBitmap(p.bitmap.Get(), &to, opacity,
                       exact && l == 0 ? D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR : D2D1_INTERPOLATION_MODE_LINEAR, &from);
      }
  }
  dc->SetAntialiasMode(edges);
  if (!ask) return;
  // Those nearest the middle of the view first.
  const float cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, step = float(kTile << level);
  auto away = [&](const TileKey& a) {
    const float dx = (a.x + .5f) * step - cx, dy = (a.y + .5f) * step - cy;
    return dx * dx + dy * dy;
  };
  std::sort(missing.begin(), missing.end(), [&](const TileKey& a, const TileKey& b) { return away(a) < away(b); });
  giant->want(missing);
}

void Viewer::drawChecker(const RectF& box, const D2D1::Matrix3x2F& world, float opacity) {
  auto* dc = gfx_.dc();
  dc->SetTransform(world);
  const float cell = 10;
  const float ox = box.x + (box.w - 2 * cell) / 2, oy = box.y + (box.h - 2 * cell) / 2;
  dc->PushAxisAlignedClip(box.d2d(), D2D1_ANTIALIAS_MODE_ALIASED);
  dc->FillRectangle(box.d2d(), gfx_.solid(withAlpha(rgba(0xee, 0xee, 0xee), opacity)));
  const int i0 = int(std::floor((box.x - ox) / cell)) - 1, j0 = int(std::floor((box.y - oy) / cell)) - 1;
  for (int j = j0; oy + j * cell < box.bottom(); j++)
    for (int i = i0; ox + i * cell < box.right(); i++)
      if (((i + j) & 1) != 0)
        dc->FillRectangle(D2D1::RectF(ox + i * cell, oy + j * cell, ox + (i + 1) * cell, oy + (j + 1) * cell),
                          gfx_.solid(withAlpha(rgba(0xbb, 0xbb, 0xbb), opacity)));
  dc->PopAxisAlignedClip();
}

// ---------------------------------------------------------------------------------------------
// Glass

// How a bubble shows this frame: coming in, lifted, pressed, turned (the close button) or breathing.
struct Viewer::BubbleLook {
  float opacity, ty, sc, rot, breathe;
};

void Viewer::drawBubble(const Bubble& b, double t, float groupOpacity, float groupY) {
  auto* dc = gfx_.dc();
  const BubbleLook look = bubbleLook(b, t, groupOpacity);
  const RectF& r = b.rect;
  if (look.opacity <= 0.003f || !r.w) return;
  const auto world = D2D1::Matrix3x2F::Translation(-r.w / 2, -r.h / 2) * D2D1::Matrix3x2F::Scale(look.sc, look.sc) *
                     D2D1::Matrix3x2F::Rotation(look.rot) * D2D1::Matrix3x2F::Translation(r.cx(), r.cy() + look.ty + groupY);
  dc->SetTransform(world);
  drawBubbleGlass(b, t, look);
  drawBubbleContent(b, t, world, look.opacity);

  // A faint soap-bubble reflection.
  if (!b.orb) {
    const bool zoom = b.act == Act::ZoomValue;
    const float left = zoom ? 0.12f : 0.22f, width = zoom ? 0.56f : 0.40f;
    const RectF shine{r.w * left, r.h * 0.10f, r.w * width, r.h * 0.22f};
    dc->FillEllipse(D2D1::Ellipse({shine.cx(), shine.cy()}, shine.w / 2, shine.h / 2),
                    gfx_.linear(shine, 180, {{0, rgba(255, 255, 255, palette(settings_.dark).shine)}, {1, rgba(255, 255, 255, 0)}},
                                look.opacity)
                        .Get());
  }
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

Viewer::BubbleLook Viewer::bubbleLook(const Bubble& b, double t, float groupOpacity) const {
  BubbleLook look{groupOpacity * (b.disabled ? 0.35f : 1.f), 0, 1, 0, 0};
  // bub-in: from 14 px lower at 60 %, transparent, along with what the mouse or the keys make of it
  // meanwhile.
  const double entry = b.in.value(t);
  look.ty = float(14 * (1 - entry) + b.ty.value(t));
  look.sc = float((0.6 + 0.4 * entry) * b.sc.value(t));
  look.opacity *= clamp01(entry);
  if (b.act == Act::Close) {
    look.rot = float(b.ty.value(t));
    look.ty = 0;
    look.sc = float(b.sc.value(t) * closeScale_.value(t));
  }
  // While the slideshow runs the orb breathes (the editor's only says so).
  if (b.orb && b.selected && b.act != Act::Edit && !gCalm) {
    const double p = std::fmod(t - breatheStart_, 1.8) / 1.8;
    look.breathe = float(p < 0.5 ? kEaseInOut(p * 2) : 1 - kEaseInOut((p - 0.5) * 2));
    look.sc *= 1 + 0.07f * look.breathe;
  }
  return look;
}

// The bubble's glass, in its own transform: shadows, the keys' glow, the orb's ring as it breathes,
// the fill (the orb's, selected, or the close button's red), the inner light and the rim.
void Viewer::drawBubbleGlass(const Bubble& b, double t, const BubbleLook& look) {
  auto* dc = gfx_.dc();
  const Palette& P = palette(settings_.dark);
  const bool isClose = b.act == Act::Close;
  const float opacity = look.opacity;
  const Shape shape{b.rect.w, b.rect.h, b.rect.h / 2};
  const RectF box{0, 0, b.rect.w, b.rect.h};

  gfx_.draw(gfx_.shadows(shape, P.outer), 0, 0, opacity);
  const float focus = float(b.focus.value(t));
  if (focus > 0.01f) gfx_.draw(gfx_.shadows(shape, {{0, 0, 18, 4, P.glow}}), 0, 0, opacity * focus);
  if (look.breathe > 0.01f) gfx_.draw(gfx_.shadows(shape, {{0, 0, 0, 6, P.orbRing}}), 0, 0, opacity * look.breathe);

  auto geom = gfx_.shapeGeometry(shape);
  auto* glass = gfx_.backdrop();
  glass->SetOpacity(opacity);
  dc->FillGeometry(geom.Get(), glass);
  if (b.orb) {
    dc->FillGeometry(geom.Get(), gfx_.radialCircle(box, 0.5f, 1.15f, {{0, P.orbA}, {0.7f, P.orbB}}, opacity).Get());
    dc->FillGeometry(geom.Get(), gfx_.linear(box, 180,
                                             {{0, rgba(255, 255, 255, 0.5f)},
                                              {0.5f, rgba(255, 255, 255, 0.06f)},
                                              {0.5f, kClear},
                                              {1, kClear}},
                                             opacity)
                                     .Get());
  } else {
    const float red = isClose ? float(b.sel.value(t)) : 0.f;
    const float sel = isClose ? std::max(0.f, focus * (1 - red)) : std::max(float(b.sel.value(t)), focus);
    const float plain = (1 - sel) * (1 - red);
    if (plain > 0.01f) {
      dc->FillGeometry(geom.Get(), gfx_.solid(withAlpha(P.base, opacity * plain)));
      dc->FillGeometry(geom.Get(), gfx_.linear(box, 160,
                                               {{0, rgba(255, 255, 255, P.hiA)}, {1, rgba(255, 255, 255, P.hiB)}},
                                               opacity * plain)
                                       .Get());
    }
    if (sel > 0.01f)
      dc->FillGeometry(geom.Get(),
                       gfx_.linear(box, 160, {{0, P.selA}, {1, P.selB}}, opacity * sel).Get());
    if (red > 0.01f) {
      dc->FillGeometry(geom.Get(), gfx_.linear(box, 180,
                                               {{0, rgba(239, 102, 80, 0.9f)}, {1, rgba(184, 36, 26, 0.9f)}},
                                               opacity * red)
                                       .Get());
      dc->FillGeometry(geom.Get(), gfx_.linear(box, 180,
                                               {{0, rgba(255, 255, 255, 0.4f)},
                                                {0.5f, rgba(255, 255, 255, 0.08f)},
                                                {0.5f, kClear},
                                                {1, kClear}},
                                               opacity * red)
                                       .Get());
    }
  }
  gfx_.draw(gfx_.shadows(shape, P.inset), 0, 0, opacity);
  D2D1_COLOR_F border = b.orb ? rgba(255, 255, 255, 0.65f) : P.border;
  if (isClose) border = mix(border, rgba(255, 200, 190, 0.7f), float(b.sel.value(t)));
  dc->DrawGeometry(gfx_.shapeGeometry(shape, -0.5f).Get(), gfx_.solid(withAlpha(border, opacity)), 1);
}

// The content, in the bubble's transform `world`: an icon, "1:1", the zoom value, or a pill's
// label with its icon.
void Viewer::drawBubbleContent(const Bubble& b, double t, const D2D1::Matrix3x2F& world, float opacity) {
  auto* dc = gfx_.dc();
  const Palette& P = palette(settings_.dark);
  const RectF& r = b.rect;
  const D2D1_COLOR_F ink = b.orb ? P.orbInk : (b.act == Act::Close && b.sel.value(t) > 0.5) ? kWhite : P.ink;
  const bool zoom = b.act == Act::ZoomValue;
  if (b.pill && !zoom) {
    // (the orb's dark ink takes no shadow on its gold)
    const bool shadow = !(b.orb && settings_.dark);
    const Baked label = gfx_.text(b.text, b.textSize, Weight::Semibold, ink, shadow);
    float x = (r.w - label.w - (b.icon ? b.iconSize + 6 : 0)) / 2;
    if (b.icon) {
      gfx_.draw(gfx_.icon(b.icon, b.iconSize, ink, false, shadow), std::round(x), std::round((r.h - b.iconSize) / 2), opacity);
      x += b.iconSize + 6;
    }
    gfx_.draw(label, std::round(x), std::round((r.h - label.h) / 2), opacity);
  } else if (b.icon) {
    const Baked icon = gfx_.icon(b.icon, b.iconSize, ink, b.filledIcon, true);
    const float pop = float(b.iconPop.value(t));
    const auto iconWorld = D2D1::Matrix3x2F::Scale(0.4f + 0.6f * pop, 0.4f + 0.6f * pop, {r.w / 2, r.h / 2}) *
                           D2D1::Matrix3x2F::Rotation(-30 * (1 - pop), {r.w / 2, r.h / 2}) * world;
    dc->SetTransform(iconWorld);
    gfx_.draw(icon, std::round((r.w - b.iconSize) / 2), std::round((r.h - b.iconSize) / 2), opacity);
    dc->SetTransform(world);
  } else if (b.pill) {
    const Baked num = gfx_.text(b.text, 12, Weight::Semibold, ink, true, true);
    const Baked pct = gfx_.text(L"%", 12, Weight::Semibold, ink, true);
    const float w = num.w + 1 + pct.w;
    const float x = std::round((r.w - w) / 2), y = std::round((r.h - num.h) / 2);
    gfx_.draw(num, x, y, opacity);
    gfx_.draw(pct, x + num.w + 1, y, opacity * 0.7f);
  } else if (!b.text.empty()) {
    const Baked label = gfx_.text(b.text, 11, Weight::Bold, ink, true);
    gfx_.draw(label, std::round((r.w - label.w) / 2), std::round((r.h - label.h) / 2), opacity);
  }
}

void Viewer::drawGlassPanel(const RectF& r, float radius, float opacity, const D2D1::Matrix3x2F& world) {
  auto* dc = gfx_.dc();
  const Palette& P = palette(settings_.dark);
  dc->SetTransform(world);
  const Shape shape{r.w, r.h, radius};
  const RectF box{0, 0, r.w, r.h};
  gfx_.draw(gfx_.shadows(shape, P.outer), 0, 0, opacity);
  auto geom = gfx_.shapeGeometry(shape);
  auto* glass = gfx_.backdrop();
  glass->SetOpacity(opacity);
  dc->FillGeometry(geom.Get(), glass);
  dc->FillGeometry(geom.Get(), gfx_.solid(withAlpha(P.base, opacity)));
  dc->FillGeometry(geom.Get(),
                   gfx_.linear(box, 160, {{0, rgba(255, 255, 255, P.hiA)}, {1, rgba(255, 255, 255, P.hiB)}}, opacity)
                       .Get());
  gfx_.draw(gfx_.shadows(shape, P.inset), 0, 0, opacity);
  dc->DrawGeometry(gfx_.shapeGeometry(shape, -0.5f).Get(), gfx_.solid(withAlpha(P.border, opacity)), 1);
}

// Draws once, for no one to see, what the viewer opens with: the first time, its icons, shadows and
// letters (and the card's programs for the photo) take as long as several frames.
void Viewer::warm() {
  layout();
  if (!gfx_.beginFrame()) return;
  gfx_.beginScene();
  auto* dc = gfx_.dc();
  const RectF box{100, 100, 400, 300};
  gfx_.rectShadow(box, kPhotoShadow.blur, kPhotoShadow.color);
  gfx_.rectShadow(box, kHeldShadow.blur, kHeldShadow.color);
  if (auto photo = gfx_.newBitmap(64, 64, true))
    dc->DrawBitmap(photo.Get(), box.d2d(), 1, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
  gfx_.endScene(true);
  drawChrome(now() + 5);  // (once everything has come in)
  gfx_.dropFrame();
}

void Viewer::drawChrome(double t) {
  auto* dc = gfx_.dc();
  const float W = gfx_.widthDip();
  const Palette& P = palette(settings_.dark);
  if (!error_.empty()) drawError(t);

  // The toolbar, with the order panel above it (they hide together).
  const float shown = clamp01(controls_.value(t));
  const float drop = float(drop_.value(t));
  if (shown > 0.003f) {
    if (showOrder_) drawPanel(t);
    if (barVideo_) drawVideoControls(t);
    for (auto& b : bubbles_) drawBubble(b, t, shown, drop);
    if (barVideo_) drawSeekPreview(t);
  }
  if (editor_) drawEditControls(t);

  // The glow in the close button's corner.
  const float chrome = clamp01(chrome_.value(t));
  const float glow = wall_.on ? 0.f : clamp01(glowOpacity_.value(t)) * chrome;
  if (glow > 0.003f) {
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
    const float r = 190 * std::sqrt(2.f) * float(glowScale_.value(t));
    const RectF box{W - 20 - r, 20 - r, 2 * r, 2 * r};
    dc->FillEllipse(D2D1::Ellipse({W - 20, 20}, r, r),
                    gfx_.radialCircle(box, 0.5f, 0.5f, {{0, P.glow}, {0.62f, withAlpha(P.glow, 0)}}, glow, true).Get());
  }
  if (showInfo_) drawInfo(t);
  else infoSpots_.clear();
  if (chrome > 0.003f) drawBubble(close_, t, chrome, 0);
  drawOsd(t);
  drawTip(t);
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

// ---------------------------------------------------------------------------------------------
// The panel over the toolbar (.viewer-settings): "Ordenar por" for a photo; for a video, its speed
// and audio over the order, or its subtitles.

namespace {

// The panel: its width, its rows' width (with or without its scroll bar), and its most height.
constexpr float kPanelWidth = 232, kPanelMostHeight = 420;
constexpr float kRowWidth = 220, kRowWidthScrolling = 206;

// The rows' heights: a title (14 px and 7 under it), the speeds' two rows, and a choice.
float rowHeight(PanelRow::Kind kind) {
  return kind == PanelRow::Title ? 21.f : kind == PanelRow::Rates ? 62.f : 30.f;
}

// The speeds' cells, four to a row, from the rows' top left corner.
constexpr int kRateColumns = 4;
RectF rateCell(int i, float x, float y, float width) {
  const float cell = (width - 3 * 2) / kRateColumns;
  return {x + (i % kRateColumns) * (cell + 2), y + (i / kRateColumns) * 32.f, cell, 30};
}

}  // namespace

PanelRows Viewer::panelRows() const {
  PanelRows panel;
  std::vector<PanelRow>& rows = panel.rows;
  // A title 6 px under the top (12 from the second on), and "Cargar archivo…" 9 px under its line.
  float y = 6;
  auto add = [&](PanelRow row) {
    if (row.kind == PanelRow::Title) y += rows.empty() ? 6 : 12;
    if (row.kind == PanelRow::Link) y += 9;
    row.y = y;
    y += rowHeight(row.kind);
    rows.push_back(std::move(row));
  };
  if (barVideo_ && subtitlePanel_) {
    add({PanelRow::Title, say::subtitles()});
    add({PanelRow::Choice, say::subtitlesOff(), L"", player_.subtitle.none(), Act::SubtitleNone});
    const auto tracks = player_.tracksOf(L"sub");
    for (int i = 0; i < int(tracks.size()); i++)
      add({PanelRow::Choice, trackName(*tracks[i], i), tracks[i]->forced ? say::forced() : L"",
           player_.subtitle.track == tracks[i]->id, Act::SubtitleTrack, i});
    for (int i = 0; i < int(player_.subtitleFiles.size()); i++)
      add({PanelRow::Choice, subtitleFileName(current_.path, player_.subtitleFiles[i]), say::file(),
           player_.subtitle.file == player_.subtitleFiles[i], Act::SubtitleFile, i, plainPath(player_.subtitleFiles[i])});
    add({PanelRow::Link, say::loadFileMore(), L"", false, Act::SubtitleLoad});
  } else {
    if (barVideo_) {
      add({PanelRow::Title, say::speed()});
      add({PanelRow::Rates});
      const auto tracks = player_.tracksOf(L"audio");
      if (tracks.size() > 1) {  // a single track is no choice
        add({PanelRow::Title, say::audio()});
        for (int i = 0; i < int(tracks.size()); i++)
          add({PanelRow::Choice, trackName(*tracks[i], i), L"", player_.audio() == tracks[i], Act::AudioTrack, i});
      }
    }
    add({PanelRow::Title, say::sortBy()});
    const wchar_t* labels[] = {say::name(), say::dateModified(), say::size(), say::format()};
    const wchar_t* ups[] = {L"A–Z", say::oldest(), say::smallest(), L"A–Z"};
    const wchar_t* downs[] = {L"Z–A", say::newest(), say::largest(), L"Z–A"};
    for (int i = 0; i < int(std::size(labels)); i++) {
      const bool on = int(order_.key) == i;
      add({PanelRow::Choice, labels[i], on ? (order_.descending ? downs[i] : ups[i]) : L"", on, Act(int(Act::Order0) + i)});
    }
  }
  panel.height = y + 6;
  return panel;
}

void Viewer::openPanel(bool subtitles) {
  showOrder_ = !showOrder_ || subtitlePanel_ != subtitles;
  subtitlePanel_ = subtitles;
  panelScroll_.set(0);
  if (showOrder_) orderIn_.play(0, 1, 0.42, kSpring);  // panel-in
  wake();
}

// Centered over the bubble that opens it.
float Viewer::panelMiddle() const {
  float over = (barVideo_ ? seekBar_.right() : toolbar_.right()) - kPanelWidth / 2;
  for (auto& b : bubbles_)
    if (b.act == (subtitlePanel_ ? Act::Subtitles : Act::Settings) && b.rect.w > 0) over = b.rect.cx();
  return over;
}

void Viewer::layoutPanel(float over, float bottom) {
  // Around `over`, kept 8 px inside the window.
  const float right = std::max(240.f, std::min(gfx_.widthDip() - 8, std::round(over + kPanelWidth / 2)));
  const PanelRows panel = panelRows();
  const float full = panel.height;
  // .video-panel: taller than this, it scrolls.
  const float h = std::min({full, kPanelMostHeight, std::max(120.f, gfx_.heightDip() - 220)});
  orderRect_ = {right - kPanelWidth, bottom - h, kPanelWidth, h};
  panelMax_ = full - h;
  if (panelScroll_.to > panelMax_) panelScroll_.set(panelMax_);
  const float scroll = float(panelScroll_.value(now())), inner = panelMax_ > 0 ? kRowWidthScrolling : kRowWidth;
  const float lane = h - 8, bar = std::max(30.f, lane * h / full);
  panelBar_ = {right - 15, orderRect_.y + 4 + (panelMax_ > 0 ? (lane - bar) * scroll / panelMax_ : 0), 14, bar};
  auto spot = [&](Act act, RectF r, int value, const std::wstring& tip = L"") {
    // Only what shows can be clicked.
    const float top = std::max(r.y, orderRect_.y), end = std::min(r.bottom(), orderRect_.bottom());
    if (end > top) spots_.push_back({act, {r.x, top, r.w, end - top}, value, tip});
  };
  for (auto& row : panel.rows) {
    const RectF r{orderRect_.x + 6, orderRect_.y + row.y - scroll, inner, rowHeight(PanelRow::Choice)};
    if (row.kind == PanelRow::Rates) {
      for (int i = 0; i < int(std::size(kRates)); i++) spot(Act(int(Act::Rate0) + i), rateCell(i, r.x, r.y, inner), 0);
    } else if (row.kind != PanelRow::Title) {
      // A name that is cut shows whole.
      const bool cut = row.tip.empty() && row.right.empty() && gfx_.textWidth(row.label, 11, Weight::Regular) > inner - 16;
      spot(row.act, r, row.value, cut ? row.label : row.tip);
    }
  }
}

void Viewer::drawPanel(double t) {
  const Palette& P = palette(settings_.dark);
  auto* dc = gfx_.dc();
  const RectF& r = orderRect_;
  // panel-in, from the middle of its foot, where its bubble is.
  const float e = float(orderIn_.value(t)), k = 0.9f + 0.1f * e;
  const auto world = D2D1::Matrix3x2F::Translation(r.x, r.y) * D2D1::Matrix3x2F::Scale(k, k, {r.x + r.w * 0.5f, r.bottom()}) *
                     D2D1::Matrix3x2F::Translation(0, 10 * (1 - e) + float(drop_.value(t)));
  const float opacity = clamp01(controls_.value(t)) * clamp01(e);
  drawGlassPanel(r, 14, opacity, world);
  dc->SetTransform(world);
  const bool scrolls = panelMax_ > 0;
  if (scrolls) dc->PushAxisAlignedClip(D2D1::RectF(1, 1, r.w - 1, r.h - 1), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
  const float scroll = std::round(float(panelScroll_.value(t))), inner = scrolls ? kRowWidthScrolling : kRowWidth;
  for (auto& row : panelRows().rows) {
    const float y = row.y - scroll;
    if (y > r.h || y + rowHeight(PanelRow::Rates) < 0) continue;
    if (row.kind == PanelRow::Title) {
      const Baked title = gfx_.text(row.label, 10, Weight::Regular, P.muted, true);
      gfx_.draw(title, 6 + 8, y + (14 - title.h) / 2, opacity);
    } else if (row.kind == PanelRow::Rates) {
      drawRates(y, inner, opacity);
    } else {
      drawChoiceRow(row, {6, y, inner, rowHeight(PanelRow::Choice)}, opacity);
    }
  }
  if (scrolls) {
    dc->PopAxisAlignedClip();
    drawCapsule({panelBar_.x - r.x, panelBar_.y - r.y, panelBar_.w, panelBar_.h}, opacity);
  }
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

// The mouse is over this spot of the panel.
bool Viewer::hotSpot(Act act, int value) const {
  return hoverSpot_ >= 0 && hoverSpot_ < int(spots_.size()) && spots_[hoverSpot_].act == act && spots_[hoverSpot_].value == value;
}

// A row's plate: in the accent when it is the one chosen, lighter under the mouse.
void Viewer::drawPlate(const RectF& b, bool on, bool under, float opacity) {
  const Palette& P = palette(settings_.dark);
  const auto geom = gfx_.shapeGeometry({b.w, b.h, 8}, 0, b.x, b.y);
  if (on) gfx_.dc()->FillGeometry(geom.Get(), gfx_.linear(b, 160, {{0, P.selA}, {1, P.selB}}, opacity).Get());
  else if (under) gfx_.dc()->FillGeometry(geom.Get(), gfx_.solid(withAlpha(P.hover, opacity)));
}

// The speeds, in their cells from `y`.
void Viewer::drawRates(float y, float inner, float opacity) {
  const Palette& P = palette(settings_.dark);
  for (int i = 0; i < int(std::size(kRates)); i++) {
    const RectF b = rateCell(i, 6, y, inner);
    const bool on = kRates[i] == player_.rate;
    drawPlate(b, on, hotSpot(Act(int(Act::Rate0) + i), 0), opacity);
    const Baked label = gfx_.text(kRates[i] == 1 ? std::wstring(say::normal()) : rateName(kRates[i]), 11, Weight::Regular,
                                  on ? kWhite : P.ink, true);
    gfx_.draw(label, std::round(b.cx() - label.w / 2), std::round(b.cy() - label.h / 2), opacity);
  }
}

// A choice (or "Cargar archivo…", under its line) in its box `b`, with what it says on the right.
void Viewer::drawChoiceRow(const PanelRow& row, const RectF& b, float opacity) {
  const Palette& P = palette(settings_.dark);
  const bool link = row.kind == PanelRow::Link;
  if (link)
    gfx_.dc()->FillRectangle(D2D1::RectF(b.x + 8, b.y - 5, b.right() - 8, b.y - 4),
                             gfx_.solid(withAlpha(P.line, P.line.a * opacity)));
  drawPlate(b, row.selected, hotSpot(row.act, row.value), opacity);
  const D2D1_COLOR_F ink = link ? P.link : row.selected ? kWhite : P.ink;
  float room = b.w - 16;
  if (!row.right.empty()) {
    const Baked side = gfx_.text(row.right, 10, Weight::Regular, ink, true);
    gfx_.draw(side, b.right() - 8 - side.w, std::round(b.cy() - side.h / 2), opacity);
    room -= side.w + 10;
  }
  const Baked label = gfx_.text(cutToFit(row.label, room), 11, Weight::Regular, ink, true);
  gfx_.draw(label, b.x + 8, std::round(b.cy() - label.h / 2), opacity);
}

// A long title or file name is cut with "…" to fit in `room`.
std::wstring Viewer::cutToFit(const std::wstring& name, float room) {
  if (gfx_.textWidth(name, 11, Weight::Regular) <= room) return name;
  size_t lo = 0, hi = name.size();
  while (lo < hi) {
    const size_t mid = (lo + hi + 1) / 2;
    if (gfx_.textWidth(name.substr(0, mid) + L"…", 11, Weight::Regular) <= room) lo = mid;
    else hi = mid - 1;
  }
  return name.substr(0, lo) + L"…";
}

// The scroll bar in the viewer: a capsule of white glass, with no track.
void Viewer::drawCapsule(const RectF& lane, float opacity) {
  auto* dc = gfx_.dc();
  const RectF b{lane.x + 3, lane.y + 3, 8, lane.h - 6};
  dc->FillRoundedRectangle(D2D1::RoundedRect(b.d2d(), 4, 4),
                           gfx_.linear(b, 90, {{0, rgba(255, 255, 255, .7f)}, {1, rgba(255, 255, 255, .25f)}}, opacity).Get());
  dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(b.x + .5f, b.y + .5f, b.right() - .5f, b.bottom() - .5f), 3.5f, 3.5f),
                           gfx_.solid(rgba(255, 255, 255, .6f * opacity)), 1);
}

namespace {

// Información: its width and its padding; its text goes between.
constexpr float kInfoWidth = 265, kInfoPad = 21, kInfoInner = kInfoWidth - 2 * kInfoPad;

// "H.264 · High · 23,98 fps": a video track's codec, profile and frames a second.
std::wstring videoSummary(const VideoTrack& v) {
  std::wstring fps;
  if (v.fps > 0) {
    wchar_t buf[32];
    swprintf_s(buf, L"%.2f", v.fps);
    fps = buf;
    while (fps.back() == L'0') fps.pop_back();
    if (fps.back() == L'.') fps.pop_back();
    for (auto& c : fps)
      if (c == L'.') c = say::decimalMark()[0];
    fps += L" fps";
  }
  return joined({upper(v.codec), v.profile, fps});
}

}  // namespace

// A row of Información: a label and its value (the folder's path, smaller and muted).
struct Viewer::InfoRow {
  std::wstring label, value;
  bool path = false;
};

// Información laid out: its texts baked, and where each part goes from the panel's top.
struct Viewer::InfoLayout {
  struct Placed {
    Baked label, value;
    float y;
  };
  Baked hide, name, folderIcon, revealText, libIcon, libText, checkText;
  std::vector<Placed> placed;
  float revealY = 0, favY = 0, libY = 0, checkY = 0;
  float full = 0;  // the panel's whole height, as if it did not scroll
  bool favorite = false;
  bool clear = false;  // "Mostrar transparencia" only where there is some to show
};

std::vector<Viewer::InfoRow> Viewer::infoRows() const {
  std::vector<InfoRow> rows;
  rows.push_back({say::dimensions(), L"—"});
  // The dimensions are the photo's own (upright), not turned by the viewer.
  if (loaded_ && photo_) {
    const bool turned = !photo_->svg && photo_->orientation >= 5;
    UINT w = turned ? photo_->ph : photo_->pw, h = turned ? photo_->pw : photo_->ph;
    if (editor_ && editor_->ready) w = UINT(editor_->fitted.w), h = UINT(editor_->fitted.h);
    rows[0].value = thousands(w) + L" × " + thousands(h) + L" px";
  }
  if (video_ && loaded_) {
    rows.push_back({say::duration(), formatTime(player_.duration)});
    if (const VideoTrack* v = player_.video()) rows.push_back({say::video(), videoSummary(*v)});
    if (const VideoTrack* a = player_.audio()) rows.push_back({say::audio(), audioSummary(*a)});
  }
  rows.push_back({say::file(), upper(current_.ext) + L" · " + formatSize(current_.size)});
  const Camera cam = photo_ ? photo_->camera : Camera{};
  const std::wstring taken = formatTaken(cam.taken);
  if (!taken.empty()) rows.push_back({say::dateTaken(), taken});
  rows.push_back({say::modified(), formatDate(current_.modified)});
  if (!cameraName(cam).empty()) rows.push_back({say::camera(), cameraName(cam)});
  if (!cam.lens.empty()) rows.push_back({say::lens(), cam.lens});
  if (!formatExposure(cam).empty()) rows.push_back({say::exposure(), formatExposure(cam)});
  rows.push_back({say::location(), plainPath(folderOf(current_.path)), true});  // the folder: the name is the title
  return rows;
}

// "Español · AAC · Estéreo": an audio track's name, codec and channels.
std::wstring Viewer::audioSummary(const VideoTrack& a) const {
  int index = 0;
  for (auto& t : player_.tracks) {
    if (&t == &a) break;
    if (t.type == L"audio") index++;
  }
  const std::wstring channels = a.channels <= 0   ? L""
                                : a.channels == 1 ? say::mono()
                                : a.channels == 2 ? say::stereo()
                                                  : say::with(say::channels, std::to_wstring(a.channels));
  return joined({trackName(a, index), upper(a.codec), channels});
}

Viewer::InfoLayout Viewer::measureInfo() {
  const Palette& P = palette(settings_.dark);
  const std::vector<InfoRow> rows = infoRows();
  InfoLayout info;
  // It closes with a cross, as everything else does.
  info.hide = gfx_.icon("x", 14, hotSpot(Act::HideInfo, 0) ? P.ink : P.muted, false, true);
  info.clear = !video_ && photo_ && photo_->alpha;
  info.name = gfx_.text(current_.name, 14, Weight::Semibold, P.ink, true, false, kInfoInner - 13,
                     DWRITE_TEXT_ALIGNMENT_LEADING, 21);
  float y = kInfoPad + 7 + info.name.h + 20;
  for (auto& row : rows) {
    InfoLayout::Placed p;
    p.label = gfx_.text(row.label, 10, Weight::Regular, P.muted, true);
    p.value = gfx_.text(row.value, row.path ? 10.f : 11.f, Weight::Regular, row.path ? P.muted : P.ink, true, false,
                        kInfoInner, DWRITE_TEXT_ALIGNMENT_LEADING, row.path ? 16 : 17.6f);
    if (!info.placed.empty()) y += 14;  // the first row sits right under the title's margin
    p.y = y;
    y += p.label.h + 4 + p.value.h;
    info.placed.push_back(p);
  }
  info.folderIcon = gfx_.icon("folder_open", 13, P.link, false, true);
  info.revealText = gfx_.text(say::showInFolder(), 11, Weight::Regular, P.link, true);
  info.revealY = y + 4;
  y = info.revealY + 2 + std::max(13.f, info.revealText.h) + 2;
  y += 20;  // the list's bottom margin
  // "Guardar en favoritos", a pill as wide as the panel, then the way back to the library.
  info.favorite = store().favorite(current_.path);
  info.favY = y;
  y += 34;
  info.libIcon = gfx_.icon("images", 15, P.link, false, true);
  info.libText = gfx_.text(say::library(), 11, Weight::Regular, P.link, true);
  info.libY = y;
  y += 14 + std::max(15.f, info.libText.h) + 14;
  info.checkY = y;
  info.checkText = gfx_.text(say::showTransparency(), 10, Weight::Regular, P.muted, true);
  if (info.clear) y += std::max(13.f, info.checkText.h);
  info.full = y + kInfoPad;
  return info;
}

// Where it goes, by the window's right edge: taller than the window has room for, it scrolls.
void Viewer::placeInfo(float full, double t) {
  const float h = std::min(full, gfx_.heightDip() - 180);
  infoRect_ = {gfx_.widthDip() - 20 - kInfoWidth, gfx_.heightDip() - 124 - h, kInfoWidth, h};
  infoMax_ = full - h;
  if (infoScroll_.to > infoMax_) infoScroll_.set(infoMax_);
  const float scroll = float(infoScroll_.value(t));
  const float lane = h - 8, bar = std::max(30.f, lane * h / full);
  infoBar_ = {infoRect_.right() - 15, infoRect_.y + 4 + (infoMax_ > 0 ? (lane - bar) * scroll / infoMax_ : 0), 14, bar};
}

void Viewer::placeInfoSpots(const InfoLayout& info, float scroll) {
  infoSpots_.clear();
  // Each one's place in the panel. Only what shows can be clicked: one out of sight has no height.
  auto spot = [&](Act act, const RectF& r) {
    const float y = infoRect_.y + r.y - scroll;
    const float top = std::max(y, infoRect_.y), end = std::min(y + r.h, infoRect_.bottom());
    infoSpots_.push_back({act, {infoRect_.x + r.x, top, r.w, std::max(0.f, end - top)}});
  };
  spot(Act::HideInfo, {kInfoWidth - 8 - 26, 8, 26, 26});
  spot(Act::Reveal, {kInfoPad, info.revealY, 19 + info.revealText.w, std::max(13.f, info.revealText.h) + 4});
  spot(Act::Favorite, {kInfoPad, info.favY, kInfoInner, 34});
  spot(Act::Library, {kInfoPad, info.libY, 15 + 9 + info.libText.w, 14 + std::max(15.f, info.libText.h) + 14});
  if (info.clear) spot(Act::Checker, {kInfoPad, info.checkY, 20 + info.checkText.w, std::max(13.f, info.checkText.h)});
}

void Viewer::drawInfo(double t) {
  auto* dc = gfx_.dc();
  const InfoLayout info = measureInfo();
  const float pad = kInfoPad;
  placeInfo(info.full, t);
  const float scroll = std::round(float(infoScroll_.value(t)));
  placeInfoSpots(info, scroll);

  // Popping in from 70 % 100 %.
  const float e = float(infoIn_.value(t));
  const D2D1_POINT_2F origin{infoRect_.x + kInfoWidth * 0.7f, infoRect_.bottom()};
  const float sc = 0.9f + 0.1f * e;
  const auto world = D2D1::Matrix3x2F::Translation(infoRect_.x, infoRect_.y) * D2D1::Matrix3x2F::Scale(sc, sc, origin) *
                     D2D1::Matrix3x2F::Translation(0, 10 * (1 - e));
  const float opacity = clamp01(e);
  drawGlassPanel(infoRect_, 16, opacity, world);
  const bool scrolls = infoMax_ > 0;
  if (scrolls) {
    dc->PushAxisAlignedClip(D2D1::RectF(1, 1, kInfoWidth - 1, infoRect_.h - 1), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    dc->SetTransform(D2D1::Matrix3x2F::Translation(0, -scroll) * world);
  }
  gfx_.draw(info.hide, kInfoWidth - 8 - 13 - info.hide.w / 2, 8 + 13 - info.hide.h / 2, opacity);
  gfx_.draw(info.name, pad, pad + 7, opacity);
  for (auto& p : info.placed) {
    gfx_.draw(p.label, pad, p.y, opacity);
    gfx_.draw(p.value, pad, p.y + p.label.h + 4, opacity);
  }
  gfx_.draw(info.folderIcon, pad, info.revealY + 2 + std::round((std::max(13.f, info.revealText.h) - 13) / 2), opacity);
  gfx_.draw(info.revealText, pad + 13 + 6, info.revealY + 2, opacity);
  drawFavoritePill(info, t, opacity);
  gfx_.draw(info.libIcon, pad, info.libY + 14 + std::round((std::max(15.f, info.libText.h) - 15) / 2), opacity);
  gfx_.draw(info.libText, pad + 15 + 9, info.libY + 14 + std::round((std::max(15.f, info.libText.h) - info.libText.h) / 2), opacity);
  if (info.clear) drawCheckerBox(info, opacity);
  if (scrolls) {
    dc->PopAxisAlignedClip();
    dc->SetTransform(world);
    drawCapsule({infoBar_.x - infoRect_.x, infoBar_.y - infoRect_.y, infoBar_.w, infoBar_.h}, opacity);
  }
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

// "Guardar en favoritos": its heart pops as it turns on (heart-pop: 1.5 at 30 %, 0.85 at 55 %,
// then 1, in the heart's pink while it plays). Drawn in the panel's transform, which it keeps.
void Viewer::drawFavoritePill(const InfoLayout& info, double t, float opacity) {
  auto* dc = gfx_.dc();
  const bool hot = hotSpot(Act::Favorite, 0);
  D2D1_MATRIX_3X2_F panel;
  dc->GetTransform(&panel);
  float pop = 1;
  const bool popping = heartPop_.active(t);
  if (popping) {
    const float q = float(kSpring(std::min(1.0, std::max(0.0, heartPop_.value(t)))));
    pop = q < .3f ? 1 + .5f * q / .3f : q < .55f ? 1.5f - .65f * (q - .3f) / .25f : .85f + .15f * (q - .55f) / .45f;
  }
  const D2D1_COLOR_F pink = rgba(0xe2, 0x36, 0x6b);
  drawPill({kInfoPad, info.favY, kInfoInner, 34}, info.favorite ? say::removeFavorite() : say::addFavorite(), false,
           hot ? 1.f : 0.f, opacity, "heart", 11, pop, popping ? &pink : nullptr);
  dc->SetTransform(panel);
}

// "Mostrar transparencia": its checkbox, in the accent when on.
void Viewer::drawCheckerBox(const InfoLayout& info, float opacity) {
  auto* dc = gfx_.dc();
  const Palette& P = palette(settings_.dark);
  const float pad = kInfoPad;
  const RectF box{pad, info.checkY + std::round((std::max(13.f, info.checkText.h) - 13) / 2), 13, 13};
  const auto boxGeom = gfx_.shapeGeometry({13, 13, 2.5f}, 0, box.x, box.y);
  if (checker_) {
    dc->FillGeometry(boxGeom.Get(), gfx_.solid(withAlpha(P.accent, opacity)));
    const Baked tick = gfx_.icon("check", 11, rgba(0x14, 0x14, 0x14), false, false);
    gfx_.draw(tick, box.x + 1, box.y + 1, opacity);
  } else {
    dc->FillGeometry(boxGeom.Get(), gfx_.solid(withAlpha(kWhite, opacity)));
    dc->DrawGeometry(gfx_.shapeGeometry({13, 13, 2.5f}, -0.5f, box.x, box.y).Get(),
                     gfx_.solid(withAlpha(rgba(0x76, 0x76, 0x76), opacity)), 1);
  }
  gfx_.draw(info.checkText, pad + 13 + 7, info.checkY + std::round((std::max(13.f, info.checkText.h) - info.checkText.h) / 2), opacity);
}

void Viewer::drawError(double t) {
  const Palette& P = palette(settings_.dark);
  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  const float width = std::min(420.f, W * 0.9f), pad = 28, inner = width - 2 * pad;
  const Baked icon = gfx_.icon(video_ ? "video_off" : "image_off", 30, P.ink, false, true);
  const wchar_t* what = video_ ? say::cannotOpenVideo() : say::cannotOpenPicture();
  const Baked title = gfx_.text(what, 18, Weight::Regular, P.ink, true, false, inner,
                                DWRITE_TEXT_ALIGNMENT_CENTER);
  const Baked text = gfx_.text(error_, 12, Weight::Regular, P.muted, true, false, inner, DWRITE_TEXT_ALIGNMENT_CENTER,
                               20.4f);
  const float height = pad + 30 + 17 + title.h + 17 + text.h + pad;
  errorRect_ = {std::round((W - width) / 2), std::round((H - height) / 2), width, height};
  const float opacity = clamp01(enter_.value(t));
  drawGlassPanel(errorRect_, 12, opacity, D2D1::Matrix3x2F::Translation(errorRect_.x, errorRect_.y));
  gfx_.draw(icon, (width - 30) / 2, pad, opacity);
  gfx_.draw(title, pad, pad + 30 + 17, opacity);
  gfx_.draw(text, pad, pad + 30 + 17 + title.h + 17, opacity);
  gfx_.dc()->SetTransform(D2D1::Matrix3x2F::Identity());
}

void Viewer::drawTip(double t) {
  if (!tipShown_ || tipText_.empty()) return;
  auto* dc = gfx_.dc();
  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  // A long one (a file's path) takes the lines it needs.
  const float wide = gfx_.textWidth(tipText_, 11.5f, Weight::Regular);
  const Baked label = gfx_.text(tipText_, 11.5f, Weight::Regular, kWhite, false, false, wide > 300 ? 300.f : 0,
                                DWRITE_TEXT_ALIGNMENT_LEADING, 16);
  const float w = label.w + 20, h = label.h + 6;
  const RectF& a = tipAnchor_;
  // Under what the mouse rests on, or above it near the bottom edge.
  const bool above = a.bottom() + 14 + h > H;
  const float x = std::min(std::max(a.cx(), w / 2 + 6), W - w / 2 - 6);
  const float y = above ? a.y - 6 - h : a.bottom() + 6;
  const float e = float(tipIn_.value(t));
  const float sc = 0.9f + 0.1f * e;
  const auto world = D2D1::Matrix3x2F::Translation(std::round(x - w / 2), std::round(y)) *
                     D2D1::Matrix3x2F::Scale(sc, sc, {x, above ? y + h : y});
  dc->SetTransform(world);
  const float opacity = clamp01(e);
  const Shape shape{w, h, h / 2};
  gfx_.draw(gfx_.shadows(shape, {{0, 4, 12, -2, rgba(0, 0, 0, 0.35f)}}), 0, 0, opacity);
  dc->FillGeometry(gfx_.shapeGeometry(shape).Get(), gfx_.solid(rgba(16, 22, 30, 0.88f * opacity)));
  gfx_.draw(label, 10, std::round((h - label.h) / 2), opacity);
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

// ---------------------------------------------------------------------------------------------
// The menu, the notice and the dialogs, in the viewer's «humo» glass with white ink
// (viewer.css: .viewer-shell .context-menu, .toast, .modal).

// A button of the viewer: a pill of bubble (.secondary-button) or, to confirm, the orb
// (.primary-button). Drawn in the current transform.
void Viewer::drawPill(const RectF& r, const std::wstring& label, bool orb, float hover, float opacity, const char* icon,
                      float size, float iconScale, const D2D1_COLOR_F* iconInk) {
  drawPillGlass(r, orb, hover, opacity);
  drawPillLabel(r, label, orb, opacity, icon, size, iconScale, iconInk);
}

void Viewer::drawPillGlass(const RectF& r, bool orb, float hover, float opacity) {
  auto* dc = gfx_.dc();
  const Palette& P = palette(settings_.dark);
  D2D1_MATRIX_3X2_F world;
  dc->GetTransform(&world);
  const Shape shape{r.w, r.h, r.h / 2};
  const auto at = D2D1::Matrix3x2F::Translation(r.x, r.y) * *D2D1::Matrix3x2F::ReinterpretBaseType(&world);
  if (orb) {
    dc->SetTransform(at);
    const RectF box{0, 0, r.w, r.h};
    gfx_.draw(gfx_.shadows(shape, P.outer), 0, 0, opacity);
    auto geom = gfx_.shapeGeometry(shape);
    dc->FillGeometry(geom.Get(), gfx_.radialCircle(box, 0.5f, 1.15f, {{0, P.orbA}, {0.7f, P.orbB}}, opacity).Get());
    dc->FillGeometry(geom.Get(), gfx_.linear(box, 180,
                                             {{0, rgba(255, 255, 255, .5f + .1f * hover)},
                                              {.5f, rgba(255, 255, 255, .06f)},
                                              {.5001f, kClear},
                                              {1, kClear}},
                                             opacity)
                                     .Get());
    dc->DrawGeometry(gfx_.shapeGeometry(shape, -0.5f).Get(), gfx_.solid(rgba(255, 255, 255, .65f * opacity)), 1);
  } else {
    drawGlassPanel(r, r.h / 2, opacity, at);
    if (hover > 0) dc->FillGeometry(gfx_.shapeGeometry(shape).Get(), gfx_.solid(withAlpha(P.hover, hover * opacity)));
  }
  dc->SetTransform(world);
}

void Viewer::drawPillLabel(const RectF& r, const std::wstring& label, bool orb, float opacity, const char* icon, float size,
                           float iconScale, const D2D1_COLOR_F* iconInk) {
  auto* dc = gfx_.dc();
  const Palette& P = palette(settings_.dark);
  D2D1_MATRIX_3X2_F world;
  dc->GetTransform(&world);
  const auto at = D2D1::Matrix3x2F::Translation(r.x, r.y) * *D2D1::Matrix3x2F::ReinterpretBaseType(&world);
  const D2D1_COLOR_F ink = orb ? P.orbInk : P.ink;
  const bool shadow = !orb || !settings_.dark;
  dc->SetTransform(at);
  const Baked text = gfx_.text(label, size, Weight::Semibold, ink, shadow);
  float x = std::round((r.w - text.w - (icon ? 15 + 8 : 0)) / 2);
  if (icon) {
    if (iconScale != 1)
      dc->SetTransform(D2D1::Matrix3x2F::Scale(iconScale, iconScale, {x + 7.5f, r.h / 2}) * at);
    gfx_.draw(gfx_.icon(icon, 15, iconInk ? *iconInk : ink, false, shadow), x, std::round(r.h / 2 - 7.5f), opacity);
    dc->SetTransform(at);
    x += 15 + 8;
  }
  gfx_.draw(text, x, std::round((r.h - text.h) / 2), opacity);
  dc->SetTransform(world);
}

void Viewer::drawMenu(double t) {
  if (!menu_.isOpen()) return;
  const Palette& P = palette(settings_.dark);
  auto* dc = gfx_.dc();
  MenuLook look;
  look.text = P.ink;
  look.icon = P.ink;
  look.iconAlpha = 0.75f;
  look.hover = P.hover;
  look.line = P.line;
  look.keyFill = P.selA;
  look.keyText = kWhite;
  look.inkShadow = true;
  look.capsule = [this](const RectF& lane) { drawCapsule(lane, 1); };
  look.background = [this, dc, &P](const RectF& box, float opacity) {
    D2D1::Matrix3x2F world;
    dc->GetTransform(&world);
    drawGlassPanel(box, 12, opacity, world);
    // ::before, the soap-bubble shine along its top.
    dc->SetTransform(world);
    const RectF shine{box.w * 0.08f, 3, box.w * 0.84f, 16};
    dc->FillEllipse(D2D1::Ellipse({shine.cx(), shine.cy()}, shine.w / 2, shine.h / 2),
                    gfx_.linear(shine, 180, {{0, rgba(255, 255, 255, P.shine)}, {1, rgba(255, 255, 255, 0)}}, opacity).Get());
  };
  menu_.draw(gfx_, look, t, menuHotPanel_, menuHotItem_, menuDownPanel_, menuDownItem_);
}

void Viewer::drawNotice(double t) {
  if (!noticeShown_ || notice_.empty()) return;
  auto* dc = gfx_.dc();
  const Palette& P = palette(settings_.dark);
  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  // As wide as its text, at most 80 % of the screen (max-width: 80vw).
  const float room = W * 0.8f - 18 - 16 - 10 - 18;
  const float textW = std::min(room, std::ceil(gfx_.textWidth(notice_, 12, Weight::Regular)) + 1);
  const Baked text = gfx_.text(notice_, 12, Weight::Regular, P.ink, true, false, textW);
  const float h = std::max(16.f, text.h) + 22, w = 18 + 16 + 10 + textW + 18;
  const RectF r{std::round((W - w) / 2), std::round(H - 105 - h), w, h};
  drawGlassPanel(r, 8, 1, D2D1::Matrix3x2F::Translation(r.x, r.y));
  const D2D1_POINT_2F c{18 + 8, h / 2};
  if (noticeKind_ == NoticeKind::Busy) {
    // .spinner: a white ring at 25 % with its top quarter white, turning once every 0.8 s.
    dc->DrawEllipse(D2D1::Ellipse(c, 6, 6), gfx_.solid(rgba(255, 255, 255, .25f)), 2);
    const auto arc = ringArc(gfx_.factory(), {c.x - 4.24f, c.y - 4.24f}, {c.x + 4.24f, c.y - 4.24f}, 6);
    const float turn = gCalm ? 0.f : float(std::fmod(t / kSpinTurn, 1.0) * 360);
    dc->SetTransform(D2D1::Matrix3x2F::Rotation(turn, c) * D2D1::Matrix3x2F::Translation(r.x, r.y));
    dc->DrawGeometry(arc.Get(), gfx_.solid(kWhite), 2);
    dc->SetTransform(D2D1::Matrix3x2F::Translation(r.x, r.y));
  } else {
    const bool error = noticeKind_ == NoticeKind::Error;
    gfx_.draw(gfx_.icon(error ? "circle_alert" : "check", 16, error ? P.danger : P.ink, false, true), 18, h / 2 - 8);
  }
  gfx_.draw(text, 18 + 16 + 10, std::round((h - text.h) / 2));
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

void Viewer::drawDialog(double t) {
  if (dialog_.kind == DialogKind::Ask) {
    drawAsk(t);
    return;
  }
  layoutDialog();
  auto* dc = gfx_.dc();
  const Palette& P = palette(settings_.dark);
  const RectF& r = dialog_.r;
  // The card pops in from 92 % and 10 px lower, as the library's dialogs do.
  const float e = float(dialog_.in.value(t));
  const float k = 0.92f + 0.08f * e;
  const float opacity = clamp01(dialog_.in.progress(t) * 2.2);
  const auto world = D2D1::Matrix3x2F::Scale(k, k, {r.cx(), r.cy()}) * D2D1::Matrix3x2F::Translation(0, 10 * (1 - e));
  drawGlassPanel(r, 12, opacity, D2D1::Matrix3x2F::Translation(r.x, r.y) * world);
  dc->SetTransform(world);
  const float x = r.x + 30;
  float y = r.y + 30;
  const bool naming = dialog_.kind == DialogKind::Name;
  const Baked title = gfx_.text(naming ? say::newAlbum() : say::resize(), 20, Weight::Semibold, P.ink, true);
  gfx_.draw(title, x, y + std::round((27 - title.h) / 2), opacity);
  y += 27 + 8;
  // The close button.
  {
    const RectF& c = dialog_.close;
    const float h = float(dialog_.hover[kDlgClose].value(t));
    if (h > 0) dc->FillRoundedRectangle(D2D1::RoundedRect(c.d2d(), 6, 6), gfx_.solid(withAlpha(P.hover, h * opacity)));
    gfx_.draw(gfx_.icon("x", 20, P.ink, false, true), c.cx() - 10, c.cy() - 10, opacity);
  }
  const bool off = naming ? drawNameBody(y, opacity, t) : drawResizeBody(world, y, opacity, t);
  drawPill(dialog_.cancel, say::cancel(), false, float(dialog_.hover[kDlgCancel].value(t)), opacity);
  // A button that cannot act shows at 35 % (button:disabled).
  drawPill(dialog_.ok, naming ? say::create() : say::saveMore(), true, off ? 0.f : float(dialog_.hover[kDlgOk].value(t)),
           opacity * (off ? .35f : 1.f));
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

// The dialog's text field, faded with the card.
void Viewer::drawDialogField(bool invalid, float opacity, double t) {
  auto* dc = gfx_.dc();
  const Palette& P = palette(settings_.dark);
  const FieldLook look{P.well, P.line, P.border, P.glow, P.ink, withAlpha(P.selA, 0.9f), P.danger};
  dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                       D2D1::IdentityMatrix(), opacity),
                nullptr);
  ::drawField(gfx_, dialog_.field, look, true, t, invalid, gCalm);
  dc->PopLayer();
}

// "Nuevo álbum" under its title (`y`): the name and what is wrong with it. True while the name is empty.
bool Viewer::drawNameBody(float y, float opacity, double t) {
  const Palette& P = palette(settings_.dark);
  const float x = dialog_.r.x + 30, inner = dialog_.r.w - 60;
  const Baked label = gfx_.text(say::name(), 12, Weight::Semibold, P.ink, true);
  gfx_.draw(label, x, y + std::round((16 - label.h) / 2), opacity);
  drawDialogField(!dialog_.problem.empty(), opacity, t);
  if (!dialog_.problem.empty()) {
    const Baked problem = gfx_.text(dialog_.problem, 12, Weight::Regular, P.danger, true, false, inner);
    gfx_.draw(problem, x, dialog_.field.box.bottom() + 22 - 12, opacity);
  }
  return dialog_.field.text.find_first_not_of(L" \t") == std::wstring::npos;
}

// "Cambiar tamaño" under its title (`y`): the photo's size, the three sizes and the width, with the
// height it gives. True while no width is set.
bool Viewer::drawResizeBody(const D2D1::Matrix3x2F& world, float y, float opacity, double t) {
  const Palette& P = palette(settings_.dark);
  const float x = dialog_.r.x + 30, inner = dialog_.r.w - 60;
  const Baked line = gfx_.text(nameOf(dialog_.path) + L" · " + thousands(dialog_.width) + L" × " +
                                   thousands(dialog_.height) + L" px",
                               12, Weight::Regular, P.muted, true, false, inner);
  gfx_.draw(line, x, y, opacity);
  const UINT width = resizeWidth();
  drawSizeChoice(world, width, opacity, t);
  const RectF& f = dialog_.field.box;
  const Baked ancho = gfx_.text(say::width(), 12, Weight::Semibold, P.ink, true);
  gfx_.draw(ancho, x, std::round(f.cy() - ancho.h / 2), opacity);
  drawDialogField(false, opacity, t);
  const UINT high = width ? std::max<UINT>(1, UINT(std::lround(double(dialog_.height) * width / dialog_.width))) : 0;
  const Baked tall = gfx_.text(L"× " + (width ? thousands(high) : std::wstring(L"—")) + L" px", 12, Weight::Regular,
                               P.muted, true);
  gfx_.draw(tall, f.right() + 8, std::round(f.cy() - tall.h / 2), opacity);
  return !width;
}

// .choice: a well with the three sizes; the one that matches the width carries the accent.
void Viewer::drawSizeChoice(const D2D1::Matrix3x2F& world, UINT width, float opacity, double t) {
  auto* dc = gfx_.dc();
  const Palette& P = palette(settings_.dark);
  const RectF& c = dialog_.choice;
  const auto well = D2D1::RoundedRect(c.d2d(), 8, 8);
  dc->FillRoundedRectangle(well, gfx_.solid(withAlpha(P.well, opacity)));
  dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(c.x + .5f, c.y + .5f, c.right() - .5f, c.bottom() - .5f), 7.5f, 7.5f),
                           gfx_.solid(withAlpha(P.line, opacity)), 1);
  static const int presets[3] = {25, 50, 75};
  const float cw = (c.w - 8) / 3;
  int matched = -1;
  for (int i = 0; i < 3; i++)
    if (width && UINT(std::lround(dialog_.width * presets[i] / 100.0)) == width) matched = i;
  // .choice-indicator: it slides from the last size it marked; with none it hides.
  if (matched >= 0 && matched != dialog_.lastOn) {
    if (dialog_.lastOn < 0) dialog_.at.set(matched);
    else dialog_.at.go(matched, 0.45, kSpring);
  }
  dialog_.lastOn = matched;
  for (int i = 0; i < 3; i++) {
    const RectF slot{c.x + 4 + i * cw, c.y + 4, cw, 26};
    const bool on = i == matched;
    const RectF b = on ? RectF{c.x + 4 + float(dialog_.at.value(t)) * cw, c.y + 4, cw, 26} : slot;
    if (on) {
      const Shape pill{b.w, b.h, 6};
      dc->SetTransform(D2D1::Matrix3x2F::Translation(b.x, b.y) * world);
      gfx_.draw(gfx_.shadows(pill, P.outer), 0, 0, opacity);
      dc->FillGeometry(gfx_.shapeGeometry(pill).Get(),
                       gfx_.linear({0, 0, b.w, b.h}, 160, {{0, P.selA}, {1, P.selB}}, opacity).Get());
      gfx_.draw(gfx_.shadows(pill, P.inset), 0, 0, opacity);
      dc->DrawGeometry(gfx_.shapeGeometry(pill, -0.5f).Get(), gfx_.solid(withAlpha(P.border, opacity)), 1);
      dc->SetTransform(world);
    }
    const float h = float(dialog_.hover[kDlgChoice0 + i].value(t));
    const Baked label = gfx_.text(std::to_wstring(presets[i]) + say::percent(), 11, Weight::Semibold,
                                  on ? kWhite : mix(P.muted, kWhite, h), true);
    gfx_.draw(label, std::round(slot.cx() - label.w / 2), std::round(slot.cy() - label.h / 2), opacity);
  }
}
