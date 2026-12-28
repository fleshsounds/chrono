#include "thumbs.h"

#include "anim.h"
#include "player.h"

#include <shlobj.h>
#include <shobjidl.h>

#include <fstream>

namespace {

// The oldest thumbnails go once the cache passes it (Chrono 1's CACHE_LIMIT was 256 MiB of PNGs,
// some 400 photos' worth; as JPEGs of 40 to 80 KB, a GiB keeps those of well over ten thousand).
constexpr uint64_t kCacheLimit = 1024ull << 20;
// What a pruning leaves of the cache.
constexpr uint64_t kCacheAfterPruning = kCacheLimit * 3 / 4;

// A picture kept with a longer side than this does not fit on the graphics card: it is made again.
constexpr UINT kLongestCached = 16384;

// A file's date in Windows' ticks of 100 ns.
uint64_t ticksOf(const FILETIME& ft) { return (uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime; }
constexpr uint64_t kTicksPerHour = 36000000000ull, kTicksPerDay = 864000000000ull;

std::wstring dataFolder(REFKNOWNFOLDERID known) {
  wchar_t buf[MAX_PATH * 2];
  std::wstring base;
  if (GetEnvironmentVariableW(L"CHRONO2_PROFILE_DIR", buf, MAX_PATH * 2)) {
    base = buf;
  } else {
    PWSTR folder = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(known, 0, nullptr, &folder))) {
      base = std::wstring(folder) + L"\\UMA Applications\\Chrono 2";
      CoTaskMemFree(folder);
    }
  }
  SHCreateDirectoryExW(nullptr, (base + L"\\cache").c_str(), nullptr);
  return base;
}

}  // namespace

std::wstring cachePath(const std::wstring& key, const wchar_t* type) {
  wchar_t name[40];
  swprintf_s(name, L"%016llx.%s", (unsigned long long)fnv1a(key), type);
  return localDataFolder() + L"\\cache\\" + name;
}

// (A drawing's has a name of its own: one kept under the plain one may lack its styles and texts.)
std::wstring thumbFile(const Entry& e) {
  return cachePath(thumbKey(e) + (e.ext == L"svg" ? L"|dibujo" : L""), kCacheType);
}

bool readCached(const std::wstring& file, Thumb& t) {
  IWICImagingFactory* f = wicFactory();
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  ComPtr<IWICFormatConverter> conv;
  if (!f || FAILED(f->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ,
                                                 WICDecodeMetadataCacheOnDemand, &decoder)) ||
      FAILED(decoder->GetFrame(0, &frame)) || FAILED(f->CreateFormatConverter(&conv)) ||
      FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                              nullptr, 0, WICBitmapPaletteTypeCustom)))
    return false;
  frame->GetSize(&t.width, &t.height);
  if (!t.width || !t.height || std::max(t.width, t.height) > kLongestCached) return false;
  t.pixels.resize(size_t(t.width) * t.height * 4);
  if (FAILED(conv->CopyPixels(nullptr, t.width * 4, (UINT)t.pixels.size(), t.pixels.data()))) return false;
  // Its date is kept fresh for the pruning, which takes the oldest out; once a day is enough.
  FILETIME now;
  GetSystemTimeAsFileTime(&now);
  WIN32_FILE_ATTRIBUTE_DATA info{};
  if (GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &info) &&
      ticksOf(info.ftLastWriteTime) + kTicksPerDay < ticksOf(now)) {
    HANDLE h = CreateFileW(file.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
      SetFileTime(h, nullptr, &now, nullptr);
      CloseHandle(h);
    }
  }
  return true;
}

