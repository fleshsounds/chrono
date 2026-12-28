// The library window: its frame, input, data and layout. Drawing is in library_draw.cpp.
#include "library.h"

#include "actions.h"
#include "cursors.h"
#include "library_look.h"

#include <dwmapi.h>
#include <shellscalingapi.h>
#include <shlobj.h>
#include <shlwapi.h>

#include <random>
#include <thread>

namespace {

constexpr float kColGap = 18, kRowGap = 22;
constexpr int kDefaultWidth = 1280, kDefaultHeight = 860;  // a window with no place saved
constexpr int kMinWidth = 560, kMinHeight = 480;
constexpr float kWheelNotch = 100;    // px a notch of the wheel scrolls a dialog (three lines)
constexpr float kLeastThumb = 24;     // the scroll bar's capsule is never shorter
constexpr float kDragStart = 5;       // px a press moves before it becomes a drag
constexpr float kPage = 0.9f;         // of the photos' box, what a page scrolls
constexpr UINT kWarmFirstMs = 2000, kWarmThemeMs = 400;  // until the dialogs are drawn ahead of time
constexpr UINT kTipWaitMs = 450, kDragFrameMs = 33;
constexpr UINT kListingWaitMs = 2100;  // how often a drive that does not answer is looked at (Lister::silent)
constexpr double kRiseSpan = 1.1;      // seconds in which the window's first photos have all begun to rise
constexpr LPARAM kKeyRepeat = 1 << 30;  // WM_KEYDOWN's lParam: the key was already down

const say::Text kEmptyRecents[] = {say::emptyRecentUm, say::emptyRecentBob, say::emptyRecentSensual,
                                   say::emptyRecentAwkward};

bool sameFile(const std::wstring& a, const std::wstring& b) { return lower(a) == lower(b); }

// Natural order, as Explorer sorts ("foto 2" before "foto 10").
bool natural(const Entry& a, const Entry& b) {
  const int c = StrCmpLogicalW(a.name.c_str(), b.name.c_str());
  return c != 0 ? c < 0 : a.path < b.path;
}

// How far into the window its edges stretch it: Windows' sizing frame, with its padding.
int sizingBorder(HWND hwnd, int frameMetric) {
  const UINT dpi = actions::dpiOf(hwnd);
  return GetSystemMetricsForDpi(frameMetric, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
}

std::wstring pickFolder(HWND owner) {
  // The hidden test modes show no dialog: the folder comes from CHRONO2_PICK_FOLDER.
  if (actions::gDry) {
    wchar_t picked[MAX_PATH] = L"";
    GetEnvironmentVariableW(L"CHRONO2_PICK_FOLDER", picked, MAX_PATH);
    return picked;
  }
  ComPtr<IFileOpenDialog> dialog;
  if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
    return L"";
  DWORD options = 0;
  dialog->GetOptions(&options);
  dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
  dialog->SetTitle(say::addFolder());
  if (FAILED(dialog->Show(owner))) return L"";
  ComPtr<IShellItem> item;
  PWSTR chosen = nullptr;
  std::wstring path;
  if (SUCCEEDED(dialog->GetResult(&item)) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &chosen))) {
    path = chosen;
    CoTaskMemFree(chosen);
  }
  return path;
}

}  // namespace

std::string hoverKey(const HotId& id) {
  char buf[48];
  sprintf_s(buf, "%d:%d:%d", int(id.kind), id.a, id.b);
  return buf;
}

std::wstring Tab::key() const {
  switch (kind) {
    case TabKind::Recent: return L"recent";
    case TabKind::Favorites: return L"favorites";
    case TabKind::Album: return L"album:" + id;
    case TabKind::Folder: return L"folder:" + id;
  }
  return L"recent";
}

Tab Tab::parse(const std::wstring& key) {
  if (key == L"favorites") return {TabKind::Favorites, L""};
  if (key.rfind(L"album:", 0) == 0) return {TabKind::Album, key.substr(6)};
  if (key.rfind(L"folder:", 0) == 0) return {TabKind::Folder, key.substr(7)};
  return {};
}

// ---------------------------------------------------------------------------------------------
// The window

bool Library::create(bool offscreen) {
  offscreen_ = offscreen;
  settings_ = loadSettings();
  gCalm = settings_.calm;
  say::language = settings_.language;
  solidIn_.set(solid() ? 1 : 0);
  initBar();

  WNDCLASSEXW wc{sizeof wc};
  wc.style = CS_DBLCLKS;
  wc.lpfnWndProc = proc;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  const std::wstring name = actions::windowClass(kLibraryClass);
  wc.lpszClassName = name.c_str();
  RegisterClassExW(&wc);

  // Where it was left, or 1280 × 860 in the middle of the monitor under the cursor.
  POINT cursor;
  GetCursorPos(&cursor);
  HMONITOR monitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(monitor, &mi);
  UINT dpiX = 96, dpiY = 96;
  if (actions::gDry) dpiX = actions::dpiOf(nullptr);
  else GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpiX, &dpiY);
  const float k = dpiX / 96.f;
  const RECT& work = mi.rcWork;
  int w = std::min(int(kDefaultWidth * k), int(work.right - work.left)),
      h = std::min(int(kDefaultHeight * k), int(work.bottom - work.top));
  RECT r{work.left + (work.right - work.left - w) / 2, work.top + (work.bottom - work.top - h) / 2, 0, 0};
  r.right = r.left + w;
  r.bottom = r.top + h;
  hwnd_ = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP, name.c_str(), L"Chrono", WS_OVERLAPPEDWINDOW, r.left, r.top,
                          w, h, nullptr, nullptr, wc.hInstance, this);
  if (!hwnd_) return false;
  // Windows 11 rounds the corners as it does any window's (square while maximized or snapped), which
  // Chrono 1 didn't. No border of its own: the sky reaches the window's edges.
  DWORD corner = 2;  // DWMWCP_ROUND
  DwmSetWindowAttribute(hwnd_, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &corner, sizeof corner);
  COLORREF none = 0xFFFFFFFE;  // DWMWA_COLOR_NONE
  DwmSetWindowAttribute(hwnd_, 34 /* DWMWA_BORDER_COLOR */, &none, sizeof none);
  const WindowSpot& spot = store().window;
  if (spot.saved) {
    RECT saved{spot.x, spot.y, spot.x + spot.w, spot.y + spot.h};
    if (MonitorFromRect(&saved, MONITOR_DEFAULTTONULL)) {
      WINDOWPLACEMENT wp{sizeof wp};
      GetWindowPlacement(hwnd_, &wp);
      wp.rcNormalPosition = saved;
      wp.showCmd = SW_HIDE;
      SetWindowPlacement(hwnd_, &wp);
    }
  }
  SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);

  gfx_.setDpi(float(actions::dpiOf(hwnd_)));
  if (!gfx_.init(hwnd_)) return false;
  thumbs_.start(hwnd_);
  shapes_.start(hwnd_);

  std::mt19937 rng{std::random_device{}()};
  emptyRecents_ = kEmptyRecents[rng() % std::size(kEmptyRecents)];
  openStartTab();
  refresh();
  startIntro();
  SetTimer(hwnd_, kTimerWarm, kWarmFirstMs, nullptr);
  tellStore();
  if (offscreen) return true;
  show();
  if (spot.saved && spot.maximized) ShowWindow(hwnd_, SW_MAXIMIZE);
  return true;
}

// "Al abrir Chrono mostrar", if it is still there.
void Library::openStartTab() {
  selected_ = {};
  if (settings_.startTab == Settings::Start::Favorites) selected_ = {TabKind::Favorites, L""};
  if (settings_.startTab == Settings::Start::Last) selected_ = Tab::parse(store().lastTab);
  if (selected_.kind == TabKind::Album && !store().album(selected_.id)) selected_ = {};
  if (selected_.kind == TabKind::Folder &&
      std::find(store().folders.begin(), store().folders.end(), selected_.id) == store().folders.end())
    selected_ = {};
  if (selected_.kind == TabKind::Folder) folderListing_ = true;
}

void Library::show() {
  if (!hwnd_) return;
  applySettings();
  if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
  else ShowWindow(hwnd_, SW_SHOW);
  SetForegroundWindow(hwnd_);
  BOOL off = FALSE;
  DwmSetWindowAttribute(hwnd_, DWMWA_TRANSITIONS_FORCEDISABLED, &off, sizeof off);
  // Never left faded (a viewer that went while the library faded under it), nor a card empty.
  if (windowFade_.to < 1) windowFade_.go(1, 0.3, kEase);
  outPath_.clear();
  aside_ = false;
  restThumbs();
  tellStore();
  dirty_ = true;
  render();
}

void Library::applySettings() {
  const bool dark = settings_.dark;
  const bool before = settings_.cropThumbs;
  const Language spoke = settings_.language;
  settings_ = loadSettings();
  gCalm = settings_.calm;
  say::language = settings_.language;
  if (spoke != settings_.language) {
    for (auto& c : cards_) c.restOf = nullptr;  // (a card may say that it has no preview)
    // What went wrong was told in the other language.
    error_.clear();
    ajustes_.failed.clear();
    actions::nameInWindows();
  }
  // (What is drawn from the theme is kept by its colors, so the other theme's stays for the way back.)
  if (dark != settings_.dark) {
    warm_ = warmWaited_ = 0;
    SetTimer(hwnd_, kTimerWarm, kWarmThemeMs, nullptr);
  }
  if (before != settings_.cropThumbs) {
    // The photos whole or cut to one size: they are laid out again where they go, with no move
    // between the two, around the first one on screen.
    closeMenu();
    focus_ = {};
    keyPath_.clear();
    for (auto& c : cards_) c.placed = false, c.gx.set(0), c.pop.set(1), c.fade.set(1);
    if (mosaic()) {
      readShapes();
      std::vector<Entry> files;
      for (auto& c : cards_) files.push_back(c.file);
      shapes_.want(files);
    }
    layoutInPlace([] {});
  }
  if (!settings_.hoverVideos) {
    stopClip();
    clip_.close();
  }
  dirty_ = true;
}

void Library::hide() {
  // "Acerca de Chrono" closes, and its music with it: the viewer makes no sound. So does the intro,
  // with a startup sound still to come.
  if (dialog_.kind == DialogKind::About) closeDialog();
  about_.leave = -10;
  syncSound();
  leaveIntro(true);
  intro_.up = false;
  closeMenu();
  stopClip();
  clip_.close();
  if (dialog_.kind == DialogKind::Settings) closeDialog();
  hideTip();
  aside_ = true;
  thumbs_.rest({}, 0);  // (under the viewer nothing is made ahead of time: a video may be playing)
  if (!leaving_.empty()) rebuild(false);  // (nothing is drawn meanwhile: they are gone)
  hot_ = pressed_ = {};
  hoverCard_ = -1;
  for (auto& c : cards_) c.hover.set(0), c.actions.set(0), c.shadow.set(0), c.press.set(0);
  // Windows' own show and hide animations stay off until it is back (show): they would flash it
  // under the viewer. It keeps its opacity, and fades in again from there.
  BOOL off = TRUE;
  DwmSetWindowAttribute(hwnd_, DWMWA_TRANSITIONS_FORCEDISABLED, &off, sizeof off);
  ShowWindow(hwnd_, SW_HIDE);
}

// ---------------------------------------------------------------------------------------------
// The move to and from the viewer (Chrono 1's "Desde la tarjeta", src/lib/transition.ts)

int Library::cardAt(const std::wstring& path) const {
  int at = -1;
  for (size_t i = 0; i < cards_.size(); i++)
    if (samePath(cards_[i].file.path, path)) at = int(i);
  return at;
}

ScreenCard Library::cardFor(const std::wstring& path) {
  ScreenCard out;
  if (!hwnd_ || !visible() || path.empty()) return out;
  layout();
  const int at = cardAt(path);
  if (at < 0) return out;
  const Card& c = cards_[at];
  const RectF content = contentRect();
  RectF r{content.x + padLeft() + c.x, gridTop_ - scroll_ + c.y, c.w, c.h};
  // As it shows: lifted under the mouse or the keys, or pressed.
  const double t = now();
  const float lift = float(c.hover.value(t)), press = float(c.press.value(t));
  const float k = 1 + 0.03f * lift - 0.05f * press, dy = -6 * lift + 4 * press;
  r = {r.cx() - r.w * k / 2, r.cy() + dy - r.h * k / 2, r.w * k, r.h * k};
  // Only what is seen of it, where the edge of the grid cuts it.
  const float x0 = std::max(r.x, content.x), y0 = std::max(r.y, content.y);
  const float x1 = std::min(r.right(), content.right()), y1 = std::min(r.bottom(), content.bottom());
  if (x1 - x0 <= 0 || y1 - y0 <= 0) return out;
  POINT o{0, 0};
  ClientToScreen(hwnd_, &o);
  const float s = gfx_.scale();
  out.box = {o.x + x0 * s, o.y + y0 * s, (x1 - x0) * s, (y1 - y0) * s};
  out.radius = 10 * k * s;
  return out;
}

