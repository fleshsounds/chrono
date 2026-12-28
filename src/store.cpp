#include "store.h"

#include "json.h"
#include "thumbs.h"

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace {

constexpr size_t kMaxRecents = 100;
constexpr size_t kMaxResume = 200;  // videos whose place is kept
constexpr size_t kMaxAlbumName = 60;
constexpr uint64_t kFileTime1970 = 116444736000000000ull;  // 1970 in FILETIME's 100 ns ticks

// A file another program holds: read again this many times before there is a window, which is all an
// antivirus takes, and then from a thread of its own for as long as it takes.
constexpr int kFirstReads = 5;
constexpr DWORD kFirstReadsGapMs = 100, kLaterReadsGapMs = 250;
// And written again this many times before it is told that it cannot be.
constexpr int kWriteTries = 10;
constexpr std::chrono::milliseconds kWriteTriesGap{100};

std::wstring libraryFile() { return roamingDataFolder() + L"\\library.json"; }

DWORD gMainThread = 0;  // the windows' own

void tellWindows(StoreNews news) {
  EnumThreadWindows(gMainThread, [](HWND hwnd, LPARAM news) -> BOOL {
    wchar_t name[64] = L"";
    GetClassNameW(hwnd, name, 64);
    if (std::wstring_view(name).starts_with(L"UMA.Chrono2.")) PostMessageW(hwnd, WM_APP_STORE, WPARAM(news), 0);
    return TRUE;
  }, LPARAM(news));
}

// Reads the file once whoever holds it lets go of it.
class LateReader {
 public:
  struct Result {
    library_file::Found found;
    std::string text;
  };
  void start(const std::wstring& path) {
    std::thread([this, path] {
      Result result{library_file::Found::Held, {}};
      while (result.found == library_file::Found::Held) {
        Sleep(kLaterReadsGapMs);
        result.found = library_file::read(path, result.text);
      }
      {
        std::lock_guard lock(mutex_);
        result_ = std::move(result);
      }
      // (Again until it is taken: there may be no window yet.)
      while (waiting()) {
        tellWindows(StoreNews::Read);
        Sleep(kLaterReadsGapMs);
      }
    }).detach();
  }
  // What it read, once.
  std::optional<Result> take() {
    std::lock_guard lock(mutex_);
    return std::exchange(result_, std::nullopt);
  }

 private:
  bool waiting() {
    std::lock_guard lock(mutex_);
    return result_.has_value();
  }

  std::mutex mutex_;
  std::optional<Result> result_;
};
LateReader& lateReader() {
  static LateReader& r = *new LateReader;  // (never freed: its thread may still be waiting as Chrono ends)
  return r;
}

// The file is written on a thread of its own, the last one asked for: the disk takes several
// milliseconds to flush it, which every click on a switch of Ajustes used to wait for.
class Writer {
 public:
  ~Writer() {
    {
      std::lock_guard lock(mutex_);
      quit_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
  }
  void put(std::wstring path, std::string text) {
    std::lock_guard lock(mutex_);
    path_ = std::move(path);
    text_ = std::move(text);
    waiting_ = true;
    if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
    wake_.notify_all();
  }
  // Until what was asked for is on the disk.
  void flush() {
    std::unique_lock lock(mutex_);
    done_.wait(lock, [&] { return !waiting_ && !writing_; });
  }
  // Why the last one could not be written, or ERROR_SUCCESS.
  DWORD failure() {
    std::lock_guard lock(mutex_);
    return failure_;
  }

 private:
  void run() {
    for (;;) {
      std::wstring path;
      std::string text;
      {
        std::unique_lock lock(mutex_);
        wake_.wait(lock, [&] { return waiting_ || quit_; });
        if (!waiting_) return;
        path = std::move(path_);
        text = std::move(text_);
        waiting_ = false;
        writing_ = true;
      }
      const DWORD error = write(path, text);
      bool news = false;
      {
        std::lock_guard lock(mutex_);
        writing_ = false;
        if (!waiting_) {
          news = !error != !failure_;
          failure_ = error;
        }
      }
      done_.notify_all();
      if (news) tellWindows(StoreNews::Saving);
    }
  }
  // Tried again while it fails, as another program may hold the file for a moment, or until something
  // newer is to be written.
  DWORD write(const std::wstring& path, const std::string& text) {
    for (int tries = 1;; tries++) {
      const DWORD error = library_file::write(path, text);
      if (!error || tries == kWriteTries) return error;
      std::unique_lock lock(mutex_);
      if (wake_.wait_for(lock, kWriteTriesGap, [&] { return waiting_; })) return error;
    }
  }
  std::mutex mutex_;
  std::condition_variable wake_, done_;
  std::wstring path_;
  std::string text_;
  bool waiting_ = false, writing_ = false, quit_ = false;
  DWORD failure_ = ERROR_SUCCESS;
  std::thread thread_;
};
Writer& writer() {
  static Writer w;
  return w;
}

std::string jsonString(const std::wstring& w) {
  const std::string s = narrow(w);
  std::string out = "\"";
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          sprintf_s(buf, "\\u%04x", c);
          out += buf;
        } else {
          out += char(c);
        }
    }
  }
  return out + "\"";
}

