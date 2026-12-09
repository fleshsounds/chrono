// Chrono 2: entry point. One process at a time: a photo opened while Chrono is already running
// goes to its viewer (as in Picasa and Chrono 1, the viewer is reused), and one screen at a time:
// the library hides while a photo is open and comes back when the viewer closes.
#include "actions.h"
#include "cursors.h"
#include "library_look.h"
#include "library.h"
#include "sounds.h"
#include "store.h"
#include "viewer.h"

#include <shellapi.h>
#include <shobjidl.h>

namespace {

std::wstring fullPath(const std::wstring& p) {
  wchar_t buf[32768];
  const DWORD n = GetFullPathNameW(p.c_str(), 32768, buf, nullptr);
  return n && n < 32768 ? std::wstring(buf, n) : p;
}

// Hands the path (or, with none, the library) to the Chrono already running; false when there is
// none.
bool forward(const std::wstring& path) {
  for (int tries = 0; tries < 100; tries++) {  // the first one may still be making its window
    HWND other = FindWindowW(kViewerClass, nullptr);
    if (!other) other = FindWindowW(kLibraryClass, nullptr);
    if (other) {
      DWORD pid = 0;
      GetWindowThreadProcessId(other, &pid);
      AllowSetForegroundWindow(pid);
      COPYDATASTRUCT cd{path.empty() ? kShowLibrary : kOpenPhoto, DWORD((path.size() + 1) * sizeof(wchar_t)),
                        (void*)path.c_str()};
      DWORD_PTR result = 0;
      SendMessageTimeoutW(other, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&cd), SMTO_ABORTIFHUNG, 5000,
                          &result);
      return true;
    }
    Sleep(50);
  }
  return false;
}

}  // namespace

// Test mode, which shows nothing on screen and takes neither the mouse nor the keyboard:
//   Chrono.exe --shot <out.png> [--keys i,right,...] [--at <ms>] <photo>
// opens the photo in a hidden viewer, sends it the keys, and saves the frame at <ms> (1500). Besides
// keys: click@x@y, rclick@x@y, move@x@y (physical pixels), type@text, back, ctrl@s, ctrlshift@s, media@14,
// close (Alt+F4's), open@<path> (a photo opened into the viewer), lost (the graphics card reset) and
// wait (nothing, for 150 ms).
// CHRONO2_BENCH for the viewer: the photo is zoomed, dragged and changed as fast as a hand does, at 60
// frames a second, and the log gets how long each frame takes, from its messages to the graphics card.
void benchViewer(Viewer& viewer) {
  Gfx::unpaced = true;
  ULONG64 a0 = 0, a1 = 0;
  QueryThreadCycleTime(GetCurrentThread(), &a0);
  for (const double from = now(); now() - from < 0.05;) {}
  QueryThreadCycleTime(GetCurrentThread(), &a1);
  const double cyclesPerMs = double(a1 - a0) / 50;
  RECT r;
  GetClientRect(viewer.hwnd(), &r);
  const int cx = r.right / 2, cy = r.bottom / 2;
  auto send = [&](UINT m, WPARAM w, int x, int y) { SendMessageW(viewer.hwnd(), m, w, MAKELPARAM(x, y)); };
  auto wheel = [&](int n) {
    POINT p{cx + 100, cy - 60};
    ClientToScreen(viewer.hwnd(), &p);
    send(WM_MOUSEWHEEL, WPARAM(MAKEWPARAM(0, short(120 * n))), p.x, p.y);
  };
  auto run = [&](const char* name, int frames, const std::function<void(int)>& input) {
    std::vector<double> took, messages;
    std::string slow;
    double next = now(), was = viewer.zoomNow();
    std::vector<double> steps;
    int blank = 0, soft = 0;
    for (int i = 0; i < frames && IsWindow(viewer.hwnd()); i++) {
      const double start = now();
      ULONG64 c0 = 0, c1 = 0;
      QueryThreadCycleTime(GetCurrentThread(), &c0);
      MSG msg;
      while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
      }
      if (input) input(i);
      const double mid = now();
      viewer.render();
      blank += viewer.waitingNow();
      soft += viewer.previewNow();
      const double cpu = now(), zoom = viewer.zoomNow();
      QueryThreadCycleTime(GetCurrentThread(), &c1);
      const double worked = double(c1 - c0) / cyclesPerMs;
      if (zoom != was) steps.push_back(0);
      else if (viewer.movingNow()) steps.push_back(1);
      was = zoom;
      viewer.finish();
      const double ms = (now() - start) * 1000;
      took.push_back(ms);
      if (ms > 1000. / 60) {
        char b[160];
        sprintf_s(b, " %d:%.0f(%.0f+%.0f+%.0f, worked %.0f)", i, ms, (mid - start) * 1000, (cpu - mid) * 1000, (now() - cpu) * 1000, worked);
        if (slow.size() < 700) slow += b;
      }
      next = std::max(next + 1. / 60, now());
      while (now() < next) Sleep(0);
    }
    const size_t late = std::count_if(took.begin(), took.end(), [](double v) { return v > 1000. / 60; });
    const size_t late144 = std::count_if(took.begin(), took.end(), [](double v) { return v > 1000. / 144; });
    std::sort(took.begin(), took.end());
    const size_t n = took.size();
    if (blank || soft) logLine("viewer %s: %d of %zu frames with no photo to show, %d with its light copy", name, blank, n, soft);
    if (std::string(name) == "zoom") logLine("viewer zoom: %d of %zu frames stood still", int(std::count(steps.begin(), steps.end(), 1.)), steps.size());
    logLine("viewer %-10s %4zu frames: middle %.2f ms, 95 %% %.2f, 99 %% %.2f, most %.1f; over 16.7 ms: %zu, over 6.9 ms: %zu |%s", name, n, took[n / 2],
            took[n * 95 / 100], took[n * 99 / 100], took[n - 1], late, late144, slow.c_str());
  };
  run("open", 150, nullptr);
  run("rest", 60, [&](int) { InvalidateRect(viewer.hwnd(), nullptr, FALSE); });
  run("zoom", 240, [&](int i) {
    if (i % 4 == 0 && i < 200) wheel(i / 40 % 2 ? -1 : 1);
  });
  for (int i = 0; i < 6; i++) wheel(1);
  run("settle", 60, nullptr);
  send(WM_MOUSEMOVE, 0, cx, cy);
  send(WM_LBUTTONDOWN, MK_LBUTTON, cx, cy);
  run("drag", 240, [&](int i) {
    send(WM_MOUSEMOVE, MK_LBUTTON, cx + int(300 * std::sin(i / 12.)), cy + int(200 * std::sin(i / 17.)));
  });
  send(WM_LBUTTONUP, 0, cx, cy);
  run("settle", 60, nullptr);
  run("change", 360, [&](int i) {
    if (i % 60 == 0) send(WM_KEYDOWN, VK_RIGHT, 0, 0);
  });
  run("settle", 120, nullptr);
  run("hurry", 180, [&](int i) {
    if (i % 12 == 0) send(WM_KEYDOWN, i < 90 ? VK_RIGHT : VK_LEFT, 0, 0);
  });
  run("settle", 120, nullptr);
  // A key held down: fifteen photos a second.
  run("race", 150, [&](int i) {
    if (i % 4 == 0 && i < 120) send(WM_KEYDOWN, VK_RIGHT, 0, 0);
  });
  run("settle", 120, nullptr);
}

