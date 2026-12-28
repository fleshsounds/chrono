#include "viewer.h"

#include "actions.h"
#include "cursors.h"
#include "store.h"
#include "viewer_edit.h"
#include "viewer_look.h"

#include <dwmapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>

namespace {

constexpr double kStep = 1.0 / 60;  // the physics run in 60 Hz steps, whatever the screen's rate
constexpr double kFastestRefresh = 1 / 500., kSlowestRefresh = 1 / 24.;
constexpr double kLongestStep = 0.064;  // a frame that comes later moves the photo no further than this
constexpr int kMostSettleSteps = 600;   // ten seconds of it, longer than any motion takes to end

// Inertial pan and zoom, as in Chrono 1: free movement, inertia on, glide 0.4, elasticity 0.55,
// firmness 0.5.
constexpr float kFriction = 0.78f + 0.4f * 0.16f;
constexpr float kElastic = 0.55f * 0.9f;
constexpr float kStiffness = 0.05f + 0.5f * 0.16f;
constexpr float kDamp = 0.7f - 0.5f * 0.14f;
// Of what is left, what stays after a step: of the way to the zoom asked for, and to the middle.
constexpr float kZoomFollow = 0.84f, kHomeFollow = 0.86f;
constexpr float kZoomStop = 0.0005f;  // close enough to the zoom asked for
// Close enough to stop: to the middle, to an edge it springs back to (with its speed), and a speed.
constexpr float kHomeStop = 0.4f, kEdgeStop = 0.4f, kEdgeStopSpeed = 0.3f, kStopSpeed = 0.25f;

// A throw: the samples of its last 70 ms, if the last is no older than 90 ms, give its speed in
// pixels a step; past 3 it glides, never further than 80 % of the way it was dragged, and fully
// only after 320 px of dragging.
constexpr double kThrowWindow = 0.07, kThrowStale = 0.09, kThrowShortest = 0.004;
constexpr float kThrowSlowest = 3, kThrowFastest = 95, kThrowTravel = 320, kGlideShare = 0.8f;
constexpr size_t kDragSamples = 8;
constexpr float kClickSlop = 4;  // a press that moves less than this is a click, not a drag
constexpr double kLiftTime = 0.28;  // the photo lifts while held, and settles when let go

// Zoom: a step of the buttons and the keys, the wheel's (per pixel of scroll), and how far.
constexpr float kZoomStep = 1.25f, kWheelZoom = 0.0016f;
constexpr float kMostZoom = 6.f, kLeastOfFit = 0.6f, kWallMostZoom = 8;
constexpr float kDoubleClickZoom = 2.4f, kDoubleClickMost = 3.f;  // at least twice the fitted size
constexpr float kFittedClose = 0.01f;  // a zoom this close to fitting counts as fitted
constexpr float kFitMargin = 24;      // fitting leaves 12 px around the photo
constexpr float kKeepInSight = 120.f, kKeepShare = 0.3f;  // what of a photo pushed away stays on the stage
constexpr float kNotchPixels = 100.f;  // one notch of the wheel is 100 CSS pixels of scroll in Chromium
constexpr double kWheelStepGap = 0.16;  // the wheel changes photos at most this often

constexpr UINT kHideAfterMs = 2800;  // the controls hide after this long without the mouse
constexpr UINT kStoreNoticeMs = 8000;  // how long what is wrong with library.json stays
constexpr UINT kTipDelayMs = 450;
constexpr double kTipAgain = 0.3;    // a tooltip right after another shows at once
constexpr float kGlowReach = 280;    // how near the close button its glow starts to wake
constexpr float kNowhere = -10000;   // the mouse, once it left the window
constexpr float kNearMargin = 14;    // around a control, a press that misses it does nothing

// Light copies and whole photos kept, and how long the light copy takes to come in (its whole
// photo hurries after it, and once it has come to rest).
constexpr size_t kLightCopiesKept = 12, kPhotosKept = 4;
constexpr uint64_t kLightCopiesBytes = uint64_t(128) << 20;
constexpr double kLightCopyIn = 0.45;
constexpr UINT kWholeHurryMs = 480;
constexpr UINT kSmallestLevel = 1024;  // smaller copies of a photo go down to this side
constexpr UINT kLargestTexture = 16384;
constexpr long kLightBaseLeast = 800, kLightBaseMost = 8000;  // the window's side a light copy is made for

// The move between the library and the viewer (Chrono 1's transition.ts).
constexpr double kFlightIn = 0.45, kFlightBack = 0.4, kScrimIn = 0.25;
constexpr double kLateFrame = 0.04;  // a frame this long after the one before holds the flight back
constexpr int kSettleFrames = 3, kMostHeldFrames = 8;
constexpr double kCatchLead = 0.04;  // the card catches the photo this long before it lands
constexpr float kSmallestCard = 8;

constexpr LPARAM kKeyRepeat = 1 << 30;  // WM_KEYDOWN's and WM_CHAR's lParam: the key was already down

// The photos read ahead, from the one on show the way the user is going: light copies first, which
// take a fraction of the time (passing photos fast, they are what keeps ahead), then the two beside
// it, whole.
struct Ahead {
  int away;
  bool preview;
};
constexpr Ahead kAhead[] = {{1, true}, {2, true}, {-1, true}, {3, true}, {4, true}, {-2, true}, {1, false}, {-1, false}};

float clampZoom(float z) { return std::max(0.01f, std::min(32.f, z)); }

// A file by its path alone: on a network drive that is off, asking for its size and date takes some
// twenty seconds. They come from the loader (onScanned).
Entry entryOf(const std::wstring& path) {
  Entry e;
  e.path = path;
  e.name = nameOf(path);
  e.ext = extensionOf(path);
  return e;
}

MONITORINFO monitorOf(HWND hwnd) {
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
  return mi;
}

void placeOver(HWND hwnd, const RECT& r) {
  SetWindowPos(hwnd, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
}

// The photo of `list` at `path`, made the most recently used (last).
std::shared_ptr<Photo> takeRecent(std::vector<std::shared_ptr<Photo>>& list, const std::wstring& path) {
  for (auto it = list.begin(); it != list.end(); ++it) {
    if (samePath((*it)->path, path)) {
      auto p = *it;
      list.erase(it);
      list.push_back(p);
      return p;
    }
  }
  return nullptr;
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// Window

bool Viewer::create(const std::wstring& path, bool hidden, const ScreenCard& card) {
  settings_ = loadSettings();
  gCalm = settings_.calm;
  say::language = settings_.language;
  order_ = loadOrder();
  hidden_ = hidden;
  shuffle_ = loadShuffle();
  setAfterEnd(settings_.videoEnd);
  wirePlayer();
  if (!makeWindow()) return false;
  readRefreshRate();
  gfx_.setDpi(float(actions::dpiOf(hwnd_)));
  if (!gfx_.init(hwnd_)) return false;
  startLoader();

  video_ = isVideo(extensionOf(path));
  buildBubbles();
  cinema_.set(settings_.opaque ? 1 : 0);
  holdFor(card);
  opened_ = path;
  initialize(entryOf(path));
  warm();  // (while the photo is read)
  if (!held_) {
    scrim_.play(0, 1, kScrimIn, kEase);  // scrim-in
    bubblesIn();
  }
  if (!hidden) {
    ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
  }
  wake();
  return true;
}

// Over the work area of the monitor under the cursor.
bool Viewer::makeWindow() {
  WNDCLASSEXW wc{sizeof wc};
  wc.style = CS_DBLCLKS;
  wc.lpfnWndProc = proc;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  const std::wstring name = actions::windowClass(kViewerClass);
  wc.lpszClassName = name.c_str();
  RegisterClassExW(&wc);

  POINT cursor;
  GetCursorPos(&cursor);
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST), &mi);
  const RECT& r = mi.rcWork;
  hwnd_ = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_APPWINDOW, name.c_str(), L"Chrono", WS_POPUP,
                          r.left, r.top, r.right - r.left, r.bottom - r.top, nullptr, nullptr,
                          wc.hInstance, this);
  if (!hwnd_) return false;
  // Windows' own zoom-in would fight the viewer's fade.
  BOOL off = TRUE;
  DwmSetWindowAttribute(hwnd_, DWMWA_TRANSITIONS_FORCEDISABLED, &off, sizeof off);
  return true;
}

// The screen's own rate, which the photo's motion goes by (tick).
void Viewer::readRefreshRate() {
  DWM_TIMING_INFO timing{sizeof timing};
  LARGE_INTEGER second;
  QueryPerformanceFrequency(&second);
  if (SUCCEEDED(DwmGetCompositionTimingInfo(nullptr, &timing)) && timing.qpcRefreshPeriod)
    refresh_ = std::clamp(double(timing.qpcRefreshPeriod) / double(second.QuadPart), kFastestRefresh, kSlowestRefresh);
}

void Viewer::startLoader() {
  // A light copy is made for the window's size: at 60 % of it a JPEG of a camera comes at a quarter.
  RECT area{};
  GetWindowRect(hwnd_, &area);
  const long longer = std::max(area.right - area.left, area.bottom - area.top);
  loader_->start(hwnd_, std::min<UINT>(kLargestTexture, gfx_.maxBitmapSize()), gfx_.adapter(),
                 UINT(std::clamp(longer, kLightBaseLeast, kLightBaseMost) * 6 / 10));
}

// Opened from a card, nothing shows until the photo is ready to fly from it; otherwise the
// darkening and the bubbles come in at once.
void Viewer::holdFor(const ScreenCard& card) {
  origin_ = card;
  held_ = card.valid() && !gCalm;
  heldSince_ = now();
  if (!held_) return;
  scrim_.set(0);
  for (auto& b : bubbles_) b.in.set(0);
  seekIn_.set(0);
  volumeIn_.set(0);
}

void Viewer::open(const std::wstring& path) {
  if (editor_ && !closing_) {
    if (!hidden_) SetForegroundWindow(hwnd_);
    leaveEditing([this, path] { open(path); });
    return;
  }
  if (closing_) stayOpen();
  // A slideshow is of its own kind: a video's bar has no button to stop the photos' one.
  if (playing_ && isVideo(extensionOf(path)) != video_) {
    playing_ = false;
    restartSlideshow();
  }
  stopMotion();
  if (held_) showWithoutCard();  // (the card it was waiting to leave from is another photo's)
  opened_ = path;
  initialize(entryOf(path));
  if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
  if (!hidden_) SetForegroundWindow(hwnd_);
  wake();
}

// A photo opened while the viewer fades out (or its photo flies back) keeps it, and the library
// goes again.
void Viewer::stayOpen() {
  closing_ = false;
  fade_.set(1);
  gfx_.setOpacity(1);
  leave_ = Leave::Fade;
  flight_.active = false;
  chromeOut_.set(1);
  letGo_.set(0);
  scrim_.set(1);
  if (onArrived) onArrived();
}

LRESULT CALLBACK Viewer::proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  Viewer* v;
  if (msg == WM_NCCREATE) {
    v = static_cast<Viewer*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(v));
    v->hwnd_ = hwnd;
  } else {
    v = reinterpret_cast<Viewer*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  }
  return v ? v->handle(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

// Each message belongs to one group; those no group answers go on to Windows.
LRESULT Viewer::handle(UINT msg, WPARAM wp, LPARAM lp) {
  if (const std::optional<LRESULT> done = workerMessage(msg, wp, lp)) return *done;
  if (const std::optional<LRESULT> done = windowMessage(msg, wp, lp)) return *done;
  if (const std::optional<LRESULT> done = mouseMessage(msg, wp, lp)) return *done;
  if (const std::optional<LRESULT> done = keyMessage(msg, wp, lp)) return *done;
  return DefWindowProcW(hwnd_, msg, wp, lp);
}

// What the loader, the player, the editor, the actions' workers and the store post back.
std::optional<LRESULT> Viewer::workerMessage(UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_APP_DECODED:
      onDecoded(reinterpret_cast<Decoded*>(lp));
      return 0;
    case WM_APP_SCANNED:
      onScanned(reinterpret_cast<Scan*>(lp));
      return 0;
    case WM_APP_TILE:
      onTile(wp, reinterpret_cast<Tile*>(lp));
      return 0;
    case WM_APP_REEL:
      if (now() >= strip_.due || (stripB_.reel && now() >= stripB_.due)) dirty_ = true;
      return 0;
    case WM_APP_MPV:
      player_.drain();
      return 0;
    case WM_APP_FRAME:
      player_.frame(gfx_);
      dirty_ = true;
      return 0;
    case WM_APP_SUBS:
      player_.beside(wp, reinterpret_cast<std::vector<std::wstring>*>(lp));
      return 0;
    case WM_APP_BOARD:
      if (board_) dirty_ = true;
      return 0;
    case WM_APP_SHOT:
      onFrameRead(reinterpret_cast<Frame*>(lp));
      return 0;
    case WM_APP_MEDIA:
      mediaKey(MediaKey(wp), double(lp) / 1000, true);
      return 0;
    case WM_APP_EDIT:
      onEdit(reinterpret_cast<EditNews*>(lp));
      return 0;
    case WM_APP_ACTION:
      onAction(reinterpret_cast<ActionDone*>(lp));
      return 0;
    case WM_APP_STORE:
      if (StoreNews(wp) == StoreNews::Read) {
        store().catchUp();
        if (!store().unread()) applySettings();
      }
      tellStore();
      return 0;
  }
  return std::nullopt;
}

