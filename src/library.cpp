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

constexpr float kSectionBar = 21;  // the section's title row
constexpr float kTitle = 34;      // the title bar's strip
constexpr float kHeaderH = 60;    // the header: 11 + the logo's 38 + 11
constexpr float kBodyTop = kTitle + kHeaderH;
constexpr float kColGap = 18, kRowGap = 22;

const wchar_t* kEmptyRecents[] = {
    L"Ehmmm… esto está un toque vacío.",
    L"Fui a la oficina de Bob a ver a Bob. «Hola, Bob».",
    L"Ella es fanática de lo sensual, tiene una foto mía… Bueno, en este caso ninguna. O sos un amargo "
    L"que me caga los chistes, o no tenés amigos. Tranca, yo tampoco.",
    L"Qué situación más incómoda… bueno, nada.",
};

bool sameFile(const std::wstring& a, const std::wstring& b) { return lower(a) == lower(b); }

// Natural order, as Explorer sorts ("foto 2" before "foto 10").
bool natural(const Entry& a, const Entry& b) {
  const int c = StrCmpLogicalW(a.name.c_str(), b.name.c_str());
  return c != 0 ? c < 0 : a.path < b.path;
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
  dialog->SetTitle(L"Agregar carpeta");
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
  solidIn_.set(solid() ? 1 : 0);
  startTime_ = now();
  initBar();

  WNDCLASSEXW wc{sizeof wc};
  wc.style = CS_DBLCLKS;
  wc.lpfnWndProc = proc;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.lpszClassName = kLibraryClass;
  RegisterClassExW(&wc);

  // Where it was left, or 1280 × 860 in the middle of the monitor under the cursor.
  POINT cursor;
  GetCursorPos(&cursor);
  HMONITOR monitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(monitor, &mi);
  UINT dpiX = 96, dpiY = 96;
  GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpiX, &dpiY);
  const float k = dpiX / 96.f;
  const RECT& work = mi.rcWork;
  int w = std::min(int(1280 * k), int(work.right - work.left)), h = std::min(int(860 * k), int(work.bottom - work.top));
  RECT r{work.left + (work.right - work.left - w) / 2, work.top + (work.bottom - work.top - h) / 2, 0, 0};
  r.right = r.left + w;
  r.bottom = r.top + h;
  hwnd_ = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP, kLibraryClass, L"Chrono", WS_OVERLAPPEDWINDOW, r.left, r.top,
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

  gfx_.setDpi(float(GetDpiForWindow(hwnd_)));
  if (!gfx_.init(hwnd_)) return false;
  thumbs_.start(hwnd_);
  shapes_.start(hwnd_);

  std::mt19937 rng{std::random_device{}()};
  emptyRecents_ = kEmptyRecents[rng() % 4];
  // "Al abrir Chrono mostrar", if it is still there.
  if (settings_.startTab == Settings::Start::Favorites) selected_ = {TabKind::Favorites, L""};
  if (settings_.startTab == Settings::Start::Last) selected_ = Tab::parse(store().lastTab);
  if (selected_.kind == TabKind::Album && !store().album(selected_.id)) selected_ = {};
  if (selected_.kind == TabKind::Folder &&
      std::find(store().folders.begin(), store().folders.end(), selected_.id) == store().folders.end())
    selected_ = {};
  if (selected_.kind == TabKind::Folder) folderListing_ = true;
  refresh();
  startIntro();
  SetTimer(hwnd_, kTimerWarm, 2000, nullptr);
  if (offscreen) return true;
  show();
  if (spot.saved && spot.maximized) ShowWindow(hwnd_, SW_MAXIMIZE);
  return true;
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
  dirty_ = true;
  render();
}

