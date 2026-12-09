// Videos in the viewer: the player behind the one on show, its controls (the seek bar, the volume,
// the orb that plays, the speed), its keys and its menu, as Chrono 1's VideoControls.svelte,
// videoMenu.ts and the video parts of Viewer.svelte.
#include "actions.h"
#include "store.h"
#include "viewer.h"
#include "viewer_look.h"

#include <shlobj.h>

namespace {

std::wstring percent(double volume) { return std::to_wstring(std::lround(volume * 100)) + L" %"; }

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
  player_.onProblem = [this](const std::wstring& text) { notify(text, 1); };
  player_.onEnded = [this] { videoEnded(); };
  player_.onChange = [this] {
    // A video that waits shows the spinner only past 0.3 s: most seeks are shorter.
    if (player_.waitingSince > 0) SetTimer(hwnd_, kTimerWait, 320, nullptr);
    if (wasPlaying_ && !player_.playing) rememberPlace();
    wasPlaying_ = player_.playing;
    tellMedia();
    dirty_ = true;
  };
}

void Viewer::loadVideo() {
  // Each video starts with its own shape, at normal speed.
  aspect_ = 0;
  cover_ = false;
  autoplay_ = resumePlays_ >= 0 ? resumePlays_ == 1 : chained_ || !settings_.noAutoplay;
  // A long one goes on from where it was left.
  resumed_ = resumePlays_ >= 0 || settings_.noResume ? 0 : store().resumeAt(current_.path);
  wasPlaying_ = false;
  player_.load(hwnd_, gfx_, current_.path, resumed_ > 0 ? resumed_ : resumeAt_, hidden_);
  resumeAt_ = 0;
  resumePlays_ = -1;
}

void Viewer::keepPlace() {
  if (!video_ || !player_.ready()) return;
  resumeAt_ = player_.time;
  resumePlays_ = player_.playing;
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
  if (mini_) placeMini(false);  // the next video may have another shape
  if (resumed_ > 0 && player_.time > 1) notify(L"Seguís desde " + formatTime(resumed_) + L".");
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
  if (!video_) return;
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
  if (flight_.active) {  // still on its way from its card
    flight_.active = false;
    scrim_.set(1);
    entered();
  }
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
    notify(L"Todavía no hay un fotograma para guardar.", 1);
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
  const bool again = now() - lastKeyAt_ < 0.3 && fromWindows != lastFromWindows_;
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
  flash(L"Volumen " + percent(player_.volume));
}

void Viewer::setRate(double rate) { player_.setRate(rate); }

void Viewer::stepRate(int direction) {
  int at = 0;
  for (int i = 0; i < 8; i++)
    if (kRates[i] == player_.rate) at = i;
  const double next = kRates[std::min(7, std::max(0, at + direction))];
  setRate(next);
  flash(next == 1 ? std::wstring(L"Velocidad normal") : L"Velocidad " + rateName(next));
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
      flash(player_.muted ? std::wstring(L"Sin sonido") : L"Volumen " + percent(player_.volume));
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
  struct Def {
    Act act;
    const char* icon;
    float size;
    const wchar_t* tip;
    int index;  // its turn to come in: the volume's rail takes the second
  };
  const Def defs[] = {
      {Act::Mute, "volume_2", 17, L"Silenciar (M)", 0},
      {Act::Prev, "chevron_left", 22, L"Archivo anterior (RePág)", 2},
      {Act::Play, "play", 22, L"Reproducir (Espacio)", 3},
      {Act::Next, "chevron_right", 22, L"Archivo siguiente (AvPág)", 4},
      {Act::Subtitles, "captions", 17, L"Subtítulos", 5},
      {Act::Settings, "sliders_horizontal", 17, L"Velocidad, audio y orden", 6},
      {Act::Fullscreen, "maximize", 16, L"Pantalla completa (F)", 7},
      {Act::Mini, "picture_in_picture_2", 16, L"Mini reproductor (P)", 8},
      {Act::Info, "info", 17, L"Información (I)", 9},
  };
  bubbles_.clear();
  for (auto& d : defs) {
    Bubble b;
    b.act = d.act;
    b.index = d.index;
    b.icon = d.icon;
    b.iconSize = d.size;
    b.tip = d.tip;
    if (d.act == Act::Prev || d.act == Act::Next) b.big = true, b.w = b.h = 42;
    if (d.act == Act::Play) b.orb = true, b.w = b.h = 54, b.filledIcon = true;
    bubbles_.push_back(b);
  }
  close_ = Bubble{};
  close_.act = Act::Close;
  close_.icon = "x";
  close_.iconSize = 17;
  close_.tip = L"Cerrar (Esc)";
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
  if (closing_ || drag_ || controls_.to < 0.5) return 0;
  if (showOrder_ && panelMax_ > 0 && panelBar_.contains(x, y)) return kPanelBar;
  if (!barVideo_ || !loaded_) return 0;
  return seekTrack_.contains(x, y) ? kSeek : volumeTrack_.contains(x, y) ? kVolume : 0;
}

