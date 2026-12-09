// Test tool: saves what the primary monitor shows (DXGI desktop duplication, which sees
// DirectComposition windows like Chrono's viewer, unlike a GDI screen copy) as a PNG.
// Usage: capture.exe <out.png>
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <vector>

using Microsoft::WRL::ComPtr;

int wmain(int argc, wchar_t** argv) {
  if (argc < 2) return 2;
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                               &device, nullptr, &context)))
    return 3;
  ComPtr<IDXGIDevice> dxgi;
  device.As(&dxgi);
  ComPtr<IDXGIAdapter> adapter;
  dxgi->GetAdapter(&adapter);
  ComPtr<IDXGIOutput> output;
  if (FAILED(adapter->EnumOutputs(0, &output))) return 4;
  ComPtr<IDXGIOutput1> output1;
  output.As(&output1);
  ComPtr<IDXGIOutputDuplication> dup;
  if (FAILED(output1->DuplicateOutput(device.Get(), &dup))) return 5;
  ComPtr<IDXGIResource> resource;
  DXGI_OUTDUPL_FRAME_INFO info{};
  // The first frame may hold no picture yet: take the first one that does.
  bool got = false;
  for (int i = 0; i < 40 && !got; i++) {
    resource.Reset();
    if (FAILED(dup->AcquireNextFrame(250, &info, &resource))) continue;
    if (info.LastPresentTime.QuadPart) got = true;
    else dup->ReleaseFrame();
  }
  if (!got) resource.Reset();
  if (!resource) return 6;
  ComPtr<ID3D11Texture2D> frame;
  resource.As(&frame);
  D3D11_TEXTURE2D_DESC desc;
  frame->GetDesc(&desc);
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  desc.MiscFlags = 0;
  ComPtr<ID3D11Texture2D> staging;
  device->CreateTexture2D(&desc, nullptr, &staging);
  context->CopyResource(staging.Get(), frame.Get());
  D3D11_MAPPED_SUBRESOURCE map;
  context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map);
  std::vector<BYTE> pixels(size_t(desc.Width) * desc.Height * 4);
  for (UINT y = 0; y < desc.Height; y++) {
    memcpy(&pixels[size_t(y) * desc.Width * 4], static_cast<BYTE*>(map.pData) + size_t(y) * map.RowPitch,
           desc.Width * 4);
    for (UINT x = 0; x < desc.Width; x++) pixels[(size_t(y) * desc.Width + x) * 4 + 3] = 255;
  }
  context->Unmap(staging.Get(), 0);
  dup->ReleaseFrame();

  ComPtr<IWICImagingFactory> wic;
  CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
  ComPtr<IWICStream> stream;
  wic->CreateStream(&stream);
  if (FAILED(stream->InitializeFromFilename(argv[1], GENERIC_WRITE))) return 7;
  ComPtr<IWICBitmapEncoder> encoder;
  wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
  encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
  ComPtr<IWICBitmapFrameEncode> out;
  encoder->CreateNewFrame(&out, nullptr);
  out->Initialize(nullptr);
  out->SetSize(desc.Width, desc.Height);
  WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
  out->SetPixelFormat(&format);
  out->WritePixels(desc.Height, desc.Width * 4, (UINT)pixels.size(), pixels.data());
  out->Commit();
  encoder->Commit();
  return 0;
}