int shoot(const std::wstring& out, const std::wstring& keys, double at, const std::wstring& path) {
  store().load();
  Viewer viewer;
  if (!viewer.create(path, true)) return 1;
  if (GetEnvironmentVariableW(L"CHRONO2_BENCH", nullptr, 0)) {
    benchViewer(viewer);
    if (IsWindow(viewer.hwnd())) DestroyWindow(viewer.hwnd());
    return 0;
  }
  struct Key {
    UINT msg;
    WPARAM wp;
    LPARAM lp;
    bool ctrl = false, shift = false;
    std::wstring path;
  };
  std::vector<Key> queue;
  for (size_t i = 0; i < keys.size();) {
    size_t j = keys.find(L',', i);
    if (j == std::wstring::npos) j = keys.size();
    const std::wstring k = keys.substr(i, j - i);
    i = j + 1;
    static const std::pair<const wchar_t*, WPARAM> named[] = {
        {L"left", VK_LEFT}, {L"right", VK_RIGHT}, {L"up", VK_UP},     {L"down", VK_DOWN},
        {L"space", VK_SPACE}, {L"esc", VK_ESCAPE}, {L"tab", VK_TAB}, {L"enter", VK_RETURN},
        {L"home", VK_HOME}, {L"end", VK_END},     {L"f11", VK_F11},  {L"back", VK_BACK}};
    if (k.size() == 1) queue.push_back({WM_CHAR, k[0], 0});
    int x, y, n;  // click@x@y, rclick@x@y, move@x@y, in physical pixels of the window
    if (swscanf_s(k.c_str(), L"click@%d@%d", &x, &y) == 2) {
      queue.push_back({WM_MOUSEMOVE, 0, MAKELPARAM(x, y)});
      queue.push_back({WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y)});
      queue.push_back({WM_LBUTTONUP, 0, MAKELPARAM(x, y)});
    } else if (swscanf_s(k.c_str(), L"dbl@%d@%d", &x, &y) == 2) {
      queue.push_back({WM_MOUSEMOVE, 0, MAKELPARAM(x, y)});
      queue.push_back({WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y)});
      queue.push_back({WM_LBUTTONUP, 0, MAKELPARAM(x, y)});
      queue.push_back({WM_LBUTTONDBLCLK, MK_LBUTTON, MAKELPARAM(x, y)});
      queue.push_back({WM_LBUTTONUP, 0, MAKELPARAM(x, y)});
    } else if (swscanf_s(k.c_str(), L"rclick@%d@%d", &x, &y) == 2) {
      queue.push_back({WM_MOUSEMOVE, 0, MAKELPARAM(x, y)});
      queue.push_back({WM_RBUTTONDOWN, MK_RBUTTON, MAKELPARAM(x, y)});
      queue.push_back({WM_RBUTTONUP, 0, MAKELPARAM(x, y)});
    } else if (swscanf_s(k.c_str(), L"move@%d@%d", &x, &y) == 2) {
      queue.push_back({WM_MOUSEMOVE, 0, MAKELPARAM(x, y)});
    } else if (swscanf_s(k.c_str(), L"down@%d@%d", &x, &y) == 2) {  // a drag: down, drag (as often as wanted), up
      queue.push_back({WM_MOUSEMOVE, 0, MAKELPARAM(x, y)});
      queue.push_back({WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y)});
    } else if (swscanf_s(k.c_str(), L"drag@%d@%d", &x, &y) == 2) {
      queue.push_back({WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(x, y)});
    } else if (swscanf_s(k.c_str(), L"up@%d@%d", &x, &y) == 2) {
      queue.push_back({WM_LBUTTONUP, 0, MAKELPARAM(x, y)});
    } else if (swscanf_s(k.c_str(), L"wheel@%d@%d@%d", &n, &x, &y) == 3) {  // notches down, over that place
      queue.push_back({WM_MOUSEWHEEL, WPARAM(MAKEWPARAM(0, short(-120 * n))), MAKELPARAM(x, y)});
    } else if (k.rfind(L"type@", 0) == 0) {
      for (wchar_t c : k.substr(5)) queue.push_back({WM_CHAR, c, 0});
    } else if (k.rfind(L"ctrl@", 0) == 0 && k.size() == 6) {
      queue.push_back({WM_KEYDOWN, WPARAM(towupper(k[5])), 0, true});
    } else if (k.rfind(L"ctrlshift@", 0) == 0 && k.size() == 11) {
      queue.push_back({WM_KEYDOWN, WPARAM(towupper(k[10])), 0, true, true});
    } else if (k == L"shifttab") {
      queue.push_back({WM_KEYDOWN, VK_TAB, 0, false, true});
    } else if (k == L"close") {
      queue.push_back({WM_CLOSE, 0, 0});
    } else if (k.rfind(L"open@", 0) == 0) {
      queue.push_back({WM_COPYDATA, 0, 0, false, false, k.substr(5)});
    } else if (k == L"lost") {
      queue.push_back({WM_NULL, 1, 0});
    } else if (k == L"wait") {
      queue.push_back({WM_NULL, 0, 0});
    } else if (swscanf_s(k.c_str(), L"media@%d", &n) == 1) {  // a media key (APPCOMMAND_MEDIA_...)
      queue.push_back({WM_APPCOMMAND, 0, MAKELPARAM(0, n)});
    }
    for (auto& [name, vk] : named)
      if (k == name) queue.push_back({WM_KEYDOWN, vk, 0});
  }
  const double start = now();
  size_t sent = 0;
  bool asked = false;
  // CHRONO2_TIMES: the log gets every message that took the window more than 2 ms and every frame
  // of more than 5 ms, with when it was (the frames then don't wait for the screen).
  const bool times = GetEnvironmentVariableW(L"CHRONO2_TIMES", nullptr, 0) != 0;
  if (times) Gfx::unpaced = true;
  MSG msg;
  for (;;) {
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      if (msg.message == WM_QUIT) return 0;
      const double before = now();
      const UINT what = msg.message;
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
      if (times && (now() - before) * 1000 > 2)
        logLine("  %.3f s: message %04x took %.1f ms", before - start, what, (now() - before) * 1000);
    }
    const double t = now() - start;
    // The keys go one every 150 ms from 0.3 s, once the photo is usually there.
    while (sent < queue.size() && t > 0.3 + sent * 0.15) {
      const Key& k = queue[sent];
      // Ctrl, for this thread alone (GetKeyState): the real keyboard is not touched.
      BYTE keyboard[256] = {};
      if (k.ctrl) keyboard[VK_CONTROL] = 0x80;
      if (k.shift) keyboard[VK_SHIFT] = 0x80;
      SetKeyboardState(keyboard);
      POINT p{GET_X_LPARAM(k.lp), GET_Y_LPARAM(k.lp)};
      if (k.msg == WM_MOUSEWHEEL) ClientToScreen(viewer.hwnd(), &p);  // the wheel comes in screen pixels
      if (k.msg == WM_COPYDATA) viewer.open(k.path);
      else if (k.msg == WM_NULL && k.wp) viewer.startOver();
      else PostMessageW(viewer.hwnd(), k.msg, k.wp, k.msg == WM_MOUSEWHEEL ? MAKELPARAM(p.x, p.y) : k.lp);
      sent++;
    }
    if (!asked && t >= at / 1000) {
      viewer.capture(out);
      RECT r;
      GetWindowRect(viewer.hwnd(), &r);
      logLine("window: %ld %ld, %ld x %ld%s", r.left, r.top, r.right - r.left, r.bottom - r.top,
              GetWindowLongPtrW(viewer.hwnd(), GWL_EXSTYLE) & WS_EX_TOPMOST ? ", on top" : "");
      asked = true;
    }
    const double before = now();
    viewer.render();
    if (times && (now() - before) * 1000 > 5) logLine("  %.3f s: frame %.1f ms", before - start, (now() - before) * 1000);
    if (actions::intrudes(viewer.hwnd())) ExitProcess(3);  // (a test never takes the user's mouse or keyboard)
    if (asked && IsWindow(viewer.hwnd())) DestroyWindow(viewer.hwnd());  // stops the loader, then quits
    // (woken by a message, as the app is: a video's frames come as messages)
    if (!viewer.wantsFrame()) MsgWaitForMultipleObjectsEx(0, nullptr, 10, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
  }
}

