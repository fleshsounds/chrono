// Chrono 2: entry point. One process at a time: a photo opened while Chrono is already running
// goes to its viewer (as in Picasa and Chrono 1, the viewer is reused), and one screen at a time:
// the library hides while a photo is open and comes back when the viewer closes.
#include "actions.h"
#include "cursors.h"
#include "library_look.h"
#include "library.h"
#include "measure.h"
#include "sounds.h"
#include "store.h"
#include "viewer.h"

#include <shellapi.h>

#include <fstream>
#include <optional>

namespace {

// A second Chrono hands its path over: the first one may still be making its window, or letting go of
// it, so it is asked again and again, for ten seconds at most.
constexpr ULONGLONG kForwardAtMostMs = 10000;
constexpr DWORD kForwardRetryMs = 50;
constexpr UINT kForwardTimeoutMs = 5000;

// The test modes: the viewer's keys go one every 150 ms from 0.3 s, once the photo is usually
// there; the library's steps from 0.8 s, once the photos are listed.
constexpr double kViewerKeysFrom = 0.3, kViewerKeyGap = 0.15;
constexpr double kLibraryStepsFrom = 0.8;
// CHRONO2_BENCH in the library: the wheel starts at 1.5 s; the mouse's sweep just before the shot.
constexpr double kScrollBenchFrom = 1.5, kSweepBeforeShot = 0.1;
// CHRONO2_TIMES: a message logged past 2 ms, a frame past 5 ms.
constexpr double kSlowMessageMs = 2, kSlowFrameMs = 5;
// What a test's window does when it finds itself in front, visible or holding the user's mouse.
constexpr UINT kIntrudedExitCode = 3;

constexpr BYTE kKeyDown = 0x80;  // a key's state in GetKeyboardState's table
constexpr short kWheelNotch = 120;
constexpr LPARAM kKeyRepeat = 1 << 30;  // WM_KEYDOWN's lParam: the key was already down

constexpr DWORD kLongestPath = 32768;  // in characters, with the \\?\ prefix

std::wstring fullPath(const std::wstring& p) {
  wchar_t buf[kLongestPath];
  const DWORD n = GetFullPathNameW(p.c_str(), kLongestPath, buf, nullptr);
  return n && n < kLongestPath ? std::wstring(buf, n) : p;
}

bool envSet(const wchar_t* name) { return GetEnvironmentVariableW(name, nullptr, 0) != 0; }

bool envIs(const wchar_t* name, const wchar_t* value) {
  wchar_t set[32] = L"";
  GetEnvironmentVariableW(name, set, 32);
  return !wcscmp(set, value);
}

constexpr double kMessagesAtMost = 0.004;  // seconds of messages before a frame

// The messages there are, for a few milliseconds at most: Windows makes a new mouse move each time it is
// asked while the mouse goes on moving (a thousand a second with some mice), and waiting for them to end
// left the windows undrawn meanwhile. Gives back the exit code once the app is told to quit.
std::optional<int> takeMessages() {
  MSG msg;
  const double since = now();
  while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
    if (msg.message == WM_QUIT) return int(msg.wParam);
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
    if (now() - since > kMessagesAtMost) break;
  }
  return std::nullopt;
}

// Hands the path (or, with none, the library) to the Chrono already running, which owns `single`; false
// when there is none any more (`single` is this one's then) or it doesn't answer.
bool forward(HANDLE single, const std::wstring& path) {
  const ULONGLONG began = GetTickCount64();
  while (GetTickCount64() - began < kForwardAtMostMs) {
    HWND other = FindWindowW(kViewerClass, nullptr);
    if (!other) other = FindWindowW(kLibraryClass, nullptr);
    if (other) {
      DWORD pid = 0;
      GetWindowThreadProcessId(other, &pid);
      AllowSetForegroundWindow(pid);
      COPYDATASTRUCT cd{path.empty() ? kShowLibrary : kOpenPhoto, DWORD((path.size() + 1) * sizeof(wchar_t)),
                        (void*)path.c_str()};
      DWORD_PTR result = 0;
      // (A window on its way out never answers.)
      if (SendMessageTimeoutW(other, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&cd), SMTO_ABORTIFHUNG,
                              kForwardTimeoutMs, &result) &&
          result == TRUE)
        return true;
    }
    const DWORD freed = WaitForSingleObject(single, kForwardRetryMs);
    if (freed == WAIT_OBJECT_0 || freed == WAIT_ABANDONED) return false;
  }
  return false;
}

// --- The test modes' steps --------------------------------------------------------------------------

// A message a test posts to its window.
struct Posted {
  UINT msg;
  WPARAM wp;
  LPARAM lp;
};

// The steps of --keys, split at their commas.
std::vector<std::wstring> splitSteps(const std::wstring& list) {
  std::vector<std::wstring> steps;
  for (size_t i = 0; i < list.size();) {
    size_t j = list.find(L',', i);
    if (j == std::wstring::npos) j = list.size();
    steps.push_back(list.substr(i, j - i));
    i = j + 1;
  }
  return steps;
}

// The mouse's steps both test modes take, in physical pixels of the window: click@x@y, rclick@x@y,
// move@x@y, and a drag's down@x@y, drag@x@y (as often as wanted) and up@x@y. Empty for any other.
std::vector<Posted> mouseStep(const std::wstring& step) {
  int x, y;
  const auto is = [&](const wchar_t* format) { return swscanf_s(step.c_str(), format, &x, &y) == 2; };
  if (is(L"click@%d@%d"))
    return {{WM_MOUSEMOVE, 0, MAKELPARAM(x, y)}, {WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y)},
            {WM_LBUTTONUP, 0, MAKELPARAM(x, y)}};
  if (is(L"rclick@%d@%d"))
    return {{WM_MOUSEMOVE, 0, MAKELPARAM(x, y)}, {WM_RBUTTONDOWN, MK_RBUTTON, MAKELPARAM(x, y)},
            {WM_RBUTTONUP, 0, MAKELPARAM(x, y)}};
  if (is(L"move@%d@%d")) return {{WM_MOUSEMOVE, 0, MAKELPARAM(x, y)}};
  if (is(L"down@%d@%d")) return {{WM_MOUSEMOVE, 0, MAKELPARAM(x, y)}, {WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y)}};
  if (is(L"drag@%d@%d")) return {{WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(x, y)}};
  if (is(L"up@%d@%d")) return {{WM_LBUTTONUP, 0, MAKELPARAM(x, y)}};
  return {};
}

// Ctrl and Mayús, for this thread alone (GetKeyState): the real keyboard is not touched.
void holdModifiers(bool ctrl, bool shift) {
  BYTE keyboard[256] = {};
  if (ctrl) keyboard[VK_CONTROL] = kKeyDown;
  if (shift) keyboard[VK_SHIFT] = kKeyDown;
  SetKeyboardState(keyboard);
}

// The messages there are; false once the window is told to quit. With CHRONO2_TIMES (`times`), every
// one that took the window more than 2 ms is logged, with when it was.
bool pumpMessages(bool times, double start) {
  MSG msg;
  while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
    if (msg.message == WM_QUIT) return false;
    const double before = now();
    const UINT what = msg.message;
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
    if (times && (now() - before) * 1000 > kSlowMessageMs)
      logLine("  %.3f s: message %04x took %.1f ms", before - start, what, (now() - before) * 1000);
  }
  return true;
}