void Library::flyOut(const std::wstring& path) {
  // The photo has left its card: the card keeps only its glass, and the library fades under the
  // darkening, 0.1 s later in 0.3 s.
  outPath_ = path;
  windowFade_.play(1, 0, 0.3, kEase, 0.1);
  dirty_ = true;
}

ScreenCard Library::showUnder(HWND viewer, const std::wstring& back) {
  ScreenCard card;
  if (!hwnd_) return card;
  applySettings();
  // Right under the viewer, fading in from wherever it was (0.3 s).
  if (!visible()) {
    windowFade_.set(0);
    shownOpacity_ = 0;
    gfx_.setOpacity(0);
    if (!actions::gDry) ShowWindow(hwnd_, IsIconic(hwnd_) ? SW_SHOWNOACTIVATE : SW_SHOWNA);
  }
  if (!actions::gDry) SetWindowPos(hwnd_, viewer, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  windowFade_.go(1, 0.3, kEase);
  outPath_.clear();
  if (!back.empty()) {
    layout();
    const int at = cardAt(back);
    if (at >= 0) {
      // Its card is brought into view at once (the top of the grid for the first row), then
      // emptied for the photo to land on.
      const RectF content = contentRect();
      const float top = gridTop_ + cards_[at].y - content.y;
      const float s = float(scrollTween_.to);
      if (cards_[at].y <= 0) scrollTo(0, false);
      else if (top - 24 < s) scrollTo(top - 24, false);
      else if (top + cards_[at].h + 24 > s + content.h) scrollTo(top + cards_[at].h + 24 - content.h, false);
      scroll_ = std::min(float(scrollTween_.value()), maxScroll());
      card = cardFor(back);
      if (card.valid()) outPath_ = back;
    }
  }
  dirty_ = true;
  render();
  return card;
}

void Library::catchPhoto(const std::wstring& path) {
  // The card catches the photo as it lands: 94 % back to its size on the spring (0.42 s).
  if (!samePath(outPath_, path)) return;
  outPath_.clear();
  if (!gCalm) catchPath_ = path, catchAt_ = now();
  dirty_ = true;
}

void Library::photoBack(const std::wstring& path) {
  // The photo was let go on its way in: its card shows its own again, fading in (0.22 s).
  outPath_.clear();
  if (!gCalm) backPath_ = path, backAt_ = now();
  dirty_ = true;
}

void Library::close() {
  if (hwnd_) SendMessageW(hwnd_, WM_CLOSE, 0, 0);
}

void Library::save() { store().save(); }

LRESULT CALLBACK Library::proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  Library* self = reinterpret_cast<Library*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (msg == WM_NCCREATE) {
    self = static_cast<Library*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    self->hwnd_ = hwnd;
  }
  return self ? self->handle(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT Library::hitTest(int sx, int sy) {
  POINT p{sx, sy};
  ScreenToClient(hwnd_, &p);
  RECT rc;
  GetClientRect(hwnd_, &rc);
  if (!IsZoomed(hwnd_)) {
    const int b = sizingBorder(hwnd_, SM_CXSIZEFRAME);
    const bool left = p.x < b, right = p.x >= rc.right - b, top = p.y < b, bottom = p.y >= rc.bottom - b;
    if (top && left) return HTTOPLEFT;
    if (top && right) return HTTOPRIGHT;
    if (bottom && left) return HTBOTTOMLEFT;
    if (bottom && right) return HTBOTTOMRIGHT;
    if (left) return HTLEFT;
    if (right) return HTRIGHT;
    if (top) return HTTOP;
    if (bottom) return HTBOTTOM;
  }
  if (introCovers()) return HTCLIENT;  // a click anywhere skips it
  const float x = p.x / gfx_.scale(), y = p.y / gfx_.scale(), W = gfx_.widthDip();
  if (y < kTitleBar) {
    // Maximizar is Windows' own button for its snap layouts.
    if (x >= W - 2 * kCaptionButton && x < W - kCaptionButton) return HTMAXBUTTON;
    if (x >= W - 3 * kCaptionButton) return HTCLIENT;
    return HTCAPTION;
  }
  return HTCLIENT;
}

D2D1_POINT_2F Library::pointOf(LPARAM lp) const {
  return {GET_X_LPARAM(lp) / gfx_.scale(), GET_Y_LPARAM(lp) / gfx_.scale()};
}

LRESULT Library::handle(UINT msg, WPARAM wp, LPARAM lp) {
  if (introTakes(msg)) return 0;
  if (const std::optional<LRESULT> done = workerMessage(msg, wp, lp)) return *done;
  if (const std::optional<LRESULT> done = frameMessage(msg, wp, lp)) return *done;
  if (const std::optional<LRESULT> done = windowMessage(msg, wp, lp)) return *done;
  if (const std::optional<LRESULT> done = mouseMessage(msg, wp, lp)) return *done;
  if (const std::optional<LRESULT> done = keyMessage(msg, wp, lp)) return *done;
  return DefWindowProcW(hwnd_, msg, wp, lp);
}

// The intro takes every click and the wheel until it leaves; a key skips it and goes on.
bool Library::introTakes(UINT msg) {
  if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) leaveIntro(true);
  if (!introCovers() || msg < WM_MOUSEFIRST || msg > WM_MOUSELAST || msg == WM_MOUSEMOVE) return false;
  if (msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN || msg == WM_XBUTTONDOWN) leaveIntro(true);
  return true;
}

// What the workers (the listing, the shapes, the thumbnails, the actions, the store) and the card's video
// post back.
std::optional<LRESULT> Library::workerMessage(UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_APP_LISTED:
      onListed(reinterpret_cast<Listed*>(lp));
      return 0;
    case WM_APP_SHAPES:
      onShapes(reinterpret_cast<Shapes::News*>(lp));
      return 0;
    case WM_APP_THUMB:
      onThumb(reinterpret_cast<Thumb*>(lp));
      return 0;
    case WM_APP_MPV:
      clip_.drain();
      return 0;
    case WM_APP_FRAME:
      clip_.frame(gfx_);
      dirty_ = true;
      return 0;
    case WM_APP_ACTION:
      onAction(reinterpret_cast<ActionDone*>(lp));
      return 0;
    case WM_APP_STORE:
      onStore(StoreNews(wp));
      return 0;
  }
  return std::nullopt;
}

// The window's own frame: the whole window is the page, and Maximizar is Windows' button.
std::optional<LRESULT> Library::frameMessage(UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_NCCALCSIZE:
      if (!wp) return std::nullopt;
      // Maximized, it stays inside the monitor.
      if (IsZoomed(hwnd_)) {
        auto& r = reinterpret_cast<NCCALCSIZE_PARAMS*>(lp)->rgrc[0];
        const int f = sizingBorder(hwnd_, SM_CXSIZEFRAME), g = sizingBorder(hwnd_, SM_CYSIZEFRAME);
        r.left += f;
        r.right -= f;
        r.top += g;
        r.bottom -= g;
      }
      return 0;
    case WM_NCHITTEST:
      return hitTest(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
    case WM_NCMOUSEMOVE:
      if (wp == HTMAXBUTTON) {
        onMaximizeHover(lp);
        return 0;
      }
      if (hot_.kind == Hot::Maximize) mouseMove(-1, -1);
      return std::nullopt;
    case WM_NCMOUSELEAVE:
      ncTracking_ = false;
      if (hot_.kind == Hot::Maximize) mouseMove(-1, -1);
      return std::nullopt;
    case WM_NCLBUTTONDOWN:
      if (wp != HTMAXBUTTON) return std::nullopt;
      pressed_ = {Hot::Maximize};
      dirty_ = true;
      return 0;
    case WM_NCLBUTTONUP:
      if (wp != HTMAXBUTTON) return std::nullopt;
      if (pressed_.kind == Hot::Maximize) activate(pressed_);
      pressed_ = {};
      return 0;
  }
  return std::nullopt;
}

void Library::onMaximizeHover(LPARAM lp) {
  if (!ncTracking_) {
    TRACKMOUSEEVENT t{sizeof t, TME_LEAVE | TME_NONCLIENT, hwnd_, 0};
    TrackMouseEvent(&t);
    ncTracking_ = true;
  }
  POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
  ScreenToClient(hwnd_, &p);
  mouseMove(p.x / gfx_.scale(), p.y / gfx_.scale());
}

std::optional<LRESULT> Library::windowMessage(UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_GETMINMAXINFO: {
      auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
      const float k = actions::dpiOf(hwnd_) / 96.f;
      mm->ptMinTrackSize = {LONG(kMinWidth * k), LONG(kMinHeight * k)};
      return 0;
    }
    case WM_SIZE:
      if (wp != SIZE_MINIMIZED) onSize(wp, lp);
      return 0;
    case WM_DPICHANGED:
      onDpiChanged(wp, reinterpret_cast<RECT*>(lp));
      return 0;
    case WM_ENDSESSION:
      if (wp) {
        rememberWindow();
        store().flush();  // (Windows ends Chrono once this returns)
      }
      return 0;
    case WM_SETTINGCHANGE:
    case WM_THEMECHANGED:
      applySettings();
      return std::nullopt;
    case WM_ACTIVATE:
      if (LOWORD(wp) != WA_INACTIVE && listed_) refresh();  // files deleted or moved meanwhile
      if (LOWORD(wp) == WA_INACTIVE) {
        hideTip();
        closeMenu();
        barPress_.reset();
        dropCarried(true);
      }
      return std::nullopt;
    case WM_SETCURSOR:
      if (LOWORD(lp) == HTCLIENT) {
        updateCursor();
        return TRUE;
      }
      // Its edges stretch it with Chrono's own arrows.
      if (HCURSOR edge = pointerForEdge(LOWORD(lp), hwnd_)) {
        actions::pointer(edge);
        return TRUE;
      }
      return std::nullopt;
    case WM_SYSCOMMAND:
      // Letting Alt go after moving something with Alt and the arrows doesn't open the window's menu.
      if ((wp & 0xFFF0) == SC_KEYMENU && lp == 0) return 0;
      return std::nullopt;
    case WM_TIMER:
      onTimer(wp);
      return 0;
    case WM_COPYDATA: {
      ULONG_PTR kind = 0;
      const std::wstring path = copiedPath(lp, kind);
      if (gRequest) gRequest(kind, path);
      return TRUE;
    }
    case WM_CLOSE:
      onClose();
      return 0;
    case WM_DESTROY:
      clip_.close();
      thumbs_.stop();
      shapes_.stop();
      sounds::stop();
      hwnd_ = nullptr;
      if (onClosed) onClosed();
      return 0;
  }
  return std::nullopt;
}

void Library::onSize(WPARAM kind, LPARAM lp) {
  maximized_ = kind == SIZE_MAXIMIZED;
  const auto resize = [&] { gfx_.resize(LOWORD(lp), HIWORD(lp)); };
  if (cards_.empty()) resize();
  else layoutInPlace(resize);
  closeMenu();
  dirty_ = true;
  if (IsWindowVisible(hwnd_)) render();  // also while Windows' own resize loop runs
}

