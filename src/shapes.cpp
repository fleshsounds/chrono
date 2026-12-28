#include "shapes.h"

#include "thumbs.h"

#include <fstream>

namespace {

// Past this many kept, they start over: the files on show are read again in a moment.
constexpr size_t kMostKept = 250000;
// The shapes read are sent to the window this many at a time (and when the queue empties).
constexpr size_t kNewsBatch = 48;
// What a photo that cannot be read counts as: a landscape.
constexpr float kUnreadPhoto = 1.5f;

// Matroska's element ids (EBML): the file's header, the segment, its tracks, a track, its picture,
// and a cluster, where the video itself begins; and the picture's fields.
constexpr uint32_t kEbmlHeader = 0x1A45DFA3, kSegment = 0x18538067, kTracks = 0x1654AE6B, kTrackEntry = 0xAE,
                   kVideoSettings = 0xE0, kCluster = 0x1F43B675;
constexpr uint32_t kPixelWidth = 0xB0, kPixelHeight = 0xBA, kDisplayWidth = 0x54B0, kDisplayHeight = 0x54BA,
                   kDisplayUnit = 0x54B2;

uint64_t idOf(const Entry& e) { return fnv1a(thumbKey(e)); }

// A shape that can be true (a strip a hundred times longer than wide is not).
bool plausible(float shape) { return shape > 0.01f && shape < 100; }

std::wstring shapesFile() {
  const std::wstring beside = cachePath(L"", L"bin");  // (the cache's folder, from any file of it)
  return beside.substr(0, beside.rfind(L'\\') + 1) + L"formas.bin";
}

// A photo's width over height as it shows, from the file's header: 0 when it cannot be read.
float readPhoto(const std::wstring& path) {
  IWICImagingFactory* f = wicFactory();
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  if (!f || FAILED(f->CreateDecoderFromFilename(longPath(path).c_str(), nullptr, GENERIC_READ,
                                                 WICDecodeMetadataCacheOnDemand, &decoder)) ||
      FAILED(decoder->GetFrame(0, &frame)))
    return 0;
  UINT w = 0, h = 0;
  frame->GetSize(&w, &h);
  if (!w || !h) return 0;
  GUID container{};
  decoder->GetContainerFormat(&container);
  if (exifOrientation(frame.Get(), container) >= 5) std::swap(w, h);
  return float(w) / float(h);
}

// A video file, read a few bytes at a time wherever they are.
struct File {
  HANDLE h = INVALID_HANDLE_VALUE;
  uint64_t size = 0;
  explicit File(const std::wstring& path) {
    h = CreateFileW(longPath(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                    OPEN_EXISTING, 0, nullptr);
    LARGE_INTEGER s{};
    if (h != INVALID_HANDLE_VALUE && GetFileSizeEx(h, &s)) size = uint64_t(s.QuadPart);
  }
  ~File() {
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
  }
  bool read(uint64_t at, void* to, DWORD count) const {
    if (h == INVALID_HANDLE_VALUE || at + count > size) return false;
    OVERLAPPED o{};
    o.Offset = DWORD(at);
    o.OffsetHigh = DWORD(at >> 32);
    DWORD got = 0;
    return ReadFile(h, to, count, &got, &o) && got == count;
  }
};

uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

// MP4, MOV, M4V and 3GP: the first video track's size as it shows (tkhd), turned as its matrix says.
struct Box {
  uint64_t at = 0, end = 0;  // its contents
  uint32_t type = 0;
};

bool boxAt(const File& f, uint64_t at, uint64_t limit, Box& box) {
  uint8_t head[16];
  if (at + 8 > limit || !f.read(at, head, 8)) return false;
  uint64_t size = be32(head), start = at + 8;
  box.type = be32(head + 4);
  if (size == 1) {
    if (!f.read(at + 8, head + 8, 8)) return false;
    size = uint64_t(be32(head + 8)) << 32 | be32(head + 12);
    start = at + 16;
  } else if (size == 0) {
    size = limit - at;
  }
  if (size < start - at || at + size > limit) return false;
  box.at = start;
  box.end = at + size;
  return true;
}

// The first box of that type among those from `at` to `limit`.
bool findBox(const File& f, uint64_t at, uint64_t limit, uint32_t type, Box& box) {
  for (int i = 0; i < 4096 && boxAt(f, at, limit, box); i++) {
    if (box.type == type) return true;
    at = box.end;
  }
  return false;
}

constexpr uint32_t tag(const char* s) { return uint32_t(uint8_t(s[0])) << 24 | uint32_t(uint8_t(s[1])) << 16 | uint32_t(uint8_t(s[2])) << 8 | uint8_t(s[3]); }

float readMp4(const File& f) {
  Box moov, trak;
  if (!findBox(f, 0, f.size, tag("moov"), moov)) return 0;
  for (uint64_t at = moov.at; findBox(f, at, moov.end, tag("trak"), trak); at = trak.end) {
    Box mdia, hdlr, tkhd;
    uint8_t kind[12], head[96];
    if (!findBox(f, trak.at, trak.end, tag("mdia"), mdia) || !findBox(f, mdia.at, mdia.end, tag("hdlr"), hdlr) ||
        !f.read(hdlr.at, kind, 12) || be32(kind + 8) != tag("vide"))
      continue;
    if (!findBox(f, trak.at, trak.end, tag("tkhd"), tkhd) || !f.read(tkhd.at, head, 1)) return 0;
    // tkhd: its matrix (nine 32-bit numbers), then its width and height in 16.16. (Its dates and
    // duration before them are twice as long in version 1.)
    const uint64_t matrix = tkhd.at + (head[0] == 1 ? 52 : 40);
    if (matrix + 44 > tkhd.end || !f.read(matrix, head, 44)) return 0;
    const double w = be32(head + 36) / 65536.0, h = be32(head + 40) / 65536.0;
    if (w < 1 || h < 1) return 0;
    // A quarter turn: the matrix has nothing on its diagonal.
    const bool sideways = be32(head) == 0 && be32(head + 16) == 0 && be32(head + 4) != 0 && be32(head + 12) != 0;
    return float(sideways ? h / w : w / h);
  }
  return 0;
}

// Matroska and WebM: the first video track's size as it shows (its display size, or its pixels').
struct Ebml {
  const uint8_t* p;
  const uint8_t* end;
  // An element's id, or 0 at the end; its contents are from `p` to `p + size`.
  uint32_t next(uint64_t& size) {
    if (p >= end) return 0;
    int n = 1;
    for (uint8_t m = 0x80; n <= 4 && !(*p & m); m >>= 1) n++;
    if (n > 4 || p + n >= end) return 0;
    uint32_t id = 0;
    for (int i = 0; i < n; i++) id = id << 8 | *p++;
    n = 1;
    for (uint8_t m = 0x80; n <= 8 && !(*p & m); m >>= 1) n++;
    if (n > 8 || p + n > end) return 0;
    size = *p++ & (0xFF >> n);
    bool unknown = size == uint64_t(0xFF >> n);
    for (int i = 1; i < n; i++) {
      unknown = unknown && *p == 0xFF;
      size = size << 8 | *p++;
    }
    if (unknown) size = uint64_t(end - p);  // (to the end of what holds it)
    return id;
  }
};

uint64_t number(const uint8_t* p, uint64_t size) {
  uint64_t v = 0;
  for (uint64_t i = 0; i < size && i < 8; i++) v = v << 8 | p[i];
  return v;
}

// A track's picture: its display size in pixels or as a proportion, or else its pixels'.
float pictureShape(Ebml video) {
  uint64_t n = 0, w = 0, h = 0, dw = 0, dh = 0, unit = 0;
  for (uint32_t field; (field = video.next(n)) != 0; video.p += n) {
    if (n > uint64_t(video.end - video.p)) return 0;
    const uint64_t v = number(video.p, n);
    if (field == kPixelWidth) w = v;
    if (field == kPixelHeight) h = v;
    if (field == kDisplayWidth) dw = v;
    if (field == kDisplayHeight) dh = v;
    if (field == kDisplayUnit) unit = v;
  }
  // (Its display size in pixels or as a proportion; in centimeters or inches it says nothing.)
  if (dw && dh && (unit == 0 || unit == 3)) return float(double(dw) / double(dh));
  return w && h ? float(double(w) / double(h)) : 0;
}

float readMatroska(const File& f) {
  // The tracks come before the video itself, after the file's own notes: within its first MiB, or
  // it is left to the thumbnail.
  std::vector<uint8_t> data(size_t(std::min<uint64_t>(f.size, 1 << 20)));
  if (data.size() < 64 || !f.read(0, data.data(), DWORD(data.size()))) return 0;
  Ebml top{data.data(), data.data() + data.size()};
  uint64_t size = 0;
  if (top.next(size) != kEbmlHeader) return 0;
  top.p += std::min<uint64_t>(size, uint64_t(top.end - top.p));
  if (top.next(size) != kSegment) return 0;
  for (uint32_t id; (id = top.next(size)) != 0; top.p += size) {
    if (id == kCluster || size > uint64_t(top.end - top.p)) return 0;
    if (id != kTracks) continue;
    Ebml tracks{top.p, top.p + size};
    for (uint32_t entry; (entry = tracks.next(size)) != 0; tracks.p += size) {
      if (size > uint64_t(tracks.end - tracks.p)) return 0;
      if (entry != kTrackEntry) continue;
      Ebml track{tracks.p, tracks.p + size};
      uint64_t s = 0;
      for (uint32_t part; (part = track.next(s)) != 0; track.p += s) {
        if (s > uint64_t(track.end - track.p)) return 0;
        if (part == kVideoSettings) return pictureShape({track.p, track.p + s});
      }
    }
    return 0;
  }
  return 0;
}

// A video's width over height as it shows, from its header: 0 for a kind not read here (AVI, WMV,
// MPEG and the rest), whose shape comes with its thumbnail.
float readVideo(const std::wstring& path) {
  const File f(path);
  uint8_t head[12];
  if (!f.read(0, head, 12)) return 0;
  if (be32(head) == kEbmlHeader) return readMatroska(f);
  const uint32_t first = be32(head + 4);
  for (const char* known : {"ftyp", "moov", "mdat", "free", "skip", "wide", "pnot"})
    if (first == tag(known)) return readMp4(f);
  return 0;
}

}  // namespace

void Shapes::start(HWND hwnd) {
  hwnd_ = hwnd;
  // What was learned before: pairs of a file's id and its shape.
  std::ifstream in(shapesFile(), std::ios::binary);
  uint64_t id = 0;
  float shape = 0;
  while (in.read(reinterpret_cast<char*>(&id), sizeof id) && in.read(reinterpret_cast<char*>(&shape), sizeof shape))
    if (plausible(shape)) known_[id] = shape;
  thread_ = std::thread([this] { run(); });
}

void Shapes::stop() {
  {
    std::lock_guard lock(mutex_);
    if (quit_) return;
    quit_ = true;
  }
  wake_.notify_all();
  if (thread_.joinable()) thread_.join();
  if (!changed_) return;
  if (known_.size() > kMostKept) known_.clear();
  const std::wstring file = shapesFile(), tmp = file + L".tmp";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    for (auto& [id, shape] : known_) {
      out.write(reinterpret_cast<const char*>(&id), sizeof id);
      out.write(reinterpret_cast<const char*>(&shape), sizeof shape);
    }
  }
  MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING);
}