// --- A measured run -----------------------------------------------------------------------------

// What a measured run moves: the library, with the viewer a photo opens, or a viewer alone.
class Stage {
 public:
  virtual ~Stage() = default;
  virtual bool begun() const = 0;  // the first photo is on show
  virtual bool ready() const = 0;  // everything on show has come
  virtual void send(const std::wstring& step) = 0;
  virtual bool wantsFrame() = 0;
  virtual DWORD msUntilWake() = 0;
  // A frame, until the graphics card has drawn it; idle: one nobody asked for, for what moves at rest.
  virtual void draw(bool idle) = 0;
  virtual void look(Measure& measure) const = 0;  // what that frame had to show
  virtual Measure::Counts totals() const { return {}; }
  virtual uint64_t videoMemory() const = 0;
  virtual bool intrudes() const = 0;
  virtual void close() = 0;
};

// A line of --measure's file: when it is due, in seconds from when everything on show had come, and what
// it does.
struct TimedStep {
  double due = 0;
  std::wstring what;
  bool moves() const { return what.rfind(L"move@", 0) == 0 || what.rfind(L"drag@", 0) == 0; }
};

std::vector<TimedStep> readTimedSteps(const std::wstring& file) {
  std::vector<TimedStep> steps;
  std::ifstream in(file);
  double ms;
  std::string what;
  while (in >> ms && std::getline(in >> std::ws, what)) {
    while (!what.empty() && what.back() == '\r') what.pop_back();
    steps.push_back({ms / 1000, widen(what)});
  }
  return steps;
}

// Draws a stage as App::run draws the windows, with no window on screen: a frame per refresh of a 60 Hz
// screen while something moves, asleep otherwise. Besides the stage's own steps there are `mark@<part>`,
// from which the report counts apart, and `end`.
class MeasuredRun {
 public:
  MeasuredRun(Stage& stage, std::vector<TimedStep> steps, const std::wstring& report)
      : stage_(stage), steps_(std::move(steps)), measure_(report) {
    Gfx::unpaced = true;
  }

  // Once the stage is open.
  void run() {
    measure_.moment("window");
    while (!ended_) {
      const double start = now();
      sendWhatIsDue(start);
      if (takeMessages()) return;
      if (ended_) break;
      if (stage_.wantsFrame()) {
        frame(start, false);
      } else {
        const double worked = now() - start;
        if (worked > kRefresh) measure_.count("ms held with no frame", std::llround(worked * 1000));
        rest();
      }
      if (stage_.intrudes()) ExitProcess(kIntrudedExitCode);
    }
    measure_.end(stage_.totals(), stage_.videoMemory());
    stage_.close();
  }

 private:
  static constexpr double kRefresh = 1 / 60.0;
  static constexpr double kReadyPatience = 60;  // seconds for everything on show to come

  void sendWhatIsDue(double t) {
    if (readyAt_ == 0) return;
    for (; !ended_ && sent_ < steps_.size() && t >= readyAt_ + steps_[sent_].due; sent_++) {
      const TimedStep& step = steps_[sent_];
      // Windows keeps only the last of the mouse's moves for a window that is late.
      const bool passed = sent_ + 1 < steps_.size() && t >= readyAt_ + steps_[sent_ + 1].due && steps_[sent_ + 1].moves();
      if (step.moves() && passed) continue;
      if (step.what == L"end") ended_ = true;
      else if (step.what.rfind(L"mark@", 0) == 0) measure_.begin(narrow(step.what.substr(5)), stage_.totals());
      else stage_.send(step.what);
    }
  }

  void frame(double start, bool idle) {
    stage_.draw(idle);
    measure_.frame(now() - start);
    stage_.look(measure_);
    if (!std::exchange(drawn_, true)) measure_.moment("first frame");
    if (!begun_ && stage_.begun()) {
      begun_ = true;
      measure_.moment("first photo");
    }
    if (readyAt_ == 0 && (stage_.ready() || now() - began_ > kReadyPatience)) {
      readyAt_ = now();
      measure_.moment("ready");
    }
    waitForRefresh();
  }

  // Until a message, the next step or, with neither, what the window wakes for.
  void rest() {
    const DWORD wake = stage_.msUntilWake();
    const bool waiting = readyAt_ != 0 && sent_ < steps_.size();
    const double left = waiting ? std::max(0.0, readyAt_ + steps_[sent_].due - now()) : 1;
    const DWORD step = DWORD(std::ceil(left * 1000));
    const double start = now();
    if (MsgWaitForMultipleObjectsEx(0, nullptr, std::min(wake, step), QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_TIMEOUT &&
        wake <= step)
      frame(now(), true);
    else if (readyAt_ == 0 && start - began_ > kReadyPatience)
      readyAt_ = now();
  }

  void waitForRefresh() {
    const double next = began_ + std::ceil((now() - began_) / kRefresh) * kRefresh;
    LARGE_INTEGER due;
    due.QuadPart = -LONGLONG((next - now()) * 1e7);  // from now, in 100 ns
    if (due.QuadPart < 0 && SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer_, INFINITE);
  }

  Stage& stage_;
  const std::vector<TimedStep> steps_;
  Measure measure_;
  const double began_ = now();
  // (A high-resolution timer: Sleep(1) may take sixteen milliseconds.)
  const HANDLE timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  size_t sent_ = 0;
  double readyAt_ = 0;  // when everything on show had come: the steps' times count from here
  bool drawn_ = false, begun_ = false, ended_ = false;
};

// --- The viewer's test mode ---------------------------------------------------------------------

// CHRONO2_BENCH for the viewer: the photo is zoomed, dragged and changed as fast as a hand does, at 60
// frames a second, and the log gets how long each frame takes, from its messages to the graphics card.
class ViewerBench {
 public:
  explicit ViewerBench(Viewer& viewer) : viewer_(viewer) {
    Gfx::unpaced = true;
    ULONG64 a0 = 0, a1 = 0;
    QueryThreadCycleTime(GetCurrentThread(), &a0);
    for (const double from = now(); now() - from < 0.05;) {}
    QueryThreadCycleTime(GetCurrentThread(), &a1);
    cyclesPerMs_ = double(a1 - a0) / 50;
    RECT r;
    GetClientRect(viewer.hwnd(), &r);
    cx_ = r.right / 2;
    cy_ = r.bottom / 2;
  }

  void run() {
    measure("open", 150, nullptr);
    measure("rest", 60, [&](int) { InvalidateRect(viewer_.hwnd(), nullptr, FALSE); });
    measure("zoom", 240, [&](int i) {
      if (i % 4 == 0 && i < 200) wheel(i / 40 % 2 ? -1 : 1);
    });
    for (int i = 0; i < 6; i++) wheel(1);
    measure("settle", 60, nullptr);
    send(WM_MOUSEMOVE, 0, cx_, cy_);
    send(WM_LBUTTONDOWN, MK_LBUTTON, cx_, cy_);
    measure("drag", 240, [&](int i) {
      send(WM_MOUSEMOVE, MK_LBUTTON, cx_ + int(300 * std::sin(i / 12.)), cy_ + int(200 * std::sin(i / 17.)));
    });
    send(WM_LBUTTONUP, 0, cx_, cy_);
    measure("settle", 60, nullptr);
    measure("change", 360, [&](int i) {
      if (i % 60 == 0) send(WM_KEYDOWN, VK_RIGHT, 0, 0);
    });
    measure("settle", 120, nullptr);
    measure("hurry", 180, [&](int i) {
      if (i % 12 == 0) send(WM_KEYDOWN, i < 90 ? VK_RIGHT : VK_LEFT, 0, 0);
    });
    measure("settle", 120, nullptr);
    // A key held down: fifteen photos a second.
    measure("race", 150, [&](int i) {
      if (i % 4 == 0 && i < 120) send(WM_KEYDOWN, VK_RIGHT, 0, 0);
    });
    measure("settle", 120, nullptr);
  }

