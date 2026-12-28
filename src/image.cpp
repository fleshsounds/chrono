#include "image.h"

#include "animation.h"
#include "photo_card.h"
#include "svg.h"

#include <propvarutil.h>
#include <shlwapi.h>
#include <wincodecsdk.h>

#include <atomic>
#include <cstring>
#include <fstream>
#include <regex>

#pragma comment(lib, "propsys.lib")

namespace {

// Pixels a decode may hold (v1's media::DECODE_LIMIT): a huge or forged image is refused instead
// of taking all the memory.
constexpr uint64_t kDecodeLimit = 512ull << 20;
// An animation's frames, all composed ahead, may take this much; past it they are made as they show (reel.h).
constexpr uint64_t kAnimationLimit = 256ull << 20;

const wchar_t* kExtensions[] = {L"jpg", L"jpeg", L"jfif", L"png", L"webp", L"gif",
                                L"bmp", L"tif",  L"tiff", L"avif", L"svg"};

// Chrono 1's video::EXTENSIONS.
const wchar_t* kVideoExtensions[] = {L"mp4", L"m4v", L"mkv", L"webm", L"mov", L"avi", L"wmv", L"flv",
                                     L"ts",  L"m2ts", L"mts", L"mpg", L"mpeg", L"3gp", L"ogv"};


// A JPEG is copied out this many rows at a time, so one nobody waits for any more can stop.
constexpr UINT kBandRows = 256;
// An SVG file past this is not read.
constexpr size_t kSvgFileLimit = 64u << 20;
// An animation's light copy is its whole first frame on its canvas, up to this many bytes.
constexpr uint64_t kStillFrameLimit = 32u << 20;
// The small picture inside a photo, when its shorter side is smaller, is no use.
constexpr UINT kRoughMinSide = 80;
// How far the small picture's shape may be from the photo's before its bars are cut off.
constexpr double kShapeTolerance = 1.02;

// The EXIF tags read for the info panel.
constexpr int kTagMake = 271, kTagModel = 272, kTagOrientation = 274, kTagExposure = 33434, kTagFNumber = 33437,
              kTagIso = 34855, kTagTaken = 36867, kTagFocal = 37386, kTagLens = 42036;

int64_t unixTime(FILETIME ft) {
  ULARGE_INTEGER u;
  u.LowPart = ft.dwLowDateTime;
  u.HighPart = ft.dwHighDateTime;
  return int64_t(u.QuadPart / 10000000ull) - 11644473600ll;
}

thread_local ComPtr<IWICImagingFactory> threadWic;

// The photo's decoder, from WIC for this thread.
HRESULT openDecoder(const std::wstring& path, ComPtr<IWICBitmapDecoder>& decoder) {
  IWICImagingFactory* f = wicFactory();
  return f ? f->CreateDecoderFromFilename(longPath(path).c_str(), nullptr, GENERIC_READ,
                                          WICDecodeMetadataCacheOnDemand, &decoder)
           : E_FAIL;
}

// A side `k` times as long, a pixel at least.
UINT scaledSide(UINT side, double k) { return std::max<UINT>(1, UINT(std::lround(side * k))); }

struct Prop {
  PROPVARIANT v;
  Prop() { PropVariantInit(&v); }
  ~Prop() { PropVariantClear(&v); }
};

bool query(IWICMetadataQueryReader* r, const wchar_t* name, Prop& out) {
  return r && SUCCEEDED(r->GetMetadataByName(name, &out.v)) && out.v.vt != VT_EMPTY;
}

std::wstring textOf(const PROPVARIANT& v) {
  std::wstring s;
  if (v.vt == VT_LPWSTR && v.pwszVal) s = v.pwszVal;
  if (v.vt == VT_LPSTR && v.pszVal) {
    // EXIF text is ASCII, often Latin-1 in practice.
    const std::string a = v.pszVal;
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, a.data(), (int)a.size(), nullptr, 0);
    UINT cp = n > 0 ? CP_UTF8 : 1252;
    n = MultiByteToWideChar(cp, 0, a.data(), (int)a.size(), nullptr, 0);
    s.resize(n);
    MultiByteToWideChar(cp, 0, a.data(), (int)a.size(), s.data(), n);
  }
  while (!s.empty() && (s.back() == L' ' || s.back() == L'\0')) s.pop_back();
  while (!s.empty() && s.front() == L' ') s.erase(s.begin());
  return s;
}

double numberOf(const PROPVARIANT& v) {
  switch (v.vt) {
    case VT_UI8: {  // unsigned rational: numerator low, denominator high
      const double den = v.uhVal.HighPart;
      return den ? v.uhVal.LowPart / den : 0;
    }
    case VT_I8: {
      const double den = (LONG)v.hVal.HighPart;
      return den ? (LONG)v.hVal.LowPart / den : 0;
    }
    case VT_R8: return v.dblVal;
    case VT_R4: return v.fltVal;
    case VT_UI4: return v.ulVal;
    case VT_UI2: return v.uiVal;
    case VT_UI1: return v.bVal;
    case VT_I4: return v.lVal;
    case VT_I2: return v.iVal;
    case VT_VECTOR | VT_UI2: return v.caui.cElems ? v.caui.pElems[0] : 0;
    case VT_VECTOR | VT_UI4: return v.caul.cElems ? v.caul.pElems[0] : 0;
    default: return 0;
  }
}

// Reads one EXIF tag by its container path, or by Windows' photo property as a fallback.
struct Exif {
  IWICMetadataQueryReader* reader;
  std::wstring ifd;  // "/app1/ifd" (JPEG), "/ifd" (TIFF), or empty
  // `sub`: the tag is in the Exif sub-IFD.
  bool get(int tag, bool sub, const wchar_t* policy, Prop& out) const {
    if (!ifd.empty()) {
      wchar_t name[96];
      swprintf_s(name, L"%s%s/{ushort=%d}", ifd.c_str(), sub ? L"/exif" : L"", tag);
      if (query(reader, name, out)) return true;
    }
    PropVariantClear(&out.v);
    return query(reader, policy, out);
  }
  // The tag as text or as a number: empty or 0 when the photo has none.
  std::wstring text(int tag, bool sub, const wchar_t* policy) const {
    Prop p;
    return get(tag, sub, policy, p) ? textOf(p.v) : std::wstring();
  }
  double number(int tag, bool sub, const wchar_t* policy) const {
    Prop p;
    return get(tag, sub, policy, p) ? numberOf(p.v) : 0;
  }
};

