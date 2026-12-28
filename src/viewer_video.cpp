// Videos in the viewer: the player behind the one on show, its controls (the seek bar, the volume,
// the orb that plays, the speed), its keys and its menu, as Chrono 1's VideoControls.svelte,
// videoMenu.ts and the video parts of Viewer.svelte.
#include "actions.h"
#include "store.h"
#include "viewer.h"
#include "viewer_look.h"

#include <shlobj.h>

namespace {

constexpr double kBothWays = 0.3;  // seconds within which a media key from both ways is one press

std::wstring percent(double volume) { return std::to_wstring(std::lround(volume * 100)) + say::percent(); }

// A cue's text out of ASS's notation, and the parts of it in italics.
struct Caption {
  std::wstring text;
  std::vector<DWRITE_TEXT_RANGE> slanted;
};

// \\N is a new line, \\h a space, {\\i1} and {\\i0} the italics; the rest goes.
Caption captionOf(const std::wstring& cue) {
  Caption caption;
  std::wstring& text = caption.text;
  int from = -1;
  auto upright = [&] {
    if (from >= 0 && int(text.size()) > from) caption.slanted.push_back({UINT32(from), UINT32(text.size() - from)});
    from = -1;
  };
  for (size_t i = 0; i < cue.size(); i++) {
    if (cue[i] == L'{') {
      const size_t end = cue.find(L'}', i);
      if (end == std::wstring::npos) break;
      const std::wstring tags = cue.substr(i, end - i);
      if (tags.find(L"\\i1") != std::wstring::npos && from < 0) from = int(text.size());
      if (tags.find(L"\\i0") != std::wstring::npos || tags.find(L"\\r") != std::wstring::npos) upright();
      i = end;
    } else if (cue[i] == L'\\' && i + 1 < cue.size() && wcschr(L"Nnh{}", cue[i + 1])) {
      const wchar_t c = cue[++i];
      text += c == L'h' ? L'\u00A0' : c == L'{' || c == L'}' ? c : L'\n';
    } else if (cue[i] == L'\n') {
      upright();  // the next line is another subtitle
      text += L'\n';
    } else if (cue[i] != L'\r' && cue[i] != 0x2060) {
      text += cue[i];
    }
  }
  upright();
  while (!text.empty() && iswspace(text.back())) text.pop_back();
  for (auto& r : caption.slanted)
    r.length = std::min(r.length, UINT32(text.size()) - std::min(UINT32(text.size()), r.startPosition));
  return caption;
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// The player and the file on show

void Viewer::wirePlayer() {
  player_.onReady = [this] { videoReady(); };
  player_.onFailed = [this](const std::wstring& reason) {
    if (closing_) return;
    broken(reason);
  };
  player_.onLost = [this] {
    keepPlace();
    player_.deviceLost();
    load(entrance_);
  };
  player_.onProblem = [this](const std::wstring& text) { notify(text, NoticeKind::Error); };
  player_.onEnded = [this] { videoEnded(); };
  player_.onChange = [this] {
    // A video that waits shows the spinner only past 0.3 s: most seeks are shorter.
    if (player_.waitingSince > 0) SetTimer(hwnd_, kTimerWait, 320, nullptr);
    if (wasPlaying_ && !player_.playing) rememberPlace();
    // Paused by whatever means its controls come up, and once it plays again they may hide.
    if (wasPlaying_ != player_.playing && !closing_) wake();
    wasPlaying_ = player_.playing;
    tellMedia();
    dirty_ = true;
  };
}

void Viewer::loadVideo() {
  // Each video starts with its own shape, at normal speed, unless its engine started over.
  again_ = std::exchange(kept_, std::nullopt);
  aspect_ = again_ ? again_->aspect : 0;
  cover_ = again_ && again_->cover;
  autoplay_ = again_ ? again_->playing : chained_ || !settings_.noAutoplay;
  // A long one goes on from where it was left.
  resumed_ = again_ || settings_.noResume ? 0 : store().resumeAt(current_.path);
  wasPlaying_ = false;
  player_.load(hwnd_, gfx_, current_.path, again_ ? again_->at : resumed_, hidden_);
}

void Viewer::keepPlace() {
  if (!video_) return;
  // Started over again before it was ready, it goes on from the same place as the first time.
  kept_ = player_.ready() ? Kept{player_.time, player_.playing, rotation_, aspect_, cover_} : again_;
  player_.keep();
}

void Viewer::videoReady() {
  if (closing_ || !video_) return;
  auto p = std::make_shared<Photo>();
  p->path = current_.path;
  p->ok = p->video = true;
  p->pw = player_.width;
  p->ph = player_.height;
  show(p);
  if (again_ && again_->rotation) {
    rotation_ = again_->rotation;
    fit(true);
  }
  if (mini_) placeMini(false);  // the next video may have another shape
  if (resumed_ > 0 && player_.time > 1) notify(say::with(say::resumesAt, formatTime(resumed_)));
  if (autoplay_) player_.play();
  tellMedia();
  wake();
  updateHover(mouseX_, mouseY_);
}

void Viewer::rememberPlace() {
  // Chrono 1's rules: only the videos of two minutes or more, and none left at its start or its end.
  const double length = player_.duration, at = player_.time;
  if (!video_ || !player_.ready() || settings_.noResume || length < 120) return;
  const bool done = player_.ended || at > length - 15 || at > length * 0.95;
  if (store().setResume(current_.path, done || at < 10 ? 0 : std::floor(at))) store().save();
}

void Viewer::videoEnded() {
  ended_ = true;
  wake();
}

void Viewer::moveOn() {
  ended_ = false;
  if (!video_ || !player_.ended) return;  // (it may have been played or moved again meanwhile)
  // What follows plays, even when Ajustes has videos wait for Reproducir.
  chained_ = true;
  if (playing_) {
    navigate(1);
  } else if (afterEnd_ == Settings::AfterEnd::Next && files_.size() > 1) {
    if (shuffle_) {
      int next = int(GetTickCount64() % (files_.size() - 1));
      if (next >= index_) next++;
      go(next, Entrance::Next);
    } else {
      navigate(1);
    }
  }
  chained_ = false;
}

void Viewer::videoTarget() {
  // At rest mpv draws each frame in the very pixels it takes (sharper than scaling it after), up
  // to what the screen or the video itself has; while it zooms, the last size is scaled.
  if (!photo_ || !photo_->video || moving_ || drag_ || closing_) return;
  const double s = gfx_.scale();
  double w = baseW() * scale_ * s, h = baseH() * scale_ * s;
  const double screen = double(gfx_.widthDip()) * s * gfx_.heightDip() * s;
  const double most = std::max(screen * 1.5, double(photo_->pw) * photo_->ph);
  const double k = std::min(1.0, std::sqrt(most / std::max(1.0, w * h)));
  const int turn = player_.drawsSubtitles() ? (rotation_ % 360 + 360) % 360 : 0;
  if (turn % 180) std::swap(w, h);
  player_.setTarget(UINT(std::lround(w * k)), UINT(std::lround(h * k)), turn);
}

bool Viewer::idle() const {
  return video_ && player_.playing && !awake_ && controls_.to < 0.5 && !showInfo_ && !showOrder_ && !menu_.isOpen() &&
         dialog_.kind == DialogKind::None && !closing_;
}

void Viewer::setAfterEnd(Settings::AfterEnd mode) {
  afterEnd_ = mode;
  player_.setLoop(mode == Settings::AfterEnd::Repeat);
}

void Viewer::setAspect(double ratio) {
  aspect_ = ratio;
  if (mini_) placeMini(false);
  if (fitted_) fit(true);
  dirty_ = true;
}

void Viewer::setCover(bool on) {
  cover_ = on;
  fit(true);
}

// ---------------------------------------------------------------------------------------------
// The mini player

void Viewer::setMini(bool on) {
  if (on == mini_ || (on && (!video_ || !loaded_ || closing_))) return;
  showInfo_ = showOrder_ = false;
  if (menu_.isOpen()) menu_.close();
  hideTip();
  focus_ = -1;
  stopMotion();
  if (on) setFullscreen(false);
  land();
  mini_ = on;
  miniPress_.reset();
  if (on) {
    placeMini(true);
  } else {
    SetWindowPos(hwnd_, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    placeOnWorkArea();
  }
  // At once, like the window's size.
  cinema_.set(onBlack() ? 1 : 0);
  if (loaded_) fit(true);
  approach(-10000, -10000);
  updateHover(-10000, -10000);
  wake();
}

void Viewer::placeMini(bool corner) {
  // Shaped like the video as it shows, 420 px wide, over the other windows: in the bottom right corner
  // of the screen, or (when its shape changes) growing from the corner it has now.
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi);
  const RECT& area = mi.rcWork;
  const double s = gfx_.scale(), margin = std::round(20 * s);
  double shape = baseW() > 0 && baseH() > 0 ? (swapped() ? baseH() / baseW() : baseW() / baseH()) : 16 / 9.0;
  shape = std::min(3.0, std::max(0.4, shape));
  const double h = std::min(std::round(std::round(420 * s) / shape), (area.bottom - area.top) * 0.6);
  const int w = int(std::round(std::min(std::round(420 * s), h * shape))), t = int(h);
  RECT now{};
  GetWindowRect(hwnd_, &now);
  double right = corner ? area.right - margin : now.right, bottom = corner ? area.bottom - margin : now.bottom;
  right = std::max<double>(area.left + w, std::min<double>(right, area.right));
  bottom = std::max<double>(area.top + t, std::min<double>(bottom, area.bottom));
  SetWindowPos(hwnd_, HWND_TOPMOST, int(right) - w, int(bottom) - t, w, t, SWP_NOACTIVATE);
}

void Viewer::dragMini(POINT at, bool held) {
  if (!held) {  // a lost button-up must not leave the window following the mouse
    miniPress_.reset();
    actions::freeMouse(hwnd_);
    return;
  }
  MiniPress& p = *miniPress_;
  if (std::hypot(at.x - p.at.x, at.y - p.at.y) > 4) p.moved = true;
  if (p.moved) {
    RECT w;
    GetWindowRect(hwnd_, &w);
    SetWindowPos(hwnd_, nullptr, at.x - int(p.fx * (w.right - w.left)), at.y - int(p.fy * (w.bottom - w.top)), 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
  }
  wake();
}

// ---------------------------------------------------------------------------------------------
// A frame as an image

void Viewer::grabFrame(bool save) {
  if (!loaded_ || !player_.ready()) {
    notify(say::noFrameYet(), NoticeKind::Error);
    return;
  }
  if (save) player_.pause();
  shot_ = {current_.path, player_.time, save};
  player_.grabFrame();
}

// ---------------------------------------------------------------------------------------------
// The keyboard's media keys and Windows' media panel

void Viewer::tellMedia() {
  // (A hidden test stays out of Windows' panel, unless it is what it tests.)
  if (!video_ || !player_.ready() || closing_ || (hidden_ && !GetEnvironmentVariableW(L"CHRONO2_MEDIA", nullptr, 0))) return;
  media_.update(hwnd_, {current_.name, player_.playing, files_.size() > 1, player_.time, player_.duration, player_.rate});
}

bool Viewer::mediaKey(MediaKey key, double seconds, bool fromWindows) {
  // For a video alone: with a photo on show the keys stay with whatever plays music.
  if (key == MediaKey::None || !video_ || closing_) return false;
  // One press may come both from the keyboard and from Windows' panel.
  const bool again = now() - lastKeyAt_ < kBothWays && fromWindows != lastFromWindows_;
  if (again && key != MediaKey::Seek) return true;
  lastKeyAt_ = now();
  lastFromWindows_ = fromWindows;
  switch (key) {
    case MediaKey::Play: player_.play(); break;
    case MediaKey::Pause: player_.pause(); break;
    case MediaKey::Toggle: player_.toggle(); break;
    case MediaKey::Stop: player_.rewind(); break;
    case MediaKey::Forward: player_.skip(10); break;
    case MediaKey::Back: player_.skip(-10); break;
    case MediaKey::Seek: player_.seek(seconds); break;
    case MediaKey::Next:
    case MediaKey::Previous:
      if (dialog_.kind == DialogKind::None) navigate(key == MediaKey::Next ? 1 : -1);
      break;
    default: break;
  }
  dirty_ = true;
  return true;
}

// ---------------------------------------------------------------------------------------------
// Keys

void Viewer::flash(const std::wstring& text) {
  osd_ = text;
  osdAt_ = now();
  dirty_ = true;
}

void Viewer::skipBy(double seconds) {
  player_.skip(seconds);
  flash((seconds > 0 ? L"+" : L"−") + std::to_wstring(int(std::fabs(seconds))) + L" s");
}

void Viewer::volumeBy(double delta) {
  player_.setVolume((player_.muted ? 0 : player_.volume) + delta);
  flash(say::with(say::volumeAt, percent(player_.volume)));
}

void Viewer::setRate(double rate) { player_.setRate(rate); }

void Viewer::stepRate(int direction) {
  const int count = int(std::size(kRates));
  int at = 0;
  for (int i = 0; i < count; i++)
    if (kRates[i] == player_.rate) at = i;
  const double next = kRates[std::min(count - 1, std::max(0, at + direction))];
  setRate(next);
  flash(next == 1 ? std::wstring(say::normalSpeed()) : say::with(say::speedAt, rateName(next)));
}

bool Viewer::videoKey(WPARAM vk, bool repeat) {
  if (!video_ || !loaded_) return false;
  switch (vk) {
    case VK_SPACE:
      if (!repeat) player_.toggle();
      wake();
      return true;
    case VK_RIGHT: skipBy(5); return true;
    case VK_LEFT: skipBy(-5); return true;
    case VK_UP: volumeBy(0.05); return true;
    case VK_DOWN: volumeBy(-0.05); return true;
    case VK_HOME: player_.seek(0); return true;
    case VK_END: player_.seek(player_.duration); return true;
  }
  return false;
}

bool Viewer::videoChar(wchar_t c, bool repeat) {
  if (!video_ || !loaded_) return false;
  if (c >= L'0' && c <= L'9') {
    player_.seek(player_.duration * (c - L'0') / 10);
    return true;
  }
  switch (towlower(c)) {
    case L'k':
      if (!repeat) player_.toggle();
      wake();
      return true;
    case L'l': skipBy(10); return true;
    case L'j': skipBy(-10); return true;
    case L'm':
      if (repeat) return true;
      player_.toggleMute();
      flash(player_.muted ? std::wstring(say::muted()) : say::with(say::volumeAt, percent(player_.volume)));
      return true;
    case L',': player_.frameStep(-1); return true;
    case L'.': player_.frameStep(1); return true;
    case L'[': stepRate(-1); return true;
    case L']': stepRate(1); return true;
    case L'p':
      if (!repeat) setMini(!mini_);
      return true;
    case L's':
      if (!repeat) player_.rewind();
      wake();
      return true;
  }
  return false;
}

// ---------------------------------------------------------------------------------------------
// The toolbar: sound, ‹ the orb that plays ›, and the rest. The mini player keeps only the orb
// and the way back.

void Viewer::buildVideoBubbles() {
  // (The volume's rail takes the second turn to come in.)
  const BubbleDef defs[] = {
      {Act::Mute, "volume_2", 17, say::muteTip(), 0},
      {Act::Prev, "chevron_left", 22, say::previousFileTip(), 2},
      {Act::Play, "play", 22, say::playTip(), 3},
      {Act::Next, "chevron_right", 22, say::nextFileTip(), 4},
      {Act::Subtitles, "captions", 17, say::subtitles(), 5},
      {Act::Settings, "sliders_horizontal", 17, say::speedAudioOrderTip(), 6},
      {Act::Fullscreen, "maximize", 16, say::fullScreenTip(), 7},
      {Act::Mini, "picture_in_picture_2", 16, say::miniPlayerTip(), 8},
      {Act::Info, "info", 17, say::videoInformationTip(), 9},
  };
  bubbles_.clear();
  for (auto& d : defs) {
    Bubble b = toolbarBubble(d);
    if (d.act == Act::Play) b.orb = true, b.w = b.h = kOrbSide, b.filledIcon = true;
    bubbles_.push_back(b);
  }
  buildCloseBubble();
}

void Viewer::layoutVideo() {
  const float W = gfx_.widthDip();
  const float w = mini_ ? W - 20 : std::min(720.f, W - 48);
  seekBar_ = {std::round((W - w) / 2), toolbar_.y - 10 - 30, w, 30};
  if (mini_) seekBar_ = {10, toolbar_.y - 6 - 24, w, 24};
  // The times at both ends, as wide as the longest one will get.
  const float tw = std::max(38.f, std::ceil(gfx_.textWidth(formatTime(player_.duration), 11, Weight::Semibold, true)));
  seekTrack_ = {seekBar_.x + 15 + tw + 10, seekBar_.y + 4, w - 2 * (15 + tw + 10), 22};
  if (mini_) seekTrack_ = {seekBar_.x + 11, seekBar_.y + 1, w - 22, 22};
  const RectF& mute = bubbles_[0].rect;
  volumeTrack_ = mini_ ? RectF{} : RectF{mute.right() + 6, mute.cy() - 11, 76, 22};
  // The rail under the mouse (or the keys) thickens, and the bar's thumb comes out.
  const bool seeking = hotTrack_ == kSeek || heldTrack_ == kSeek || focus_ == kFocusSeek;
  railSeek_.go(seeking ? 1 : 0.67, 0.3, kSpring);
  railVolume_.go(hotTrack_ == kVolume || heldTrack_ == kVolume || focus_ == kFocusVolume ? 1 : 0.67, 0.3, kSpring);
  thumb_.go(heldTrack_ == kSeek ? 1.25 : seeking ? 1 : 0.6, 0.35, kSpring);
  placeSubtitles();
}

int Viewer::trackAt(float x, float y) const {
  if (closing_ || drag_) return 0;
  if (showInfo_ && infoMax_ > 0 && infoBar_.contains(x, y)) return kInfoBar;
  if (controls_.to < 0.5) return 0;
  if (showOrder_ && panelMax_ > 0 && panelBar_.contains(x, y)) return kPanelBar;
  if (!barVideo_ || !loaded_) return 0;
  return seekTrack_.contains(x, y) ? kSeek : volumeTrack_.contains(x, y) ? kVolume : 0;
}

double Viewer::seekAt(float x) const {
  return clamp01((x - seekTrack_.x) / std::max(1.f, seekTrack_.w)) * player_.duration;
}

bool Viewer::trackMouse(UINT msg, float x, float y) {
  if (msg == WM_LBUTTONDOWN) {
    const int track = trackAt(x, y);
    if (!track || (track == kSeek && player_.duration <= 0)) return false;
    heldTrack_ = track;
    actions::holdMouse(hwnd_);
    hoverAt_ = seekAt(x);
    panelGrab_ = y - (track == kInfoBar ? infoBar_ : panelBar_).y;
    if (track == kSeek) {
      scrub_ = hoverAt_;
      player_.seek(scrub_);
      lastSeek_ = now();
    }
  } else {
    if (hotTrack_ == kSeek || heldTrack_ == kSeek) hoverAt_ = seekAt(x);
    if (!heldTrack_) return false;
    // The video follows the drag, every 60 ms at most.
    if (heldTrack_ == kSeek) {
      scrub_ = hoverAt_;
      if (msg == WM_LBUTTONUP || now() - lastSeek_ > 0.06) {
        player_.seek(scrub_);
        lastSeek_ = now();
      }
    }
  }
  // A panel follows its capsule along the lane.
  const auto follow = [&](Tween& scroll, const RectF& panel, const RectF& capsule, float most) {
    const float room = panel.h - 8 - capsule.h;
    if (room > 0) scroll.set(std::min(most, std::max(0.f, (y - panelGrab_ - panel.y - 4) / room * most)));
  };
  if (heldTrack_ == kPanelBar) follow(panelScroll_, orderRect_, panelBar_, panelMax_);
  if (heldTrack_ == kInfoBar) follow(infoScroll_, infoRect_, infoBar_, infoMax_);
  if (heldTrack_ == kVolume)
    player_.setVolume(double((x - volumeTrack_.x) / volumeTrack_.w) * player_.maxVolume());
  if (msg == WM_LBUTTONUP) {
    heldTrack_ = 0;
    scrub_ = -1;
    actions::freeMouse(hwnd_);
    updateHover(x, y);
    wake();
  }
  setCursor();
  dirty_ = true;
  return true;
}

// ---------------------------------------------------------------------------------------------
// Drawing

void Viewer::drawRail(const RectF& track, float played, float thick, float opacity, bool focused) {
  auto* dc = gfx_.dc();
  const Palette& P = palette(settings_.dark);
  const float h = 6 * thick;
  const RectF r{track.x, track.cy() - h / 2, track.w, h};
  if (focused) gfx_.rectShadow({r.x - 2, r.y - 2, r.w + 4, r.h + 4}, 10, P.glow, opacity);
  ComPtr<ID2D1RoundedRectangleGeometry> shape;
  gfx_.factory()->CreateRoundedRectangleGeometry(D2D1::RoundedRect(r.d2d(), 3, h / 2), &shape);
  dc->FillGeometry(shape.Get(), gfx_.solid(withAlpha(P.ink, 0.2f * opacity)));
  D2D1::Matrix3x2F world;
  dc->GetTransform(&world);
  dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), shape.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                       D2D1::IdentityMatrix(), opacity),
                nullptr);
  if (played > 0) {
    const RectF p{r.x, r.y, r.w * played, r.h};
    dc->FillRectangle(p.d2d(), gfx_.linear(p, 90, {{0, seekA(settings_.dark)}, {1, seekB(settings_.dark)}}).Get());
  }
  dc->PopLayer();
  dc->SetTransform(world);
}