std::string jsonList(const std::vector<std::wstring>& items) {
  std::string s = "[";
  for (size_t i = 0; i < items.size(); i++) s += (i ? "," : "") + jsonString(items[i]);
  return s + "]";
}

// The strings of a JSON list, each once.
std::vector<std::wstring> uniqueStrings(const Json& j) {
  std::vector<std::wstring> out;
  for (auto& it : j.items)
    if (it.type == Json::String && std::find(out.begin(), out.end(), widen(it.s)) == out.end())
      out.push_back(widen(it.s));
  return out;
}

// (One saved from a whole drive may have come with two bars after its colon.)
std::vector<std::wstring> uniquePaths(const Json& j) {
  std::vector<std::wstring> out;
  for (std::wstring path : uniqueStrings(j)) {
    if (path.size() > 3 && path.compare(1, 3, L":\\\\") == 0) path.erase(2, 1);
    if (std::find(out.begin(), out.end(), path) == out.end()) out.push_back(std::move(path));
  }
  return out;
}

// Keeps the known names of `fallback`, each once, in the saved order, and adds any left out.
std::vector<std::wstring> arranged(const Json& j, const std::vector<std::wstring>& fallback) {
  std::vector<std::wstring> out;
  for (auto& s : uniqueStrings(j))
    if (std::find(fallback.begin(), fallback.end(), s) != fallback.end()) out.push_back(s);
  for (auto& s : fallback)
    if (std::find(out.begin(), out.end(), s) == out.end()) out.push_back(s);
  return out;
}

}  // namespace

Store& store() {
  static Store s;
  return s;
}

void Store::load() {
  gMainThread = GetCurrentThreadId();
  std::string text;
  library_file::Found found = library_file::read(libraryFile(), text);
  for (int i = 1; i < kFirstReads && found == library_file::Found::Held; i++) {
    Sleep(kFirstReadsGapMs);
    found = library_file::read(libraryFile(), text);
  }
  take(found, text);
}

void Store::take(library_file::Found found, const std::string& text) {
  unread_ = found == library_file::Found::Held;
  if (found == library_file::Found::Whole && !parse(text)) {
    // A damaged file is kept aside, and one that cannot even be set aside is not written over.
    keptAside_ = library_file::setAside(libraryFile());
    unread_ = keptAside_.empty();
  }
  if (unread_) lateReader().start(libraryFile());
}

void Store::catchUp() {
  const std::optional<LateReader::Result> late = lateReader().take();
  if (!late) return;
  Store saved;
  saved.take(late->found, late->text);
  if (saved.unread_) return;
  saved.add(*this);
  *this = std::move(saved);
  save();
}

// What was opened, marked or made before the file was read goes with what the file holds. How Chrono
// looks and works is as the file says.
void Store::add(const Store& later) {
  for (auto it = later.recents.rbegin(); it != later.recents.rend(); ++it) visit(*it);
  for (auto& p : later.favorites)
    if (!favorite(p)) favorites.push_back(p);
  for (auto& f : later.folders)
    if (std::find(folders.begin(), folders.end(), f) == folders.end()) folders.push_back(f);
  for (auto& a : later.albums) {
    const auto same = std::find_if(albums.begin(), albums.end(), [&](auto& b) { return lower(b.name) == lower(a.name); });
    if (same == albums.end()) albums.push_back(a);
    else addToAlbum(same->id, a.paths);
  }
  for (auto it = later.resume.rbegin(); it != later.resume.rend(); ++it) setResume(it->first, it->second);
  introDay = std::max(introDay, later.introDay);
  if (!settings) settings = later.settings;
}