// CHRONO2_BENCH: the mouse sweeps over the photos, row by row, for 600 frames, and the log gets how long
// they take: a mouse move, the app's own part (with drawing) and with the graphics card's.
void sweep(Library& library) {
  RECT r;
  GetClientRect(library.hwnd(), &r);
  std::vector<double> mouse, app, all;
  for (int i = 0; i < 600; i++) {
    const int span = r.right - 300, x = 270 + i * 23 % span, y = 180 + i * 23 / span * 90 % std::max(1L, r.bottom - 240);
    const double start = now();
    SendMessageW(library.hwnd(), WM_MOUSEMOVE, 0, MAKELPARAM(x, y));
    mouse.push_back((now() - start) * 1000);
    library.render(false);
    app.push_back((now() - start) * 1000);
    library.finish();
    all.push_back((now() - start) * 1000);
    Sleep(3);
  }
  std::sort(mouse.begin(), mouse.end());
  std::sort(app.begin(), app.end());
  std::sort(all.begin(), all.end());
  logLine("sweep %ld x %ld: a move %.2f ms (95 %%: %.2f), app %.2f ms (95 %%: %.2f, most: %.2f), with the card %.2f ms (95 %%: %.2f, most: %.2f)", r.right,
          r.bottom, mouse[300], mouse[570], app[300], app[570], app[599], all[300], all[570], all[599]);
}

