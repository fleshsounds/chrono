// The keyboard's media keys and Windows' media panel (the one by the volume): what plays and where it
// is goes to them through the window's SystemMediaTransportControls, and what they ask comes back as
// a message.
#pragma once

#include "common.h"

constexpr UINT WM_APP_MEDIA = WM_APP + 10;  // wParam: a MediaKey; lParam: milliseconds, for Seek

enum class MediaKey { None, Play, Pause, Toggle, Stop, Next, Previous, Forward, Back, Seek };

// The media key a WM_APPCOMMAND carries, or None for the rest (the volume's stay Windows').
MediaKey mediaKeyOf(LPARAM appCommand);

class MediaControls {
 public:
  MediaControls();
  ~MediaControls();
  struct State {
    std::wstring title;
    bool playing = false, neighbors = false;  // neighbors: there is a next and a previous
    double time = 0, duration = 0, rate = 1;
  };
  // Tells Windows, when something it shows changed.
  void update(HWND hwnd, const State& state);
  void clear();  // no video on show: the keys are another program's

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