std::wstring Store::notice() const {
  if (unread_) return say::libraryUnread();
  if (const DWORD error = writer().failure()) return say::with(say::libraryNotSaved, winError(error));
  return keptAside_.empty() ? L"" : say::with(say::libraryDamaged, keptAside_);
}

// False when the text is damaged.
bool Store::parse(const std::string& text) {
  Json j;
  if (!Json::parse(text, j) || j.type != Json::Object) return false;
  recents = uniquePaths(j["recents"]);
  if (recents.size() > kMaxRecents) recents.resize(kMaxRecents);
  favorites = uniquePaths(j["favorites"]);
  folders = uniqueStrings(j["folders"]);
  for (auto& a : j["albums"].items) {
    Album album{widen(a["id"].string()), widen(a["name"].string()), uniquePaths(a["paths"])};
    if (!album.id.empty() && !album.name.empty()) albums.push_back(std::move(album));
  }
  for (auto& [k, v] : j["orders"].fields)
    if (v.type == Json::String) orders[widen(k)] = widen(v.s);
  blocks = arranged(j["bar"]["blocks"], blocks);
  sections = arranged(j["bar"]["library"], sections);
  navHidden = j["navHidden"].boolean();
  navFolded = j["navFolded"].boolean();
  const std::wstring t = widen(j["thumbs"].string("medium"));
  thumbs = t == L"small" || t == L"large" ? t : L"medium";
  lastTab = widen(j["lastTab"].string());
  introDay = widen(j["introDay"].string());
  for (auto& r : j["resume"].items)
    if (r["path"].type == Json::String && r["at"].number() > 0 && resume.size() < kMaxResume)
      resume.push_back({widen(r["path"].string()), r["at"].number()});
  if (j["settings"].type == Json::Object) settings = readSettings(j);
  const Json& w = j["window"];
  if (w.type == Json::Object && w["width"].number() > 0) {
    window = {int(w["x"].number()), int(w["y"].number()), int(w["width"].number()),
              int(w["height"].number()), w["maximized"].boolean(), true};
  }
  return true;
}

void Store::save() const {
  if (unread_) return;
  std::string s = "{\n";
  s += "  \"recents\": " + jsonList(recents) + ",\n";
  s += "  \"favorites\": " + jsonList(favorites) + ",\n";
  s += "  \"folders\": " + jsonList(folders) + ",\n";
  s += "  \"albums\": [";
  for (size_t i = 0; i < albums.size(); i++)
    s += std::string(i ? "," : "") + "{\"id\":" + jsonString(albums[i].id) + ",\"name\":" + jsonString(albums[i].name) +
         ",\"paths\":" + jsonList(albums[i].paths) + "}";
  s += "],\n  \"orders\": {";
  bool first = true;
  for (auto& [k, v] : orders) {
    s += std::string(first ? "" : ",") + jsonString(k) + ":" + jsonString(v);
    first = false;
  }
  s += "},\n  \"bar\": {\"blocks\":" + jsonList(blocks) + ",\"library\":" + jsonList(sections) + "},\n";
  s += std::string("  \"navHidden\": ") + (navHidden ? "true" : "false") + ",\n";
  s += std::string("  \"navFolded\": ") + (navFolded ? "true" : "false") + ",\n";
  s += "  \"thumbs\": " + jsonString(thumbs) + ",\n";
  s += "  \"resume\": [";
  for (size_t i = 0; i < resume.size(); i++)
    s += std::string(i ? "," : "") + "{\"path\":" + jsonString(resume[i].first) + ",\"at\":" + std::to_string(int(resume[i].second)) + "}";
  s += "],\n";
  if (settings) s += writeSettings(*settings) + ",\n";
  s += "  \"introDay\": " + jsonString(introDay) + ",\n";
  s += "  \"lastTab\": " + jsonString(lastTab);
  if (window.saved) {
    char buf[160];
    sprintf_s(buf, ",\n  \"window\": {\"x\":%d,\"y\":%d,\"width\":%d,\"height\":%d,\"maximized\":%s}", window.x,
              window.y, window.w, window.h, window.maximized ? "true" : "false");
    s += buf;
  }
  s += "\n}\n";
  writer().put(libraryFile(), std::move(s));
}