void writeCached(const std::wstring& file, const Thumb& t) {
  IWICImagingFactory* f = wicFactory();
  const std::wstring temp = file + L".tmp";
  ComPtr<IWICStream> stream;
  ComPtr<IWICBitmapEncoder> encoder;
  ComPtr<IWICBitmapFrameEncode> frame;
  if (!f || FAILED(f->CreateStream(&stream)) || FAILED(stream->InitializeFromFilename(temp.c_str(), GENERIC_WRITE)))
    return;
  const bool jpeg = extensionOf(file) == L"jpg";
  f->CreateEncoder(jpeg ? GUID_ContainerFormatJpeg : GUID_ContainerFormatPng, nullptr, &encoder);
  encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
  ComPtr<IPropertyBag2> props;
  encoder->CreateNewFrame(&frame, &props);
  if (jpeg && props) {
    // A thumbnail's JPEG: 92 % with every pixel's own color (4:4:4, since a large card shows it
    // at its own size or larger), a fifth of the PNG's size and read in a quarter of the time.
    PROPBAG2 options[2]{};
    options[0].pstrName = const_cast<LPOLESTR>(L"ImageQuality");
    options[1].pstrName = const_cast<LPOLESTR>(L"JpegYCrCbSubsampling");
    VARIANT values[2];
    VariantInit(&values[0]);
    VariantInit(&values[1]);
    values[0].vt = VT_R4;
    values[0].fltVal = 0.92f;
    values[1].vt = VT_UI1;
    values[1].bVal = WICJpegYCrCbSubsampling444;
    props->Write(2, options, values);
  }
  frame->Initialize(props.Get());
  frame->SetSize(t.width, t.height);
  WICPixelFormatGUID format = jpeg ? GUID_WICPixelFormat24bppBGR : GUID_WICPixelFormat32bppPBGRA;
  frame->SetPixelFormat(&format);
  ComPtr<IWICBitmap> bitmap;
  ComPtr<IWICBitmapSource> source;
  bool ok = SUCCEEDED(f->CreateBitmapFromMemory(t.width, t.height, GUID_WICPixelFormat32bppPBGRA, t.width * 4,
                                                (UINT)t.pixels.size(), const_cast<BYTE*>(t.pixels.data()), &bitmap)) &&
            SUCCEEDED(WICConvertBitmapSource(format, bitmap.Get(), &source)) &&
            SUCCEEDED(frame->WriteSource(source.Get(), nullptr)) && SUCCEEDED(frame->Commit()) &&
            SUCCEEDED(encoder->Commit());
  // All three hold the file open, and it could not be moved.
  frame.Reset();
  encoder.Reset();
  stream.Reset();
  if (!ok || !MoveFileExW(temp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)) DeleteFileW(temp.c_str());
}

namespace {

// Takes the oldest thumbnails out once the cache is past its limit (at start, on a worker).
void prune() {
  const std::wstring dir = localDataFolder() + L"\\cache";
  struct Item {
    std::wstring path;
    uint64_t size;
    uint64_t time;
  };
  std::vector<Item> items;
  uint64_t total = 0;
  FILETIME ft;
  GetSystemTimeAsFileTime(&ft);
  const uint64_t current = ticksOf(ft);
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return;
  do {
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
    const uint64_t size = (uint64_t(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
    const uint64_t time = ticksOf(fd.ftLastWriteTime);
    // One left half way (an hour old) is no use to anyone, and neither is a thumbnail from when
    // they were kept as PNG (a name of sixteen digits; the wallpaper's PNG stays).
    const std::wstring type = extensionOf(fd.cFileName);
    if ((type == L"tmp" && time + kTicksPerHour < current) || (type == L"png" && wcslen(fd.cFileName) == 20)) {
      DeleteFileW((dir + L"\\" + fd.cFileName).c_str());
      continue;
    }
    items.push_back({dir + L"\\" + fd.cFileName, size, time});
    total += size;
  } while (FindNextFileW(h, &fd));
  FindClose(h);
  if (total <= kCacheLimit) return;
  std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.time < b.time; });
  for (auto& it : items) {
    if (total <= kCacheAfterPruning) break;
    if (DeleteFileW(it.path.c_str())) total -= it.size;
  }
}

}  // namespace

std::wstring localDataFolder() { return dataFolder(FOLDERID_LocalAppData); }
std::wstring roamingDataFolder() { return dataFolder(FOLDERID_RoamingAppData); }

std::wstring thumbKey(const Entry& e) {
  return e.path + L"|" + std::to_wstring(e.size) + L"|" + std::to_wstring(e.modified);
}

void Thumbs::start(HWND hwnd) {
  hwnd_ = hwnd;
  // A third of the PC's threads, two at least and six at most: with more (there were up to eight)
  // the window's own frames came late while thumbnails were made (a video's engine brings threads
  // of its own, which cannot be told to give way), and the cards filled no sooner. With three
  // threads or more, the first takes only what is quick, so a card never waits for a photo that
  // is being read.
  const unsigned cores = processorCount();
  int count = int(std::clamp(cores / 3, 2u, 6u));
  wchar_t forced[8];
  if (GetEnvironmentVariableW(L"CHRONO2_THREADS", forced, 8)) count = std::max(2, _wtoi(forced));  // (a test's)
  for (int i = 0; i < count; i++) threads_.emplace_back([this, i, count] { run(i == 0 && count > 2); });
  std::thread([] {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    prune();
    CoUninitialize();
  }).detach();
}