// A piece of the giant photo on show (one of a photo left behind is dropped).
void Viewer::onTile(WPARAM giantId, Tile* raw) {
  std::unique_ptr<Tile> tile(raw);
  for (Sharp* s : {&sharp_, &sharpB_})
    if (s->giant && s->giant->id() == giantId) {
      s->in.push_back(std::move(tile));
      dirty_ = true;
      break;
    }
}

// The frame asked for to save or copy (grabFrame).
void Viewer::onFrameRead(Frame* raw) {
  std::unique_ptr<Frame> frame(raw);
  const Shot shot = shot_;
  player_.frameGrabbed();
  if (frame->bgra.empty()) notify(say::cannotReadFrame(), NoticeKind::Error);
  else if (shot.save) actions::saveFrame(hwnd_, shot.video, shot.at, std::move(frame));
  else actions::copyFrame(hwnd_, std::move(frame));
}

std::optional<LRESULT> Viewer::windowMessage(UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_QUERYENDSESSION:
      return mayEndSession(lp);
    case WM_ENDSESSION:
      if (wp) {
        rememberPlace();
        store().flush();  // (Windows ends Chrono once this returns)
      }
      return 0;
    case WM_COPYDATA: {
      ULONG_PTR kind = 0;
      const std::wstring path = copiedPath(lp, kind);
      if (gRequest) gRequest(kind, path);
      else if (kind == kOpenPhoto && !path.empty()) open(path);
      return TRUE;
    }
    case WM_SIZE:
      if (wp != SIZE_MINIMIZED) {
        land();
        gfx_.resize(LOWORD(lp), HIWORD(lp));
        if (fitted_ && loaded_) fit(true);
        dirty_ = true;
      }
      return 0;
    case WM_DPICHANGED:
      onDpiChanged(HIWORD(wp), *reinterpret_cast<RECT*>(lp));
      return 0;
    case WM_SETTINGCHANGE:
    case WM_DISPLAYCHANGE:
      applySettings();
      if (mini_ && msg == WM_DISPLAYCHANGE) placeMini(false);
      else if (fullscreen_) coverMonitor();
      else if (!mini_) placeOnWorkArea();
      return 0;
    case WM_ACTIVATE:
      onActivated(LOWORD(wp) != WA_INACTIVE);
      return 0;
    case WM_PAINT:
      ValidateRect(hwnd_, nullptr);
      dirty_ = true;
      return 0;
    case WM_ERASEBKGND:
      return 1;
    case WM_SETCURSOR:
      if (LOWORD(lp) != HTCLIENT) return std::nullopt;
      setCursor();
      return TRUE;
    case WM_TIMER:
      onTimer(wp);
      dirty_ = true;
      return 0;
    case WM_CLOSE:
      close();  // Alt+F4 and the taskbar fade out too
      return 0;
    case WM_DESTROY:
      onDestroyed();
      return 0;
  }
  return std::nullopt;
}

void Viewer::onDpiChanged(UINT dpi, const RECT& suggested) {
  gfx_.setDpi(float(dpi));
  SetWindowPos(hwnd_, nullptr, suggested.left, suggested.top, suggested.right - suggested.left,
               suggested.bottom - suggested.top, SWP_NOZORDER | SWP_NOACTIVATE);
  if (fullscreen_) coverMonitor();
  if (fitted_ && loaded_) fit(true);
  dirty_ = true;
}

void Viewer::onActivated(bool active) {
  if (active) {
    // Files added or removed meanwhile, and Ajustes changed in Chrono 1, show up now.
    applySettings();
    refreshNeighbors();
  } else {
    hideTip();
    if (menu_.isOpen()) menu_.close(), dirty_ = true;
    if (editor_) editor_->comparing = false;
  }
}

void Viewer::onTimer(UINT_PTR id) {
  if (id == kTimerSlide) {
    // The slideshow waits while the menu or a dialog is open (Windows' own turn the window off); a video
    // plays to its end first.
    if (!closing_ && ((loaded_ && !video_) || !error_.empty()) && !menu_.isOpen() && dialog_.kind == DialogKind::None &&
        IsWindowEnabled(hwnd_))
      navigate(1);
  } else if (id == kTimerMenu) {
    KillTimer(hwnd_, kTimerMenu);
    menu_.settle(gfx_);
  } else if (id == kTimerNotice) {
    KillTimer(hwnd_, kTimerNotice);
    noticeShown_ = false;
  } else if (id == kTimerHide) {
    KillTimer(hwnd_, kTimerHide);
    // A paused video keeps its controls.
    if (!drag_ && !(video_ && !player_.playing)) awake_ = false;
    updateControls();
    if (video_) setCursor();
  } else if (id == kTimerWhole) {
    // The light copy has come to rest and the whole photo is not here yet: it hurries now.
    KillTimer(hwnd_, kTimerWhole);
    if (previewNow() && !closing_) prefetch();
  } else if (id == kTimerThumbs) {
    KillTimer(hwnd_, kTimerThumbs);
    if (editor_) editor_->thumbsDue = true;
  } else if (id == kTimerWait) {
    KillTimer(hwnd_, kTimerWait);  // the spinner shows if the video still waits
  } else if (id == kTimerTip) {
    KillTimer(hwnd_, kTimerTip);
    tipShown_ = true;
    tipIn_.play(0, 1, 0.2, kSpring);
  }
}

void Viewer::onDestroyed() {
  rememberPlace();
  dropBoard();
  media_.clear();
  player_.close();
  loader_->stop();
  dropPosted<Decoded>(hwnd_, WM_APP_DECODED);
  dropPosted<Scan>(hwnd_, WM_APP_SCANNED);
  if (onClosed) onClosed();
  else PostQuitMessage(0);
}

Viewer::Point Viewer::pointOf(LPARAM lp) const {
  const float s = gfx_.scale();
  return {float(GET_X_LPARAM(lp)) / s, float(GET_Y_LPARAM(lp)) / s};
}

std::optional<LRESULT> Viewer::mouseMessage(UINT msg, WPARAM wp, LPARAM lp) {
  const auto [x, y] = pointOf(lp);  // (the wheel's comes in screen pixels)
  switch (msg) {
    case WM_MOUSEMOVE:
      onMouseMove(wp, lp);
      return 0;
    case WM_MOUSELEAVE:
      tracking_ = false;
      mouseX_ = mouseY_ = -1;
      approach(kNowhere, kNowhere);
      updateHover(kNowhere, kNowhere);
      return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
      if (dialogMouse(msg, x, y) || menuMouse(WM_LBUTTONDOWN, x, y)) return 0;
      mouseDown(x, y, msg == WM_LBUTTONDBLCLK);
      return 0;
    case WM_LBUTTONUP:
      if (dialogMouse(msg, x, y) || menuMouse(msg, x, y)) return 0;
      mouseUp(x, y);
      return 0;
    case WM_XBUTTONUP:
      // The mouse's side buttons go back and forward, like in a browser.
      if (dialog_.kind == DialogKind::None && !menu_.isOpen() && !closing_)
        navigate(GET_XBUTTON_WPARAM(wp) == XBUTTON1 ? -1 : 1);
      return TRUE;
    case WM_RBUTTONDOWN:
      hideTip();
      if (menu_.isOpen()) menu_.close();
      dirty_ = true;
      return 0;
    case WM_RBUTTONUP:
      // The photo's menu, from a right click on the photo itself (Chrono 1's contextmenu).
      if (dialog_.kind == DialogKind::None && !closing_ && loaded_ && !drag_ && !overPanel(x, y) && !bubbleAt(x, y) &&
          overPhoto(x, y) && !cropping())
        openMenu(x, y);
      return 0;
    case WM_CAPTURECHANGED:
      if (reinterpret_cast<HWND>(lp) != hwnd_) onCaptureLost();
      return 0;
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL: {
      POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      ScreenToClient(hwnd_, &p);
      const float s = gfx_.scale();
      const float delta = -float(GET_WHEEL_DELTA_WPARAM(wp)) / float(WHEEL_DELTA) * kNotchPixels;
      if (msg == WM_MOUSEWHEEL) wheel(delta, 0, p.x / s, p.y / s);
      else wheel(0, -delta, p.x / s, p.y / s);
      return 0;
    }
  }
  return std::nullopt;
}

void Viewer::onMouseMove(WPARAM wp, LPARAM lp) {
  // (The test mode's mouse is not really there: Windows would say at once that it left.)
  if (!tracking_ && !hidden_) {
    TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, hwnd_, 0};
    tracking_ = TrackMouseEvent(&t);
  }
  const auto [x, y] = pointOf(lp);
  if (dialogMouse(WM_MOUSEMOVE, x, y) || menuMouse(WM_MOUSEMOVE, x, y)) return;
  if (miniPress_) {
    // Where the pointer is on the screen, since the window moves under it.
    POINT at{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    if (hidden_) {
      ClientToScreen(hwnd_, &at);
    } else {
      const DWORD p = GetMessagePos();
      at = {GET_X_LPARAM(p), GET_Y_LPARAM(p)};
    }
    dragMini(at, (wp & MK_LBUTTON) != 0);
    return;
  }
  mouseMove(x, y, (wp & MK_LBUTTON) != 0);
}

// Another window took the mouse: whatever held it lets go.
void Viewer::onCaptureLost() {
  if (drag_) dropDrag();
  if (heldTrack_) heldTrack_ = 0, scrub_ = -1;
  if (miniPress_) miniPress_.reset();
  dialog_.field.selecting = false;
  if (editor_) {
    editor_->comparing = false;
    dropHeld();
  }
  dirty_ = true;  // (a video at its end was waiting for the bar)
}

std::optional<LRESULT> Viewer::keyMessage(UINT msg, WPARAM wp, LPARAM lp) {
  const bool repeat = (lp & kKeyRepeat) != 0;
  switch (msg) {
    case WM_APPCOMMAND:
      if (mediaKey(mediaKeyOf(lp), 0, false)) return TRUE;
      return std::nullopt;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {
      if (msg == WM_SYSKEYDOWN && wp != VK_F10) return std::nullopt;  // Alt combinations stay Windows'
      const bool typing = dialog_.kind != DialogKind::None;
      key(wp, repeat);
      if (!typing && dialog_.kind != DialogKind::None) dropTyped(hwnd_);
      return 0;
    }
    case WM_IME_STARTCOMPOSITION:
    case WM_IME_COMPOSITION:
      if (dialog_.kind == DialogKind::Name || dialog_.kind == DialogKind::Resize) placeComposition(gfx_, dialog_.field, hwnd_);
      return std::nullopt;
    case WM_KEYUP:
      if (editor_ && editor_->comparing) editor_->comparing = false, dirty_ = true;
      return 0;
    case WM_CHAR:
      character(wchar_t(wp), repeat);
      return 0;
  }
  return std::nullopt;
}

void Viewer::placeOnWorkArea() { placeOver(hwnd_, monitorOf(hwnd_).rcWork); }

// In full screen, once the screen changed: the whole of the monitor the window is on now.
void Viewer::coverMonitor() { placeOver(hwnd_, monitorOf(hwnd_).rcMonitor); }

void Viewer::applySettings() {
  const Settings before = settings_;
  settings_ = loadSettings();
  gCalm = settings_.calm;
  say::language = settings_.language;
  if (settings_.dark != before.dark) gfx_.clearCaches();
  cinema_.go(onBlack() ? 1 : 0, 0.3, kEase);
  if (settings_.videoEnd != before.videoEnd) setAfterEnd(settings_.videoEnd);
  if (settings_.slideSeconds != before.slideSeconds) restartSlideshow();
  if (settings_.fillSmall != before.fillSmall && fitted_ && loaded_) fit(true);
  updateControls();
  dirty_ = true;
}

