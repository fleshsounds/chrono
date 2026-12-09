// Reading photos (WIC on a worker thread), their EXIF, and listing their folder.
#pragma once

#include "common.h"

#include <condition_variable>
#include <deque>
#include <list>
#include <mutex>
#include <thread>

// A file of a folder, as the viewer goes through it.
struct Entry {
  std::wstring path;  // as given (no \\?\ prefix unless the path needs it)
  std::wstring name;
  std::wstring ext;   // lower case, without the dot
  uint64_t size = 0;
  int64_t modified = 0;  // seconds since 1970
};

// What the info panel shows from EXIF; empty fields are left out.
struct Camera {
  std::wstring make, model, lens, taken;  // taken as "YYYY:MM:DD HH:MM:SS"
  double aperture = 0, exposure = 0, focal = 0;
  int iso = 0;
};

// A copy of a photo on the graphics card, made on a device of the loader's (photo_card.h).
struct CardLevel {
  UINT w = 0, h = 0;
  ComPtr<ID3D11Texture2D> texture;
  HANDLE handle = nullptr;  // what the window's own device opens it with (Gfx::shared)
};

// A decoded photo, handed from the worker to the window.
struct Decoded {
  uint64_t ticket = 0;
  std::wstring path;
  bool ok = false;
  std::wstring error;
  UINT width = 0, height = 0;          // stored pixels (before the EXIF orientation)
  std::vector<std::vector<uint8_t>> frames;  // premultiplied BGRA, one per GIF frame
  // The same already on the card, instead of `frames`: card[f][0] is the full size, and each next
  // one half as large (still photos only).
  std::vector<std::vector<CardLevel>> card;
  bool alpha = false;                  // some pixel is not opaque
  bool opaque = false;                 // a JPEG, where none can be
  // A light copy of the photo (decodePreview): its pixels are fewer than the whole photo's, which
  // will measure fullWidth × fullHeight.
  bool preview = false;
  UINT fullWidth = 0, fullHeight = 0;
  // A photo past what memory or the graphics card take in one piece: these pixels are a small copy
  // of the whole of it (kOverview on its longer side), the photo measures fullWidth × fullHeight,
  // and the viewer gets the pieces it shows sharp from a Giant (giant.h).
  bool giant = false;
  std::vector<int> delays;             // milliseconds per frame
  int orientation = 1;                 // EXIF 1–8
  bool svg = false;
  std::string svgText;
  float svgWidth = 0, svgHeight = 0;   // intrinsic size in CSS pixels
  Camera camera;
};

// A photo's pixels as it shows: upright, in sRGB and in straight (not premultiplied) BGRA, as the
// editor works on them.
struct Upright {
  UINT w = 0, h = 0;
  std::vector<uint8_t> bgra;  // rows of w * 4 bytes
};

// The folder of a photo, listed on a worker thread.
struct Scan {
  uint64_t ticket = 0;
  std::wstring folder;
  bool ok = false;
  std::vector<Entry> files;
};

bool isImage(const std::wstring& ext);
bool isVideo(const std::wstring& ext);
std::wstring mediaPattern();  // "*.jpg;*.jpeg;…", photos and videos, for Windows' open dialog
std::wstring extensionOf(const std::wstring& path);
std::wstring folderOf(const std::wstring& path);
std::wstring nameOf(const std::wstring& path);
// The path without the \\?\ prefix, as Explorer shows it.
std::wstring plainPath(const std::wstring& path);
// The same file, ignoring case and the \\?\ prefix.
inline bool samePath(const std::wstring& a, const std::wstring& b) {
  return CompareStringOrdinal(plainPath(a).c_str(), -1, plainPath(b).c_str(), -1, TRUE) == CSTR_EQUAL;
}
bool sameOnDisk(const std::wstring& a, const std::wstring& b);  // on disk, whatever the paths say
bool statFile(const std::wstring& path, Entry& out);
std::vector<Entry> listFolder(const std::wstring& folder, bool& ok);

class PhotoCard;