// EXIF's date taken as "YYYY:MM:DD HH:MM:SS", whether it comes as text or as a date.
std::wstring takenOf(const PROPVARIANT& v) {
  if (v.vt != VT_FILETIME) return textOf(v);
  SYSTEMTIME st;
  if (!FileTimeToSystemTime(&v.filetime, &st)) return L"";
  wchar_t buf[32];
  swprintf_s(buf, L"%04d:%02d:%02d %02d:%02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  return buf;
}

// The orientation in an EXIF block (a TIFF's header and first directory), 0 when it says none.
int orientationIn(const uint8_t* exif, size_t size) {
  const bool little = size && exif[0] == 'I';
  auto number = [&](size_t at, size_t bytes) {
    size_t v = 0;
    for (size_t i = 0; at + bytes <= size && i < bytes; i++) v = v << 8 | exif[at + (little ? bytes - 1 - i : i)];
    return v;
  };
  constexpr size_t kEntry = 12;  // a directory's entries, after how many there are
  const size_t directory = number(4, 4), entries = number(directory, 2);
  for (size_t i = 0; i < entries; i++) {
    const size_t at = directory + 2 + i * kEntry;
    if (number(at, 2) == kTagOrientation) return int(number(at + 8, 2));
  }
  return 0;
}

// A PNG's own, from its eXIf chunk, which WIC hands over as it is in the file: its size, its name, the
// EXIF block and a CRC.
int pngOrientation(IWICBitmapFrameDecode* frame) {
  constexpr size_t kBefore = 8, kAfter = 4;
  ComPtr<IWICMetadataBlockReader> blocks;
  UINT count = 0;
  if (FAILED(frame->QueryInterface(IID_PPV_ARGS(&blocks))) || FAILED(blocks->GetCount(&count))) return 0;
  for (UINT i = 0; i < count; i++) {
    ComPtr<IWICMetadataReader> block;
    GUID kind{};
    Prop chunk;
    if (FAILED(blocks->GetReaderByIndex(i, &block)) || FAILED(block->GetMetadataFormat(&kind)) ||
        kind != GUID_MetadataFormatUnknown || FAILED(block->GetValueByIndex(0, nullptr, nullptr, &chunk.v)) ||
        chunk.v.vt != VT_BLOB)
      continue;
    const BLOB& b = chunk.v.blob;
    if (b.cbSize > kBefore + kAfter && !memcmp(b.pBlobData + 4, "eXIf", 4))
      return orientationIn(b.pBlobData + kBefore, b.cbSize - kBefore - kAfter);
  }
  return 0;
}

void readCamera(IWICBitmapFrameDecode* frame, const GUID& container, Decoded& d) {
  ComPtr<IWICMetadataQueryReader> reader;
  if (FAILED(frame->GetMetadataQueryReader(&reader))) return;
  Exif exif{reader.Get(), container == GUID_ContainerFormatJpeg   ? L"/app1/ifd"
                          : container == GUID_ContainerFormatTiff ? L"/ifd"
                                                                  : L""};
  int o = (int)exif.number(kTagOrientation, false, L"System.Photo.Orientation");
  if (!o && container == GUID_ContainerFormatPng) o = pngOrientation(frame);
  if (o >= 1 && o <= 8 && container != GUID_ContainerFormatGif) d.orientation = o;
  Camera& c = d.camera;
  c.make = exif.text(kTagMake, false, L"System.Photo.CameraManufacturer");
  c.model = exif.text(kTagModel, false, L"System.Photo.CameraModel");
  c.lens = exif.text(kTagLens, true, L"System.Photo.LensModel");
  c.aperture = exif.number(kTagFNumber, true, L"System.Photo.FNumber");
  c.exposure = exif.number(kTagExposure, true, L"System.Photo.ExposureTime");
  c.focal = exif.number(kTagFocal, true, L"System.Photo.FocalLength");
  c.iso = (int)exif.number(kTagIso, true, L"System.Photo.ISOSpeed");
  Prop taken;
  if (exif.get(kTagTaken, true, L"System.Photo.DateTaken", taken)) c.taken = takenOf(taken.v);
}

}  // namespace

// (As WebView2 showed it: Adobe RGB or Display P3 photos would look dull or garish otherwise.)
ComPtr<IWICBitmapSource> toDisplay(IWICBitmapFrameDecode* frame, IWICBitmapSource* source, const GUID& format) {
  IWICImagingFactory* f = wicFactory();
  ComPtr<IWICBitmapSource> current = source;
  UINT count = 0;
  if (frame && SUCCEEDED(frame->GetColorContexts(0, nullptr, &count)) && count > 0) {
    std::vector<ComPtr<IWICColorContext>> contexts(count);
    std::vector<IWICColorContext*> raw(count);
    for (UINT i = 0; i < count; i++) {
      f->CreateColorContext(&contexts[i]);
      raw[i] = contexts[i].Get();
    }
    WICColorContextType type{};
    if (SUCCEEDED(frame->GetColorContexts(count, raw.data(), &count)) &&
        SUCCEEDED(raw[0]->GetType(&type)) && type == WICColorContextProfile) {
      ComPtr<IWICColorContext> srgb;
      f->CreateColorContext(&srgb);
      srgb->InitializeFromExifColorSpace(1);
      ComPtr<IWICFormatConverter> bgra;
      ComPtr<IWICColorTransform> transform;
      if (SUCCEEDED(f->CreateFormatConverter(&bgra)) &&
          SUCCEEDED(bgra->Initialize(current.Get(), GUID_WICPixelFormat32bppBGRA,
                                     WICBitmapDitherTypeNone, nullptr, 0,
                                     WICBitmapPaletteTypeCustom)) &&
          SUCCEEDED(f->CreateColorTransformer(&transform)) &&
          SUCCEEDED(transform->Initialize(bgra.Get(), raw[0], srgb.Get(),
                                          GUID_WICPixelFormat32bppBGRA))) {
        current = transform;
      }
    }
  }
  ComPtr<IWICFormatConverter> conv;
  f->CreateFormatConverter(&conv);
  if (FAILED(conv->Initialize(current.Get(), format, WICBitmapDitherTypeNone,
                              nullptr, 0, WICBitmapPaletteTypeCustom))) {
    // The color transform may refuse an odd format: straight conversion then.
    if (current.Get() == source) return nullptr;
    conv.Reset();
    f->CreateFormatConverter(&conv);
    if (FAILED(conv->Initialize(source, format, WICBitmapDitherTypeNone,
                                nullptr, 0, WICBitmapPaletteTypeCustom)))
      return nullptr;
  }
  return conv;
}