// ---------------------------------------------------------------------------------------------
// Files

void Viewer::initialize(const Entry& file) {
  versus_ = Versus{};
  files_ = {file};
  index_ = 0;
  load(Entrance::Pop);
  loader_->scan(file.path, ++scanTicket_);
}

void Viewer::refreshNeighbors() {
  if (current_.path.empty()) return;
  loader_->scan(current_.path, ++scanTicket_);
}

void Viewer::sortFiles() {
  const SortOrder o = order_;
  std::stable_sort(files_.begin(), files_.end(), [o](const Entry& a, const Entry& b) {
    int c = 0;
    switch (o.key) {
      case SortKey::Modified: c = a.modified < b.modified ? -1 : a.modified > b.modified; break;
      case SortKey::Size: c = a.size < b.size ? -1 : a.size > b.size; break;
      case SortKey::Format: c = StrCmpLogicalW(a.ext.c_str(), b.ext.c_str()); break;
      case SortKey::Name: c = StrCmpLogicalW(a.name.c_str(), b.name.c_str()); break;
    }
    if (o.descending) c = -c;
    // Equal keys fall back to the name, A–Z, so each order is stable and predictable.
    if (!c) c = StrCmpLogicalW(a.name.c_str(), b.name.c_str());
    return c < 0;
  });
}

void Viewer::onScanned(Scan* raw) {
  std::unique_ptr<Scan> s(raw);
  if (s->ticket != scanTicket_ || closing_) return;
  const std::wstring path = current_.path;
  if (s->found) {
    found(s->path);
    if (samePath(s->path, path)) {
      if (!current_.modified) dropBoard();  // (kept under the file's date, not known until now)
      // One that could not be shown, written since: it is tried again.
      const bool rewritten = !error_.empty() && current_.modified && stampOf(current_) != stampOf(s->file);
      current_ = files_[index_] = s->file;
      if (rewritten) load(Entrance::Pop);
    }
    dirty_ = true;
  }
  // One that could not be shown is there, or nobody can say: its error, then (broken).
  if (!failed_.empty() && (s->found || (s->listed && !s->ok))) showBroken(failed_);
  if (!s->ok || !samePath(folderOf(path), folderOf(s->path))) return;
  std::vector<Entry> list = std::move(s->files);
  // A photo skips the videos of its folder, and a video the photos.
  list.erase(std::remove_if(list.begin(), list.end(), [this](const Entry& e) { return isVideo(e.ext) != video_; }), list.end());
  auto find = [&](const std::vector<Entry>& v) {
    for (size_t i = 0; i < v.size(); i++)
      if (samePath(v[i].path, path)) return int(i);
    return -1;
  };
  std::vector<Entry> before = std::move(files_);
  files_ = std::move(list);
  sortFiles();
  int at = find(files_);
  if (at >= 0) {
    // The listing's own path and size replace what the photo was opened with.
    current_ = files_[at];
    index_ = at;
  } else if (!samePath(s->path, path)) {
    // The viewer went on to a file this listing lacks: another one says whether it is there.
    files_ = std::move(before);
    refreshNeighbors();
  } else if (s->found) {
    // Opened with a name the listing skips: it stays in the list all the same.
    files_.push_back(current_);
    sortFiles();
    index_ = find(files_);
  } else if (editor_) {
    files_ = std::move(before);  // deleted, but being edited: it stays until the editor goes
  } else if (files_.empty()) {
    // The photo on show was deleted (still drawn from memory) and the folder has no other.
    files_ = {current_};
    index_ = 0;
  } else {
    // Deleted: the viewer moves on.
    index_ = std::min(index_, int(files_.size()) - 1);
    leaveCompare();
    load(failed_.empty() ? Entrance::Next : entrance_);
  }
  if (!failed_.empty()) showBroken(failed_);  // (it stays, and it cannot be shown)
  if (loaded_) prefetch();
  dirty_ = true;
}

// What is kept of a file that was written since it was read is no longer it.
void Viewer::dropOutdated(const Entry& file) {
  if (!file.modified) return;  // (just opened, its date not known yet: `prefetch` has it read again if it changed)
  const auto outdated = [&](auto& p) { return samePath(p->path, file.path) && p->stamp != stampOf(file); };
  std::erase_if(cache_, outdated);
  std::erase_if(previews_, outdated);
}

std::shared_ptr<Photo> Viewer::cached(const std::wstring& path) { return takeRecent(cache_, path); }

std::shared_ptr<Photo> Viewer::light(const std::wstring& path) { return takeRecent(previews_, path); }

void Viewer::load(Entrance kind) {
  if (files_.empty()) return;
  land();
  rememberPlace();
  dropBoard();
  dropEditor();
  hasOriginal_ = animated_ = severalPages_ = false;
  current_ = files_[index_];
  const uint64_t ticket = ++request_;
  entrance_ = kind;
  loaded_ = false;
  editSoon_ = wallSoon_ = false;
  leaveWallpaper();
  error_.clear();
  failed_.clear();
  photo_.reset();
  stopMotion();
  ended_ = false;
  video_ = isVideo(current_.ext);
  if (video_ != barVideo_) {
    // The other kind's toolbar comes in.
    showOrder_ = false;
    buildBubbles();
    if (!held_) bubblesIn();
    cinema_.go(onBlack() ? 1 : 0, 0.3, kEase);
  }
  if (!video_) {
    player_.stop();
    media_.clear();
    setMini(false);  // a photo never shows in the mini player
  }
  if (video_) {
    alone_ = false;
    loader_->want({});
    loadVideo();
    dirty_ = true;
    return;
  }
  dropOutdated(current_);
  if (auto p = cached(current_.path)) {
    if (p->ok) {
      show(p);
      return;
    }
  }
  // Its light copy meanwhile, if there is one: the whole photo takes its place as it comes.
  if (auto p = light(current_.path)) {
    show(p);
    return;
  }
  // Both at once, a thread each: whichever comes first shows.
  waitSince_ = now();
  loader_->want({{current_.path, ticket, false, true}, {current_.path, ticket}});
  dirty_ = true;
}

std::shared_ptr<Photo> Viewer::upload(const Decoded& d) {
  auto p = std::make_shared<Photo>();
  p->path = d.path;
  p->stamp = d.stamp;
  p->ok = d.ok;
  p->error = d.error;
  p->orientation = d.orientation;
  p->camera = d.camera;
  if (!d.ok) return p;
  if (d.svg) {
    uploadSvg(d, *p);
    return p;
  }
  p->pw = d.width;
  p->ph = d.height;
  p->streamed = d.streamed;
  if (d.preview) {
    p->preview = true;
    p->pw = d.fullWidth;
    p->ph = d.fullHeight;
  }
  if (d.giant) {
    p->giant = true;
    p->ow = d.width;
    p->oh = d.height;
    p->pw = d.fullWidth;
    p->ph = d.fullHeight;
  }
  p->alpha = d.alpha;
  p->delays = d.delays;
  for (int ms : d.delays) p->totalDelay += ms;
  p->laps = d.laps;
  if (!d.card.empty()) openOnCard(d, *p);
  else if (uploadPixels(d, *p) && p->frames.size() == 1 && !d.preview && !d.streamed) makeLevels(*p, d.width, d.height);
  return p;
}

void Viewer::uploadSvg(const Decoded& d, Photo& p) {
  ComPtr<IStream> stream =
      SHCreateMemStream(reinterpret_cast<const BYTE*>(d.svgText.data()), (UINT)d.svgText.size());
  gfx_.dc()->CreateSvgDocument(stream.Get(), D2D1::SizeF(d.svgWidth, d.svgHeight), &p.svg);
  if (!p.svg) {
    p.ok = false;
    p.error = say::brokenPicture();
    return;
  }
  p.svgExact = d.svgExact;
  p.svgW = d.svgWidth;
  p.svgH = d.svgHeight;
  p.pw = d.width;
  p.ph = d.height;
  p.alpha = true;
}

// Already on the card: only opened, a few microseconds each, and the rest of a GIF as it plays.
void Viewer::openOnCard(const Decoded& d, Photo& p) {
  for (auto& levels : d.card) {
    auto& to = p.frames.emplace_back();
    for (auto& l : levels) to.push_back({l});
  }
  for (auto& l : p.frames[0])
    if (!bitmapOf(l)) {
      p.frames.clear();  // (the card was reset meanwhile, or does not share)
      return;
    }
}

