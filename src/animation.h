// A picture that moves (a GIF, an animated WebP or an animated PNG), composed one frame at a time on
// its canvas. WIC gives a GIF's frames as they are stored; of the other two it gives the first, so
// theirs are taken from the file's own chunks, each decoded as a small file by itself.
#pragma once

#include "common.h"

class Animation {
 public:
  // The picture in `path`, already open in `decoder`; null when it does not move.
  static std::unique_ptr<Animation> open(const std::wstring& path, IWICBitmapDecoder* decoder);
  // The same from a copy of the file in memory: it can be moved or deleted meanwhile.
  static std::unique_ptr<Animation> openWhole(const std::wstring& path);
  virtual ~Animation() = default;

  UINT width() const { return width_; }
  UINT height() const { return height_; }
  size_t count() const { return count_; }
  int laps() const { return laps_; }  // how many times it plays (0: for ever)

  // Draws the next frame over what the one before leaves; false when it cannot be read.
  bool next();
  void rewind();  // to the first one again, on an empty canvas
  const std::vector<uint8_t>& canvas() const { return canvas_; }  // premultiplied BGRA, in sRGB
  int delay() const { return shown_.delay; }                      // of the frame just drawn, in ms

 protected:
  // What becomes of a frame before the next one is drawn.
  enum class After { Stays, Cleared, Undone };
  struct Frame {
    UINT left = 0, top = 0, width = 0, height = 0;
    int delay = 0;
    bool blended = true;  // over what there is, or in its place
    After after = After::Stays;
    std::vector<uint8_t> pixels;  // premultiplied BGRA
  };
  virtual bool read(size_t index, Frame& out) = 0;

  UINT width_ = 0, height_ = 0;
  size_t count_ = 0;
  int laps_ = 0;

 private:
  void clear(const Frame& frame);
  void draw(const Frame& frame);

  std::vector<uint8_t> canvas_, before_;  // `before_`: as it was before a frame that is undone
  Frame shown_;
  size_t next_ = 0;
};