 private:
  static constexpr double kFrameMs = 1000. / 60, kFrameMs144 = 1000. / 144;

  // What a run of frames found.
  struct Frames {
    std::vector<double> took;   // each frame's milliseconds
    std::vector<double> steps;  // while zooming: 0 for a frame that zoomed, 1 for one that stood still
    std::string slow;           // the frames past 16.7 ms, and where their time went
    int blank = 0, soft = 0;    // frames with no photo to show, and with its light copy
  };

  void send(UINT m, WPARAM w, int x, int y) { SendMessageW(viewer_.hwnd(), m, w, MAKELPARAM(x, y)); }
  void wheel(int notches) {
    POINT p{cx_ + 100, cy_ - 60};
    ClientToScreen(viewer_.hwnd(), &p);
    send(WM_MOUSEWHEEL, WPARAM(MAKEWPARAM(0, short(kWheelNotch * notches))), p.x, p.y);
  }

  void measure(const char* name, int count, const std::function<void(int)>& input) {
    Frames frames;
    double next = now(), was = viewer_.zoomNow();
    for (int i = 0; i < count && IsWindow(viewer_.hwnd()); i++) {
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
      viewer_.render();
      frames.blank += viewer_.waitingNow();
      frames.soft += viewer_.previewNow();
      const double cpu = now(), zoom = viewer_.zoomNow();
      QueryThreadCycleTime(GetCurrentThread(), &c1);
      const double worked = double(c1 - c0) / cyclesPerMs_;
      if (zoom != was) frames.steps.push_back(0);
      else if (viewer_.movingNow()) frames.steps.push_back(1);
      was = zoom;
      viewer_.finish();
      const double ms = (now() - start) * 1000;
      frames.took.push_back(ms);
      if (ms > kFrameMs) {
        char b[160];
        sprintf_s(b, " %d:%.0f(%.0f+%.0f+%.0f, worked %.0f)", i, ms, (mid - start) * 1000, (cpu - mid) * 1000, (now() - cpu) * 1000, worked);
        if (frames.slow.size() < 700) frames.slow += b;
      }
      next = std::max(next + 1. / 60, now());
      while (now() < next) Sleep(0);
    }
    report(name, frames);
  }

  static void report(const char* name, Frames& frames) {
    std::vector<double>& took = frames.took;
    const size_t late = std::count_if(took.begin(), took.end(), [](double v) { return v > kFrameMs; });
    const size_t late144 = std::count_if(took.begin(), took.end(), [](double v) { return v > kFrameMs144; });
    std::sort(took.begin(), took.end());
    const size_t n = took.size();
    if (frames.blank || frames.soft)
      logLine("viewer %s: %d of %zu frames with no photo to show, %d with its light copy", name, frames.blank, n, frames.soft);
    if (std::string(name) == "zoom")
      logLine("viewer zoom: %d of %zu frames stood still", int(std::count(frames.steps.begin(), frames.steps.end(), 1.)),
              frames.steps.size());
    logLine("viewer %-10s %4zu frames: middle %.2f ms, 95 %% %.2f, 99 %% %.2f, most %.1f; over 16.7 ms: %zu, over 6.9 ms: %zu |%s", name, n, took[n / 2],
            took[n * 95 / 100], took[n * 99 / 100], took[n - 1], late, late144, frames.slow.c_str());
  }

  Viewer& viewer_;
  double cyclesPerMs_ = 0;
  int cx_ = 0, cy_ = 0;  // the window's middle
};

// A step of the viewer's test. Besides a message it may hold Ctrl or Mayús, or not be a message at
// all: WM_COPYDATA opens `path` into the viewer, WM_QUERYENDSESSION is sent as Windows does and its answer
// logged, and WM_NULL is a reset of the graphics card with `wp` 1, or nothing (wait) with 0.
struct ViewerKey : Posted {
  bool ctrl = false, shift = false;
  std::wstring path;
};

std::vector<ViewerKey> parseViewerKeys(const std::wstring& keys) {
  static const std::pair<const wchar_t*, WPARAM> named[] = {
      {L"left", VK_LEFT}, {L"right", VK_RIGHT}, {L"up", VK_UP},     {L"down", VK_DOWN},
      {L"space", VK_SPACE}, {L"esc", VK_ESCAPE}, {L"tab", VK_TAB}, {L"enter", VK_RETURN},
      {L"home", VK_HOME}, {L"end", VK_END},     {L"f11", VK_F11},  {L"back", VK_BACK}};
  std::vector<ViewerKey> queue;
  for (const std::wstring& k : splitSteps(keys)) {
    if (k.size() == 1) queue.push_back({{WM_CHAR, k[0], 0}});
    if (k == L"comma") queue.push_back({{WM_CHAR, L',', 0}});  // (it separates the steps)
    int x, y, n;
    if (const std::vector<Posted> mouse = mouseStep(k); !mouse.empty()) {
      for (const Posted& m : mouse) queue.push_back({m});
    } else if (swscanf_s(k.c_str(), L"dbl@%d@%d", &x, &y) == 2) {
      queue.push_back({{WM_MOUSEMOVE, 0, MAKELPARAM(x, y)}});
      queue.push_back({{WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y)}});
      queue.push_back({{WM_LBUTTONUP, 0, MAKELPARAM(x, y)}});
      queue.push_back({{WM_LBUTTONDBLCLK, MK_LBUTTON, MAKELPARAM(x, y)}});
      queue.push_back({{WM_LBUTTONUP, 0, MAKELPARAM(x, y)}});
    } else if (swscanf_s(k.c_str(), L"wheel@%d@%d@%d", &n, &x, &y) == 3) {  // notches down, over that place
      queue.push_back({{WM_MOUSEWHEEL, WPARAM(MAKEWPARAM(0, short(-kWheelNotch * n))), MAKELPARAM(x, y)}});
    } else if (k.rfind(L"type@", 0) == 0) {
      for (wchar_t c : k.substr(5)) queue.push_back({{WM_CHAR, c, 0}});
    } else if (k.rfind(L"ctrl@", 0) == 0 && k.size() == 6) {
      queue.push_back({{WM_KEYDOWN, WPARAM(towupper(k[5])), 0}, true});
    } else if (k.rfind(L"ctrlshift@", 0) == 0 && k.size() == 11) {
      queue.push_back({{WM_KEYDOWN, WPARAM(towupper(k[10])), 0}, true, true});
    } else if (k == L"shifttab") {
      queue.push_back({{WM_KEYDOWN, VK_TAB, 0}, false, true});
    } else if (k == L"close") {
      queue.push_back({{WM_CLOSE, 0, 0}});
    } else if (k == L"signout" || k == L"signoutnow") {  // (the second, as when Windows cannot wait)
      queue.push_back({{WM_QUERYENDSESSION, 0, LPARAM(k == L"signout" ? ENDSESSION_LOGOFF : ENDSESSION_LOGOFF | ENDSESSION_CRITICAL)}});
    } else if (k.rfind(L"open@", 0) == 0) {
      queue.push_back({{WM_COPYDATA, 0, 0}, false, false, k.substr(5)});
    } else if (k == L"lost") {
      queue.push_back({{WM_NULL, 1, 0}});
    } else if (k == L"wait") {
      queue.push_back({{WM_NULL, 0, 0}});
    } else if (swscanf_s(k.c_str(), L"media@%d", &n) == 1) {  // a media key (APPCOMMAND_MEDIA_...)
      queue.push_back({{WM_APPCOMMAND, 0, MAKELPARAM(0, n)}});
    }
    for (auto& [name, vk] : named)
      if (k == name) queue.push_back({{WM_KEYDOWN, vk, 0}});
  }
  return queue;
}