void Store::flush() const {
  if (writer().failure()) save();  // once more
  writer().flush();
}

void Store::visit(const std::wstring& path) {
  recents.erase(std::remove_if(recents.begin(), recents.end(),
                               [&](const std::wstring& p) { return lower(p) == lower(path); }),
                recents.end());
  recents.insert(recents.begin(), path);
  if (recents.size() > kMaxRecents) recents.resize(kMaxRecents);
}

bool Store::favorite(const std::wstring& path) const {
  return std::find(favorites.begin(), favorites.end(), path) != favorites.end();
}

void Store::setFavorite(const std::wstring& path, bool on) {
  favorites.erase(std::remove(favorites.begin(), favorites.end(), path), favorites.end());
  if (on) favorites.push_back(path);
}

double Store::resumeAt(const std::wstring& path) const {
  for (auto& [p, at] : resume)
    if (samePath(p, path)) return at;
  return 0;
}

bool Store::setResume(const std::wstring& path, double at) {
  if (resumeAt(path) == at) return false;
  resume.erase(std::remove_if(resume.begin(), resume.end(), [&](auto& r) { return samePath(r.first, path); }), resume.end());
  if (at > 0) resume.insert(resume.begin(), {path, at});
  if (resume.size() > kMaxResume) resume.resize(kMaxResume);
  return true;
}

Album* Store::album(const std::wstring& id) {
  for (auto& a : albums)
    if (a.id == id) return &a;
  return nullptr;
}

namespace {

std::wstring trimmed(const std::wstring& s) {
  const size_t a = s.find_first_not_of(L" \t\r\n");
  if (a == std::wstring::npos) return L"";
  return s.substr(a, s.find_last_not_of(L" \t\r\n") - a + 1);
}

// Why a name (already trimmed) cannot be the album's, or an empty string; `id` is the album's own,
// or empty for a new one.
std::wstring albumNameProblem(const std::vector<Album>& albums, const std::wstring& name, const std::wstring& id) {
  if (name.empty()) return say::albumNeedsName();
  if (name.size() > kMaxAlbumName) return say::albumNameTooLong();
  for (auto& a : albums)
    if (a.id != id && lower(a.name) == lower(name)) return say::with(say::albumNameTaken, name);
  return L"";
}

}  // namespace

std::wstring Store::createAlbum(const std::wstring& raw, const std::vector<std::wstring>& paths, std::wstring& id) {
  const std::wstring name = trimmed(raw);
  const std::wstring problem = albumNameProblem(albums, name, L"");
  if (!problem.empty()) return problem;
  // Its id is the time it was made in milliseconds, in hexadecimal, as in Chrono 1.
  FILETIME ft;
  GetSystemTimeAsFileTime(&ft);
  uint64_t n = ((uint64_t(ft.dwHighDateTime) << 32 | ft.dwLowDateTime) - kFileTime1970) / 10000;
  wchar_t buf[24];
  do {
    swprintf_s(buf, L"%llx", (unsigned long long)n++);
  } while (album(buf));
  id = buf;
  albums.push_back({id, name, {}});
  addToAlbum(id, paths);
  return L"";
}

std::wstring Store::renameAlbum(const std::wstring& id, const std::wstring& raw) {
  Album* a = album(id);
  if (!a) return say::albumGone();
  const std::wstring name = trimmed(raw);
  const std::wstring problem = albumNameProblem(albums, name, id);
  if (problem.empty()) a->name = name;
  return problem;
}

void Store::deleteAlbum(const std::wstring& id) {
  albums.erase(std::remove_if(albums.begin(), albums.end(), [&](const Album& a) { return a.id == id; }), albums.end());
  orders.erase(L"album:" + id);
}

void Store::addToAlbum(const std::wstring& id, const std::vector<std::wstring>& paths) {
  Album* a = album(id);
  if (!a) return;
  for (auto& p : paths)
    if (std::find(a->paths.begin(), a->paths.end(), p) == a->paths.end()) a->paths.push_back(p);
}

void Store::removeFromAlbum(const std::wstring& id, const std::wstring& path) {
  if (Album* a = album(id)) a->paths.erase(std::remove(a->paths.begin(), a->paths.end(), path), a->paths.end());
}

void Store::removeFolder(const std::wstring& path) {
  folders.erase(std::remove(folders.begin(), folders.end(), path), folders.end());
  orders.erase(L"folder:" + path);
}
