#include "settings.h"

#include "actions.h"
#include "json.h"
#include "store.h"

#include <shlobj.h>

#include <fstream>

namespace {

// Chrono 1's, only ever read.
std::wstring libraryFile() {
  wchar_t env[MAX_PATH];
  if (GetEnvironmentVariableW(L"CHRONO_PROFILE_DIR", env, MAX_PATH)) return std::wstring(env) + L"\\library.json";
  PWSTR roaming = nullptr;
  std::wstring path;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &roaming)))
    path = std::wstring(roaming) + L"\\app.uma.chrono\\library.json";
  CoTaskMemFree(roaming);
  return path;
}

bool windowsDark() {
  DWORD light = 1, size = sizeof light;
  RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
               L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
  return light == 0;
}

bool windowsCalm() {
  BOOL animations = TRUE;
  SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animations, 0);
  return !animations;
}

const wchar_t* kKey = L"Software\\UMA Applications\\Chrono 2";

DWORD readNumber(const wchar_t* name, DWORD none) {
  DWORD value = none, size = sizeof value;
  if (actions::gDry || RegGetValueW(HKEY_CURRENT_USER, kKey, name, RRF_RT_REG_DWORD, nullptr, &value, &size)) return none;
  return value;
}

void writeNumbers(std::initializer_list<std::pair<const wchar_t*, DWORD>> values) {
  HKEY h;
  if (actions::gDry || RegCreateKeyExW(HKEY_CURRENT_USER, kKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &h, nullptr)) return;
  for (auto& [name, value] : values)
    RegSetValueExW(h, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof value);
  RegCloseKey(h);
}

}  // namespace

Settings readSettings(const Json& lib) {
  Settings s;
  const std::string theme = lib["theme"].string();
  s.theme = theme == "dark" ? Settings::Theme::Dark : theme == "light" ? Settings::Theme::Light : Settings::Theme::System;
  s.solidLibrary = lib["opaque"].boolean();
  const Json& set = lib["settings"];
  // ("Ondas en la barra", of older files, joined Animaciones.)
  s.reduceMotion = set["reduceMotion"].boolean() || set["hideWaves"].boolean();
  s.skipIntro = set["skipIntro"].boolean();
  s.muteSounds = set["muteSounds"].boolean();
  s.soundVolume = float(std::clamp(set["soundVolume"].number(100), 0.0, 100.0) / 100.0);
  s.clearGlass = set["clearGlass"].boolean();
  s.solidMaximized = set["solidMaximized"].boolean();
  s.hideFormat = set["hideFormat"].boolean();
  s.showNames = set["showNames"].boolean();
  s.cropThumbs = set["cropThumbs"].boolean();
  s.hoverVideos = set["hoverVideos"].boolean();
  const std::string start = set["startTab"].string();
  s.startTab = start == "favorites" ? Settings::Start::Favorites : start == "last" ? Settings::Start::Last : Settings::Start::Recent;
  s.opaque = set["opaqueViewer"].boolean();
  s.dim = float(std::clamp(set["viewerDim"].number(65), 30.0, 95.0) / 100.0);
  s.keepOnBackdrop = set["keepOnBackdrop"].boolean();
  // ("Mantener la barra del visor", of older files, became Botones del visor.)
  const std::string controls = set["viewerControls"].string();
  s.controlsAlways = controls == "always" || (controls.empty() && set["keepToolbar"].boolean());
  s.wheelNavigates = set["wheel"].string() == "navigate";
  s.doubleClickZooms = set["doubleClick"].string() == "zoom";
  s.fillSmall = set["fillSmall"].boolean();
  s.slideSeconds = int(std::clamp(set["slideSeconds"].number(4), 2.0, 15.0));
  s.noAutoplay = set["noAutoplay"].boolean();
  s.noResume = set["noResume"].boolean();
  const std::string end = set["videoEnd"].string();
  s.videoEnd = end == "loop" ? Settings::AfterEnd::Repeat : end == "next" ? Settings::AfterEnd::Next : Settings::AfterEnd::Stop;
  return s;
}