float Shapes::of(const Entry& e) const {
  auto it = known_.find(idOf(e));
  return it == known_.end() ? 0 : it->second;
}

bool Shapes::learn(const Entry& e, float shape) {
  if (!plausible(shape)) return false;
  float& known = known_[idOf(e)];
  if (std::fabs(known - shape) < 0.004f) return false;
  known = shape;
  changed_ = true;
  return true;
}

void Shapes::take(News* raw) {
  std::unique_ptr<News> news(raw);
  for (auto& [id, shape] : *news) {
    if (shape > 0) known_[id] = shape, changed_ = true;
    else unread_.insert(id);
  }
}

void Shapes::want(const std::vector<Entry>& files) {
  std::vector<Asked> queue;
  for (auto it = files.rbegin(); it != files.rend(); ++it) {
    // (A drawing's comes with its thumbnail, and so does that of a video that could not be read here,
    // or of a file that would be downloaded to read it.)
    if (it->ext == L"svg" || onlineOnly(*it)) continue;
    const uint64_t id = idOf(*it);
    if (!known_.count(id) && !unread_.count(id)) queue.push_back({id, it->path, isVideo(it->ext)});
  }
  {
    std::lock_guard lock(mutex_);
    queue_ = std::move(queue);
  }
  wake_.notify_one();
}

void Shapes::run() {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
  auto news = std::make_unique<News>();
  auto send = [&] {
    if (news->empty()) return;
    if (PostMessageW(hwnd_, WM_APP_SHAPES, 0, reinterpret_cast<LPARAM>(news.get()))) news.release();
    news = std::make_unique<News>();
  };
  for (;;) {
    Asked next;
    {
      std::unique_lock lock(mutex_);
      if (queue_.empty() && !quit_) {
        lock.unlock();
        send();
        lock.lock();
        wake_.wait(lock, [&] { return quit_ || !queue_.empty(); });
      }
      if (quit_) break;
      next = std::move(queue_.back());
      queue_.pop_back();
    }
    // A photo that cannot be read counts as a landscape, so it is not asked for again and again; a
    // video's shape is then left to its thumbnail (0).
    const float shape = next.video ? readVideo(next.path) : readPhoto(next.path);
    news->push_back({next.id, shape > 0 ? shape : next.video ? 0 : kUnreadPhoto});
    if (news->size() >= kNewsBatch) send();
  }
  releaseWic();
  CoUninitialize();
}
