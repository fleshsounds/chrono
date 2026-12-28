#include "giant.h"

#include "anim.h"
#include "image.h"

#include <condition_variable>
#include <mutex>
#include <set>
#include <thread>

namespace {
std::atomic<int> gThreads{0};
std::atomic<WPARAM> gNextId{1};

// How long waitAll gives the threads to end: this many naps of this many milliseconds.
constexpr int kEndNaps = 200;
constexpr DWORD kEndNap = 10;

struct Level {
  UINT w = 0, h = 0;
  uint8_t* at = nullptr;
};

// `bytes` of memory of Windows' own, paged out if it has to; where there is no room for that, of a
// file that goes with the program. Null when neither can be had.
HANDLE mapMemory(uint64_t bytes) {
  HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE | SEC_COMMIT, DWORD(bytes >> 32),
                                      DWORD(bytes), nullptr);
  if (mapping) return mapping;
  wchar_t folder[MAX_PATH + 1], name[MAX_PATH + 1];
  if (!GetTempPathW(MAX_PATH, folder) || !GetTempFileNameW(folder, L"chr", 0, name)) return nullptr;
  HANDLE file = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
  if (file == INVALID_HANDLE_VALUE) return nullptr;
  mapping = CreateFileMappingW(file, nullptr, PAGE_READWRITE, DWORD(bytes >> 32), DWORD(bytes), nullptr);
  CloseHandle(file);  // (the mapping keeps it; it is deleted with it)
  return mapping;
}
}  // namespace

struct Giant::State {
  HWND hwnd = nullptr;
  WPARAM id = 0;
  std::wstring path;
  HANDLE mapping = nullptr;
  uint8_t* base = nullptr;
  std::vector<Level> levels;
  std::atomic<UINT> rows{0};  // rows of the full size read so far, with their halves made
  std::atomic<bool> stop{false};
  std::mutex m;
  std::condition_variable wake;
  std::vector<TileKey> wanted;
  std::set<TileKey> sent;

  ~State() {
    if (base) UnmapViewOfFile(base);
    if (mapping) CloseHandle(mapping);
  }

  // Whether level `l` is read down to its row `end` (not included).
  bool has(int l, UINT end) const {
    const uint64_t need = std::min<uint64_t>(levels[0].h, uint64_t(end) << l);
    return rows.load() >= need;
  }

  // One row of level `l`, from the two rows of the level above it.
  void halve(int l, UINT y) {
    const Level &from = levels[l - 1], &to = levels[l];
    const uint8_t* a = from.at + size_t(std::min(2 * y, from.h - 1)) * from.w * 4;
    const uint8_t* b = from.at + size_t(std::min(2 * y + 1, from.h - 1)) * from.w * 4;
    uint8_t* out = to.at + size_t(y) * to.w * 4;
    const UINT whole = from.w / 2;
    for (UINT x = 0; x < whole; x++, a += 8, b += 8, out += 4)
      for (int c = 0; c < 4; c++) out[c] = uint8_t((a[c] + a[c + 4] + b[c] + b[c + 4] + 2) >> 2);
    if (to.w > whole)  // an odd width's last column
      for (int c = 0; c < 4; c++) out[c] = uint8_t((a[c] + b[c] + 1) >> 1);
  }

  void read() {
    const UINT w = levels[0].w, h = levels[0].h;
    // Bands a multiple of each level's step, so every half is made from whole rows.
    const UINT band = 256;
    const double began = now();
    const bool ok = readBands(
        path, band,
        [&](UINT y, UINT) -> uint8_t* { return stop ? nullptr : levels[0].at + size_t(y) * w * 4; },
        [&](UINT y, UINT count) {
          const UINT end = y + count;
          for (int l = 1; l < int(levels.size()); l++) {
            const UINT first = y >> l, last = end == h ? levels[l].h : end >> l;
            for (UINT r = first; r < last; r++) halve(l, r);
          }
          rows.store(end);
          wake.notify_all();
        });
    logLine("giant: %u x %u in %d levels, %s after %.2f s", w, h, int(levels.size()),
            ok ? "read" : stop ? "left" : "failed", now() - began);
    wake.notify_all();
  }