void Thumbs::stop() {
  {
    std::lock_guard lock(mutex_);
    quit_ = true;
    jobs_.clear();
    rest_.clear();
    restLeft_ = 0;
  }
  wake_.notify_all();
  for (auto& t : threads_)
    if (t.joinable()) t.join();
  threads_.clear();
}

void Thumbs::want(std::vector<Job> jobs) {
  for (auto& j : jobs) j.key = thumbKey(j.file);
  {
    std::lock_guard lock(mutex_);
    // What is known of a card that waits no more is forgotten.
    std::set<uint64_t> roughed, finished;
    for (auto& j : jobs) {
      if (roughed_.count(j.ticket)) roughed.insert(j.ticket);
      if (finished_.count(j.ticket)) finished.insert(j.ticket);
    }
    roughed_ = std::move(roughed);
    finished_ = std::move(finished);
    jobs_ = std::move(jobs);
  }
  wake_.notify_all();
}

void Thumbs::rest(std::vector<Entry> files, size_t around) {
  {
    std::lock_guard lock(mutex_);
    rest_ = std::move(files);
    restTaken_.assign(rest_.size(), 0);
    restLeft_ = rest_.size();
    restSince_ = now();
    around_ = around;
    failed_.clear();  // (one that gave none may be readable now)
  }
  wake_.notify_all();
}

void Thumbs::around(size_t index) {
  std::lock_guard lock(mutex_);
  around_ = index;
}

// The next thing for a thread to do (with the lock held): the quick pass of the most urgent card
// that has not had it; with none, the slow pass of the most urgent one; with none, a file of the
// rest of the tab.
bool Thumbs::take(bool quickOnly, Job& job, Kind& kind) {
  for (auto& j : jobs_)
    if (!roughed_.count(j.ticket) && !finished_.count(j.ticket) && !busy_.count(j.ticket)) {
      job = j;
      kind = Kind::Quick;
      busy_.insert(j.ticket);
      return true;
    }
  if (quickOnly) return false;
  for (auto& j : jobs_)
    if (roughed_.count(j.ticket) && !finished_.count(j.ticket) && !busy_.count(j.ticket) && !making_.count(j.key)) {
      job = j;
      kind = Kind::Slow;
      busy_.insert(j.ticket);
      making_.insert(j.key);
      return true;
    }
  const size_t n = rest_.size();
  for (size_t d = 0; restLeft_ && d <= kRestReach; d++)
    for (int side = 0; side < (d ? 2 : 1); side++) {
      if (side ? around_ < d : around_ + d >= n) continue;
      const size_t i = side ? around_ - d : around_ + d;
      if (restTaken_[i]) continue;
      restTaken_[i] = 1;
      restLeft_--;
      if (onlineOnly(rest_[i])) continue;  // (it would be downloaded)
      job = {};
      job.file = rest_[i];
      job.key = thumbKey(job.file);
      if (making_.count(job.key) || failed_.count(job.key)) continue;
      kind = Kind::Rest;
      making_.insert(job.key);
      return true;
    }
  return false;
}

