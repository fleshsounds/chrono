#include "image.h"

#include "photo_card.h"

#include <d2d1_3.h>
#include <propvarutil.h>
#include <shlwapi.h>

#include <cstring>
#include <fstream>
#include <regex>

#pragma comment(lib, "propsys.lib")

namespace {

// Pixels a decode may hold (v1's media::DECODE_LIMIT): a huge or forged image is refused instead
// of taking all the memory.
constexpr uint64_t kDecodeLimit = 512ull << 20;
// A GIF's frames, all composed ahead, may take this much; past it only its first frame shows.
constexpr uint64_t kAnimationLimit = 256ull << 20;

const wchar_t* kExtensions[] = {L"jpg", L"jpeg", L"jfif", L"png", L"webp", L"gif",
                                L"bmp", L"tif",  L"tiff", L"avif", L"svg"};

// Chrono 1's video::EXTENSIONS.
const wchar_t* kVideoExtensions[] = {L"mp4", L"m4v", L"mkv", L"webm", L"mov", L"avi", L"wmv", L"flv",
                                     L"ts",  L"m2ts", L"mts", L"mpg", L"mpeg", L"3gp", L"ogv"};

const wchar_t* kBroken =
    L"No se pudo mostrar esta imagen. Puede estar dañada o usar una variante de formato no "
    L"compatible.";


int64_t unixTime(FILETIME ft) {
  ULARGE_INTEGER u;
  u.LowPart = ft.dwLowDateTime;
  u.HighPart = ft.dwHighDateTime;
  return int64_t(u.QuadPart / 10000000ull) - 11644473600ll;
}

thread_local ComPtr<IWICImagingFactory> factory;

IWICImagingFactory* wic() {
  if (!factory)
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
  return factory.Get();
}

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
  bool get(int tag, bool sub, const wchar_t* policy, Prop& out) const {
    if (!ifd.empty()) {
      wchar_t name[96];
      swprintf_s(name, L"%s%s/{ushort=%d}", ifd.c_str(), sub ? L"/exif" : L"", tag);
      if (query(reader, name, out)) return true;
    }
    PropVariantClear(&out.v);
    return query(reader, policy, out);
  }
};

void readCamera(IWICBitmapFrameDecode* frame, const GUID& container, Decoded& d) {
  ComPtr<IWICMetadataQueryReader> reader;
  if (FAILED(frame->GetMetadataQueryReader(&reader))) return;
  Exif exif{reader.Get(), container == GUID_ContainerFormatJpeg   ? L"/app1/ifd"
                          : container == GUID_ContainerFormatTiff ? L"/ifd"
                                                                  : L""};
  {
    Prop p;
    if (exif.get(274, false, L"System.Photo.Orientation", p)) {
      const int o = (int)numberOf(p.v);
      if (o >= 1 && o <= 8) d.orientation = o;
    }
  }
  Camera& c = d.camera;
  { Prop p; if (exif.get(271, false, L"System.Photo.CameraManufacturer", p)) c.make = textOf(p.v); }
  { Prop p; if (exif.get(272, false, L"System.Photo.CameraModel", p)) c.model = textOf(p.v); }
  { Prop p; if (exif.get(42036, true, L"System.Photo.LensModel", p)) c.lens = textOf(p.v); }
  { Prop p; if (exif.get(33437, true, L"System.Photo.FNumber", p)) c.aperture = numberOf(p.v); }
  { Prop p; if (exif.get(33434, true, L"System.Photo.ExposureTime", p)) c.exposure = numberOf(p.v); }
  { Prop p; if (exif.get(37386, true, L"System.Photo.FocalLength", p)) c.focal = numberOf(p.v); }
  { Prop p; if (exif.get(34855, true, L"System.Photo.ISOSpeed", p)) c.iso = (int)numberOf(p.v); }
  {
    Prop p;
    if (exif.get(36867, true, L"System.Photo.DateTaken", p)) {
      if (p.v.vt == VT_FILETIME) {
        SYSTEMTIME st;
        if (FileTimeToSystemTime(&p.v.filetime, &st)) {
          wchar_t buf[32];
          swprintf_s(buf, L"%04d:%02d:%02d %02d:%02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour,
                     st.wMinute, st.wSecond);
          c.taken = buf;
        }
      } else {
        c.taken = textOf(p.v);
      }
    }
  }
}