// The pixels the window was handed, each frame as a bitmap; false when the card has no room.
bool Viewer::uploadPixels(const Decoded& d, Photo& p) {
  // Photo bitmaps are 96 DPI: one pixel is one unit, whatever the screen's scale.
  const auto props = D2D1::BitmapProperties1(
      D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
  for (auto& pixels : d.frames) {
    ComPtr<ID2D1Bitmap1> bmp;
    if (FAILED(gfx_.dc()->CreateBitmap(D2D1::SizeU(d.width, d.height), pixels.data(), d.width * 4, props, &bmp))) {
      p.ok = false;
      p.error = say::tooLargeToShow();
      p.frames.clear();
      return false;
    }
    p.frames.push_back({{{}, bmp}});
  }
  return true;
}

// Smaller copies of a still photo, each half the one before, so it stays smooth while it zooms and moves.
void Viewer::makeLevels(Photo& p, UINT w, UINT h) {
  const auto targetProps = D2D1::BitmapProperties1(
      D2D1_BITMAP_OPTIONS_TARGET, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
  auto* dc = gfx_.dc();
  ComPtr<ID2D1Image> old;
  dc->GetTarget(&old);
  while (std::max(w, h) > kSmallestLevel) {
    const UINT nw = std::max<UINT>(1, w / 2), nh = std::max<UINT>(1, h / 2);
    ComPtr<ID2D1Bitmap1> level;
    if (FAILED(dc->CreateBitmap(D2D1::SizeU(nw, nh), nullptr, 0, targetProps, &level))) break;
    dc->SetTarget(level.Get());
    dc->SetDpi(96, 96);
    dc->BeginDraw();
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
    dc->Clear(D2D1::ColorF(0, 0, 0, 0));
    dc->DrawBitmap(p.frames[0].back().bitmap.Get(), D2D1::RectF(0, 0, float(nw), float(nh)), 1,
                   D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
    dc->EndDraw();
    p.frames[0].push_back({{}, level});
    w = nw;
    h = nh;
  }
  dc->SetTarget(old.Get());
  dc->SetDpi(gfx_.dpi(), gfx_.dpi());
}

ID2D1Bitmap1* Viewer::bitmapOf(Photo::Level& level) {
  if (!level.bitmap && level.card.handle) level.bitmap = gfx_.shared(level.card.handle, true);
  return level.bitmap.Get();
}

void Viewer::onDecoded(Decoded* raw) {
  std::unique_ptr<Decoded> d(raw);
  if (closing_ || gfx_.lost()) return;  // (with a new card it is read again)
  const bool mine = !video_ && samePath(d->path, current_.path);
  if (d->preview) {
    onLightCopy(*d, mine);
    return;
  }
  const bool soft = loaded_ && photo_ && photo_->preview;  // what is on show is the photo's light copy
  auto p = upload(*d);
  const bool other = versus_.on && !mine && samePath(d->path, versus_.path);
  // Read again, since its file was written over.
  const bool rewritten = mine && loaded_ && photo_ && !soft && !editor_ && p->stamp != photo_->stamp;
  const bool otherRewritten = other && versus_.photo && !versus_.photo->preview && p->stamp != versus_.photo->stamp;
  if (p->ok && !p->svg && p->frames.empty()) {
    if ((!loaded_ || soft || rewritten) && mine) loader_->want({{d->path, request_, true}});
    else if (other && !versus_.inMemory) versus_.inMemory = true, prefetch();
    return;
  }
  if ((rewritten || otherRewritten) && !p->ok) return;  // (still being written: what shows stays)
  if (other && !p->ok) {
    // The other photo cannot be read: the one on show stays as it was.
    leaveCompare();
    notify(say::otherNotShown(), NoticeKind::Error);
    return;
  }
  if (p->ok) keepWhole(p);
  // Its size and date are those it was read with, which the folder's listing may not have yet.
  if (mine && p->ok) {
    current_.size = p->stamp.size;
    current_.modified = p->stamp.modified;
    files_[index_] = current_;
  }
  if (otherRewritten) {
    versus_.photo = p;
    versus_.start = now();
    sharpB_.clear();
    dirty_ = true;
  }
  if (rewritten || (soft && mine)) {
    if (p->ok) takePlace(p);
    else broken(p->error);
    dirty_ = true;
    return;
  }
  // (Asked for ahead of time or not, it is the photo the viewer waits for.)
  if (loaded_ || video_ || !error_.empty() || !samePath(d->path, current_.path)) return;
  if (p->ok) show(p);
  else broken(p->error);
}

// The whole photo takes the place of its light copy just as it is on screen, or of what its file was
// before it was written over.
void Viewer::takePlace(const std::shared_ptr<Photo>& p) {
  const bool rewritten = p->stamp != photo_->stamp;
  const bool reshaped = p->pw != photo_->pw || p->ph != photo_->ph || p->orientation != photo_->orientation;
  photo_ = p;
  gifStart_ = now();  // an animation begins as it comes
  if (!rewritten) return;
  sharp_.clear();
  if (reshaped) fit(true);
  askAbout();
}

// Kept for when the photo is passed by, and shown at once if it is the one awaited. One that could
// not be made says nothing: the whole photo will.
void Viewer::onLightCopy(const Decoded& d, bool mine) {
  const bool whole = std::any_of(cache_.begin(), cache_.end(), [&](auto& c) { return samePath(c->path, d.path); });
  if (!d.ok || whole) return;
  auto p = upload(d);
  // (An SVG comes whole: it is kept here all the same, and shows as the photo it is.)
  if (!p->ok || (p->frames.empty() && !p->svg)) return;
  std::erase_if(previews_, [&](auto& c) { return c != photo_ && samePath(c->path, p->path); });
  previews_.push_back(p);
  // A dozen at most, and no more than 128 MiB of them on the card (on a large screen they are larger).
  auto weight = [&] {
    uint64_t bytes = 0;
    for (auto& c : previews_)
      if (ID2D1Bitmap1* b = c->frames.empty() ? nullptr : bitmapOf(c->frames[0][0])) bytes += uint64_t(b->GetPixelSize().width) * b->GetPixelSize().height * 4;
    return bytes;
  };
  while (previews_.size() > kLightCopiesKept || weight() > kLightCopiesBytes)
    if (!dropOldest(previews_)) break;
  if (mine && !loaded_ && error_.empty()) show(p);
}

// The photo on show and its neighbors; older ones leave the graphics card.
void Viewer::keepWhole(const std::shared_ptr<Photo>& p) {
  for (auto it = cache_.begin(); it != cache_.end(); ++it)
    if (samePath((*it)->path, p->path)) {
      cache_.erase(it);
      break;
    }
  cache_.push_back(p);
  while (cache_.size() > kPhotosKept)
    if (!dropOldest(cache_)) break;
}

// The least recently used photo of `list` but the one on show; false when there is none.
bool Viewer::dropOldest(std::vector<std::shared_ptr<Photo>>& list) {
  auto oldest = std::find_if(list.begin(), list.end(), [&](auto& c) { return c != photo_; });
  if (oldest == list.end()) return false;
  list.erase(oldest);
  return true;
}

void Viewer::bubblesIn() {
  // bub-in, one after another.
  for (auto& b : bubbles_) b.in.play(0, 1, 0.5, kSpring, b.index * 0.022 + 0.08);
  seekIn_.play(0, 1, 0.5, kSpring, 0.04);
  volumeIn_.play(0, 1, 0.5, kSpring, 0.022 + 0.08);
}

void Viewer::show(std::shared_ptr<Photo> p) {
  found(p->path);
  photo_ = p;
  loaded_ = true;
  if (p->preview) {
    softSince_ = now();
    SetTimer(hwnd_, kTimerWhole, kWholeHurryMs, nullptr);
  }
  error_.clear();
  rotation_ = 0;
  gifStart_ = now();
  fit(true);
  switch (entrance_) {
    case Entrance::Pop:
      if (held_) takeOff();
      else enter_.play(0, 1, 0.5, kSpring);  // photo-pop
      break;
    case Entrance::Next:
    case Entrance::Prev: enter_.play(0, 1, 0.45, kSpring); break;     // photo-next / photo-prev
  }
  // Without a flight the library fades as the photo shows.
  if (!flight_.active) entered();
  if (!p->svgExact) notify(say::drawingInexact(), NoticeKind::Error);
  askAbout();
  prefetch();
  dirty_ = true;
}

void Viewer::found(const std::wstring& path) {
  if (opened_.empty() || !samePath(path, opened_)) return;
  const std::wstring opened = std::exchange(opened_, L"");
  const std::wstring ext = extensionOf(opened);
  if (onOpened && (isImage(ext) || isVideo(ext))) onOpened(opened);
}

// A notice says what is wrong with library.json, unless a window already said it.
void Viewer::tellStore() {
  const std::wstring notice = store().notice();
  if (entering_ || notice == store().told) return;
  store().told = notice;
  if (notice.empty()) return;
  notify(notice, NoticeKind::Error);
  SetTimer(hwnd_, kTimerNotice, kStoreNoticeMs, nullptr);  // (it takes longer to read than the others)
}

void Viewer::broken(const std::wstring& reason) {
  if (files_.size() < 2) {
    showBroken(reason);
    return;
  }
  // One of several: deleted while the viewer was open, the viewer moves on without it (onScanned).
  failed_ = reason;
  refreshNeighbors();
}

void Viewer::showBroken(const std::wstring& reason) {
  error_ = reason;
  failed_.clear();
  loaded_ = false;
  photo_.reset();
  media_.clear();
  setMini(false);
  if (held_) showWithoutCard();
  entered();
  enter_.play(0, 1, 0.5, kSpring);
  dirty_ = true;
}

void Viewer::prefetch() {
  if (video_) return;
  std::vector<Loader::Want> wanted;
  // The photo on show from its light copy: the whole of it, before anything else.
  // Gently while the light copy is on its way in, so its frames come first; at rest, in a hurry.
  // Whole already, it is read again if another program wrote it (but not under the editor).
  if (previewNow())
    wanted.push_back({current_.path, request_, false, false, now() - softSince_ < kLightCopyIn});
  else if (loaded_ && photo_ && !editor_)
    wanted.push_back({current_.path, request_, false, false, true, photo_->stamp});
  // The photo it is compared with, awaited too: its light copy, then the whole of it.
  if (versus_.on && versus_.photo && !versus_.photo->preview) {
    wanted.push_back({versus_.path, request_, versus_.inMemory, false, true, versus_.photo->stamp});
  } else if (versus_.on) {
    auto has = [&](auto& c) { return samePath(c->path, versus_.path); };
    if (std::none_of(cache_.begin(), cache_.end(), has)) {
      if (!versus_.photo && std::none_of(previews_.begin(), previews_.end(), has))
        wanted.push_back({versus_.path, request_, false, true});
      wanted.push_back({versus_.path, request_, versus_.inMemory, false});
    }
  }
  if (files_.size() > 1) {
    const int count = int(files_.size());
    auto ask = [&](int away, bool preview) {
      const Entry& e = files_[((index_ + away) % count + count) % count];
      if (samePath(e.path, current_.path) || isVideo(e.ext)) return;
      if (versus_.on && samePath(e.path, versus_.path)) return;
      dropOutdated(e);
      auto has = [&](auto& c) { return samePath(c->path, e.path); };
      if (std::any_of(cache_.begin(), cache_.end(), has)) return;
      // (A light copy that is the whole photo, an SVG, is all there is to ask for.)
      if (std::any_of(previews_.begin(), previews_.end(), [&](auto& c) { return has(c) && (preview || !c->preview); })) return;
      for (auto& w : wanted)
        if (w.path == e.path && w.preview == preview) return;
      wanted.push_back({e.path, 0, false, preview});
    };
    const int way = entrance_ == Entrance::Prev ? -1 : 1;
    for (const Ahead& a : kAhead) ask(a.away * way, a.preview);
  }
  loader_->want(std::move(wanted));
}

void Viewer::navigate(int delta) {
  if (files_.size() < 2 || closing_ || wall_.on) return;
  // Comparing, the photo on show stays and the other side goes through the folder.
  if (versus_.on) {
    stepCompare(delta);
    return;
  }
  go(int((index_ + delta + files_.size()) % files_.size()), delta > 0 ? Entrance::Next : Entrance::Prev);
}

void Viewer::go(int next, Entrance kind) {
  if (closing_) return;
  // The editor lets go first, asking about unsaved changes.
  if (editor_) {
    leaveEditing([this, next, kind] { go(next, kind); });
    return;
  }
  versus_ = Versus{};
  if (held_) showWithoutCard();
  // A photo reached by hand in a slideshow stays its whole time too.
  if (playing_) restartSlideshow();
  index_ = next;
  load(kind);
}

void Viewer::choose(SortKey key) {
  // Each key starts in the direction people usually want: names A–Z, newest and largest first.
  const bool startDown = key == SortKey::Modified || key == SortKey::Size;
  order_ = key == order_.key ? SortOrder{key, !order_.descending} : SortOrder{key, startDown};
  saveOrder(order_);
  const std::wstring path = current_.path;
  sortFiles();
  for (size_t i = 0; i < files_.size(); i++)
    if (samePath(files_[i].path, path)) index_ = int(i);
  if (loaded_) prefetch();
  showOrder_ = false;
  wake();
}

void Viewer::pickFile() {
  ComPtr<IFileOpenDialog> dialog;
  if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
    return;
  const std::wstring pattern = mediaPattern();
  const COMDLG_FILTERSPEC types[] = {{say::picturesAndVideos(), pattern.c_str()}};
  dialog->SetFileTypes(1, types);
  if (!current_.path.empty()) {
    ComPtr<IShellItem> folder;
    if (SUCCEEDED(SHCreateItemFromParsingName(plainPath(folderOf(current_.path)).c_str(), nullptr,
                                              IID_PPV_ARGS(&folder))))
      dialog->SetFolder(folder.Get());
  }
  if (FAILED(dialog->Show(hwnd_))) return;
  ComPtr<IShellItem> item;
  PWSTR chosen = nullptr;
  if (SUCCEEDED(dialog->GetResult(&item)) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &chosen))) {
    open(chosen);
    CoTaskMemFree(chosen);
  }
}

// ---------------------------------------------------------------------------------------------
// View

float Viewer::baseW() const {
  if (editor_ && editor_->ready) return float(editor_->fitted.w) / gfx_.scale();
  if (!photo_) return 0;
  if (photo_->svg) return photo_->svgW;
  const bool turned = photo_->orientation >= 5;
  // Proporción stretches a video to another shape; its height stays.
  if (photo_->video && aspect_ > 0) return float(photo_->ph * aspect_) / gfx_.scale();
  // Raster sizes are in device pixels, so 100 % gives every pixel of the photo its own pixel on
  // screen, even on scaled (125 %, 150 %) displays.
  return float(turned ? photo_->ph : photo_->pw) / gfx_.scale();
}

float Viewer::baseH() const {
  if (editor_ && editor_->ready) return float(editor_->fitted.h) / gfx_.scale();
  if (!photo_) return 0;
  if (photo_->svg) return photo_->svgH;
  const bool turned = photo_->orientation >= 5;
  return float(turned ? photo_->pw : photo_->ph) / gfx_.scale();
}

float Viewer::fitScale() const {
  const float w = baseW(), h = baseH(), sw = stage().w, sh = stage().h;
  if (!w || !h || !sw || !sh) return 1;
  const float vw = swapped() ? h : w, vh = swapped() ? w : h;
  // The wallpaper's frame: the photo whole inside it, or covering it.
  if (wall_.on) {
    const RectF f = wallFrame();
    return wall_.fill ? std::max(f.w / vw, f.h / vh) : std::min(f.w / vw, f.h / vh);
  }
  // Recortar para llenar covers the screen, and in full screen a video fills it.
  if (video_ && cover_) return std::max(sw / vw, sh / vh);
  if (mini_ && std::fabs((sw / vw) / (sh / vh) - 1) < 0.01f) return std::max(sw / vw, sh / vh);  // (a window is whole pixels)
  if (locked() || mini_) return std::min(sw / vw, sh / vh);
  // Nothing grows past 100 % to fit, unless Ajustes lets small photos grow.
  const float most = settings_.fillSmall && !video_ ? 1e9f : 1.f;
  return std::min({std::max(1.f, sw - kFitMargin) / (swapped() ? h : w), std::max(1.f, sh - kFitMargin) / (swapped() ? w : h), most});
}

D2D1_POINT_2F Viewer::limits() const {
  const float w = (swapped() ? baseH() : baseW()) * scale_;
  const float h = (swapped() ? baseW() : baseH()) * scale_;
  // A video in full screen pans only as far as its edges; fitted it does not move at all.
  if (locked() && scale_ <= fitScale() * 1.001f) return {0, 0};
  // In the wallpaper's frame, filling it, the photo always covers it (the frame is centered on the
  // stage); whole, it stays where it is.
  if (wall_.on) {
    if (!wall_.fill) return {0, 0};
    const RectF f = wallFrame();
    return {std::max(0.f, (w - f.w) / 2), std::max(0.f, (h - f.h) / 2)};
  }
  if (locked()) return {std::max(0.f, (w - gfx_.widthDip()) / 2), std::max(0.f, (h - gfx_.heightDip()) / 2)};
  // Free movement: the photo may leave the stage but always keeps an edge in sight.
  const float keepX = std::min(kKeepInSight, w * kKeepShare), keepY = std::min(kKeepInSight, h * kKeepShare);
  return {std::max(0.f, (w + stage().w) / 2 - keepX), std::max(0.f, (h + gfx_.heightDip()) / 2 - keepY)};
}

float Viewer::rubber(float value, float limit, float size) const {
  if (locked()) return std::max(-limit, std::min(limit, value));
  const float distance = std::fabs(value);
  if (distance <= limit) return value;
  const float over = distance - limit;
  return std::copysign(limit + (over * size * kElastic) / (size + kElastic * over), value);
}

// `f` is how much of a step of 1/60 s goes by (1 or less), so the photo moves the same at any refresh
// rate, and on every frame.
void Viewer::step(float f) {
  followZoom(f);
  if (drag_) return;
  if (homing_) {
    goHome(f);
    return;
  }
  const auto bounds = limits();
  stepAxis(pos_.x, vel_.x, bounds.x, f);
  stepAxis(pos_.y, vel_.y, bounds.y, f);
  raw_ = pos_;
}

// The zoom goes toward the one asked for, around its anchor.
void Viewer::followZoom(float f) {
  const float previous = scale_;
  if (std::fabs(target_ - scale_) > kZoomStop) {
    scale_ += (target_ - scale_) * (1 - std::pow(kZoomFollow, f));
    const float ratio = scale_ / previous;
    auto zoomed = [&](Point p) {
      return Point{anchor_.x - (anchor_.x - p.x) * ratio, anchor_.y - (anchor_.y - p.y) * ratio};
    };
    if (drag_) {
      // Zoom the held position and rebase the drag on it, so the grabbed point stays under the
      // cursor and the next move continues from here.
      raw_ = zoomed(raw_);
      drag_->px = raw_.x - (drag_->prevX - drag_->sx);
      drag_->py = raw_.y - (drag_->prevY - drag_->sy);
      pos_ = raw_;
    } else {
      pos_ = zoomed(pos_);
      raw_ = pos_;
    }
  } else {
    scale_ = target_;
  }
}

// Back to the middle, slowing as it nears it.
void Viewer::goHome(float f) {
  const float left = std::pow(kHomeFollow, f);
  pos_ = {pos_.x * left, pos_.y * left};
  vel_ = {};
  if (std::hypot(pos_.x, pos_.y) < kHomeStop) {
    pos_ = {};
    homing_ = false;
  }
  raw_ = pos_;
}

// One axis of the photo's place and speed, free within ±`limit`.
void Viewer::stepAxis(float& place, float& speed, float limit, float f) const {
  // In full screen a video stops at its edges rather than springing back from past them.
  if (locked() && std::fabs(place) > limit) place = std::copysign(limit, place), speed = 0;
  if (std::fabs(place) > limit) {
    // Past the edge: a damped spring pulls the photo back to the limit.
    const float edge = std::max(-limit, std::min(limit, place));
    speed = (speed + (edge - place) * kStiffness * f) * std::pow(kDamp, f);
    float next = place + speed * f;
    if ((edge - place) * (edge - next) <= 0 || (std::fabs(next - edge) < kEdgeStop && std::fabs(speed) < kEdgeStopSpeed)) {
      next = edge;
      speed = 0;
    }
    place = next;
  } else {
    // (What it goes in whole steps, cut where this one ends.)
    const float slowed = std::pow(kFriction, f);
    place += speed * kFriction * (1 - slowed) / (1 - kFriction);
    speed *= slowed;
    if (std::fabs(speed) < kStopSpeed) speed = 0;
  }
}

bool Viewer::settled() const {
  const auto b = limits();
  return !drag_ && !homing_ && scale_ == target_ && !vel_.x && !vel_.y && std::fabs(pos_.x) <= b.x &&
         std::fabs(pos_.y) <= b.y;
}

void Viewer::tick() {
  const double t = now();
  if (settled()) {
    lastStep_ = 0;
    moving_ = false;
    late_ = 0;
    return;
  }
  // Frames show a whole number of refreshes apart, whenever each began to be drawn.
  double passed = lastStep_ ? t - lastStep_ : refresh_;
  if (passed > refresh_ / 2) passed = std::round(passed / refresh_) * refresh_;
  if (late_ < kLateFrames) late_ = passed > refresh_ * 1.5 ? late_ + 1 : 0;
  lastStep_ = t;
  for (double left = std::min(kLongestStep, passed) / kStep; left > 1e-4; left -= 1) step(float(std::min(1.0, left)));
  moving_ = !settled();
  if (!moving_) lastStep_ = 0, late_ = 0;
}

// The photo goes at once to where it was on its way to: the zoom asked for, a glide's end, its edges.
void Viewer::settle() {
  for (int i = 0; i < kMostSettleSteps && !settled(); i++) step(1);
}

void Viewer::stopMotion() {
  if (drag_ && actions::holdsMouse(hwnd_)) {
    drag_.reset();
    actions::freeMouse(hwnd_);
  }
  drag_.reset();
  homing_ = false;
  vel_ = {};
  lift_.go(0, kLiftTime, kEase);
}

void Viewer::setZoom(float next, const POINT* at) {
  if (!loaded_ || cropping() || (wall_.on && !wall_.fill)) return;
  land();
  if (at) anchor_ = {at->x - stage().cx(), at->y - stage().cy()};
  else anchor_ = {};
  if (wall_.on) {
    // Filling the wallpaper's frame: from covering it to eight times closer.
    const float f = fitScale();
    target_ = std::min(f * kWallMostZoom, std::max(f, next));
    homing_ = false;
    fitted_ = false;
    dirty_ = true;
    wake();
    return;
  }
  // Out to 60 % of fitting and in to 600 %; a small photo that fitting grew still comes down to
  // its own size and past it, and stays as large as it fits.
  const float f = fitScale();
  target_ = clampZoom(std::min(std::max(kMostZoom, f), std::max(std::min(1.f, f) * kLeastOfFit, next)));
  homing_ = false;
  fitted_ = false;
  dirty_ = true;
  wake();
}

void Viewer::fit(bool instant) {
  land();
  target_ = fitScale();
  anchor_ = {};
  vel_ = {};
  // A fitted photo sits centered, wherever the zoom or the pan left it.
  homing_ = !instant;
  fitted_ = true;
  if (instant) {
    scale_ = target_;
    pos_ = raw_ = {};
  }
  dirty_ = true;
}

void Viewer::center() {
  if (cropping() || wall_.on) return;
  land();
  homing_ = true;
  vel_ = {};
  dirty_ = true;
  wake();
}

void Viewer::rotate(int delta) {
  // In the editor the turn is part of the edit, and is saved with it.
  if (editor_) {
    turnEditing(delta > 0 ? 1 : -1);
    wake();
    return;
  }
  land();
  rotation_ += delta;
  if (mini_) placeMini(false);
  if (fitted_) fit(true);
  dirty_ = true;
  wake();
}

// The photo is let go where the drag left it (pulled back inside its limits as it was drawn).
std::unique_ptr<Viewer::Drag> Viewer::endDrag() {
  if (!drag_) return nullptr;
  const auto bounds = limits();
  pos_ = {rubber(raw_.x, bounds.x, stage().w), rubber(raw_.y, bounds.y, gfx_.heightDip())};
  raw_ = pos_;
  std::unique_ptr<Drag> d = std::move(drag_);
  actions::freeMouse(hwnd_);
  vel_ = {};
  lift_.go(0, kLiftTime, kEase);
  return d;
}

void Viewer::dropDrag() {
  if (endDrag()) dirty_ = true;
}

// Let go while moving, the photo glides on.
void Viewer::throwDrag() {
  std::unique_ptr<Drag> d = endDrag();
  if (!d) return;
  const double t = now();
  std::vector<Sample> recent;
  for (auto& s : d->samples)
    if (t - s.t < kThrowWindow) recent.push_back(s);
  if (recent.size() < 2 && d->samples.size() >= 2) recent.assign(d->samples.end() - 2, d->samples.end());
  if (recent.size() >= 2) {
    const Sample a = recent.front(), b = recent.back();
    if (b.t - a.t > kThrowShortest && t - b.t < kThrowStale) {
      const double frames = kStep / (b.t - a.t);
      const float rx = float((b.x - a.x) * frames), ry = float((b.y - a.y) * frames);
      const float speed = std::hypot(rx, ry);
      if (speed > kThrowSlowest) {
        const float gain = float((kThrowFastest * std::tanh(std::pow((speed - kThrowSlowest) / kThrowFastest, 1.7))) / speed *
                                 std::min(1.0, std::pow(d->travel / kThrowTravel, 1.2)));
        float vx = rx * gain, vy = ry * gain;
        // Never glide further than 80 % of the distance actually dragged.
        const float glide = std::hypot(vx, vy) * kFriction / (1 - kFriction);
        const float most = d->travel * kGlideShare;
        if (glide > most) {
          vx *= most / glide;
          vy *= most / glide;
        }
        vel_ = {vx, vy};
      }
    }
  }
  dirty_ = true;
}

RectF Viewer::photoBox() const {
  const float w = (swapped() ? baseH() : baseW()) * scale_;
  const float h = (swapped() ? baseW() : baseH()) * scale_;
  float x = pos_.x, y = pos_.y;
  if (drag_) {
    const auto b = limits();
    x = rubber(raw_.x, b.x, stage().w);
    y = rubber(raw_.y, b.y, gfx_.heightDip());
  }
  // The top-left corner lands on a whole device pixel; half-pixel offsets blur the photo.
  const float s = gfx_.scale();
  auto snap = [s](float v) { return std::round(v * s) / s; };
  return {snap(stage().cx() + x - w / 2), snap(stage().cy() + y - h / 2), w, h};
}

bool Viewer::overPhoto(float x, float y) const {
  return loaded_ && photo_ && x >= stage().x && photoBox().contains(x, y);
}

// ---------------------------------------------------------------------------------------------
// Window states

void Viewer::toggleFullscreen() {
  setMini(false);
  setFullscreen(!fullscreen_);
}

void Viewer::setFullscreen(bool on) {
  if (on == fullscreen_) return;
  land();
  if (on) {
    GetWindowRect(hwnd_, &windowed_);
    const RECT r = monitorOf(hwnd_).rcMonitor;
    fullscreen_ = true;
    SetWindowPos(hwnd_, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOACTIVATE);
  } else {
    fullscreen_ = false;
    alone_ = false;
    SetWindowPos(hwnd_, nullptr, windowed_.left, windowed_.top, windowed_.right - windowed_.left,
                 windowed_.bottom - windowed_.top, SWP_NOZORDER | SWP_NOACTIVATE);
    placeOnWorkArea();
  }
  cinema_.go(onBlack() ? 1 : 0, 0.3, kEase);
  // A video fills the screen even when the window keeps its size (the taskbar hidden).
  if (video_ && loaded_ && fitted_) fit(true);
  updateControls();
  wake();
}

void Viewer::toggleSlideshow() {
  if (!playing_) leaveCompare();
  playing_ = !playing_;
  breatheStart_ = now();
  for (auto& b : bubbles_)
    if (b.act == Act::Slideshow) b.iconPop.play(0, 1, 0.4, kSpring);  // icon-pop
  restartSlideshow();
  wake();
}

void Viewer::restartSlideshow() {
  KillTimer(hwnd_, kTimerSlide);
  if (playing_) SetTimer(hwnd_, kTimerSlide, settings_.slideSeconds * 1000, nullptr);
}

void Viewer::close() {
  if (closing_) return;
  // The editor lets go first; the edit goes with the viewer, so it fades rather than flies back.
  if (editor_ && !editor_->leaving) {
    leaveEditing([this] { close(); }, true);
    return;
  }
  closing_ = true;
  stopForClosing();
  // The library no longer goes: it comes back under the viewer instead.
  arriveAt_ = 0;
  entering_ = false;
  const bool entering = held_ || (flight_.active && !flight_.back);
  // (two photos compared go together, so the viewer fades)
  const bool back = !gCalm && loaded_ && photo_ && error_.empty() && !entering && !mini_ && !editor_ && rotation_ % 360 == 0 &&
                    !versus_.on;
  if (versus_.dragging) compareUp();
  ScreenCard card;
  if (!gCalm && onLeaving) card = onLeaving(back ? current_.path : L"");
  chromeOut_.play(1, 0, 0.2, kEase);
  if (!gCalm && !held_ && flight_.active && !flight_.back) {
    letGoOnTheWay();
    return;
  }
  const RectF to = card.valid() ? toStage(card) : RectF{};
  if (back && onStage(to)) {
    flyBack(to, card.radius / gfx_.scale());
    return;
  }
  leave_ = Leave::Fade;
  fade_.go(0, 0.2, kEase);  // exit-fade
  if (!fade_.active()) DestroyWindow(hwnd_);
  dirty_ = true;
}

// Whatever moves or waits stops as the viewer goes.
void Viewer::stopForClosing() {
  playing_ = false;
  // The frame goes with the viewer; its bar fades with the rest.
  wall_.on = false;
  KillTimer(hwnd_, kTimerSlide);
  hideTip();
  stopMotion();
  if (menu_.isOpen()) menu_.close();
  heldTrack_ = 0;
  scrub_ = -1;
  if (video_) player_.pause();  // it goes on its frame, in silence
  rememberPlace();
  miniPress_.reset();
  // The library comes back under it, so it goes down among the other windows.
  if (mini_) SetWindowPos(hwnd_, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

// A dialog on show goes at once where only the photo is left to move: nothing would fade it, and it would
// stand whole until the end. (A viewer that fades takes it along.)
void Viewer::dropDialog() {
  if (dialog_.field.selecting) actions::freeMouse(hwnd_);
  dialog_ = {};
}

// Closed on its way in: the photo fades where it is, a little smaller (0.92, 0.22 s), with the
// darkening, while its card shows its own photo again.
void Viewer::letGoOnTheWay() {
  dropDialog();
  float radius;
  letBox_ = flightBox(radius);
  flight_.active = false;
  scrim_.set(scrimNow(now()));
  scrim_.go(0, 0.2, kEase);
  leave_ = Leave::LetGo;
  letGo_.play(0, 1, 0.22, kEase);
  if (onLetGo) onLetGo(current_.path);
  dirty_ = true;
}

// Back to its card (`to`, with its corners' `radius`), the darkening fading on the same frames.
void Viewer::flyBack(const RectF& to, float radius) {
  dropDialog();
  leave_ = Leave::Fly;
  leaveScrim_ = clamp01(scrim_.value());
  leaveCinema_ = clamp01(cinema_.value());
  flight_ = {};
  flight_.active = flight_.back = true;
  flight_.from = photoBox();
  flight_.to = to;
  flight_.r1 = radius;
  flight_.total = kFlightBack;
  dirty_ = true;
}

// ---------------------------------------------------------------------------------------------
// The move between the library and the viewer

RectF Viewer::toStage(const ScreenCard& card) const {
  RECT w;
  GetWindowRect(hwnd_, &w);
  const float s = gfx_.scale();
  return {(card.box.x - w.left) / s, (card.box.y - w.top) / s, card.box.w / s, card.box.h / s};
}

bool Viewer::onStage(const RectF& r) const {
  // The card lies on this screen, give or take a pixel (on another monitor the photo just shows).
  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  return r.w >= kSmallestCard && r.h >= kSmallestCard && r.x >= -1 && r.y >= -1 && r.right() <= W + 1 && r.bottom() <= H + 1;
}

void Viewer::takeOff() {
  // The photo is ready: off it goes from its card, with the darkening and the bubbles.
  held_ = false;
  bubblesIn();
  const RectF from = toStage(origin_);
  const float radius = origin_.radius / gfx_.scale();
  origin_ = {};
  if (!onStage(from)) {
    scrim_.play(0, 1, kScrimIn, kEase);
    enter_.play(0, 1, 0.5, kSpring);
    return;
  }
  flight_ = {};
  flight_.active = true;
  flight_.from = from;
  flight_.to = photoBox();
  flight_.r0 = radius;
  flight_.total = kFlightIn;
  enter_.set(1);
}

// The photo didn't come (15 s) or can't be read: the viewer shows as it would without a card.
void Viewer::showWithoutCard() {
  held_ = false;
  origin_ = {};
  scrim_.play(0, 1, kScrimIn, kEase);
  bubblesIn();
  entered();
}

void Viewer::entered() {
  if (!entering_) return;
  entering_ = false;
  if (onEntering) onEntering(flight_.active ? current_.path : L"");
  arriveAt_ = now() + kFlightIn;
  tellStore();
}

// The photo's way in ends where it was going, at once: it is about to move some other way, or to give
// its place to another. The library hears what the flight would have told it.
void Viewer::land() {
  if (!flight_.active || flight_.back) return;
  entered();
  flight_.active = false;
  scrim_.set(1);
}

void Viewer::stepFlight(double t) {
  // On the frames that reach the screen (transition.ts's frameClock).
  const double gap = flight_.last < 0 ? 0 : std::max(0.0, t - flight_.last);
  flight_.last = t;
  const bool late = gap > kLateFrame;
  flight_.steady = late ? 0 : flight_.steady + 1;
  double step = 0;
  if ((late || flight_.steady <= kSettleFrames) && flight_.held < kMostHeldFrames) flight_.held++;
  else step = std::min(gap, kLateFrame);
  flight_.ms += step;
  // Once it moves, the library lets the card go and fades under the darkening.
  if (step > 0 && !flight_.back && !flight_.moved) {
    flight_.moved = true;
    entered();
  }
  // The card catches it from 40 ms before it lands, while the photo still covers it.
  if (flight_.back && !flight_.caught && flight_.ms >= flight_.total - kCatchLead) {
    flight_.caught = true;
    if (onCatch) onCatch(current_.path);
  }
  if (flight_.ms >= flight_.total) {
    flight_.active = false;
    if (!flight_.back) scrim_.set(1);
  }
}

RectF Viewer::flightBox(float& radius) const {
  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  const double p = std::min(1.0, flight_.ms / flight_.total);
  const float pos = float(kEase(p));
  float z = float(flight_.back ? kEase(p) : kSpring(p));
  const RectF& a = flight_.from;
  const RectF& b = flight_.to;
  const float cx = a.cx() + (b.cx() - a.cx()) * pos, cy = a.cy() + (b.cy() - a.cy()) * pos;
  if (!flight_.back) {
    // It grows only as far as the screen's edges around where it is then.
    auto room = [](float start, float end, float c, float length) {
      if (end <= start) return 1e9f;
      return std::max(0.f, 2 * std::min(c, length - c) - start) / (end - start);
    };
    z = std::min({z, room(a.w, b.w, cx, W), room(a.h, b.h, cy, H)});
  }
  const float w = a.w + (b.w - a.w) * z, h = a.h + (b.h - a.h) * z;
  radius = std::max(0.f, flight_.r0 + (flight_.r1 - flight_.r0) * pos);
  return {cx - w / 2, cy - h / 2, w, h};
}

float Viewer::scrimNow(double t) const {
  // Held, nothing shows; flying in, the darkening fades in on the flight's frames (0.25 s), and
  // flying back it fades out on them.
  if (held_) return 0;
  if (flight_.active && !flight_.back) return float(kEase(std::min(1.0, flight_.ms / kScrimIn)));
  if (closing_ && leave_ == Leave::Fly)
    return leaveScrim_ * (1 - float(kEase(std::min(1.0, flight_.ms / flight_.total))));
  return clamp01(scrim_.value(t));
}

float Viewer::cinemaNow(double t) const {
  // The black of full screen (or of Ajustes) goes with the darkening as the photo flies back,
  // so the library shows under it as it would from a window.
  if (closing_ && leave_ == Leave::Fly)
    return leaveCinema_ * (1 - float(kEase(std::min(1.0, flight_.ms / flight_.total))));
  return float(cinema_.value(t));
}

void Viewer::wake() {
  awake_ = true;
  SetTimer(hwnd_, kTimerHide, kHideAfterMs, nullptr);
  updateControls();
  dirty_ = true;
}

void Viewer::updateControls() {
  // Hidden after a while without the mouse; panels, a held photo, the keyboard's focus or the
  // mouse resting on them keep them up. The concentrated mode shows nothing but the photo.
  const RectF& zone = barVideo_ ? seekBar_ : toolbar_;  // (the bar over a video's buttons is the wider)
  const bool hover = toolbar_.w > 0 && mouseY_ >= (barVideo_ ? zone.y : zone.y - 10) && mouseX_ >= zone.x &&
                     mouseX_ < zone.right();
  const bool shown = !concentrated() && (settings_.controlsAlways || wall_.on || awake_ || showInfo_ || showOrder_ ||
                                 drag_ || heldTrack_ || focus_ >= 0 || hover);
  controls_.go(shown ? 1 : 0, 0.2, kCssEase);
  drop_.go(shown ? 0 : 16, 0.45, kSpring);
  chrome_.go(concentrated() ? 0 : 1, 0.2, kCssEase);
  dirty_ = true;
}

void Viewer::approach(float x, float y) {
  // The close button grows and a glow wakes in its corner as the cursor approaches.
  const float distance = std::hypot(gfx_.widthDip() - x, y);
  const float n = mini_ ? 0 : std::round(std::max(0.f, 1 - distance / kGlowReach) * 100) / 100;
  if (n == near_) return;
  near_ = n;
  glowOpacity_.go(n, 0.25, kCssEase);
  glowScale_.go(0.6 + n * 0.4, 0.45, kSpring);
  closeScale_.go(1 + n * 0.14, 0.4, kSpring);
  dirty_ = true;
}

// ---------------------------------------------------------------------------------------------
// Input

Bubble* Viewer::bubbleAt(float x, float y) {
  if (closing_) return nullptr;
  if (!concentrated() && close_.rect.contains(x, y)) return &close_;
  if (editor_)
    for (auto* list : {&editor_->tools, &editor_->pills})
      for (auto& b : *list)
        if (b.rect.contains(x, y)) return &b;
  if (controls_.to < 0.5 || concentrated()) return nullptr;
  for (auto& b : bubbles_)
    if (b.rect.contains(x, y)) return &b;
  return nullptr;
}

const Spot* Viewer::spotAt(float x, float y) const {
  for (auto& s : spots_)
    if (s.rect.contains(x, y)) return &s;
  return nullptr;
}

bool Viewer::overPanel(float x, float y) const {
  return (showInfo_ && infoRect_.contains(x, y)) || (showOrder_ && orderRect_.contains(x, y)) ||
         (!error_.empty() && errorRect_.contains(x, y));
}

// Each control has a margin of its own shape around it (kNearMargin), rather than one box over the
// whole toolbar: every bubble, the seek bar and the volume bar. The close button has none: a press
// beside it closes the viewer all the same. Only while the controls show, from the moment they
// start to come back.
std::vector<RectF> Viewer::guarded() const {
  std::vector<RectF> all;
  if (controls_.to < 0.5 || concentrated() || mini_ || editor_) return all;
  auto add = [&](const RectF& r) {
    if (r.w > 0 && r.h > 0) all.push_back(r);
  };
  for (const auto& b : bubbles_) add(b.rect);
  if (video_) add(seekBar_), add(volumeTrack_);
  return all;
}

bool Viewer::nearControls(float x, float y) const {
  for (const RectF& r : guarded()) {
    const float round = std::min(r.w, r.h) / 2;
    const float cx = std::min(std::max(x, r.x + round), r.right() - round);
    const float cy = std::min(std::max(y, r.y + round), r.bottom() - round);
    if (std::hypot(x - cx, y - cy) <= round + kNearMargin) return true;
  }
  return false;
}

void Viewer::drawZones() {
  // CHRONO2_ZONES=1 (for tests): where a press does nothing, in red.
  static const bool on = GetEnvironmentVariableA("CHRONO2_ZONES", nullptr, 0) > 0;
  if (!on) return;
  auto* dc = gfx_.dc();
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
  for (const RectF& r : guarded()) {
    const float round = std::min(r.w, r.h) / 2 + kNearMargin;
    dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.x - kNearMargin, r.y - kNearMargin, r.right() + kNearMargin,
                                                           r.bottom() + kNearMargin), round, round),
                             gfx_.solid(rgba(255, 40, 40, 0.38f)));
  }
}