std::string writeSettings(const Settings& s) {
  std::string out;
  auto add = [&](const char* name, const std::string& value) {
    out += std::string(out.empty() ? "" : ",") + "\"" + name + "\":" + value;
  };
  auto flag = [&](const char* name, bool on) { add(name, on ? "true" : "false"); };
  auto number = [&](const char* name, double n) { add(name, std::to_string(std::lround(n))); };
  auto word = [&](const char* name, const char* value) { add(name, std::string("\"") + value + "\""); };
  flag("reduceMotion", s.reduceMotion);
  flag("skipIntro", s.skipIntro);
  flag("muteSounds", s.muteSounds);
  number("soundVolume", s.soundVolume * 100);
  flag("clearGlass", s.clearGlass);
  flag("solidMaximized", s.solidMaximized);
  flag("hideFormat", s.hideFormat);
  flag("showNames", s.showNames);
  flag("cropThumbs", s.cropThumbs);
  flag("hoverVideos", s.hoverVideos);
  word("startTab", s.startTab == Settings::Start::Favorites ? "favorites" : s.startTab == Settings::Start::Last ? "last" : "recent");
  flag("opaqueViewer", s.opaque);
  number("viewerDim", s.dim * 100);
  flag("keepOnBackdrop", s.keepOnBackdrop);
  word("viewerControls", s.controlsAlways ? "always" : "auto");
  word("wheel", s.wheelNavigates ? "navigate" : "zoom");
  word("doubleClick", s.doubleClickZooms ? "zoom" : "fullscreen");
  flag("fillSmall", s.fillSmall);
  number("slideSeconds", s.slideSeconds);
  flag("noAutoplay", s.noAutoplay);
  word("videoEnd", s.videoEnd == Settings::AfterEnd::Repeat ? "loop" : s.videoEnd == Settings::AfterEnd::Next ? "next" : "stop");
  flag("noResume", s.noResume);
  const char* theme = s.theme == Settings::Theme::Dark ? "dark" : s.theme == Settings::Theme::Light ? "light" : "system";
  return std::string("  \"theme\": \"") + theme + "\",\n  \"opaque\": " + (s.solidLibrary ? "true" : "false") +
         ",\n  \"settings\": {" + out + "}";
}

Settings loadSettings() {
  Settings s;
  if (store().settings) {
    s = *store().settings;
  } else {
    Json lib;
    std::ifstream in(libraryFile(), std::ios::binary);
    if (in) {
      std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      Json::parse(text, lib);
    }
    s = readSettings(lib);
  }
  s.dark = s.theme == Settings::Theme::Dark || (s.theme == Settings::Theme::System && windowsDark());
  s.calm = s.reduceMotion || windowsCalm();
  return s;
}

void saveSettings(const Settings& s) {
  store().settings = s;
  store().save();
}

SortOrder loadOrder() {
  const DWORD key = readNumber(L"ViewerOrder", 0);
  return key <= 3 ? SortOrder{SortKey(key), readNumber(L"ViewerDescending", 0) != 0} : SortOrder{};
}

void saveOrder(SortOrder order) {
  writeNumbers({{L"ViewerOrder", DWORD(order.key)}, {L"ViewerDescending", order.descending}});
}

Sound loadSound() {
  Sound s;
  s.boost = readNumber(L"VideoBoost", 0) != 0;
  s.volume = std::min<DWORD>(readNumber(L"VideoVolume", 100), s.boost ? 200 : 100) / 100.0;
  s.muted = readNumber(L"VideoMuted", 0) != 0;
  return s;
}

void saveSound(const Sound& s) {
  writeNumbers({{L"VideoVolume", DWORD(std::lround(s.volume * 100))}, {L"VideoMuted", s.muted}, {L"VideoBoost", s.boost}});
}

bool loadShuffle() { return readNumber(L"VideoShuffle", 0) != 0; }
void saveShuffle(bool on) { writeNumbers({{L"VideoShuffle", on}}); }