double Viewer::seekAt(float x) const {
  return clamp01((x - seekTrack_.x) / std::max(1.f, seekTrack_.w)) * player_.duration;
}

bool Viewer::trackMouse(UINT msg, float x, float y) {
  const float bar = orderRect_.h - 8 - panelBar_.h;
  if (msg == WM_LBUTTONDOWN) {
    const int track = trackAt(x, y);
    if (!track || (track == kSeek && player_.duration <= 0)) return false;
    heldTrack_ = track;
    actions::holdMouse(hwnd_);
    hoverAt_ = seekAt(x);
    panelGrab_ = y - panelBar_.y;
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
  if (heldTrack_ == kPanelBar && bar > 0)
    panelScroll_.set(std::min(panelMax_, std::max(0.f, (y - panelGrab_ - orderRect_.y - 4) / bar * panelMax_)));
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
  const float lift = std::max(out ? (mini_ ? 76 : 172) - gap : 0.f, -gap);
  player_.setSubtitlePlace(int(std::lround(std::max(50.f, 100 - std::max(0.f, lift) / std::max(1.f, box.h) * 100))));
}

void Viewer::drawSubtitles(double t) {
  const float shown = closing_ ? clamp01(chromeOut_.value(t)) : 1.f;  // it fades with the controls
  if (player_.cue.empty() || held_ || (flight_.active && !closing_) || shown < 0.003f) return;
  // Out of ASS's notation: \\N is a new line, \\h a space, {\\i1} and {\\i0} the italics; the rest goes.
  std::wstring text;
  std::vector<DWRITE_TEXT_RANGE> slanted;
  int from = -1;
  auto upright = [&] {
    if (from >= 0 && int(text.size()) > from) slanted.push_back({UINT32(from), UINT32(text.size() - from)});
    from = -1;
  };
  const std::wstring& s = player_.cue;
  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] == L'{') {
      const size_t end = s.find(L'}', i);
      if (end == std::wstring::npos) break;
      const std::wstring tags = s.substr(i, end - i);
      if (tags.find(L"\\i1") != std::wstring::npos && from < 0) from = int(text.size());
      if (tags.find(L"\\i0") != std::wstring::npos || tags.find(L"\\r") != std::wstring::npos) upright();
      i = end;
    } else if (s[i] == L'\\' && i + 1 < s.size() && wcschr(L"Nnh{}", s[i + 1])) {
      const wchar_t c = s[++i];
      text += c == L'h' ? L'\u00A0' : c == L'{' || c == L'}' ? c : L'\n';
    } else if (s[i] == L'\n') {
      upright();  // the next line is another subtitle
      text += L'\n';
    } else if (s[i] != L'\r' && s[i] != 0x2060) {
      text += s[i];
    }
  }
  upright();
  while (!text.empty() && iswspace(text.back())) text.pop_back();
  if (text.empty()) return;
  for (auto& r : slanted) r.length = std::min(r.length, UINT32(text.size()) - std::min(UINT32(text.size()), r.startPosition));

  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  const RectF box = photoBox();
  const float size = std::round(std::min(48.f, std::max(16.f, box.h * 0.045f)));
  const float bottom = std::max(0.f, H - box.bottom()) + box.h * 0.05f;
  const float lift = std::max(0.f, (mini_ ? 76 : 172) - bottom) * float(subtitleRise_.value(t));
  const Baked lines = gfx_.caption(text, slanted, size, std::min(W * 0.9f, 1100.f));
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
    const COMDLG_FILTERSPEC types[] = {{L"Subtítulos", L"*.srt;*.ass;*.ssa;*.vtt"}};
    dialog->SetFileTypes(1, types);
    dialog->SetTitle(L"Cargar subtítulos");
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
  auto item = [](std::wstring label, const char* icon, std::function<void()> action, std::wstring keys = L"", bool divider = false,
                 bool disabled = false, int checked = -1) {
    MenuItem m;
    m.label = std::move(label);
    m.icon = icon;
    m.action = std::move(action);
    m.keys = std::move(keys);
    m.divider = divider;
    m.disabled = disabled;
    m.checked = checked;
    return m;
  };
  auto choice = [&](std::wstring label, bool on, std::function<void()> action, bool divider = false, bool disabled = false) {
    return item(std::move(label), nullptr, std::move(action), L"", divider, disabled, on);
  };
  items.push_back(item(player_.playing ? L"Pausar" : L"Reproducir", player_.playing ? "pause" : "play",
                       [this] { activate(Act::Play); }, L"Espacio"));
  items.push_back(item(L"Detener", "square", [this] { player_.rewind(); }, L"S", false, !player_.playing && player_.time < 0.05));
  items.push_back(item(L"Anterior", "skip_back", [this] { navigate(-1); }, L"RePág", false, alone));
  items.push_back(item(L"Siguiente", "skip_forward", [this] { navigate(1); }, L"AvPág", false, alone));

  MenuItem speed = item(L"Velocidad", "gauge", nullptr, L"", true);
  for (double rate : kRates)
    speed.items.push_back(choice(rate == 1 ? std::wstring(L"Normal") : rateName(rate), player_.rate == rate, [this, rate] { setRate(rate); }));
  items.push_back(std::move(speed));

  MenuItem sound = item(L"Audio", "volume_2", nullptr);
  const auto voices = player_.tracksOf(L"audio");
  if (voices.size() > 1)  // a single track is no choice
    for (int i = 0; i < int(voices.size()); i++)
      sound.items.push_back(choice(trackName(*voices[i], i), player_.audio() == voices[i], [this, i] { activate(Act::AudioTrack, i); }));
  MenuItem mute = choice(L"Silenciar", player_.muted, [this] { player_.toggleMute(); }, voices.size() > 1);
  mute.keys = L"M";
  sound.items.push_back(std::move(mute));
  sound.items.push_back(choice(L"Volumen hasta 200 %", player_.boost, [this] { player_.setBoost(!player_.boost); }));
  items.push_back(std::move(sound));

  MenuItem words = item(L"Subtítulos", "captions", nullptr);
  words.items.push_back(choice(L"Desactivados", player_.subtitle.none(), [this] { activate(Act::SubtitleNone); }));
  const auto own = player_.tracksOf(L"sub");
  for (int i = 0; i < int(own.size()); i++)
    words.items.push_back(choice(trackName(*own[i], i) + (own[i]->forced ? L" (forzados)" : L""), player_.subtitle.track == own[i]->id,
                                 [this, i] { activate(Act::SubtitleTrack, i); }));
  for (int i = 0; i < int(player_.subtitleFiles.size()); i++)
    words.items.push_back(choice(subtitleFileName(current_.path, player_.subtitleFiles[i]), player_.subtitle.file == player_.subtitleFiles[i],
                                 [this, i] { activate(Act::SubtitleFile, i); }));
  words.items.push_back(item(L"Cargar archivo…", nullptr, [this] { pickSubtitle(); }, L"", true));
  items.push_back(std::move(words));

  MenuItem picture = item(L"Video", "film", nullptr);
  picture.items.push_back(item(fullscreen_ ? L"Salir de pantalla completa" : L"Pantalla completa", fullscreen_ ? "minimize" : "maximize",
                               [this] { toggleFullscreen(); }, L"F"));
  picture.items.push_back(item(mini_ ? L"Volver al visor" : L"Mini reproductor", "picture_in_picture_2", [this] { setMini(!mini_); }, L"P"));
  static const std::pair<const wchar_t*, double> shapes[] = {
      {L"Proporción original", 0}, {L"Proporción 16:9", 16 / 9.0}, {L"Proporción 4:3", 4 / 3.0}, {L"Proporción 21:9", 21 / 9.0}, {L"Proporción 1:1", 1}};
  for (auto& [label, ratio] : shapes)
    picture.items.push_back(choice(label, aspect_ == ratio, [this, r = ratio] { setAspect(r); }, ratio == 0));
  picture.items.push_back(choice(L"Recortar para llenar", cover_, [this] { setCover(!cover_); }, true));
  picture.items.push_back(item(L"Girar", "rotate_cw", [this] { rotate(90); }, L"R"));
  picture.items.push_back(item(L"Guardar fotograma…", "camera", [this] { grabFrame(true); }, L"Ctrl+S", true));
  picture.items.push_back(item(L"Copiar fotograma", "copy", [this] { grabFrame(false); }, L"Ctrl+C"));
  items.push_back(std::move(picture));

  using End = Settings::AfterEnd;
  MenuItem end = item(L"Al terminar", "repeat", nullptr);
  end.items.push_back(choice(L"Detenerse", afterEnd_ == End::Stop, [this] { setAfterEnd(End::Stop); }));
  end.items.push_back(choice(L"Repetir este video", afterEnd_ == End::Repeat, [this] { setAfterEnd(End::Repeat); }));
  end.items.push_back(choice(L"Seguir con el siguiente", afterEnd_ == End::Next, [this] { setAfterEnd(End::Next); }));
  end.items.push_back(choice(L"En orden aleatorio", shuffle_, [this] { saveShuffle(shuffle_ = !shuffle_); }, true, afterEnd_ != End::Next));
  items.push_back(std::move(end));

  if (player_.chapters.size() > 1) {
    MenuItem chapters = item(L"Capítulos", "list_video", nullptr);
    int at = -1;
    for (size_t i = 0; i < player_.chapters.size(); i++)
      if (player_.chapters[i].time <= player_.time + 0.25) at = int(i);
    for (size_t i = 0; i < player_.chapters.size(); i++) {
      const VideoChapter& c = player_.chapters[i];
      MenuItem m = choice(c.title.empty() ? L"Capítulo " + std::to_wstring(i + 1) : c.title, int(i) == at,
                          [this, to = c.time] { player_.seek(to); });
      m.keys = formatTime(c.time);
      chapters.items.push_back(std::move(m));
    }
    items.push_back(std::move(chapters));
  }

  items.push_back(item(L"Abrir…", "image_plus", [this] { pickFile(); }, L"Ctrl+O", true));
  items.push_back(item(showInfo_ ? L"Ocultar información" : L"Información del video", "info", [this] { activate(Act::Info); }, L"I"));
  items.push_back(item(store().favorite(current_.path) ? L"Quitar de favoritos" : L"Guardar en favoritos", "heart",
                       [this] { toggleFavorite(); }));
  items.push_back(albumItem());
  items.push_back(item(L"Copiar ruta", "link", [this] { copyPath(); }, L"Ctrl+Mayús+C"));
  items.push_back(item(L"Abrir con…", "app_window", [this] {
    const std::wstring error = actions::openWith(current_.path);
    if (!error.empty()) notify(error, 1);
  }, L"", true));
  items.push_back(item(L"Mostrar en la carpeta", "folder_open", [this] { activate(Act::Reveal); }));
  items.push_back(item(L"Cerrar", "x", [this] { close(); }, L"Esc", true));
  return items;
}
