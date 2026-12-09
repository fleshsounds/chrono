// A photo too large to go to the graphics card in one piece (Decoded::giant): the viewer shows a
// small copy of the whole of it, and over that the pieces in view, sharp. Its pixels are read once,
// from top to bottom, on a thread, into memory Windows may page out: at full size and halved again
// and again down to just above the small copy's size. Another thread copies out the 512 px pieces
// the viewer asks for, each with a 1 px rim of its neighbors, so pieces drawn side by side leave no
// seam. The window never waits for either.
#pragma once

#include "common.h"

#include <atomic>
#include <memory>
#include <vector>

constexpr UINT WM_APP_TILE = WM_APP + 12;  // wParam: the Giant's id; lParam: Tile* (the window takes ownership)
constexpr UINT kTile = 512;

struct TileKey {
  int level = 0, x = 0, y = 0;
  bool operator<(const TileKey& o) const {
    return level != o.level ? level < o.level : y != o.y ? y < o.y : x < o.x;
  }
  bool operator==(const TileKey& o) const { return level == o.level && x == o.x && y == o.y; }
};

struct Tile {
  TileKey key;
  UINT w = 0, h = 0;      // with its rim
  UINT left = 0, top = 0; // the rim before its first pixel: 0 at the photo's edge, else 1
  std::vector<uint8_t> bgra;  // premultiplied, w * 4 bytes a row
};

class Giant {
 public:
  // `side`: the longer side of the small copy the viewer already has; no level that small is kept.
  Giant(HWND hwnd, const std::wstring& path, UINT width, UINT height, UINT side);
  ~Giant();  // (never waits: the threads end by themselves)
  Giant(const Giant&) = delete;
  Giant& operator=(const Giant&) = delete;

  const std::wstring& path() const { return path_; }
  WPARAM id() const { return id_; }
  int levels() const;                // 0 when there was no memory for it: the small copy is all there is
  UINT widthOf(int level) const;
  UINT heightOf(int level) const;
  bool failed() const;               // the file could not be read to its end
  // The pieces wanted now, the first one first, in place of those asked for before. One that was
  // sent and not yet taken is not sent again.
  void want(const std::vector<TileKey>& keys);
  void taken(const TileKey& key);    // the window has it (or dropped it): it may be asked for again
  void forget();                     // nothing sent is held any more (the graphics card was reset)

  static void waitAll();             // before the process ends

  struct State;

 private:
  std::wstring path_;
  WPARAM id_ = 0;
  std::shared_ptr<State> state_;
};