void Viewer::drawVideoControls(double t) {
  auto* dc = gfx_.dc();
  const Palette& P = palette(settings_.dark);
  const float shown = clamp01(controls_.value(t)), drop = float(drop_.value(t));
  // bub-in: from 14 px lower at 60 %, transparent.
  auto entering = [&](const Tween& in, const RectF& r, float& opacity) {
    const float e = float(in.value(t));
    const float k = 0.6f + 0.4f * e;
    opacity = shown * clamp01(e);
    return D2D1::Matrix3x2F::Scale(k, k, {r.cx(), r.cy()}) * D2D1::Matrix3x2F::Translation(0, 14 * (1 - e) + drop);
  };
  float opacity;
  const auto world = entering(seekIn_, seekBar_, opacity);
  if (opacity > 0.003f) {
    drawGlassPanel(seekBar_, mini_ ? 12.f : 15.f, opacity, D2D1::Matrix3x2F::Translation(seekBar_.x, seekBar_.y) * world);
    dc->SetTransform(world);
    const double length = player_.duration;
    const double at = scrub_ >= 0 ? scrub_ : player_.time;
    auto part = [&](double v) { return length > 0 ? clamp01(v / length) : 0.f; };
    if (!mini_) {
      const Baked from = gfx_.text(formatTime(at), 11, Weight::Semibold, P.ink, true, true);
      const Baked to = gfx_.text(formatTime(length), 11, Weight::Semibold, P.ink, true, true);
      const float timeW = seekTrack_.x - 10 - (seekBar_.x + 15);
      gfx_.draw(from, std::round(seekBar_.x + 15 + (timeW - from.w) / 2), std::round(seekBar_.cy() - from.h / 2), opacity * 0.85f);
      gfx_.draw(to, std::round(seekTrack_.right() + 10 + (timeW - to.w) / 2), std::round(seekBar_.cy() - to.h / 2), opacity * 0.85f);
    }
    drawRail(seekTrack_, part(at), float(railSeek_.value(t)), opacity, focus_ == kFocusSeek);
    for (auto& c : player_.chapters)
      if (c.time > 0 && c.time < length) {
        const float x = seekTrack_.x + seekTrack_.w * part(c.time);
        dc->FillRectangle(D2D1::RectF(x - 1, seekTrack_.cy() - 3, x + 1, seekTrack_.cy() + 3), gfx_.solid(withAlpha(P.ink, 0.45f * opacity)));
      }
    // The thumb.
    const float k = float(thumb_.value(t));
    const D2D1_POINT_2F c{seekTrack_.x + seekTrack_.w * part(at), seekTrack_.cy()};
    dc->SetTransform(D2D1::Matrix3x2F::Scale(k, k, c) * world);
    const RectF ball{c.x - 6.5f, c.y - 6.5f, 13, 13};
    gfx_.draw(gfx_.shadows({13, 13, 6.5f}, {{0, 1, 4, 0, rgba(0, 0, 0, 0.35f)}}), ball.x, ball.y, opacity);
    if (focus_ == kFocusSeek) gfx_.draw(gfx_.shadows({13, 13, 6.5f}, {{0, 0, 12, 3, P.glow}}), ball.x, ball.y, opacity);
    const auto circle = D2D1::Ellipse(c, 6.5f, 6.5f);
    dc->FillEllipse(circle, gfx_.linear(ball, 90, {{0, seekA(settings_.dark)}, {1, seekB(settings_.dark)}}, opacity).Get());
    dc->FillEllipse(circle, gfx_.linear(ball, 180,
                                        {{0, rgba(255, 255, 255, 0.7f)}, {0.55f, rgba(255, 255, 255, 0.1f)}, {0.5501f, kClear}, {1, kClear}},
                                        opacity).Get());
    dc->DrawEllipse(D2D1::Ellipse(c, 6, 6), gfx_.solid(rgba(255, 255, 255, 0.85f * opacity)), 1);
  }
  const auto volume = entering(volumeIn_, volumeTrack_, opacity);
  if (opacity > 0.003f && !mini_) {
    dc->SetTransform(volume);
    drawRail(volumeTrack_, player_.muted ? 0.f : clamp01(player_.volume / player_.maxVolume()), float(railVolume_.value(t)),
             opacity, focus_ == kFocusVolume);
  }
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

void Viewer::dropBoard() {
  if (board_) board_->quit = true;
  board_.reset();
  boardBitmaps_.clear();
}

void Viewer::drawSeekPreview(double t) {
  // Over the bar, the moment under the mouse: its picture, its chapter and its time.
  if ((hotTrack_ != kSeek && heldTrack_ != kSeek) || player_.duration <= 0 || !loaded_) return;
  auto* dc = gfx_.dc();
  const Palette& P = palette(settings_.dark);
  ID2D1Bitmap1* picture = nullptr;
  float pw = 0, ph = 0;
  // (A file still being written grows.)
  if (board_ && board_->interval * board_->pictures.size() < player_.duration * 0.8) dropBoard();
  if (!board_) board_ = Storyboard::start(hwnd_, current_, player_.duration, player_.width, player_.height, gfx_.scale());
  const int count = int(board_->pictures.size());
  const int index = std::min(count - 1, int(hoverAt_ / board_->interval));
  board_->wanted = index;
  // While they are made, the closest one there is.
  if (const int at = board_->nearest(index); at >= 0) {
    boardBitmaps_.resize(count);
    auto& bitmap = boardBitmaps_[at];
    if (!bitmap) {
      std::lock_guard lock(board_->mutex);
      dc->CreateBitmap(D2D1::SizeU(board_->w, board_->h), board_->pictures[at].data(), board_->w * 4,
                       D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
                                               D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE)),
                       &bitmap);
    }
    picture = bitmap.Get();
    pw = board_->w / gfx_.scale();
    ph = board_->h / gfx_.scale();
  }
  std::wstring chapter;
  for (auto& c : player_.chapters)
    if (c.time <= hoverAt_) chapter = c.title;
  const Baked time = gfx_.text(formatTime(hoverAt_), 11, Weight::Bold, P.ink, true, true);
  Baked name;
  if (!chapter.empty()) name = gfx_.label(chapter, 10, Weight::Regular, P.ink, 170);
  const float w = std::max({pw, time.w + 12, name.w}) + 10;
  const float h = 10 + time.h + (name ? name.h + 3 : 0) + (picture ? ph + 3 : 0);
  const float x = seekTrack_.x + seekTrack_.w * clamp01(hoverAt_ / player_.duration);
  // (In the mini player the bar's ends are near the window's.)
  const float px = gfx_.scale();
  const float left = std::min(gfx_.widthDip() - 4 - w, std::max(4.f, x - w / 2));
  const RectF r{std::round(left * px) / px, std::round((seekTrack_.y - 10 - h) * px) / px, w, h};
  const float e = float(previewIn_.value(t)), k = 0.9f + 0.1f * e;
  const float opacity = clamp01(e) * clamp01(controls_.value(t));
  const auto world = D2D1::Matrix3x2F::Scale(k, k, {r.cx(), r.cy()}) *
                     D2D1::Matrix3x2F::Translation(0, 10 * (1 - e) + float(drop_.value(t)));
  drawGlassPanel(r, 10, opacity, D2D1::Matrix3x2F::Translation(r.x, r.y) * world);
  dc->SetTransform(world);
  float y = r.y + 5;
  if (picture) {
    const RectF box{std::round((r.cx() - pw / 2) * px) / px, y, pw, ph};
    ComPtr<ID2D1BitmapBrush1> brush;
    dc->CreateBitmapBrush(picture, D2D1::BitmapBrushProperties1(D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP),
                          D2D1::BrushProperties(opacity, D2D1::Matrix3x2F::Scale(1 / px, 1 / px) *
                                                             D2D1::Matrix3x2F::Translation(box.x, box.y)),
                          &brush);
    if (brush) dc->FillRoundedRectangle(D2D1::RoundedRect(box.d2d(), 6, 6), brush.Get());
    y += ph + 3;
  }
  if (name) gfx_.draw(name, std::round(r.cx() - name.w / 2), y, opacity);
  gfx_.draw(time, std::round(r.cx() - time.w / 2), r.bottom() - 5 - time.h, opacity);
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