void Library::applySettings() {
  const bool dark = settings_.dark;
  const bool before = settings_.cropThumbs;
  settings_ = loadSettings();
  gCalm = settings_.calm;
  // (What is drawn from the theme is kept by its colors, so the other theme's stays for the way back.)
  if (dark != settings_.dark) {
    warm_ = warmWaited_ = 0;
    SetTimer(hwnd_, kTimerWarm, 400, nullptr);
  }
  if (before != settings_.cropThumbs) {
    // The photos whole or cut to one size: they are laid out again where they go, with no move
    // between the two.
    closeMenu();
    focus_ = {};
    keyPath_.clear();
    scrollTo(0, false);
    for (auto& c : cards_) c.placed = false, c.gx.set(0), c.pop.set(1), c.fade.set(1);
    if (mosaic()) {
      readShapes();
      std::vector<Entry> files;
      for (auto& c : cards_) files.push_back(c.file);
      shapes_.want(files);
    }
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

ScreenCard Library::cardFor(const std::wstring& path) {
  ScreenCard out;
  if (!hwnd_ || !visible() || path.empty()) return out;
  layout();
  int at = -1;
  for (size_t i = 0; i < cards_.size(); i++)
    if (samePath(cards_[i].file.path, path)) at = int(i);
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
    int at = -1;
    for (size_t i = 0; i < cards_.size(); i++)
      if (samePath(cards_[i].file.path, back)) at = int(i);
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
  const UINT dpi = GetDpiForWindow(hwnd_);
  if (!IsZoomed(hwnd_)) {
    const int b = GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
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
  if (y < kTitle) {
    // Maximizar is Windows' own button for its snap layouts.
    if (x >= W - 92 && x < W - 46) return HTMAXBUTTON;
    if (x >= W - 138) return HTCLIENT;
    return HTCAPTION;
  }
  return HTCLIENT;
}

LRESULT Library::handle(UINT msg, WPARAM wp, LPARAM lp) {
  // The intro takes every click and the wheel until it leaves; a key skips it and goes on.
  if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) leaveIntro(true);
  if (introCovers() && msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST && msg != WM_MOUSEMOVE) {
    if (msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN || msg == WM_XBUTTONDOWN) leaveIntro(true);
    return 0;
  }
  switch (msg) {
    case WM_NCCALCSIZE:
      if (wp) {
        // The whole window is the page; maximized, it stays inside the monitor.
        if (IsZoomed(hwnd_)) {
          auto& r = reinterpret_cast<NCCALCSIZE_PARAMS*>(lp)->rgrc[0];
          const UINT dpi = GetDpiForWindow(hwnd_);
          const int f = GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
          const int g = GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
          r.left += f;
          r.right -= f;
          r.top += g;
          r.bottom -= g;
        }
        return 0;
      }
      break;
    case WM_NCHITTEST:
      return hitTest(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
    case WM_NCMOUSEMOVE:
      if (wp == HTMAXBUTTON) {
        if (!ncTracking_) {
          TRACKMOUSEEVENT t{sizeof t, TME_LEAVE | TME_NONCLIENT, hwnd_, 0};
          TrackMouseEvent(&t);
          ncTracking_ = true;
        }
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd_, &p);
        mouseMove(p.x / gfx_.scale(), p.y / gfx_.scale());
        return 0;
      }
      if (hot_.kind == Hot::Maximize) mouseMove(-1, -1);
      break;
    case WM_NCMOUSELEAVE:
      ncTracking_ = false;
      if (hot_.kind == Hot::Maximize) mouseMove(-1, -1);
      break;
    case WM_NCLBUTTONDOWN:
      if (wp == HTMAXBUTTON) {
        pressed_ = {Hot::Maximize};
        dirty_ = true;
        return 0;
      }
      break;
    case WM_NCLBUTTONUP:
      if (wp == HTMAXBUTTON) {
        if (pressed_.kind == Hot::Maximize) activate(pressed_);
        pressed_ = {};
        return 0;
      }
      break;
    case WM_GETMINMAXINFO: {
      auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
      const float k = GetDpiForWindow(hwnd_) / 96.f;
      mm->ptMinTrackSize = {LONG(560 * k), LONG(480 * k)};
      return 0;
    }
    case WM_SIZE:
      if (wp != SIZE_MINIMIZED) {
        maximized_ = wp == SIZE_MAXIMIZED;
        gfx_.resize(LOWORD(lp), HIWORD(lp));
        closeMenu();
        dirty_ = true;
        if (IsWindowVisible(hwnd_)) render();  // also while Windows' own resize loop runs
      }
      return 0;
    case WM_DPICHANGED: {
      gfx_.setDpi(float(HIWORD(wp)));
      gfx_.clearCaches();
      assets_.clear();
      const RECT* r = reinterpret_cast<RECT*>(lp);
      SetWindowPos(hwnd_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                   SWP_NOZORDER | SWP_NOACTIVATE);
      dirty_ = true;
      return 0;
    }
    case WM_ENDSESSION:
      if (wp) store().flush();  // (Windows ends Chrono once this returns)
      return 0;
    case WM_SETTINGCHANGE:
    case WM_THEMECHANGED:
      applySettings();
      break;
    case WM_ACTIVATE:
      if (LOWORD(wp) != WA_INACTIVE && listed_) refresh();  // files deleted or moved meanwhile
      if (LOWORD(wp) == WA_INACTIVE) {
        hideTip();
        barPress_.reset();
        dropCarried(true);
      }
      break;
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
      break;
    case WM_MOUSEMOVE: {
      // (The test mode's mouse is not really there: Windows would say at once that it left.)
      if (!tracking_ && !offscreen_) {
        TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, hwnd_, 0};
        TrackMouseEvent(&t);
        tracking_ = true;
      }
      moveKeys_ = wp;
      mouseMove(GET_X_LPARAM(lp) / gfx_.scale(), GET_Y_LPARAM(lp) / gfx_.scale());
      moveKeys_ = 0;
      return 0;
    }
    case WM_MOUSELEAVE:
      tracking_ = false;
      if (!scrollDrag_ && !barPress_ && !carry_) mouseMove(-1, -1);
      return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
      actions::holdMouse(hwnd_);
      const float x = GET_X_LPARAM(lp) / gfx_.scale(), y = GET_Y_LPARAM(lp) / gfx_.scale();
      // A double click in a name selects the word under it.
      TextField* f = activeField();
      if (msg == WM_LBUTTONDBLCLK && f && f->box.contains(x, y)) {
        fieldWord(*f, fieldHit(gfx_, *f, x));
        dirty_ = true;
        return 0;
      }
      mouseDown(x, y, wp);
      return 0;
    }
    case WM_LBUTTONUP:
      mouseUp(GET_X_LPARAM(lp) / gfx_.scale(), GET_Y_LPARAM(lp) / gfx_.scale());
      actions::freeMouse(hwnd_);
      return 0;
    case WM_CAPTURECHANGED:
      ajustes_.held = -1;
      ajustes_.barHeld = false;
      // Something else took the mouse in the middle of a drag: what was dragged goes home.
      barPress_.reset();
      dropCarried(true);
      break;
    case WM_SYSCOMMAND:
      // Letting Alt go after moving something with Alt and the arrows doesn't open the window's menu.
      if ((wp & 0xFFF0) == SC_KEYMENU && lp == 0) return 0;
      break;
    case WM_SYSKEYDOWN:
      if ((wp == VK_UP || wp == VK_DOWN) && dialog_.kind == DialogKind::None && !menu_.isOpen()) {
        layout();
        if (keyMove(GetKeyState(VK_SHIFT) < 0, wp == VK_UP ? -1 : 1)) return 0;
      }
      break;
    case WM_RBUTTONDOWN: {
      if (carry_) return 0;
      const float x = GET_X_LPARAM(lp) / gfx_.scale(), y = GET_Y_LPARAM(lp) / gfx_.scale();
      closeMenu();
      if (dialog_.kind == DialogKind::None && edit_.active && !edit_.field.box.contains(x, y)) commitEdit();
      return 0;
    }
    case WM_RBUTTONUP:
      if (carry_) return 0;
      contextMenu(GET_X_LPARAM(lp) / gfx_.scale(), GET_Y_LPARAM(lp) / gfx_.scale());
      return 0;
    case WM_MOUSEWHEEL: {
      if (dialog_.kind == DialogKind::Help) {
        // Atajos de teclado scrolls inside its card.
        dialog_.scroll = std::max(0.f, std::min(dialog_.content, dialog_.scroll - GET_WHEEL_DELTA_WPARAM(wp) / 120.f * 100));
        dirty_ = true;
        return 0;
      }
      if (dialog_.kind == DialogKind::Settings && ajustes_.held < 0)
        settingScroll(float(ajustes_.scroll.to) - GET_WHEEL_DELTA_WPARAM(wp) / 120.f * 100, true);
      if (dialog_.kind == DialogKind::About) aboutScroll(GET_WHEEL_DELTA_WPARAM(wp) / -120.f * 100);
      if (dialog_.kind != DialogKind::None || carry_) return 0;
      if (menu_.isOpen()) closeMenu();
      hideTip();
      UINT lines = 3;
      SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
      const float step = 100.f * std::max<UINT>(1, std::min<UINT>(lines, 10)) / 3.f;
      // Over the side bar it scrolls the bar, when it outgrows the window.
      POINT at{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      ScreenToClient(hwnd_, &at);
      if (barScrollMax_ > 0 && at.x / gfx_.scale() < 16 + barWidth() && at.y / gfx_.scale() >= kBodyTop) {
        barScrollTo(float(barScroll_.to) - GET_WHEEL_DELTA_WPARAM(wp) / 120.f * step, true);
        return 0;
      }
      scrollTo(float(scrollTween_.to) - GET_WHEEL_DELTA_WPARAM(wp) / 120.f * step, true);
      return 0;
    }
    case WM_KEYDOWN:
      if (carry_) {
        // Escape sends what is dragged home; the other keys wait.
        if (wp == VK_ESCAPE) dropCarried(true);
        return 0;
      }
      if (dialog_.kind != DialogKind::None) {
        // A dialog keeps the keys: Escape closes it, the arrows go among its controls.
        layout();
        dialogKey(wp);
        dirty_ = true;
        return 0;
      }
      if (edit_.active) {
        if (wp == VK_RETURN || wp == VK_DOWN) commitEdit();
        else if (wp == VK_ESCAPE) cancelEdit();
        else fieldKey(edit_.field, wp, hwnd_);
        dirty_ = true;
        return 0;
      }
      if (menu_.isOpen()) {
        std::function<void()> action;
        if (menu_.key(gfx_, wp, action)) {
          if (!menu_.isOpen()) KillTimer(hwnd_, kTimerMenu);
          if (action) action();
          dirty_ = true;
          return 0;
        }
      }
      if (keyDown(wp, (lp & (1 << 30)) != 0)) {
        dirty_ = true;
        return 0;
      }
      if (wp == VK_ESCAPE) {
        if (asking_) {
          asking_ = false, askIn_.set(1), dirty_ = true;
          if (focus_.kind == Hot::AskCancel || focus_.kind == Hot::AskClear) focus_ = {Hot::Clear};
        }
        return 0;
      }
      if (wp == VK_HOME) scrollTo(0, true);
      if (wp == VK_END) scrollTo(maxScroll(), true);
      if (wp == VK_NEXT) scrollTo(float(scrollTween_.to) + contentRect().h * 0.9f, true);
      if (wp == VK_PRIOR) scrollTo(float(scrollTween_.to) - contentRect().h * 0.9f, true);
      return 0;
    case WM_CHAR:
      // In a dialog only its field types, and only while it has the keys.
      if (dialog_.kind != DialogKind::None && dialog_.focus.kind != Hot::DialogField) return 0;
      if (TextField* f = activeField()) {
        if (fieldChar(*f, wchar_t(wp)) && dialog_.kind == DialogKind::Name) dialog_.problem.clear();
        dirty_ = true;
      }
      return 0;
    case WM_TIMER:
      if (wp == kTimerMenu) {
        // The mouse rested on an item: its submenu opens, or another one closes.
        KillTimer(hwnd_, kTimerMenu);
        menu_.settle(gfx_);
        dirty_ = true;
        return 0;
      }
      if (wp == kTimerClip) {
        clipTimer();
        return 0;
      }
      if (wp == kTimerWarm) {
        warmDialogs();
        return 0;
      }
      if (wp == kTimerDrag) {
        // While files are carried out, Windows has the messages: the window goes on drawing from here.
        if (draggingOut_ && visible()) render(false, !wantsFrame());
        return 0;
      }
      if (wp == kTimerToast) {
        KillTimer(hwnd_, kTimerToast);
        toastShown_ = false;
        dirty_ = true;
        return 0;
      }
      if (wp == kTimerTip) {
        KillTimer(hwnd_, kTimerTip);
        if (!tipText_.empty()) {
          tipShown_ = true;
          tipIn_.play(0, 1, 0.2, kSpring);
          dirty_ = true;
        }
      }
      return 0;
    case WM_COPYDATA: {
      ULONG_PTR kind = 0;
      const std::wstring path = copiedPath(lp, kind);
      if (gRequest) gRequest(kind, path);
      return TRUE;
    }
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
    case WM_CLOSE: {
      WINDOWPLACEMENT wpl{sizeof wpl};
      if (GetWindowPlacement(hwnd_, &wpl)) {
        const RECT& r = wpl.rcNormalPosition;
        store().window = {int(r.left), int(r.top), int(r.right - r.left), int(r.bottom - r.top),
                          IsZoomed(hwnd_) != FALSE, true};
      }
      store().lastTab = selected_.key();
      save();
      DestroyWindow(hwnd_);
      return 0;
    }
    case WM_DESTROY:
      clip_.close();
      thumbs_.stop();
      shapes_.stop();
      sounds::stop();
      hwnd_ = nullptr;
      if (onClosed) onClosed();
      return 0;
  }
  return DefWindowProcW(hwnd_, msg, wp, lp);
}

// ---------------------------------------------------------------------------------------------
// Data

void Library::refresh() {
  const uint64_t gen = ++generation_;
  std::set<std::wstring> paths;
  const Store& s = store();
  for (auto& p : s.recents) paths.insert(p);
  for (auto& p : s.favorites) paths.insert(p);
  for (auto& a : s.albums)
    for (auto& p : a.paths) paths.insert(p);
  std::vector<std::wstring> folders = s.folders;
  const std::wstring shown = selected_.kind == TabKind::Folder ? selected_.id : L"";
  HWND hwnd = hwnd_;
  std::thread([gen, paths, folders, shown, hwnd] {
    auto* l = new Listed;
    l->generation = gen;
    for (auto& p : paths) {
      Entry e;
      if (statFile(p, e)) l->files[p] = e;
    }
    for (auto& f : folders) {
      bool ok = false;
      auto files = listFolder(f, ok);
      l->counts[f] = ok ? int(files.size()) : -1;
      // Its newest photo, for its bubble in the new layouts.
      if (f == shown) {
        l->folder = f;
        l->folderOk = ok;
        l->folderFiles = std::move(files);
      }
    }
    if (!PostMessageW(hwnd, WM_APP_LISTED, 0, reinterpret_cast<LPARAM>(l))) delete l;
  }).detach();
}

void Library::onListed(Listed* raw) {
  std::unique_ptr<Listed> l(raw);
  if (l->generation != generation_ || !hwnd_) return;
  files_ = std::move(l->files);
  counts_ = std::move(l->counts);
  if (selected_.kind == TabKind::Folder && l->folder == selected_.id) {
    folderFiles_ = std::move(l->folderFiles);
    folderListed_ = l->folder;
  }
  const bool together = folderListing_;
  folderListing_ = false;
  listed_ = true;
  rebuild(together);
}

std::vector<Entry> Library::filesOf(const Tab& tab) const {
  std::vector<Entry> out;
  auto add = [&](const std::wstring& p) {
    auto it = files_.find(p);
    if (it != files_.end()) out.push_back(it->second);
  };
  const Store& s = store();
  switch (tab.kind) {
    case TabKind::Recent:
      for (auto& p : s.recents) add(p);
      return out;  // visit order, whatever was picked elsewhere
    case TabKind::Favorites:
      for (auto it = s.favorites.rbegin(); it != s.favorites.rend(); ++it) add(*it);
      break;
    case TabKind::Album:
      for (auto& a : s.albums)
        if (a.id == tab.id)
          for (auto it = a.paths.rbegin(); it != a.paths.rend(); ++it) add(*it);
      break;
    case TabKind::Folder:
      if (folderListed_ == tab.id) out = folderFiles_;
      std::stable_sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) {
        return a.modified != b.modified ? a.modified > b.modified : natural(a, b);
      });
      break;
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
  if (order == L"name") return L"Nombre";
  if (order == L"size") return L"Tamaño";
  if (order == L"type") return L"Formato";
  return selected_.kind == TabKind::Folder ? L"Fecha de modificación" : L"Recientes";
}