void Library::onDpiChanged(WPARAM wp, const RECT* r) {
  gfx_.setDpi(float(HIWORD(wp)));
  gfx_.clearCaches();
  assets_.clear();
  SetWindowPos(hwnd_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
  dirty_ = true;
}

void Library::onTimer(UINT_PTR id) {
  switch (id) {
    case kTimerMenu:
      // The mouse rested on an item: its submenu opens, or another one closes.
      KillTimer(hwnd_, kTimerMenu);
      menu_.settle(gfx_);
      dirty_ = true;
      break;
    case kTimerClip:
      clipTimer();
      break;
    case kTimerWarm:
      warmDialogs();
      break;
    case kTimerListing:
      stopWaiting();
      break;
    case kTimerDrag:
      // While files are carried out, Windows has the messages: the window goes on drawing from here.
      if (draggingOut_ && visible()) render(false, !wantsFrame());
      break;
    case kTimerToast:
      KillTimer(hwnd_, kTimerToast);
      toastShown_ = false;
      dirty_ = true;
      break;
    case kTimerTip:
      KillTimer(hwnd_, kTimerTip);
      if (!tipText_.empty()) {
        tipShown_ = true;
        tipIn_.play(0, 1, 0.2, kSpring);
        dirty_ = true;
      }
      break;
  }
}

void Library::onClose() {
  rememberWindow();
  DestroyWindow(hwnd_);
}

// Where the window was left (its place and size as it is when restored) and the tab on show.
void Library::rememberWindow() {
  WINDOWPLACEMENT wpl{sizeof wpl};
  if (GetWindowPlacement(hwnd_, &wpl)) {
    const RECT& r = wpl.rcNormalPosition;
    store().window = {int(r.left), int(r.top), int(r.right - r.left), int(r.bottom - r.top), IsZoomed(hwnd_) != FALSE,
                      true};
  }
  store().lastTab = selected_.key();
  save();
}

std::optional<LRESULT> Library::mouseMessage(UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_MOUSEMOVE:
      onMouseMove(wp, lp);
      return 0;
    case WM_MOUSELEAVE:
      tracking_ = false;
      if (!scrollDrag_ && !barPress_ && !carry_) mouseMove(-1, -1);
      return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
      onLeftDown(msg, wp, lp);
      return 0;
    case WM_LBUTTONUP: {
      const auto [x, y] = pointOf(lp);
      mouseUp(x, y);
      actions::freeMouse(hwnd_);
      return 0;
    }
    case WM_CAPTURECHANGED:
      ajustes_.held = -1;
      ajustes_.barHeld = false;
      // Something else took the mouse in the middle of a drag: what was dragged goes home.
      barPress_.reset();
      dropCarried(true);
      // And a scroll bar or a name's selection stays where it is.
      if (scrollDrag_) {
        scrollDrag_.reset();
        pressed_ = {};
        dirty_ = true;
      }
      if (TextField* f = activeField()) f->selecting = false;
      return std::nullopt;
    case WM_RBUTTONDOWN: {
      if (carry_) return 0;
      const auto [x, y] = pointOf(lp);
      closeMenu();
      if (dialog_.kind == DialogKind::None && edit_.active && !edit_.field.box.contains(x, y)) commitEdit();
      return 0;
    }
    case WM_RBUTTONUP: {
      if (carry_) return 0;
      const auto [x, y] = pointOf(lp);
      contextMenu(x, y);
      return 0;
    }
    case WM_MOUSEWHEEL:
      onWheel(GET_WHEEL_DELTA_WPARAM(wp) / float(WHEEL_DELTA), lp);
      return 0;
  }
  return std::nullopt;
}

void Library::onMouseMove(WPARAM wp, LPARAM lp) {
  // (The test mode's mouse is not really there: Windows would say at once that it left.)
  if (!tracking_ && !offscreen_) {
    TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, hwnd_, 0};
    TrackMouseEvent(&t);
    tracking_ = true;
  }
  moveKeys_ = wp;
  const auto [x, y] = pointOf(lp);
  mouseMove(x, y);
  moveKeys_ = 0;
}

void Library::onLeftDown(UINT msg, WPARAM wp, LPARAM lp) {
  actions::holdMouse(hwnd_);
  const auto [x, y] = pointOf(lp);
  // A double click in a name selects the word under it.
  TextField* f = activeField();
  if (msg == WM_LBUTTONDBLCLK && f && f->box.contains(x, y)) {
    fieldWord(*f, fieldHit(gfx_, *f, x));
    dirty_ = true;
    return;
  }
  mouseDown(x, y, wp);
}

// `notches` of the wheel, down for less than 0 (its message's place is on the screen).
void Library::onWheel(float notches, LPARAM lp) {
  if (dialog_.kind == DialogKind::Help) {
    // Atajos de teclado scrolls inside its card.
    dialog_.scroll = std::max(0.f, std::min(dialog_.content, dialog_.scroll - notches * kWheelNotch));
    dirty_ = true;
    return;
  }
  if (dialog_.kind == DialogKind::Settings && ajustes_.held < 0)
    settingScroll(float(ajustes_.scroll.to) - notches * kWheelNotch, true);
  if (dialog_.kind == DialogKind::About) aboutScroll(-notches * kWheelNotch);
  if (dialog_.kind != DialogKind::None || carry_) return;
  hideTip();
  UINT lines = 3;
  SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
  const float step = kWheelNotch * std::max<UINT>(1, std::min<UINT>(lines, 10)) / 3.f;
  POINT at{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
  ScreenToClient(hwnd_, &at);
  const float x = at.x / gfx_.scale(), y = at.y / gfx_.scale();
  // The wheel closes the menu, unless it is over a long one, which scrolls.
  if (menu_.isOpen()) {
    if (menu_.wheel(x, y, -notches * step)) {
      mouseMove(x, y);
      dirty_ = true;
      return;
    }
    closeMenu();
  }
  // Over the side bar it scrolls the bar, when it outgrows the window.
  if (barScrollMax_ > 0 && x < 16 + barWidth() && y >= kBodyTop) {
    barScrollTo(float(barScroll_.to) - notches * step, true);
    return;
  }
  scrollTo(float(scrollTween_.to) - notches * step, true);
}

std::optional<LRESULT> Library::keyMessage(UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_SYSKEYDOWN:
      // Alt with ↑ or ↓ (and Mayús) reorders the side bar.
      if ((wp == VK_UP || wp == VK_DOWN) && dialog_.kind == DialogKind::None && !menu_.isOpen()) {
        layout();
        if (keyMove(GetKeyState(VK_SHIFT) < 0, wp == VK_UP ? -1 : 1)) return 0;
      }
      // Mayús F10, which opens a menu as the menu key does (F10 alone is Windows').
      if (wp == VK_F10 && GetKeyState(VK_SHIFT) < 0) {
        onKeyDown(wp, (lp & kKeyRepeat) != 0);
        return 0;
      }
      return std::nullopt;
    case WM_KEYDOWN: {
      const bool typing = activeField() != nullptr;
      onKeyDown(wp, (lp & kKeyRepeat) != 0);
      if (!typing && activeField()) dropTyped(hwnd_);
      return 0;
    }
    case WM_IME_STARTCOMPOSITION:
    case WM_IME_COMPOSITION:
      if (const TextField* f = activeField()) placeComposition(gfx_, *f, hwnd_);
      return std::nullopt;
    case WM_CHAR:
      // In a dialog only its field types, and only while it has the keys.
      if (dialog_.kind != DialogKind::None && dialog_.focus.kind != Hot::DialogField) return 0;
      if (TextField* f = activeField()) {
        if (fieldChar(*f, wchar_t(wp)) && dialog_.kind == DialogKind::Name) dialog_.problem.clear();
        dirty_ = true;
      }
      return 0;
  }
  return std::nullopt;
}

void Library::onKeyDown(WPARAM vk, bool repeat) {
  if (carry_) {
    // Escape sends what is dragged home; the other keys wait.
    if (vk == VK_ESCAPE) dropCarried(true);
    return;
  }
  if (dialog_.kind != DialogKind::None) {
    // A dialog keeps the keys: Escape closes it, the arrows go among its controls.
    layout();
    dialogKey(vk);
    dirty_ = true;
    return;
  }
  if (edit_.active) {
    if (vk == VK_RETURN || vk == VK_DOWN) commitEdit();
    else if (vk == VK_ESCAPE) cancelEdit();
    else fieldKey(edit_.field, vk, hwnd_);
    dirty_ = true;
    return;
  }
  if (menu_.isOpen() && menuKey(vk)) return;
  if (keyDown(vk, repeat)) {
    dirty_ = true;
    return;
  }
  if (vk == VK_ESCAPE) {
    if (asking_) {
      asking_ = false, askIn_.set(1), dirty_ = true;
      if (focus_.kind == Hot::AskCancel || focus_.kind == Hot::AskClear) focus_ = {Hot::Clear};
    }
    return;
  }
  if (vk == VK_HOME) scrollTo(0, true);
  if (vk == VK_END) scrollTo(maxScroll(), true);
  if (vk == VK_NEXT) scrollTo(float(scrollTween_.to) + contentRect().h * kPage, true);
  if (vk == VK_PRIOR) scrollTo(float(scrollTween_.to) - contentRect().h * kPage, true);
}

// An open menu's keys; false for one it leaves to the library.
bool Library::menuKey(WPARAM vk) {
  std::function<void()> action;
  if (!menu_.key(gfx_, vk, action)) return false;
  if (!menu_.isOpen()) KillTimer(hwnd_, kTimerMenu);
  if (action) action();
  dirty_ = true;
  return true;
}

// ---------------------------------------------------------------------------------------------
// Data

void Library::refresh() {
  const Store& s = store();
  std::set<std::wstring> rest(s.recents.begin(), s.recents.end());
  rest.insert(s.favorites.begin(), s.favorites.end());
  for (auto& a : s.albums) rest.insert(a.paths.begin(), a.paths.end());
  Lister::Question question;
  question.shown = pathsOf(selected_);
  for (auto& p : question.shown) rest.erase(p);
  question.files.assign(rest.begin(), rest.end());
  question.folders = s.folders;
  if (selected_.kind == TabKind::Folder) {
    question.folder = selected_.id;
    std::erase(question.folders, selected_.id);
  }
  lister_.ask(hwnd_, question);
  SetTimer(hwnd_, kTimerListing, kListingWaitMs, nullptr);
  retryFailed();
}

void Library::onListed(Listed* raw) {
  std::unique_ptr<Listed> part(raw);
  if (!hwnd_) return;
  dirty_ = true;  // (the bar's counts)
  bool news = part->folder.empty() && selected_.kind != TabKind::Folder;
  for (auto& [path, file] : part->files) files_[path] = std::move(file);
  if (!part->folder.empty()) {
    counts_[part->folder] = part->count;
    if (part->listing && selected_ == Tab{TabKind::Folder, part->folder}) {
      news = folderListing_ || folderListed_ != part->folder || folderFiles_ != *part->listing;
      folderListed_ = part->folder;
      folderFiles_ = std::move(*part->listing);
    }
  }
  // (Once the photos taken out are gone, the list is made again anyway.)
  if (!news || !leaving_.empty()) return;
  std::vector<Entry> files = filesOf(selected_);
  const bool same = std::equal(files.begin(), files.end(), cards_.begin(), cards_.end(),
                               [](const Entry& file, const Card& c) { return file == c.file; });
  if (same && listed_ && !folderListing_) return;
  // A tab that was waiting for its photos shows them as one just picked.
  const bool waited = folderListing_ || (!listed_ && !rising_ && !introCovers());
  folderListing_ = false;
  showFiles(std::move(files), waited);
}

// What is on a drive that does not answer counts as gone, until it does.
void Library::stopWaiting() {
  bool waiting = false;
  const auto giveUp = [&](const std::vector<std::wstring>& paths) {
    for (auto& p : paths) {
      if (files_.count(p)) continue;
      if (lister_.silent(p)) files_[p] = std::nullopt;
      else waiting = true;
    }
  };
  giveUp(store().recents);
  giveUp(store().favorites);
  for (auto& a : store().albums) giveUp(a.paths);
  if (folderListing_) {
    if (lister_.silent(selected_.id)) folderListing_ = false;
    else waiting = true;
  }
  if (!waiting) KillTimer(hwnd_, kTimerListing);
  if (!listed_ && known(selected_)) rebuild(true);
  dirty_ = true;
}

bool Library::known(const Tab& tab) const {
  if (tab.kind == TabKind::Folder) return !folderListing_;
  const auto paths = pathsOf(tab);
  return std::all_of(paths.begin(), paths.end(), [&](const std::wstring& p) { return files_.count(p) > 0; });
}

bool Library::folderOutOfReach(const std::wstring& folder) const {
  const auto count = counts_.find(folder);
  return lister_.silent(folder) || (count != counts_.end() && count->second < 0);
}

void Library::keepKnown(const std::vector<std::wstring>& paths) {
  const std::set<std::wstring> wanted(paths.begin(), paths.end());
  for (auto& c : cards_)
    if (wanted.count(c.file.path)) files_[c.file.path] = c.file;
}

// A photo that could not be read (another program had it) is tried again as the library reads its files.
void Library::retryFailed() {
  for (auto& [key, image] : thumbCache_)
    if (image.failed) image.again = dirty_ = true;
}

std::vector<std::wstring> Library::pathsOf(const Tab& tab) const {
  const Store& s = store();
  switch (tab.kind) {
    case TabKind::Recent: return s.recents;
    case TabKind::Favorites: return {s.favorites.rbegin(), s.favorites.rend()};
    case TabKind::Album:
      for (auto& a : s.albums)
        if (a.id == tab.id) return {a.paths.rbegin(), a.paths.rend()};
      break;
    case TabKind::Folder: break;
  }
  return {};
}