// ---------------------------------------------------------------------------------------------
// Subtitles. The ones that are only text are drawn here, as Chrono 1 does (.video-subtitles): inside
// the video's bottom edge, sized to its height, and over the controls while those show. They stay
// upright and whole however the video is turned or zoomed. The rest are in mpv's picture.

void Viewer::placeSubtitles() {
  const bool out = controls_.to > 0.5;
  subtitleRise_.go(out ? 1 : 0, 0.4, kSpring);
  if (!photo_ || !photo_->video || !player_.drawsSubtitles()) return;
  // The picture's part below the screen (zoomed in, Recortar para llenar) counts too.
  const RectF box = photoBox();
  const float gap = gfx_.heightDip() - box.bottom();
  const float lift = std::max(out ? subtitleClearance() - gap : 0.f, -gap);
  player_.setSubtitlePlace(int(std::lround(std::max(50.f, 100 - std::max(0.f, lift) / std::max(1.f, box.h) * 100))));
}

// How high over the window's bottom the subtitles keep while the controls show.
float Viewer::subtitleClearance() const { return mini_ ? 76.f : 172.f; }

void Viewer::drawSubtitles(double t) {
  const float shown = closing_ ? clamp01(chromeOut_.value(t)) : 1.f;  // it fades with the controls
  if (player_.cue.empty() || held_ || (flight_.active && !closing_) || shown < 0.003f) return;
  const Caption caption = captionOf(player_.cue);
  if (caption.text.empty()) return;

  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  const RectF box = photoBox();
  const float size = std::round(std::min(48.f, std::max(16.f, box.h * 0.045f)));
  const float bottom = std::max(0.f, H - box.bottom()) + box.h * 0.05f;
  const float lift = std::max(0.f, subtitleClearance() - bottom) * float(subtitleRise_.value(t));
  const Baked lines = gfx_.caption(caption.text, caption.slanted, size, std::min(W * 0.9f, 1100.f));
  const float px = gfx_.scale();
  auto snap = [&](float v) { return std::round(v * px) / px; };
  gfx_.dc()->SetTransform(D2D1::Matrix3x2F::Identity());
  gfx_.draw(lines, snap((W - lines.w) / 2), snap(H - bottom - lift - lines.h), shown);
}