std::wstring Library::titleOf(const Tab& tab) const {
  switch (tab.kind) {
    case TabKind::Recent: return L"Recientes";
    case TabKind::Favorites: return L"Favoritos";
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
  if (tab.kind == TabKind::Folder) {
    // Its photos from the last visit show at once; the folder is read again.
    folderListing_ = folderListed_ != tab.id;
    refresh();
    if (folderListing_) {
      cards_.clear();
      dirty_ = true;
      return;
    }
  }
  rebuild(true);
}

void Library::rebuild(bool together) {
  std::vector<Entry> next = filesOf(selected_);
  const double t = now();
  std::map<std::wstring, Card> old;
  if (!together)
    for (auto& c : cards_) old.emplace(c.file.path, std::move(c));
  cards_.clear();
  cards_.reserve(next.size());

  // The window's first photos rise one by one, as far down the screen as they reach, at most
  // 60 ms apart and all within 1.1 s.
  const bool rise = (rising_ || introCovers()) && !next.empty();
  layoutGrid();
  const RectF content = contentRect();
  const int rows = std::max(1, int(std::ceil((content.h - titleEnd()) / (cardHeight_ + kRowGap))));
  const int count = std::max(1, rows * cols_);
  const double step = std::min(0.06, 1.1 / count);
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
    if (rise) c.delay = std::min<size_t>(i, count) * step;
    else if (together) c.risen = true;  // the whole grid rises instead
    cards_.push_back(std::move(c));
  }
  if (rise) rising_ = false;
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
  for (auto& c : cards_) wasPlaced.push_back(c.placed);
  layoutGrid();
  glideCards(before, -1e6f, &wasPlaced);
  scrollTo(std::min(scroll_, maxScroll()), false);
  // An empty section's avatar and words come in as a card does.
  const bool empty = cards_.empty();
  if (empty && !wasEmpty_) emptyIn_.play(0, 1, 0.6, kSpring);
  wasEmpty_ = empty;
  around_ = 0;
  restThumbs();
  dirty_ = true;
}