namespace {

// A thumbnail has no transparency: what shows through a picture is white, as on paper.
void onWhite(Thumb& t) {
  for (size_t i = 0; i + 3 < t.pixels.size(); i += 4) {
    const uint8_t rest = 255 - t.pixels[i + 3];
    if (!rest) continue;
    for (size_t c = 0; c < 4; c++) t.pixels[i + c] = uint8_t(std::min(255, t.pixels[i + c] + rest));
  }
}

// The decoded photo's pixels, as the thumbnail's.
void takePixels(Thumb& t, Decoded& d) {
  t.width = d.width;
  t.height = d.height;
  t.pixels = std::move(d.frames[0]);
}

// Windows' own thumbnail of a file: OneDrive gives it for one kept only online without downloading it.
bool windowsThumb(const std::wstring& path, Thumb& t) {
  ComPtr<IShellItemImageFactory> item;
  HBITMAP bitmap = nullptr;
  if (FAILED(SHCreateItemFromParsingName(plainPath(path).c_str(), nullptr, IID_PPV_ARGS(&item))) ||
      FAILED(item->GetImage({LONG(2 * kThumbSide), LONG(2 * kThumbSide)}, SIIGBF_THUMBNAILONLY, &bitmap)))
    return false;
  BITMAP info{};
  GetObjectW(bitmap, sizeof info, &info);
  t.width = UINT(info.bmWidth);
  t.height = UINT(std::abs(info.bmHeight));
  t.pixels.resize(size_t(t.width) * t.height * 4);
  BITMAPINFO from{};
  from.bmiHeader = {sizeof from.bmiHeader, info.bmWidth, -LONG(t.height), 1, 32, BI_RGB};
  HDC dc = GetDC(nullptr);
  const bool ok = !t.pixels.empty() && GetDIBits(dc, bitmap, 0, t.height, t.pixels.data(), &from, DIB_RGB_COLORS);
  ReleaseDC(nullptr, dc);
  DeleteObject(bitmap);
  if (!ok) return false;
  // (A picture with no transparency may come with its alpha empty.)
  bool alpha = false;
  for (size_t i = 3; i < t.pixels.size() && !alpha; i += 4) alpha = t.pixels[i] != 0;
  for (size_t i = 3; i < t.pixels.size() && !alpha; i += 4) t.pixels[i] = 255;
  onWhite(t);
  return true;
}

// A file's own thumbnail, read whole (a photo) or from its frame a tenth of the way in (a video),
// and kept on disk.
bool makeAndKeep(const Entry& entry, const std::wstring& key, const std::atomic<bool>& quit, Thumb& t) {
  const std::wstring file = thumbFile(entry);
  if (isVideo(entry.ext)) {
    if (!videoThumb(entry.path, kThumbSide, quit, t.width, t.height, t.pixels, t.duration)) return false;
    // A video's duration is kept beside its thumbnail.
    std::ofstream(cachePath(key, L"txt")) << t.duration;
  } else {
    std::unique_ptr<Decoded> d(decodeThumb(entry.path, kThumbSide));
    if (!d->ok) return false;
    takePixels(t, *d);
    onWhite(t);
  }
  writeCached(file, t);
  return true;
}

}  // namespace

void Thumbs::post(Thumb* t) {
  if (!PostMessageW(hwnd_, WM_APP_THUMB, 0, reinterpret_cast<LPARAM>(t))) delete t;
}

void Thumbs::run(bool quickOnly) {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
  for (;;) {
    Job job;
    Kind kind = Kind::Quick;
    {
      std::unique_lock lock(mutex_);
      while (!quit_ && !take(quickOnly, job, kind)) wake_.wait(lock);
      if (quit_) break;
    }
    if (kind == Kind::Rest) makeRest(job);
    else pass(job, kind);
  }
  releaseWic();
  CoUninitialize();
}

// A file of the rest of the tab: made and kept, unless it is there from before. The window is told
// nothing.
void Thumbs::makeRest(const Job& job) {
  const auto there = [](const std::wstring& file) { return GetFileAttributesW(file.c_str()) != INVALID_FILE_ATTRIBUTES; };
  Thumb t;
  const bool ok = (there(thumbFile(job.file)) && (!isVideo(job.file.ext) || there(cachePath(job.key, L"txt")))) ||
                  makeAndKeep(job.file, job.key, quit_, t);
  {
    std::lock_guard lock(mutex_);
    making_.erase(job.key);
    if (!ok && !quit_) failed_.insert(job.key);
    if (!restLeft_ && restSince_ > 0) {
      logLine("thumbs: the rest of the tab (%zu files) took %.1f s", rest_.size(), now() - restSince_);
      restSince_ = 0;
    }
  }
  wake_.notify_all();  // (a card may wait for this very one)
}

// A card's quick or slow pass, sent to the window.
void Thumbs::pass(const Job& job, Kind kind) {
  const std::wstring file = thumbFile(job.file);
  auto t = std::make_unique<Thumb>();
  t->ticket = job.ticket;
  t->key = job.key;
  const bool video = isVideo(job.file.ext), online = onlineOnly(job.file);
  // (A video's thumbnail whose duration the pruning took is made again, and shows meanwhile.)
  const bool timed = !video || bool(std::ifstream(cachePath(job.key, L"txt")) >> t->duration) || online;
  bool done = true;
  if (kind == Kind::Quick) {
    // What takes a moment: the thumbnail kept from before or, for now, the small picture inside
    // the photo. The photo itself waits its turn among the slow ones.
    t->ok = readCached(file, *t);
    done = t->ok && timed;
    if (!t->ok && !video && !online) {
      std::unique_ptr<Decoded> d(decodeRough(job.file.path));
      if (d->ok) {
        takePixels(*t, *d);
        onWhite(*t);
        t->ok = true;
      }
    }
    t->rough = t->ok && !done;
  } else {
    // (Made meanwhile for the rest of the tab, it is on disk. One kept only online is downloaded
    // when Windows has no thumbnail of it, being on screen, but not a video.)
    t->ok = (timed && readCached(file, *t)) || (online && windowsThumb(job.file.path, *t)) ||
            (!(online && video) && makeAndKeep(job.file, job.key, quit_, *t));
  }
  {
    std::lock_guard lock(mutex_);
    busy_.erase(job.ticket);
    if (kind == Kind::Slow) making_.erase(job.key);
    (done ? finished_ : roughed_).insert(job.ticket);
  }
  wake_.notify_all();
  if (done || t->ok) post(t.release());
}