// Into premultiplied BGRA, in sRGB when the photo carries another color profile (as WebView2
// showed it: Adobe RGB or Display P3 photos would look dull or garish otherwise).
ComPtr<IWICBitmapSource> toDisplay(IWICBitmapFrameDecode* frame, IWICBitmapSource* source,
                                   const GUID& format = GUID_WICPixelFormat32bppPBGRA) {
  IWICImagingFactory* f = wic();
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
  if (FAILED(wic()->CreateBitmapFromSource(source.Get(), WICBitmapCacheOnLoad, &held)) ||
      FAILED(wic()->CreateBitmapFlipRotator(&turn)) || FAILED(turn->Initialize(held.Get(), turns[orientation])))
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

UINT metaU(IWICMetadataQueryReader* r, const wchar_t* name, UINT fallback) {
  Prop p;
  return query(r, name, p) ? (UINT)numberOf(p.v) : fallback;
}

// A GIF's frames composed on its logical screen, with each frame's disposal.
bool composeGif(IWICBitmapDecoder* decoder, UINT count, Decoded& d) {
  ComPtr<IWICMetadataQueryReader> top;
  decoder->GetMetadataQueryReader(&top);
  ComPtr<IWICBitmapFrameDecode> first;
  decoder->GetFrame(0, &first);
  UINT fw = 0, fh = 0;
  first->GetSize(&fw, &fh);
  const UINT W = std::max<UINT>(1, metaU(top.Get(), L"/logscrdesc/Width", fw));
  const UINT H = std::max<UINT>(1, metaU(top.Get(), L"/logscrdesc/Height", fh));
  const size_t frameBytes = size_t(W) * H * 4;
  std::vector<uint8_t> canvas(frameBytes, 0), saved;
  UINT prevDisposal = 0, pl = 0, pt = 0, pw = 0, ph = 0;
  for (UINT i = 0; i < count; i++) {
    if (uint64_t(frameBytes) * (i + 1) > kAnimationLimit) break;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(i, &frame))) break;
    ComPtr<IWICMetadataQueryReader> r;
    frame->GetMetadataQueryReader(&r);
    const UINT left = metaU(r.Get(), L"/imgdesc/Left", 0), topY = metaU(r.Get(), L"/imgdesc/Top", 0);
    UINT w = 0, h = 0;
    frame->GetSize(&w, &h);
    const UINT delay = metaU(r.Get(), L"/grctlext/Delay", 0);
    const UINT disposal = metaU(r.Get(), L"/grctlext/Disposal", 0);
    // The previous frame's disposal, before this one is drawn.
    if (i > 0 && prevDisposal == 2) {
      const UINT x0 = std::min(W, pl), x1 = std::min(W, pl + pw);
      for (UINT y = pt; y < std::min(H, pt + ph) && x1 > x0; y++)
        memset(&canvas[(size_t(y) * W + x0) * 4], 0, size_t(x1 - x0) * 4);
    } else if (i > 0 && prevDisposal == 3 && !saved.empty()) {
      canvas = saved;
    }
    if (disposal == 3) saved = canvas;
    ComPtr<IWICFormatConverter> conv;
    wic()->CreateFormatConverter(&conv);
    if (FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                nullptr, 0, WICBitmapPaletteTypeCustom)))
      break;
    std::vector<uint8_t> px;
    if (!copyPixels(conv.Get(), w, h, px)) break;
    for (UINT y = 0; y < h && topY + y < H; y++) {
      for (UINT x = 0; x < w && left + x < W; x++) {
        const uint8_t* s = &px[(size_t(y) * w + x) * 4];
        uint8_t* t = &canvas[(size_t(topY + y) * W + left + x) * 4];
        const unsigned a = s[3];
        if (a == 255) {
          memcpy(t, s, 4);
        } else if (a) {
          for (int k = 0; k < 4; k++) t[k] = uint8_t(s[k] + t[k] * (255 - a) / 255);
        }
      }
    }
    d.frames.push_back(canvas);
    // Like browsers: a delay of 10 ms or less plays at 100 ms.
    d.delays.push_back(delay <= 1 ? 100 : int(delay) * 10);
    prevDisposal = disposal;
    pl = left;
    pt = topY;
    pw = w;
    ph = h;
  }
  if (d.frames.empty()) return false;
  d.width = W;
  d.height = H;
  return true;
}

