// The editor's renderer (edit_render.h), from Chrono 1's src/lib/editRender.ts.
#include "edit_render.h"

#include "shaders/edit_base.h"
#include "shaders/edit_blur.h"
#include "shaders/edit_copy.h"
#include "shaders/edit_finish.h"
#include "shaders/edit_vertex.h"

namespace edit {

// As edit.hlsl packs it.
struct Renderer::Pass {
  float mapX[4]{}, mapY[4]{};
  float offset[2]{}, full[2]{};
  float size[2]{}, scale = 1, sharpSigma = 1;
  float light[kLights]{};
  float step[2]{};
  float sigma = 1;
  int taps = 0;
  float sharpen = 0, soft = 0;
  float glow = 0, bw = 0, sepia = 0, warm = 0;
  float cool = 0, vignette = 0, grain = 0;
  float premultiply = 0;
};

namespace {

const wchar_t* kGaveUp = L"La placa de video no pudo dibujar la foto. Probá guardar de nuevo.";

// How far Suave and Resplandor spread, and how fine Nitidez is, in full pixels.
double blurSigma(const Size& s) { return std::hypot(s.w, s.h) * 0.004; }
double sharpSigma(const Size& s) { return std::max(0.8, std::hypot(s.w, s.h) / 3000); }
bool needsBlur(const Edit& e) { return e.effect(Soft) || e.effect(Glow); }

D3D11_TEXTURE2D_DESC describe(UINT w, UINT h, UINT bind) {
  D3D11_TEXTURE2D_DESC d{};
  d.Width = w;
  d.Height = h;
  d.MipLevels = d.ArraySize = 1;
  d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  d.SampleDesc.Count = 1;
  d.BindFlags = bind;
  return d;
}

}  // namespace

bool Renderer::init(ID3D11Device* device) {
  *this = {};
  if (!device) return false;
  device_ = device;
  device->GetImmediateContext(&context_);
  D3D11_BUFFER_DESC buffer{};
  buffer.ByteWidth = sizeof(Pass);
  buffer.Usage = D3D11_USAGE_DEFAULT;
  buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  static_assert(sizeof(Pass) % 16 == 0);
  D3D11_SAMPLER_DESC sampler{};
  sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  sampler.MaxLOD = D3D11_FLOAT32_MAX;
  sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
  sampler.MaxAnisotropy = 1;
  D3D11_RASTERIZER_DESC raster{};
  raster.FillMode = D3D11_FILL_SOLID;
  raster.CullMode = D3D11_CULL_NONE;
  raster.DepthClipEnable = TRUE;
  return SUCCEEDED(device->CreateVertexShader(edit_vertex, sizeof edit_vertex, nullptr, &vertex_)) &&
         SUCCEEDED(device->CreatePixelShader(edit_base, sizeof edit_base, nullptr, &base_)) &&
         SUCCEEDED(device->CreatePixelShader(edit_copy, sizeof edit_copy, nullptr, &copy_)) &&
         SUCCEEDED(device->CreatePixelShader(edit_blur, sizeof edit_blur, nullptr, &blur_)) &&
         SUCCEEDED(device->CreateBuffer(&buffer, nullptr, &constants_)) &&
         SUCCEEDED(device->CreateSamplerState(&sampler, &smooth_)) &&
         SUCCEEDED(device->CreateRasterizerState(&raster, &raster_)) &&
         SUCCEEDED(device->CreatePixelShader(edit_finish, sizeof edit_finish, nullptr, &finish_));
}

bool Renderer::init() {
  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                      D3D_FEATURE_LEVEL_10_0};
  for (const D3D_DRIVER_TYPE type : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
    ComPtr<ID3D11Device> device;
    if (SUCCEEDED(D3D11CreateDevice(nullptr, type, nullptr, 0, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &device,
                                    nullptr, nullptr)) &&
        init(device.Get()))
      return true;
  }
  return false;
}

UINT Renderer::maxSide() const {
  return device_ && device_->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_0 ? D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION
                                                                        : D3D10_REQ_TEXTURE2D_U_OR_V_DIMENSION;
}