void Library::onThumb(Thumb* raw) {
  std::unique_ptr<Thumb> t(raw);
  if (!hwnd_) return;
  // A rough one comes ahead of the thumbnail itself, which the card goes on waiting for; one that
  // comes after it (asked twice) changes nothing.
  bool reshaped = false;
  if (t->rough) {
    if (thumbCache_.count(t->key)) return;
  } else {
    for (auto& c : cards_)
      if (c.ticket == t->ticket) {
        c.ticket = 0;
        // A drawing's shape is its thumbnail's, and so is that of a video whose header gave none,
        // or another one (a turn written some other way).
        const float shape = t->ok && t->height ? float(t->width) / float(t->height) : 0;
        if (shape > 0 && (c.shape == 0 || std::fabs(c.shape / shape - 1) > 0.03f) && shapes_.learn(c.file, shape)) {
          if (c.shape > 0) logLine("shape: %ls is %.3f by its thumbnail, %.3f by its header", c.file.name.c_str(), shape, c.shape);
          c.shape = shape;
          reshaped = true;
        }
      }
  }
  ThumbImage img;
  img.rough = t->rough;
  if (!t->ok) {
    img.failed = true;
  } else {
    // Its pixels as DIPs at 96 DPI, so its size reads the same at any scale.
    const auto props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96,
        96);
    gfx_.dc()->CreateBitmap(D2D1::SizeU(t->width, t->height), t->pixels.data(), t->width * 4, props, &img.bmp);
    if (!img.bmp) img.failed = true;
    img.w = float(t->width);
    img.h = float(t->height);
  }
  img.duration = t->duration;
  img.used = ++useClock_;
  thumbCache_[t->key] = std::move(img);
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
  // finds them made; a card that waits goes on waiting a screen further.
  const bool up = float(scrollTween_.to) < scroll_ - 0.5f;
  const float top = scroll_ - (up ? 4 : 2) * content.h, bottom = scroll_ + (up ? 3 : 5) * content.h;
  std::vector<int> above, on, below;
  size_t wanted = 0;
  for (int i = 0; i < int(cards_.size()); i++) {
    Card& c = cards_[i];
    const float y = gridTop_ - content.y + c.y;
    const bool close = y + c.h > top && y < bottom;
    if (close) wanted++;
    if (close && !c.ticket) {
      // (One that has only its rough picture waits for its own.)
      auto has = thumbCache_.find(thumbKey(c.file));
      if (has == thumbCache_.end() || has->second.rough) c.ticket = ++tickets_;
    } else if (c.ticket && (y + c.h < top - content.h || y > bottom + content.h)) {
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
  int first = 0;
  for (int i = 0; i < int(cards_.size()); i++)
    if (gridTop_ - content.y + cards_[i].y + cards_[i].h > scroll_) {
      first = i;
      break;
    }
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
  layoutGrid();
  scrollTo(std::min(scroll_, maxScroll()), false);
  dirty_ = true;
}

void Library::toggleFavorite(int i) {
  if (i < 0 || i >= int(cards_.size())) return;
  Card& c = cards_[i];
  const bool on = !store().favorite(c.file.path);
  store().setFavorite(c.file.path, on);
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
  Store& s = store();
  for (auto& path : paths) {
    if (selected_.kind == TabKind::Recent)
      s.recents.erase(std::remove(s.recents.begin(), s.recents.end(), path), s.recents.end());
    else if (selected_.kind == TabKind::Album)
      if (Album* a = s.album(selected_.id)) a->paths.erase(std::remove(a->paths.begin(), a->paths.end(), path), a->paths.end());
  }
  save();
  if (selected_.kind != TabKind::Favorites) sound(Cue::Remove);  // (there the heart has its own)
  // Each swells and shrinks to nothing, then the rest move into its place.
  for (auto& path : paths)
    for (size_t i = 0; i < cards_.size(); i++) {
      if (cards_[i].file.path != path) continue;
      Card c = std::move(cards_[i]);
      cards_.erase(cards_.begin() + i);
      c.ticket = 0;
      c.chosen = 0;
      if (!gCalm) {
        c.leaving = true;
        c.leave.play(0, 1, 0.26, kLinear);
        leaving_.push_back(std::move(c));
      }
      break;
    }
  hoverCard_ = -1;
  hot_ = {};
  rebuild(false);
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
  if (mosaic()) {
    layoutMosaic();
    return;
  }
  const RectF content = contentRect();
  const std::wstring& size = store().thumbs;
  const float w0 = (size == L"small" ? 140.f : size == L"large" ? 240.f : 180.f) * (slim() ? 0.78f : 1);
  cardHeight_ = (size == L"small" ? 160.f : size == L"large" ? 272.f : 206.f) * (slim() ? 0.825f : 1);
  auto columns = [&](float avail) {
    cols_ = std::max(1, int((avail + kColGap) / (w0 + kColGap)));
    colWidth_ = (avail - (cols_ - 1) * kColGap) / cols_;
    const int rows = int((cards_.size() + cols_ - 1) / cols_);
    gridHeight_ = rows ? rows * cardHeight_ + (rows - 1) * kRowGap : 0;
  };
  const float avail = content.w - padLeft() - padRight();
  columns(avail);
  overflow_ = titleEnd() + (error_.empty() ? 0 : bannerHeight() + 20) + gridHeight_ + padBottom() > content.h;
  if (overflow_) columns(avail - 14);  // the scroll bar takes its lane
  bannerH_ = bannerHeight();
  gridTop_ = content.y + titleEnd() + (bannerH_ > 0 ? bannerH_ + 20 : 0);
  for (size_t i = 0; i < cards_.size(); i++) {
    Card& c = cards_[i];
    c.x = (i % cols_) * (colWidth_ + kColGap);
    c.y = (i / cols_) * (cardHeight_ + kRowGap);
    c.w = colWidth_;
    c.h = cardHeight_;
    c.placed = true;
  }
}

float Library::contentHeight() const {
  if (cards_.empty()) return contentRect().h;
  return titleEnd() + (bannerH_ > 0 ? bannerH_ + 20 : 0) + gridHeight_ + padBottom();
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

void Library::layoutBar() {
  barTitles_.clear();
  barRows_.clear();
  barBlocks_.clear();
  if (barHidden_) {
    barScrollMax_ = 0;
    return;
  }
  const bool folded = barWidth() < 100;
  if (folded && edit_.active) edit_ = {};  // the window narrowed while a name was typed
  const float x = folded ? 22.f : 24.f, w = folded ? 40.f : 208.f;
  float y = kBodyTop + 12;
  const Store& s = store();
  bool first = true;
  for (auto& block : s.blocks) {
    if (!first) y += 10;
    first = false;
    const float blockTop = y;
    const int at = int(barBlocks_.size());
    auto title = [&](const wchar_t* text) {
      barTitles_.push_back({text, {x + 10, y + 4, w - 20, 15}});
      y += 4 + 15 + 6;
    };
    auto row = [&](HotId id, const char* icon, const std::wstring& label, const std::wstring& count, Tab tab = {}) {
      barRows_.push_back({id, icon, label, count, tab, {x, y, w, 32}, at});
      y += 32;
    };
    auto countOf = [](int n) { return n > 0 ? std::to_wstring(n) : std::wstring(); };
    // "Nuevo álbum" and "Agregar carpeta" are a small + on their block's name, for a cleaner bar:
    // at its right end, or in its middle folded. It comes first among the block's rows, as it
    // shows, so the keys reach it before the tabs under it.
    auto plus = [&](Hot kind, const wchar_t* label) {
      BarTitle& t = barTitles_.back();
      t.plus = true;
      const float cy = t.r.cy();
      const RectF r = folded ? RectF{x + 8, cy - 12, 24, 24} : RectF{x + w - 4 - 24, cy - 12, 24, 24};
      barRows_.push_back({{kind}, "plus", label, L"", {}, r, at});
    };
    if (block == L"albums") {
      title(L"Álbumes");
      plus(Hot::AddAlbum, L"Nuevo álbum");
      for (size_t i = 0; i < s.albums.size(); i++) {
        if (i) y += 2;
        int n = 0;
        for (auto& p : s.albums[i].paths) n += files_.count(p) ? 1 : 0;
        if (edit_.active && edit_.id == s.albums[i].id) row({Hot::EditField}, "images", L"", L"");
        else
          row({Hot::Tab, int(barRows_.size())}, "images", s.albums[i].name, countOf(n),
              {TabKind::Album, s.albums[i].id});
      }
      // The new album's name is typed in a row of its own, where it will be.
      if (edit_.active && edit_.id.empty()) {
        if (!s.albums.empty()) y += 2;
        row({Hot::EditField}, "images", L"", L"");
      }
    } else if (block == L"folders") {
      title(L"Carpetas");
      plus(Hot::AddFolder, L"Agregar carpeta");
      for (size_t i = 0; i < s.folders.size(); i++) {
        if (i) y += 2;
        auto it = counts_.find(s.folders[i]);
        row({Hot::Tab, int(barRows_.size())}, "folder", nameOf(s.folders[i]),
            it != counts_.end() ? countOf(it->second) : L"", {TabKind::Folder, s.folders[i]});
      }
    } else {
      title(L"Biblioteca");
      bool firstTab = true;
      for (auto& sec : s.sections) {
        if (!firstTab) y += 2;
        firstTab = false;
        int n = 0;
        if (sec == L"recent") {
          for (auto& p : s.recents) n += files_.count(p) ? 1 : 0;
          row({Hot::Tab, int(barRows_.size())}, "clock", L"Recientes", countOf(n), {TabKind::Recent});
        } else {
          for (auto& p : s.favorites) n += files_.count(p) ? 1 : 0;
          row({Hot::Tab, int(barRows_.size())}, "heart", L"Favoritos", countOf(n), {TabKind::Favorites});
        }
      }
    }
    barBlocks_.push_back({block, {x, blockTop, w, y - blockTop}});
  }
  // It scrolls when it outgrows the window, "Esconder barra" at its foot with the rest; the wide
  // one gives the scroll bar its lane.
  const float end = gfx_.heightDip() - 16;
  foot_ = {x, std::max(end - 8 - 32, y + 10), w, 32};
  barScrollMax_ = std::max(0.f, foot_.bottom() + 8 - end);
  if (barScroll_.to > barScrollMax_) barScroll_.set(barScrollMax_);
  const float scrolled = std::min(barScrollMax_, float(barScroll_.value()));
  if (barScrollMax_ > 0) {
    auto place = [&](RectF& r) {
      r.y -= scrolled;
      if (!folded) r.w -= 14;
    };
    for (auto& r : barRows_) {
      // (a + keeps its size, moved off the scroll bar's lane)
      if (r.r.w < 30 && !folded) r.r.x -= 14, r.r.w += 14;
      place(r.r);
    }
    for (auto& r : barTitles_) place(r.r);
    for (auto& r : barBlocks_) place(r.r);
    place(foot_);
  }
  for (size_t i = 0; i < barRows_.size(); i++) {
    if (barRows_[i].id.kind == Hot::Tab) barRows_[i].id.a = int(i);
    // The name typed in its row: a field after the icon (`.nav-edit input`).
    if (barRows_[i].id.kind == Hot::EditField) {
      const RectF& r = barRows_[i].r;
      edit_.field.box = {r.x + 10 + 16 + 10, r.y + 3, r.w - 36 - 4, 26};
    }
  }
  // One highlight for the whole bar, sliding between tabs.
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

void Library::layout() {
  layoutBar();
  layoutGrid();
  const float t = float(now());
  (void)t;
  scroll_ = std::min(float(scrollTween_.value()), maxScroll());
  requestThumbs();

  // What the mouse can reach, from the bottom up (the last one found wins).
  regions_.clear();
  const float W = gfx_.widthDip();
  const RectF content = contentRect();
  const float sy = content.y + padTop() - scroll_;  // the section's title row
  // The grid's cards and their bubbles, inside the content's box.
  auto inside = [&](RectF r) {
    const float y0 = std::max(r.y, content.y), y1 = std::min(r.bottom(), content.bottom());
    return RectF{r.x, y0, r.w, std::max(0.f, y1 - y0)};
  };
  const float gx = content.x + padLeft();
  for (size_t i = 0; i < cards_.size(); i++) {
    const Card& c = cards_[i];
    const RectF r{gx + c.x, gridTop_ - scroll_ + c.y, c.w, c.h};
    if (r.bottom() < content.y || r.y > content.bottom()) continue;
    regions_.push_back({{Hot::Card, int(i)}, inside(r), L""});
    // Its buttons: the heart, Mostrar en la carpeta, and Quitar (Recientes and albums).
    const bool shown = (hoverCard_ == int(i) && !keysLead_) ||
                       (c.file.path == keyPath_ && keyMode_ != KeyMode::On && focus_.kind != Hot::None);
    const bool favorite = store().favorite(c.file.path);
    const int count = selected_.kind == TabKind::Recent || selected_.kind == TabKind::Album ? 3 : 2;
    for (int b = 0; b < count; b++) {
      if (!shown && !(b == 0 && favorite)) continue;
      const RectF br{r.right() - 10 - 34, r.y + 10 + b * 41.f, 34, 34};
      std::wstring tip = b == 0   ? (favorite ? L"Quitar de favoritos" : L"Guardar en favoritos")
                         : b == 1 ? L"Mostrar en la carpeta · " + nameOf(folderOf(c.file.path))
                                  : (selected_.kind == TabKind::Album ? L"Quitar del álbum" : L"Quitar de Recientes");
      regions_.push_back({{Hot::CardAction, int(i), b}, inside(br), tip});
    }
  }
  // The section's links.
  const float right = content.right() - padRight() - (overflow_ ? 14 : 0);
  float rx = right;
  if (!cards_.empty() && listed_ && !folderListing_) {
    const std::wstring label = store().thumbs == L"small" ? L"Chicas" : store().thumbs == L"large" ? L"Grandes" : L"Medianas";
    const float w = 9 + 14 + 6 + gfx_.textWidth(label, 12, Weight::Semibold) + 6 + 14 + 8;
    regions_.push_back({{Hot::Size}, inside({rx - w, sy - 2.5f, w, 26}), L""});
    rx -= w + 16;
  }
  if (sortable()) {
    const std::wstring order = orderOf(selected_);
    const std::wstring label = orderName(order);
    const float w = 9 + 14 + 6 + gfx_.textWidth(label, 12, Weight::Semibold) + 6 + 14 + 8;
    regions_.push_back({{Hot::Sort}, inside({rx - w, sy - 2.5f, w, 26}), L""});
  } else if (selected_.kind == TabKind::Recent && !cards_.empty()) {
    if (asking_) {
      const float borrar = 12 * 2 + gfx_.textWidth(L"Borrar", 12, Weight::Semibold) + 2;
      const float cancelar = 12 * 2 + gfx_.textWidth(L"Cancelar", 12, Weight::Semibold) + 2;
      regions_.push_back({{Hot::AskClear}, inside({rx - borrar, sy - 3.5f, borrar, 28}), L""});
      regions_.push_back({{Hot::AskCancel}, inside({rx - borrar - 8 - cancelar, sy - 3.5f, cancelar, 28}), L""});
    } else {
      const float w = 18 + gfx_.textWidth(L"Borrar historial", 12, Weight::Semibold);
      regions_.push_back({{Hot::Clear}, inside({rx - w, sy - 2.5f, w, 26}), L""});
    }
  }
  // The scroll bar.
  if (overflow_) {
    const RectF lane{content.right() - 14, content.y, 14, content.h};
    regions_.push_back({{Hot::ScrollLane}, lane, L""});
    const float len = std::max(24.f, content.h * content.h / contentHeight());
    const float y = content.y + (content.h - len) * (maxScroll() > 0 ? scroll_ / maxScroll() : 0);
    regions_.push_back({{Hot::ScrollThumb}, {lane.x, y, 14, len}, L""});
  }
  // The side bar.
  if (!barHidden_) {
    const bool folded = barWidth() < 100;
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
    regions_.push_back({{Hot::HideBar}, shown(foot_), folded ? L"Esconder barra" : L""});
    if (barScrollMax_ > 0 && !folded) {
      const float h = end - kBodyTop, len = std::max(24.f, h * h / (h + barScrollMax_));
      const float at = (h - len) * std::min(1.f, float(barScroll_.value()) / barScrollMax_);
      regions_.push_back({{Hot::BarThumb}, {16 + barWidth() - 14, kBodyTop + at, 14, len}, L""});
    }
  }
  // The header: «», the tab that brings a hidden bar back, and Ajustes and Atajos de teclado at its
  // right end.
  if (!store().navHidden && !slim())
    regions_.push_back({{Hot::Toggle}, {33, kTitle + 14, 32, 32},
                        store().navFolded ? L"Expandir la barra" : L"Contraer la barra"});
  // (What the tab takes clicks on reaches a little past it.)
  if (barHidden_) regions_.push_back({{Hot::HideBar}, {26, kBodyTop - 8, 54, 26}, L"Mostrar la barra"});
  regions_.push_back({{Hot::Logo}, logoBox(), L"Acerca de Chrono"});
  regions_.push_back({{Hot::Settings}, settingsButton(), L"Ajustes"});
  regions_.push_back({{Hot::Help}, helpButton(), L"Atajos de teclado"});
  // The title bar's buttons.
  regions_.push_back({{Hot::Minimize}, {W - 138, 0, 46, kTitle}, L"Minimizar"});
  regions_.push_back({{Hot::Maximize}, {W - 92, 0, 46, kTitle}, maximized_ ? L"Restaurar" : L"Maximizar"});
  regions_.push_back({{Hot::Close}, {W - 46, 0, 46, kTitle}, L"Cerrar"});
  // The error banner's close button (it stays at the top while the photos scroll).
  if (bannerH_ > 0) {
    const RectF b = bannerRect();
    regions_.push_back({{Hot::BannerClose}, {b.right() - 1 - 14 - 16, b.y + b.h / 2 - 8, 16, 16}, L"Cerrar aviso"});
  }
  if (edit_.active) regions_.push_back({{Hot::EditField}, edit_.field.box, L""});
  // A dialog takes every click: what is outside it only closes it.
  if (dialog_.kind != DialogKind::None) {
    layoutDialog();
    const RectF& d = dialog_.r;
    regions_.push_back({{Hot::DialogBackdrop}, {0, 0, W, gfx_.heightDip()}, L""});
    regions_.push_back({{Hot::None}, d, L""});
    if (dialog_.kind == DialogKind::Settings) {
      settingRegions();
      return;
    }
    if (dialog_.kind == DialogKind::About) {
      if (about_.scroll >= 44) return;  // (its buttons scroll with the rest)
      if (!settings_.muteSounds)
        regions_.push_back({{Hot::AboutMute}, aboutMute(), musicOff_ ? L"Activar la música" : L"Silenciar la música"});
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
    const float cancelW = std::ceil(16 * 2 + gfx_.textWidth(L"Cancelar", 12, Weight::Semibold) + 2);
    const float by = d.bottom() - 30 - 34;
    regions_.push_back({{Hot::DialogOk}, {d.right() - 30 - okW, by, okW, 34}, L""});
    regions_.push_back({{Hot::DialogCancel}, {d.right() - 30 - okW - 8 - cancelW, by, cancelW, 34}, L""});
  }
}

RectF Library::helpButton() const {
  // .header-actions: at the header's right end, inside its 13 px of padding.
  return {gfx_.widthDip() - 16 - 13 - 32, kTitle + 14, 32, 32};
}

RectF Library::settingsButton() const {
  const RectF help = helpButton();
  return {help.x - 8 - 32, help.y, 32, 32};
}

RectF Library::bannerRect() const {
  // Under the title row, `position: sticky` at the top of the scrolling content.
  const RectF content = contentRect();
  const float x = content.x + padLeft();
  const float w = content.w - padLeft() - padRight() - (overflow_ ? 14 : 0);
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

void Library::mouseMove(float x, float y) {
  // Events at the pointer's last spot (a scroll, the grid moving under it) are not a move.
  const bool moved = x != mouseX_ || y != mouseY_;
  mouseX_ = x;
  mouseY_ = y;
  if (settingDrag(x, y)) return;
  if (TextField* f = activeField(); f && f->selecting) {
    f->caret = fieldHit(gfx_, *f, x);
    f->typed = now();
    dirty_ = true;
    return;
  }
  if (carry_) {
    // What is dragged follows it (tickBar); nothing else lights up meanwhile.
    carry_->x = x;
    carry_->y = y;
    updateCursor();
    dirty_ = true;
    return;
  }
  if (barPress_ && std::hypot(x - barPress_->x, y - barPress_->y) >= 5) {
    lift(x, y);
    updateCursor();
    return;
  }
  // A photo or a video pressed and moved 5 px is carried out of the window (a click stays a click).
  if (pressed_.kind == Hot::Card && x >= 0 && std::hypot(x - pressX_, y - pressY_) >= 5 && dialog_.kind == DialogKind::None &&
      !menu_.isOpen() && (moveKeys_ & MK_LBUTTON)) {
    dragOut(pressed_.a);
    return;
  }
  if (scrollDrag_ && scrollDrag_->bar) {
    const float h = gfx_.heightDip() - 16 - kBodyTop, len = std::max(24.f, h * h / (h + barScrollMax_));
    barScrollTo(scrollDrag_->startScroll + (y - scrollDrag_->startY) * barScrollMax_ / std::max(1.f, h - len), false);
    barScrolledAt_ = now();
    return;
  }
  if (scrollDrag_) {
    const RectF content = contentRect();
    const float len = std::max(24.f, content.h * content.h / contentHeight());
    const float k = maxScroll() / std::max(1.f, content.h - len);
    scrollTo(scrollDrag_->startScroll + (y - scrollDrag_->startY) * k, false);
    scrollAt_ = now();
    return;
  }
  if (introCovers()) {
    hot_ = {};
    hoverCard_ = -1;
    updateCursor();
    return;
  }
  layout();
  // The photo the mouse was on, as they are laid out now: one that passed under a still pointer is
  // not one it moved onto.
  const HotId left = pointerX_ < 0 ? HotId{} : hitAt(pointerX_, pointerY_);
  if (x >= 0) pointerX_ = x, pointerY_ = y;
  const HotId id = x < 0 ? HotId{} : hitAt(x, y);
  // The card under the mouse: the one it is on, or the one whose button it is on.
  const int card = id.kind == Hot::Card || id.kind == Hot::CardAction ? id.a : -1;
  if (card != hoverCard_) {
    hoverCard_ = card;
    layout();
  }
  // (Windows also makes mouse events out of a finger's or a pen's, with this mark.)
  const bool finger = (GetMessageExtraInfo() & 0xFFFFFF00) == 0xFF515700;
  if (moved && card >= 0 && !finger && !((left.kind == Hot::Card || left.kind == Hot::CardAction) && left.a == card))
    sound(Cue::Hover);
  const HotId now = x < 0 ? HotId{} : hitAt(x, y);
  if (moved && x >= 0 && dialog_.kind == DialogKind::None && !menu_.isOpen()) {
    // The mouse takes the grid back; what it touches is where the next arrow starts. A photo the
    // keys only stand on stops standing there once it touches another photo or control.
    keysLead_ = false;
    const Hot k = now.kind;
    const bool reached = k == Hot::Toggle || k == Hot::Logo || k == Hot::Settings || k == Hot::Help || k == Hot::Tab || k == Hot::AddAlbum ||
                         k == Hot::AddFolder || k == Hot::HideBar || k == Hot::Clear || k == Hot::AskCancel ||
                         k == Hot::AskClear || k == Hot::Sort || k == Hot::Size || k == Hot::BannerClose;
    const std::wstring path = card >= 0 ? cards_[card].file.path : L"";
    if (!path.empty()) touchedPath_ = path, touched_ = {};
    else if (reached) touched_ = now, touchedPath_.clear();
    const bool picked = !keyPath_.empty() && keyMode_ != KeyMode::On;
    const bool same = !path.empty() ? path == keyPath_ : now == focus_;
    if ((!path.empty() || reached) && !picked && !same) letGo();
  }
  if (now != hot_ && menu_.isOpen()) {
    KillTimer(hwnd_, kTimerMenu);
    if (now.kind == Hot::MenuItem)
      if (const UINT wait = menu_.rest(now.a, now.b)) SetTimer(hwnd_, kTimerMenu, wait, nullptr);
  }
  if (now != hot_) {
    hot_ = now;
    const Region* region = nullptr;
    for (auto& r : regions_)
      if (r.id == now) region = &r;
    setTip(region && !region->tip.empty() ? region : nullptr);
    dirty_ = true;
  }
  updateCursor();
}

void Library::mouseDown(float x, float y, WPARAM keys) {
  if (carry_) return;
  pressKeys_ = keys & (MK_CONTROL | MK_SHIFT);
  layout();
  // A click leaves the keys' look: a picked photo keeps it only for a click on itself or its
  // buttons, and a control the keys were on lets it go.
  {
    const HotId at = hitAt(x, y);
    if (dialog_.kind != DialogKind::None) {
      dialog_.keys = false;
      if (at.kind == Hot::DialogField) dialog_.focus = at;
      if (settingPress(x, y)) return;
    } else if (!menu_.isOpen()) {
      const int k = keyedCard();
      const bool own = k >= 0 && (at.kind == Hot::Card || at.kind == Hot::CardAction) && at.a == k;
      if (!own) letGo();
      keysLead_ = false;
    }
  }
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
    const float len = std::max(24.f, content.h * content.h / contentHeight());
    const float thumbY = content.y + (content.h - len) * (maxScroll() > 0 ? scroll_ / maxScroll() : 0);
    scrollTo(scroll_ + (y < thumbY ? -1 : 1) * content.h * 0.9f, true);
  }
  dirty_ = true;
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
  if (!actions::gDry) readCached(cachePath(thumbKey(cards_[card].file), kCacheType), image);
  // No click comes of it, and nothing stays pressed or lit under a mouse that is elsewhere.
  pressed_ = {};
  stopClip();
  hideTip();
  actions::freeMouse(hwnd_);
  mouseMove(-1, -1);
  // (Windows answers the mouse until the files are dropped: the cards may change meanwhile.)
  draggingOut_ = true;
  SetTimer(hwnd_, kTimerDrag, 33, nullptr);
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
  if (was.kind != Hot::None && hitAt(x, y) == was) activate(was);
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
      if (id.a >= 0 && id.a < int(barRows_.size())) {
        if (!(barRows_[id.a].tab == selected_)) sound(Cue::Click);
        pick(barRows_[id.a].tab);
      }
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
    case Hot::DialogChoice: {
      static const int presets[3] = {25, 50, 75};
      if (id.a >= 0 && id.a < 3) {
        dialog_.field.text = std::to_wstring(std::max<UINT>(1, UINT(std::lround(dialog_.width * presets[id.a] / 100.0))));
        dialog_.field.all();
        dialog_.field.typed = now();
      }
      break;
    }
    case Hot::AddFolder:
      addFolder(true);
      break;
    case Hot::Card:
      if (id.a >= 0 && id.a < int(cards_.size())) {
        // With Ctrl it is marked along with others; with Mayús, the run up to it.
        if (pressKeys_) {
          choose(id.a, (pressKeys_ & MK_SHIFT) != 0);
          break;
        }
        clearChosen();
        if (onOpen) {
          sound(Cue::Click);
          onOpen(cards_[id.a].file);
        }
      }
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
}

void Library::updateCursor() {
  const Hot k = hot_.kind;
  // A block is held by its name; what is dragged is held over the whole window.
  if ((carry_ && carry_->phase == Carry::Phase::Drag) || k == Hot::BarTitle) {
    actions::pointer(pointerFor(k != Hot::BarTitle || pressed_.kind == Hot::BarTitle ? Pointer::Grab : Pointer::Hand, hwnd_));
    return;
  }
  const bool hand = k == Hot::Card || k == Hot::CardAction || k == Hot::Tab || k == Hot::AddAlbum ||
                    k == Hot::AddFolder || k == Hot::HideBar || k == Hot::Toggle || k == Hot::Clear ||
                    k == Hot::AskCancel || k == Hot::AskClear || k == Hot::Sort || k == Hot::Size ||
                    k == Hot::MenuItem || k == Hot::Minimize || k == Hot::Maximize || k == Hot::Close ||
                    k == Hot::BannerClose || k == Hot::DialogClose || k == Hot::DialogChoice || k == Hot::Help || k == Hot::Settings ||
                    k == Hot::Logo || k == Hot::AboutMute ||
                    k == Hot::SetTab || k == Hot::SetSwitch || k == Hot::SetOption || k == Hot::SetSlider || k == Hot::SetButton || k == Hot::DialogCancel || k == Hot::DialogOk;
  const bool text = k == Hot::EditField || k == Hot::DialogField;
  // While something is copied or saved (the notice with the spinner), what is under the mouse aside.
  const Pointer p = text ? Pointer::Text : hand || introCovers() ? Pointer::Press : toastBusy_ ? Pointer::Wait : Pointer::Normal;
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
    SetTimer(hwnd_, kTimerTip, 450, nullptr);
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
  const bool overBar = mouseX_ >= right - 14 && mouseX_ < right && mouseY_ >= kBodyTop;
  const bool bar = barScrollMax_ > 0 && (t - barScrolledAt_ < 1 || barScroll_.active(t) || overBar ||
                                         hot_.kind == Hot::BarThumb || pressed_.kind == Hot::BarThumb);
  barSeen_.go(bar ? 1 : 0, bar ? 0.15 : 0.4, kEase);
}

bool Library::wantsFrame() {
  if (!visible() || IsIconic(hwnd_)) return false;  // (minimized, nothing is drawn)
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
  if (!listed_ || folderListing_) return true;  // the spinner turns
  for (auto& [k, tw] : hovers_)
    if (tw.active(t)) return true;
  for (auto& c : cards_) {
    if (!c.risen) return true;
    if (c.hover.active(t) || c.press.active(t) || c.shadow.active(t) || c.actions.active(t) || c.orb.active(t) || c.gx.active(t) ||
        c.pop.active(t) || c.fade.active(t) || c.heart.active(t) || t - c.ring < 0.55)
      return true;
    if (c.ticket && !thumbCache_.count(thumbKey(c.file))) return true;  // the shimmer
  }
  return false;
}

DWORD Library::msUntilWake() {
  if (!visible() || IsIconic(hwnd_)) return INFINITE;
  // The header's waves drift slowly: 30 frames a second is plenty for them. They drift only while
  // Chrono is the window in front: behind another one it wakes just for the logo's clock.
  if (activeField()) return settings_.calm ? 100 : 33;
  return settings_.calm || !front() ? 15000 : 33;
}