void Viewer::hideTip() {
  KillTimer(hwnd_, kTimerTip);
  if (tipShown_) tipHiddenAt_ = now();
  tipShown_ = false;
  dirty_ = true;
}

void Viewer::askTip(const std::wstring& text, const RectF& anchor) {
  if (text.empty()) return;
  tipText_ = text;
  tipAnchor_ = anchor;
  // At once right after another.
  if (now() - tipHiddenAt_ < kTipAgain) {
    tipShown_ = true;
    tipIn_.play(0, 1, 0.2, kSpring);
  } else {
    SetTimer(hwnd_, kTimerTip, kTipDelayMs, nullptr);
  }
}

void Viewer::updateHover(float x, float y) {
  Bubble* b = drag_ ? nullptr : bubbleAt(x, y);
  if (b && b->disabled) b = nullptr;  // a disabled button takes no pointer, so no tooltip
  if (b != hovered_) {
    if (hovered_) hovered_->hover.go(0, 0.35, kSpring);
    hideTip();
    hovered_ = b;
    if (b) {
      b->hover.go(1, 0.35, kSpring);
      askTip(b->tip, b->rect);
    }
  }
  const int track = trackAt(x, y);
  if (track != hotTrack_) {
    if (track == kSeek) previewIn_.play(0, 1, 0.3, kSpring);  // panel-in
    hotTrack_ = track;
    dirty_ = true;
  }
  const Spot* s = spotAt(x, y);
  const int spot = s ? int(s - spots_.data()) : -1;
  if (spot != hoverSpot_) {
    hoverSpot_ = spot;
    if (!hovered_) hideTip();
    if (s && !hovered_) askTip(s->tip, s->rect);
    dirty_ = true;
  }
}