std::vector<Entry> Library::filesOf(const Tab& tab) const {
  std::vector<Entry> out;
  for (auto& p : pathsOf(tab))
    if (auto it = files_.find(p); it != files_.end() && it->second) out.push_back(*it->second);
  if (tab.kind == TabKind::Recent) return out;  // visit order, whatever was picked elsewhere
  if (tab.kind == TabKind::Folder) {
    if (folderListed_ == tab.id) out = folderFiles_;
    std::stable_sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) {
      return a.modified != b.modified ? a.modified > b.modified : natural(a, b);
    });
  }
  const std::wstring order = orderOf(tab);
  if (order == L"name") std::stable_sort(out.begin(), out.end(), natural);
  if (order == L"size")
    std::stable_sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) { return a.size > b.size; });
  if (order == L"type")
    std::stable_sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) {
      return a.ext != b.ext ? a.ext < b.ext : natural(a, b);
    });
  return out;
}

std::wstring Library::orderOf(const Tab& tab) const {
  if (tab.kind == TabKind::Recent) return L"";
  auto it = store().orders.find(tab.key());
  return it == store().orders.end() ? L"" : it->second;
}

// The viewer's names. A folder's own order is its newest file first, which is the viewer's
// "Fecha de modificación"; Favoritos and an album keep the order they were added in.
const wchar_t* Library::orderName(const std::wstring& order) const {
  if (order == L"name") return say::name();
  if (order == L"size") return say::size();
  if (order == L"type") return say::format();
  return selected_.kind == TabKind::Folder ? say::dateModified() : say::recent();
}

std::wstring Library::titleOf(const Tab& tab) const {
  switch (tab.kind) {
    case TabKind::Recent: return say::recent();
    case TabKind::Favorites: return say::favorites();
    case TabKind::Album:
      for (auto& a : store().albums)
        if (a.id == tab.id) return a.name;
      return L"";
    case TabKind::Folder: return nameOf(tab.id);
  }
  return L"";
}

bool Library::sortable() const { return selected_.kind != TabKind::Recent && !cards_.empty(); }

void Library::pick(const Tab& tab) {
  if (tab == selected_) return;
  selected_ = tab;
  store().lastTab = tab.key();
  asking_ = false;
  closeMenu();
  scroll_ = 0;
  scrollTween_.set(0);
  // A folder's photos from the last visit show at once, and it is read again. One not read yet waits
  // for that, unless its drive has not answered for a while.
  folderListing_ = tab.kind == TabKind::Folder && folderListed_ != tab.id && !lister_.silent(tab.id);
  if (tab.kind == TabKind::Folder) refresh();
  else retryFailed();
  if (folderListing_) {
    cards_.clear();
    leaving_.clear();
    place_ = {};
    dirty_ = true;
    return;
  }
  rebuild(true);
}

void Library::showFiles(std::vector<Entry> next, bool together) {
  leaving_.clear();
  place_ = {};
  listed_ = !next.empty() || known(selected_);
  const double t = now();
  std::map<std::wstring, Card> old;
  if (!together)
    for (auto& c : cards_) old.emplace(c.file.path, std::move(c));
  cards_.clear();
  cards_.reserve(next.size());

  // The window's first photos rise one by one, as far down the screen as they reach, at most
  // 60 ms apart and all within 1.1 s.
  const bool rise = (rising_ || introCovers()) && !next.empty();
  // (Those of a drive that answers a moment later take the turn they would have had.)
  const bool joinsRise = !rise && !together && t < riseAt_ + kRiseSpan;
  layoutGrid();
  const RectF content = contentRect();
  const int rows = std::max(1, int(std::ceil((content.h - titleEnd()) / (cardHeight_ + kRowGap))));
  const int count = std::max(1, rows * cols_);
  const double step = std::min(0.06, kRiseSpan / count);
  for (size_t i = 0; i < next.size(); i++) {
    auto it = old.find(next[i].path);
    if (it != old.end()) {
      Card c = std::move(it->second);
      old.erase(it);
      c.file = next[i];
      c.at = int(i);
      cards_.push_back(std::move(c));
      continue;
    }
    Card c;
    c.file = next[i];
    c.at = int(i);
    c.joined = joinTime();
    const double turn = std::min<size_t>(i, count) * step;
    if (rise) c.delay = turn;
    else if (joinsRise) c.delay = std::max(0.0, riseAt_ + turn - t);
    else if (together) c.risen = true;  // the whole grid rises instead
    cards_.push_back(std::move(c));
  }
  if (rise) rising_ = false, riseAt_ = t;
  if (together && !next.empty() && !gCalm) swapStart_ = t;
  if (gCalm)
    for (auto& c : cards_) c.risen = true;

  // The mosaic needs each photo's shape: the ones not known are read, from the first.
  if (mosaic()) {
    readShapes();
    shapes_.want(next);
  }
  // The cards that stayed glide to their new places: along the row, or popping in on another.
  const auto before = cardSpots();
  std::vector<bool> wasPlaced;
  for (auto& c : cards_) wasPlaced.push_back(c.placed && (c.risen || t > c.joined + c.delay));
  layoutGrid();
  glideCards(before, -1e6f, &wasPlaced);
  scrollTo(std::min(scroll_, maxScroll()), false);
  // An empty section's avatar and words come in as a card does.
  const bool empty = cards_.empty() && listed_;
  if (empty && !wasEmpty_) emptyIn_.play(0, 1, 0.6, kSpring);
  wasEmpty_ = empty;
  around_ = 0;
  followPress();
  restThumbs();
  dirty_ = true;
}

void Library::onThumb(Thumb* raw) {
  std::unique_ptr<Thumb> thumb(raw);
  if (!hwnd_ || gfx_.lost()) return;  // (with a new card they are all asked for again)
  // A rough one comes ahead of the thumbnail itself, which the card goes on waiting for; one that
  // comes after it (asked twice) changes nothing.
  bool reshaped = false;
  if (thumb->rough) {
    if (auto it = thumbCache_.find(thumb->key); it != thumbCache_.end() && !it->second.failed) return;
  } else {
    for (auto& c : cards_)
      if (c.ticket == thumb->ticket) {
        c.ticket = 0;
        // A drawing's shape is its thumbnail's, and so is that of a video whose header gave none,
        // or another one (a turn written some other way). (A long photo's is of the part its card shows.)
        auto card = [](float own) { return std::clamp(own, kTallestCard, kWidestCard); };
        const float shape = thumb->ok && thumb->height ? float(thumb->width) / float(thumb->height) : 0;
        if (shape > 0 && (c.shape == 0 || std::fabs(card(c.shape) / card(shape) - 1) > 0.03f) &&
            shapes_.learn(c.file, shape)) {
          if (c.shape > 0) logLine("shape: %ls is %.3f by its thumbnail, %.3f by its header", c.file.name.c_str(), shape, c.shape);
          c.shape = shape;
          reshaped = true;
        }
      }
  }
  ThumbImage img;
  img.rough = thumb->rough;
  if (!thumb->ok) {
    img.failed = true;
  } else {
    // Its pixels as DIPs at 96 DPI, so its size reads the same at any scale.
    const auto props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96,
        96);
    gfx_.dc()->CreateBitmap(D2D1::SizeU(thumb->width, thumb->height), thumb->pixels.data(), thumb->width * 4, props, &img.bmp);
    if (!img.bmp) img.failed = true;
    img.w = float(thumb->width);
    img.h = float(thumb->height);
  }
  img.duration = thumb->duration;
  img.used = ++useClock_;
  thumbCache_[thumb->key] = std::move(img);
  // Past 500 on the graphics card (or twice what is asked for around the screen, with many small
  // cards on a large one), the ones unused the longest go.
  const size_t most = std::max<size_t>(500, 2 * wanted_);
  // (One for each that comes: a fifth of them let go at once took a frame of a fast scroll.)
  while (thumbCache_.size() > most) {
    auto oldest = thumbCache_.begin();
    for (auto it = thumbCache_.begin(); it != thumbCache_.end(); ++it)
      if (it->second.used < oldest->second.used) oldest = it;
    thumbCache_.erase(oldest);
  }
  if (reshaped && mosaic()) relayMosaic();
  dirty_ = true;
}

void Library::seen(int& cards, int& empty, int& rough) const {
  const RectF content = contentRect();
  cards = empty = rough = 0;
  for (auto& c : cards_) {
    const float y = gridTop_ - scroll_ + c.y;
    if (y + c.h <= content.y || y >= content.bottom()) continue;
    cards++;
    const auto it = thumbCache_.find(thumbKey(c.file));
    if (it == thumbCache_.end()) empty++;
    else if (it->second.rough) rough++;
  }
}

ThumbImage* Library::thumbOf(const Entry& e) {
  std::wstring key = thumbKey(e);
  auto it = thumbCache_.find(key);
  std::wstring& last = lastThumb_[e.path];
  // A photo written over (the editor) keeps its old thumbnail until the new one comes.
  if (it == thumbCache_.end()) it = thumbCache_.find(last);
  else if (last != key) last = std::move(key);
  if (it == thumbCache_.end()) return nullptr;
  it->second.used = ++useClock_;
  return &it->second;
}

void Library::requestThumbs() {
  const RectF content = contentRect();
  // From two screens behind the one on show to three ahead of it, the way it is going, so a scroll
  // finds them made; a card that waits goes on waiting a screen further. One kept only online, which
  // may be downloaded for it, only while it is on screen.
  const bool up = float(scrollTween_.to) < scroll_ - 0.5f;
  const float top = scroll_ - (up ? 4 : 2) * content.h, bottom = scroll_ + (up ? 3 : 5) * content.h;
  std::vector<int> above, on, below;
  size_t wanted = 0;
  for (int i = 0; i < int(cards_.size()); i++) {
    Card& c = cards_[i];
    const float y = gridTop_ - content.y + c.y;
    const bool onScreen = y + c.h > scroll_ && y < scroll_ + content.h, online = onlineOnly(c.file);
    const bool close = online ? onScreen : y + c.h > top && y < bottom;
    if (close) wanted++;
    if (close && !c.ticket) {
      // (One that has only its rough picture waits for its own.)
      auto has = thumbCache_.find(thumbKey(c.file));
      if (has == thumbCache_.end() || has->second.rough || has->second.again) c.ticket = ++tickets_;
    } else if (c.ticket && (online ? !close : y + c.h < top - content.h || y > bottom + content.h)) {
      c.ticket = 0;
    }
    if (!c.ticket) continue;
    (y + c.h <= scroll_ ? above : y >= scroll_ + content.h ? below : on).push_back(i);
  }
  wanted_ = wanted;
  // The most urgent first: what is on screen from its top, then what comes the way it is going,
  // the nearest first, then what was left behind.
  std::vector<int> order = on;
  std::reverse(above.begin(), above.end());
  const auto& ahead = up ? above : below;
  const auto& behind = up ? below : above;
  order.insert(order.end(), ahead.begin(), ahead.end());
  order.insert(order.end(), behind.begin(), behind.end());
  std::vector<uint64_t> tickets;
  tickets.reserve(order.size());
  for (int i : order) tickets.push_back(cards_[i].ticket);
  if (tickets != asked_) {
    std::vector<Thumbs::Job> jobs(order.size());
    for (size_t k = 0; k < order.size(); k++) jobs[k].file = cards_[order[k]].file, jobs[k].ticket = tickets[k];
    thumbs_.want(std::move(jobs));
    asked_ = std::move(tickets);
  }
  // The rest of the tab is made from what is on show outward.
  const int first = std::max(0, firstInView());
  if (first != around_) thumbs_.around(size_t(around_ = first));
}

// Every file of the tab on show, for their thumbnails to be made while no card waits.
void Library::restThumbs() {
  std::vector<Entry> files;
  files.reserve(cards_.size());
  if (!aside_)
    for (auto& c : cards_) files.push_back(c.file);
  thumbs_.rest(std::move(files), size_t(std::max(0, around_)));
}

void Library::setOrder(const std::wstring& order) {
  if (order.empty()) store().orders.erase(selected_.key());
  else store().orders[selected_.key()] = order;
  save();
  rebuild(false);
}

void Library::setThumbs(const std::wstring& size) {
  store().thumbs = size;
  save();
  for (auto& c : cards_) c.placed = false;
  layoutInPlace([] {});
  dirty_ = true;
}

void Library::toggleFavorite(int i) {
  if (i < 0 || i >= int(cards_.size())) return;
  Card& c = cards_[i];
  const bool on = !store().favorite(c.file.path);
  store().setFavorite(c.file.path, on);
  keepKnown({c.file.path});
  save();
  sound(on ? Cue::Favorite : Cue::Unfavorite);
  if (on && !gCalm) {
    c.heart.play(0, 1, 0.6, kLinear);
    c.ring = now();
  }
  if (selected_.kind == TabKind::Favorites && !on) {
    takeOut(i);
    return;
  }
  dirty_ = true;
}