// Asks the window as Windows does before ending the session, and logs its answer and the reason it leaves
// Windows to show.
void askToEndSession(HWND hwnd, LPARAM how) {
  const bool agrees = SendMessageW(hwnd, WM_QUERYENDSESSION, 0, how) != 0;
  wchar_t reason[MAX_STR_BLOCKREASON] = L"";
  DWORD room = MAX_STR_BLOCKREASON;
  ShutdownBlockReasonQuery(hwnd, reason, &room);
  logLine("signout: %s, \"%s\"", agrees ? "agrees" : "holds it", narrow(reason).c_str());
}

void sendViewerKey(Viewer& viewer, const ViewerKey& k) {
  holdModifiers(k.ctrl, k.shift);
  POINT p{GET_X_LPARAM(k.lp), GET_Y_LPARAM(k.lp)};
  if (k.msg == WM_MOUSEWHEEL) ClientToScreen(viewer.hwnd(), &p);  // the wheel comes in screen pixels
  if (k.msg == WM_COPYDATA) viewer.open(k.path);
  else if (k.msg == WM_NULL && k.wp) viewer.startOver();
  else if (k.msg == WM_QUERYENDSESSION) askToEndSession(viewer.hwnd(), k.lp);
  else PostMessageW(viewer.hwnd(), k.msg, k.wp, k.msg == WM_MOUSEWHEEL ? MAKELPARAM(p.x, p.y) : k.lp);
}

void saveViewerShot(Viewer& viewer, const std::wstring& out) {
  viewer.capture(out);
  RECT r;
  GetWindowRect(viewer.hwnd(), &r);
  logLine("window: %ld %ld, %ld x %ld%s", r.left, r.top, r.right - r.left, r.bottom - r.top,
          GetWindowLongPtrW(viewer.hwnd(), GWL_EXSTYLE) & WS_EX_TOPMOST ? ", on top" : "");
}

// A viewer alone, for a measured run.
class ViewerStage : public Stage {
 public:
  bool open(const std::wstring& path) { return viewer_.create(path, true); }
  bool begun() const override { return !viewer_.waitingNow(); }
  bool ready() const override { return !viewer_.waitingNow() && !viewer_.previewNow(); }
  void send(const std::wstring& step) override {
    for (const ViewerKey& k : parseViewerKeys(step)) sendViewerKey(viewer_, k);
  }
  bool wantsFrame() override { return viewer_.wantsFrame(); }
  DWORD msUntilWake() override { return viewer_.msUntilWake(); }
  void draw(bool) override {
    viewer_.render();
    viewer_.finish();
  }
  void look(Measure& measure) const override {
    measure.count("no photo", viewer_.waitingNow());
    measure.count("light copy", viewer_.previewNow());
  }
  Measure::Counts totals() const override {
    const Player::FrameCounts video = viewer_.videoFrames();
    return {{"video drawn", video.drawn}, {"video shown", video.shown}, {"video late", video.late}, {"video undecoded", video.undecoded}};
  }
  uint64_t videoMemory() const override { return viewer_.videoMemory(); }
  bool intrudes() const override { return actions::intrudes(viewer_.hwnd()); }
  void close() override { DestroyWindow(viewer_.hwnd()); }

 private:
  Viewer viewer_;
};