void Viewer::setCursor() {
  // While something is copied or saved (the notice with the spinner), what is not to press waits.
  const bool busy = (noticeShown_ && noticeKind_ == NoticeKind::Busy) || (editor_ && editor_->saving);
  HCURSOR c = pointerFor(busy ? Pointer::Wait : Pointer::Normal, hwnd_);
  if (idle()) {
    // Only while the pointer is over this window: elsewhere it is another program's.
    POINT at;
    GetCursorPos(&at);
    if (WindowFromPoint(at) == hwnd_) actions::pointer(nullptr);
    return;
  }
  if (dialog_.kind != DialogKind::None) {
    const int hit = dialog_.kind == DialogKind::Ask ? dialog_.hot : dialogHit(mouseX_, mouseY_);
    if (dialog_.kind != DialogKind::Ask && hit == kDlgField) c = pointerFor(Pointer::Text, hwnd_);
    else if (hit >= 0 && hit != kDlgOutside) c = pointerFor(Pointer::Press, hwnd_);
    actions::pointer(c);
    return;
  }
  if (menu_.isOpen()) {
    actions::pointer(c);
    return;
  }
  if (editor_ && !drag_)
    if (HCURSOR own = editCursor()) {
      actions::pointer(own);
      return;
    }
  if (wall_.on)
    if (HCURSOR own = wallCursor()) {
      actions::pointer(own);
      return;
    }
  if (versus_.dragging || (!drag_ && !hovered_ && !overPanel(mouseX_, mouseY_) && overCompare(mouseX_, mouseY_)))
    c = pointerFor(Pointer::Wide, hwnd_);
  else if (drag_ && !(video_ && drag_->travel < kClickSlop)) c = pointerFor(Pointer::Grab, hwnd_);
  else if (hovered_ || hoverSpot_ >= 0 || hotTrack_ || heldTrack_ || (video_ && !overPanel(mouseX_, mouseY_) && overPhoto(mouseX_, mouseY_))) c = pointerFor(Pointer::Press, hwnd_);
  else if (!overPanel(mouseX_, mouseY_) && overPhoto(mouseX_, mouseY_)) c = busy ? c : pointerFor(Pointer::Hand, hwnd_);
  actions::pointer(c);
}