// CHRONO2_BENCH=scroll: the wheel turns down as fast as a hand spins it (a notch every 10 ms, 100 px
// each) for eight seconds from where the library opened, then rests for four, at sixty frames a
// second with the messages taken as the app takes them. The log gets, second by second, how many
// frames took more than one screen refresh (16.7 ms) or two, the worst one, and how many of the
// cards in view had no picture yet, or only their rough one; and how long after the wheel stopped
// every card in view had its picture.
void scrollDown(Library& library) {
  const HWND hwnd = library.hwnd();
  RECT r;
  GetClientRect(hwnd, &r);
  POINT middle{r.right / 2, r.bottom / 2};
  ClientToScreen(hwnd, &middle);
  const double start = now(), frame = 1 / 60.0;
  struct Second {
    int frames = 0, late = 0, later = 0, cards = 0, empty = 0, rough = 0;
    double worst = 0, work = 0, messages = 0, draw = 0;
  };
  std::vector<Second> seconds(12);
  int notches = 0;
  double full = -1;
  // (A high-resolution timer: Sleep(1) may take sixteen milliseconds.)
  HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  for (;;) {
    const double t0 = now(), t = t0 - start;
    if (t >= 12) break;
    for (; t < 8 && notches < int(t / 0.010); notches++)
      PostMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, short(-120)), MAKELPARAM(middle.x, middle.y));
    MSG msg;
    while (now() - t0 < 0.004 && PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      const double m0 = now();
      const UINT what = msg.message;
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
      if (now() - m0 > 0.003) logLine("  at %.3f s: message %04x took %.1f ms", t, what, (now() - m0) * 1000);
    }
    if (!library.hwnd()) return;
    const double t1 = now();
    library.render(false);
    const double t2 = now();
    library.finish();
    const double work = now() - t0;
    Second& s = seconds[std::min<size_t>(size_t(t), seconds.size() - 1)];
    int cards = 0, empty = 0, rough = 0;
    library.seen(cards, empty, rough);
    s.frames++, s.work += work, s.worst = std::max(s.worst, work), s.messages += t1 - t0, s.draw += t2 - t1;
    s.late += work > frame, s.later += work > 2 * frame;
    if (work > 1.5 * frame)
      logLine("  late at %.3f s: %.1f ms (messages %.1f, drawing %.1f, the card %.1f)", t, work * 1000, (t1 - t0) * 1000,
              (t2 - t1) * 1000, (t0 + work - t2) * 1000);
    s.cards += cards, s.empty += empty, s.rough += rough;
    if (t >= 8 && full < 0 && cards && !empty && !rough) full = t - 8;
    if (actions::intrudes(hwnd)) ExitProcess(3);
    while (now() - t0 < frame) {
      LARGE_INTEGER due;
      due.QuadPart = -5000;  // half a millisecond
      if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 5);
      else Sleep(1);
    }
  }
  if (timer) CloseHandle(timer);
  Second all;
  for (size_t i = 0; i < seconds.size(); i++) {
    const Second& s = seconds[i];
    if (!s.frames) continue;
    logLine("scroll %2zu s%s: %2d frames, %2d over 16.7 ms, %2d over 33 ms, worst %5.1f ms, mean %4.1f ms (messages %4.1f, drawing %4.1f); cards with no picture %3.0f %%, rough %3.0f %%",
            i, i < 8 ? "" : " (rest)", s.frames, s.late, s.later, s.worst * 1000, s.work / s.frames * 1000,
            s.messages / s.frames * 1000, s.draw / s.frames * 1000,
            s.cards ? 100.0 * s.empty / s.cards : 0, s.cards ? 100.0 * s.rough / s.cards : 0);
    if (i >= 8) continue;
    all.frames += s.frames, all.late += s.late, all.later += s.later, all.cards += s.cards, all.empty += s.empty, all.rough += s.rough;
    all.worst = std::max(all.worst, s.worst), all.work += s.work;
  }
  logLine("scroll, the eight seconds: %d frames, %d over 16.7 ms, %d over 33 ms, worst %.1f ms, mean %.1f ms; cards with no picture %.0f %%, rough %.0f %%; all there %s after the wheel stopped",
          all.frames, all.late, all.later, all.worst * 1000, all.work / std::max(1, all.frames) * 1000,
          all.cards ? 100.0 * all.empty / all.cards : 0, all.cards ? 100.0 * all.rough / all.cards : 0,
          full < 0 ? "never (in 4 s)" : (std::to_string(int(full * 1000)) + " ms").c_str());
}