bool Renderer::size(Target& t, UINT w, UINT h) {
  if (t.texture && t.w == w && t.h == h) return true;
  t = {};
  const auto d = describe(w, h, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET);
  t.w = w;
  t.h = h;
  if (SUCCEEDED(device_->CreateTexture2D(&d, nullptr, &t.texture)) &&
      SUCCEEDED(device_->CreateRenderTargetView(t.texture.Get(), nullptr, &t.target)) &&
      SUCCEEDED(device_->CreateShaderResourceView(t.texture.Get(), nullptr, &t.view)))
    return true;
  t = {};
  return false;
}

bool Renderer::setPhoto(const Upright& photo, UINT width, UINT height) {
  source_.Reset();
  width_ = width;
  height_ = height;
  auto d = describe(photo.w, photo.h, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET);
  d.MipLevels = 0;
  d.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
  ComPtr<ID3D11Texture2D> texture;
  ComPtr<ID3D11ShaderResourceView> view;
  if (FAILED(device_->CreateTexture2D(&d, nullptr, &texture)) ||
      FAILED(device_->CreateShaderResourceView(texture.Get(), nullptr, &view)))
    return false;
  context_->UpdateSubresource(texture.Get(), 0, nullptr, photo.bgra.data(), photo.w * 4, 0);
  context_->GenerateMips(view.Get());
  source_ = view;
  return true;
}

void Renderer::pass(ID3D11PixelShader* shader, const Pass& constants, ID3D11ShaderResourceView* image,
                    ID3D11ShaderResourceView* second, Target& to) {
  ID3D11DeviceContext* c = context_.Get();
  c->UpdateSubresource(constants_.Get(), 0, nullptr, &constants, 0, 0);
  // The window's device also works for Direct2D, so each pass sets all it needs.
  ID3D11ShaderResourceView* none[2] = {};
  c->PSSetShaderResources(0, 2, none);
  c->IASetInputLayout(nullptr);
  c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  c->VSSetShader(vertex_.Get(), nullptr, 0);
  c->GSSetShader(nullptr, nullptr, 0);
  c->PSSetShader(shader, nullptr, 0);
  c->PSSetConstantBuffers(0, 1, constants_.GetAddressOf());
  c->PSSetSamplers(0, 1, smooth_.GetAddressOf());
  c->RSSetState(raster_.Get());
  const D3D11_VIEWPORT viewport{0, 0, float(to.w), float(to.h), 0, 1};
  c->RSSetViewports(1, &viewport);
  c->OMSetBlendState(nullptr, nullptr, 0xffffffff);
  c->OMSetDepthStencilState(nullptr, 0);
  c->OMSetRenderTargets(1, to.target.GetAddressOf(), nullptr);
  ID3D11ShaderResourceView* images[2] = {image, second};
  c->PSSetShaderResources(0, 2, images);
  c->Draw(3, 0);
  c->PSSetShaderResources(0, 2, none);
  ID3D11RenderTargetView* away = nullptr;
  c->OMSetRenderTargets(1, &away, nullptr);
}