namespace {

// The picture turned as its EXIF orientation asks.
ComPtr<IWICBitmapSource> upright(ComPtr<IWICBitmapSource> source, int orientation) {
  static const WICBitmapTransformOptions turns[9] = {
      WICBitmapTransformRotate0, WICBitmapTransformRotate0, WICBitmapTransformFlipHorizontal,
      WICBitmapTransformRotate180, WICBitmapTransformFlipVertical,
      WICBitmapTransformOptions(WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal),
      WICBitmapTransformRotate90,
      WICBitmapTransformOptions(WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal),
      WICBitmapTransformRotate270};
  if (orientation <= 1 || orientation > 8) return source;
  // The flip-rotator wants its whole source at hand.
  ComPtr<IWICBitmap> held;
  ComPtr<IWICBitmapFlipRotator> turn;
  if (FAILED(wicFactory()->CreateBitmapFromSource(source.Get(), WICBitmapCacheOnLoad, &held)) ||
      FAILED(wicFactory()->CreateBitmapFlipRotator(&turn)) || FAILED(turn->Initialize(held.Get(), turns[orientation])))
    return source;
  return turn;
}

bool copyPixels(IWICBitmapSource* src, UINT w, UINT h, std::vector<uint8_t>& out, UINT band = 0,
                const std::function<bool()>& stale = nullptr) {
  try {
    out.resize(size_t(w) * h * 4);
  } catch (...) {
    return false;
  }
  if (!band || band >= h) return SUCCEEDED(src->CopyPixels(nullptr, w * 4, (UINT)out.size(), out.data()));
  for (UINT y = 0; y < h; y += band) {
    const WICRect rows{0, INT(y), INT(w), INT(std::min(band, h - y))};
    uint8_t* at = out.data() + size_t(y) * w * 4;
    if (stale() || FAILED(src->CopyPixels(&rows, w * 4, UINT(rows.Height) * w * 4, at))) return false;
  }
  return true;
}

// The photo's pixels as frames[0]; none when they could not be copied.
bool keepPixels(Decoded& d, IWICBitmapSource* display, UINT w, UINT h, UINT band = 0,
                const std::function<bool()>& stale = nullptr) {
  d.frames.emplace_back();
  if (copyPixels(display, w, h, d.frames[0], band, stale)) return true;
  d.frames.clear();
  return false;
}

// An animation's frames, composed ahead. One whose frames would take more than kAnimationLimit comes as
// its first one, and the rest are composed as it plays (reel.h).
bool composeAll(Animation& moving, const std::function<bool()>& stale, Decoded& d) {
  d.width = moving.width();
  d.height = moving.height();
  d.laps = moving.laps();
  d.streamed = uint64_t(d.width) * d.height * 4 * moving.count() > kAnimationLimit;
  const size_t count = d.streamed ? 1 : moving.count();
  while (d.frames.size() < count && !stale() && moving.next()) {
    d.frames.push_back(moving.canvas());
    d.delays.push_back(moving.delay());
  }
  return !stale() && !d.frames.empty();
}

// An animation's first frame on its canvas: it shows still until the rest comes.
bool composeFirst(Animation& moving, Decoded& d) {
  const UINT W = moving.width(), H = moving.height();
  if (uint64_t(W) * H * 4 > kStillFrameLimit || !moving.next()) return false;
  d.frames.push_back(moving.canvas());
  d.delays.push_back(0);
  d.width = d.fullWidth = W;
  d.height = d.fullHeight = H;
  return true;
}

bool readSvg(const std::wstring& path, Decoded& d) {
  std::ifstream in(longPath(path), std::ios::binary);
  if (!in) return false;
  std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (text.size() > kSvgFileLimit) return false;
  const size_t open = text.find("<svg");
  if (open == std::string::npos) return false;
  const std::string tag = text.substr(open, text.find('>', open) - open);
  auto attr = [&](const char* name) -> std::string {
    std::smatch m;
    std::regex re(std::string("\\s") + name + "\\s*=\\s*[\"']([^\"']*)[\"']");
    return std::regex_search(tag, m, re) ? m[1].str() : "";
  };
  auto length = [](const std::string& v) -> float {
    if (v.empty() || v.find('%') != std::string::npos) return 0;
    try {
      size_t used = 0;
      float n = std::stof(v, &used);
      const std::string unit = v.substr(used);
      if (unit == "pt") n *= 96.f / 72.f;
      else if (unit == "in") n *= 96.f;
      else if (unit == "cm") n *= 96.f / 2.54f;
      else if (unit == "mm") n *= 96.f / 25.4f;
      return n > 0 ? n : 0;
    } catch (...) {
      return 0;
    }
  };
  float w = length(attr("width")), h = length(attr("height"));
  float vw = 0, vh = 0;
  const std::string vb = attr("viewBox");
  if (!vb.empty()) {
    float x, y;
    if (sscanf_s(vb.c_str(), "%f%*[ ,]%f%*[ ,]%f%*[ ,]%f", &x, &y, &vw, &vh) != 4) vw = vh = 0;
  }
  // As a browser sizes an <img>: the attributes, the viewBox's ratio, or 300 × 150.
  if (!w && !h && vw > 0 && vh > 0) {
    w = vw;
    h = vh;
  } else if (w && !h) {
    h = vw > 0 && vh > 0 ? w * vh / vw : 150;
  } else if (h && !w) {
    w = vw > 0 && vh > 0 ? h * vw / vh : 300;
  } else if (!w && !h) {
    w = 300;
    h = 150;
  }
  PlainSvg plain = plainSvg(std::move(text), vw > 0 ? vw : w, vh > 0 ? vh : h);
  d.svg = true;
  d.svgText = std::move(plain.text);
  d.svgExact = plain.exact;
  d.svgWidth = w;
  d.svgHeight = h;
  d.width = (UINT)std::lround(w);
  d.height = (UINT)std::lround(h);
  return true;
}

// The longer side of an SVG's thumbnail: a very long one only shows its middle on the card.
constexpr double kSvgLongest = 4096;

// An SVG becomes a picture like any other, its shorter side at `side`, with nothing behind it. It is
// drawn in memory, off the window's thread and the graphics card.
bool drawSvg(Decoded& d, UINT side) {
  const double k = std::min(side / double(std::min(d.svgWidth, d.svgHeight)),
                            kSvgLongest / double(std::max(d.svgWidth, d.svgHeight)));
  const UINT w = std::max<UINT>(1, UINT(std::lround(d.svgWidth * k)));
  const UINT h = std::max<UINT>(1, UINT(std::lround(d.svgHeight * k)));
  ComPtr<ID2D1Factory1> factory;
  ComPtr<IWICBitmap> bitmap;
  ComPtr<ID2D1RenderTarget> target;
  ComPtr<ID2D1DeviceContext5> dc;
  const auto props = D2D1::RenderTargetProperties(
      D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
      96, 96);
  if (!wicFactory() || FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf())) ||
      FAILED(wicFactory()->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap)) ||
      FAILED(factory->CreateWicBitmapRenderTarget(bitmap.Get(), props, &target)) || FAILED(target.As(&dc)))
    return false;
  ComPtr<IStream> stream;
  stream.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(d.svgText.data()), UINT(d.svgText.size())));
  ComPtr<ID2D1SvgDocument> document;
  if (!stream || FAILED(dc->CreateSvgDocument(stream.Get(), D2D1::SizeF(d.svgWidth, d.svgHeight), &document)))
    return false;
  dc->BeginDraw();
  dc->Clear(D2D1::ColorF(0, 0));
  dc->SetTransform(D2D1::Matrix3x2F::Scale(w / d.svgWidth, h / d.svgHeight));
  dc->DrawSvgDocument(document.Get());
  if (FAILED(dc->EndDraw())) return false;
  d.frames.emplace_back();
  if (!copyPixels(bitmap.Get(), w, h, d.frames[0])) return false;
  d.width = w;
  d.height = h;
  d.svg = false;
  d.svgText.clear();
  return true;
}

}  // namespace

