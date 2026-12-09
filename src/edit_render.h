// Draws an edit (edit.h) on the graphics card with the shaders of edit.hlsl: on screen while editing,
// with the window's own device, and at full size for saving, in tiles, on a device of its own (a
// worker's). Both run the same passes, so what is saved is what was on screen.
#pragma once

#include "common.h"
#include "edit.h"
#include "image.h"

namespace edit {

class Renderer {
 public:
  // With a window's device, or with one of its own on the card (or the processor, without one).
  bool init(ID3D11Device* device);
  bool init();
  explicit operator bool() const { return finish_ != nullptr; }
  UINT maxSide() const;

  // The photo to edit on screen: the whole of it, with smaller copies for a small view. `width` and
  // `height` are its size upright; `photo` may be smaller, if it was too big for the card.
  bool setPhoto(const Upright& photo, UINT width, UINT height);
  bool hasPhoto() const { return source_ != nullptr; }
  // The edited photo at `scale` target pixels per full pixel, in premultiplied BGRA for Direct2D. It
  // goes into `into` while its size stays the same. False when the card gave up.
  bool draw(const Edit& view, double scale, ComPtr<ID3D11Texture2D>& into);
  // A texture's pixels.
  bool read(ID3D11Texture2D* texture, Upright& out);

  // The edited photo at full size, in straight BGRA: an error to show, or an empty string.
  std::wstring full(const Upright& photo, const Edit& edit, Upright& out);

 private:
  struct Target {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11RenderTargetView> target;
    ComPtr<ID3D11ShaderResourceView> view;
    UINT w = 0, h = 0;
  };
  struct Place {  // where a target sits in the edited photo
    UINT w, h;
    double left, top, scale;
    Size full;
    bool screen;
  };
  struct Pass;  // the shaders' constants

  bool size(Target& t, UINT w, UINT h);
  bool run(const Edit& edit, ID3D11ShaderResourceView* source, const Affine& map, const Place& place, Target& end);
  void pass(ID3D11PixelShader* shader, const Pass& constants, ID3D11ShaderResourceView* image,
            ID3D11ShaderResourceView* second, Target& to);

  ComPtr<ID3D11Device> device_;
  ComPtr<ID3D11DeviceContext> context_;
  ComPtr<ID3D11VertexShader> vertex_;
  ComPtr<ID3D11PixelShader> base_, copy_, blur_, finish_;
  ComPtr<ID3D11Buffer> constants_;
  ComPtr<ID3D11SamplerState> smooth_;
  ComPtr<ID3D11RasterizerState> raster_;
  ComPtr<ID3D11ShaderResourceView> source_;
  UINT width_ = 0, height_ = 0;  // the photo's, upright
  Target targets_[3];            // the base, and the blur's two smaller ones
};

}  // namespace edit