bool Renderer::run(const Edit& edit, ID3D11ShaderResourceView* source, const Affine& map, const Place& place,
                   Target& end) {
  Pass p;
  const float x[] = {float(map.a), float(map.c), float(map.e)}, y[] = {float(map.b), float(map.d), float(map.f)};
  std::copy(x, x + 3, p.mapX);
  std::copy(y, y + 3, p.mapY);
  p.offset[0] = float(place.left);
  p.offset[1] = float(place.top);
  p.scale = float(place.scale);
  p.full[0] = float(place.full.w);
  p.full[1] = float(place.full.h);
  for (int i = 0; i < kLights; i++) p.light[i] = float(edit.light[i] / 100);
  auto sized = [&](const Target& t) {
    p.size[0] = float(t.w);
    p.size[1] = float(t.h);
  };
  // The geometry and Luz y color.
  Target& base = targets_[0];
  if (!size(base, place.w, place.h)) return false;
  sized(base);
  pass(base_.Get(), p, source, nullptr, base);
  // Suave and Resplandor: a blurred copy, made smaller first when it spreads far.
  ID3D11ShaderResourceView* blurred = nullptr;
  if (needsBlur(edit)) {
    const double sigma = blurSigma(place.full) * place.scale;
    const double step = std::min(4.0, std::max(1.0, std::floor(sigma / 2)));
    const UINT w = UINT(std::max(1.0, jsRound(place.w / step))), h = UINT(std::max(1.0, jsRound(place.h / step)));
    Target &reduced = targets_[1], &across = targets_[2];
    if (!size(reduced, w, h) || !size(across, w, h)) return false;
    sized(reduced);
    pass(copy_.Get(), p, base.view.Get(), nullptr, reduced);
    p.sigma = float(std::max(0.5, sigma / step));
    p.taps = int(std::min(64.0, std::ceil(3 * sigma / step)));
    p.step[0] = float(1.0 / w);
    pass(blur_.Get(), p, reduced.view.Get(), nullptr, across);
    p.step[0] = 0;
    p.step[1] = float(1.0 / h);
    pass(blur_.Get(), p, across.view.Get(), nullptr, reduced);
    blurred = reduced.view.Get();
  }
  // The effects.
  sized(end);
  p.sharpSigma = float(std::max(0.5, sharpSigma(place.full) * place.scale));
  float* const on[kEffects] = {&p.bw, &p.sepia, &p.warm, &p.cool, &p.sharpen, &p.soft, &p.glow, &p.vignette, &p.grain};
  for (auto& [effect, value] : edit.effects) *on[effect] = float(value / 100);
  p.premultiply = place.screen ? 1.f : 0.f;
  pass(finish_.Get(), p, base.view.Get(), blurred, end);
  return true;
}

bool Renderer::draw(const Edit& view, double scale, ComPtr<ID3D11Texture2D>& into) {
  if (!source_) return false;
  const Size out = outputSize(view, width_, height_);
  Target end;
  end.w = UINT(std::max(1.0, jsRound(out.w * scale)));
  end.h = UINT(std::max(1.0, jsRound(out.h * scale)));
  D3D11_TEXTURE2D_DESC had{};
  if (into) into->GetDesc(&had);
  if (had.Width == end.w && had.Height == end.h) end.texture = into;
  else if (!size(end, end.w, end.h)) return false;
  if (!end.target && FAILED(device_->CreateRenderTargetView(end.texture.Get(), nullptr, &end.target))) return false;
  into = end.texture;
  const Affine map = compose(sourceMap(view, width_, height_), {1.0 / width_, 0, 0, 1.0 / height_, 0, 0});
  return run(view, source_.Get(), map, {end.w, end.h, 0, 0, end.w / out.w, out, true}, end);
}

