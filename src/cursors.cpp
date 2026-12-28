#include "cursors.h"

#include "anim.h"
#include "image.h"

#include <map>
#include <tuple>

namespace {

#include "cursors.inc"

const wchar_t* const kSystem[] = {IDC_ARROW, IDC_HAND, IDC_SIZEALL, IDC_SIZEALL, IDC_IBEAM, IDC_WAIT,
                                  IDC_SIZENS, IDC_SIZEWE, IDC_SIZENWSE, IDC_SIZENESW, IDC_SIZEALL};

// The pointer's size at 100 %, in pixels, as Windows' own.
constexpr float kWindowsPointer = 32;

// A PNG of the exe as straight BGRA.
bool resourcePixels(int id, UINT& side, std::vector<uint8_t>& pixels) {
  HMODULE module = GetModuleHandleW(nullptr);
  HRSRC res = FindResourceW(module, MAKEINTRESOURCEW(id), RT_RCDATA);
  HGLOBAL data = res ? LoadResource(module, res) : nullptr;
  void* bytes = data ? LockResource(data) : nullptr;
  IWICImagingFactory* wic = wicFactory();
  if (!bytes || !wic) return false;
  ComPtr<IWICStream> stream;
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  ComPtr<IWICFormatConverter> bgra;
  UINT h = 0;
  if (FAILED(wic->CreateStream(&stream)) ||
      FAILED(stream->InitializeFromMemory(static_cast<BYTE*>(bytes), SizeofResource(module, res))) ||
      FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder)) ||
      FAILED(decoder->GetFrame(0, &frame)) || FAILED(wic->CreateFormatConverter(&bgra)) ||
      FAILED(bgra->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                              WICBitmapPaletteTypeCustom)) ||
      FAILED(bgra->GetSize(&side, &h)) || side != h)
    return false;
  pixels.resize(size_t(side) * side * 4);
  return SUCCEEDED(bgra->CopyPixels(nullptr, side * 4, UINT(pixels.size()), pixels.data()));
}

// `frame`: of the wait as it turns, or -1 for a pointer that stands still.
HCURSOR makeCursor(Pointer pointer, int at, int frame) {
  const auto& art = kPointers[int(pointer)];
  UINT side = 0;
  std::vector<uint8_t> pixels;
  if (!resourcePixels(frame < 0 ? art.ids[at] : kWaitFrames[frame][at], side, pixels)) return nullptr;
  BITMAPV5HEADER bi{};
  bi.bV5Size = sizeof bi;
  bi.bV5Width = LONG(side);
  bi.bV5Height = -LONG(side);
  bi.bV5Planes = 1;
  bi.bV5BitCount = 32;
  bi.bV5Compression = BI_BITFIELDS;
  bi.bV5RedMask = 0x00FF0000;
  bi.bV5GreenMask = 0x0000FF00;
  bi.bV5BlueMask = 0x000000FF;
  bi.bV5AlphaMask = 0xFF000000;
  void* bits = nullptr;
  HDC screen = GetDC(nullptr);
  HBITMAP color = CreateDIBSection(screen, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
  ReleaseDC(nullptr, screen);
  if (!color) return nullptr;
  memcpy(bits, pixels.data(), pixels.size());
  const float scale = float(side) / kPointerBox;
  ICONINFO info{FALSE, DWORD(std::lround(art.hotX * scale)), DWORD(std::lround(art.hotY * scale))};
  info.hbmMask = CreateBitmap(int(side), int(side), 1, 1, nullptr);
  info.hbmColor = color;
  HCURSOR cursor = CreateIconIndirect(&info);
  DeleteObject(info.hbmMask);
  DeleteObject(color);
  return cursor;
}

HCURSOR pointerAt(Pointer pointer, UINT dpi, int frame = -1) {
  static std::map<std::tuple<int, int, int>, HCURSOR> made;
  const float want = GetSystemMetricsForDpi(SM_CXCURSOR, dpi) / kWindowsPointer;
  int at = 0;
  for (int i = 1; i < int(std::size(kPointerScales)); i++)
    if (std::fabs(kPointerScales[i] - want) < std::fabs(kPointerScales[at] - want)) at = i;
  const auto [it, fresh] = made.try_emplace({int(pointer), at, frame}, nullptr);
  if (fresh) it->second = makeCursor(pointer, at, frame);
  return it->second ? it->second : LoadCursorW(nullptr, kSystem[int(pointer)]);
}

// The sheet of checkPointers, as a PNG.
bool savePng(const std::wstring& png, const void* bits, int w, int h) {
  IWICImagingFactory* wic = wicFactory();
  ComPtr<IWICStream> stream;
  ComPtr<IWICBitmapEncoder> encoder;
  ComPtr<IWICBitmapFrameEncode> frame;
  WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
  return wic && SUCCEEDED(wic->CreateStream(&stream)) &&
         SUCCEEDED(stream->InitializeFromFilename(png.c_str(), GENERIC_WRITE)) &&
         SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
         SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
         SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr)) &&
         SUCCEEDED(frame->SetSize(w, h)) && SUCCEEDED(frame->SetPixelFormat(&format)) &&
         SUCCEEDED(frame->WritePixels(h, w * 4, w * h * 4, static_cast<BYTE*>(const_cast<void*>(bits)))) &&
         SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
}

}  // namespace

