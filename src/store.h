// Chrono 2's own library: Recientes, Favoritos, the albums, the folders and how the library window
// was left, in %APPDATA%\UMA Applications\Chrono 2\library.json (or CHRONO2_PROFILE_DIR). It is
// apart from Chrono 1's on purpose: neither version touches the other's.
#pragma once

#include "common.h"
#include "library_file.h"
#include "settings.h"

#include <map>
#include <optional>

// From the threads that read and write library.json to each of Chrono's windows; wParam: a StoreNews.
constexpr UINT WM_APP_STORE = WM_APP + 30;
enum class StoreNews {
  Read,    // the file, held by another program until now, was read: `catchUp`
  Saving,  // what changes cannot be saved, or can again: `notice`
};

struct Album {
  std::wstring id;
  std::wstring name;
  std::vector<std::wstring> paths;  // in the order added
};

struct WindowSpot {
  int x = 0, y = 0, w = 0, h = 0;  // the restored bounds, in physical pixels
  bool maximized = false;
  bool saved = false;
};

class Store {
 public:
  std::vector<std::wstring> recents;    // the last opened first, at most 100
  std::vector<std::wstring> favorites;  // in the order added
  std::vector<std::wstring> folders;    // the bar's order
  std::vector<Album> albums;            // the bar's order
  // The order picked by the title of Favoritos, an album or a folder: "name", "size" or "type"
  // (none: the default, the last added or the newest first). Keyed "favorites", "album:<id>" or
  // "folder:<path>".
  std::map<std::wstring, std::wstring> orders;
  std::vector<std::wstring> blocks{L"albums", L"folders", L"library"};
  std::vector<std::wstring> sections{L"recent", L"favorites"};
  bool navHidden = false, navFolded = false;
  std::wstring thumbs = L"medium";  // small, medium, large
  std::wstring lastTab;
  std::wstring introDay;  // the local day the intro last played, YYYY-MM-DD
  WindowSpot window;
  // Where each long video was left, in seconds: the last one first, at most 200.
  std::vector<std::pair<std::wstring, double>> resume;
  // Ajustes, once something was changed in Chrono 2; until then they are Chrono 1's (loadSettings).
  std::optional<Settings> settings;

  // A file that is there but cannot be read (another program has it) is tried again on a thread of its
  // own, and nothing is saved until it is read: what changes meanwhile is added to it then.
  void load();
  void catchUp();      // on StoreNews::Read
  void save() const;   // (on a thread of its own: `flush` waits for it)
  void flush() const;  // before Chrono ends
  bool unread() const { return unread_; }
  // What is wrong with the file, to show for as long as it lasts, or an empty string; and the last one a
  // window showed.
  std::wstring notice() const;
  std::wstring told;

  void visit(const std::wstring& path);  // opened: first in Recientes
  // Albums (Chrono 1's rules): a name is trimmed, at most 60 letters and no other album's, ignoring
  // case. On a refused name these return its reason, to show; otherwise an empty string.
  std::wstring createAlbum(const std::wstring& name, const std::vector<std::wstring>& paths, std::wstring& id);
  std::wstring renameAlbum(const std::wstring& id, const std::wstring& name);
  void deleteAlbum(const std::wstring& id);  // only the album goes; its photos stay where they are
  void addToAlbum(const std::wstring& id, const std::vector<std::wstring>& paths);
  void removeFromAlbum(const std::wstring& id, const std::wstring& path);
  void removeFolder(const std::wstring& path);  // only the library forgets it
  bool favorite(const std::wstring& path) const;
  void setFavorite(const std::wstring& path, bool on);
  Album* album(const std::wstring& id);
  double resumeAt(const std::wstring& path) const;           // 0: from the start
  bool setResume(const std::wstring& path, double at);       // 0 forgets it; false when nothing changed

 private:
  void take(library_file::Found found, const std::string& text);
  bool parse(const std::string& text);
  void add(const Store& later);
  bool unread_ = false;
  std::wstring keptAside_;  // where the damaged file went, when it was
};

Store& store();
