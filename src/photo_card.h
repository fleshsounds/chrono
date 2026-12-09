// The photos' way to the graphics card, on the loader's threads: with a device of its own, so the
// window never waits for a large photo.
#pragma once

#include "image.h"

#include <atomic>

class PhotoCard {
 public:
  ~PhotoCard();
  void start(LUID adapter) { adapter_ = adapter; }
  void warm();  // makes its device, while the first photo is read
  // Takes the photo's pixels to the card and lets them go: each frame, and for a still photo the
  // smaller copies it is drawn from (a light copy has none). It goes a piece at a time, and before
  // each one asks `ahead`: while the photo is only read ahead of time it gives way to the window's
  // frames and to the photos the window waits for, and from the moment it is awaited it hurries.
  // False when the card cannot (the pixels stay). It stops, with false, once `stale` says nobody
  // waits for it.
  bool take(Decoded& d, const std::function<bool()>& ahead, const std::function<bool()>& stale);

 private:
  struct Run;  // one photo on its way
  bool ready();
  bool turn(const Run& run);
  bool make(const Run& run, UINT w, UINT h, CardLevel& out);
  bool wait();
  bool fill(Run& run, const CardLevel& level, const std::vector<uint8_t>& pixels);
  bool halve(Run& run, const CardLevel& from, const CardLevel& to);

  LUID adapter_{};
  std::mutex mutex_;  // the loader's threads take turns, a piece each
  ComPtr<ID3D11Device> device_;
  ComPtr<ID3D11DeviceContext> immediate_;
  ComPtr<IDXGIDevice2> dxgi_;
  HANDLE done_ = nullptr;
  uint64_t made_ = 0;            // which device this is, counted as they are made
  int priority_ = 0;             // the card's, as last set
  std::atomic<int> urgent_{0};   // photos on their way that the window waits for
  ComPtr<ID2D1DeviceContext> dc_;
};