void Viewer::pickSubtitle() {
  // "Cargar archivo…": a subtitle file from anywhere, starting in the video's folder.
  const std::wstring video = current_.path;
  std::wstring file;
  if (actions::gDry) {  // the hidden tests show no dialog
    wchar_t picked[MAX_PATH] = L"";
    GetEnvironmentVariableW(L"CHRONO2_PICK_SUBTITLE", picked, MAX_PATH);
    file = picked;
  } else {
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return;
    const COMDLG_FILTERSPEC types[] = {{say::subtitles(), L"*.srt;*.ass;*.ssa;*.vtt"}};
    dialog->SetFileTypes(1, types);
    dialog->SetTitle(say::loadSubtitlesTitle());
    ComPtr<IShellItem> folder, item;
    if (SUCCEEDED(SHCreateItemFromParsingName(plainPath(folderOf(video)).c_str(), nullptr, IID_PPV_ARGS(&folder))))
      dialog->SetFolder(folder.Get());
    PWSTR chosen = nullptr;
    if (FAILED(dialog->Show(hwnd_)) || FAILED(dialog->GetResult(&item)) ||
        FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &chosen)))
      return;
    file = chosen;
    CoTaskMemFree(chosen);
  }
  // Another video may have come while the dialog was open.
  if (!file.empty() && video_ && loaded_ && current_.path == video) player_.addSubtitle(file);
}