void Library::takeOut(int i) {
  if (i < 0 || i >= int(cards_.size())) return;
  takeOutAll({cards_[i].file.path});
}

void Library::takeOutAll(const std::vector<std::wstring>& paths) {
  if (paths.empty()) return;
  const std::set<std::wstring> gone(paths.begin(), paths.end());
  const auto isGone = [&](const std::wstring& path) { return gone.count(path) > 0; };
  // The photo with the keys, if it goes, leaves them to the one that takes its place.
  const int keyed = keyedCard();
  const bool keysGo = keyed >= 0 && isGone(cards_[keyed].file.path);
  const auto goneBefore = [&] {
    return std::count_if(cards_.begin(), cards_.begin() + keyed, [&](const Card& c) { return isGone(c.file.path); });
  };
  const int heir = keysGo ? keyed - int(goneBefore()) : -1;
  Store& s = store();
  if (selected_.kind == TabKind::Recent) std::erase_if(s.recents, isGone);
  if (selected_.kind == TabKind::Album)
    if (Album* a = s.album(selected_.id)) std::erase_if(a->paths, isGone);
  save();
  if (selected_.kind != TabKind::Favorites) sound(Cue::Remove);  // (there the heart has its own)
  // Each swells and shrinks to nothing where it is, with the rest still; then these move into its
  // place (layoutFrame).
  std::vector<Card> stay;
  for (auto& c : cards_) {
    if (!isGone(c.file.path)) {
      stay.push_back(std::move(c));
    } else if (!gCalm) {
      c.ticket = 0;
      c.chosen = 0;
      c.leaving = true;
      c.leave.play(0, 1, 0.26, kLinear);
      leaving_.push_back(std::move(c));
    }
  }
  cards_ = std::move(stay);
  place_ = {};
  hoverCard_ = -1;
  hot_ = {};
  if (leaving_.empty()) rebuild(false);
  if (keysGo) {
    layout();
    focusCard(std::min(heir, int(cards_.size()) - 1));
  }
  dirty_ = true;
}

// ---------------------------------------------------------------------------------------------
// Several photos marked at once

std::vector<int> Library::chosenCards() const {
  std::vector<int> list;
  for (size_t i = 0; i < cards_.size(); i++)
    if (cards_[i].chosen) list.push_back(int(i));
  std::sort(list.begin(), list.end(), [&](int a, int b) { return cards_[a].chosen < cards_[b].chosen; });
  return list;
}

void Library::choose(int card, bool run) {
  if (card < 0 || card >= int(cards_.size())) return;
  const auto before = chosenCards();
  if (run && !before.empty()) {
    // From the last one marked up to this one.
    const int from = before.back(), way = card >= from ? 1 : -1;
    for (int i = from; i != card + way; i += way)
      if (!cards_[i].chosen) cards_[i].chosen = ++chosenClock_;
  } else {
    cards_[card].chosen = cards_[card].chosen ? 0 : ++chosenClock_;
  }
  sound(Cue::Click);
  dirty_ = true;
}

void Library::chooseAll() {
  for (auto& c : cards_)
    if (!c.chosen) c.chosen = ++chosenClock_;
  dirty_ = true;
}

bool Library::clearChosen() {
  bool any = false;
  for (auto& c : cards_) any = any || c.chosen, c.chosen = 0;
  if (any) dirty_ = true;
  return any;
}

// Two marked photos go to the viewer together: the first on the left of its line, the other on the right.
bool Library::compareChosen() {
  const auto list = chosenCards();
  if (list.size() != 2 || !onCompare || isVideo(cards_[list[0]].file.ext) || isVideo(cards_[list[1]].file.ext)) return false;
  const Entry a = cards_[list[0]].file, b = cards_[list[1]].file;
  clearChosen();
  sound(Cue::Click);
  onCompare(a, b);
  return true;
}

void Library::showInFolder(const std::wstring& path) {
  if (actions::gDry) return;
  PIDLIST_ABSOLUTE item = ILCreateFromPathW(plainPath(path).c_str());
  if (!item) return;
  SHOpenFolderAndSelectItems(item, 0, nullptr, 0);
  ILFree(item);
}

// ---------------------------------------------------------------------------------------------
// Layout

float Library::barWidth() const {
  if (barHidden_) return 0;
  return barFolded_ || slim() ? 52.f : 224.f;
}

RectF Library::contentRect() const {
  const float x = barHidden_ ? 0 : 16 + barWidth();
  return {x, kBodyTop, gfx_.widthDip() - x, gfx_.heightDip() - kBodyTop};
}

void Library::layoutGrid() {
  if (!leaving_.empty()) return;  // the rest hold still until they are gone
  if (mosaic()) {
    layoutMosaic();
    return;
  }
  const RectF content = contentRect();
  const std::wstring& size = store().thumbs;
  const float w0 = bySize(size, 140.f, 180.f, 240.f) * (slim() ? 0.78f : 1);
  cardHeight_ = bySize(size, 160.f, 206.f, 272.f) * (slim() ? kSlimCards : 1);
  auto columns = [&](float avail) {
    cols_ = std::max(1, int((avail + kColGap) / (w0 + kColGap)));
    colWidth_ = (avail - (cols_ - 1) * kColGap) / cols_;
    const int rows = int((cards_.size() + cols_ - 1) / cols_);
    gridHeight_ = rows ? rows * cardHeight_ + (rows - 1) * kRowGap : 0;
  };
  const float avail = content.w - padLeft() - padRight();
  columns(avail);
  overflow_ = titleEnd() + (error_.empty() ? 0 : bannerHeight() + 20) + gridHeight_ + padBottom() > content.h;
  if (overflow_) columns(avail - kScrollLane);  // the scroll bar takes its lane
  bannerH_ = bannerHeight();
  gridTop_ = content.y + titleEnd() + bannerRoom();
  for (size_t i = 0; i < cards_.size(); i++) {
    Card& c = cards_[i];
    c.x = (i % cols_) * (colWidth_ + kColGap);
    c.y = (i / cols_) * (cardHeight_ + kRowGap);
    c.w = colWidth_;
    c.h = cardHeight_;
    c.placed = true;
  }
}

int Library::firstInView() const {
  const float top = gridTop_ - contentRect().y - scroll_;
  for (size_t i = 0; i < cards_.size(); i++)
    if (top + cards_[i].y + cards_[i].h > 0) return int(i);
  return -1;
}

// The photos laid out again after a change of width, of size or of a photo's shape, which moves the
// rows above too: the first one on screen stays where it is.
void Library::layoutInPlace(const std::function<void()>& change) {
  const float above = gridTop_ - contentRect().y;
  // (While nobody scrolls it is the same one each time, so going back and forth ends where it began.)
  if (place_.card < 0 || std::fabs(scroll_ - place_.scroll) >= 0.5f) {
    place_ = {scroll_ > 0 ? firstInView() : -1};
    if (place_.card >= 0) {
      const Card& c = cards_[place_.card];
      const float into = scroll_ - (above + c.y);
      place_.into = into > 0 ? into / std::max(1.f, c.h) : into;
    }
  }
  change();
  layoutGrid();
  if (place_.card < 0) {
    if (scroll_ > maxScroll()) scrollTo(maxScroll(), false);
    return;
  }
  const Card& c = cards_[place_.card];
  const float into = place_.into > 0 ? place_.into * c.h : place_.into;
  const float moved = gridTop_ - contentRect().y + c.y + into - scroll_;
  if (std::fabs(moved) > 0.25f) scrollTo(float(scrollTween_.to) + moved, false);
  place_.scroll = scroll_;
}

float Library::contentHeight() const {
  if (cards_.empty() && leaving_.empty()) return contentRect().h;
  return titleEnd() + bannerRoom() + gridHeight_ + padBottom();
}

float Library::maxScroll() const { return std::max(0.f, contentHeight() - contentRect().h); }

void Library::scrollTo(float y, bool smooth) {
  y = std::min(std::max(0.f, y), maxScroll());
  // (what the user scrolls shows the scroll bar; a tab starting from its top doesn't)
  if (smooth && std::fabs(y - float(scrollTween_.to)) >= 0.5f) scrollAt_ = now();
  if (smooth && !gCalm) {
    if (std::fabs(y - float(scrollTween_.to)) < 0.5f) return;
    scrollTween_.from = scrollTween_.value();
    scrollTween_.to = y;
    scrollTween_.start = now();
    scrollTween_.dur = 0.18;
    scrollTween_.ease = &kEase;
  } else {
    scrollTween_.set(y);
  }
  scroll_ = float(scrollTween_.value());
  dirty_ = true;
}

// The side bar's rows laid out one under another, in one of its blocks.
struct BarFill {
  std::vector<BarTitle>& titles;
  std::vector<BarRow>& rows;
  const float x, w;
  const bool folded;
  const int block;  // in `barBlocks_`
  float y;          // where the next one goes

  void title(const wchar_t* text) {
    titles.push_back({text, {x + 10, y + 4, w - 20, 15}});
    y += 4 + 15 + 6;
  }
  void row(HotId id, const char* icon, const std::wstring& label, const std::wstring& count, Tab tab = {}) {
    rows.push_back({id, icon, label, count, tab, {x, y, w, 32}, block});
    y += 32;
  }
  // "Nuevo álbum" and "Agregar carpeta" are a small + on their block's name, for a cleaner bar:
  // at its right end, or in its middle folded. It comes first among the block's rows, as it
  // shows, so the keys reach it before the tabs under it.
  void plus(Hot kind, const wchar_t* label) {
    BarTitle& t = titles.back();
    t.plus = true;
    const float cy = t.r.cy();
    const RectF r = folded ? RectF{x + 8, cy - 12, 24, 24} : RectF{x + w - 4 - 24, cy - 12, 24, 24};
    rows.push_back({{kind}, "plus", label, L"", {}, r, block});
  }
};

namespace {

std::wstring countOf(int n) { return n > 0 ? std::to_wstring(n) : std::wstring(); }

}  // namespace

int Library::present(const std::vector<std::wstring>& paths) const {
  int n = 0;
  for (auto& p : paths) {
    const auto it = files_.find(p);
    if (it == files_.end()) return 0;
    n += it->second ? 1 : 0;
  }
  return n;
}

void Library::layoutBar() {
  barTitles_.clear();
  barRows_.clear();
  barBlocks_.clear();
  if (barHidden_) {
    barScrollMax_ = 0;
    return;
  }
  const bool folded = barIconsOnly();
  if (folded && edit_.active) edit_ = {};  // the window narrowed while a name was typed
  const float x = folded ? 22.f : 24.f, w = folded ? 40.f : 208.f;
  float y = kBodyTop + 12;
  bool first = true;
  for (auto& block : store().blocks) {
    if (!first) y += 10;
    first = false;
    BarFill fill{barTitles_, barRows_, x, w, folded, int(barBlocks_.size()), y};
    if (block == L"albums") fillAlbums(fill);
    else if (block == L"folders") fillFolders(fill);
    else fillLibrary(fill);
    barBlocks_.push_back({block, {x, y, w, fill.y - y}});
    y = fill.y;
  }
  // It scrolls when it outgrows the window, "Esconder barra" at its foot with the rest; the wide
  // one gives the scroll bar its lane.
  const float end = gfx_.heightDip() - 16;
  foot_ = {x, std::max(end - 8 - 32, y + 10), w, 32};
  barScrollMax_ = std::max(0.f, foot_.bottom() + 8 - end);
  if (barScroll_.to > barScrollMax_) barScroll_.set(barScrollMax_);
  const float scrolled = std::min(barScrollMax_, float(barScroll_.value()));
  if (barScrollMax_ > 0) scrollBarContents(scrolled, folded);
  for (size_t i = 0; i < barRows_.size(); i++) {
    if (barRows_[i].id.kind == Hot::Tab) barRows_[i].id.a = int(i);
    // The name typed in its row: a field after the icon (`.nav-edit input`).
    if (barRows_[i].id.kind == Hot::EditField) {
      const RectF& r = barRows_[i].r;
      edit_.field.box = {r.x + 10 + 16 + 10, r.y + 3, r.w - 36 - 4, 26};
    }
  }
  slideIndicator(scrolled);
}

