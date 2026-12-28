// The editor's files (edit_files.h).
#include "edit_files.h"

#include "image.h"
#include "webp.h"

#include <cstring>

namespace edit {
namespace {

using Bytes = std::vector<uint8_t>;

const wchar_t* kFolder = L"Originales de Chrono";
// An edited photo may be saved over again, so a little above "Guardar como".
constexpr float kJpegQuality = 0.95f;
// How far a photo's date may be from its record's and still be the same photo, in nanoseconds: FAT
// keeps dates to two seconds, so a folder copied to a memory card keeps its originals.
constexpr uint64_t kDateSlack = 2000000000;
constexpr int64_t kMaxReadSize = 1ll << 30;  // a photo read whole for its EXIF
// An antivirus or Windows' thumbnailer may hold a file for a moment: moving it into place is tried
// again for half a second.
constexpr int kPutRetries = 10;
constexpr DWORD kPutRetryMs = 50;

bool jpegExt(const std::wstring& e) { return e == L"jpg" || e == L"jpeg" || e == L"jfif"; }

// The files are handled through Windows' error codes: 0 when it worked.
DWORD result(BOOL ok) { return ok ? 0 : GetLastError(); }
bool missing(DWORD error) { return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND; }
DWORD exists(const std::wstring& path, bool& there) {
  const DWORD error = result(GetFileAttributesW(longPath(path).c_str()) != INVALID_FILE_ATTRIBUTES);
  there = !error;
  return missing(error) ? 0 : error;
}
DWORD removeFile(const std::wstring& path) { return result(DeleteFileW(longPath(path).c_str())); }

DWORD readFile(const std::wstring& path, Bytes& out) {
  HANDLE h = CreateFileW(longPath(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return GetLastError();
  LARGE_INTEGER size{};
  DWORD error = result(GetFileSizeEx(h, &size)), got = 0;
  if (!error && size.QuadPart > kMaxReadSize) error = ERROR_FILE_TOO_LARGE;
  if (!error) {
    out.resize(size_t(size.QuadPart));
    if (!out.empty()) error = result(ReadFile(h, out.data(), DWORD(out.size()), &got, nullptr));
    out.resize(got);
  }
  CloseHandle(h);
  return error;
}

// Written whole and flushed to disk, or an error.
DWORD writeFile(const std::wstring& path, const void* data, size_t size) {
  HANDLE h =
      CreateFileW(longPath(path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return GetLastError();
  DWORD written = 0;
  DWORD error = result(WriteFile(h, data, DWORD(size), &written, nullptr));
  if (!error && written != size) error = ERROR_DISK_FULL;
  if (!error) error = result(FlushFileBuffers(h));
  if (!CloseHandle(h) && !error) error = GetLastError();
  return error;
}

// Moves the finished file over `dest`.
DWORD put(const std::wstring& temp, const std::wstring& dest) {
  for (int tries = 0;; tries++) {
    const DWORD error =
        result(MoveFileExW(longPath(temp).c_str(), longPath(dest).c_str(), MOVEFILE_REPLACE_EXISTING));
    if (tries >= kPutRetries || (error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION)) return error;
    Sleep(kPutRetryMs);
  }
}

// The file as it is written, beside its destination, before it takes its place.
std::wstring tempFor(const std::wstring& dest) {
  const std::wstring ext = extensionOf(dest);
  return dest.substr(0, dest.size() - ext.size()) + ext + L".chrono-tmp";
}

// Copies `from` over `to`: a flushed temporary file put in its place.
DWORD copyOver(const std::wstring& from, const std::wstring& to) {
  const std::wstring temp = tempFor(to);
  DWORD error = result(CopyFileW(longPath(from).c_str(), longPath(temp).c_str(), FALSE));
  if (error) return error;  // (Windows removes what it had copied)
  HANDLE h = CreateFileW(longPath(temp).c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  error = result(h != INVALID_HANDLE_VALUE);
  if (!error) {
    error = result(FlushFileBuffers(h));
    CloseHandle(h);
  }
  if (!error) error = put(temp, to);
  if (error) {
    SetFileAttributesW(longPath(temp).c_str(), FILE_ATTRIBUTE_NORMAL);  // (a read-only photo's copy is read-only)
    removeFile(temp);
  }
  return error;
}

// Where an original's record is: the size and date of the photo Chrono wrote in its place.
std::wstring recordOf(const std::wstring& backup) { return backup + L".chrono"; }

// A photo's size and date (nanoseconds since 1970), as a record keeps them.
struct Stamp {
  uint64_t size = 0, date = 0;
};
DWORD stampOf(const std::wstring& photo, Stamp& out) {
  WIN32_FILE_ATTRIBUTE_DATA data{};
  if (!GetFileAttributesExW(longPath(photo).c_str(), GetFileExInfoStandard, &data)) return GetLastError();
  out.size = uint64_t(data.nFileSizeHigh) << 32 | data.nFileSizeLow;
  const uint64_t ticks = uint64_t(data.ftLastWriteTime.dwHighDateTime) << 32 | data.ftLastWriteTime.dwLowDateTime;
  constexpr uint64_t k1970 = 116444736000000000ull;
  out.date = ticks > k1970 ? (ticks - k1970) * 100 : 0;
  return 0;
}

// Whether `backup` is the original of the photo that is at `photo` now, by its record. One with no
// record, from before them, is.
DWORD belongs(const std::wstring& photo, const std::wstring& backup, bool& yes) {
  yes = false;
  Bytes record;
  if (const DWORD error = readFile(recordOf(backup), record)) {
    yes = missing(error);
    return yes ? 0 : error;
  }
  const std::string text(record.begin(), record.end());
  unsigned long long size = 0, date = 0;
  int end = 0;
  const bool good = sscanf_s(text.c_str(), "%llu %llu%n", &size, &date, &end) == 2 && size_t(end) == text.size();
  Stamp now;
  if (const DWORD error = stampOf(photo, now)) return error;
  yes = good && size == now.size && (date > now.date ? date - now.date : now.date - date) <= kDateSlack;
  return 0;
}

// Keeps an original that is some other photo's under a free name, "foto (anterior).jpg", with a
// record no photo matches, so it is never put over a photo of that name. Nothing is deleted.
DWORD setAside(const std::wstring& backup) {
  const std::wstring ext = extensionOf(backup);
  const std::wstring tail = ext.empty() ? L"" : backup.substr(backup.size() - ext.size() - 1);
  const std::wstring stem = backup.substr(0, backup.size() - tail.size());
  std::wstring aside;
  for (int n = 1;; n++) {
    aside = stem + (n == 1 ? L" (anterior)" : L" (anterior " + std::to_wstring(n) + L")") + tail;
    bool file = false, record = false;
    if (const DWORD error = exists(aside, file)) return error;
    if (const DWORD error = exists(recordOf(aside), record)) return error;
    if (!file && !record) break;
  }
  if (const DWORD error = writeFile(recordOf(aside), "apartada", 8)) {
    removeFile(recordOf(aside));
    return error;
  }
  if (const DWORD error = result(MoveFileExW(longPath(backup).c_str(), longPath(aside).c_str(), 0))) {
    removeFile(recordOf(aside));
    return error;
  }
  removeFile(recordOf(backup));
  return 0;
}

// A photo inside "Originales de Chrono" is an original Chrono keeps: it is never replaced.
bool keptByChrono(const std::wstring& photo) {
  return CompareStringOrdinal(nameOf(folderOf(photo)).c_str(), -1, kFolder, -1, TRUE) == CSTR_EQUAL;
}

// --- The EXIF ------------------------------------------------------------------------------------

// JPEG markers.
constexpr uint8_t kMarkerApp0 = 0xe0, kMarkerApp1 = 0xe1, kMarkerScan = 0xda, kMarkerEnd = 0xd9;
// TIFF's tags and types, as an EXIF uses them.
constexpr size_t kTagOrientation = 0x0112;
constexpr size_t kTagJpegStart = 0x0201, kTagJpegLength = 0x0202;    // a preview as a JPEG
constexpr size_t kTagStripStarts = 0x0111, kTagStripLengths = 0x0117;  // a preview as strips of pixels
constexpr size_t kTypeShort = 3, kTypeLong = 4;
constexpr size_t kIfdEntry = 12;  // the bytes of an entry of a directory (IFD)

// The photo's raw EXIF (a TIFF structure), from a JPEG, a PNG or a WebP.
Bytes rawExif(const std::wstring& photo) {
  Bytes file;
  if (readFile(photo, file)) return {};
  const size_t n = file.size();
  auto be = [&](size_t at, int bytes) {
    size_t v = 0;
    for (int i = 0; i < bytes; i++) v = v << 8 | file[at + i];
    return v;
  };
  auto is = [&](size_t at, const char* tag, size_t size) { return at + size <= n && !memcmp(&file[at], tag, size); };
  auto part = [&](size_t at, size_t size) {
    if (at > n || size > n - at) return Bytes{};
    if (size >= 6 && is(at, "Exif\0\0", 6)) at += 6, size -= 6;  // (some WebP files carry the JPEG's header too)
    return Bytes(file.begin() + at, file.begin() + at + size);
  };
  if (is(0, "\xff\xd8", 2)) {
    for (size_t at = 2; at + 4 <= n && file[at] == 0xff;) {
      const uint8_t marker = file[at + 1];
      if (marker == 0xff) {  // padding
        at++;
        continue;
      }
      if (marker == kMarkerScan || marker == kMarkerEnd) break;  // the picture itself
      const size_t size = be(at + 2, 2);
      if (marker == kMarkerApp1 && size >= 8 && is(at + 4, "Exif\0\0", 6)) return part(at + 4, size - 2);
      at += 2 + size;
    }
  } else if (is(0, "\x89PNG\r\n\x1a\n", 8)) {
    for (size_t at = 8; at + 12 <= n;) {
      const size_t size = be(at, 4);
      if (is(at + 4, "eXIf", 4)) return part(at + 8, size);
      at += 12 + size;
    }
  } else if (is(0, "RIFF", 4) && is(8, "WEBP", 4)) {
    for (size_t at = 12; at + 8 <= n;) {
      const size_t size = file[at + 4] | file[at + 5] << 8 | file[at + 6] << 16 | size_t(file[at + 7]) << 24;
      if (is(at, "EXIF", 4)) return part(at + 8, size);
      at += 8 + size + (size & 1);
    }
  }
  return {};
}

// Makes an EXIF go with the edited pixels. They are already upright, so the orientation says so; and
// the small preview of the old photo is left out (Windows may show it as the file's thumbnail): the
// second IFD, where it lives, is unlinked, and the picture it points to is zeroed, since unlinked
// alone it stayed in the file, with whatever a crop took out of the photo. A preview a camera keeps
// in its own maker note stays: its layout is each maker's.
void tidyExif(Bytes& exif) {
  const bool big = exif.size() >= 8 && !memcmp(exif.data(), "MM\0\x2a", 4);
  if (!big && !(exif.size() >= 8 && !memcmp(exif.data(), "II\x2a\0", 4))) return;
  auto fits = [&](size_t at, size_t size) { return at <= exif.size() && size <= exif.size() - at; };
  auto read = [&](size_t at, size_t size) {
    size_t v = 0;
    for (size_t i = 0; i < size; i++) v |= size_t(exif[at + i]) << 8 * (big ? size - 1 - i : i);
    return v;
  };
  const size_t first = read(4, 4);
  if (!fits(first, 2)) return;
  const size_t tags = read(first, 2);
  for (size_t i = 0; i < tags; i++) {
    const size_t entry = first + 2 + i * kIfdEntry;
    if (!fits(entry, kIfdEntry)) break;
    if (read(entry, 2) != kTagOrientation || read(entry + 2, 2) != kTypeShort) continue;
    exif[entry + 8] = big ? 0 : 1;
    exif[entry + 9] = big ? 1 : 0;
  }
  const size_t link = first + 2 + tags * kIfdEntry;
  if (!fits(link, 4)) return;
  const size_t second = read(link, 4);
  // A tag's numbers (SHORT or LONG), in the entry itself when they fit in its four bytes.
  auto values = [&](size_t entry, std::vector<size_t>& out) {
    const size_t type = read(entry + 2, 2), size = type == kTypeShort ? 2 : type == kTypeLong ? 4 : 0, count = read(entry + 4, 4);
    if (!size) return;
    const size_t at = count * size <= 4 ? entry + 8 : read(entry + 8, 4);
    for (size_t i = 0; i < count && fits(at + i * size, size); i++) out.push_back(read(at + i * size, size));
  };
  // The preview is a JPEG (its place and its length) or strips of pixels (theirs).
  std::vector<size_t> starts, lengths;
  for (size_t i = 0, count = second && fits(second, 2) ? read(second, 2) : 0; i < count; i++) {
    const size_t entry = second + 2 + i * kIfdEntry;
    if (!fits(entry, kIfdEntry)) break;
    const size_t tag = read(entry, 2);
    if (tag == kTagJpegStart || tag == kTagStripStarts) values(entry, starts);
    if (tag == kTagJpegLength || tag == kTagStripLengths) values(entry, lengths);
  }
  for (size_t i = 0; i < std::min(starts.size(), lengths.size()); i++) {
    if (starts[i] >= exif.size()) continue;
    memset(&exif[starts[i]], 0, std::min(lengths[i], exif.size() - starts[i]));
  }
  memset(&exif[link], 0, 4);
}

// --- Writing the picture -------------------------------------------------------------------------

void appendBigEndian(Bytes& out, size_t v, int bytes) {
  for (int i = 0; i < bytes; i++) out.push_back(uint8_t(v >> 8 * (bytes - 1 - i)));
}
void appendLittleEndian(Bytes& out, size_t v, int bytes) {
  for (int i = 0; i < bytes; i++) out.push_back(uint8_t(v >> 8 * i));
}

constexpr size_t kPngIhdrEnd = 8 + 25;  // PNG's signature and its first chunk, IHDR

// Puts an EXIF into a file just encoded.
void addExif(Bytes& file, const Bytes& exif, const std::wstring& ext, const Upright& px, bool opaque) {
  if (exif.empty()) return;
  Bytes part;
  if (jpegExt(ext)) {
    if (exif.size() + 8 > 0xffff) return;  // (it came from a PNG or a WebP, where it may be larger)
    part = {0xff, kMarkerApp1};
    appendBigEndian(part, exif.size() + 8, 2);
    part.insert(part.end(), {'E', 'x', 'i', 'f', 0, 0});
    part.insert(part.end(), exif.begin(), exif.end());
    // After the JFIF header, which goes first.
    const size_t at = file[2] == 0xff && file[3] == kMarkerApp0 ? 4 + (size_t(file[4]) << 8 | file[5]) : 2;
    file.insert(file.begin() + at, part.begin(), part.end());
  } else if (ext == L"png") {
    appendBigEndian(part, exif.size(), 4);
    part.insert(part.end(), {'e', 'X', 'I', 'f'});
    part.insert(part.end(), exif.begin(), exif.end());
    appendBigEndian(part, crc32(&part[4], part.size() - 4), 4);
    file.insert(file.begin() + kPngIhdrEnd, part.begin(), part.end());
  } else if (ext == L"webp") {
    // An extended WebP: its header says what comes, then the picture and the EXIF.
    part = {'R', 'I', 'F', 'F'};
    appendLittleEndian(part, 4 + 18 + (file.size() - 12) + 8 + exif.size() + (exif.size() & 1), 4);
    part.insert(part.end(), {'W', 'E', 'B', 'P', 'V', 'P', '8', 'X', 10, 0, 0, 0});
    constexpr size_t kHasExif = 0x08, kHasAlpha = 0x10;  // VP8X's flags
    appendLittleEndian(part, kHasExif | (opaque ? 0 : kHasAlpha), 4);
    appendLittleEndian(part, px.w - 1, 3);
    appendLittleEndian(part, px.h - 1, 3);
    part.insert(part.end(), file.begin() + 12, file.end());
    part.insert(part.end(), {'E', 'X', 'I', 'F'});
    appendLittleEndian(part, exif.size(), 4);
    part.insert(part.end(), exif.begin(), exif.end());
    if (exif.size() & 1) part.push_back(0);
    file = std::move(part);
  }
}

void writeOption(IPropertyBag2* bag, const wchar_t* name, VARIANT& v) {
  PROPBAG2 p{};
  p.pstrName = const_cast<wchar_t*>(name);
  bag->Write(1, &p, &v);
}

// A JPEG, PNG, BMP or TIFF in memory. A photo with no transparency is written without an alpha
// channel, as it most likely was. In a JPEG, which has none, what shows through is white, as on the cards.
bool encodeWic(const Upright& px, bool opaque, const std::wstring& ext, Bytes& out) {
  const bool jpeg = jpegExt(ext), bmp = ext == L"bmp";
  if (jpeg && !opaque) {
    Upright paper = px;
    layOnWhite(paper.bgra);
    return encodeWic(paper, true, ext, out);
  }
  const GUID container = jpeg            ? GUID_ContainerFormatJpeg
                         : ext == L"png" ? GUID_ContainerFormatPng
                         : bmp           ? GUID_ContainerFormatBmp
                                         : GUID_ContainerFormatTiff;
  IWICImagingFactory* f = wicFactory();
  ComPtr<IStream> stream;
  ComPtr<IWICBitmapEncoder> encoder;
  ComPtr<IWICBitmapFrameEncode> frame;
  ComPtr<IPropertyBag2> bag;
  if (!f || FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) ||
      FAILED(f->CreateEncoder(container, nullptr, &encoder)) ||
      FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
      FAILED(encoder->CreateNewFrame(&frame, &bag)))
    return false;
  VARIANT v;
  VariantInit(&v);
  if (jpeg) {
    v.vt = VT_R4;
    v.fltVal = kJpegQuality;
    writeOption(bag.Get(), L"ImageQuality", v);
    v.vt = VT_UI1;
    v.bVal = WICJpegYCrCbSubsampling444;
    writeOption(bag.Get(), L"JpegYCrCbSubsampling", v);
  } else if (bmp && !opaque) {
    v.vt = VT_BOOL;
    v.boolVal = VARIANT_TRUE;
    writeOption(bag.Get(), L"EnableV5Header32bppBGRA", v);
  }
  const GUID want = jpeg || opaque ? GUID_WICPixelFormat24bppBGR : GUID_WICPixelFormat32bppBGRA;
  WICPixelFormatGUID format = want;
  ComPtr<IWICBitmap> bitmap;
  ComPtr<IWICFormatConverter> source;
  if (FAILED(frame->Initialize(bag.Get())) || FAILED(frame->SetSize(px.w, px.h)) ||
      (jpeg && FAILED(frame->SetResolution(96, 96))) || FAILED(frame->SetPixelFormat(&format)) || format != want ||
      FAILED(f->CreateBitmapFromMemory(px.w, px.h, GUID_WICPixelFormat32bppBGRA, px.w * 4, UINT(px.bgra.size()),
                                       const_cast<uint8_t*>(px.bgra.data()), &bitmap)) ||
      FAILED(f->CreateFormatConverter(&source)) ||
      FAILED(source->Initialize(bitmap.Get(), want, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) ||
      FAILED(frame->WriteSource(source.Get(), nullptr)) || FAILED(frame->Commit()) || FAILED(encoder->Commit()))
    return false;
  HGLOBAL memory = nullptr;
  STATSTG stat{};
  if (FAILED(GetHGlobalFromStream(stream.Get(), &memory)) || FAILED(stream->Stat(&stat, STATFLAG_NONAME))) return false;
  const auto* data = static_cast<const uint8_t*>(GlobalLock(memory));
  if (!data) return false;
  out.assign(data, data + stat.cbSize.QuadPart);
  GlobalUnlock(memory);
  return true;
}

// Writes the pixels, with `photo`'s EXIF, to a temporary file beside `dest`, flushed to disk, and only
// then puts it in `dest`'s place, so a failure leaves `dest` as it was.
std::wstring writePhoto(const Upright& px, const std::wstring& dest, const std::wstring& photo) {
  Bytes file;
  try {
    const std::wstring ext = extensionOf(dest);
    bool opaque = true;
    for (size_t i = 3; i < px.bgra.size() && opaque; i += 4) opaque = px.bgra[i] == 255;
    if (!(ext == L"webp" ? encodeWebpLossless(px.bgra.data(), px.w, px.h, size_t(px.w) * 4, file)
                         : encodeWic(px, opaque, ext, file)))
      return say::notConverted();
    Bytes exif = rawExif(photo);
    tidyExif(exif);
    addExif(file, exif, ext, px, opaque);
  } catch (const std::bad_alloc&) {
    return say::notEnoughMemory();
  }
  const std::wstring temp = tempFor(dest);
  DWORD error = writeFile(temp, file.data(), file.size());
  if (!error) error = put(temp, dest);
  if (!error) return L"";
  removeFile(temp);
  return winError(error);
}

}  // namespace

bool writable(const std::wstring& ext) {
  return jpegExt(ext) || ext == L"png" || ext == L"webp" || ext == L"bmp" || ext == L"tif" || ext == L"tiff";
}
bool editable(const std::wstring& ext) { return writable(ext) || ext == L"avif"; }

bool animated(const std::wstring& photo) {
  HANDLE h = CreateFileW(longPath(photo).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  auto read = [&](uint64_t at, uint8_t* out, DWORD size) {
    LARGE_INTEGER to;
    to.QuadPart = LONGLONG(at);
    DWORD got = 0;
    return SetFilePointerEx(h, to, nullptr, FILE_BEGIN) && ReadFile(h, out, size, &got, nullptr) && got == size;
  };
  bool moves = false;
  uint8_t head[21];
  if (read(0, head, sizeof head)) {
    // A WebP's extended header says so in its flags.
    if (!memcmp(head, "RIFF", 4) && !memcmp(head + 8, "WEBP", 4)) {
      moves = !memcmp(head + 12, "VP8X", 4) && (head[20] & 0x02);
    } else if (!memcmp(head, "\x89PNG\r\n\x1a\n", 8)) {
      // An animated PNG has an `acTL` chunk before its first picture data.
      uint8_t chunk[8];
      for (uint64_t at = 8; read(at, chunk, sizeof chunk);) {
        moves = !memcmp(chunk + 4, "acTL", 4);
        if (moves || !memcmp(chunk + 4, "IDAT", 4) || !memcmp(chunk + 4, "IEND", 4)) break;
        at += 12 + (uint64_t(chunk[0]) << 24 | chunk[1] << 16 | chunk[2] << 8 | chunk[3]);
      }
    }
  }
  CloseHandle(h);
  return moves;
}

bool severalPages(const std::wstring& photo) {
  const std::wstring ext = extensionOf(photo);
  if (ext != L"tif" && ext != L"tiff") return false;
  IWICImagingFactory* f = wicFactory();
  ComPtr<IWICBitmapDecoder> decoder;
  UINT count = 0, pages = 0;
  if (!f || FAILED(f->CreateDecoderFromFilename(longPath(photo).c_str(), nullptr, GENERIC_READ,
                                                WICDecodeMetadataCacheOnDemand, &decoder)) ||
      FAILED(decoder->GetFrameCount(&count)))
    return false;
  for (UINT i = 0; i < count && pages < 2; i++) {
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICMetadataQueryReader> tags;
    PROPVARIANT kind;
    PropVariantInit(&kind);
    if (FAILED(decoder->GetFrame(i, &frame))) continue;
    // (A small copy of another page, or a mask of what is transparent in it, is no page.)
    constexpr ULONG kSmallCopy = 1, kMask = 4;
    if (SUCCEEDED(frame->GetMetadataQueryReader(&tags))) tags->GetMetadataByName(L"/ifd/{ushort=254}", &kind);
    if (kind.vt != VT_UI4 || !(kind.ulVal & (kSmallCopy | kMask))) pages++;
    PropVariantClear(&kind);
  }
  return pages > 1;
}

std::wstring backupOf(const std::wstring& photo) { return folderOf(photo) + L"\\" + kFolder + L"\\" + nameOf(photo); }

bool hasBackup(const std::wstring& photo) {
  const std::wstring backup = backupOf(photo);
  const DWORD attributes = GetFileAttributesW(longPath(backup).c_str());
  bool yes = false;
  return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY) &&
         !belongs(photo, backup, yes) && yes;
}

std::wstring replace(const std::wstring& photo, const Upright& pixels) {
  if (!writable(extensionOf(photo))) return say::formatNotWritable();
  if (keptByChrono(photo)) return say::isKeptOriginal();
  if (animated(photo)) return say::wouldLoseMotion();
  if (severalPages(photo)) return say::wouldLosePages();
  const std::wstring backup = backupOf(photo), folder = folderOf(backup);
  auto unkept = [](DWORD error) { return say::with(say::cannotKeepOriginal, winError(error)); };
  bool kept = false, own = true;
  if (const DWORD error = exists(backup, kept)) return unkept(error);
  if (kept)
    if (const DWORD error = belongs(photo, backup, own)) return unkept(error);
  // The original of another photo that had this name: it makes way for this one's.
  if (kept && !own) {
    if (const DWORD error = setAside(backup)) return unkept(error);
    kept = false;
  }
  if (!kept) {
    if (!CreateDirectoryW(longPath(folder).c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
      return unkept(GetLastError());
    // Out of sight in Explorer, as Picasa's was.
    const DWORD attributes = GetFileAttributesW(longPath(folder).c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES)
      SetFileAttributesW(longPath(folder).c_str(), attributes | FILE_ATTRIBUTE_HIDDEN);
    if (const DWORD error = copyOver(photo, backup)) {
      RemoveDirectoryW(longPath(folder).c_str());  // (only when it is empty)
      return unkept(error);
    }
  }
  const std::wstring record = recordOf(backup);
  if (const std::wstring error = writePhoto(pixels, photo, photo); !error.empty()) {
    // The photo is as it was: the copy just made is no original of anything.
    if (!kept) {
      removeFile(backup);
      removeFile(record);
      RemoveDirectoryW(longPath(folder).c_str());
    }
    return say::with(say::cannotSavePhoto, error);
  }
  // Without its record the original would pass for one from before them, which is trusted, and with
  // an older one for another photo's.
  Stamp stamp;
  DWORD noted = stampOf(photo, stamp);
  const std::string text = std::to_string(stamp.size) + " " + std::to_string(stamp.date);
  if (!noted) noted = writeFile(record, text.data(), text.size());
  if (noted) removeFile(record);
  return L"";
}

std::wstring restore(const std::wstring& photo) {
  if (!writable(extensionOf(photo)) || keptByChrono(photo) || !hasBackup(photo))
    return say::noOriginal();
  const std::wstring backup = backupOf(photo);
  if (const DWORD error = copyOver(backup, photo)) return say::with(say::cannotRestore, winError(error));
  removeFile(backup);
  removeFile(recordOf(backup));
  // Only once it is empty: other photos of the folder may keep their originals there.
  RemoveDirectoryW(longPath(folderOf(backup)).c_str());
  return L"";
}

std::wstring saveCopy(const std::wstring& photo, const Upright& pixels, const std::wstring& dest) {
  if (sameOnDisk(photo, dest) || sameOnDisk(backupOf(photo), dest))
    return say::nameOfEdited();
  if (!writable(extensionOf(dest))) return say::pickFormat();
  const std::wstring error = writePhoto(pixels, dest, photo);
  return error.empty() ? L"" : say::with(say::cannotSaveCopy, error);
}

}  // namespace edit