// Two workers that decode photos and take them to the graphics card. Results arrive as
// WM_APP_DECODED on `hwnd`.
class Loader {
 public:
  struct Want {
    std::wstring path;
    uint64_t ticket = 0;
    bool inMemory = false;  // the window could not open what is on the card: its pixels, then
    bool preview = false;   // its light copy, not the whole photo
    bool gentle = false;    // awaited, but with its light copy on show: no need to hurry
  };
  Loader();
  ~Loader();
  // `previewSide`: the longer side a light copy is made for, in pixels.
  void start(HWND hwnd, UINT maxSide, LUID adapter, UINT previewSide);
  void stop();
  // The photos wanted now, the first one first, in place of those asked for before: one being read
  // goes on if it is still wanted, and otherwise stops as soon as it can.
  void want(std::vector<Want> photos);
  void renew(const std::wstring& path);  // the file was written: what is being read of it is not it
  void scan(const std::wstring& folder, uint64_t ticket);  // WM_APP_SCANNED

 private:
  struct Job {
    bool scan = false;
    Want photo;
    bool stale = false;  // (while it is read) nobody waits for it
  };
  void run(bool first);

  HWND hwnd_ = nullptr;
  UINT maxSide_ = 16384, previewSide_ = 1200;
  std::unique_ptr<PhotoCard> card_;
  std::vector<std::thread> threads_;
  std::mutex mutex_;
  std::condition_variable wake_;
  std::deque<Job> jobs_;
  std::list<Job> reading_;
  bool quit_ = false;
};

// `stale`, asked now and then, stops it (the photo comes back not ok).
Decoded* decode(const std::wstring& path, UINT maxSide, const std::function<bool()>& stale);
// A light copy of a still photo, to show at once while the whole of it is read: about `side` pixels
// on its longer side (a JPEG comes at a half, a quarter or an eighth, in a fraction of the time),
// never enlarged, and as it is stored (not upright), like the photo itself. A GIF's is its first frame,
// and an SVG's the drawing itself, which is light already.
Decoded* decodePreview(const std::wstring& path, UINT side, UINT maxSide);
// The longer side of a giant photo's small copy.
constexpr UINT kOverview = 4096;
// A photo's first frame at full size from top to bottom, `band` rows at a time, as the viewer shows
// it (premultiplied BGRA in sRGB, as stored: not upright): `where` gives the place for the rows from
// `y` on (null to stop there) and `done` hears of each band read. False when it stopped or failed.
bool readBands(const std::wstring& path, UINT band, const std::function<uint8_t*(UINT y, UINT rows)>& where,
               const std::function<void(UINT y, UINT rows)>& done);
// A thumbnail: the photo's first frame upright, its shorter side at most `side` pixels (an SVG's
// right at it).
Decoded* decodeThumb(const std::wstring& path, UINT side);
// The small picture kept inside a photo, upright and in the photo's shape (not ok when it has none).
Decoded* decodeRough(const std::wstring& path);
// A JPEG read at a half, a quarter or an eighth of its size, the smallest still tw × th or more
// (null when it can't, or needn't).
ComPtr<IWICBitmapSource> reduced(IWICImagingFactory* f, const ComPtr<IWICBitmapFrameDecode>& frame, UINT w, UINT h,
                                 UINT tw, UINT th);
// The whole photo at full size, for the editor; an error to show, or an empty string.
std::wstring decodeUpright(const std::wstring& path, Upright& out);
// A copy `w` × `h` (smaller), smoothed.
bool shrink(const Upright& photo, UINT w, UINT h, Upright& out);
// WIC for this thread, and the EXIF orientation (1–8) of a decoded frame.
IWICImagingFactory* wicFactory();
// A worker lets go of it before it ends: let go as the thread exits, Media Foundation (AVIF) may
// wait there forever, and Chrono with it.
void releaseWic();
int exifOrientation(IWICBitmapFrameDecode* frame, const GUID& container);
// File APIs take long paths with the \\?\ prefix.
std::wstring longPath(const std::wstring& p);