bool readSvg(const std::wstring& path, Decoded& d) {
  std::ifstream in(longPath(path), std::ios::binary);
  if (!in) return false;
  std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (text.size() > (64u << 20)) return false;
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
  d.svg = true;
  d.svgText = std::move(text);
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
  if (!wic() || FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf())) ||
      FAILED(wic()->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap)) ||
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

std::wstring mediaPattern() {
  std::wstring s;
  for (auto e : kExtensions) s += std::wstring(s.empty() ? L"*." : L";*.") + e;
  for (auto e : kVideoExtensions) s += std::wstring(L";*.") + e;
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
  return slash == std::wstring::npos ? path : path.substr(slash + 1);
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

bool statFile(const std::wstring& path, Entry& out) {
  WIN32_FILE_ATTRIBUTE_DATA a;
  if (!GetFileAttributesExW(longPath(path).c_str(), GetFileExInfoStandard, &a)) return false;
  if (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return false;
  out.path = path;
  out.name = nameOf(path);
  out.ext = extensionOf(path);
  out.size = (uint64_t(a.nFileSizeHigh) << 32) | a.nFileSizeLow;
  out.modified = unixTime(a.ftLastWriteTime);
  return true;
}

std::vector<Entry> listFolder(const std::wstring& folder, bool& ok) {
  std::vector<Entry> files;
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileExW(longPath(folder + L"\\*").c_str(), FindExInfoBasic, &fd,
                              FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
  ok = h != INVALID_HANDLE_VALUE;
  if (!ok) return files;
  do {
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
    Entry e;
    e.name = fd.cFileName;
    e.ext = extensionOf(e.name);
    if (!isImage(e.ext) && !isVideo(e.ext)) continue;
    e.path = folder + L"\\" + e.name;
    e.size = (uint64_t(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
    e.modified = unixTime(fd.ftLastWriteTime);
    files.push_back(std::move(e));
  } while (FindNextFileW(h, &fd));
  FindClose(h);
  return files;
}

ComPtr<IWICBitmapSource> reduced(IWICImagingFactory* f, const ComPtr<IWICBitmapFrameDecode>& frame, UINT w, UINT h,
                                 UINT tw, UINT th);

bool readBands(const std::wstring& path, UINT band, const std::function<uint8_t*(UINT y, UINT rows)>& where,
               const std::function<void(UINT y, UINT rows)>& done) {
  IWICImagingFactory* f = wic();
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  if (!f || FAILED(f->CreateDecoderFromFilename(longPath(path).c_str(), nullptr, GENERIC_READ,
                                                 WICDecodeMetadataCacheOnDemand, &decoder)) ||
      FAILED(decoder->GetFrame(0, &frame)))
    return false;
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

Decoded* decode(const std::wstring& path, UINT maxSide, const std::function<bool()>& stale) {
  auto* d = new Decoded;
  d->path = path;
  d->error = kBroken;
  const std::wstring ext = extensionOf(path);
  if (ext == L"svg") {
    d->ok = readSvg(path, *d);
    return d;
  }
  IWICImagingFactory* f = wic();
  ComPtr<IWICBitmapDecoder> decoder;
  HRESULT hr = f ? f->CreateDecoderFromFilename(longPath(path).c_str(), nullptr, GENERIC_READ,
                                                WICDecodeMetadataCacheOnDemand, &decoder)
                 : E_FAIL;
  if (FAILED(hr)) {
    if (hr == WINCODEC_ERR_COMPONENTNOTFOUND && (ext == L"avif" || ext == L"webp")) {
      d->error = ext == L"avif"
                     ? L"Windows no puede abrir imágenes AVIF: falta la «Extensión de video AV1» "
                       L"de Microsoft Store."
                     : L"Windows no puede abrir imágenes WebP: falta la «Extensión de imagen "
                       L"WebP» de Microsoft Store.";
    } else if (hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) ||
               hr == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND)) {
      d->error = L"La imagen ya no está en su carpeta.";
    }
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
  const bool moving = container == GUID_ContainerFormatGif && count > 1;
  if (large && moving) {
    d->error = L"La imagen es demasiado grande para mostrarla.";
    return d;
  }
  readCamera(frame.Get(), container, *d);

  if (moving) {
    d->orientation = 1;
    d->ok = composeGif(decoder.Get(), count, *d);
    return d;
  }

  ComPtr<IWICBitmapSource> source = frame;
  if (large || w > maxSide || h > maxSide) {
    // Past what memory or the graphics card take in one piece: a small copy of the whole of it,
    // which the viewer covers with the pieces in view (giant.h). A JPEG is first read smaller by
    // its decoder, much faster; anything else is read whole, a few rows at a time.
    d->giant = true;
    d->fullWidth = w;
    d->fullHeight = h;
    const double k = std::min(1.0, double(std::min(kOverview, maxSide)) / std::max(w, h));
    const UINT sw = std::max<UINT>(1, UINT(std::lround(w * k))), sh = std::max<UINT>(1, UINT(std::lround(h * k)));
    ComPtr<IWICBitmapSource> from = frame;
    if (auto lesser = reduced(f, frame, w, h, sw, sh)) from = lesser;
    ComPtr<IWICBitmapScaler> scaler;
    f->CreateBitmapScaler(&scaler);
    if (FAILED(scaler->Initialize(from.Get(), sw, sh, WICBitmapInterpolationModeFant))) return d;
    source = scaler;
    w = sw;
    h = sh;
  }
  ComPtr<IWICBitmapSource> display = toDisplay(frame.Get(), source.Get());
  if (!display) return d;
  d->frames.emplace_back();
  // A JPEG comes a band at a time, so one nobody waits for any more can stop on the way.
  d->opaque = container == GUID_ContainerFormatJpeg;
  const bool bands = d->opaque && source == frame;
  if (!copyPixels(display.Get(), w, h, d->frames[0], bands ? 256 : h, stale)) {
    d->frames.clear();
    return d;
  }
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

Decoded* decodePreview(const std::wstring& path, UINT side, UINT maxSide) {
  auto* d = new Decoded;
  d->path = path;
  d->preview = true;
  if (extensionOf(path) == L"svg") {
    // An SVG is light as it is: its light copy is the drawing itself.
    d->ok = readSvg(path, *d);
    return d;
  }
  IWICImagingFactory* f = wic();
  ComPtr<IWICBitmapDecoder> decoder;
  if (!f || FAILED(f->CreateDecoderFromFilename(longPath(path).c_str(), nullptr, GENERIC_READ,
                                                 WICDecodeMetadataCacheOnDemand, &decoder)))
    return d;
  ComPtr<IWICBitmapFrameDecode> frame;
  if (FAILED(decoder->GetFrame(0, &frame))) return d;
  UINT w = 0, h = 0;
  frame->GetSize(&w, &h);
  if (!w || !h) return d;
  GUID container{};
  decoder->GetContainerFormat(&container);
  if (container == GUID_ContainerFormatGif) {
    if (uint64_t(w) * h * 4 > kDecodeLimit) return d;
    // A GIF's first frame on its canvas, as composeGif begins: it shows still until the rest comes.
    ComPtr<IWICMetadataQueryReader> top, own;
    decoder->GetMetadataQueryReader(&top);
    frame->GetMetadataQueryReader(&own);
    const UINT W = std::max<UINT>(1, metaU(top.Get(), L"/logscrdesc/Width", w));
    const UINT H = std::max<UINT>(1, metaU(top.Get(), L"/logscrdesc/Height", h));
    const UINT left = metaU(own.Get(), L"/imgdesc/Left", 0), topY = metaU(own.Get(), L"/imgdesc/Top", 0);
    ComPtr<IWICFormatConverter> conv;
    std::vector<uint8_t> px;
    if (uint64_t(W) * H * 4 > (32u << 20) || FAILED(f->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                WICBitmapPaletteTypeCustom)) ||
        !copyPixels(conv.Get(), w, h, px))
      return d;
    d->frames.emplace_back(size_t(W) * H * 4, uint8_t(0));
    for (UINT y = 0; y < h && topY + y < H; y++) {
      const UINT run = left < W ? std::min(w, W - left) : 0;
      if (run) memcpy(&d->frames[0][(size_t(topY + y) * W + left) * 4], &px[size_t(y) * w * 4], size_t(run) * 4);
    }
    d->delays.push_back(0);
    d->width = d->fullWidth = W;
    d->height = d->fullHeight = H;
    d->ok = true;
    return d;
  }
  readCamera(frame.Get(), container, *d);
  // What the whole photo will measure (a giant one too: decode lays its small copy out at full size).
  (void)maxSide;
  d->fullWidth = w;
  d->fullHeight = h;
  ComPtr<IWICBitmapSource> source = frame;
  UINT sw = w, sh = h;
  const double k = std::min(1.0, double(side) / std::max(w, h));
  if (k < 0.5)
    if (auto lesser = reduced(f, frame, w, h, std::max<UINT>(1, UINT(std::lround(w * k))),
                             std::max<UINT>(1, UINT(std::lround(h * k))))) {
      source = lesser;
      source->GetSize(&sw, &sh);
    }
  if (source == frame && k < 0.75) {
    // No JPEG to read smaller: read whole and made smaller, a little over the size asked for.
    const double k2 = std::min(1.0, side * 4 / 3. / std::max(w, h));
    sw = std::max<UINT>(1, UINT(std::lround(w * k2)));
    sh = std::max<UINT>(1, UINT(std::lround(h * k2)));
    ComPtr<IWICBitmapScaler> scaler;
    f->CreateBitmapScaler(&scaler);
    if (FAILED(scaler->Initialize(frame.Get(), sw, sh, WICBitmapInterpolationModeFant))) return d;
    source = scaler;
  }
  ComPtr<IWICBitmapSource> display = toDisplay(frame.Get(), source.Get());
  if (!display) return d;
  d->frames.emplace_back();
  if (!copyPixels(display.Get(), sw, sh, d->frames[0])) {
    d->frames.clear();
    return d;
  }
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
  IWICImagingFactory* f = wic();
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  ComPtr<IWICBitmapSource> inner;
  if (!f || FAILED(f->CreateDecoderFromFilename(longPath(path).c_str(), nullptr, GENERIC_READ,
                                                 WICDecodeMetadataCacheOnDemand, &decoder)) ||
      FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetThumbnail(&inner)) || !inner)
    return d;
  UINT w = 0, h = 0, sw = 0, sh = 0;
  frame->GetSize(&w, &h);
  inner->GetSize(&sw, &sh);
  if (!w || !h || std::min(sw, sh) < 80) return d;
  // The photo's own shape, from the middle of the small picture.
  const double shape = double(w) / h;
  UINT cw = sw, ch = sh;
  if (double(sw) / sh > shape * 1.02) cw = std::max<UINT>(1, UINT(std::lround(sh * shape)));
  else if (double(sw) / sh < shape / 1.02) ch = std::max<UINT>(1, UINT(std::lround(sw / shape)));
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
  d->frames.emplace_back();
  if (!copyPixels(display.Get(), ow, oh, d->frames[0])) {
    d->frames.clear();
    return d;
  }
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
  IWICImagingFactory* f = wic();
  ComPtr<IWICBitmapDecoder> decoder;
  if (!f || FAILED(f->CreateDecoderFromFilename(longPath(path).c_str(), nullptr, GENERIC_READ,
                                                 WICDecodeMetadataCacheOnDemand, &decoder)))
    return d;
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
  const UINT tw = std::max<UINT>(1, UINT(std::lround(w * k))), th = std::max<UINT>(1, UINT(std::lround(h * k)));
  ComPtr<IWICBitmapSource> source = frame;
  if (k < 0.5)
    if (auto lesser = reduced(f, frame, w, h, tw, th)) source = lesser;
  UINT sw = 0, sh = 0;
  source->GetSize(&sw, &sh);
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
  d->frames.emplace_back();
  if (!copyPixels(display.Get(), ow, oh, d->frames[0])) {
    d->frames.clear();
    return d;
  }
  d->width = ow;
  d->height = oh;
  d->orientation = 1;
  d->ok = true;
  return d;
}

std::wstring decodeUpright(const std::wstring& path, Upright& out) {
  IWICImagingFactory* f = wic();
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  if (!f || FAILED(f->CreateDecoderFromFilename(longPath(path).c_str(), nullptr, GENERIC_READ,
                                                 WICDecodeMetadataCacheOnDemand, &decoder)) ||
      FAILED(decoder->GetFrame(0, &frame)))
    return kBroken;
  UINT w = 0, h = 0;
  frame->GetSize(&w, &h);
  if (!w || !h) return kBroken;
  if (uint64_t(w) * h * 4 > kDecodeLimit) return L"La imagen es demasiado grande para mostrarla.";
  GUID container{};
  decoder->GetContainerFormat(&container);
  ComPtr<IWICBitmapSource> display = toDisplay(frame.Get(), frame.Get(), GUID_WICPixelFormat32bppBGRA);
  if (!display) return kBroken;
  const int orientation = exifOrientation(frame.Get(), container);
  const ComPtr<IWICBitmapSource> turned = upright(display, orientation);
  if (orientation > 1 && turned == display) return kBroken;  // never saved lying on its side
  display = turned;
  display->GetSize(&out.w, &out.h);
  return copyPixels(display.Get(), out.w, out.h, out.bgra) ? L"" : kBroken;
}

bool shrink(const Upright& photo, UINT w, UINT h, Upright& out) {
  IWICImagingFactory* f = wic();
  ComPtr<IWICBitmap> bitmap;
  ComPtr<IWICBitmapScaler> scaler;
  if (!f || FAILED(f->CreateBitmapFromMemory(photo.w, photo.h, GUID_WICPixelFormat32bppBGRA, photo.w * 4,
                                             UINT(photo.bgra.size()), const_cast<uint8_t*>(photo.bgra.data()),
                                             &bitmap)) ||
      FAILED(f->CreateBitmapScaler(&scaler)) ||
      FAILED(scaler->Initialize(bitmap.Get(), w, h, WICBitmapInterpolationModeFant)))
    return false;
  out.w = w;
  out.h = h;
  return copyPixels(scaler.Get(), w, h, out.bgra);
}

Loader::Loader() : card_(std::make_unique<PhotoCard>()) {}
Loader::~Loader() = default;

void Loader::start(HWND hwnd, UINT maxSide, LUID adapter, UINT previewSide) {
  hwnd_ = hwnd;
  maxSide_ = maxSide;
  previewSide_ = previewSide;
  card_->start(adapter);
  threads_.emplace_back([this] { run(true); });
  threads_.emplace_back([this] {
    card_->warm();
    run(false);
  });
}

void Loader::stop() {
  {
    std::lock_guard lock(mutex_);
    quit_ = true;
    jobs_.clear();
    for (auto& r : reading_) r.stale = true;
  }
  wake_.notify_all();
  for (auto& t : threads_)
    if (t.joinable()) t.join();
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

void Loader::scan(const std::wstring& folder, uint64_t ticket) {
  {
    std::lock_guard lock(mutex_);
    jobs_.push_back({true, {folder, ticket}});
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
    const std::wstring path = job->photo.path;
    if (job->scan) {
      auto* s = new Scan;
      s->ticket = job->photo.ticket;
      s->folder = path;
      s->files = listFolder(path, s->ok);
      if (!PostMessageW(hwnd_, WM_APP_SCANNED, 0, reinterpret_cast<LPARAM>(s))) delete s;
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
    std::unique_ptr<Decoded> d(job->photo.preview ? decodePreview(path, previewSide_, maxSide_)
                                                  : decode(path, maxSide_, stale));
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
    if (wanted && PostMessageW(hwnd_, WM_APP_DECODED, 0, reinterpret_cast<LPARAM>(d.get()))) d.release();
  }
  releaseWic();
  CoUninitialize();
}

IWICImagingFactory* wicFactory() { return wic(); }
void releaseWic() { factory.Reset(); }

int exifOrientation(IWICBitmapFrameDecode* frame, const GUID& container) {
  Decoded d;
  readCamera(frame, container, d);
  return d.orientation;
}