bool Renderer::read(ID3D11Texture2D* texture, Upright& out) {
  D3D11_TEXTURE2D_DESC d{};
  texture->GetDesc(&d);
  out.w = d.Width;
  out.h = d.Height;
  d = describe(d.Width, d.Height, 0);
  d.Usage = D3D11_USAGE_STAGING;
  d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Texture2D> staging;
  if (FAILED(device_->CreateTexture2D(&d, nullptr, &staging))) return false;
  context_->CopyResource(staging.Get(), texture);
  D3D11_MAPPED_SUBRESOURCE map{};
  if (FAILED(context_->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) return false;
  out.bgra.resize(size_t(out.w) * out.h * 4);
  for (UINT y = 0; y < out.h; y++)
    memcpy(&out.bgra[size_t(y) * out.w * 4], static_cast<uint8_t*>(map.pData) + size_t(y) * map.RowPitch, out.w * 4);
  context_->Unmap(staging.Get(), 0);
  return true;
}

// In tiles, so that any photo fits the card's limits, each with a margin so that the blur sees past
// its edges.
std::wstring Renderer::full(const Upright& photo, const Edit& edit, Upright& result) {
  const Size out = outputSize(edit, photo.w, photo.h);
  result.w = UINT(out.w);
  result.h = UINT(out.h);
  result.bgra.resize(size_t(result.w) * result.h * 4);
  const Affine map = sourceMap(edit, photo.w, photo.h);
  const int margin = needsBlur(edit) ? int(std::ceil(3 * blurSigma(out))) + 8 : 6;
  const int tile = std::max(256, std::min(2048, int(maxSide()) - 2 * margin));
  const int W = int(result.w), H = int(result.h);
  Target end;
  ComPtr<ID3D11Texture2D> staging;
  for (int ty = 0; ty < H; ty += tile)
    for (int tx = 0; tx < W; tx += tile) {
      const int tw = std::min(tile, W - tx), th = std::min(tile, H - ty);
      const int left = tx - margin, top = ty - margin, w = tw + 2 * margin, h = th + 2 * margin;
      // The part of the photo this tile needs, a little larger for the smoothing.
      double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30;
      for (const int cx : {left, left + w})
        for (const int cy : {top, top + h}) {
          const auto [x, y] = map(std::min(std::max(double(cx), 0.0), out.w), std::min(std::max(double(cy), 0.0), out.h));
          x0 = std::min(x0, x), x1 = std::max(x1, x);
          y0 = std::min(y0, y), y1 = std::max(y1, y);
        }
      const int sx = std::max(0, int(std::floor(x0)) - 2), sy = std::max(0, int(std::floor(y0)) - 2);
      const int sw = std::min(int(photo.w), int(std::ceil(x1)) + 2) - sx;
      const int sh = std::min(int(photo.h), int(std::ceil(y1)) + 2) - sy;
      const auto part = describe(UINT(sw), UINT(sh), D3D11_BIND_SHADER_RESOURCE);
      D3D11_SUBRESOURCE_DATA data{};
      data.pSysMem = &photo.bgra[(size_t(sy) * photo.w + sx) * 4];
      data.SysMemPitch = photo.w * 4;
      ComPtr<ID3D11Texture2D> texture;
      ComPtr<ID3D11ShaderResourceView> source;
      if (FAILED(device_->CreateTexture2D(&part, &data, &texture)) ||
          FAILED(device_->CreateShaderResourceView(texture.Get(), nullptr, &source)) ||
          !size(end, UINT(w), UINT(h)))
        return kGaveUp;
      const Affine toUv{1.0 / sw, 0, 0, 1.0 / sh, -double(sx) / sw, -double(sy) / sh};
      if (!run(edit, source.Get(), compose(map, toUv),
               {UINT(w), UINT(h), double(left), double(top), 1, out, false}, end))
        return kGaveUp;
      // The tile without its margin.
      D3D11_TEXTURE2D_DESC had{};
      if (staging) staging->GetDesc(&had);
      if (had.Width != UINT(tw) || had.Height != UINT(th)) {
        auto d = describe(UINT(tw), UINT(th), 0);
        d.Usage = D3D11_USAGE_STAGING;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        staging.Reset();
        if (FAILED(device_->CreateTexture2D(&d, nullptr, &staging))) return kGaveUp;
      }
      const D3D11_BOX box{UINT(margin), UINT(margin), 0, UINT(margin + tw), UINT(margin + th), 1};
      context_->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, end.texture.Get(), 0, &box);
      D3D11_MAPPED_SUBRESOURCE rows{};
      if (FAILED(context_->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &rows))) return kGaveUp;
      for (int y = 0; y < th; y++)
        memcpy(&result.bgra[(size_t(ty + y) * W + tx) * 4], static_cast<uint8_t*>(rows.pData) + size_t(y) * rows.RowPitch,
               size_t(tw) * 4);
      context_->Unmap(staging.Get(), 0);
    }
  // A card that gave up on the way may have read back black: nothing is saved then.
  return device_->GetDeviceRemovedReason() == S_OK ? L"" : kGaveUp;
}

}  // namespace edit
