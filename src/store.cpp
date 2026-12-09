#include "store.h"

#include "json.h"
#include "thumbs.h"

#include <condition_variable>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>

namespace {

std::wstring file() { return dataFolder(true) + L"\\library.json"; }

// Written aside, flushed, then put in place.
bool writeFile(const std::wstring& path, const std::string& s) {
  const std::wstring temp = path + L".tmp";
  HANDLE h = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  DWORD written = 0;
  const bool ok = WriteFile(h, s.data(), DWORD(s.size()), &written, nullptr) && written == s.size() &&
                  FlushFileBuffers(h);
  CloseHandle(h);
  if (!ok || !MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    DeleteFileW(temp.c_str());
    return false;
  }
  return true;
}

// The file is written on a thread of its own, the last one asked for: the disk takes several
// milliseconds to flush it, which every click on a switch of Ajustes used to wait for.
class Writer {
 public:
  ~Writer() {
    {
      std::lock_guard lock(m_);
      quit_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
  }
  void put(std::wstring path, std::string text) {
    std::lock_guard lock(m_);
    path_ = std::move(path);
    text_ = std::move(text);
    waiting_ = true;
    if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
    wake_.notify_all();
  }
  // Until what was asked for is on the disk.
  void flush() {
    std::unique_lock lock(m_);
    done_.wait(lock, [&] { return !waiting_ && !writing_; });
  }

 private:
  void run() {
    for (;;) {
      std::wstring path;
      std::string text;
      {
        std::unique_lock lock(m_);
        wake_.wait(lock, [&] { return waiting_ || quit_; });
        if (!waiting_) return;
        path = std::move(path_);
        text = std::move(text_);
        waiting_ = false;
        writing_ = true;
      }
      writeFile(path, text);
      {
        std::lock_guard lock(m_);
        writing_ = false;
      }
      done_.notify_all();
    }
  }
  std::mutex m_;
  std::condition_variable wake_, done_;
  std::wstring path_;
  std::string text_;
  bool waiting_ = false, writing_ = false, quit_ = false;
  std::thread thread_;
};
Writer& writer() {
  static Writer w;
  return w;
}

std::string quote(const std::wstring& w) {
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

std::string list(const std::vector<std::wstring>& items) {
  std::string s = "[";
  for (size_t i = 0; i < items.size(); i++) s += (i ? "," : "") + quote(items[i]);
  return s + "]";
}

std::vector<std::wstring> strings(const Json& j) {
  std::vector<std::wstring> out;
  for (auto& it : j.items)
    if (it.type == Json::String && std::find(out.begin(), out.end(), widen(it.s)) == out.end())
      out.push_back(widen(it.s));
  return out;
}

// Keeps the known names of `fallback`, each once, in the saved order, and adds any left out.
std::vector<std::wstring> arranged(const Json& j, const std::vector<std::wstring>& fallback) {
  std::vector<std::wstring> out;
  for (auto& s : strings(j))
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
  std::ifstream in(file(), std::ios::binary);
  if (!in) return;
  std::stringstream ss;
  ss << in.rdbuf();
  Json j;
  if (!Json::parse(ss.str(), j) || j.type != Json::Object) {
    // A broken file is kept aside rather than written over.
    in.close();
    MoveFileExW(file().c_str(), (file() + L".backup").c_str(), MOVEFILE_REPLACE_EXISTING);
    return;
  }
  recents = strings(j["recents"]);
  if (recents.size() > 100) recents.resize(100);
  favorites = strings(j["favorites"]);
  folders = strings(j["folders"]);
  for (auto& a : j["albums"].items) {
    Album album{widen(a["id"].string()), widen(a["name"].string()), strings(a["paths"])};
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
    if (r["path"].type == Json::String && r["at"].number() > 0 && resume.size() < 200)
      resume.push_back({widen(r["path"].string()), r["at"].number()});
  if (j["settings"].type == Json::Object) settings = readSettings(j);
  const Json& w = j["window"];
  if (w.type == Json::Object && w["width"].number() > 0) {
    window = {int(w["x"].number()), int(w["y"].number()), int(w["width"].number()),
              int(w["height"].number()), w["maximized"].boolean(), true};
  }
}

void Store::save() const {
  std::string s = "{\n";
  s += "  \"recents\": " + list(recents) + ",\n";
  s += "  \"favorites\": " + list(favorites) + ",\n";
  s += "  \"folders\": " + list(folders) + ",\n";
  s += "  \"albums\": [";
  for (size_t i = 0; i < albums.size(); i++)
    s += std::string(i ? "," : "") + "{\"id\":" + quote(albums[i].id) + ",\"name\":" + quote(albums[i].name) +
         ",\"paths\":" + list(albums[i].paths) + "}";
  s += "],\n  \"orders\": {";
  bool first = true;
  for (auto& [k, v] : orders) {
    s += std::string(first ? "" : ",") + quote(k) + ":" + quote(v);
    first = false;
  }
  s += "},\n  \"bar\": {\"blocks\":" + list(blocks) + ",\"library\":" + list(sections) + "},\n";
  s += std::string("  \"navHidden\": ") + (navHidden ? "true" : "false") + ",\n";
  s += std::string("  \"navFolded\": ") + (navFolded ? "true" : "false") + ",\n";
  s += "  \"thumbs\": " + quote(thumbs) + ",\n";
  s += "  \"resume\": [";
  for (size_t i = 0; i < resume.size(); i++)
    s += std::string(i ? "," : "") + "{\"path\":" + quote(resume[i].first) + ",\"at\":" + std::to_string(int(resume[i].second)) + "}";
  s += "],\n";
  if (settings) s += writeSettings(*settings) + ",\n";
  s += "  \"introDay\": " + quote(introDay) + ",\n";
  s += "  \"lastTab\": " + quote(lastTab);
  if (window.saved) {
    char buf[160];
    sprintf_s(buf, ",\n  \"window\": {\"x\":%d,\"y\":%d,\"width\":%d,\"height\":%d,\"maximized\":%s}", window.x,
              window.y, window.w, window.h, window.maximized ? "true" : "false");
    s += buf;
  }
  s += "\n}\n";
  writer().put(file(), std::move(s));
}

void Store::flush() const { writer().flush(); }

void Store::visit(const std::wstring& path) {
  recents.erase(std::remove_if(recents.begin(), recents.end(),
                               [&](const std::wstring& p) { return lower(p) == lower(path); }),
                recents.end());
  recents.insert(recents.begin(), path);
  if (recents.size() > 100) recents.resize(100);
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
  if (resume.size() > 200) resume.resize(200);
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

}  // namespace

static std::wstring albumName(const Store& s, const std::wstring& raw, const std::wstring& except,
                              std::wstring& name) {
  name = trimmed(raw);
  if (name.empty()) return L"El álbum necesita un nombre.";
  if (name.size() > 60) return L"El nombre es muy largo: usá hasta 60 letras.";
  for (auto& a : s.albums)
    if (a.id != except && lower(a.name) == lower(name)) return L"Ya tenés un álbum que se llama «" + name + L"».";
  return L"";
}

std::wstring Store::createAlbum(const std::wstring& raw, const std::vector<std::wstring>& paths, std::wstring& id) {
  std::wstring name;
  const std::wstring problem = albumName(*this, raw, L"", name);
  if (!problem.empty()) return problem;
  // Its id is the time it was made, in hexadecimal, as in Chrono 1.
  FILETIME ft;
  GetSystemTimeAsFileTime(&ft);
  uint64_t n = ((uint64_t(ft.dwHighDateTime) << 32 | ft.dwLowDateTime) - 116444736000000000ull) / 10000;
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
  if (!a) return L"Ese álbum ya no existe.";
  std::wstring name;
  const std::wstring problem = albumName(*this, raw, id, name);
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
