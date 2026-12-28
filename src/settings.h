// Ajustes. Chrono 2 keeps its own, in its library.json (store.h); until something is changed there
// they are the ones Chrono 1 has in its own file, which is only read.
#pragma once

#include "common.h"

struct Json;

struct Settings {
  // General.
  Language language = Language::English;
  enum class Theme { System, Light, Dark } theme = Theme::System;
  bool reduceMotion = false;  // Animaciones off (the header's waves go too)
  bool skipIntro = false;     // Saludo animado al empezar el día off
  bool muteSounds = false;    // Efectos de sonido off
  float soundVolume = 1;      // Volumen of the library's sounds and music
  // Biblioteca.
  bool solidLibrary = false;    // Efecto vidrio › Desactivado
  bool clearGlass = false;      // Efecto vidrio › Cristal (kept while it is off)
  bool solidMaximized = false;  // Quitar el vidrio al maximizar
  bool hideFormat = false, showNames = false;  // the cards' labels
  bool cropThumbs = false;  // the cards all one size, their photos cut to fit, in place of the mosaic
  bool hoverVideos = false;     // Reproducir los videos al pasar el mouse
  enum class Start { Recent, Favorites, Last } startTab = Start::Recent;
  // Visor.
  bool opaque = false;            // Oscurecer el fondo at 100 %: on black
  float dim = 0.65f;              // Oscurecer el escritorio (30–95 %)
  bool keepOnBackdrop = false;    // a click on the backdrop doesn't close
  bool controlsAlways = false;    // Botones del visor › Siempre visibles
  bool wheelNavigates = false;    // Rueda del mouse › Cambiar de foto (Ctrl zooms)
  bool doubleClickZooms = false;  // Doble clic: zoom instead of the concentrated mode
  bool fillSmall = false;         // Ajustar fotos pequeñas a la pantalla
  int slideSeconds = 4;           // Tiempo por foto en la presentación (2–15)
  bool noAutoplay = false;        // Videos: wait for Reproducir
  bool noResume = false;          // Videos: each one from the start
  enum class AfterEnd { Stop, Repeat, Next } videoEnd = AfterEnd::Stop;

  // What they come to on this PC, worked out by loadSettings.
  bool dark = false;  // the theme, Sistema being Windows' own
  bool calm = false;  // Animaciones off, or Windows' reduced motion
};

Settings loadSettings();
// Changed in Ajustes: saved at once, and from then on Chrono 1's no longer count.
void saveSettings(const Settings& s);
// As library.json holds them, with Chrono 1's names (`theme`, `opaque` and `settings`).
Settings readSettings(const Json& library);
std::string writeSettings(const Settings& s);

// The viewer's order ("Ordenar por"), kept between sessions.
enum class SortKey { Name, Modified, Size, Format };
struct SortOrder {
  SortKey key = SortKey::Name;
  bool descending = false;
};
SortOrder loadOrder();
void saveOrder(SortOrder order);

// A video's sound, kept between sessions (Chrono 1 keeps its own). The hidden tests neither read
// nor write what the user left.
struct Sound {
  double volume = 1;  // up to 2 with the boost
  bool muted = false, boost = false;
};
Sound loadSound();
void saveSound(const Sound& sound);
// Al terminar › En orden aleatorio.
bool loadShuffle();
void saveShuffle(bool on);