std::wstring longPath(const std::wstring& p) {
  if (p.size() < 248 || p.rfind(L"\\\\?\\", 0) == 0) return p;
  if (p.rfind(L"\\\\", 0) == 0) return L"\\\\?\\UNC\\" + p.substr(2);
  return L"\\\\?\\" + p;
}

bool isImage(const std::wstring& ext) {
  for (auto e : kExtensions)
    if (ext == e) return true;
  return false;
}

bool isVideo(const std::wstring& ext) {
  for (auto e : kVideoExtensions)
    if (ext == e) return true;
  return false;
}

std::vector<std::wstring> mediaExtensions() {
  std::vector<std::wstring> all(std::begin(kExtensions), std::end(kExtensions));
  all.insert(all.end(), std::begin(kVideoExtensions), std::end(kVideoExtensions));
  return all;
}

std::wstring mediaPattern() {
  std::wstring s;
  for (auto& e : mediaExtensions()) s += (s.empty() ? L"*." : L";*.") + e;
  return s;
}

std::wstring extensionOf(const std::wstring& path) {
  const size_t dot = path.find_last_of(L'.');
  const size_t slash = path.find_last_of(L"\\/");
  if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) return L"";
  return lower(path.substr(dot + 1));
}

std::wstring folderOf(const std::wstring& path) {
  const size_t slash = path.find_last_of(L"\\/");
  return slash == std::wstring::npos ? L"." : path.substr(0, slash);
}

std::wstring nameOf(const std::wstring& path) {
  const size_t slash = path.find_last_of(L"\\/");
  if (slash == std::wstring::npos) return path;
  return slash + 1 == path.size() ? plainPath(path) : path.substr(slash + 1);
}

std::wstring plainPath(const std::wstring& path) {
  if (path.rfind(L"\\\\?\\UNC\\", 0) == 0) return L"\\\\" + path.substr(8);
  if (path.rfind(L"\\\\?\\", 0) == 0) return path.substr(4);
  return path;
}

