// The library's sounds and the music of "Acerca de Chrono" (Chrono 1's src/lib/sounds.ts, with its
// rules and levels). Each has a day version, for the light theme, and a night one. They come inside
// the exe as Ogg Opus files (res/sounds.rc), are decoded on a thread ahead of their first use and
// mixed from memory on another one (WASAPI), so the window never waits for them. Only the library
// makes sounds.
#pragma once

#include "settings.h"

enum class Cue {
  Startup,       // with the day's intro: one of three a day
  Hover,         // a photo of the grid reached with the mouse or the keys: three takes
  Click,
  Favorite,
  Unfavorite,
  Remove,        // an album deleted, a folder or a photo taken out
  Error,
  HideBar,
  ShowBar,
  ViewerClosed,  // the library is back
  Lift,          // in the side bar: picked up to drag,
  Shift,         // the others making way for it (three takes),
  Drop,          // and landing in a new place
};

namespace sounds {

// Takes the theme, Sonidos and Volumen; the first time it starts everything up. Cheap: the library
// calls it on every frame and before each sound.
void follow(const Settings& s);
void play(Cue cue);
// The day's startup sound has to start on the same frame as the intro's letters: it is asked for
// ahead, and ready once it is decoded and the sound device runs (or there is none).
void prepareStartup();
bool startupReady();
// The tune of the day, looping while "Acerca de Chrono" is open.
void music(bool on);
void stop();

// YYYY-MM-DD, here. A hidden test can be given another day in CHRONO2_TODAY; without one it has no
// intro (Library::startIntro).
std::string localDay();

// Chrono.exe --sounds <folder>: writes what each file decodes to and what the mixer makes of a few
// moments there, as raw 32-bit floats, for tools/check-sounds.py. Plays nothing.
int writeAll(const std::wstring& folder);

}  // namespace sounds