void Library::fillAlbums(BarFill& fill) {
  const Store& s = store();
  fill.title(say::albums());
  fill.plus(Hot::AddAlbum, say::newAlbum());
  for (size_t i = 0; i < s.albums.size(); i++) {
    if (i) fill.y += 2;
    const int n = present(s.albums[i].paths);
    if (edit_.active && edit_.id == s.albums[i].id) fill.row({Hot::EditField}, "images", L"", L"");
    else
      fill.row({Hot::Tab, int(barRows_.size())}, "images", s.albums[i].name, countOf(n), {TabKind::Album, s.albums[i].id});
  }
  // The new album's name is typed in a row of its own, where it will be.
  if (edit_.active && edit_.id.empty()) {
    if (!s.albums.empty()) fill.y += 2;
    fill.row({Hot::EditField}, "images", L"", L"");
  }
}

void Library::fillFolders(BarFill& fill) {
  const Store& s = store();
  fill.title(say::folders());
  fill.plus(Hot::AddFolder, say::addFolder());
  for (size_t i = 0; i < s.folders.size(); i++) {
    if (i) fill.y += 2;
    auto it = counts_.find(s.folders[i]);
    fill.row({Hot::Tab, int(barRows_.size())}, "folder", nameOf(s.folders[i]),
             it != counts_.end() ? countOf(it->second) : L"", {TabKind::Folder, s.folders[i]});
  }
}

void Library::fillLibrary(BarFill& fill) {
  const Store& s = store();
  fill.title(say::library());
  bool firstTab = true;
  for (auto& sec : s.sections) {
    if (!firstTab) fill.y += 2;
    firstTab = false;
    if (sec == L"recent") {
      const int n = present(s.recents);
      fill.row({Hot::Tab, int(barRows_.size())}, "clock", say::recent(), countOf(n), {TabKind::Recent});
    } else {
      const int n = present(s.favorites);
      fill.row({Hot::Tab, int(barRows_.size())}, "heart", say::favorites(), countOf(n), {TabKind::Favorites});
    }
  }
}

// A bar taller than the window, scrolled: everything in it goes up, and the wide one leaves the
// scroll bar its lane.
void Library::scrollBarContents(float scrolled, bool folded) {
  auto place = [&](RectF& r) {
    r.y -= scrolled;
    if (!folded) r.w -= kScrollLane;
  };
  for (auto& r : barRows_) {
    // (a + keeps its size, moved off the scroll bar's lane)
    if (r.r.w < 30 && !folded) r.r.x -= kScrollLane, r.r.w += kScrollLane;
    place(r.r);
  }
  for (auto& r : barTitles_) place(r.r);
  for (auto& r : barBlocks_) place(r.r);
  place(foot_);
}

// One highlight for the whole bar, sliding between tabs.
void Library::slideIndicator(float scrolled) {
  for (auto& r : barRows_)
    if (r.id.kind == Hot::Tab && r.tab == selected_) {
      const float at = r.r.y + scrolled;
      if (!indicatorReady_) {
        indicator_.set(at);
        indicatorReady_ = true;
      } else if (std::fabs(float(indicator_.to) - at) > 0.5f) {
        indicator_.go(at, 0.45, kSpring);
      }
      indicatorH_ = r.r.h;
    }
}

namespace {

// The part of a card or a link inside the photos' box, where the mouse can reach it.
RectF within(RectF r, const RectF& content) {
  const float y0 = std::max(r.y, content.y), y1 = std::min(r.bottom(), content.bottom());
  return RectF{r.x, y0, r.w, std::max(0.f, y1 - y0)};
}

// A scroll bar's capsule: as long as the share of the whole that is in view, never shorter than 24 px.
float thumbLength(float view, float whole) { return std::max(kLeastThumb, view * view / whole); }

}  // namespace

float Library::gridThumbTop(const RectF& content, float length) const {
  return content.y + (content.h - length) * (maxScroll() > 0 ? scroll_ / maxScroll() : 0);
}

void Library::layout() {
  layoutBar();
  layoutGrid();
  scroll_ = std::min(float(scrollTween_.value()), maxScroll());
  requestThumbs();

  // What the mouse can reach, from the bottom up (the last one found wins).
  regions_.clear();
  const RectF content = contentRect();
  cardRegions(content);
  sectionRegions(content);
  if (overflow_) {
    const RectF lane{content.right() - kScrollLane, content.y, kScrollLane, content.h};
    regions_.push_back({{Hot::ScrollLane}, lane, L""});
    const float len = thumbLength(content.h, contentHeight());
    regions_.push_back({{Hot::ScrollThumb}, {lane.x, gridThumbTop(content, len), kScrollLane, len}, L""});
  }
  if (!barHidden_) barRegions();
  headerRegions();
  // The error banner's close button (it stays at the top while the photos scroll).
  if (bannerH_ > 0) {
    const RectF b = bannerRect();
    regions_.push_back({{Hot::BannerClose}, {b.right() - 1 - 14 - 16, b.y + b.h / 2 - 8, 16, 16}, say::closeNotice()});
  }
  if (edit_.active) regions_.push_back({{Hot::EditField}, edit_.field.box, L""});
  // A dialog takes every click: what is outside it only closes it.
  if (dialog_.kind != DialogKind::None) dialogRegions();
}

// The grid's cards and their buttons, inside the content's box.
void Library::cardRegions(const RectF& content) {
  const float gx = content.x + padLeft();
  for (size_t i = 0; i < cards_.size(); i++) {
    const Card& c = cards_[i];
    const RectF r{gx + c.x, gridTop_ - scroll_ + c.y, c.w, c.h};
    if (r.bottom() < content.y || r.y > content.bottom()) continue;
    regions_.push_back({{Hot::Card, int(i)}, within(r, content), L""});
    // Its buttons: the heart, Mostrar en la carpeta, and Quitar (Recientes and albums).
    const bool shown = (hoverCard_ == int(i) && !keysLead_) ||
                       (c.file.path == keyPath_ && keyMode_ != KeyMode::On && focus_.kind != Hot::None);
    const bool favorite = store().favorite(c.file.path);
    const int count = cardButtons();
    for (int b = 0; b < count; b++) {
      if (!shown && !(b == 0 && favorite)) continue;
      std::wstring tip = b == 0   ? (favorite ? say::removeFavorite() : say::addFavorite())
                         : b == 1 ? say::with(say::showInFolderNamed, nameOf(folderOf(c.file.path)))
                                  : (selected_.kind == TabKind::Album ? say::removeFromAlbum() : say::removeFromRecent());
      regions_.push_back({{Hot::CardAction, int(i), b}, within(cardButton(r, b), content), tip});
    }
  }
}

// What sits at the right end of the section's title row: the order and the size of the photos, or
// "Borrar historial" and its question.
void Library::sectionRegions(const RectF& content) {
  const float sy = content.y + padTop() - scroll_;  // the section's title row
  float rx = content.right() - padRight() - (overflow_ ? kScrollLane : 0);
  if (!cards_.empty()) {
    const std::wstring label = bySize(store().thumbs, say::smallSize(), say::mediumSize(), say::largeSize());
    const float w = linkWidth(label);
    regions_.push_back({{Hot::Size}, within({rx - w, sy - 2.5f, w, 26}, content), L""});
    rx -= w + 16;
  }
  if (sortable()) {
    const std::wstring order = orderOf(selected_);
    const std::wstring label = orderName(order);
    const float w = linkWidth(label);
    regions_.push_back({{Hot::Sort}, within({rx - w, sy - 2.5f, w, 26}, content), L""});
  } else if (selected_.kind == TabKind::Recent && !cards_.empty()) {
    if (asking_) {
      const float borrar = 12 * 2 + gfx_.textWidth(say::clear(), 12, Weight::Semibold) + 2;
      const float cancelar = 12 * 2 + gfx_.textWidth(say::cancel(), 12, Weight::Semibold) + 2;
      regions_.push_back({{Hot::AskClear}, within({rx - borrar, sy - 3.5f, borrar, 28}, content), L""});
      regions_.push_back({{Hot::AskCancel}, within({rx - borrar - 8 - cancelar, sy - 3.5f, cancelar, 28}, content), L""});
    } else {
      const float w = 18 + gfx_.textWidth(say::clearHistory(), 12, Weight::Semibold);
      regions_.push_back({{Hot::Clear}, within({rx - w, sy - 2.5f, w, 26}, content), L""});
    }
  }
}

// A link of the title row with an icon and a chevron (the order, the size).
float Library::linkWidth(const std::wstring& label) {
  return 9 + 14 + 6 + gfx_.textWidth(label, 12, Weight::Semibold) + 6 + 14 + 8;
}

void Library::barRegions() {
  const bool folded = barIconsOnly();
  // Scrolled, only what shows between the header and the window's foot takes the mouse.
  const float end = gfx_.heightDip() - 16;
  auto shown = [&](RectF r) {
    const float y0 = std::max(r.y, kBodyTop), y1 = std::min(r.bottom(), end);
    return RectF{r.x, y0, r.w, std::max(0.f, y1 - y0)};
  };
  for (size_t i = 0; i < barTitles_.size(); i++) regions_.push_back({{Hot::BarTitle, int(i)}, shown(barTitles_[i].r), L""});
  for (auto& r : barRows_) {
    // Its name shows as a tooltip only while it is cut.
    const float room = r.r.w - 20 - 16 - 10 - (r.count.empty() ? 0 : gfx_.textWidth(r.count, 10, Weight::Regular, true) + 10);
    const bool cut = folded || gfx_.textWidth(r.label, 12, Weight::Semibold) > room;
    regions_.push_back({r.id, shown(r.r), cut ? r.label : L""});
  }
  regions_.push_back({{Hot::HideBar}, shown(foot_), folded ? say::hideBar() : L""});
  if (barScrollMax_ > 0 && !folded) {
    const float h = end - kBodyTop, len = thumbLength(h, h + barScrollMax_);
    const float at = (h - len) * std::min(1.f, float(barScroll_.value()) / barScrollMax_);
    regions_.push_back({{Hot::BarThumb}, {16 + barWidth() - kScrollLane, kBodyTop + at, kScrollLane, len}, L""});
  }
}

// The header: «», the tab that brings a hidden bar back, and Ajustes and Atajos de teclado at its
// right end; then the title bar's buttons.
void Library::headerRegions() {
  if (!store().navHidden && !slim())
    regions_.push_back({{Hot::Toggle}, {33, kTitleBar + 14, 32, 32},
                        store().navFolded ? say::unfoldBar() : say::foldBar()});
  // (What the tab takes clicks on reaches a little past it.)
  if (barHidden_) regions_.push_back({{Hot::HideBar}, {26, kBodyTop - 8, 54, 26}, say::showBar()});
  regions_.push_back({{Hot::Logo}, logoBox(), say::about()});
  regions_.push_back({{Hot::Settings}, settingsButton(), say::settings()});
  regions_.push_back({{Hot::Help}, helpButton(), say::shortcuts()});
  const float W = gfx_.widthDip(), k = kCaptionButton;
  regions_.push_back({{Hot::Minimize}, {W - 3 * k, 0, k, kTitleBar}, say::minimize()});
  regions_.push_back({{Hot::Maximize}, {W - 2 * k, 0, k, kTitleBar}, maximized_ ? say::restore() : say::maximize()});
  regions_.push_back({{Hot::Close}, {W - k, 0, k, kTitleBar}, say::close()});
}

void Library::dialogRegions() {
  layoutDialog();
  const RectF& d = dialog_.r;
  regions_.push_back({{Hot::DialogBackdrop}, {0, 0, gfx_.widthDip(), gfx_.heightDip()}, L""});
  regions_.push_back({{Hot::None}, d, L""});
  if (dialog_.kind == DialogKind::Settings) {
    settingRegions();
    return;
  }
  if (dialog_.kind == DialogKind::About) {
    if (about_.scroll >= 44) return;  // (its buttons scroll with the rest)
    if (!settings_.muteSounds)
      regions_.push_back({{Hot::AboutMute}, aboutMute(), musicOff_ ? say::musicOn() : say::musicOff()});
    regions_.push_back({{Hot::DialogClose}, aboutClose(), L""});
    return;
  }
  const float lift = dialog_.kind == DialogKind::Help ? dialog_.scroll : 0;
  if (dialog_.kind != DialogKind::Delete && lift < 44)
    regions_.push_back({{Hot::DialogClose}, {d.right() - 12 - 32, d.y + 12 - lift, 32, 32}, L""});
  if (dialog_.kind == DialogKind::Name || dialog_.kind == DialogKind::Resize)
    regions_.push_back({{Hot::DialogField}, dialog_.field.box, L""});
  if (dialog_.kind == DialogKind::Resize) {
    const RectF& c = dialog_.choice;
    const float cw = (c.w - 8) / 3;
    for (int i = 0; i < 3; i++) regions_.push_back({{Hot::DialogChoice, i}, {c.x + 4 + i * cw, c.y + 4, cw, 26}, L""});
  }
  const std::wstring ok = dialogOk();
  if (dialog_.kind == DialogKind::Help) return;  // only its close button
  const float okW = std::ceil(16 * 2 + gfx_.textWidth(ok, 12, Weight::Semibold) + 2);
  const float cancelW = std::ceil(16 * 2 + gfx_.textWidth(say::cancel(), 12, Weight::Semibold) + 2);
  const float by = d.bottom() - 30 - 34;
  regions_.push_back({{Hot::DialogOk}, {d.right() - 30 - okW, by, okW, 34}, L""});
  regions_.push_back({{Hot::DialogCancel}, {d.right() - 30 - okW - 8 - cancelW, by, cancelW, 34}, L""});
}