// Test mode, which shows nothing on screen and takes neither the mouse nor the keyboard:
//   Chrono.exe --shot <out.png> [--keys i,right,...] [--at <ms>] <photo>
// opens the photo in a hidden viewer, sends it the keys, and saves the frame at <ms> (1500). Besides
// keys: click@x@y, rclick@x@y, move@x@y (physical pixels), type@text, comma, back, ctrl@s, ctrlshift@s, media@14,
// close (Alt+F4's), signout and signoutnow (Windows asks to end the session: the answer is logged),
// open@<path> (a photo opened into the viewer), lost (the graphics card reset) and wait (nothing, for
// 150 ms).
int shoot(const std::wstring& out, const std::wstring& keys, double at, const std::wstring& path) {
  store().load();
  Viewer viewer;
  if (!viewer.create(path, true)) return 1;
  if (envSet(L"CHRONO2_BENCH")) {
    ViewerBench(viewer).run();
    if (IsWindow(viewer.hwnd())) DestroyWindow(viewer.hwnd());
    return 0;
  }
  const std::vector<ViewerKey> queue = parseViewerKeys(keys);
  const double start = now();
  size_t sent = 0;
  bool asked = false;
  // CHRONO2_TIMES: the log gets every message that took the window more than 2 ms and every frame
  // of more than 5 ms, with when it was (the frames then don't wait for the screen).
  const bool times = envSet(L"CHRONO2_TIMES");
  if (times) Gfx::unpaced = true;
  for (;;) {
    if (!pumpMessages(times, start)) return 0;
    const double t = now() - start;
    for (; sent < queue.size() && t > kViewerKeysFrom + sent * kViewerKeyGap; sent++) sendViewerKey(viewer, queue[sent]);
    if (!asked && t >= at / 1000) {
      saveViewerShot(viewer, out);
      asked = true;
    }
    const double before = now();
    viewer.render();
    if (times && (now() - before) * 1000 > kSlowFrameMs) logLine("  %.3f s: frame %.1f ms", before - start, (now() - before) * 1000);
    if (actions::intrudes(viewer.hwnd())) ExitProcess(kIntrudedExitCode);  // (a test never takes the user's mouse or keyboard)
    if (asked && IsWindow(viewer.hwnd())) DestroyWindow(viewer.hwnd());  // lets go of the loader, then quits
    // (woken by a message, as the app is: a video's frames come as messages)
    if (!viewer.wantsFrame()) MsgWaitForMultipleObjectsEx(0, nullptr, 10, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
  }
}

// --- The library's test mode --------------------------------------------------------------------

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

// One second of CHRONO2_BENCH=scroll.
struct ScrollSecond {
  int frames = 0, late = 0, later = 0, cards = 0, empty = 0, rough = 0;
  double worst = 0, work = 0, messages = 0, draw = 0;
};
constexpr double kScrollSeconds = 8, kScrollRestSeconds = 4;

// The log, second by second, then the eight seconds of the wheel together; `full`: when every card in
// view had its picture, from when the wheel stopped (negative: never).
void reportScroll(const std::vector<ScrollSecond>& seconds, double full) {
  ScrollSecond all;
  for (size_t i = 0; i < seconds.size(); i++) {
    const ScrollSecond& s = seconds[i];
    if (!s.frames) continue;
    logLine("scroll %2zu s%s: %2d frames, %2d over 16.7 ms, %2d over 33 ms, worst %5.1f ms, mean %4.1f ms (messages %4.1f, drawing %4.1f); cards with no picture %3.0f %%, rough %3.0f %%",
            i, i < kScrollSeconds ? "" : " (rest)", s.frames, s.late, s.later, s.worst * 1000, s.work / s.frames * 1000,
            s.messages / s.frames * 1000, s.draw / s.frames * 1000,
            s.cards ? 100.0 * s.empty / s.cards : 0, s.cards ? 100.0 * s.rough / s.cards : 0);
    if (i >= kScrollSeconds) continue;
    all.frames += s.frames, all.late += s.late, all.later += s.later, all.cards += s.cards, all.empty += s.empty, all.rough += s.rough;
    all.worst = std::max(all.worst, s.worst), all.work += s.work;
  }
  logLine("scroll, the eight seconds: %d frames, %d over 16.7 ms, %d over 33 ms, worst %.1f ms, mean %.1f ms; cards with no picture %.0f %%, rough %.0f %%; all there %s after the wheel stopped",
          all.frames, all.late, all.later, all.worst * 1000, all.work / std::max(1, all.frames) * 1000,
          all.cards ? 100.0 * all.empty / all.cards : 0, all.cards ? 100.0 * all.rough / all.cards : 0,
          full < 0 ? "never (in 4 s)" : (std::to_string(int(full * 1000)) + " ms").c_str());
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
  std::vector<ScrollSecond> seconds(12);
  int notches = 0;
  double full = -1;
  // (A high-resolution timer: Sleep(1) may take sixteen milliseconds.)
  HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  for (;;) {
    const double t0 = now(), t = t0 - start;
    if (t >= kScrollSeconds + kScrollRestSeconds) break;
    for (; t < kScrollSeconds && notches < int(t / 0.010); notches++)
      PostMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, short(-kWheelNotch)), MAKELPARAM(middle.x, middle.y));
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
    ScrollSecond& s = seconds[std::min<size_t>(size_t(t), seconds.size() - 1)];
    int cards = 0, empty = 0, rough = 0;
    library.seen(cards, empty, rough);
    s.frames++, s.work += work, s.worst = std::max(s.worst, work), s.messages += t1 - t0, s.draw += t2 - t1;
    s.late += work > frame, s.later += work > 2 * frame;
    if (work > 1.5 * frame)
      logLine("  late at %.3f s: %.1f ms (messages %.1f, drawing %.1f, the card %.1f)", t, work * 1000, (t1 - t0) * 1000,
              (t2 - t1) * 1000, (t0 + work - t2) * 1000);
    s.cards += cards, s.empty += empty, s.rough += rough;
    if (t >= kScrollSeconds && full < 0 && cards && !empty && !rough) full = t - kScrollSeconds;
    if (actions::intrudes(hwnd)) ExitProcess(kIntrudedExitCode);
    while (now() - t0 < frame) {
      LARGE_INTEGER due;
      due.QuadPart = -5000;  // half a millisecond
      if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 5);
      else Sleep(1);
    }
  }
  if (timer) CloseHandle(timer);
  reportScroll(seconds, full);
}

// A message of a step of the library's test; `toViewer` (vclick) sends the step to the viewer a
// photo opened.
struct LibraryStep : Posted {
  bool toViewer = false;
};

// The same for the library: Chrono.exe --shot <out.png> --library [--keys ...] [--at <ms>], with
// CHRONO2_PROFILE_DIR pointing to a test profile. Keys go as in the viewer; `wheel@n` scrolls n
// notches down (negative: up), `move@x@y` moves the mouse there without clicking, `held@<key>` is a
// key's repeat, `settings@<file>` puts that file in Chrono 1's place and says the settings changed, and
// `open@<file>` opens a photo as Explorer would.
// One goes every `every` seconds.
class LibraryShot : public Stage {
 public:
  LibraryShot(std::wstring out, double at, double every) : out_(std::move(out)), at_(at), every_(every) {}

  bool open() {
    if (!library_.create(true)) return false;
    wire();
    return true;
  }

  int run(const std::wstring& keys) {
    if (!open()) return 1;
    parse(keys);
    start_ = now();
    wchar_t bench[16] = L"";
    bool swept = GetEnvironmentVariableW(L"CHRONO2_BENCH", bench, 16) == 0;
    const bool scrolls = std::wstring(bench) == L"scroll";
    // CHRONO2_TIMES: the log gets every message that took the window more than 2 ms and every frame
    // of more than 5 ms (the app's own part, and with the graphics card's), with when it was.
    times_ = envSet(L"CHRONO2_TIMES");
    atRest_ = envSet(L"CHRONO2_REST");
    for (;;) {
      if (!pumpMessages(times_, start_)) return 0;
      const double t = now() - start_;
      if (!swept && t >= (scrolls ? kScrollBenchFrom : at_ / 1000 - kSweepBeforeShot)) {
        swept = true;
        if (scrolls) scrollDown(library_);
        else sweep(library_);
      }
      for (; sent_ < queue_.size() && t > kLibraryStepsFrom + sent_ * every_; sent_++) send(queue_[sent_]);
      const bool withViewer = viewing();
      if (!asked_ && t >= at_ / 1000) {
        saveShots(withViewer);
        asked_ = true;
      }
      if (withViewer) viewer_->render();
      drawLibrary();
      if (intrudes()) ExitProcess(kIntrudedExitCode);
      if (asked_ && library_.hwnd() && !(atRest_ && library_.capturing())) {
        if (withViewer) DestroyWindow(viewer_->hwnd());
        DestroyWindow(library_.hwnd());
      }
      if (!library_.hwnd()) return 0;
      if (!library_.wantsFrame()) Sleep(10);
    }
  }

  // The measured run. (A photo open covers the library, which is not drawn then.)
  bool begun() const override {
    int cards, empty, rough;
    library_.seen(cards, empty, rough);
    return cards > empty;
  }
  bool ready() const override {
    int cards, empty, rough;
    library_.seen(cards, empty, rough);
    return cards && !empty && !rough;
  }
  void send(const std::wstring& step) override {
    const size_t before = queue_.size();
    parse(step);
    for (size_t i = before; i < queue_.size(); i++) send(queue_[i]);
  }
  bool wantsFrame() override { return (viewing() && viewer_->wantsFrame()) || (!libraryHidden_ && library_.wantsFrame()); }
  DWORD msUntilWake() override {
    return std::min(viewing() ? viewer_->msUntilWake() : INFINITE, libraryHidden_ ? INFINITE : library_.msUntilWake());
  }
  void draw(bool idle) override {
    const bool viewer = viewing() && (idle || viewer_->wantsFrame());
    const bool library = !libraryHidden_ && (idle || library_.wantsFrame());
    if (viewer) viewer_->render();
    if (library) library_.render(false, idle);
    if (viewer && viewing()) viewer_->finish();
    if (library) library_.finish();
  }
  void look(Measure& measure) const override {
    if (viewing()) measure.count("no photo", viewer_->waitingNow());
    if (libraryHidden_) return;
    int cards, empty, rough;
    library_.seen(cards, empty, rough);
    measure.count("cards", cards);
    measure.count("cards empty", empty);
    measure.count("cards rough", rough);
  }
  uint64_t videoMemory() const override { return library_.videoMemory(); }
  bool intrudes() const override {
    return actions::intrudes(library_.hwnd()) || (viewing() && actions::intrudes(viewer_->hwnd()));
  }
  void close() override {
    if (viewing()) DestroyWindow(viewer_->hwnd());
    DestroyWindow(library_.hwnd());
  }