  void serve() {
    for (;;) {
      TileKey key;
      {
        std::unique_lock<std::mutex> lock(m);
        size_t found = wanted.size();
        wake.wait(lock, [&] {
          if (stop) return true;
          for (size_t i = 0; i < wanted.size(); i++) {
            const TileKey& k = wanted[i];
            const UINT end = std::min<UINT>(levels[k.level].h, UINT(k.y + 1) * kTile + 1);
            if (has(k.level, end)) {
              found = i;
              return true;
            }
          }
          return false;
        });
        if (stop) return;
        key = wanted[found];
        wanted.erase(wanted.begin() + found);
        sent.insert(key);
      }
      Tile* t = cut(key);
      if (stop || !PostMessageW(hwnd, WM_APP_TILE, id, reinterpret_cast<LPARAM>(t))) {
        delete t;
        std::lock_guard<std::mutex> lock(m);
        sent.erase(key);
      }
    }
  }

  // The piece copied out of its level, with its rim.
  Tile* cut(const TileKey& key) const {
    const Level& lv = levels[key.level];
    const UINT x0 = UINT(key.x) * kTile, y0 = UINT(key.y) * kTile;
    auto* t = new Tile;
    t->key = key;
    t->left = x0 ? 1 : 0;
    t->top = y0 ? 1 : 0;
    const UINT x1 = std::min(lv.w, x0 + kTile + 1), y1 = std::min(lv.h, y0 + kTile + 1);
    t->w = x1 - (x0 - t->left);
    t->h = y1 - (y0 - t->top);
    t->bgra.resize(size_t(t->w) * t->h * 4);
    for (UINT r = 0; r < t->h; r++)
      memcpy(t->bgra.data() + size_t(r) * t->w * 4, lv.at + (size_t(y0 - t->top + r) * lv.w + (x0 - t->left)) * 4,
             size_t(t->w) * 4);
    return t;
  }
};

Giant::Giant(HWND hwnd, const std::wstring& path, UINT width, UINT height, UINT side) : path_(path) {
  id_ = gNextId++;
  state_ = std::make_shared<State>();
  State& s = *state_;
  s.hwnd = hwnd;
  s.id = id_;
  s.path = path;
  // The full size, and each half of it still larger than the small copy.
  std::vector<Level> levels;
  uint64_t bytes = 0;
  for (UINT w = width, h = height; levels.empty() || std::max(w, h) > side; w = (w + 1) / 2, h = (h + 1) / 2) {
    levels.push_back({w, h, nullptr});
    bytes += uint64_t(w) * h * 4;
  }
  s.mapping = mapMemory(bytes);
  if (s.mapping) s.base = static_cast<uint8_t*>(MapViewOfFile(s.mapping, FILE_MAP_ALL_ACCESS, 0, 0, 0));
  if (!s.base) return;
  uint8_t* at = s.base;
  for (auto& l : levels) {
    l.at = at;
    at += size_t(l.w) * l.h * 4;
  }
  s.levels = std::move(levels);
  auto state = state_;
  gThreads += 2;
  std::thread([state] {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    // (below the window's and the loader's threads: it has all the time the photo is on show)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    state->read();
    releaseWic();
    CoUninitialize();
    gThreads--;
  }).detach();
  std::thread([state] {
    state->serve();
    gThreads--;
  }).detach();
}

Giant::~Giant() {
  state_->stop = true;
  {
    std::lock_guard<std::mutex> lock(state_->m);  // (so the piece thread is not between its check and its wait)
  }
  state_->wake.notify_all();
}

int Giant::levels() const { return int(state_->levels.size()); }
UINT Giant::widthOf(int level) const { return state_->levels[level].w; }
UINT Giant::heightOf(int level) const { return state_->levels[level].h; }

void Giant::want(const std::vector<TileKey>& keys) {
  {
    std::lock_guard<std::mutex> lock(state_->m);
    state_->wanted.clear();
    for (auto& k : keys)
      if (!state_->sent.count(k)) state_->wanted.push_back(k);
  }
  state_->wake.notify_all();
}

void Giant::taken(const TileKey& key) {
  std::lock_guard<std::mutex> lock(state_->m);
  state_->sent.erase(key);
}

void Giant::forget() {
  std::lock_guard<std::mutex> lock(state_->m);
  state_->sent.clear();
}

void Giant::waitAll() {
  for (int i = 0; i < kEndNaps && gThreads > 0; i++) Sleep(kEndNap);
}