void Viewer::drawOsd(double t) {
  // osd-pop: a key's answer pops up in the middle (0.175 s), stays, and fades from 0.49 s to 0.7 s.
  const double p = (t - osdAt_) / 0.7;
  if (osd_.empty() || p < 0 || p >= 1) return;
  auto* dc = gfx_.dc();
  const Palette& P = palette(settings_.dark);
  float k = 1, opacity = 1;
  if (!gCalm) {
    if (p < 0.25) {
      const float e = float(kSpring(p / 0.25));
      k = 0.6f + 0.4f * e;
      opacity = clamp01(e);
    } else if (p > 0.7) {
      const float e = float(kSpring((p - 0.7) / 0.3));
      k = 1 - 0.04f * e;
      opacity = clamp01(1 - e);
    }
  }
  const Baked text = gfx_.text(osd_, mini_ ? 12.f : 15.f, Weight::Semibold, P.ink, true, true);
  const float pad = mini_ ? 13.f : 19.f;
  const float w = text.w + 2 * pad, h = text.h + (mini_ ? 14 : 22);
  const RectF r{std::round((gfx_.widthDip() - w) / 2), std::round((gfx_.heightDip() - h) / 2), w, h};
  const auto world = D2D1::Matrix3x2F::Scale(k, k, {r.cx(), r.cy()});
  drawGlassPanel(r, 18, opacity, D2D1::Matrix3x2F::Translation(r.x, r.y) * world);
  dc->SetTransform(world);
  gfx_.draw(text, r.x + pad, std::round(r.cy() - text.h / 2), opacity);
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

// ---------------------------------------------------------------------------------------------
// The right-click menu: playing first, then speed, sound, picture and what happens at the end in
// submenus, then the file.

std::vector<MenuItem> Viewer::videoItems() {
  std::vector<MenuItem> items;
  const bool alone = files_.size() < 2;
  // What it says when the menu opens is what it does, though the video ends meanwhile.
  const bool pauses = player_.playing;
  items.push_back({.label = pauses ? say::pause() : say::play(),
                   .icon = pauses ? "pause" : "play",
                   .action = [this, pauses] {
                     if (pauses) {
                       player_.pause();
                       ended_ = false;  // (nothing comes after it)
                     } else {
                       player_.play();
                     }
                     wake();
                   },
                   .keys = say::keySpace()});
  items.push_back({.label = say::stop(),
                   .icon = "square",
                   .disabled = !player_.playing && player_.time < 0.05,
                   .action = [this] { player_.rewind(); },
                   .keys = L"S"});
  items.push_back(
      {.label = say::previous(), .icon = "skip_back", .disabled = alone, .action = [this] { navigate(-1); }, .keys = say::keyPageUp()});
  items.push_back(
      {.label = say::next(), .icon = "skip_forward", .disabled = alone, .action = [this] { navigate(1); }, .keys = say::keyPageDown()});
  items.push_back(speedMenu());
  items.push_back(soundMenu());
  items.push_back(subtitleMenu());
  items.push_back(pictureMenu());
  items.push_back(endMenu());
  if (player_.chapters.size() > 1) items.push_back(chapterMenu());
  items.push_back(
      {.label = say::openMore(), .icon = "image_plus", .divider = true, .action = [this] { pickFile(); }, .keys = L"Ctrl+O"});
  items.push_back({.label = showInfo_ ? say::hideInformation() : say::videoInformation(),
                   .icon = "info",
                   .action = [this] { activate(Act::Info); },
                   .keys = L"I"});
  items.push_back({.label = store().favorite(current_.path) ? say::removeFavorite() : say::addFavorite(),
                   .icon = "heart",
                   .action = [this] { toggleFavorite(); }});
  items.push_back(albumItem());
  items.push_back({.label = say::copyPath(), .icon = "link", .action = [this] { copyPath(); }, .keys = say::ctrlShiftC()});
  items.push_back({.label = say::openWith(), .icon = "app_window", .divider = true, .action = [this] { openWith(); }});
  items.push_back({.label = say::showInFolder(), .icon = "folder_open", .action = [this] { activate(Act::Reveal); }});
  items.push_back({.label = say::close(), .icon = "x", .divider = true, .action = [this] { close(); }, .keys = L"Esc"});
  return items;
}

MenuItem Viewer::speedMenu() {
  MenuItem speed{.label = say::speed(), .icon = "gauge", .divider = true};
  for (double rate : kRates)
    speed.items.push_back({.label = rate == 1 ? std::wstring(say::normal()) : rateName(rate),
                           .checked = player_.rate == rate,
                           .action = [this, rate] { setRate(rate); }});
  return speed;
}

MenuItem Viewer::soundMenu() {
  MenuItem sound{.label = say::audio(), .icon = "volume_2"};
  const auto voices = player_.tracksOf(L"audio");
  if (voices.size() > 1)  // a single track is no choice
    for (int i = 0; i < int(voices.size()); i++)
      sound.items.push_back({.label = trackName(*voices[i], i),
                             .checked = player_.audio() == voices[i],
                             .action = [this, i] { activate(Act::AudioTrack, i); }});
  sound.items.push_back({.label = say::mute(),
                         .divider = voices.size() > 1,
                         .checked = player_.muted,
                         .action = [this] { player_.toggleMute(); },
                         .keys = L"M"});
  sound.items.push_back(
      {.label = say::volumeBoost(), .checked = player_.boost, .action = [this] { player_.setBoost(!player_.boost); }});
  return sound;
}

MenuItem Viewer::subtitleMenu() {
  MenuItem words{.label = say::subtitles(), .icon = "captions"};
  words.items.push_back(
      {.label = say::subtitlesOff(), .checked = player_.subtitle.none(), .action = [this] { activate(Act::SubtitleNone); }});
  const auto own = player_.tracksOf(L"sub");
  for (int i = 0; i < int(own.size()); i++)
    words.items.push_back({.label = trackName(*own[i], i) + (own[i]->forced ? say::forcedAfter() : L""),
                           .checked = player_.subtitle.track == own[i]->id,
                           .action = [this, i] { activate(Act::SubtitleTrack, i); }});
  for (int i = 0; i < int(player_.subtitleFiles.size()); i++)
    words.items.push_back({.label = subtitleFileName(current_.path, player_.subtitleFiles[i]),
                           .checked = player_.subtitle.file == player_.subtitleFiles[i],
                           .action = [this, i] { activate(Act::SubtitleFile, i); }});
  words.items.push_back({.label = say::loadFileMore(), .divider = true, .action = [this] { pickSubtitle(); }});
  return words;
}

MenuItem Viewer::pictureMenu() {
  MenuItem picture{.label = say::video(), .icon = "film"};
  picture.items.push_back({.label = fullscreen_ ? say::leaveFullScreen() : say::fullScreen(),
                           .icon = fullscreen_ ? "minimize" : "maximize",
                           .action = [this] { toggleFullscreen(); },
                           .keys = L"F"});
  picture.items.push_back({.label = mini_ ? say::backToViewer() : say::miniPlayer(),
                           .icon = "picture_in_picture_2",
                           .action = [this] { setMini(!mini_); },
                           .keys = L"P"});
  const std::pair<const wchar_t*, double> shapes[] = {
      {say::shapeOriginal(), 0},
      {say::shapeWide(), 16 / 9.0},
      {say::shapeOld(), 4 / 3.0},
      {say::shapeCinema(), 21 / 9.0},
      {say::shapeSquare(), 1}};
  for (auto& [label, ratio] : shapes)
    picture.items.push_back(
        {.label = label, .divider = ratio == 0, .checked = aspect_ == ratio, .action = [this, r = ratio] { setAspect(r); }});
  picture.items.push_back(
      {.label = say::cropToFill(), .divider = true, .checked = cover_, .action = [this] { setCover(!cover_); }});
  picture.items.push_back({.label = say::turn(), .icon = "rotate_cw", .action = [this] { rotate(90); }, .keys = L"R"});
  picture.items.push_back({.label = say::saveFrameMore(),
                           .icon = "camera",
                           .divider = true,
                           .action = [this] { grabFrame(true); },
                           .keys = L"Ctrl+S"});
  picture.items.push_back(
      {.label = say::copyFrame(), .icon = "copy", .action = [this] { grabFrame(false); }, .keys = L"Ctrl+C"});
  return picture;
}

// Al terminar: what happens when a video ends.
MenuItem Viewer::endMenu() {
  using End = Settings::AfterEnd;
  MenuItem end{.label = say::whenItEnds(), .icon = "repeat"};
  end.items.push_back(
      {.label = say::endStop(), .checked = afterEnd_ == End::Stop, .action = [this] { setAfterEnd(End::Stop); }});
  end.items.push_back(
      {.label = say::endRepeat(), .checked = afterEnd_ == End::Repeat, .action = [this] { setAfterEnd(End::Repeat); }});
  end.items.push_back(
      {.label = say::endNext(), .checked = afterEnd_ == End::Next, .action = [this] { setAfterEnd(End::Next); }});
  end.items.push_back({.label = say::shuffle(),
                       .divider = true,
                       .disabled = afterEnd_ != End::Next,
                       .checked = shuffle_,
                       .action = [this] { saveShuffle(shuffle_ = !shuffle_); }});
  return end;
}

// The chapters, the one playing checked, each with where it starts.
MenuItem Viewer::chapterMenu() {
  MenuItem chapters{.label = say::chapters(), .icon = "list_video"};
  int at = -1;
  for (size_t i = 0; i < player_.chapters.size(); i++)
    if (player_.chapters[i].time <= player_.time + 0.25) at = int(i);
  for (size_t i = 0; i < player_.chapters.size(); i++) {
    const VideoChapter& c = player_.chapters[i];
    chapters.items.push_back({.label = c.title.empty() ? say::with(say::chapterNumber, std::to_wstring(i + 1)) : c.title,
                              .checked = int(i) == at,
                              .action = [this, to = c.time] { player_.seek(to); },
                              .keys = formatTime(c.time)});
  }
  return chapters;
}