bool sameOnDisk(const std::wstring& a, const std::wstring& b) {
  auto id = [](const std::wstring& p, BY_HANDLE_FILE_INFORMATION& info) {
    HANDLE h = CreateFileW(longPath(p).c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const bool ok = GetFileInformationByHandle(h, &info) != FALSE;
    CloseHandle(h);
    return ok;
  };
  BY_HANDLE_FILE_INFORMATION x{}, y{};
  if (!id(a, x) || !id(b, y)) return lower(plainPath(a)) == lower(plainPath(b));
  return x.dwVolumeSerialNumber == y.dwVolumeSerialNumber && x.nFileIndexHigh == y.nFileIndexHigh &&
         x.nFileIndexLow == y.nFileIndexLow;
}

std::wstring driveOf(const std::wstring& path) {
  const std::wstring p = lower(plainPath(path));
  if (p.size() >= 3 && p[1] == L':' && p[2] == L'\\') return p.substr(0, 3);
  if (p.rfind(L"\\\\", 0) != 0) return L"";
  const size_t server = p.find(L'\\', 2);
  if (server == std::wstring::npos) return L"";
  return p.substr(0, p.find(L'\\', server + 1)) + L"\\";
}

bool statFile(const std::wstring& path, Entry& out) {
  WIN32_FILE_ATTRIBUTE_DATA a;
  if (!GetFileAttributesExW(longPath(path).c_str(), GetFileExInfoStandard, &a)) return false;
  if (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return false;
  out.path = path;
  out.name = nameOf(path);
  out.ext = extensionOf(path);
  out.size = (uint64_t(a.nFileSizeHigh) << 32) | a.nFileSizeLow;
  out.modified = unixTime(a.ftLastWriteTime);
  out.attributes = a.dwFileAttributes;
  return true;
}

namespace {

void readSizeAndDate(const WIN32_FIND_DATAW& found, Entry& file) {
  file.size = (uint64_t(found.nFileSizeHigh) << 32) | found.nFileSizeLow;
  file.modified = unixTime(found.ftLastWriteTime);
}

// The file's as listFolder gives it, to compare with: asked any other way, a file being written, or on a
// network drive, may answer something else.
FileStamp listedStamp(const std::wstring& path) {
  WIN32_FIND_DATAW fd;
  Entry file;
  HANDLE h = FindFirstFileExW(longPath(path).c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
  if (h == INVALID_HANDLE_VALUE) return {};
  FindClose(h);
  readSizeAndDate(fd, file);
  return stampOf(file);
}

}  // namespace

std::vector<Entry> listFolder(const std::wstring& folder, bool& ok, const std::function<bool()>& stop) {
  std::vector<Entry> files;
  // (A whole drive's path already ends in its slash.)
  const std::wstring inside = !folder.empty() && folder.back() == L'\\' ? folder : folder + L"\\";
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileExW(longPath(inside + L"*").c_str(), FindExInfoBasic, &fd,
                              FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
  ok = h != INVALID_HANDLE_VALUE;
  if (!ok) return files;
  do {
    if (stop && stop()) {
      ok = false;
      break;
    }
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
    Entry e;
    e.name = fd.cFileName;
    e.ext = extensionOf(e.name);
    if (!isImage(e.ext) && !isVideo(e.ext)) continue;
    e.path = inside + e.name;
    readSizeAndDate(fd, e);
    e.attributes = fd.dwFileAttributes;
    files.push_back(std::move(e));
  } while (FindNextFileW(h, &fd));
  FindClose(h);
  return files;
}

bool readBands(const std::wstring& path, UINT band, const std::function<uint8_t*(UINT y, UINT rows)>& where,
               const std::function<void(UINT y, UINT rows)>& done) {
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  if (FAILED(openDecoder(path, decoder)) || FAILED(decoder->GetFrame(0, &frame))) return false;
  UINT w = 0, h = 0;
  frame->GetSize(&w, &h);
  ComPtr<IWICBitmapSource> display = toDisplay(frame.Get(), frame.Get());
  if (!display || !w || !h) return false;
  for (UINT y = 0; y < h; y += band) {
    const WICRect rows{0, INT(y), INT(w), INT(std::min(band, h - y))};
    uint8_t* at = where(y, UINT(rows.Height));
    if (!at || FAILED(display->CopyPixels(&rows, w * 4, UINT(rows.Height) * w * 4, at))) return false;
    done(y, UINT(rows.Height));
  }
  return true;
}

namespace {

// What to say of a photo WIC could not open.
std::wstring openError(HRESULT hr, const std::wstring& ext) {
  if (hr == WINCODEC_ERR_COMPONENTNOTFOUND && (ext == L"avif" || ext == L"webp"))
    return ext == L"avif" ? say::noAvif()
                          : say::noWebp();
  if (hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) || hr == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND))
    return say::pictureGone();
  return say::brokenPicture();
}

// The whole photo made `sw` × `sh` (smaller): a JPEG is first read smaller by its decoder, much
// faster; anything else is read whole, a few rows at a time. Null when it cannot.
ComPtr<IWICBitmapSource> shrunk(IWICImagingFactory* f, const ComPtr<IWICBitmapFrameDecode>& frame, UINT w, UINT h,
                                UINT sw, UINT sh) {
  ComPtr<IWICBitmapSource> from = frame;
  if (auto lesser = reduced(f, frame, w, h, sw, sh)) from = lesser;
  ComPtr<IWICBitmapScaler> scaler;
  f->CreateBitmapScaler(&scaler);
  if (FAILED(scaler->Initialize(from.Get(), sw, sh, WICBitmapInterpolationModeFant))) return nullptr;
  return scaler;
}

}  // namespace

Decoded* decode(const std::wstring& path, UINT maxSide, const std::function<bool()>& stale) {
  auto* d = new Decoded;
  d->path = path;
  d->error = say::brokenPicture();
  const std::wstring ext = extensionOf(path);
  if (ext == L"svg") {
    d->ok = readSvg(path, *d);
    return d;
  }
  IWICImagingFactory* f = wicFactory();
  ComPtr<IWICBitmapDecoder> decoder;
  const HRESULT hr = openDecoder(path, decoder);
  if (FAILED(hr)) {
    d->error = openError(hr, ext);
    return d;
  }
  GUID container{};
  decoder->GetContainerFormat(&container);
  UINT count = 0;
  decoder->GetFrameCount(&count);
  if (!count) return d;
  ComPtr<IWICBitmapFrameDecode> frame;
  if (FAILED(decoder->GetFrame(0, &frame))) return d;
  UINT w = 0, h = 0;
  frame->GetSize(&w, &h);
  if (!w || !h) return d;
  const bool large = uint64_t(w) * h * 4 > kDecodeLimit;
  readCamera(frame.Get(), container, *d);
  if (const auto moving = Animation::open(path, decoder.Get())) {
    if (uint64_t(moving->width()) * moving->height() * 4 > kDecodeLimit) d->error = say::tooLargeToShow();
    else d->ok = composeAll(*moving, stale, *d);
    return d;
  }

  ComPtr<IWICBitmapSource> source = frame;
  if (large || w > maxSide || h > maxSide) {
    // Past what memory or the graphics card take in one piece: a small copy of the whole of it,
    // which the viewer covers with the pieces in view (giant.h).
    d->giant = true;
    d->fullWidth = w;
    d->fullHeight = h;
    const double k = std::min(1.0, double(std::min(kOverview, maxSide)) / std::max(w, h));
    const UINT sw = scaledSide(w, k), sh = scaledSide(h, k);
    source = shrunk(f, frame, w, h, sw, sh);
    if (!source) return d;
    w = sw;
    h = sh;
  }
  ComPtr<IWICBitmapSource> display = toDisplay(frame.Get(), source.Get());
  if (!display) return d;
  // A JPEG comes a band at a time, so one nobody waits for any more can stop on the way.
  d->opaque = container == GUID_ContainerFormatJpeg;
  const bool bands = d->opaque && source == frame;
  if (!keepPixels(*d, display.Get(), w, h, bands ? kBandRows : h, stale)) return d;
  d->delays.push_back(0);
  d->width = w;
  d->height = h;
  d->ok = true;
  return d;
}

// A JPEG can decode at a half, a quarter or an eighth of its size, much faster: the smallest of them
// that is still tw × th or more, or null. A PNG also answers here, but only at its own size, and one
// with a palette would come without it.
ComPtr<IWICBitmapSource> reduced(IWICImagingFactory* f, const ComPtr<IWICBitmapFrameDecode>& frame, UINT w, UINT h,
                                 UINT tw, UINT th) {
  ComPtr<IWICBitmapSourceTransform> fast;
  if (FAILED(frame.As(&fast))) return nullptr;
  UINT sw = w, sh = h;
  for (UINT div = 8; div >= 2; div /= 2)
    if (w / div >= tw && h / div >= th) {
      sw = (w + div - 1) / div;
      sh = (h + div - 1) / div;
      break;
    }
  UINT cw = sw, ch = sh;
  WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
  if (sw < w && SUCCEEDED(fast->GetClosestSize(&cw, &ch)) && cw < w && cw >= tw && ch >= th &&
      SUCCEEDED(fast->GetClosestPixelFormat(&format))) {
    UINT bpp = 0;
    ComPtr<IWICComponentInfo> info;
    ComPtr<IWICPixelFormatInfo> pf;
    if (SUCCEEDED(f->CreateComponentInfo(format, &info)) && SUCCEEDED(info.As(&pf)) &&
        SUCCEEDED(pf->GetBitsPerPixel(&bpp)) && bpp) {
      const UINT stride = (cw * bpp + 31) / 32 * 4;
      std::vector<uint8_t> buf(size_t(stride) * ch);
      ComPtr<IWICBitmap> scaled;
      if (SUCCEEDED(fast->CopyPixels(nullptr, cw, ch, &format, WICBitmapTransformRotate0, stride,
                                     (UINT)buf.size(), buf.data())) &&
          SUCCEEDED(f->CreateBitmapFromMemory(cw, ch, format, stride, (UINT)buf.size(), buf.data(), &scaled)))
        return scaled;
    }
  }
  return nullptr;
}

Decoded* decodePreview(const std::wstring& path, UINT side) {
  auto* d = new Decoded;
  d->path = path;
  d->preview = true;
  if (extensionOf(path) == L"svg") {
    // An SVG is light as it is: its light copy is the drawing itself.
    d->ok = readSvg(path, *d);
    return d;
  }
  IWICImagingFactory* f = wicFactory();
  ComPtr<IWICBitmapDecoder> decoder;
  if (FAILED(openDecoder(path, decoder))) return d;
  ComPtr<IWICBitmapFrameDecode> frame;
  if (FAILED(decoder->GetFrame(0, &frame))) return d;
  UINT w = 0, h = 0;
  frame->GetSize(&w, &h);
  if (!w || !h) return d;
  GUID container{};
  decoder->GetContainerFormat(&container);
  readCamera(frame.Get(), container, *d);
  if (const auto moving = Animation::open(path, decoder.Get())) {
    d->ok = composeFirst(*moving, *d);
    return d;
  }
  // What the whole photo will measure (a giant one too: decode lays its small copy out at full size).
  d->fullWidth = w;
  d->fullHeight = h;
  ComPtr<IWICBitmapSource> source = frame;
  UINT sw = w, sh = h;
  const double k = std::min(1.0, double(side) / std::max(w, h));
  if (k < 0.5)
    if (auto lesser = reduced(f, frame, w, h, scaledSide(w, k), scaledSide(h, k))) {
      source = lesser;
      source->GetSize(&sw, &sh);
    }
  if (source == frame && k < 0.75) {
    // No JPEG to read smaller: read whole and made smaller, a little over the size asked for.
    const double k2 = std::min(1.0, side * 4 / 3. / std::max(w, h));
    sw = scaledSide(w, k2);
    sh = scaledSide(h, k2);
    ComPtr<IWICBitmapScaler> scaler;
    f->CreateBitmapScaler(&scaler);
    if (FAILED(scaler->Initialize(frame.Get(), sw, sh, WICBitmapInterpolationModeFant))) return d;
    source = scaler;
  }
  ComPtr<IWICBitmapSource> display = toDisplay(frame.Get(), source.Get());
  if (!display) return d;
  if (!keepPixels(*d, display.Get(), sw, sh)) return d;
  d->opaque = container == GUID_ContainerFormatJpeg;
  d->delays.push_back(0);
  d->width = sw;
  d->height = sh;
  d->ok = true;
  return d;
}

// The small picture a camera or a phone keeps inside a photo (EXIF's, 160 px or so): read in a
// millisecond or two, where the photo itself takes a tenth of a second, so a card shows it while
// its own thumbnail is made. Upright, and without the black bars some cameras add to make it 4:3.
Decoded* decodeRough(const std::wstring& path) {
  auto* d = new Decoded;
  d->path = path;
  if (extensionOf(path) == L"svg") return d;
  IWICImagingFactory* f = wicFactory();
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  ComPtr<IWICBitmapSource> inner;
  if (FAILED(openDecoder(path, decoder)) || FAILED(decoder->GetFrame(0, &frame)) ||
      FAILED(frame->GetThumbnail(&inner)) || !inner)
    return d;
  UINT w = 0, h = 0, sw = 0, sh = 0;
  frame->GetSize(&w, &h);
  inner->GetSize(&sw, &sh);
  if (!w || !h || std::min(sw, sh) < kRoughMinSide) return d;
  // The photo's own shape, from the middle of the small picture.
  const double shape = double(w) / h;
  UINT cw = sw, ch = sh;
  if (double(sw) / sh > shape * kShapeTolerance) cw = std::max<UINT>(1, UINT(std::lround(sh * shape)));
  else if (double(sw) / sh < shape / kShapeTolerance) ch = std::max<UINT>(1, UINT(std::lround(sw / shape)));
  ComPtr<IWICBitmapSource> source = inner;
  if (cw != sw || ch != sh) {
    ComPtr<IWICBitmapClipper> clipper;
    const WICRect box{INT((sw - cw) / 2), INT((sh - ch) / 2), INT(cw), INT(ch)};
    if (FAILED(f->CreateBitmapClipper(&clipper)) || FAILED(clipper->Initialize(inner.Get(), &box))) return d;
    source = clipper;
  }
  GUID container{};
  decoder->GetContainerFormat(&container);
  source = upright(source, exifOrientation(frame.Get(), container));
  UINT ow = 0, oh = 0;
  source->GetSize(&ow, &oh);
  ComPtr<IWICBitmapSource> display = toDisplay(nullptr, source.Get());
  if (!display) return d;
  if (!keepPixels(*d, display.Get(), ow, oh)) return d;
  d->width = ow;
  d->height = oh;
  d->orientation = 1;
  d->ok = true;
  return d;
}

Decoded* decodeThumb(const std::wstring& path, UINT side) {
  auto* d = new Decoded;
  d->path = path;
  if (extensionOf(path) == L"svg") {
    d->ok = readSvg(path, *d) && drawSvg(*d, side);
    return d;
  }
  IWICImagingFactory* f = wicFactory();
  ComPtr<IWICBitmapDecoder> decoder;
  if (FAILED(openDecoder(path, decoder))) return d;
  ComPtr<IWICBitmapFrameDecode> frame;
  if (FAILED(decoder->GetFrame(0, &frame))) return d;
  UINT w = 0, h = 0;
  frame->GetSize(&w, &h);
  if (!w || !h) return d;  // (a giant photo too: it is read a few rows at a time, never held whole)
  GUID container{};
  decoder->GetContainerFormat(&container);
  readCamera(frame.Get(), container, *d);
  // The shorter side at `side` (never enlarged).
  const double k = std::min(1.0, double(side) / std::min(w, h));
  UINT tw = scaledSide(w, k), th = scaledSide(h, k);
  ComPtr<IWICBitmapSource> source = frame;
  if (k < 0.5)
    if (auto lesser = reduced(f, frame, w, h, tw, th)) source = lesser;
  UINT sw = 0, sh = 0;
  source->GetSize(&sw, &sh);
  // The middle of one longer than its card, as it is stored.
  const bool sideways = d->orientation >= 5;
  const double widest = sideways ? 1 / kTallestCard : kWidestCard, tallest = sideways ? 1 / kWidestCard : kTallestCard;
  const UINT cw = std::min(sw, UINT(std::ceil(sh * widest))), ch = std::min(sh, UINT(std::ceil(sw / tallest)));
  if (cw < sw || ch < sh) {
    const WICRect middle{INT((sw - cw) / 2), INT((sh - ch) / 2), INT(cw), INT(ch)};
    ComPtr<IWICBitmapClipper> strip;
    f->CreateBitmapClipper(&strip);
    if (FAILED(strip->Initialize(source.Get(), &middle))) return d;
    source = strip;
    tw = scaledSide(cw, double(tw) / sw);
    th = scaledSide(ch, double(th) / sh);
    sw = cw;
    sh = ch;
  }
  if (sw != tw || sh != th) {
    ComPtr<IWICBitmapScaler> scaler;
    f->CreateBitmapScaler(&scaler);
    if (FAILED(scaler->Initialize(source.Get(), tw, th, WICBitmapInterpolationModeHighQualityCubic))) return d;
    source = scaler;
  }
  // Upright, as the viewer shows it.
  source = upright(source, d->orientation);
  UINT ow = 0, oh = 0;
  source->GetSize(&ow, &oh);
  ComPtr<IWICBitmapSource> display = toDisplay(frame.Get(), source.Get());
  if (!display) return d;
  if (!keepPixels(*d, display.Get(), ow, oh)) return d;
  d->width = ow;
  d->height = oh;
  d->orientation = 1;
  d->ok = true;
  return d;
}

std::wstring decodeUpright(const std::wstring& path, Upright& out) {
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  if (FAILED(openDecoder(path, decoder)) || FAILED(decoder->GetFrame(0, &frame))) return say::brokenPicture();
  UINT w = 0, h = 0;
  frame->GetSize(&w, &h);
  if (!w || !h) return say::brokenPicture();
  if (uint64_t(w) * h * 4 > kDecodeLimit) return say::tooLargeToShow();
  GUID container{};
  decoder->GetContainerFormat(&container);
  ComPtr<IWICBitmapSource> display = toDisplay(frame.Get(), frame.Get(), GUID_WICPixelFormat32bppBGRA);
  if (!display) return say::brokenPicture();
  const int orientation = exifOrientation(frame.Get(), container);
  const ComPtr<IWICBitmapSource> turned = upright(display, orientation);
  if (orientation > 1 && turned == display) return say::brokenPicture();  // never saved lying on its side
  display = turned;
  display->GetSize(&out.w, &out.h);
  if (!copyPixels(display.Get(), out.w, out.h, out.bgra)) return say::brokenPicture();
  out.alpha = false;
  for (size_t i = 3; i < out.bgra.size() && !out.alpha; i += 4) out.alpha = out.bgra[i] != 255;
  return L"";
}

void layOnWhite(std::vector<uint8_t>& bgra) {
  for (size_t i = 0; i + 3 < bgra.size(); i += 4) {
    const int a = bgra[i + 3];
    for (size_t c = 0; c < 3; c++) bgra[i + c] = uint8_t((bgra[i + c] * a + 255 * (255 - a) + 127) / 255);
    bgra[i + 3] = 255;
  }
}

bool shrink(const Upright& photo, UINT w, UINT h, Upright& out) {
  IWICImagingFactory* f = wicFactory();
  ComPtr<IWICBitmap> bitmap;
  ComPtr<IWICBitmapScaler> scaler;
  if (!f || FAILED(f->CreateBitmapFromMemory(photo.w, photo.h, GUID_WICPixelFormat32bppBGRA, photo.w * 4,
                                             UINT(photo.bgra.size()), const_cast<uint8_t*>(photo.bgra.data()),
                                             &bitmap)) ||
      FAILED(f->CreateBitmapScaler(&scaler)))
    return false;
  // Transparency is made smaller premultiplied, so what does not show keeps its color to itself.
  ComPtr<IWICBitmapSource> from = bitmap, smaller = scaler;
  if ((photo.alpha && FAILED(WICConvertBitmapSource(GUID_WICPixelFormat32bppPBGRA, bitmap.Get(), &from))) ||
      FAILED(scaler->Initialize(from.Get(), w, h, WICBitmapInterpolationModeFant)) ||
      (photo.alpha && FAILED(WICConvertBitmapSource(GUID_WICPixelFormat32bppBGRA, scaler.Get(), &smaller))))
    return false;
  out.w = w;
  out.h = h;
  out.alpha = photo.alpha;
  return copyPixels(smaller.Get(), w, h, out.bgra);
}

namespace {
std::atomic<int> gLoading{0};  // the loaders' threads that have not ended
std::mutex gReadersLock;
std::vector<HANDLE> gReaders;  // the same, once they run
// How long waitAll lets them end by themselves, and between looks at them, in milliseconds.
constexpr DWORD kLoadingPatience = 200, kLoadingNap = 10;

// The thread it is made on is one of gReaders while it lives.
class Reader {
 public:
  Reader() : thread_(OpenThread(THREAD_TERMINATE, FALSE, GetCurrentThreadId())) {  // (what cancelling asks for)
    std::lock_guard lock(gReadersLock);
    if (thread_) gReaders.push_back(thread_);
  }
  ~Reader() {
    {
      std::lock_guard lock(gReadersLock);
      std::erase(gReaders, thread_);
    }
    if (thread_) CloseHandle(thread_);
  }
  Reader(const Reader&) = delete;
  Reader& operator=(const Reader&) = delete;

 private:
  const HANDLE thread_;
};
}  // namespace

Loader::Loader() : card_(std::make_shared<PhotoCard>()) {}
Loader::~Loader() = default;

void Loader::start(HWND hwnd, UINT maxSide, LUID adapter, UINT previewSide) {
  hwnd_ = hwnd;
  maxSide_ = maxSide;
  previewSide_ = previewSide;
  card_->start(adapter);
  const auto work = [this](bool first) {
    gLoading++;
    std::thread([self = shared_from_this(), first]() mutable {
      {
        const Reader reader;
        if (!first) self->card_->warm();
        self->run(first);
        self.reset();  // (the last one out lets go of the card)
      }
      gLoading--;
    }).detach();
  };
  work(true);
  work(false);
}

void Loader::stop() {
  {
    std::lock_guard lock(mutex_);
    quit_ = true;
    jobs_.clear();
    for (auto& r : reading_) r.stale = true;
  }
  wake_.notify_all();
}

void Loader::waitAll() {
  // A network drive that is off keeps a thread waiting some twenty seconds: past a moment, what the
  // threads wait for is cancelled, or Chrono would wait with them.
  const ULONGLONG began = GetTickCount64();
  while (gLoading > 0) {
    Sleep(kLoadingNap);
    if (GetTickCount64() - began < kLoadingPatience) continue;
    std::lock_guard lock(gReadersLock);
    for (HANDLE reader : gReaders) CancelSynchronousIo(reader);
  }
}

// `result` to the window, which takes it from there; false once it is gone.
bool Loader::post(UINT msg, void* result) {
  std::lock_guard lock(mutex_);
  return !quit_ && PostMessageW(hwnd_, msg, 0, reinterpret_cast<LPARAM>(result));
}

void Loader::want(std::vector<Want> photos) {
  {
    std::lock_guard lock(mutex_);
    std::erase_if(jobs_, [](const Job& j) { return !j.scan; });
    for (auto& r : reading_) {
      if (r.scan) continue;
      const auto same = std::find_if(photos.begin(), photos.end(), [&](const Want& w) {
        return w.path == r.photo.path && w.inMemory == r.photo.inMemory && w.preview == r.photo.preview;
      });
      // (One already given up is read from the start again.)
      if (same == photos.end()) {
        r.stale = true;
      } else if (!r.stale) {
        r.photo.ticket = same->ticket;
        r.photo.gentle = same->gentle;
        r.photo.kept = same->kept;
        photos.erase(same);
      }
    }
    // Ahead of the folder's listing.
    for (auto it = photos.rbegin(); it != photos.rend(); ++it) jobs_.push_front({false, std::move(*it)});
  }
  wake_.notify_all();
}

void Loader::renew(const std::wstring& path) {
  std::lock_guard lock(mutex_);
  for (auto& r : reading_)
    if (!r.scan && samePath(r.photo.path, path)) r.stale = true;
}

void Loader::scan(const std::wstring& path, uint64_t ticket) {
  {
    std::lock_guard lock(mutex_);
    jobs_.push_back({true, {path, ticket}});
  }
  wake_.notify_one();
}

void Loader::run(bool first) {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  // What is read ahead of time and cannot stop on the way (all but a JPEG) is for the first thread
  // alone, so the other is never long in coming for the photo the window waits for.
  auto mine = [&] {
    return std::find_if(jobs_.begin(), jobs_.end(), [&](const Job& j) {
      if (first || j.scan || j.photo.ticket) return true;
      const std::wstring ext = extensionOf(j.photo.path);
      return ext == L"jpg" || ext == L"jpeg" || ext == L"jfif";
    });
  };
  for (;;) {
    std::list<Job>::iterator job;
    {
      std::unique_lock lock(mutex_);
      wake_.wait(lock, [&] { return quit_ || mine() != jobs_.end(); });
      if (quit_) break;
      const auto next = mine();
      job = reading_.insert(reading_.end(), *next);
      jobs_.erase(next);
    }
    if (job->scan) {
      postScan(*job);
      std::lock_guard lock(mutex_);
      reading_.erase(job);
      continue;
    }
    auto stale = [&] {
      std::lock_guard lock(mutex_);
      return job->stale;
    };
    // (Once the window waits for it with nothing to show, the photo is no longer one read ahead of
    // time.)
    auto ahead = [&] {
      std::lock_guard lock(mutex_);
      return !job->photo.ticket || job->photo.gentle;
    };
    const std::wstring path = job->photo.path;
    const FileStamp stamp = listedStamp(path);  // (before it is read: written meanwhile, it is not the new one's)
    {
      std::lock_guard lock(mutex_);
      if (job->photo.kept == stamp) {
        reading_.erase(job);
        continue;
      }
    }
    std::unique_ptr<Decoded> d(job->photo.preview ? decodePreview(path, previewSide_) : decode(path, maxSide_, stale));
    d->stamp = stamp;
    if (!d->frames.empty() && !d->opaque)
      for (size_t i = 3; i < d->frames[0].size() && !d->alpha; i += 4) d->alpha = d->frames[0][i] != 255;
    if (d->ok && !d->svg && !job->photo.inMemory && !stale()) card_->take(*d, ahead, stale);
    bool wanted;
    {
      std::lock_guard lock(mutex_);
      wanted = !job->stale;
      d->ticket = job->photo.ticket;
      reading_.erase(job);
    }
    if (wanted && post(WM_APP_DECODED, d.get())) d.release();
  }
  releaseWic();
  CoUninitialize();
}

void Loader::postScan(const Job& job) {
  const auto send = [this](const Scan& scan) {
    auto s = std::make_unique<Scan>(scan);
    if (post(WM_APP_SCANNED, s.get())) s.release();
  };
  Scan scan;
  scan.ticket = job.photo.ticket;
  scan.path = job.photo.path;
  scan.found = statFile(scan.path, scan.file);
  send(scan);
  scan.files = listFolder(folderOf(scan.path), scan.ok);
  scan.listed = true;
  send(scan);
}

IWICImagingFactory* wicFactory() {
  if (!threadWic)
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&threadWic));
  return threadWic.Get();
}
void releaseWic() { threadWic.Reset(); }

int exifOrientation(IWICBitmapFrameDecode* frame, const GUID& container) {
  Decoded d;
  readCamera(frame, container, d);
  return d.orientation;
}