RectF Library::helpButton() const {
  // .header-actions: at the header's right end, inside its 13 px of padding.
  return {gfx_.widthDip() - 16 - 13 - 32, kTitleBar + 14, 32, 32};
}

RectF Library::settingsButton() const {
  const RectF help = helpButton();
  return {help.x - 8 - 32, help.y, 32, 32};
}

RectF Library::bannerRect() const {
  // Under the title row, `position: sticky` at the top of the scrolling content.
  const RectF content = contentRect();
  const float x = content.x + padLeft();
  const float w = content.w - padLeft() - padRight() - (overflow_ ? kScrollLane : 0);
  return {x, std::max(content.y, content.y + titleEnd() - scroll_), w, bannerH_};
}

bool Library::inMenu(float x, float y) const {
  return menu_.contains(x, y);
}

HotId Library::hitAt(float x, float y) const {
  // Outside an open menu nothing else lights up.
  if (menu_.isOpen()) {
    int panel = -1, item = -1;
    if (!menu_.hit(x, y, panel, item)) return {};
    return item >= 0 ? HotId{Hot::MenuItem, panel, item} : HotId{};
  }
  for (auto it = regions_.rbegin(); it != regions_.rend(); ++it)
    if (it->r.contains(x, y)) return it->id;
  return {};
}

// ---------------------------------------------------------------------------------------------
// Input

namespace {

// The card a place of the mouse is on: the card itself, or one of its buttons (-1: none).
int cardOf(const HotId& id) { return id.kind == Hot::Card || id.kind == Hot::CardAction ? id.a : -1; }

// What the pointer's pressing hand shows over.
bool pressable(Hot k) {
  return k == Hot::Card || k == Hot::CardAction || k == Hot::Tab || k == Hot::AddAlbum || k == Hot::AddFolder ||
         k == Hot::HideBar || k == Hot::Toggle || k == Hot::Clear || k == Hot::AskCancel || k == Hot::AskClear ||
         k == Hot::Sort || k == Hot::Size || k == Hot::MenuItem || k == Hot::Minimize || k == Hot::Maximize ||
         k == Hot::Close || k == Hot::BannerClose || k == Hot::DialogClose || k == Hot::DialogChoice || k == Hot::Help ||
         k == Hot::Settings || k == Hot::Logo || k == Hot::AboutMute || k == Hot::SetTab || k == Hot::SetSwitch ||
         k == Hot::SetOption || k == Hot::SetSlider || k == Hot::SetButton || k == Hot::DialogCancel || k == Hot::DialogOk;
}

// The controls outside the photos that the arrows reach: the header's, the bar's and those above the photos.
bool keysReach(Hot k) {
  return k == Hot::Toggle || k == Hot::Logo || k == Hot::Settings || k == Hot::Help || k == Hot::Tab ||
         k == Hot::AddAlbum || k == Hot::AddFolder || k == Hot::HideBar || k == Hot::Clear || k == Hot::AskCancel ||
         k == Hot::AskClear || k == Hot::Sort || k == Hot::Size || k == Hot::BannerClose;
}

}  // namespace

// Whether the photos are where they stay and nothing else has the mouse, so the one under it lights up.
bool Library::photosRest(double t) const {
  return !scrollTween_.active(t) && leaving_.empty() && !keysLead_ && !aside_ && !introCovers() && !draggingOut_ &&
         !scrollDrag_ && pressed_.kind == Hot::None && !(edit_.active && edit_.field.selecting);
}

void Library::mouseMove(float x, float y) {
  // Events at the pointer's last spot (a scroll, the grid moving under it) are not a move.
  const bool moved = x != mouseX_ || y != mouseY_;
  mouseX_ = x;
  mouseY_ = y;
  if (mouseDrags(x, y)) return;
  if (introCovers()) {
    hot_ = {};
    hoverCard_ = -1;
    updateCursor();
    return;
  }
  layout();
  // The photo the mouse was on, as they are laid out now: one that passed under a still pointer is
  // not one it moved onto.
  const HotId before = pointerX_ < 0 ? HotId{} : hitAt(pointerX_, pointerY_);
  if (x >= 0) pointerX_ = x, pointerY_ = y;
  const int card = cardOf(x < 0 ? HotId{} : hitAt(x, y));
  if (card != hoverCard_) {
    hoverCard_ = card;
    layout();
  }
  // (Windows also makes mouse events out of a finger's or a pen's, with this mark.)
  const bool finger = (GetMessageExtraInfo() & 0xFFFFFF00) == 0xFF515700;
  if (moved && card >= 0 && !finger && cardOf(before) != card) sound(Cue::Hover);
  // (Its buttons came out with the layout above: what is under it now.)
  const HotId under = x < 0 ? HotId{} : hitAt(x, y);
  if (moved && x >= 0 && dialog_.kind == DialogKind::None && !menu_.isOpen()) mouseTouches(under, card);
  if (under != hot_ && menu_.isOpen()) {
    KillTimer(hwnd_, kTimerMenu);
    if (under.kind == Hot::MenuItem)
      if (const UINT wait = menu_.rest(under.a, under.b)) SetTimer(hwnd_, kTimerMenu, wait, nullptr);
  }
  if (under != hot_) {
    hot_ = under;
    const Region* region = nullptr;
    for (auto& r : regions_)
      if (r.id == under) region = &r;
    setTip(region && !region->tip.empty() ? region : nullptr);
    dirty_ = true;
  }
  updateCursor();
}

// What the mouse holds follows it: Ajustes' slider, a name's selection, what is dragged in the bar
// or out of the window, a scroll bar. False when it holds nothing.
bool Library::mouseDrags(float x, float y) {
  if (settingDrag(x, y)) return true;
  if (TextField* f = activeField(); f && f->selecting) {
    f->caret = fieldHit(gfx_, *f, x);
    f->typed = now();
    dirty_ = true;
    return true;
  }
  if (carry_) {
    // What is dragged follows it (tickBar); nothing else lights up meanwhile.
    carry_->x = x;
    carry_->y = y;
    updateCursor();
    dirty_ = true;
    return true;
  }
  if (barPress_ && std::hypot(x - barPress_->x, y - barPress_->y) >= kDragStart) {
    lift(x, y);
    updateCursor();
    return true;
  }
  // A photo or a video pressed and moved 5 px is carried out of the window (a click stays a click).
  if (pressed_.kind == Hot::Card && x >= 0 && std::hypot(x - pressX_, y - pressY_) >= kDragStart &&
      dialog_.kind == DialogKind::None && !menu_.isOpen() && (moveKeys_ & MK_LBUTTON)) {
    dragOut(pressed_.a);
    return true;
  }
  if (!scrollDrag_) return false;
  dragScrollbar(y);
  return true;
}

void Library::dragScrollbar(float y) {
  if (scrollDrag_->bar) {
    const float h = gfx_.heightDip() - 16 - kBodyTop, len = thumbLength(h, h + barScrollMax_);
    barScrollTo(scrollDrag_->startScroll + (y - scrollDrag_->startY) * barScrollMax_ / std::max(1.f, h - len), false);
    barScrolledAt_ = now();
    return;
  }
  const RectF content = contentRect();
  const float len = thumbLength(content.h, contentHeight());
  const float k = maxScroll() / std::max(1.f, content.h - len);
  scrollTo(scrollDrag_->startScroll + (y - scrollDrag_->startY) * k, false);
  scrollAt_ = now();
}

// The mouse takes the grid back; what it touches is where the next arrow starts. A photo the keys
// only stand on stops standing there once it touches another photo or control.
void Library::mouseTouches(const HotId& under, int card) {
  keysLead_ = false;
  const bool reached = keysReach(under.kind);
  const std::wstring path = card >= 0 ? cards_[card].file.path : L"";
  if (!path.empty()) touchedPath_ = path, touched_ = {};
  else if (reached) touched_ = under, touchedPath_.clear();
  const bool picked = !keyPath_.empty() && keyMode_ != KeyMode::On;
  const bool same = !path.empty() ? path == keyPath_ : under == focus_;
  if ((!path.empty() || reached) && !picked && !same) letGo();
}

void Library::mouseDown(float x, float y, WPARAM keys) {
  if (carry_) return;
  pressKeys_ = keys & (MK_CONTROL | MK_SHIFT);
  layout();
  if (pressTakesKeys(x, y)) return;
  // Leaving the name's field keeps the name (as in Explorer), then the click goes on.
  if (dialog_.kind == DialogKind::None && edit_.active && !edit_.field.box.contains(x, y) && !inMenu(x, y)) {
    commitEdit();
    layout();
  }
  if (TextField* f = activeField(); f && f->box.contains(x, y) && !(menu_.isOpen() && inMenu(x, y))) {
    closeMenu();
    f->caret = fieldHit(gfx_, *f, x);
    if (GetKeyState(VK_SHIFT) >= 0) f->anchor = f->caret;
    f->selecting = true;
    f->typed = now();
    pressed_ = {};
    dirty_ = true;
    return;
  }
  if (menu_.isOpen() && !inMenu(x, y)) {
    // A click outside an open list only closes it (the button that opened it, too).
    const bool owner = std::any_of(regions_.begin(), regions_.end(), [&](const Region& r) {
      return int(r.id.kind) == menu_.owner() && r.r.contains(x, y);
    });
    closeMenu();
    if (owner) {
      pressed_ = {};
      return;
    }
  }
  hideTip();
  pressed_ = hitAt(x, y);
  pressX_ = x;
  pressY_ = y;
  pressedPath_ = cardOf(pressed_) >= 0 ? cards_[pressed_.a].file.path : L"";
  pressMoved_ = false;
  // A click on the empty space among the photos lets the marked ones go.
  if (pressed_.kind == Hot::None && dialog_.kind == DialogKind::None && contentRect().contains(x, y)) clearChosen();
  // A tab, or a block held by its name, may be dragged to another place.
  if ((pressed_.kind == Hot::Tab || pressed_.kind == Hot::BarTitle) && !barBusy(now()) && !edit_.active)
    barPress_ = std::make_unique<BarPress>(BarPress{pressed_.kind == Hot::BarTitle, pressed_.a, x, y});
  if (pressed_.kind == Hot::BarThumb) {
    scrollDrag_ = std::make_unique<ScrollDrag>(ScrollDrag{y, float(barScroll_.value()), true});
  } else if (pressed_.kind == Hot::ScrollThumb) {
    scrollDrag_ = std::make_unique<ScrollDrag>(ScrollDrag{y, scroll_});
  } else if (pressed_.kind == Hot::ScrollLane) {
    // A click in the lane pages toward it.
    const RectF content = contentRect();
    const float thumbY = gridThumbTop(content, thumbLength(content.h, contentHeight()));
    scrollTo(scroll_ + (y < thumbY ? -1 : 1) * content.h * kPage, true);
  }
  dirty_ = true;
}

// The photos moved while the mouse is down on one: that one goes on being pressed, wherever it is now
// (or nothing, once it is gone).
void Library::followPress() {
  if (cardOf(pressed_) < 0) return;
  pressMoved_ = true;
  const auto it = std::find_if(cards_.begin(), cards_.end(),
                               [&](const Card& c) { return c.file.path == pressedPath_; });
  if (it == cards_.end()) pressed_ = {};
  else pressed_.a = int(it - cards_.begin());
}

// A click leaves the keys' look: a picked photo keeps it only for a click on itself or its buttons,
// and a control the keys were on lets it go. True when Ajustes takes the press itself (a slider,
// its scroll bar).
bool Library::pressTakesKeys(float x, float y) {
  const HotId at = hitAt(x, y);
  if (dialog_.kind != DialogKind::None) {
    dialog_.keys = false;
    if (at.kind == Hot::DialogField) dialog_.focus = at;
    return settingPress(x, y);
  }
  if (!menu_.isOpen()) {
    const int k = keyedCard();
    if (!(k >= 0 && cardOf(at) == k)) letGo();
    keysLead_ = false;
  }
  return false;
}