 private:
  bool viewing() const { return viewer_ && IsWindow(viewer_->hwnd()); }

  // A photo opened from the grid opens a hidden viewer too, wired as App does, so the move
  // between them can be shot: both frames are saved (the viewer's as <out>-visor.png) with where
  // the windows are and how opaque, and tools/shot-lib.sh lays one over the other.
  void wire() {
    library_.onSettings = [this] {
      if (viewer_ && IsWindow(viewer_->hwnd())) viewer_->applySettings();
    };
    library_.onOpen = [this](const Entry& file) { open(file); };
    library_.onEdit = [this](const Entry& file) { openThen(file, [](Viewer& v) { v.editSoon(); }); };
    library_.onWallpaper = [this](const Entry& file) { openThen(file, [](Viewer& v) { v.wallpaperSoon(); }); };
    library_.onCompare = [this](const Entry& a, const Entry& b) {
      openThen(a, [&](Viewer& v) { v.compareWith(b.path); });
    };
  }

  void open(const Entry& file) {
    if (viewer_) return;
    const ScreenCard card = library_.cardFor(file.path);
    viewer_ = std::make_unique<Viewer>();
    viewer_->onOpened = [this](const std::wstring& path) {
      store().visit(path);
      store().save();
      if (libraryHidden_) library_.refresh();
    };
    viewer_->onClosed = [this] {
      if (!asked_) library_.sound(Cue::ViewerClosed);
    };
    viewer_->onEntering = [this](const std::wstring& from) { library_.flyOut(from); };
    viewer_->onArrived = [this] {
      library_.refresh();
      library_.hide();  // (off screen already: it is still drawn, but the shot leaves it out)
      libraryHidden_ = true;
    };
    viewer_->onLeaving = [this](const std::wstring& back) {
      libraryHidden_ = false;
      return library_.showUnder(viewer_->hwnd(), back);
    };
    viewer_->onCatch = [this](const std::wstring& p) { library_.catchPhoto(p); };
    viewer_->onLetGo = [this](const std::wstring& p) { library_.photoBack(p); };
    viewer_->onWritten = [this] { library_.refresh(); };
    viewer_->create(file.path, true, gCalm ? ScreenCard{} : card);
  }

  // Opens the photo, then has its viewer do `then` (only when no viewer was open).
  template <class Then>
  void openThen(const Entry& file, Then then) {
    if (viewer_) return;
    open(file);
    if (viewer_) then(*viewer_);
  }

  void parse(const std::wstring& keys) {
    // Named keys: esc, end, home, the arrows, space, apps (the menu key), pgup, pgdn.
    static const std::pair<const wchar_t*, WPARAM> named[] = {
        {L"esc", VK_ESCAPE}, {L"end", VK_END},     {L"home", VK_HOME},  {L"left", VK_LEFT},
        {L"right", VK_RIGHT}, {L"up", VK_UP},      {L"down", VK_DOWN},  {L"space", VK_SPACE},
        {L"apps", VK_APPS},  {L"pgup", VK_PRIOR}, {L"pgdn", VK_NEXT}};
    for (std::wstring k : splitSteps(keys)) {
      int x, y, n;
      const bool held = k.rfind(L"held@", 0) == 0;
      if (held) k = k.substr(5);
      if (const std::vector<Posted> mouse = mouseStep(k); !mouse.empty()) {
        queue_.emplace_back();
        for (const Posted& m : mouse) queue_.back().push_back({m});
      } else if (swscanf_s(k.c_str(), L"ctrlclick@%d@%d", &x, &y) == 2 || swscanf_s(k.c_str(), L"shiftclick@%d@%d", &x, &y) == 2) {
        queue_.push_back({{{WM_MOUSEMOVE, 0, MAKELPARAM(x, y)}},
                          {{WM_LBUTTONDOWN, WPARAM(MK_LBUTTON | (k[0] == L'c' ? MK_CONTROL : MK_SHIFT)), MAKELPARAM(x, y)}},
                          {{WM_LBUTTONUP, 0, MAKELPARAM(x, y)}}});
      } else if (swscanf_s(k.c_str(), L"vclick@%d@%d", &x, &y) == 2) {
        queue_.push_back({{{WM_MOUSEMOVE, 0, MAKELPARAM(x, y)}, true},
                          {{WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y)}},
                          {{WM_LBUTTONUP, 0, MAKELPARAM(x, y)}}});
      } else if (k.rfind(L"settings@", 0) == 0) {
        files_.push_back(fullPath(k.substr(9)));
        queue_.push_back({{{WM_SETTINGCHANGE, 0, 0}}});
      } else if (k.rfind(L"open@", 0) == 0) {
        files_.push_back(fullPath(k.substr(5)));
        queue_.push_back({{{WM_COPYDATA, 0, 0}}});
      } else if (k.rfind(L"type@", 0) == 0) {
        std::vector<LibraryStep> chars;
        for (wchar_t c : k.substr(5)) chars.push_back({{WM_CHAR, WPARAM(c), 0}});
        queue_.push_back(chars);
      } else if (k == L"enter") {
        queue_.push_back({{{WM_KEYDOWN, VK_RETURN, 0}}});
      } else if (k == L"back") {
        queue_.push_back({{{WM_KEYDOWN, VK_BACK, 0}}});
      } else if (k == L"altup" || k == L"altdown" || k == L"altshiftup" || k == L"altshiftdown") {
        // (lParam says whether Mayús goes with it)
        queue_.push_back({{{WM_SYSKEYDOWN, WPARAM(k.back() == L'p' ? VK_UP : VK_DOWN), k.find(L"shift") != std::wstring::npos}}});
      } else if (swscanf_s(k.c_str(), L"wheel@%d", &n) == 1) {
        queue_.push_back({{{WM_MOUSEWHEEL, WPARAM(MAKEWPARAM(0, short(-kWheelNotch * n))), 0}}});
      } else {
        for (auto& [name, vk] : named)
          if (k == name) queue_.push_back({{{WM_KEYDOWN, vk, held ? kKeyRepeat : 0}}});
      }
    }
  }

  void send(const std::vector<LibraryStep>& step) {
    if (step[0].msg == WM_COPYDATA) {
      Entry file;
      file.path = files_[changed_++];
      library_.onOpen(file);
      return;
    }
    if (step[0].msg == WM_SETTINGCHANGE) {
      wchar_t profile[MAX_PATH];
      if (GetEnvironmentVariableW(L"CHRONO_PROFILE_DIR", profile, MAX_PATH))  // (a test's own, never the user's)
        CopyFileW(files_[changed_].c_str(), (std::wstring(profile) + L"\\library.json").c_str(), FALSE);
      changed_++;
      SendMessageW(library_.hwnd(), WM_SETTINGCHANGE, 0, 0);  // (Windows doesn't let this one be posted)
      return;
    }
    // Keys go to the viewer while there is one.
    const bool toViewer = viewer_ && IsWindow(viewer_->hwnd()) && (step[0].msg == WM_KEYDOWN || step[0].toViewer);
    holdModifiers(false, step.size() && step[0].msg == WM_SYSKEYDOWN && step[0].lp);
    for (auto& s : step) PostMessageW(toViewer ? viewer_->hwnd() : library_.hwnd(), s.msg, s.wp, s.lp);
  }

  void saveShots(bool viewing) {
    if (atRest_ && !viewing) library_.captureAtRest(out_);
    else library_.capture(out_, viewing);
    if (!viewing) return;
    const std::wstring base = out_.substr(0, out_.size() - 4);
    viewer_->capture(base + L"-visor.png", true);
    RECT l, v;
    GetWindowRect(library_.hwnd(), &l);
    GetWindowRect(viewer_->hwnd(), &v);
    FILE* f = nullptr;
    _wfopen_s(&f, (base + L"-ventanas.txt").c_str(), L"w");
    if (f) {
      fprintf(f, "%ld %ld %.3f %d\n%ld %ld %.3f\n", l.left, l.top, library_.windowOpacity(), libraryHidden_ ? 1 : 0,
              v.left, v.top, viewer_->windowOpacity());
      fclose(f);
    }
  }

  // CHRONO2_REST=1: frames come as in the app itself, only when the window asks for one, and at
  // rest thirty a second of the header alone.
  void drawLibrary() {
    const double before = now();
    bool drawn = true;
    if (!atRest_ || library_.wantsFrame()) {
      library_.render(false);
      wholeFrames_++;
    } else if (before - restAt_ >= library_.msUntilWake() / 1000.0) {
      library_.render(false, true);
      restAt_ = before;
      headerFrames_++;
    } else {
      drawn = false;
    }
    if (times_ && drawn && library_.hwnd()) {
      const double app = (now() - before) * 1000;
      library_.finish();
      const double all = (now() - before) * 1000;
      if (all > kSlowFrameMs) logLine("  %.3f s: frame %.1f ms (app %.1f)", before - start_, all, app);
      // At rest, every frame's cost: the last of each second is written.
      if (atRest_ && int(before - start_) != int(restAt_ - start_ + 0.034) && headerFrames_)
        logLine("  %.3f s: at rest, frame %.2f ms (app %.2f); %d whole, %d of the header", before - start_, all, app,
                wholeFrames_, headerFrames_);
    }
  }

  const std::wstring out_;
  const double at_, every_;  // in milliseconds, and in seconds
  Library library_;
  std::unique_ptr<Viewer> viewer_;
  bool libraryHidden_ = false, asked_ = false;
  std::vector<std::vector<LibraryStep>> queue_;
  std::vector<std::wstring> files_;  // of settings@ and open@, in their order
  size_t sent_ = 0, changed_ = 0;    // steps sent, and files used
  double start_ = 0;
  bool times_ = false, atRest_ = false;
  double restAt_ = 0;                       // when the header was last drawn alone
  int wholeFrames_ = 0, headerFrames_ = 0;  // frames drawn whole, and of the header alone
};

