// What the right-click menus of the library and the viewer do with a photo through Windows
// (Chrono 1's fileActions.ts, shell.rs and media::export): copy it or its path, save a copy
// (maybe smaller), print it, open it with another program, or make it the wallpaper. None of it
// changes the photo.
#pragma once

#include "common.h"

struct Frame;  // player.h

// The end of a job that runs on a worker: lParam is an ActionDone* (the window takes ownership).
constexpr UINT WM_APP_ACTION = WM_APP + 5;
struct ActionDone {
  std::wstring error;  // what went wrong, to show; empty when it worked
  std::wstring done;   // what to say when it worked ("Imagen copiada."), maybe empty
};

namespace actions {

// The hidden test modes set it: nothing reaches Windows (no dialog, printer, clipboard or
// wallpaper), and each action answers as if it had worked.
extern bool gDry;
// A window's class: a test's has one of its own, so a Chrono started meanwhile never hands its photo to
// a hidden window.
inline std::wstring windowClass(const wchar_t* name) { return gDry ? std::wstring(name) + L".Test" : name; }
// The mouse held while something is dragged, and the pointer's shape. In the hidden tests the
// user's own mouse is left alone: the hold is only remembered.
void holdMouse(HWND hwnd);
bool holdsMouse(HWND hwnd);
void freeMouse(HWND hwnd);
void pointer(HCURSOR cursor);
// The pixels per inch of the window's screen, or of the main one with none. A hidden test may ask for
// another scale: CHRONO2_SCALE=150.
UINT dpiOf(HWND hwnd);
// Whether a hidden test's window has the user's keyboard or mouse, which it never should.
bool intrudes(HWND hwnd);

// The jobs that go on by themselves on a worker, from the moment they are asked for: Chrono waits for
// them before it ends, once its windows are gone (two minutes at most).
void jobBegins();
void jobEnds();
void waitForJobs();

bool decodable(const std::wstring& ext);  // Chrono can re-encode and resize it
bool wallpaperable(const std::wstring& ext);

// Each posts an ActionDone to `reply` when it ends.
void copyImage(HWND reply, const std::wstring& path);
// A video's frame: copied, or saved as a PNG where Windows' dialog says (named after the video and the
// second).
void copyFrame(HWND reply, std::unique_ptr<Frame> frame);
void saveFrame(HWND owner, const std::wstring& video, double at, std::unique_ptr<Frame> frame);
// The photo whole, as Windows' «Ajustar» shows it (with bands where its shape is not the screen's).
void setWallpaper(HWND reply, const std::wstring& path);
// A part of the photo as the viewer shows it, `turn` quarter turns clockwise from upright, in
// fractions of that: cut out on a worker at the size the largest screen needs, and made the
// wallpaper of every screen, filling it («Rellenar»), or whole (`whole`, «Ajustar»). In a test
// (gDry) it is written to CHRONO2_WALLPAPER_TO, if set.
struct WallPart {
  double x = 0, y = 0, w = 1, h = 1;
  int turn = 0;
};
void setWallpaperPart(HWND reply, const std::wstring& path, WallPart part, bool whole);
// Asks where with Windows' dialog (on `owner`), then writes on a worker: a copy of the photo, or
// one `width` pixels wide (0: its own size). False when the dialog was cancelled.
// (`path` is a copy: the window may go on to another photo while the dialog is up.)
bool saveAs(HWND owner, std::wstring path, UINT width);

// Where to write a copy of an edited photo ("Guardar copia"): false when the dialog was closed, or with
// `error` when it never came.
bool pickCopy(HWND owner, const std::wstring& photo, std::wstring& dest, std::wstring& error);

// The files carried out of the window to be dropped on another program or folder, as from Explorer:
// they are offered as Explorer offers them and only to be copied, so nothing is moved or deleted.
// What follows the mouse is Chrono's own: the thumbnail given (premultiplied BGRA, w × h; none: a
// plain card) with rounded corners, and how many files go when they are several, in the accent. It
// comes back when the files are dropped or the drag is given up, with the window's other messages
// answered meanwhile; true when they were dropped somewhere. The main thread's, with OLE started
// (OleInitialize).
bool dragOut(HWND hwnd, const std::vector<std::wstring>& paths, UINT w, UINT h, const std::vector<uint8_t>& pixels,
             D2D1_COLOR_F accent, D2D1_COLOR_F onAccent);
// Test mode (Chrono.exe --dragdata <report.txt> <file>...): what those files would be offered as,
// written as a text file, with no drag and no mouse.
int checkDrag(const std::wstring& report, const std::vector<std::wstring>& paths);
// Test mode (Chrono.exe --dragpicture <png> <photo> <count> <scale> <dark: 0 or 1>): the picture that
// would follow the mouse for that photo, as a PNG.
int checkDragPicture(const std::wstring& png, const std::wstring& photo, size_t count, float scale,
                     D2D1_COLOR_F accent, D2D1_COLOR_F onAccent);

// These answer at once: an error to show, or an empty string.
std::wstring copyPath(HWND owner, const std::wstring& path);
std::wstring print(const std::wstring& path);
std::wstring openWith(const std::wstring& path);
std::wstring defaultApps();  // Windows' page to open photos and videos always with Chrono
// What the installer wrote in Windows' menus and lists ("Open with Chrono", "Chrono image"), in the
// language of Ajustes. On a thread of its own, and only where it says something else.
void nameInWindows();
// What "Guardar como" writes once the place is chosen (also the test mode's --export): an error,
// or an empty string.
std::wstring exportTo(const std::wstring& path, const std::wstring& dest, UINT width);
// The photo's size as it shows (upright).
bool imageSize(const std::wstring& path, UINT& width, UINT& height, std::wstring& error);

}  // namespace actions