void Viewer::mouseDown(float x, float y, bool doubleClick) {
  if (closing_) return;
  hideTip();
  mouseX_ = x;
  mouseY_ = y;
  keyed_ = false;
  if (editor_) editor_->keptSlide = -1;
  // A click with the mouse ends the keyboard's focus look.
  if (focus_ >= 0) {
    focus_ = -1;
    updateControls();
  }
  if (Bubble* b = bubbleAt(x, y)) {
    if (!b->disabled) pressed_ = b;
    if (b->act == Act::Compare) editor_->comparing = true;
    actions::holdMouse(hwnd_);
    dirty_ = true;
    return;
  }
  if (trackMouse(WM_LBUTTONDOWN, x, y)) return;
  if (editor_ && editDown(x, y, doubleClick)) return;
  if (wallDown(x, y)) return;
  if (!overPanel(x, y) && !spotAt(x, y) && compareDown(x, y, doubleClick)) return;
  if (const Spot* s = spotAt(x, y)) {
    pressedSpot_ = *s;
    actions::holdMouse(hwnd_);
    return;
  }
  if (overPanel(x, y)) return;
  // The stage: a click there first closes the order panel.
  if (showOrder_) {
    showOrder_ = false;
    updateControls();
    return;
  }
  if (mini_) {
    pressMini(x, y, doubleClick);
    return;
  }
  // A press that misses a button by a little does nothing, where it used to close the viewer.
  if (nearControls(x, y)) return;
  if (!loaded_) {
    // Loading or showing the error card, the backdrop still closes, unless Ajustes keeps it open.
    if (!settings_.keepOnBackdrop) close();
    return;
  }
  grab(x, y, doubleClick);
}

// A drag moves the mini player's window, a click plays or pauses, and two go back to the viewer.
void Viewer::pressMini(float x, float y, bool doubleClick) {
  RECT w;
  GetWindowRect(hwnd_, &w);
  POINT at{w.left + LONG(x * gfx_.scale()), w.top + LONG(y * gfx_.scale())};
  miniPress_ = MiniPress{at, double(at.x - w.left) / std::max(1l, w.right - w.left),
                         double(at.y - w.top) / std::max(1l, w.bottom - w.top), doubleClick};
  actions::holdMouse(hwnd_);
}

// The photo (or the backdrop) is held: a drag moves it, a click on the backdrop closes the viewer.
void Viewer::grab(float x, float y, bool doubleClick) {
  land();
  actions::holdMouse(hwnd_);
  homing_ = false;
  vel_ = {};
  raw_ = pos_;
  drag_ = std::make_unique<Drag>();
  drag_->sx = x;
  drag_->sy = y;
  drag_->px = pos_.x;
  drag_->py = pos_.y;
  drag_->prevX = x;
  drag_->prevY = y;
  drag_->samples.push_back({x, y, now()});
  // A click on the backdrop (no drag) still dismisses the viewer.
  drag_->backdrop = !overPhoto(x, y) && !wall_.on;
  lift_.go(1, kLiftTime, kEase);
  pendingDouble_ = doubleClick && !drag_->backdrop && !wall_.on;
  setCursor();
  dirty_ = true;
}

void Viewer::mouseMove(float x, float y, bool leftDown) {
  if (x == mouseX_ && y == mouseY_) return;  // a move reported where the pointer already was
  mouseX_ = x;
  mouseY_ = y;
  if (closing_) return;
  wake();
  approach(x, y);
  updateHover(x, y);
  if (editor_ && editMove(x, y, leftDown)) return;
  if (compareMove(x, y, leftDown)) return;
  if (trackMouse(WM_MOUSEMOVE, x, y)) {
    if (!leftDown) trackMouse(WM_LBUTTONUP, x, y);
    return;
  }
  if (drag_) {
    if (!leftDown) {
      dropDrag();  // a lost button-up must not leave the photo dragging
      return;
    }
    raw_ = {drag_->px + x - drag_->sx, drag_->py + y - drag_->sy};
    drag_->travel += std::hypot(x - drag_->prevX, y - drag_->prevY);
    drag_->prevX = x;
    drag_->prevY = y;
    drag_->samples.push_back({x, y, now()});
    if (drag_->samples.size() > kDragSamples) drag_->samples.erase(drag_->samples.begin());
    if (drag_->travel > kClickSlop) pendingDouble_ = false;
  }
  setCursor();
  dirty_ = true;
}

void Viewer::mouseUp(float x, float y) {
  if (trackMouse(WM_LBUTTONUP, x, y) || (editor_ && editUp(x, y)) || compareUp()) return;
  if (pressed_) {
    Bubble* b = pressed_;
    pressed_ = nullptr;
    actions::freeMouse(hwnd_);
    if (b->rect.contains(x, y) && !b->disabled) activate(b->act);
    dirty_ = true;
    return;
  }
  if (pressedSpot_) {
    const Spot s = *pressedSpot_;
    pressedSpot_.reset();
    actions::freeMouse(hwnd_);
    if (s.rect.contains(x, y)) activate(s.act, s.value);
    return;
  }
  if (miniPress_) {
    const MiniPress press = *miniPress_;
    miniPress_.reset();
    actions::freeMouse(hwnd_);
    if (press.moved) return;
    player_.toggle();
    if (press.twice) setMini(false);
    wake();
    return;
  }
  if (!drag_) return;
  if (drag_->backdrop && !settings_.keepOnBackdrop && std::hypot(x - drag_->sx, y - drag_->sy) < kClickSlop) {
    stopMotion();
    close();
    return;
  }
  const bool twice = pendingDouble_;
  pendingDouble_ = false;
  if (video_ && !drag_->backdrop && drag_->travel < kClickSlop) {
    // A click on a video (not a drag) plays or pauses it, and two turn full screen on and off.
    stopMotion();
    player_.toggle();
    if (twice) toggleFullscreen();
    wake();
    setCursor();
    return;
  }
  throwDrag();
  if (twice && !video_ && overPhoto(x, y)) doubleClickPhoto(x, y);
}

// A double click on the photo: the concentrated mode (full screen on black, nothing else), or, as
// Ajustes may say, zoom in toward the cursor and back to fitting. In the editor, full screen.
void Viewer::doubleClickPhoto(float x, float y) {
  if (editor_) {
    toggleFullscreen();
    return;
  }
  if (!settings_.doubleClickZooms) {
    alone_ = !alone_;
    if (alone_) {
      showInfo_ = false;
      center();
    }
    if (alone_ != fullscreen_) setFullscreen(alone_);
    cinema_.go(onBlack() ? 1 : 0, 0.3, kEase);
    updateControls();
    return;
  }
  const float f = fitScale();
  if (std::fabs(target_ / f - 1) >= kFittedClose) {
    fit();
  } else {
    POINT p{LONG(x), LONG(y)};
    setZoom(std::max(f * 2, std::min(kDoubleClickMost, f * kDoubleClickZoom)), &p);
  }
}

void Viewer::wheel(float deltaY, float deltaX, float x, float y) {
  hideTip();
  if (dialog_.kind != DialogKind::None) return;
  if (menu_.isOpen()) {  // the wheel closes the menu, as in Chrono 1, unless it is a long one that scrolls
    if (menu_.wheel(x, y, deltaY)) menuMouse(WM_MOUSEMOVE, x, y);
    else menu_.close();
    dirty_ = true;
    return;
  }
  if (closing_) return;
  // A panel taller than its room scrolls under the mouse.
  const auto scrolled = [&](Tween& scroll, const RectF& panel, float most) {
    if (most <= 0 || !panel.contains(x, y)) return false;
    scroll.go(std::min(most, std::max(0.f, float(scroll.to) + deltaY)), 0.18, kCssEase);
    wake();
    return true;
  };
  if (showOrder_ && scrolled(panelScroll_, orderRect_, panelMax_)) return;
  if (showInfo_ && scrolled(infoScroll_, infoRect_, infoMax_)) return;
  if (overPanel(x, y) || (editor_ && x < stage().x)) return;
  if (wall_.on) {
    // The wheel zooms in the wallpaper's frame, and closer than the whole photo it fills the frame.
    if (deltaY < 0 && !wall_.fill) wall_.fill = true;
    POINT p{LONG(x), LONG(y)};
    if (deltaY) setZoom(target_ * std::exp(-deltaY * kWheelZoom), &p);
    return;
  }
  const bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
  // The wheel zooms and Mayús with the wheel changes photos, or the other way round with Ajustes'
  // "Pasar de foto", where Ctrl zooms.
  const bool zooms = settings_.wheelNavigates ? ctrl : !shift && deltaY != 0;
  if (!zooms) {
    const float delta = deltaY ? deltaY : deltaX;
    if (delta && now() - lastNavigation_ > kWheelStepGap) {
      navigate(delta > 0 ? 1 : -1);
      lastNavigation_ = now();
    }
    return;
  }
  POINT p{LONG(x), LONG(y)};
  setZoom(target_ * std::exp(-deltaY * kWheelZoom), &p);
}

