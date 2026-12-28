// The library's thumbnails: made on worker threads (a third of the PC's, two to six)
// and kept on disk (as Chrono 1's image cache) so a card that comes back has its photo at once. The
// window says which cards wait, the most urgent first, each time that changes (`want`): what is on
// screen now always goes before what was. Each one passes twice: first what is quick (the thumbnail
// kept on disk, or the small picture a camera leaves inside the photo, sent as a rough one), for
// every card that waits, and only then what is slow (reading the photo itself, or a video's
// frame). With no card waiting, the threads make and keep the thumbnails of the rest of the tab on
// show (`rest`), so scrolling on finds them on disk.
#pragma once

#include "image.h"

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <set>
#include <thread>

constexpr UINT WM_APP_THUMB = WM_APP + 3;  // lParam: Thumb* (the window takes ownership)

struct Thumb {
  uint64_t ticket = 0;
  std::wstring key;  // path|size|modified
  bool ok = false;
  bool rough = false;  // the small picture kept inside the photo: its own thumbnail follows
  UINT width = 0, height = 0;
  std::vector<uint8_t> pixels;  // premultiplied BGRA
  double duration = 0;  // a video's, in seconds
};

// The shorter side of a thumbnail, in pixels: a large card at 150 % still gets its own pixels.
constexpr UINT kThumbSide = 360;
// How a thumbnail is kept in the cache.
constexpr const wchar_t* kCacheType = L"jpg";

std::wstring thumbKey(const Entry& e);

class Thumbs {
 public:
  struct Job {
    Entry file;
    uint64_t ticket = 0;  // the card's, new each time it starts to wait
    std::wstring key;     // (filled in here)
  };
  void start(HWND hwnd);
  void stop();
  // The cards that wait for their thumbnail, the most urgent first, in place of those said before
  // (one being made is finished all the same, and kept).
  void want(std::vector<Job> jobs);
  // Every file of the tab on show (none: the window is hidden), for when no card waits: their
  // thumbnails are made and kept on disk, none sent to the window, the ones nearest the file at
  // `around` first and at most kRestReach either way.
  void rest(std::vector<Entry> files, size_t around);
  void around(size_t index);

 private:
  enum class Kind { Quick, Slow, Rest };
  bool take(bool quickOnly, Job& job, Kind& kind);
  void run(bool quickOnly);
  void makeRest(const Job& job);
  void pass(const Job& job, Kind kind);
  void post(Thumb* t);

  HWND hwnd_ = nullptr;
  std::vector<std::thread> threads_;
  std::mutex mutex_;
  std::condition_variable wake_;
  std::vector<Job> jobs_;  // the first one is the most urgent
  // By ticket: the cards that had their quick pass, the ones a thread works on, the ones sent.
  std::set<uint64_t> roughed_, busy_, finished_;
  std::set<std::wstring> making_;  // by key: the thumbnails being made, so none is made twice at once
  std::set<std::wstring> failed_;  // by key: files of the rest that gave none, not tried again
  std::vector<Entry> rest_;
  std::vector<char> restTaken_;
  size_t restLeft_ = 0, around_ = 0;
  double restSince_ = 0;  // when the rest was said, until it is all made (for the log)
  std::atomic<bool> quit_{false};
};

// How far from what is on show the thumbnails of the rest of a tab are made ahead of time: 3000
// files either way are some 200 MB of the cache.
constexpr size_t kRestReach = 3000;

// A file in the cache: where it goes (`type` is its extension: kCacheType for a thumbnail), and
// reading and writing a picture there (a JPEG, or a PNG by its extension). Any thread with COM.
std::wstring cachePath(const std::wstring& key, const wchar_t* type);
std::wstring thumbFile(const Entry& e);  // where its thumbnail is kept
bool readCached(const std::wstring& file, Thumb& t);
void writeCached(const std::wstring& file, const Thumb& t);

// Test mode (Chrono.exe --thumbs <folder> <report.txt>): how long each photo of a folder takes to
// become a thumbnail, to be kept and to be read back, written as a text file.
int benchThumbs(const std::wstring& folder, const std::wstring& report);

// Chrono 2's folders, created on first use with the cache inside: the local one holds the cache,
// the roaming one the library.
std::wstring localDataFolder();
std::wstring roamingDataFolder();