int shootLibrary(const std::wstring& out, const std::wstring& keys, double at, double every) {
  store().load();
  LibraryShot shot(out, at, every);
  return shot.run(keys);
}

// With --measure <steps>, what --shot writes is the report of a measured run in place of a picture.
int measureViewer(const std::wstring& report, const std::wstring& steps, const std::wstring& path) {
  store().load();
  ViewerStage stage;
  MeasuredRun run(stage, readTimedSteps(steps), report);
  if (!stage.open(path)) return 1;
  run.run();
  return 0;
}

int measureLibrary(const std::wstring& report, const std::wstring& steps) {
  store().load();
  LibraryShot stage(report, 0, 0);
  MeasuredRun run(stage, readTimedSteps(steps), report);
  if (!stage.open()) return 1;
  run.run();
  return 0;
}

// --- The app ------------------------------------------------------------------------------------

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
    actions::nameInWindows();  // (the installer writes them in English)
    for (;;) {
      if (const std::optional<int> code = takeMessages()) return *code;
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
        if (viewerOpen()) viewer_->render();
        if (library_.visible()) library_.render(true, true);
      }
    }
  }

 private:
  int fail() {
    MessageBoxW(nullptr, say::cardNoAnswer(), L"Chrono", MB_ICONERROR);
    return 1;
  }

  bool viewerOpen() const { return viewer_ && IsWindow(viewer_->hwnd()); }

  // Closes the viewer's window without what its closing does (back to the library, or with none,
  // the end of Chrono).
  void dropViewerWindow() {
    viewer_->onClosed = [] {};
    if (IsWindow(viewer_->hwnd())) DestroyWindow(viewer_->hwnd());
  }

  bool makeLibrary() {
    if (library_.hwnd()) return true;
    library_.onOpen = [this](const Entry& file) { openFromCard(file, [](Viewer&) {}); };
    library_.onEdit = [this](const Entry& file) { openFromCard(file, [](Viewer& v) { v.editSoon(); }); };
    library_.onWallpaper = [this](const Entry& file) { openFromCard(file, [](Viewer& v) { v.wallpaperSoon(); }); };
    library_.onCompare = [this](const Entry& a, const Entry& b) {
      openFromCard(a, [&](Viewer& v) { v.compareWith(b.path); });
    };
    library_.onClosed = [this] {
      // Chrono ends with the library.
      if (viewerOpen()) dropViewerWindow();
      PostQuitMessage(0);
    };
    library_.onSettings = [this] {
      if (viewerOpen()) viewer_->applySettings();
    };
    return library_.create();
  }

  // Opened from the grid, the photo flies from its card; then its viewer does `then`.
  template <class Then>
  void openFromCard(const Entry& file, Then then) {
    open(file.path, library_.cardFor(file.path));
    if (viewer_) then(*viewer_);
  }

  void open(const std::wstring& path, const ScreenCard& card = {}) {
    // One screen at a time: a library on show stays under the new viewer until the photo has come
    // (from its card, or without one as it shows) and fades under the darkening; with Animaciones
    // off it hides at once.
    bool under = false;
    if (viewerOpen()) {
      viewer_->open(path);
    } else {
      under = library_.hwnd() && library_.visible() && !gCalm;
      if (!makeViewer(path, under ? card : ScreenCard{}, under)) {
        if (library_.hwnd()) library_.show();
        return;
      }
    }
    if (library_.hwnd() && !under) library_.hide();
  }

  // A new viewer for the photo, wired to the library; `under`: the library stays under it until the
  // photo has come. False (and no viewer) when it could not be made.
  bool makeViewer(const std::wstring& path, const ScreenCard& card, bool under) {
    viewer_ = std::make_unique<Viewer>();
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
    // Opening a photo puts it first in Recientes; browsing to others in the viewer does not.
    viewer_->onOpened = [this](const std::wstring& opened) {
      store().visit(opened);
      store().save();
      if (library_.hwnd() && !library_.visible()) library_.refresh();
    };
    viewer_->onLeaving = [this](const std::wstring& back) {
      return library_.hwnd() && viewer_ ? library_.showUnder(viewer_->hwnd(), back) : ScreenCard{};
    };
    viewer_->onCatch = [this](const std::wstring& p) { library_.catchPhoto(p); };
    viewer_->onLetGo = [this](const std::wstring& p) { library_.photoBack(p); };
    viewer_->onWritten = [this] {
      if (library_.hwnd()) library_.refresh();
    };
    if (viewer_->create(path, false, card)) return true;
    dropViewerWindow();
    viewer_.reset();
    return false;
  }

  // A launch with no photo: the library comes up and the viewer closes.
  void showLibrary() {
    // (a photo being edited asks first about its changes)
    if (viewerOpen()) viewer_->whenFree([this] { leaveViewer(); });
    else leaveViewer();
  }

  void leaveViewer() {
    const bool waiting = library_.hwnd() != nullptr;
    if (!makeLibrary()) return;
    if (viewerOpen()) {
      dropViewerWindow();  // (without it, a viewer's close ends the app)
      if (waiting) return library_.back();
    }
    library_.show();
  }

  Library library_;
  std::unique_ptr<Viewer> viewer_;
};

