// How wide each photo or video is for its height, upright: what the mosaic lays its rows out with
// before any thumbnail is there, so a card is born in its own shape and the rows do not move as
// the thumbnails come. It is read from the file's header (a third of a millisecond for a photo;
// a video's from its MP4, MOV or Matroska header) on a thread of its own, in the order asked, and
// kept on disk with the thumbnails, so a folder is read only the first time. An SVG's, and that of
// a video of another kind, come from their thumbnail (`learn`).
#pragma once

#include "common.h"
#include "image.h"

#include <condition_variable>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

constexpr UINT WM_APP_SHAPES = WM_APP + 13;  // lParam: Shapes::News* (the window takes ownership)

class Shapes {
 public:
  using News = std::vector<std::pair<uint64_t, float>>;
  ~Shapes() { stop(); }
  void start(HWND hwnd);
  void stop();  // saves what was learned
  // (These three are the window's thread's alone.)
  float of(const Entry& e) const;  // 0 while it is not known
  bool learn(const Entry& e, float shape);  // true when it is news
  void take(News* news);
  // The files whose shape is wanted, in this order, in place of what was asked for before.
  void want(const std::vector<Entry>& files);

 private:
  void run();
  HWND hwnd_ = nullptr;
  struct Asked {
    uint64_t id = 0;
    std::wstring path;
    bool video = false;
  };
  std::unordered_map<uint64_t, float> known_;
  std::unordered_set<uint64_t> unread_;  // videos whose header gave no shape: not asked for again
  bool changed_ = false;
  std::thread thread_;
  std::mutex mutex_;
  std::condition_variable wake_;
  std::vector<Asked> queue_;  // the next one is its last
  bool quit_ = false;
};