HCURSOR pointerFor(Pointer pointer, HWND hwnd) {
  // The wait turns, a line every tenth of a second (a turn in 0.8 s, as Chrono's spinner): whoever
  // shows it asks again on each frame.
  const int frame = pointer == Pointer::Wait && !gCalm ? int(now() * 10) % int(std::size(kWaitFrames)) : -1;
  return pointerAt(pointer, hwnd ? GetDpiForWindow(hwnd) : 96, frame);
}

HCURSOR pointerForEdge(int hit, HWND hwnd) {
  switch (hit) {
    case HTLEFT:
    case HTRIGHT: return pointerFor(Pointer::Wide, hwnd);
    case HTTOP:
    case HTBOTTOM: return pointerFor(Pointer::Tall, hwnd);
    case HTTOPLEFT:
    case HTBOTTOMRIGHT: return pointerFor(Pointer::Corner1, hwnd);
    case HTTOPRIGHT:
    case HTBOTTOMLEFT: return pointerFor(Pointer::Corner2, hwnd);
  }
  return nullptr;
}

int checkPointers(const std::wstring& png) {
  const int count = int(std::size(kPointers)), turns = int(std::size(kWaitFrames)), cell = 120, W = cell * count, H = cell * 3;
  BITMAPINFO bi{};
  bi.bmiHeader = {sizeof bi.bmiHeader, W, -H, 1, 32, BI_RGB};
  void* bits = nullptr;
  HDC dc = CreateCompatibleDC(nullptr);
  HBITMAP sheet = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (!sheet) return 1;
  SelectObject(dc, sheet);
  auto* px = static_cast<uint32_t*>(bits);
  for (int i = 0; i < W * H; i++) px[i] = i % W < W / 2 ? 0x00cfe6f7 : 0x0023272e;
  int failed = 0;
  // Each one at two sizes, and under them the wait as it turns.
  for (int row = 0; row < 3; row++)
    for (int i = 0; i < (row == 2 ? turns : count); i++) {
      HCURSOR c = row == 2 ? pointerAt(Pointer::Wait, 192, i) : pointerAt(Pointer(i), row ? 192 : 96);
      ICONINFO info{};
      GetIconInfo(c, &info);
      BITMAP size{};
      GetObjectW(info.hbmColor ? info.hbmColor : info.hbmMask, sizeof size, &size);
      if (size.bmWidth != std::lround(kPointerBox * (row ? 2 : 1))) failed++;  // (Windows' own: ours was not made)
      const int x = i * cell + 24, y = row * cell + 24;
      DrawIconEx(dc, x, y, c, 0, 0, 0, nullptr, DI_NORMAL);
      GdiFlush();
      px[(y + info.yHotspot) * W + x + info.xHotspot] = 0x00ff0000;
      DeleteObject(info.hbmColor);
      DeleteObject(info.hbmMask);
    }
  for (int i = 0; i < W * H; i++) px[i] |= 0xff000000;
  const bool saved = savePng(png, bits, W, H);
  DeleteDC(dc);
  DeleteObject(sheet);
  return saved ? failed : 1;
}