// --- The command line ---------------------------------------------------------------------------

struct CommandLine {
  std::wstring path;  // the photo to open: the first argument that is no option
  std::wstring shot, keys, measure;
  std::optional<std::wstring> cursors;
  double at = 1500, every = 250;  // in milliseconds
  bool library = false;
  std::vector<std::wstring> args;  // all of it, for the test modes that take theirs in their order
};

CommandLine readCommandLine() {
  CommandLine line;
  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  for (int i = 1; i < argc; i++) {
    const std::wstring a = argv[i];
    if (a == L"--shot" && i + 1 < argc) line.shot = argv[++i];
    else if (a == L"--keys" && i + 1 < argc) line.keys = argv[++i];
    else if (a == L"--measure" && i + 1 < argc) line.measure = argv[++i];
    else if (a == L"--at" && i + 1 < argc) line.at = _wtof(argv[++i]);
    else if (a == L"--every" && i + 1 < argc) line.every = _wtof(argv[++i]);
    else if (a == L"--library") line.library = true;
    else if (a == L"--cursors" && i + 1 < argc) {
      line.cursors = argv[++i];
      break;
    } else if (!a.empty() && line.path.empty()) line.path = fullPath(a);
  }
  line.args.assign(argv, argv + argc);
  LocalFree(argv);
  return line;
}

// Test mode: writes a copy as "Guardar como" would, without its dialog.
int exportCopy(const std::vector<std::wstring>& args) {
  const std::wstring error =
      actions::exportTo(fullPath(args[2]), fullPath(args[3]), args.size() >= 5 ? UINT(_wtoi(args[4].c_str())) : 0);
  if (!error.empty()) fwprintf(stderr, L"%ls\n", error.c_str());
  CoUninitialize();
  return error.empty() ? 0 : 1;
}

// Test mode: what files dragged out of the library are offered as, with no drag.
int checkDragData(const std::vector<std::wstring>& args) {
  OleInitialize(nullptr);
  std::vector<std::wstring> files;
  for (size_t i = 3; i < args.size(); i++) files.push_back(fullPath(args[i]));
  const int code = actions::checkDrag(fullPath(args[2]), files);
  OleUninitialize();
  CoUninitialize();
  return code;
}

// Test mode: the picture that would follow the mouse for a photo dragged out, as a PNG.
int checkDragPicture(const std::vector<std::wstring>& args) {
  const Pal& p = pal(args[6] == L"1");
  const int code = actions::checkDragPicture(fullPath(args[2]), args[3] == L"-" ? args[3] : fullPath(args[3]),
                                             size_t(_wtoi(args[4].c_str())), float(_wtof(args[5].c_str())), p.accent, p.onAccent);
  releaseWic();
  CoUninitialize();
  return code;
}

int checkThumbs(const std::vector<std::wstring>& args) {
  const int code = benchThumbs(fullPath(args[2]), fullPath(args[3]));
  releaseWic();
  CoUninitialize();
  return code;
}

// The test modes that only write a file: their exit code, or none when the command line asks for none.
std::optional<int> runFileCheck(const std::vector<std::wstring>& args) {
  if (args.size() >= 4 && args[1] == L"--export") return exportCopy(args);
  // (the sounds as they are decoded and mixed, for tools/check-sounds.py)
  if (args.size() == 3 && args[1] == L"--sounds") return sounds::writeAll(fullPath(args[2]));
  if (args.size() >= 4 && args[1] == L"--dragdata") return checkDragData(args);
  if (args.size() == 7 && args[1] == L"--dragpicture") return checkDragPicture(args);
  if (args.size() == 4 && args[1] == L"--thumbs") return checkThumbs(args);
  return std::nullopt;
}

// What the viewer, the library and their workers still have to finish before Chrono ends.
void finishWork() {
  Player::waitAll();
  Giant::waitAll();
  Reel::waitAll();
  actions::waitForJobs();
  Loader::waitAll();  // (the longest, with a large photo half read)
}

int takeShot(const CommandLine& line) {
  const std::wstring out = fullPath(line.shot);
  const bool measured = !line.measure.empty();
  if (line.library) return measured ? measureLibrary(out, fullPath(line.measure)) : shootLibrary(out, line.keys, line.at, line.every / 1000);
  if (line.path.empty()) return 2;
  return measured ? measureViewer(out, fullPath(line.measure), line.path) : shoot(out, line.keys, line.at, line.path);
}

int runShot(const CommandLine& line) {
  actions::gDry = true;
  Gfx::noCard = envIs(L"CHRONO2_DRIVER", L"warp");
  // A test never touches the user's own library: without a profile of its own it gets an empty
  // one in the temporary folder.
  if (!envSet(L"CHRONO2_PROFILE_DIR")) {
    wchar_t temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    const std::wstring dir = std::wstring(temp) + L"chrono2-prueba";
    CreateDirectoryW(dir.c_str(), nullptr);
    DeleteFileW((dir + L"\\library.json").c_str());
    SetEnvironmentVariableW(L"CHRONO2_PROFILE_DIR", dir.c_str());
  }
  const int code = takeShot(line);
  store().flush();
  finishWork();
  CoUninitialize();
  return code;
}

int runApp(const std::wstring& path) {
  HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\UMA.Chrono2");
  if (GetLastError() == ERROR_ALREADY_EXISTS && forward(single, path)) return 0;

  // (OLE, over COM: files are dragged out of the library.)
  OleInitialize(nullptr);
  const int code = App().run(path);
  // With the library saved, a Chrono launched now need not wait for the rest.
  store().flush();
  ReleaseMutex(single);
  finishWork();
  CloseHandle(single);
  OleUninitialize();
  CoUninitialize();
  return code;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
  // What the windows show goes ahead of the rest of the PC's work (and of reading the photos).
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

  const CommandLine line = readCommandLine();
  if (line.cursors) return checkPointers(*line.cursors);
  if (const std::optional<int> code = runFileCheck(line.args)) return *code;
  if (!line.shot.empty()) return runShot(line);
  return runApp(line.path);
}
