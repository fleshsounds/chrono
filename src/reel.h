// An animation too long to hold whole (Decoded::streamed), as it plays: the viewer has its first frame,
// and a thread with the file in memory composes the rest one by one, at full size, a few ahead of the one
// on show, and takes them to the graphics card. The window never waits for a frame: one that is not ready
// leaves the one before on show a little longer.
#pragma once

#include "image.h"

constexpr UINT WM_APP_REEL = WM_APP + 14;  // a frame is ready (Reel::next)

class Reel {
 public:
  Reel(HWND hwnd, const std::wstring& path, std::shared_ptr<PhotoCard> card);
  ~Reel();  // (never waits: the thread ends by itself)
  Reel(const Reel&) = delete;
  Reel& operator=(const Reel&) = delete;

  // The next frame, with how long it stays in its delays; null while it is not ready, and for good once
  // the animation has played its laps.
  std::unique_ptr<Decoded> next();
  void inMemory();  // the window cannot open what is on the card: the pixels from now on

  static void waitAll();  // before the process ends

 private:
  struct State;
  std::shared_ptr<State> state_;
};