namespace {

struct BenchTotals {
  double make = 0, keep = 0, read = 0, video = 0;
  int photos = 0, videos = 0;
};

void benchVideo(FILE* f, const Entry& e, BenchTotals& totals) {
  std::atomic<bool> quit{false};
  Thumb t;
  const double v0 = now();
  const bool ok = videoThumb(e.path, kThumbSide, quit, t.width, t.height, t.pixels, t.duration);
  const double took = now() - v0;
  fprintf(f, "%-28ls %4ux%-4u  video %7.1f ms%s\n", e.name.c_str(), t.width, t.height, took * 1000,
          ok ? "" : " (fallo)");
  totals.video += took, totals.videos++;
}

// `file`: where its thumbnail is kept and read back meanwhile.
void benchPhoto(FILE* f, const Entry& e, const std::wstring& file, BenchTotals& totals) {
  const double r0 = now();
  std::unique_ptr<Decoded> rough(decodeRough(e.path));
  const double t0 = now();
  std::unique_ptr<Decoded> d(decodeThumb(e.path, kThumbSide));
  const double t1 = now();
  if (!d->ok) {
    fprintf(f, "%-28ls no se pudo leer\n", e.name.c_str());
    return;
  }
  Thumb t;
  takePixels(t, *d);
  const double t2 = now();
  writeCached(file, t);
  const double t3 = now();
  Thumb back;
  bool read = readCached(file, back);  // (the first time, the antivirus looks at the new file)
  double t4 = now();
  for (int again = 0; again < 3; again++) {
    const double from = now();
    Thumb once;
    read = readCached(file, once) && read;
    t4 = std::min(t4, t3 + now() - from);
  }
  WIN32_FILE_ATTRIBUTE_DATA info{};
  GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &info);
  fprintf(f, "%-28ls %4ux%-4u  hacer %7.1f ms  guardar %6.1f ms  leer %6.1f ms%s  %lu KB  incrustada %.1f ms (%ux%u)\n",
          e.name.c_str(), t.width, t.height, (t1 - t0) * 1000, (t3 - t2) * 1000, (t4 - t3) * 1000,
          read ? "" : " (fallo)", info.nFileSizeLow / 1024, (t0 - r0) * 1000, rough->ok ? rough->width : 0,
          rough->ok ? rough->height : 0);
  DeleteFileW(file.c_str());
  totals.make += t1 - t0, totals.keep += t3 - t2, totals.read += t4 - t3, totals.photos++;
}

}  // namespace

int benchThumbs(const std::wstring& folder, const std::wstring& report) {
  bool ok = false;
  const std::vector<Entry> files = listFolder(folder, ok);
  FILE* f = nullptr;
  _wfopen_s(&f, report.c_str(), L"w");
  if (!ok || !f) return 1;
  wchar_t temp[MAX_PATH];
  GetTempPathW(MAX_PATH, temp);
  const std::wstring file = std::wstring(temp) + L"chrono2-bench." + kCacheType;
  BenchTotals totals;
  for (auto& e : files) {
    if (isVideo(e.ext)) benchVideo(f, e, totals);
    else if (isImage(e.ext)) benchPhoto(f, e, file, totals);
  }
  if (const int n = totals.photos)
    fprintf(f, "\n%d fotos: hacer %.1f ms, guardar %.1f ms, leer %.1f ms de media\n", n, totals.make / n * 1000,
            totals.keep / n * 1000, totals.read / n * 1000);
  if (totals.videos) fprintf(f, "\n%d videos: %.1f ms de media\n", totals.videos, totals.video / totals.videos * 1000);
  fclose(f);
  return 0;
}