// The same for the library: Chrono.exe --shot <out.png> --library [--keys ...] [--at <ms>], with
// CHRONO2_PROFILE_DIR pointing to a test profile. Keys go as in the viewer; `wheel@n` scrolls n
// notches down (negative: up), `move@x@y` moves the mouse there without clicking, `held@<key>` is a
// key's repeat, `settings@<file>` puts that file in Chrono 1's place and says the settings changed, and
// `open@<file>` opens a photo as Explorer would.
// One goes every `every` seconds.
int shootLibrary(const std::wstring& out, const std::wstring& keys, double at, double every) {
  store().load();
  Library library;
  if (!library.create(true)) return 1;
  // A photo opened from the grid opens a hidden viewer too, wired as App does, so the move
  // between them can be shot: both frames are saved (the viewer's as <out>-visor.png) with where
  // the windows are and how opaque, and tools/shot-lib.sh lays one over the other.
  std::unique_ptr<Viewer> viewer;
  bool libraryHidden = false, asked = false;
  library.onSettings = [&] {
    if (viewer && IsWindow(viewer->hwnd())) viewer->applySettings();
  };
  library.onOpen = [&](const Entry& file) {
    if (viewer) return;
    const ScreenCard card = library.cardFor(file.path);
    store().visit(file.path);
    store().save();
    viewer = std::make_unique<Viewer>();
    viewer->onClosed = [&] {
      if (!asked) library.sound(Cue::ViewerClosed);
    };
    viewer->onEntering = [&](const std::wstring& from) { library.flyOut(from); };
    viewer->onArrived = [&] {
      library.refresh();
      library.hide();  // (off screen already: it is still drawn, but the shot leaves it out)
      libraryHidden = true;
    };
    viewer->onLeaving = [&](const std::wstring& back) {
      libraryHidden = false;
      return library.showUnder(viewer->hwnd(), back);
    };
    viewer->onCatch = [&](const std::wstring& p) { library.catchPhoto(p); };
    viewer->onLetGo = [&](const std::wstring& p) { library.photoBack(p); };
    viewer->onWritten = [&] { library.refresh(); };
    viewer->create(file.path, true, gCalm ? ScreenCard{} : card);
  };
  library.onEdit = [&](const Entry& file) {
    if (viewer) return;
    library.onOpen(file);
    if (viewer) viewer->editSoon();
  };
  library.onWallpaper = [&](const Entry& file) {
    if (viewer) return;
    library.onOpen(file);
    if (viewer) viewer->wallpaperSoon();
  };
  library.onCompare = [&](const Entry& a, const Entry& b) {
    if (viewer) return;
    library.onOpen(a);
    if (viewer) viewer->compareWith(b.path);
  };
  struct Step {
    UINT msg;
    WPARAM wp;
    LPARAM lp;
    bool viewer = false;
  };
  std::vector<std::vector<Step>> queue;
  std::vector<std::wstring> files;
  for (size_t i = 0; i < keys.size();) {
    size_t j = keys.find(L',', i);
    if (j == std::wstring::npos) j = keys.size();
    std::wstring k = keys.substr(i, j - i);
    i = j + 1;
    int x, y, n;
    const bool held = k.rfind(L"held@", 0) == 0;
    if (held) k = k.substr(5);
    if (swscanf_s(k.c_str(), L"click@%d@%d", &x, &y) == 2)
      queue.push_back({{WM_MOUSEMOVE, 0, MAKELPARAM(x, y)},
                       {WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y)},
                       {WM_LBUTTONUP, 0, MAKELPARAM(x, y)}});
    else if (swscanf_s(k.c_str(), L"ctrlclick@%d@%d", &x, &y) == 2 || swscanf_s(k.c_str(), L"shiftclick@%d@%d", &x, &y) == 2)
      queue.push_back({{WM_MOUSEMOVE, 0, MAKELPARAM(x, y)},
                       {WM_LBUTTONDOWN, WPARAM(MK_LBUTTON | (k[0] == L'c' ? MK_CONTROL : MK_SHIFT)), MAKELPARAM(x, y)},
                       {WM_LBUTTONUP, 0, MAKELPARAM(x, y)}});
    else if (swscanf_s(k.c_str(), L"vclick@%d@%d", &x, &y) == 2)  // in the viewer
      queue.push_back({{WM_MOUSEMOVE, 0, MAKELPARAM(x, y), true},
                       {WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y)},
                       {WM_LBUTTONUP, 0, MAKELPARAM(x, y)}});
    else if (swscanf_s(k.c_str(), L"rclick@%d@%d", &x, &y) == 2)
      queue.push_back({{WM_MOUSEMOVE, 0, MAKELPARAM(x, y)},
                       {WM_RBUTTONDOWN, MK_RBUTTON, MAKELPARAM(x, y)},
                       {WM_RBUTTONUP, 0, MAKELPARAM(x, y)}});
    else if (k.rfind(L"settings@", 0) == 0) {
      files.push_back(fullPath(k.substr(9)));
      queue.push_back({{WM_SETTINGCHANGE, 0, 0}});
    } else if (k.rfind(L"open@", 0) == 0) {
      files.push_back(fullPath(k.substr(5)));
      queue.push_back({{WM_COPYDATA, 0, 0}});
    } else if (k.rfind(L"type@", 0) == 0) {
      std::vector<Step> chars;
      for (wchar_t c : k.substr(5)) chars.push_back({WM_CHAR, WPARAM(c), 0});
      queue.push_back(chars);
    } else if (k == L"enter")
      queue.push_back({{WM_KEYDOWN, VK_RETURN, 0}});
    else if (k == L"back")
      queue.push_back({{WM_KEYDOWN, VK_BACK, 0}});
    else if (swscanf_s(k.c_str(), L"move@%d@%d", &x, &y) == 2)
      queue.push_back({{WM_MOUSEMOVE, 0, MAKELPARAM(x, y)}});
    else if (swscanf_s(k.c_str(), L"down@%d@%d", &x, &y) == 2)  // a drag: down, drag (as often as wanted), up
      queue.push_back({{WM_MOUSEMOVE, 0, MAKELPARAM(x, y)}, {WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y)}});
    else if (swscanf_s(k.c_str(), L"drag@%d@%d", &x, &y) == 2)
      queue.push_back({{WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(x, y)}});
    else if (swscanf_s(k.c_str(), L"up@%d@%d", &x, &y) == 2)
      queue.push_back({{WM_LBUTTONUP, 0, MAKELPARAM(x, y)}});
    else if (k == L"altup" || k == L"altdown" || k == L"altshiftup" || k == L"altshiftdown")
      queue.push_back({{WM_SYSKEYDOWN, WPARAM(k.back() == L'p' ? VK_UP : VK_DOWN), k.find(L"shift") != std::wstring::npos}});
    else if (swscanf_s(k.c_str(), L"wheel@%d", &n) == 1)
      queue.push_back({{WM_MOUSEWHEEL, WPARAM(MAKEWPARAM(0, short(-120 * n))), 0}});
    else {
      // Named keys: esc, end, home, the arrows, space, apps (the menu key), pgup, pgdn.
      static const std::pair<const wchar_t*, WPARAM> named[] = {
          {L"esc", VK_ESCAPE}, {L"end", VK_END},     {L"home", VK_HOME},  {L"left", VK_LEFT},
          {L"right", VK_RIGHT}, {L"up", VK_UP},      {L"down", VK_DOWN},  {L"space", VK_SPACE},
          {L"apps", VK_APPS},  {L"pgup", VK_PRIOR}, {L"pgdn", VK_NEXT}};
      for (auto& [name, vk] : named)
        if (k == name) queue.push_back({{WM_KEYDOWN, vk, held ? LPARAM(1 << 30) : 0}});
    }
  }
  const double start = now();
  size_t sent = 0, changed = 0;
  wchar_t bench[16] = L"";
  bool swept = GetEnvironmentVariableW(L"CHRONO2_BENCH", bench, 16) == 0;
  const bool scrolls = std::wstring(bench) == L"scroll";
  // CHRONO2_TIMES: the log gets every message that took the window more than 2 ms and every frame
  // of more than 5 ms (the app's own part, and with the graphics card's), with when it was.
  const bool times = GetEnvironmentVariableW(L"CHRONO2_TIMES", nullptr, 0) != 0;
  const bool atRest = GetEnvironmentVariableW(L"CHRONO2_REST", nullptr, 0) != 0;
  double restAt = 0;
  int whole = 0, parts = 0;  // (frames drawn whole, and of the header alone)
  MSG msg;
  for (;;) {
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      if (msg.message == WM_QUIT) return 0;
      const double before = now();
      const UINT what = msg.message;
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
      if (times && (now() - before) * 1000 > 2)
        logLine("  %.3f s: message %04x took %.1f ms", before - start, what, (now() - before) * 1000);
    }
    const double t = now() - start;
    if (!swept && t >= (scrolls ? 1.5 : at / 1000 - 0.1)) {
      swept = true;
      if (scrolls) scrollDown(library);
      else sweep(library);
    }
    // The steps go one after another from 0.8 s, once the photos are listed.
    while (sent < queue.size() && t > 0.8 + sent * every) {
      if (queue[sent][0].msg == WM_COPYDATA) {
        Entry file;
        file.path = files[changed++];
        library.onOpen(file);
        sent++;
        continue;
      }
      if (queue[sent][0].msg == WM_SETTINGCHANGE) {
        wchar_t profile[MAX_PATH];
        if (GetEnvironmentVariableW(L"CHRONO_PROFILE_DIR", profile, MAX_PATH))  // (a test's own, never the user's)
          CopyFileW(files[changed].c_str(), (std::wstring(profile) + L"\\library.json").c_str(), FALSE);
        changed++;
        SendMessageW(library.hwnd(), WM_SETTINGCHANGE, 0, 0);  // (Windows doesn't let this one be posted)
        sent++;
        continue;
      }
      // Keys go to the viewer while there is one.
      const bool toViewer = viewer && IsWindow(viewer->hwnd()) &&
                            (queue[sent][0].msg == WM_KEYDOWN || queue[sent][0].viewer);
      // Mayús, for this thread alone (GetKeyState): the real keyboard is not touched.
      BYTE keyboard[256] = {};
      if (queue[sent].size() && queue[sent][0].msg == WM_SYSKEYDOWN && queue[sent][0].lp) keyboard[VK_SHIFT] = 0x80;
      SetKeyboardState(keyboard);
      for (auto& s : queue[sent]) PostMessageW(toViewer ? viewer->hwnd() : library.hwnd(), s.msg, s.wp, s.lp);
      sent++;
    }
    const bool viewing = viewer && IsWindow(viewer->hwnd());
    if (!asked && t >= at / 1000) {
      if (atRest && !viewing) library.captureAtRest(out);
      else library.capture(out, viewing);
      if (viewing) {
        std::wstring side = out.substr(0, out.size() - 4) + L"-visor.png";
        viewer->capture(side, true);
        RECT l, v;
        GetWindowRect(library.hwnd(), &l);
        GetWindowRect(viewer->hwnd(), &v);
        FILE* f = nullptr;
        _wfopen_s(&f, (out.substr(0, out.size() - 4) + L"-ventanas.txt").c_str(), L"w");
        if (f) {
          fprintf(f, "%ld %ld %.3f %d\n%ld %ld %.3f\n", l.left, l.top, library.windowOpacity(), libraryHidden ? 1 : 0,
                  v.left, v.top, viewer->windowOpacity());
          fclose(f);
        }
      }
      asked = true;
    }
    if (viewing) viewer->render();
    const double before = now();
    // CHRONO2_REST=1: frames come as in the app itself, only when the window asks for one, and at
    // rest thirty a second of the header alone.
    bool drawn = true;
    if (!atRest || library.wantsFrame()) {
      library.render(false);
      whole++;
    } else if (before - restAt >= library.msUntilWake() / 1000.0) {
      library.render(false, true);
      restAt = before;
      parts++;
    } else {
      drawn = false;
    }
    if (times && drawn && library.hwnd()) {
      const double app = (now() - before) * 1000;
      library.finish();
      const double all = (now() - before) * 1000;
      if (all > 5) logLine("  %.3f s: frame %.1f ms (app %.1f)", before - start, all, app);
      // At rest, every frame's cost: the last of each second is written.
      if (atRest && int(before - start) != int(restAt - start + 0.034) && parts)
        logLine("  %.3f s: at rest, frame %.2f ms (app %.2f); %d whole, %d of the header", before - start, all, app, whole, parts);
    }
    if (actions::intrudes(library.hwnd()) || (viewing && actions::intrudes(viewer->hwnd()))) ExitProcess(3);
    if (asked && library.hwnd() && !(atRest && library.capturing())) {
      if (viewing) DestroyWindow(viewer->hwnd());
      DestroyWindow(library.hwnd());
    }
    if (!library.hwnd()) return 0;
    if (!library.wantsFrame()) Sleep(10);
  }
}