void Viewer::moveFocus(int dir) {
  // Tab goes through the toolbar's buttons and the close button.
  std::vector<int> order;
  if (editor_) {
    focusKept();
    order = editFocus();
  }
  if (barVideo_) order.push_back(kFocusSeek);
  for (size_t i = 0; i < bubbles_.size(); i++) {
    if (mini_ && !bubbles_[i].rect.w) continue;
    if (!bubbles_[i].disabled) order.push_back(int(i));
    if (bubbles_[i].act == Act::Mute) order.push_back(kFocusVolume);
  }
  if (!wall_.on) order.push_back(int(bubbles_.size()));
  if (concentrated()) return;
  int at = -1;
  for (size_t i = 0; i < order.size(); i++)
    if (order[i] == focus_) at = int(i);
  at = at < 0 ? (dir > 0 ? 0 : int(order.size()) - 1) : int((at + dir + order.size()) % order.size());
  focus_ = order[at];
  updateControls();
  wake();
}

// The keys are on a button of the toolbar or on the close button (and not on a video's bars).
bool Viewer::buttonLit() const { return focus_ >= 0 && focus_ < kFocusSeek; }

void Viewer::pressLit() { activate(focus_ < int(bubbles_.size()) ? bubbles_[focus_].act : Act::Close); }

void Viewer::activate(Act act, int value) {
  switch (act) {
    case Act::ZoomOut: setZoom(target_ / kZoomStep); break;
    case Act::ZoomIn: setZoom(target_ * kZoomStep); break;
    case Act::ZoomValue:
      if (fitted_) setZoom(1);
      else fit(), wake();
      break;
    case Act::Prev: navigate(-1); break;
    case Act::Next: navigate(1); break;
    case Act::Slideshow: if (files_.size() >= 2 && !editor_) toggleSlideshow(); break;
    case Act::RotateLeft: rotate(-90); break;
    case Act::RotateRight: rotate(90); break;
    case Act::Edit:
      if (editor_) leaveEditing([] {});
      else startEditing();
      break;
    case Act::Versus: toggleCompare(); break;
    case Act::Wallpaper: startWallpaper(); break;
    case Act::WallFill: wallMode(true); break;
    case Act::WallWhole: wallMode(false); break;
    case Act::WallTurn: turnWall(1); break;
    case Act::WallSet: setWallpaperNow(); break;
    case Act::WallCancel: leaveWallpaper(); break;
    case Act::Fullscreen: toggleFullscreen(); break;
    case Act::Mini: setMini(!mini_); break;
    case Act::Info:
      setMini(false);
      showInfo_ = !showInfo_;
      infoScroll_.set(0);
      if (showInfo_) infoIn_.play(0, 1, 0.42, kSpring);  // panel-in
      wake();
      break;
    case Act::Mute: player_.toggleMute(); break;
    case Act::Play:
      player_.toggle();
      wake();
      break;
    case Act::Settings: openPanel(false); break;
    case Act::Subtitles: openPanel(true); break;
    case Act::AudioTrack:
    case Act::SubtitleTrack: pickTrack(act, value); break;
    case Act::SubtitleNone: player_.setSubtitle({}); break;
    case Act::SubtitleFile:
      if (value < int(player_.subtitleFiles.size())) player_.setSubtitle({0, player_.subtitleFiles[value]});
      break;
    case Act::SubtitleLoad: pickSubtitle(); break;
    case Act::Close: close(); break;
    case Act::HideInfo: showInfo_ = false; wake(); break;
    case Act::Reveal: showInFolder(); break;
    case Act::Checker: checker_ = !checker_; break;
    case Act::Favorite: toggleFavorite(); break;
    case Act::Library:
      if (gRequest) gRequest(kShowLibrary, L"");
      break;
    case Act::Order0: choose(SortKey::Name); break;
    case Act::Order1: choose(SortKey::Modified); break;
    case Act::Order2: choose(SortKey::Size); break;
    case Act::Order3: choose(SortKey::Format); break;
    default:
      if (act >= Act::Rate0 && act <= Act::Rate7) setRate(kRates[int(act) - int(Act::Rate0)]);
      else if (act >= Act::EditCrop) editAct(act);
      break;
  }
  dirty_ = true;
}

// The video's audio track, or subtitle track, `index` of its list.
void Viewer::pickTrack(Act act, int index) {
  const auto list = player_.tracksOf(act == Act::AudioTrack ? L"audio" : L"sub");
  if (index >= int(list.size())) return;
  if (act == Act::AudioTrack) player_.setAudio(list[index]->id);
  else player_.setSubtitle({list[index]->id, L""});
}

void Viewer::showInFolder() {
  PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(plainPath(current_.path).c_str());
  if (pidl) {
    SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
    ILFree(pidl);
  }
}

void Viewer::key(WPARAM vk, bool repeat) {
  hideTip();
  keyed_ = true;
  if (dialogKey(vk) || menuKey(vk)) return;
  if (editor_ && !closing_ && editKey(vk, repeat)) return;
  const bool ctrl = ctrlDown(), shift = GetKeyState(VK_SHIFT) < 0;
  if (ctrl) {
    if (!repeat) ctrlKey(vk, shift);
    return;
  }
  // On its way out the viewer takes no other key.
  if (closing_) return;
  // Space presses the button the keys have lit; with none, it plays the video or the slideshow.
  if (vk == VK_SPACE && buttonLit()) {
    if (!repeat) pressLit();
    dirty_ = true;
    return;
  }
  if (wallKey(vk, repeat)) {
    dirty_ = true;
    return;
  }
  if (videoKey(vk, repeat)) {
    dirty_ = true;
    return;
  }
  switch (vk) {
    case VK_RIGHT:
    case VK_LEFT:
      // Comparing, Mayús and an arrow move the line.
      if (shift && comparing()) nudgeCompare(vk == VK_RIGHT ? 1 : -1);
      else navigate(vk == VK_RIGHT ? 1 : -1);
      break;
    case VK_NEXT: navigate(1); break;
    case VK_PRIOR: navigate(-1); break;
    case VK_HOME:
      if (index_ > 0) go(0, Entrance::Prev);
      break;
    case VK_END:
      if (index_ < int(files_.size()) - 1) go(int(files_.size()) - 1, Entrance::Next);
      break;
    case VK_UP: setZoom(target_ * kZoomStep); break;
    case VK_DOWN: setZoom(target_ / kZoomStep); break;
    case VK_F11:
      if (!repeat) toggleFullscreen();
      break;
    case VK_SPACE:
      if (!repeat && files_.size() >= 2) toggleSlideshow();
      break;
    case VK_TAB: moveFocus(shift ? -1 : 1); break;
    case VK_RETURN:
      if (!repeat && buttonLit()) pressLit();
      break;
    case VK_ESCAPE:
      // Close what is open first, then leave full screen, and the viewer last.
      if (showOrder_) showOrder_ = false;
      else if (showInfo_) showInfo_ = false;
      else if (versus_.on) leaveCompare();
      else if (mini_) setMini(false);
      else if (fullscreen_) setFullscreen(false);
      else close();
      updateControls();
      break;
  }
  dirty_ = true;
}

// Ctrl+O opens a file, Ctrl+C copies the photo (a video's frame), Ctrl+Mayús+C its path, Ctrl+S
// saves it (or the frame) and Ctrl+P prints it.
void Viewer::ctrlKey(WPARAM vk, bool shift) {
  if (vk == 'O') pickFile();
  else if (closing_) return;
  else if (vk == 'C' && shift) copyPath();
  else if (video_ && vk == 'C') grabFrame(false);
  else if (video_ && vk == 'S' && !shift) grabFrame(true);
  else if (video_) return;
  else if (vk == 'C') copyImage();
  else if (vk == 'S' && !shift) saveAs();
  else if (vk == 'P' && !shift) print();
}

void Viewer::character(wchar_t c, bool repeat) {
  if (dialog_.kind != DialogKind::None) {
    if (fieldChar(dialog_.field, c) && dialog_.kind == DialogKind::Name) dialog_.problem.clear();
    dirty_ = true;
    return;
  }
  if (menu_.isOpen() || closing_ || ctrlDown()) return;
  if (videoChar(c, repeat)) {
    dirty_ = true;
    return;
  }
  if (cropping() && wcschr(L"+=-01cC", c)) return;  // the crop frame holds the photo still
  if (wall_.on) {
    // The wallpaper's frame keeps the photo where it is: it only turns, and full screen.
    if (c == L'r') turnWall(1);
    else if (c == L'R') turnWall(-1);
    else if ((c == L'f' || c == L'F') && !repeat) toggleFullscreen();
    dirty_ = true;
    return;
  }
  switch (c) {
    case L'+':
    case L'=': setZoom(target_ * kZoomStep); break;
    case L'-': setZoom(target_ / kZoomStep); break;
    case L'0': fit(); wake(); break;
    case L'1': setZoom(1); break;
    case L'c':
    case L'C': center(); break;
    case L'r': rotate(90); break;
    case L'R': rotate(-90); break;
    case L'f':
    case L'F':
      if (!repeat) toggleFullscreen();
      break;
    case L'i':
    case L'I':
      if (!repeat && !concentrated()) activate(Act::Info);
      break;
    case L'e':
    case L'E':
      if (!repeat) activate(Act::Edit);
      break;
    case L'v':
    case L'V':
      if (!repeat) toggleCompare();
      break;
  }
  dirty_ = true;
}

// ---------------------------------------------------------------------------------------------
// Frames

bool Viewer::wantsFrame() {
  if (gfx_.lost()) return !gfx_.msUntilRestart();
  if (dirty_) return true;
  const double t = now();
  if (!settled() || closing_) return true;
  if (heartPop_.active(t) || dialog_.at.active(t)) return true;
  if (held_ || flight_.active || arriveAt_ > 0) return true;
  if (wall_.on && wall_.in.active(t)) return true;
  if (editor_ && editBusy(t)) return true;
  if (scrim_.active(t) || cinema_.active(t) || enter_.active(t) || lift_.active(t) || fade_.active(t) ||
      controls_.active(t) || drop_.active(t) || chrome_.active(t) || glowOpacity_.active(t) ||
      glowScale_.active(t) || closeScale_.active(t) || infoIn_.active(t) || orderIn_.active(t) ||
      tipIn_.active(t) || uiBusy(t))
    return true;
  if (!loaded_ && error_.empty()) return true;  // the spinner turns
  if (video_ && player_.waitingSince > 0 && t - player_.waitingSince > 0.3) return true;
  if ((playing_ || (video_ && player_.playing)) && !gCalm && controls_.value(t) > 0.01) return true;  // the orb breathes
  if (seekIn_.active(t) || volumeIn_.active(t) || railSeek_.active(t) || railVolume_.active(t) || thumb_.active(t) ||
      previewIn_.active(t) || subtitleRise_.active(t) || player_.turning() || panelScroll_.active(t) ||
      infoScroll_.active(t) || t - osdAt_ < 0.7)
    return true;
  auto busy = [t](const Bubble& b) {
    return b.hover.active(t) || b.press.active(t) || b.sel.active(t) || b.focus.active(t) ||
           b.ty.active(t) || b.sc.active(t) || b.iconPop.active(t) || b.in.active(t);
  };
  if (busy(close_)) return true;
  if (versus_.on && (!versus_.photo || busy(versus_.knob))) return true;
  for (auto& b : bubbles_)
    if (busy(b)) return true;
  return false;
}

DWORD Viewer::msUntilWake() {
  if (gfx_.lost()) return gfx_.msUntilRestart();
  // A dialog's caret blinks.
  DWORD caret = INFINITE;
  if (dialog_.kind != DialogKind::None && !gCalm) {
    const double into = std::fmod(now() - dialog_.field.typed, kCaretBlink);
    caret = DWORD(std::max(1.0, (kCaretBlink - into) * 1000));
  }
  // An animation wakes the loop for its next frame, until its last lap ends.
  const double t = (now() - gifStart_) * 1000;
  if (loaded_ && photo_ && photo_->animated() && !photo_->over(t)) {
    double into = std::fmod(t, double(photo_->totalDelay)), acc = 0;
    for (int ms : photo_->delays) {
      acc += ms;
      if (into < acc) return std::min(caret, DWORD(std::max(1.0, acc - into)));
    }
    return 1;
  }
  // (One whose time is up waits for the next, which wakes the window as it comes.)
  const double left = strip_.reel ? strip_.due - now() : 0;
  return left > 0 ? std::min(caret, DWORD(std::ceil(left * 1000))) : caret;
}