// A photo or a video is carried out of the window, to be dropped on another program or folder as
// from Explorer (a copy: the file stays where it is); with it go the marked ones, when it is one
// of them. What follows the mouse is its thumbnail.
void Library::dragOut(int card) {
  if (card < 0 || card >= int(cards_.size()) || draggingOut_) return;
  std::vector<std::wstring> paths;
  const auto chosen = chosenCards();
  if (cards_[card].chosen && chosen.size() > 1)
    for (int i : chosen) paths.push_back(cards_[i].file.path);
  else
    paths.push_back(cards_[card].file.path);
  Thumb image;
  if (!actions::gDry) readCached(thumbFile(cards_[card].file), image);
  // No click comes of it, and nothing stays pressed or lit under a mouse that is elsewhere.
  pressed_ = {};
  stopClip();
  hideTip();
  actions::freeMouse(hwnd_);
  mouseMove(-1, -1);
  // (Windows answers the mouse until the files are dropped: the cards may change meanwhile.)
  draggingOut_ = true;
  SetTimer(hwnd_, kTimerDrag, kDragFrameMs, nullptr);
  const Pal& p = pal(settings_.dark);
  actions::dragOut(hwnd_, paths, image.width, image.height, image.pixels, p.accent, p.onAccent);
  KillTimer(hwnd_, kTimerDrag);
  draggingOut_ = false;
  dirty_ = true;
}

void Library::mouseUp(float x, float y) {
  barPress_.reset();
  if (settingRelease()) {
    pressed_ = {};
    mouseMove(x, y);
    return;
  }
  if (carry_) {
    // (Letting it go is no click: the tab on show stays.)
    dropCarried(false);
    updateCursor();
    return;
  }
  if (TextField* f = activeField(); f && f->selecting) {
    f->selecting = false;
    return;
  }
  if (scrollDrag_) {
    scrollDrag_.reset();
    pressed_ = {};
    mouseMove(x, y);
    return;
  }
  layout();
  const HotId was = pressed_;
  pressed_ = {};
  // (A photo that went from under the mouse meanwhile is still the one that was pressed.)
  const bool left = pressMoved_ && std::hypot(x - pressX_, y - pressY_) < kDragStart;
  if (was.kind != Hot::None && (left || hitAt(x, y) == was)) activate(was);
  dirty_ = true;
}

void Library::activate(const HotId& id) {
  switch (id.kind) {
    case Hot::Minimize: ShowWindow(hwnd_, SW_MINIMIZE); break;
    case Hot::Maximize:
      // (The hidden test's window stays hidden: it only takes itself for a maximized one.)
      if (actions::gDry) maximized_ = !maximized_;
      else ShowWindow(hwnd_, IsZoomed(hwnd_) ? SW_RESTORE : SW_MAXIMIZE);
      break;
    case Hot::Close: close(); break;
    case Hot::Toggle:
      toggleFolded();
      break;
    case Hot::HideBar:
      toggleHidden();
      break;
    case Hot::Tab:
      pickRow(id.a);
      break;
    case Hot::AddAlbum:
      sound(Cue::Click);
      newAlbum();
      break;
    case Hot::BannerClose:
      error_.clear();
      break;
    case Hot::Help:
      openDialog(DialogKind::Help);
      break;
    case Hot::Settings:
      openSettings();
      break;
    case Hot::SetTab:
    case Hot::SetSwitch:
    case Hot::SetOption:
    case Hot::SetButton:
      settingActivate(id);
      break;
    case Hot::Logo:
      openAbout();
      break;
    case Hot::AboutMute:
      musicOff_ = !musicOff_;
      break;
    case Hot::DialogBackdrop:
    case Hot::DialogClose:
    case Hot::DialogCancel:
      closeDialog();
      break;
    case Hot::DialogOk:
      submitDialog();
      break;
    case Hot::DialogChoice:
      pickPreset(id.a);
      break;
    case Hot::AddFolder:
      addFolder(true);
      break;
    case Hot::Card:
      clickCard(id.a);
      break;
    case Hot::CardAction:
      if (id.b == 0) toggleFavorite(id.a);
      else if (id.b == 1 && id.a < int(cards_.size())) showInFolder(cards_[id.a].file.path);
      else if (id.b == 2) takeOut(id.a);
      break;
    case Hot::Clear:
      asking_ = true;
      askIn_.play(0, 1, 0.35, kSpring);
      break;
    case Hot::AskCancel:
      asking_ = false;
      askIn_.play(0, 1, 0.35, kSpring);
      break;
    case Hot::AskClear:
      asking_ = false;
      store().recents.clear();
      save();
      rebuild(false);
      break;
    case Hot::Sort:
    case Hot::Size:
      openSortMenu(id.kind);
      break;
    case Hot::MenuItem:
      if (auto action = menu_.click(gfx_, id.a, id.b)) {
        KillTimer(hwnd_, kTimerMenu);
        action();
      }
      break;
    default: break;
  }
  dirty_ = true;
}

void Library::pickRow(int row) {
  if (row < 0 || row >= int(barRows_.size())) return;
  if (!(barRows_[row].tab == selected_)) sound(Cue::Click);
  pick(barRows_[row].tab);
}

// Cambiar tamaño's 25, 50 and 75 %: the width they make, at least 1 px.
void Library::pickPreset(int preset) {
  if (preset < 0 || preset >= int(kResizePresets.size())) return;
  dialog_.field.text = std::to_wstring(std::max<UINT>(1, presetWidth(preset)));
  dialog_.field.all();
  dialog_.field.typed = now();
}

UINT Library::presetWidth(int preset) const {
  return UINT(std::lround(dialog_.width * kResizePresets[preset] / 100.0));
}

void Library::clickCard(int card) {
  if (card < 0 || card >= int(cards_.size())) return;
  // With Ctrl it is marked along with others; with Mayús, the run up to it.
  if (pressKeys_) {
    choose(card, (pressKeys_ & MK_SHIFT) != 0);
    return;
  }
  clearChosen();
  if (onOpen) {
    sound(Cue::Click);
    onOpen(cards_[card].file);
  }
}

void Library::addFolder(bool show) {
  sound(Cue::Click);
  const std::wstring path = pickFolder(hwnd_);
  if (path.empty()) return;
  auto& folders = store().folders;
  auto it = std::find_if(folders.begin(), folders.end(), [&](const std::wstring& f) { return sameFile(f, path); });
  // Copied before the list grows, which leaves `it` pointing nowhere.
  const std::wstring folder = it == folders.end() ? path : *it;
  if (it == folders.end()) folders.push_back(path);
  if (!show) {
    changed();
    return;
  }
  save();
  pick({TabKind::Folder, folder});
  followTab();
}

void Library::updateCursor() {
  const Hot k = hot_.kind;
  // A block is held by its name; what is dragged is held over the whole window.
  if ((carry_ && carry_->phase == Carry::Phase::Drag) || k == Hot::BarTitle) {
    actions::pointer(pointerFor(k != Hot::BarTitle || pressed_.kind == Hot::BarTitle ? Pointer::Grab : Pointer::Hand, hwnd_));
    return;
  }
  const bool text = k == Hot::EditField || k == Hot::DialogField;
  // While something is copied or saved (the notice with the spinner), what is under the mouse aside.
  const Pointer p = text                            ? Pointer::Text
                    : pressable(k) || introCovers() ? Pointer::Press
                    : toastBusy_                    ? Pointer::Wait
                                                    : Pointer::Normal;
  actions::pointer(pointerFor(p, hwnd_));
}

void Library::setTip(const Region* r) {
  if (!r) {
    hideTip();
    return;
  }
  if (r->tip == tipText_ && tipShown_) return;
  tipText_ = r->tip;
  tipAnchor_ = r->r;
  // Right after another one it shows at once.
  if (tipShown_ || now() - tipHiddenAt_ < 0.3) {
    tipShown_ = true;
    tipIn_.set(1);
    KillTimer(hwnd_, kTimerTip);
  } else {
    SetTimer(hwnd_, kTimerTip, kTipWaitMs, nullptr);
  }
  dirty_ = true;
}

void Library::hideTip() {
  KillTimer(hwnd_, kTimerTip);
  if (tipShown_) tipHiddenAt_ = now();
  tipShown_ = false;
  tipText_.clear();
  dirty_ = true;
}

// ---------------------------------------------------------------------------------------------
// Frames

// Whether each scroll bar shows: while it scrolls (and a second after), is dragged, or has the
// mouse in its lane.
void Library::syncScrollbars(double t) {
  const bool overLane = hot_.kind == Hot::ScrollLane || hot_.kind == Hot::ScrollThumb;
  const bool grid = overflow_ && (t - scrollAt_ < 1 || scrollTween_.active(t) || overLane ||
                                  pressed_.kind == Hot::ScrollThumb || pressed_.kind == Hot::ScrollLane);
  scrollSeen_.go(grid ? 1 : 0, grid ? 0.15 : 0.4, kEase);
  // The side bar's lane is its last 14 px.
  const float right = 16 + barWidth();
  const bool overBar = mouseX_ >= right - kScrollLane && mouseX_ < right && mouseY_ >= kBodyTop;
  const bool bar = barScrollMax_ > 0 && (t - barScrolledAt_ < 1 || barScroll_.active(t) || overBar ||
                                         hot_.kind == Hot::BarThumb || pressed_.kind == Hot::BarThumb);
  barSeen_.go(bar ? 1 : 0, bar ? 0.15 : 0.4, kEase);
}

bool Library::wantsFrame() {
  if (!visible() || IsIconic(hwnd_)) return false;  // (minimized, nothing is drawn)
  if (gfx_.lost()) return !gfx_.msUntilRestart();
  const double t = now();
  syncScrollbars(t);
  if (dirty_) return true;
  if (scrollSeen_.active(t) || barSeen_.active(t) || (overflow_ && t - scrollAt_ < 1.05) ||
      (barScrollMax_ > 0 && t - barScrolledAt_ < 1.05))
    return true;
  if (scrollTween_.active(t) || indicator_.active(t) || tipIn_.active(t) || askIn_.active(t) || dialog_.in.active(t) ||
      dialog_.at.active(t) || ajustes_.scroll.active(t) || solidIn_.active(t) || clipIn_.active(t))
    return true;
  if (menu_.animating(t)) return true;
  if (intro_.up || (aboutUp(t) && !gCalm) || (waveAt_ > 0 && t - waveAt_ < 0.9)) return true;
  if (logoPress_.active(t) || mutePress_.active(t) || closePress_.active(t)) return true;
  if (barBusy(t) || barScroll_.active(t) || pillIn_.active(t) || brand_.active(t) || toggleSize_.active(t) ||
      flip_.active(t) || tabSize_.active(t) || headX_.active(t) || headSize_.active(t) || emptyX_.active(t))
    return true;
  for (auto& line : lineIn_)
    if (line.active(t)) return true;
  for (auto& [k, m] : barMotion_)
    if (m.shift.active(t) || t - m.bumpAt < 0.42 || t - m.wobbleAt < 0.6 || t - m.leanAt < 0.24) return true;
  if (toastShown_ && toastBusy_ && !gCalm) return true;
  if (TextField* f = activeField()) {
    // The caret blinks (steady for half a second after each change).
    const int phase = int((t - f->typed) / 0.53);
    if (phase != caretPhase_) {
      caretPhase_ = phase;
      return true;
    }
  }
  if (t - swapStart_ < 0.35 || emptyIn_.active(t) || t - nudgeAt_ < 0.3) return true;
  if (windowFade_.active(t) || t - catchAt_ < 0.45 || t - backAt_ < 0.25) return true;
  if (!leaving_.empty()) return true;
  for (auto& [k, tw] : hovers_)
    if (tw.active(t)) return true;
  for (auto& c : cards_) {
    if (!c.risen) return true;
    if (c.hover.active(t) || c.press.active(t) || c.shadow.active(t) || c.actions.active(t) || c.orb.active(t) || c.gx.active(t) ||
        c.pop.active(t) || c.fade.active(t) || c.heart.active(t) || t - c.ring < 0.55)
      return true;
    if (!gCalm && c.ticket && !thumbCache_.count(thumbKey(c.file))) return true;  // the shimmer
  }
  return false;
}

DWORD Library::msUntilWake() {
  if (!visible() || IsIconic(hwnd_)) return INFINITE;
  if (gfx_.lost()) return gfx_.msUntilRestart();
  // The header's waves drift slowly: 30 frames a second is plenty for them. They drift only while
  // Chrono is the window in front: behind another one it wakes just for the logo's clock.
  if (activeField()) return settings_.calm ? 100 : 33;
  return settings_.calm || !front() ? 15000 : 33;
}