// The app: the library and the viewer, one on screen at a time.
class App {
 public:
  int run(const std::wstring& path) {
    store().load();
    gRequest = [this](ULONG_PTR kind, const std::wstring& p) {
      if (kind == kOpenPhoto && !p.empty()) open(p);
      if (kind == kShowLibrary) showLibrary();
    };
    if (path.empty()) {
      if (!makeLibrary()) return fail();
    } else {
      open(path);
      if (!viewer_) return fail();
    }
    MSG msg;
    for (;;) {
      // The messages there are, for a few milliseconds at most: Windows makes a new mouse move each
      // time it is asked while the mouse goes on moving (a thousand a second with some mice), and
      // waiting for them to end left the windows undrawn meanwhile.
      const double since = now();
      while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) return int(msg.wParam);
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
        if (now() - since > 0.004) break;
      }
      // A viewer is let go only here, outside its own window's messages.
      if (viewer_ && !IsWindow(viewer_->hwnd())) viewer_.reset();
      // A frame per screen refresh while something moves (the last Present waits for it);
      // otherwise sleep until a message, a GIF's next frame or the header's waves.
      const bool v = viewer_ && viewer_->wantsFrame();
      const bool l = library_.visible() && library_.wantsFrame();
      if (v || l) {
        if (v) viewer_->render();
        if (l) library_.render(!v);
        continue;
      }
      DWORD wait = INFINITE;
      if (viewer_) wait = std::min(wait, viewer_->msUntilWake());
      if (library_.visible()) wait = std::min(wait, library_.msUntilWake());
      if (MsgWaitForMultipleObjectsEx(0, nullptr, wait, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_TIMEOUT) {
        if (viewer_ && IsWindow(viewer_->hwnd())) viewer_->render();
        if (library_.visible()) library_.render(true, true);
      }
    }
  }

 private:
  int fail() {
    MessageBoxW(nullptr, L"No se pudo abrir Chrono: la placa de video no respondió.", L"Chrono", MB_ICONERROR);
    return 1;
  }

  bool makeLibrary() {
    if (library_.hwnd()) return true;
    // Opened from the grid, the photo flies from its card.
    library_.onOpen = [this](const Entry& file) { open(file.path, library_.cardFor(file.path)); };
    library_.onEdit = [this](const Entry& file) {
      open(file.path, library_.cardFor(file.path));
      if (viewer_) viewer_->editSoon();
    };
    library_.onWallpaper = [this](const Entry& file) {
      open(file.path, library_.cardFor(file.path));
      if (viewer_) viewer_->wallpaperSoon();
    };
    library_.onCompare = [this](const Entry& a, const Entry& b) {
      open(a.path, library_.cardFor(a.path));
      if (viewer_) viewer_->compareWith(b.path);
    };
    library_.onClosed = [this] {
      // Chrono ends with the library.
      if (viewer_ && IsWindow(viewer_->hwnd())) {
        viewer_->onClosed = [] {};
        DestroyWindow(viewer_->hwnd());
      }
      PostQuitMessage(0);
    };
    library_.onSettings = [this] {
      if (viewer_ && IsWindow(viewer_->hwnd())) viewer_->applySettings();
    };
    return library_.create();
  }

  // Opening a photo puts it first in Recientes; browsing to others in the viewer does not.
  void open(const std::wstring& path, const ScreenCard& card = {}) {
    store().visit(path);
    store().save();
    // One screen at a time: a library on show stays under the new viewer until the photo has come
    // (from its card, or without one as it shows) and fades under the darkening; with Animaciones
    // off it hides at once.
    bool under = false;
    if (viewer_ && IsWindow(viewer_->hwnd())) {
      viewer_->open(path);
    } else {
      viewer_ = std::make_unique<Viewer>();
      under = library_.hwnd() && library_.visible() && !gCalm;
      viewer_->onClosed = [this] {
        // Back to the library; with none (opened from Explorer), closing the viewer ends Chrono.
        if (library_.hwnd()) library_.back();
        else PostQuitMessage(0);
      };
      if (under) {
        viewer_->onEntering = [this](const std::wstring& from) { library_.flyOut(from); };
        // Read again (Recientes puts the photo first) only once the viewer covers it.
        viewer_->onArrived = [this] {
          library_.refresh();
          library_.hide();
        };
      }
      viewer_->onLeaving = [this](const std::wstring& back) {
        return library_.hwnd() && viewer_ ? library_.showUnder(viewer_->hwnd(), back) : ScreenCard{};
      };
      viewer_->onCatch = [this](const std::wstring& p) { library_.catchPhoto(p); };
      viewer_->onLetGo = [this](const std::wstring& p) { library_.photoBack(p); };
      viewer_->onWritten = [this] {
        if (library_.hwnd()) library_.refresh();
      };
      if (!viewer_->create(path, false, under ? card : ScreenCard{})) {
        viewer_->onClosed = [] {};
        if (IsWindow(viewer_->hwnd())) DestroyWindow(viewer_->hwnd());
        viewer_.reset();
        if (library_.hwnd()) library_.show();
        return;
      }
    }
    if (library_.hwnd() && !under) {
      library_.refresh();
      library_.hide();
    }
  }

  // A launch with no photo: the library comes up and the viewer closes.
  void showLibrary() {
    // (a photo being edited asks first about its changes)
    if (viewer_ && IsWindow(viewer_->hwnd())) viewer_->whenFree([this] { leaveViewer(); });
    else leaveViewer();
  }

  void leaveViewer() {
    const bool waiting = library_.hwnd() != nullptr;
    if (!makeLibrary()) return;
    if (viewer_ && IsWindow(viewer_->hwnd())) {
      viewer_->onClosed = [] {};  // (without one, a viewer's close ends the app)
      DestroyWindow(viewer_->hwnd());
      if (waiting) return library_.back();
    }
    library_.show();
  }

  Library library_;
  std::unique_ptr<Viewer> viewer_;
};

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
  // What the windows show goes ahead of the rest of the PC's work (and of reading the photos).
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  std::wstring path, shot, keys;
  double at = 1500, every = 250;
  bool library = false;
  for (int i = 1; i < argc; i++) {
    const std::wstring a = argv[i];
    if (a == L"--shot" && i + 1 < argc) shot = argv[++i];
    else if (a == L"--keys" && i + 1 < argc) keys = argv[++i];
    else if (a == L"--at" && i + 1 < argc) at = _wtof(argv[++i]);
    else if (a == L"--every" && i + 1 < argc) every = _wtof(argv[++i]);
    else if (a == L"--library") library = true;
    else if (a == L"--cursors" && i + 1 < argc) return checkPointers(argv[++i]);
    else if (!a.empty() && path.empty()) path = fullPath(a);
  }
  const std::vector<std::wstring> args(argv, argv + argc);
  LocalFree(argv);
  // Test mode: writes a copy as "Guardar como" would, without its dialog.
  if (args.size() >= 4 && args[1] == L"--export") {
    const std::wstring error =
        actions::exportTo(fullPath(args[2]), fullPath(args[3]), args.size() >= 5 ? UINT(_wtoi(args[4].c_str())) : 0);
    if (!error.empty()) fwprintf(stderr, L"%ls\n", error.c_str());
    CoUninitialize();
    return error.empty() ? 0 : 1;
  }
  // Test mode: writes the sounds as they are decoded and mixed, for tools/check-sounds.py.
  if (args.size() == 3 && args[1] == L"--sounds") return sounds::writeAll(fullPath(args[2]));
  // Test mode: what files dragged out of the library are offered as, with no drag.
  if (args.size() >= 4 && args[1] == L"--dragdata") {
    OleInitialize(nullptr);
    std::vector<std::wstring> files;
    for (size_t i = 3; i < args.size(); i++) files.push_back(fullPath(args[i]));
    const int code = actions::checkDrag(fullPath(args[2]), files);
    OleUninitialize();
    CoUninitialize();
    return code;
  }
  // Test mode: the picture that would follow the mouse for a photo dragged out, as a PNG.
  if (args.size() == 7 && args[1] == L"--dragpicture") {
    const Pal& p = pal(args[6] == L"1");
    const int code = actions::checkDragPicture(fullPath(args[2]), args[3] == L"-" ? args[3] : fullPath(args[3]),
                                               size_t(_wtoi(args[4].c_str())), float(_wtof(args[5].c_str())), p.accent, p.onAccent);
    releaseWic();
    CoUninitialize();
    return code;
  }
  if (args.size() == 4 && args[1] == L"--thumbs") {
    const int code = benchThumbs(fullPath(args[2]), fullPath(args[3]));
    releaseWic();
    CoUninitialize();
    return code;
  }
  if (!shot.empty()) {
    actions::gDry = true;
    // A test never touches the user's own library: without a profile of its own it gets an empty
    // one in the temporary folder.
    if (!GetEnvironmentVariableW(L"CHRONO2_PROFILE_DIR", nullptr, 0)) {
      wchar_t temp[MAX_PATH];
      GetTempPathW(MAX_PATH, temp);
      const std::wstring dir = std::wstring(temp) + L"chrono2-prueba";
      CreateDirectoryW(dir.c_str(), nullptr);
      DeleteFileW((dir + L"\\library.json").c_str());
      SetEnvironmentVariableW(L"CHRONO2_PROFILE_DIR", dir.c_str());
    }
    const int code = library ? shootLibrary(fullPath(shot), keys, at, every / 1000)
                     : path.empty() ? 2
                                    : shoot(fullPath(shot), keys, at, path);
    Player::waitAll();
    Giant::waitAll();
    store().flush();
    CoUninitialize();
    return code;
  }

  HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\UMA.Chrono2");
  if (GetLastError() == ERROR_ALREADY_EXISTS && forward(path)) return 0;

  // (OLE, over COM: files are dragged out of the library.)
  OleInitialize(nullptr);
  const int code = App().run(path);
  Player::waitAll();
  Giant::waitAll();
  store().flush();
  CloseHandle(single);
  OleUninitialize();
  CoUninitialize();
  return code;
}
