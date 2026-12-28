// Everything the library window draws, with Chrono 1's values (src/style.css).
#include "library.h"
#include "library_look.h"
#include "measure.h"

#include "assets.inc"

namespace {
// CHRONO2_WHOLE=1: every frame is drawn whole (to compare with the frames that draw the header alone).
bool partOff() {
  static const bool off = GetEnvironmentVariableW(L"CHRONO2_WHOLE", nullptr, 0) > 0;
  return off;
}

// The highlight of the tab on show in a folded bar: as wide as its icons' column.
constexpr float kFoldedPillX = 22, kFoldedPillW = 40;
constexpr float kWaveFade = 120;  // how far ahead of the folding wave something starts to fade

constexpr int kBakesPerFrame = 6;       // cards drawn at rest in one frame
constexpr double kRiseTime = 0.55;      // a card's rise into the grid
constexpr float kCardLayerMargin = 70;  // a fading card's layer: room for its shadow and its lift
constexpr float kCardShadowReach = 34;  // how far a card's shadows reach past it

// A card this close to the photos' box, or in it, is drawn (and kept drawn at rest); `top` is where
// the grid starts.
constexpr float kNearView = 70;
bool nearView(const Card& c, const RectF& content, float top) {
  const float y = top + c.y;
  return !(y > content.bottom() + kNearView || y + c.h < content.y - kNearView);
}

inline const D2D1_COLOR_F kTagFill = rgba(0, 0, 0, .62f);  // the dark labels on the photos
constexpr float kFrostedGlass = .88f, kCrystalGlass = .65f;  // --glass-alpha: how much of the sky covers the desktop
constexpr float kDialogPad = 30, kDialogRadius = 12;  // .modal's padding and corners
constexpr float kDenseGlass = 1 / .86f * .95f;  // the strong glass, 86 % opaque, at 95 % (a menu, a notice)

// A file's format as its card shows it: the extension in capitals, JPEG as JPG and TIF as TIFF.
std::wstring formatTag(std::wstring ext) {
  for (auto& ch : ext) ch = (wchar_t)towupper(ch);
  if (ext == L"JPEG") return L"JPG";
  if (ext == L"TIF") return L"TIFF";
  return ext;
}

// An icon or a label is drawn anew for each color: easing to another, it goes through eight.
float steps(float h) { return std::round(h * 8) / 8; }

// A wordmark's clock hands and the cap over them, which turn; the rest are its letters and dot.
bool isHand(const char* part) {
  return !strcmp(part, "hour") || !strcmp(part, "minute") || !strcmp(part, "second") || !strcmp(part, "cap");
}

}  // namespace

ID2D1Bitmap1* Library::asset(int id) {
  auto it = assets_.find(id);
  if (it != assets_.end()) return it->second.Get();
  ComPtr<ID2D1Bitmap1> bmp;
  HMODULE module = GetModuleHandleW(nullptr);
  if (HRSRC res = FindResourceW(module, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10) /* RT_RCDATA */)) {
    HGLOBAL data = LoadResource(module, res);
    if (const void* bytes = data ? LockResource(data) : nullptr) bmp = gfx_.picture(bytes, SizeofResource(module, res));
  }
  assets_[id] = bmp;
  return bmp.Get();
}

float Library::hoverOf(const HotId& id, double t, double duration) {
  Tween& tw = hovers_[hoverKey(id)];
  tw.go(hot_ == id ? 1 : 0, duration, kLinear);
  return float(tw.value(t));
}

// ---------------------------------------------------------------------------------------------
// The frame

void Library::render(bool wait, bool idle) {
  if (!hwnd_ || !visible() || IsIconic(hwnd_)) return;
  framePhases().start();
  const double t = now();
  const float fade = advanceTo(t);
  // At rest only the header moves (its waves, the logo's clock): the frame before stays and the
  // header alone is drawn over it, a small part of the work of a whole frame, thirty times a
  // second. Nothing may lie over the header then.
  if (idle && headerAlone(fade) && drawHeaderAlone(t, wait)) return;
  layoutFrame(t);
  if (!gfx_.beginFrame()) {
    restartGraphics();
    return;
  }
  drawWholeFrame(t, wait);
}

float Library::advanceTo(double t) {
  // The waves go on from where they were: a frame after a long rest moves them as one frame does.
  waveTime_ += std::clamp(t - waveSeen_, 0.0, 0.1);
  waveSeen_ = t;
  // The pointer that waits turns: its next picture, while the mouse is here.
  if (toastShown_ && toastBusy_ && !gCalm) {
    POINT at;
    if (GetCursorPos(&at) && WindowFromPoint(at) == hwnd_) updateCursor();
  }
  syncSound();
  tickIntro(t);
  tickBar(t);
  restOnCard();
  solidIn_.go(solid() ? 1 : 0, 0.35, kCssEase);
  // The whole window fades under the viewer and back (DirectComposition's own opacity).
  const float fade = float(windowFade_.value(t));
  if (fade != shownOpacity_) {
    shownOpacity_ = fade;
    gfx_.setOpacity(fade);
  }
  return fade;
}

bool Library::headerAlone(float fade) {
  return !dirty_ && fade == 1 && dialog_.kind == DialogKind::None && !menu_.isOpen() && tipText_.empty() &&
         !toastShown_ && !intro_.up && !carry_ && !activeField() && !partOff();
}

bool Library::drawHeaderAlone(double t, bool wait) {
  const RectF head{16, kTitleBar, gfx_.widthDip() - 32, kBodyTop - kTitleBar};
  if (!gfx_.beginFrame(&head)) return false;
  drawSky();
  drawFrame(t);
  drawHeader(t);
  gfx_.endFrame(wait);
  framePhases().end("header alone", gfx_);
  return true;
}

void Library::layoutFrame(double t) {
  if (!leaving_.empty()) {
    std::erase_if(leaving_, [&](const Card& c) { return !c.leave.active(t); });
    if (leaving_.empty()) rebuild(false);  // the rest move into their place
  }
  scroll_ = std::min(float(scrollTween_.value(t)), maxScroll());
  if (scrollTween_.active(t)) requestThumbs();
  layout();
  // A row of the bar that moved from under a still pointer (a new album above it, the bar
  // scrolling) gives its light to the one there now, and so does a photo once the scroll rests.
  const bool overBar = hot_.kind == Hot::Tab || hot_.kind == Hot::AddAlbum || hot_.kind == Hot::AddFolder;
  if (mouseX_ >= 0 && (overBar || photosRest(t)) && !carry_ && !barPress_ && !menu_.isOpen() &&
      dialog_.kind == DialogKind::None) {
    const auto ofPhoto = [](const HotId& id) { return id.kind == Hot::Card || id.kind == Hot::CardAction; };
    const HotId under = hitAt(mouseX_, mouseY_);
    if (under != hot_ && (overBar || ofPhoto(under) || ofPhoto(hot_))) mouseMove(mouseX_, mouseY_);
  }
  for (auto& c : cards_)
    if (!c.risen && t > c.joined + c.delay + kRiseTime) c.risen = true;
}

// The graphics card was lost: everything kept on it is made again.
void Library::restartGraphics() {
  if (!gfx_.restart()) return;
  assets_.clear();
  thumbCache_.clear();
  stopClip();
  clip_.deviceLost();
  frameKey_ = wordmarkKey_ = avatarKey_ = lightMarkKey_ = introLetters_.key = logoLetters_.key = "";
  for (auto& c : cards_) c.ticket = 0;
  requestThumbs();
}

void Library::drawWholeFrame(double t, bool wait) {
  FramePhases& phases = framePhases();
  phases.end("layout", gfx_);
  bakeCards(t);
  phases.end("baking", gfx_);
  // Under a dialog the library is drawn aside first, to blur it behind the dialog.
  const bool about = aboutUp(t), veil = intro_.up && !gCalm;
  const bool dialog = dialog_.kind != DialogKind::None && !about;
  if (dialog || about || veil) gfx_.beginScene();
  drawSky();
  phases.end("sky", gfx_);
  drawFrame(t);
  phases.end("glass", gfx_);
  drawContent(t);
  phases.end("photos", gfx_);
  drawHeader(t);
  phases.end("header", gfx_);
  drawBar(t);
  drawTitlebar(t);
  drawScrollbar(t);
  phases.end("bar", gfx_);
  drawGhost(t);
  drawToast(t);
  if (dialog) {
    gfx_.endScene(true, 6, 1);
    drawDialog(t);
  } else if (about) {
    drawAbout(t);
  } else if (veil) {
    gfx_.endScene(true, 22, 1.3f);
  }
  drawMenu(t);
  drawTip(t);
  if (veil) drawIntro(t);
  phases.end("over it", gfx_);
  if (!gfx_.endFrame(wait)) return;  // the card was lost: the next frame starts over (render)
  phases.end("end", gfx_);
  phases.frameDone();
  dirty_ = std::exchange(bakeMore_, false);
}

void Library::drawSky() {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  const RectF all{0, 0, W, H};
  // --glass-alpha: the desktop shows through a little (Esmerilado) or more (Cristal).
  auto sky = [&](float a) {
    dc->FillRectangle(all.d2d(), gfx_.linear(all, 180,
                                             {{0, withAlpha(p.sky0, a)},
                                              {settings_.dark ? .55f : .5f, withAlpha(p.sky1, a)},
                                              {1, withAlpha(p.sky2, a)}})
                                     .Get());
    dc->FillRectangle(all.d2d(), gfx_.radialEllipse(0, H * 1.05f, W * .6f, H * .5f,
                                                    {{0, p.glowB}, {.7f, withAlpha(p.glowB, 0)}})
                                     .Get());
    dc->FillRectangle(all.d2d(), gfx_.radialEllipse(W * .88f, H * -.05f, W * .7f, H * .55f,
                                                    {{0, p.glowA}, {.7f, withAlpha(p.glowA, 0)}})
                                     .Get());
  };
  // Without its glass, the same sky, opaque, fades in over it.
  const float solid = float(solidIn_.value());
  if (solid < 1) sky(settings_.clearGlass && !settings_.solidLibrary ? kCrystalGlass : kFrostedGlass);
  if (solid <= 0) return;
  if (solid < 1) pushOpacity(dc, solid);
  sky(1);
  if (solid < 1) dc->PopLayer();
}

// The L of glass (src/lib/frame.ts). While the bar moves, its inner edge changes along its height
// or it reaches only part of the way down.
ComPtr<ID2D1PathGeometry> Library::frameOutline(double t) const {
  const float W = gfx_.widthDip();
  const float left = 16, top = kTitleBar, right = W - 16, header = kBodyTop, bottom = barReach(t);
  const float r = 10;
  ComPtr<ID2D1PathGeometry> g;
  gfx_.factory()->CreatePathGeometry(&g);
  ComPtr<ID2D1GeometrySink> s;
  g->Open(&s);
  auto arc = [&](float x, float y, float radius, bool clockwise) {
    s->AddArc(D2D1::ArcSegment({x, y}, {radius, radius}, 0,
                               clockwise ? D2D1_SWEEP_DIRECTION_CLOCKWISE : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE,
                               D2D1_ARC_SIZE_SMALL));
  };
  s->BeginFigure({left + r, top}, D2D1_FIGURE_BEGIN_FILLED);
  s->AddLine({right - r, top});
  arc(right, top + r, r, true);
  s->AddLine({right, header - r});
  arc(right - r, header, r, true);
  const float tall = bottom - header;
  if (tall < 1) {
    // No bar: the header's lower left corner gets round as the last of it goes.
    const float c = r * barRound(t);
    s->AddLine({left + c, header});
    if (c > 0.05f) arc(left, header - c, c, true);
  } else {
    // The bar hangs from the header, joined by a curved inner corner; one shorter than its corners
    // gets smaller ones.
    const float inner = std::min(14.f, tall / 2), corner = std::min(r, tall / 2), end = bottom - corner;
    const float front = barFront(t);
    const float edge = edgeFor(front, header + inner), foot = edgeFor(front, end);
    s->AddLine({edge + inner, header});
    arc(edge, header + inner, inner, false);
    if (barMove_ == BarMove::Fold || barMove_ == BarMove::Unfold)
      for (float y = header + inner; y < end; y += 6) s->AddLine({edgeFor(front, y), y});
    s->AddLine({foot, end});
    arc(foot - corner, bottom, corner, true);
    s->AddLine({left + corner, bottom});
    arc(left, bottom - corner, corner, true);
  }
  s->AddLine({left, top + r});
  arc(left + r, top, r, true);
  s->EndFigure(D2D1_FIGURE_END_CLOSED);
  s->Close();
  return g;
}

void Library::drawFrame(double t) {
  const ComPtr<ID2D1PathGeometry> outline = frameOutline(t);
  drawFrameUnder(outline.Get());
  drawFrameTint(outline.Get());
  if (!settings_.reduceMotion) drawHeaderWaves(outline.Get());
  // Its edge.
  gfx_.dc()->DrawGeometry(outline.Get(), gfx_.solid(pal(settings_.dark).glassBorder), 1);
}

// What lies under the glass, blurred: its shadow at half size and the sky with that shadow at a
// quarter, then made more vivid.
struct Library::FrameUnder {
  Baked shadow, sky, glass;
  ComPtr<ID2D1Effect> blur, soft, vivid;
};

// The glass sees the sky and its own shadow, blurred and a little more saturated
// (`frame-under`: blur(20px) saturate(1.4)), and its shadow stays on the sky beside it. Blurred
// this much, a quarter of the size is enough (half for the shadow). Drawn once per size and
// theme, and on every frame while the bar changes the outline.
void Library::drawFrameUnder(ID2D1PathGeometry* outline) {
  if (barMove_ != BarMove::None) {
    const FrameUnder under = blurFrameUnder(outline);
    paintFrameUnder(gfx_.dc(), under, outline);
    return;
  }
  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  char key[120];
  sprintf_s(key, "%.1f %.1f %.1f %d %d %.2f %d %.3f", W, H, barWidth(), barHidden_, settings_.dark, gfx_.scale(),
            settings_.clearGlass && !settings_.solidLibrary, solidIn_.value());
  if (frameKey_ != key) {
    frameKey_ = key;
    const FrameUnder under = blurFrameUnder(outline);
    frameUnder_ = gfx_.bake(W, H, 0, [&](ID2D1DeviceContext5* d) { paintFrameUnder(d, under, outline); });
  }
  gfx_.draw(frameUnder_, 0, 0);
}

Library::FrameUnder Library::blurFrameUnder(ID2D1PathGeometry* outline) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  FrameUnder u;
  u.shadow = gfx_.bake(W / 2, H / 2, 0, [&](ID2D1DeviceContext5* d) {
    d->SetTransform(D2D1::Matrix3x2F::Scale(.5f, .5f));
    d->FillGeometry(outline, gfx_.solid(p.frameShadow));
  });
  dc->CreateEffect(CLSID_D2D1GaussianBlur, &u.blur);
  dc->Flush();  // see Gfx::icon()
  u.blur->SetInput(0, u.shadow.bmp.Get());
  u.blur->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, 4.5f);
  u.blur->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_SOFT);
  u.sky = gfx_.bake(W / 4, H / 4, 0, [&](ID2D1DeviceContext5* d) {
    d->SetTransform(D2D1::Matrix3x2F::Scale(.25f, .25f));
    drawSky();
    d->SetTransform(D2D1::Matrix3x2F::Scale(.5f, .5f) * D2D1::Matrix3x2F::Translation(0, 1.25f));
    d->DrawImage(u.blur.Get());
  });
  dc->CreateEffect(CLSID_D2D1GaussianBlur, &u.soft);
  dc->Flush();
  u.soft->SetInput(0, u.sky.bmp.Get());
  u.soft->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, 5.f);
  u.soft->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_HARD);
  dc->CreateEffect(CLSID_D2D1Saturation, &u.vivid);
  u.vivid->SetInputEffect(0, u.soft.Get());
  u.vivid->SetValue(D2D1_SATURATION_PROP_SATURATION, 1.4f);
  u.glass = gfx_.bake(W / 4, H / 4, 0, [&](ID2D1DeviceContext5* d) { d->DrawImage(u.vivid.Get()); });
  return u;
}

// The shadow on the sky around the glass, and the blurred sky inside its outline.
void Library::paintFrameUnder(ID2D1DeviceContext5* d, const FrameUnder& under, ID2D1PathGeometry* outline) {
  d->SetTransform(D2D1::Matrix3x2F::Scale(2, 2) * D2D1::Matrix3x2F::Translation(0, 5));
  d->DrawImage(under.blur.Get(), D2D1_INTERPOLATION_MODE_LINEAR);
  d->SetTransform(D2D1::Matrix3x2F::Identity());
  ComPtr<ID2D1BitmapBrush1> brush;
  d->CreateBitmapBrush(under.glass.bmp.Get(),
                       D2D1::BitmapBrushProperties1(D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP,
                                                    D2D1_INTERPOLATION_MODE_LINEAR),
                       &brush);
  brush->SetTransform(D2D1::Matrix3x2F::Scale(4, 4));
  d->FillGeometry(outline, brush.Get());
}

// The glass: its tint, the water getting deeper down the bar, and the gloss over the header.
void Library::drawFrameTint(ID2D1PathGeometry* outline) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  const float bottom = H - 16;
  const float span = bottom - kTitleBar;
  const float surface = (kBodyTop - kTitleBar) / span;
  const RectF box{16, kTitleBar, W - 32, span};
  dc->FillGeometry(outline, gfx_.solid(p.glass));
  if (!settings_.reduceMotion) {
    dc->FillGeometry(outline, gfx_.linear(box, 180,
                                          {{0, kClear},
                                           {surface, kClear},
                                           {surface + 0.0001f, p.wave},
                                           {1, p.deep}})
                                  .Get());
    const float reach = std::min(1.f, surface + 260 / span);
    dc->FillGeometry(outline, gfx_.linear(box, 180,
                                          {{0, kClear},
                                           {surface, kClear},
                                           {surface + 0.0001f, withAlpha(p.wave, .7f)},
                                           {reach, withAlpha(p.wave, 0)}})
                                  .Get());
  } else {
    dc->FillGeometry(outline, gfx_.linear(box, 180, {{0, kClear}, {surface, kClear}, {1, p.deep}}).Get());
  }
  dc->FillGeometry(outline, gloss({16, kTitleBar, W - 32, kBodyTop - kTitleBar}).Get());
}

// Two broad, faint waves of light drift across the header, in opposite directions (still with
// Windows' own reduced motion).
void Library::drawHeaderWaves(ID2D1PathGeometry* outline) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const float W = gfx_.widthDip();
  auto wave = [&](ComPtr<ID2D1PathGeometry>& g, float len, float y0, float cy, float y1) {
    if (g) return;
    gfx_.factory()->CreatePathGeometry(&g);
    ComPtr<ID2D1GeometrySink> s;
    g->Open(&s);
    s->BeginFigure({0, y0}, D2D1_FIGURE_BEGIN_FILLED);
    s->AddQuadraticBezier(D2D1::QuadraticBezierSegment({len / 4, cy}, {len / 2, y0}));
    s->AddQuadraticBezier(D2D1::QuadraticBezierSegment({len * 3 / 4, 2 * y0 - cy}, {len, y0}));
    s->AddLine({len, y1});
    s->AddLine({0, y1});
    s->EndFigure(D2D1_FIGURE_END_CLOSED);
    s->Close();
  };
  wave(waveA_, 520, 30, 12, 60);
  wave(waveB_, 380, 40, 28, 60);
  const RectF head{16, kTitleBar, W - 32, kBodyTop - kTitleBar};
  ComPtr<ID2D1RectangleGeometry> clip;
  gfx_.factory()->CreateRectangleGeometry(head.d2d(), &clip);
  ComPtr<ID2D1PathGeometry> headShape;
  gfx_.factory()->CreatePathGeometry(&headShape);
  ComPtr<ID2D1GeometrySink> sink;
  headShape->Open(&sink);
  outline->CombineWithGeometry(clip.Get(), D2D1_COMBINE_MODE_INTERSECT, nullptr, sink.Get());
  sink->Close();
  dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), headShape.Get()), nullptr);
  const double secs = settings_.calm ? 0 : waveTime_;
  auto drift = [&](ID2D1PathGeometry* g, float len, float offset, float opacity) {
    for (float x = offset - len; x < W; x += len) {
      dc->SetTransform(D2D1::Matrix3x2F::Translation(x, kTitleBar));
      dc->FillGeometry(g, gfx_.solid(withAlpha(p.wave, opacity)));
    }
  };
  drift(waveA_.Get(), 520, -float(std::fmod(secs, 44.0) / 44.0) * 520, 1);
  drift(waveB_.Get(), 380, 120 - float(1 - std::fmod(secs, 32.0) / 32.0) * 380, .7f);
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
  dc->PopLayer();
}

// The glossy top half of glass: white from glossTop to glossMid down to its middle, then nothing.
ComPtr<ID2D1LinearGradientBrush> Library::gloss(const RectF& box) {
  const Pal& p = pal(settings_.dark);
  return gfx_.linear(box, 180,
                     {{0, rgba(255, 255, 255, p.glossTop)}, {.5f, rgba(255, 255, 255, p.glossMid)}, {.5001f, kClear}, {1, kClear}});
}

// ---------------------------------------------------------------------------------------------
// The title bar and the header

// What the keys reach glows softly in the accent (--key-glow and its kin), outside its box.
void Library::keyGlow(const RectF& r, float radius, const std::vector<BoxShadow>& glow) {
  gfx_.draw(gfx_.shadows({r.w, r.h, radius}, glow), r.x, r.y);
}

void Library::drawTitlebar(double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const float W = gfx_.widthDip();
  struct B {
    Hot kind;
    const char* icon;
    float size;
  };
  const B buttons[] = {{Hot::Minimize, "minus", 14},
                       {Hot::Maximize, maximized_ ? "copy" : "square", maximized_ ? 12.f : 11.f},
                       {Hot::Close, "x", 16}};
  for (int i = 0; i < 3; i++) {
    const RectF r{W - 3 * kCaptionButton + kCaptionButton * i, 0, kCaptionButton, kTitleBar};
    const float h = hoverOf({buttons[i].kind}, t, 0.1);
    const bool close = buttons[i].kind == Hot::Close;
    if (h > 0) dc->FillRectangle(r.d2d(), gfx_.solid(withAlpha(close ? rgba(0xc4, 0x2b, 0x1c) : p.hover, h)));
    const D2D1_COLOR_F ink = close ? mix(p.muted, rgba(255, 255, 255), steps(h)) : mix(p.muted, p.text, steps(h));
    Baked icon = gfx_.icon(buttons[i].icon, buttons[i].size, ink, false, false);
    gfx_.draw(icon, std::round(r.cx() - buttons[i].size / 2), std::round(r.cy() - buttons[i].size / 2));
  }
}

void Library::drawWordmark(float x, float y, float height, bool light) {
  auto* dc = gfx_.dc();
  const WordmarkInfo& info = light ? kLightWordmark : kBoldWordmark;
  Baked& baked = light ? lightMark_ : wordmark_;
  std::string& bakedKey = light ? lightMarkKey_ : wordmarkKey_;
  D2D1::Matrix3x2F world;
  dc->GetTransform(&world);
  const float k = height / info.height;
  const bool dark = settings_.dark;
  char key[64];
  sprintf_s(key, "%d %.2f %.1f", dark, gfx_.scale(), height);
  if (bakedKey != key) {
    // The letters and the dot, drawn once; the hands turn with the clock.
    bakedKey = key;
    baked = gfx_.bake(info.width * k, height, 0, [&](ID2D1DeviceContext5* d) {
      for (int i = 0; i < info.count; i++) {
        const GlyphPart& part = info.parts[i];
        if (isHand(part.name)) continue;
        if (ID2D1Bitmap1* bmp = asset(dark ? part.dark : part.light))
          d->DrawBitmap(bmp, D2D1::RectF(part.x * k, part.y * k, (part.x + part.w) * k, (part.y + part.h) * k), 1,
                        D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
      }
    });
  }
  gfx_.draw(baked, x, y);
  // Angles from the local time: the hour hand turns once in 12 hours, the minute hand in one.
  SYSTEMTIME now;
  GetLocalTime(&now);
  const double s = now.wHour * 3600.0 + now.wMinute * 60 + now.wSecond;
  for (int i = 0; i < info.count; i++) {
    const GlyphPart& part = info.parts[i];
    float angle;
    if (!strcmp(part.name, "hour")) angle = float(std::fmod(s, 43200) / 120);
    else if (!strcmp(part.name, "minute")) angle = float(std::fmod(s, 3600) / 10);
    else if (!strcmp(part.name, "cap")) angle = 0;
    else continue;
    ID2D1Bitmap1* bmp = asset(dark ? part.dark : part.light);
    if (!bmp) continue;
    const float cx = x + (part.x + part.w / 2) * k, cy = y + (part.y + part.h / 2) * k;
    dc->SetTransform(D2D1::Matrix3x2F::Rotation(angle, {cx, cy}) * world);
    dc->DrawBitmap(bmp,
                   D2D1::RectF(x + part.x * k, y + part.y * k, x + (part.x + part.w) * k, y + (part.y + part.h) * k), 1,
                   D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
  }
  dc->SetTransform(world);
}

// Atajos de teclado: what each key does, by where (Chrono 1's list).
namespace {

struct Shortcut {
  const wchar_t *key, *label;
};
struct ShortcutSection {
  const wchar_t* name;
  std::vector<Shortcut> rows;
};

std::vector<ShortcutSection> shortcuts(const Settings& s) {
  const wchar_t* step = say::previousNextPicture();
  std::vector<Shortcut> viewer = {{say::keysSideButtons(), step},
                                  {say::keysHomeEnd(), say::firstLastPicture()},
                                  {say::keysTurn(), say::turnRightLeft()},
                                  {L"+ / −", say::zoomInOut()},
                                  {L"0 / 1", say::fitOrRealSize()},
                                  {L"F / F11", say::fullScreen()},
                                  {say::keySpace(), say::automaticSlideshow()},
                                  {L"I", say::pictureInformation()},
                                  {L"E", say::editPhoto()},
                                  {L"V", say::compareWithNext()},
                                  {say::keysCompareLine(), say::moveCompareLine()},
                                  {L"Esc", say::closeViewer()},
                                  {L"Ctrl+O", say::openFile()},
                                  {L"Ctrl+C", say::copyPicture()},
                                  {say::ctrlShiftC(), say::copyPath()},
                                  {L"Ctrl+S", say::saveAs()},
                                  {L"Ctrl+P", say::print()}};
  // What the wheel and a double click do, as Ajustes has them.
  if (s.wheelNavigates) {
    viewer.push_back({say::keysWheel(), step});
    viewer.push_back({say::keysCtrlWheel(), say::zoomToCursor()});
  } else {
    viewer.push_back({say::keysWheel(), say::zoomToCursor()});
    viewer.push_back({say::keysShiftWheel(), step});
  }
  viewer.push_back({say::keysDoubleClick(), s.doubleClickZooms ? say::zoomOrFit() : say::focusMode()});
  const wchar_t* file = say::previousNextFile();
  std::vector<Shortcut> video = {{say::keysPlay(), say::playPause()},
                                 {L"← / →", say::skipFive()},
                                 {L"J / L", say::skipTen()},
                                 {L"↑ / ↓", say::volume()},
                                 {L"M", say::mute()},
                                 {L", / .", say::previousNextFrame()},
                                 {L"[ / ]", say::slowerFaster()},
                                 {L"0 – 9", say::jumpToPart()},
                                 {say::keysHomeEnd(), say::startEndOfVideo()},
                                 {say::keysPages(), file},
                                 {L"S", say::stop()},
                                 {L"P", say::miniPlayer()},
                                 {L"Ctrl+S", say::saveFrameTitle()},
                                 {L"Ctrl+C", say::copyFrame()}};
  video.push_back({say::keysWheel(), s.wheelNavigates ? file : say::zoomToCursor()});
  if (s.wheelNavigates) video.push_back({say::keysCtrlWheel(), say::zoomToCursor()});
  else video.push_back({say::keysShiftWheel(), file});
  video.push_back({say::keysDoubleClick(), say::fullScreen()});
  return {{say::inViewer(), viewer},
          {say::inEditor(),
           {{L"Ctrl+Z / Ctrl+Y", say::undoRedo()},
            {say::keysTurn(), say::turnEditRightLeft()},
            {L"Ctrl+S", say::save()},
            {say::ctrlShiftS(), say::saveCopy()},
            {say::keysSliderReset(), say::sliderReset()},
            {L"E / Esc", say::leaveEditor()}}},
          {say::inVideo(), video},
          {say::inLibrary(),
           {{say::keysArrows(), say::moveAround()},
            {say::keysHomeEnd(), say::firstLastPhoto()},
            {say::keysPick(), say::pickOrOpen()},
            {L"→", say::toItsButtons()},
            {say::keysMenu(), say::optionsOfPhoto()},
            {say::keysMark(), say::markSeveral()},
            {say::keysMarkRun(), say::markUpTo()},
            {L"Ctrl+A", say::markAll()},
            {L"V", say::compareMarked()},
            {L"Alt+↑ / ↓", say::moveTab()},
            {say::keysMoveBlock(), say::moveBlock()},
            {L"Esc", say::letGo()},
            {L"Ctrl+O", say::openFile()}}}};
}

// .modal: the wordmark 44 high; the h2 (20 px, 16 over, taking in the wordmark's 4, and 8 under);
// each section's name (12 px, 22 over and 6 under, the first 16 under); rows of 40 with a line.
constexpr float kHelpMark = 44, kHelpTitleAbove = 16, kHelpTitle = 27, kHelpTitleBelow = 8;
constexpr float kSectionAbove = 22, kName = 16, kNameBelow = 6, kFirstNameBelow = 16, kRow = 40;

}  // namespace

float Library::helpHeight() {
  float h = kHelpMark + kHelpTitleAbove + kHelpTitle + kHelpTitleBelow;
  const auto list = shortcuts(settings_);
  for (size_t i = 0; i < list.size(); i++)
    h += (i ? kSectionAbove : 0) + kName + (i ? kNameBelow : kFirstNameBelow) + kRow * list[i].rows.size();
  return h;
}

void Library::drawHelp(float x, float y, float inner) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  drawWordmark(x, y, kHelpMark, true);
  y += kHelpMark + kHelpTitleAbove;
  Baked title = gfx_.label(say::shortcutsTitle(), 20, Weight::Semibold, p.text);
  gfx_.draw(title, x, y + std::round((kHelpTitle - title.h) / 2));
  y += kHelpTitle + kHelpTitleBelow;
  const auto list = shortcuts(settings_);
  for (size_t i = 0; i < list.size(); i++) {
    if (i) y += kSectionAbove;
    Baked name = gfx_.label(list[i].name, 12, Weight::Regular, p.muted);
    gfx_.draw(name, x, y + std::round((kName - name.h) / 2));
    y += kName + (i ? kNameBelow : kFirstNameBelow);
    for (auto& row : list[i].rows) {
      Baked label = gfx_.label(row.label, 12, Weight::Regular, p.text);
      gfx_.draw(label, x, std::round(y + (kRow - 1 - label.h) / 2));
      drawKeyCap(row.key, x + inner, y);
      dc->FillRectangle(D2D1::RectF(x, y + kRow - 1, x + inner, y + kRow), gfx_.solid(p.edge));
      y += kRow;
    }
  }
}

// A key as it is written (kbd): 11 px on glass, a 4 px corner and a 1 px edge under it, ending at
// `right` and in the middle of the row from `top`, less its line.
void Library::drawKeyCap(const wchar_t* text, float right, float top) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  Baked key = gfx_.label(text, 11, Weight::Regular, p.text);
  const float kw = std::round(key.w + 14 + 2), kh = 21;
  const RectF k{right - kw, std::round(top + (kRow - 1 - kh) / 2), kw, kh};
  dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(k.x, k.y + 1, k.right(), k.bottom() + 1), 4, 4), gfx_.solid(p.edge));
  const auto rr = D2D1::RoundedRect(k.d2d(), 4, 4);
  dc->FillRoundedRectangle(rr, gfx_.solid(p.glass));
  dc->FillRoundedRectangle(rr, gloss(k).Get());
  dc->DrawRoundedRectangle(hairline(k, 4), gfx_.solid(p.glassBorder), 1);
  gfx_.draw(key, std::round(k.cx() - key.w / 2), std::round(k.cy() - key.h / 2));
}

void Library::drawHeader(double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  // «»: folds the bar to icons (pointing the other way while folded).
  // .icon-button: from the keys it tints, glows and grows to 108 %.
  auto iconButton = [&](const HotId& id, const RectF& r, const char* name, float turn, float size = 1, float show = 1) {
    const bool open = id.kind == Hot::Settings && dialog_.kind == DialogKind::Settings;  // .active
    const bool key = keyed(id) && !open;
    const float h = open ? 1.f : hoverOf(id, t);
    const float k = size * (key ? 1.08f : 1);
    if (k != 1) dc->SetTransform(D2D1::Matrix3x2F::Scale(k, k, {r.cx(), r.cy()}));
    drawButtonTint(r, key, h * show);
    Baked icon = gfx_.icon(name, 17, key ? p.accent : mix(p.muted, p.text, steps(h)), false, false);
    D2D1::Matrix3x2F world;
    dc->GetTransform(&world);
    const float x = gfx_.onPixel(icon, r.cx() - 8.5f), y = gfx_.onPixel(icon, r.cy() - 8.5f);
    if (turn) dc->SetTransform(D2D1::Matrix3x2F::Rotation(turn, {x + 8.5f, y + 8.5f}) * world);
    gfx_.draw(icon, x, y, show);
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
  };
  // With the bar hidden it has popped out, and the logo slides into its place.
  const float show = slim() ? 0.f : float(toggleShow_.value(t));
  if (show > 0.003f)
    iconButton({Hot::Toggle}, {33, kTitleBar + 14, 32, 32}, "chevrons_left", float(flip_.value(t)), float(toggleSize_.value(t)), show);
  iconButton({Hot::Settings}, settingsButton(), "sliders_horizontal", 0);
  iconButton({Hot::Help}, helpButton(), "keyboard", 0);
  // "chrono." with its clock.
  const float x = slim() ? 35.f : 79.f - 44.f * float(brand_.value(t));
  drawLogo(x, t);
  drawBarTab(t);
}

// An icon button's tint: the accent's, with its glow, from the keys, or the hover's under the mouse.
void Library::drawButtonTint(const RectF& r, bool key, float hover) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  if (key) {
    keyGlow(r, 6, {{0, 0, 14, 1, withAlpha(p.accent, .45f)}});
    dc->FillRoundedRectangle(D2D1::RoundedRect(r.d2d(), 6, 6), gfx_.solid(p.accentSoft));
  } else if (hover > 0) {
    dc->FillRoundedRectangle(D2D1::RoundedRect(r.d2d(), 6, 6), gfx_.solid(withAlpha(p.hover, hover)));
  }
}

// The hidden bar comes back from a small tab of glass under the header's left end, which drops in
// from its top edge.
void Library::drawBarTab(double t) {
  const float tab = float(tabShow_.value(t));
  if (tab <= 0.003f) return;
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const RectF r{30, kBodyTop, 46, 13};
  const float q = float(tabSize_.value(t));
  dc->SetTransform(D2D1::Matrix3x2F::Scale(0.7f + 0.3f * q, 0.2f + 0.8f * q, {r.cx(), r.y}));
  if (tab < 0.999f) pushOpacity(dc, tab);
  gfx_.rectShadow({r.x, r.y + 3, r.w, r.h}, 8, p.frameShadow);
  ComPtr<ID2D1PathGeometry> g;
  gfx_.factory()->CreatePathGeometry(&g);
  ComPtr<ID2D1GeometrySink> s;
  g->Open(&s);
  s->BeginFigure({r.x, r.y}, D2D1_FIGURE_BEGIN_FILLED);
  s->AddLine({r.right(), r.y});
  s->AddLine({r.right(), r.bottom() - 8});
  s->AddArc(D2D1::ArcSegment({r.right() - 8, r.bottom()}, {8, 8}, 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
  s->AddLine({r.x + 8, r.bottom()});
  s->AddArc(D2D1::ArcSegment({r.x, r.bottom() - 8}, {8, 8}, 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
  s->EndFigure(D2D1_FIGURE_END_OPEN);
  s->Close();
  const float h = barHidden_ ? hoverOf({Hot::HideBar}, t) : 0;
  const bool key = barHidden_ && keyed({Hot::HideBar});
  // .nav-tab:focus-visible: the accent's tint over its glass, and the glow.
  if (key) keyGlow(r, 8, {{0, 0, 14, 1, withAlpha(p.accent, .45f)}});
  dc->FillGeometry(g.Get(), gfx_.solid(p.glassStrong));
  if (key) dc->FillGeometry(g.Get(), gfx_.solid(p.accentSoft));
  else if (h > 0) dc->FillGeometry(g.Get(), gfx_.solid(withAlpha(p.hover, h)));
  dc->DrawGeometry(g.Get(), gfx_.solid(p.glassBorder), 1);
  Baked icon = gfx_.icon("chevrons_down", 13, key ? p.accent : mix(p.muted, p.text, steps(h)), false, false);
  gfx_.draw(icon, gfx_.onPixel(icon, r.cx() - 6.5f), gfx_.onPixel(icon, r.cy() - 6.5f));
  if (tab < 0.999f) dc->PopLayer();
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

// ---------------------------------------------------------------------------------------------
// The side bar

// Where a row or a block is drawn while the bar is reordered: pushed aside with a squashed bump,
// wobbling in its new place, or leaning toward an end it is already at.
D2D1::Matrix3x2F Library::motionOf(const std::wstring& key, const RectF& box, double t) const {
  const auto it = barMotion_.find(key);
  if (it == barMotion_.end()) return D2D1::Matrix3x2F::Identity();
  const BarMotion& m = it->second;
  float sx = 1, sy = 1, dy = float(m.shift.value(t)), oy = box.cy();
  if (t - m.bumpAt < 0.42) {
    const float q = ease(kEaseOut, (t - m.bumpAt) / 0.42);
    sx = keyframes(q, {{0.f, 1.f}, {.3f, 1.04f}, {.62f, .98f}, {1.f, 1.f}});
    sy = keyframes(q, {{0.f, 1.f}, {.3f, .8f}, {.62f, 1.06f}, {1.f, 1.f}});
    oy = m.bumpDown ? box.bottom() : box.y;
  } else if (t - m.wobbleAt < 0.6) {
    const float q = ease(kEaseOut, (t - m.wobbleAt) / 0.6);
    sx = keyframes(q, {{0.f, 1.f}, {.28f, 1.1f}, {.52f, .95f}, {.76f, 1.025f}, {1.f, 1.f}});
    sy = keyframes(q, {{0.f, 1.f}, {.28f, .86f}, {.52f, 1.07f}, {.76f, .97f}, {1.f, 1.f}});
  }
  if (t - m.leanAt < 0.24) dy += m.lean * keyframes(ease(kEaseOut, (t - m.leanAt) / 0.24), {{0.f, 0.f}, {.5f, 1.f}, {1.f, 0.f}});
  return D2D1::Matrix3x2F::Scale(sx, sy, {box.cx(), oy}) * D2D1::Matrix3x2F::Translation(0, dy);
}

// The highlight of the tab on show: glossy strong glass.
void Library::drawPill(const RectF& r, bool key) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  // From the keys, the tab on show tints its highlight and lights it.
  if (key) keyGlow(r, 6, {{0, 0, 14, 1, withAlpha(p.accent, .45f)}});
  gfx_.rectShadow({r.x, r.y + 1, r.w, r.h}, 3, p.edge);
  const auto rr = D2D1::RoundedRect(r.d2d(), 6, 6);
  dc->FillRoundedRectangle(rr, gfx_.solid(p.glassStrong));
  if (key) dc->FillRoundedRectangle(rr, gfx_.solid(p.accentSoft));
  dc->FillRoundedRectangle(rr, gloss(r).Get());
  dc->FillRectangle(D2D1::RectF(r.x + 5, r.y + 1, r.right() - 5, r.y + 2), gfx_.solid(p.highlight));
  dc->DrawRoundedRectangle(hairline(r, 6), gfx_.solid(p.glassBorder), 1);
}

// A group's name; folded, it keeps its height as a thin line (none above the first).
void Library::drawBarTitle(size_t i, double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const BarTitle& b = barTitles_[i];
  const bool folded = barIconsOnly();
  float line = folded ? 1.f : 0.f;
  if (i < lineIn_.size() && (barMove_ == BarMove::Fold || folded)) line = float(lineIn_[i].value(t));
  if (!folded) {
    Baked text = gfx_.label(b.text, 11, Weight::Semibold, p.muted, b.r.w);
    const RectF box{b.r.x, b.r.y, text.w, b.r.h};
    gfx_.draw(text, b.r.x, std::round(b.r.cy() - text.h / 2), barFade(t, box, 1, false));
    // The line shrinks back into its middle as the wave comes for it, and is gone when the name
    // may show.
    if (barMove_ == BarMove::Unfold) line = beforeWave(t, box, 1);
  }
  // (folded, a + takes the line's place)
  if (!i || line <= 0.003f || (b.plus && folded)) return;
  // In the box the name has folded: 20 px from the same left end, less 4 on each side.
  const float cx = 32 + 10, half = 6 * line, y = std::round(b.r.cy());
  dc->FillRectangle(D2D1::RectF(cx - half, y, cx + half, y + 1), gfx_.solid(withAlpha(p.edge, std::min(1.f, line))));
}

void Library::drawBarRow(const BarRow& r, double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const bool folded = barIconsOnly();
  // While the bar moves or something in it is dragged, the marks of the mouse and the keys wait.
  const bool plain = barMove_ != BarMove::None || carry_;
  const bool active = r.id.kind == Hot::Tab && r.tab == selected_;
  const bool key = !plain && keyed(r.id);
  const float h = active || plain ? 0 : hoverOf(r.id, t);
  // Dragging, the tab on show carries its own highlight.
  if (active && carry_) drawPill(r.r, false);
  // From the keys a row takes the accent (and its tint, but for the tab on show).
  if (key && !active) dc->FillRoundedRectangle(D2D1::RoundedRect(r.r.d2d(), 6, 6), gfx_.solid(p.accentSoft));
  else if (h > 0) dc->FillRoundedRectangle(D2D1::RoundedRect(r.r.d2d(), 6, 6), gfx_.solid(withAlpha(p.hover, h)));
  const D2D1_COLOR_F ink = key ? p.accent : active ? p.text : mix(p.muted, p.text, steps(h));
  Baked icon = gfx_.icon(r.icon, 16, active ? p.accent : ink, false, false);
  const bool lone = r.r.w < 30;  // a + on a block's name: its icon alone, in its middle
  const float ix = lone ? r.r.x + (r.r.w - 16) / 2 : r.r.x + (folded ? 12 : 10);
  gfx_.draw(icon, ix, r.r.cy() - 8, barFade(t, {ix, r.r.cy() - 8, 16, 16}, 1, true));
  if (folded || lone) return;
  float room = r.r.right() - 10 - (ix + 26);
  if (!r.count.empty()) {
    // How many it holds shows only under the mouse or the keys, for a cleaner bar, with the row's
    // own hover; its room stays, so the name never moves.
    const float shown = plain ? 0.f : key ? 1.f : hoverOf(r.id, t);
    Baked count = gfx_.label(r.count, 10, Weight::Regular, p.muted, 0, true);
    const float x = r.r.right() - 10 - count.w;
    if (shown > 0.003f)
      gfx_.draw(count, x, std::round(r.r.cy() - count.h / 2), shown * barFade(t, {x, r.r.cy() - 7, count.w, 14}, 1, false));
    room -= count.w + 10;
  }
  Baked label = gfx_.label(r.label, 12, r.id.kind == Hot::Tab ? Weight::Semibold : Weight::Regular, ink, room);
  gfx_.draw(label, ix + 26, std::round(r.r.cy() - label.h / 2), barFade(t, {ix + 26, r.r.cy() - 8, label.w, 16}, 1, false));
}

void Library::drawBar(double t) {
  if (barHidden_) return;
  auto* dc = gfx_.dc();
  const bool folded = barIconsOnly(), moving = barMove_ != BarMove::None;
  dc->PushAxisAlignedClip(D2D1::RectF(16, kBodyTop, 16 + barWidth(), gfx_.heightDip() - 16),
                          D2D1_ANTIALIAS_MODE_ALIASED);
  // While it moves, its contents are cut by the glass's own outline.
  if (moving) dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), frameOutline(t).Get()), nullptr);
  drawBarIndicator(t);
  drawBarBlocks(t);
  drawBarRow({{Hot::HideBar}, "chevrons_up", say::hideBar(), L"", {}, foot_}, t);
  if (!folded && !moving && barSeen_.value(t) > 0.003)
    for (auto& r : regions_)
      if (r.id.kind == Hot::BarThumb) drawCapsule(r.r, float(barSeen_.value(t)));
  if (moving) dc->PopLayer();
  dc->PopAxisAlignedClip();
}

// The highlight of the tab on show, sliding from tab to tab. Folding, it fades as the wave comes
// for it and pops back in with its new width.
void Library::drawBarIndicator(double t) {
  const BarRow* on = nullptr;
  for (auto& r : barRows_)
    if (r.id.kind == Hot::Tab && r.tab == selected_) on = &r;
  if (!on || carry_) return;
  auto* dc = gfx_.dc();
  const bool moving = barMove_ != BarMove::None;
  RectF r{on->r.x, float(indicator_.value(t)) - std::min(barScrollMax_, float(barScroll_.value(t))), on->r.w, indicatorH_};
  float show = 1, size = 1;
  if (moving && (barMove_ == BarMove::Hide || barMove_ == BarMove::Show)) {
    show = barFade(t, r, 4, true);
  } else if (pillIn_.active(t) && t >= pillIn_.start) {
    show = clamp01(float(pillIn_.value(t)));
    size = 0.82f + 0.18f * float(pillIn_.value(t));
    if (barMove_ == BarMove::Fold) r.x = kFoldedPillX, r.w = kFoldedPillW;
  } else if (moving && pillIn_.active(t)) {
    // Not yet: it keeps its old width and fades, gone by the time the edge would cut it.
    if (barMove_ == BarMove::Fold) {
      show = barFade(t, r, 4, false);
    } else {
      show = beforeWave(t, r, 4);
      r.x = kFoldedPillX, r.w = kFoldedPillW;
    }
  } else if (barMove_ == BarMove::Fold) {
    r.x = kFoldedPillX, r.w = kFoldedPillW;
  }
  if (show <= 0.003f) return;
  const bool layer = show < 0.999f;
  dc->SetTransform(around(r.cx(), r.cy(), size));
  if (layer) pushOpacity(dc, show);
  drawPill(r, focus_.kind == Hot::Tab && !moving);
  if (layer) dc->PopLayer();
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

// Its blocks, each with its name and its rows; what is dragged leaves its place empty.
void Library::drawBarBlocks(double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  for (size_t b = 0; b < barBlocks_.size(); b++) {
    const std::wstring key = motionKey(true, barBlocks_[b].id);
    if (carry_ && carry_->key == key) continue;
    const D2D1::Matrix3x2F block = motionOf(key, barBlocks_[b].r, t);
    dc->SetTransform(block);
    if (b < barTitles_.size()) drawBarTitle(b, t);
    for (auto& r : barRows_) {
      if (r.block != int(b)) continue;
      if (r.id.kind == Hot::EditField) {
        // A new album's name, or a new name for one, typed in its row.
        gfx_.draw(gfx_.icon(r.icon, 16, p.muted, false, false), r.r.x + 10, r.r.cy() - 8);
        drawField(edit_.field, dialog_.kind == DialogKind::None, t, false);
        continue;
      }
      if (r.id.kind == Hot::Tab) {
        const std::wstring own = motionKey(false, barId(r.tab));
        if (carry_ && carry_->key == own) continue;
        dc->SetTransform(motionOf(own, r.r, t) * block);
      } else {
        dc->SetTransform(block);
      }
      drawBarRow(r, t);
    }
  }
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

// While the bar unfolds: how much of something shows before the wave comes for it, `room` being
// how far its shadow reaches past `box`.
float Library::beforeWave(double t, const RectF& box, float room) const {
  const float from = kBodyTop - kWaveReach, mark = foldMark(box, room), span = std::min(kWaveFade, mark - from);
  return span > 0 ? clamp01((mark - barFront(t)) / span) : 0.f;
}

// What is dragged: the same row or block on a pane of glass, stretched with its speed.
void Library::drawGhost(double t) {
  if (!carry_ || barHidden_) return;
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const Carry& c = *carry_;
  float sx = c.scaleX, sy = c.scaleY;
  if (c.phase == Carry::Phase::Land) {
    // Landing, it wobbles from the stretch it was let go with.
    const float q = ease(kEaseOut, (t - c.since) / 0.6);
    sx = keyframes(q, {{0.f, sx}, {.28f, 1.1f}, {.52f, .95f}, {.76f, 1.025f}, {1.f, 1.f}});
    sy = keyframes(q, {{0.f, sy}, {.28f, .86f}, {.52f, 1.07f}, {.76f, .97f}, {1.f, 1.f}});
  }
  const float away = float(c.awaySize.value(t)), show = float(c.awayShow.value(t));
  // Its contents are drawn where they are now in the bar, then taken to where it goes.
  RectF at = c.box;
  for (auto& b : barBlocks_)
    if (motionKey(true, b.id) == c.key) at = b.r;
  for (auto& r : barRows_)
    if (r.id.kind == Hot::Tab && motionKey(false, barId(r.tab)) == c.key) at = r.r;
  const D2D1::Matrix3x2F go = D2D1::Matrix3x2F::Scale(sx * away, sy * away, {at.cx(), at.cy()}) *
                              D2D1::Matrix3x2F::Translation(c.box.x + c.drawX - at.x, c.box.y + c.drawY - at.y);
  dc->SetTransform(go);
  const bool layer = show < 0.999f;
  if (layer) pushOpacity(dc, show);
  const float out = c.block ? 4.f : 0.f, radius = c.block ? 9.f : 6.f;
  const RectF pane{at.x - out, at.y - out, at.w + 2 * out, at.h + 2 * out};
  gfx_.draw(gfx_.shadows({pane.w, pane.h, radius}, {{0, 10, 22, -6, p.frameShadow}, {0, 2, 6, 0, p.edge}}), pane.x, pane.y);
  const auto rr = D2D1::RoundedRect(pane.d2d(), radius, radius);
  dc->FillRoundedRectangle(rr, gfx_.solid(p.glassStrong));
  dc->FillRoundedRectangle(rr, gloss(pane).Get());
  dc->FillRectangle(D2D1::RectF(pane.x + radius - 1, pane.y + 1, pane.right() - radius + 1, pane.y + 2), gfx_.solid(p.highlight));
  dc->DrawRoundedRectangle(hairline(pane, radius), gfx_.solid(p.glassBorder), 1);
  for (size_t b = 0; b < barBlocks_.size(); b++) {
    const bool whole = motionKey(true, barBlocks_[b].id) == c.key;
    if (whole && b < barTitles_.size()) drawBarTitle(b, t);
    for (auto& r : barRows_)
      if (r.block == int(b) && (whole || (r.id.kind == Hot::Tab && motionKey(false, barId(r.tab)) == c.key))) drawBarRow(r, t);
  }
  if (layer) dc->PopLayer();
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

// ---------------------------------------------------------------------------------------------
// The section on show

void Library::drawLink(const HotId& id, const char* icon, const std::wstring& label, bool chevron, double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  RectF r;
  for (auto& g : regions_)
    if (g.id == id) r = g.r;
  // Its box overhangs the row; the region was clipped to the content, so place it from its bottom.
  const RectF content = contentRect();
  const float sy = content.y + padTop() - scroll_;
  r.y = sy - 2.5f;
  r.h = 26;
  const bool open = menu_.isOpen() && menu_.owner() == int(id.kind);
  const float h = std::max(open ? 1.f : 0.f, hoverOf(id, t));
  const bool key = keyed(id);
  // .section-link:focus-visible: the accent's tint and a soft glow.
  if (key) {
    keyGlow(r, 6, {{0, 0, 12, 0, withAlpha(p.accent, .3f)}});
    dc->FillRoundedRectangle(D2D1::RoundedRect(r.d2d(), 6, 6), gfx_.solid(p.accentSoft));
  } else if (h > 0) {
    dc->FillRoundedRectangle(D2D1::RoundedRect(r.d2d(), 6, 6), gfx_.solid(withAlpha(p.hover, h)));
  }
  const D2D1_COLOR_F ink = key ? p.accent : mix(p.muted, p.text, steps(h));
  float x = std::round(r.x) + 9;
  if (icon) {
    const Baked b = gfx_.icon(icon, 14, ink, false, false);
    gfx_.draw(b, gfx_.onPixel(b, x), gfx_.onPixel(b, r.cy() - 7));
    x += 14 + 6;
  }
  Baked text = gfx_.label(label, 12, Weight::Semibold, ink);
  gfx_.draw(text, x, std::round(r.cy() - text.h / 2));
  if (chevron) {
    x += text.w + 6;
    Tween& flip = hovers_["chevron" + std::to_string(int(id.kind))];
    flip.go(open ? 180 : 0, 0.35, kSpring);
    const Baked b = gfx_.icon("chevron_down", 14, ink, false, false);
    const float cx = gfx_.onPixel(b, x), cy = gfx_.onPixel(b, r.cy() - 7);
    dc->SetTransform(D2D1::Matrix3x2F::Rotation(float(flip.value(t)), {cx + 7, cy + 7}));
    gfx_.draw(b, cx, cy);
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
  }
}

void Library::drawButton(const RectF& r, const std::wstring& label, bool primary, const HotId& id, double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const float h = hoverOf(id, t);
  const bool down = pressed_ == id && hot_ == id;
  const auto rr = D2D1::RoundedRect(r.d2d(), 6, 6);
  // From the keys: a strong glow, and the secondary one takes the accent's tint.
  const bool key = dialog_.kind != DialogKind::None ? dialogKeyed(id) : keyed(id);
  if (key) keyGlow(r, 6, {{0, 0, 14, 2, withAlpha(p.accent, .45f)}});
  if (primary) {
    gfx_.rectShadow({r.x, r.y + 1, r.w, r.h}, 3, rgba(0, 60, 110, .3f));
    dc->FillRoundedRectangle(rr, gfx_.linear(r, down ? 0.f : 180.f, {{0, p.accentTop}, {1, p.accentBottom}}).Get());
    if (!down)
      dc->FillRoundedRectangle(rr, gfx_.linear(r, 180,
                                               {{0, rgba(255, 255, 255, .45f + .1f * h)},
                                                {.5f, rgba(255, 255, 255, .12f + .08f * h)},
                                                {.5001f, kClear},
                                                {1, kClear}})
                                       .Get());
    dc->FillRectangle(D2D1::RectF(r.x + 5, r.y + 1, r.right() - 5, r.y + 2), gfx_.solid(rgba(255, 255, 255, .55f)));
    dc->DrawRoundedRectangle(hairline(r, 6), gfx_.solid(p.accentEdge), 1);
  } else {
    keyGlow(r, 6, {{0, 1, 3, 0, p.edge}});  // (its glass lets no shadow through)
    dc->FillRoundedRectangle(rr, gfx_.solid(mix(p.glass, p.hover, h)));
    if (key) dc->FillRoundedRectangle(rr, gfx_.solid(p.accentSoft));
    dc->FillRoundedRectangle(rr, gloss(r).Get());
    dc->DrawRoundedRectangle(hairline(r, 6), gfx_.solid(p.glassBorder), 1);
  }
  Baked text = gfx_.label(label, 12, Weight::Semibold, primary ? p.onAccent : p.text);
  gfx_.draw(text, std::round(r.cx() - text.w / 2), std::round(r.cy() - text.h / 2));
}

void Library::drawContent(double t) {
  auto* dc = gfx_.dc();
  const RectF content = contentRect();
  dc->PushAxisAlignedClip(content.d2d(), D2D1_ANTIALIAS_MODE_ALIASED);
  const float sy = content.y + padTop() - scroll_;
  drawSectionTitle(t, content, sy);
  drawSectionLinks(t);
  if (asking_) drawClearQuestion(t, sy);
  drawGrid(t, content);
  if (cards_.empty() && leaving_.empty() && listed_ && !folderListing_) drawEmpty(t);
  drawBanner(t);
  dc->PopAxisAlignedClip();
}

// The section's title, as far as the links on its right leave it room. It glides with the photos
// as the bar gives or takes its room, or grows from its start.
void Library::drawSectionTitle(double t, const RectF& content, float sy) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const std::wstring title = titleOf(selected_);
  const float linksLeft = [&] {
    float l = content.right();
    for (auto& r : regions_)
      if (r.id.kind == Hot::Sort || r.id.kind == Hot::Size || r.id.kind == Hot::Clear || r.id.kind == Hot::AskCancel)
        l = std::min(l, r.r.x);
    return l;
  }();
  Baked head = gfx_.label(title, 16, Weight::Semibold, p.text, std::max(40.f, linksLeft - 12 - (content.x + padLeft())));
  const float headSize = float(headSize_.value(t));
  dc->SetTransform(D2D1::Matrix3x2F::Scale(headSize, headSize, {content.x + padLeft(), sy + 10.5f}) *
                   D2D1::Matrix3x2F::Translation(float(headX_.value(t)), 0));
  gfx_.draw(head, content.x + padLeft(), std::round(sy + 10.5f - head.h / 2), float(headShow_.value(t)));
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

void Library::drawSectionLinks(double t) {
  for (auto& r : regions_) {
    if (r.id.kind == Hot::Size) {
      drawLink(r.id, "layout_grid", bySize(store().thumbs, say::smallSize(), say::mediumSize(), say::largeSize()), true, t);
    } else if (r.id.kind == Hot::Sort) {
      const std::wstring o = orderOf(selected_);
      drawLink(r.id, "arrow_down_up", orderName(o), true, t);
    } else if (r.id.kind == Hot::Clear) {
      drawLink(r.id, nullptr, say::clearHistory(), false, t);
    }
  }
}

// "¿Vaciar Recientes?" drops in from its right end, in place of "Borrar historial".
void Library::drawClearQuestion(double t, float sy) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  RectF cancel, clear;
  for (auto& r : regions_) {
    if (r.id.kind == Hot::AskCancel) cancel = r.r;
    if (r.id.kind == Hot::AskClear) clear = r.r;
  }
  cancel.y = clear.y = sy - 3.5f;
  cancel.h = clear.h = 28;
  const float a = float(askIn_.value(t));
  const float k = 0.9f + 0.1f * a;
  dc->SetTransform(around(clear.right(), cancel.cy(), k, 0, -6 * (1 - std::min(1.f, a))));
  pushOpacity(dc, clamp01(a));
  Baked q = gfx_.label(say::emptyRecentAsk(), 12, Weight::Regular, p.muted);
  gfx_.draw(q, cancel.x - 8 - 4 - q.w, std::round(cancel.cy() - q.h / 2));
  drawButton(cancel, say::cancel(), false, {Hot::AskCancel}, t);
  drawButton(clear, say::clear(), true, {Hot::AskClear}, t);
  dc->PopLayer();
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

// The cards near the view, and those popping away. Another tab rises whole, 16 px and fading in.
void Library::drawGrid(double t, const RectF& content) {
  auto* dc = gfx_.dc();
  const float swapO = gCalm ? 1.f : float(std::fmin(1.0, std::fmax(0.0, (t - swapStart_) / 0.3)));
  const float ox = content.x + padLeft(), oy = gridOffset(t);
  if (swapO < 1) pushOpacity(dc, swapO);
  for (auto& c : leaving_)
    if (nearView(c, content, oy)) drawCard(c, t, ox, oy);
  for (auto& c : cards_)
    if (nearView(c, content, oy)) drawCard(c, t, ox, oy);
  if (swapO < 1) dc->PopLayer();
}

// Where the grid starts, in whole pixels, so a card lies on them the same way wherever it is scrolled.
float Library::gridOffset(double t) const {
  // Another tab rises whole, 16 px.
  const float swap = gCalm ? 1.f : ease(kSpring, (t - swapStart_) / 0.3);
  const float s = gfx_.scale();
  return std::round((gridTop_ - scroll_ + 16 * (1 - swap)) * s) / s;
}

// Most cards stand still while the mouse goes over one: each is drawn once, as it is at rest, and
// then only copied (shadows and a photo scaled well are slow to draw by the dozen). A few per frame.
void Library::bakeCards(double t) {
  const RectF content = contentRect();
  const float s = gfx_.scale(), ox = content.x + padLeft(), oy = gridOffset(t), pad = std::ceil(kCardShadowReach * s) / s;
  int left = kBakesPerFrame;
  for (auto& c : cards_) {
    if (!nearView(c, content, oy)) {
      c.rest = {};
      c.restOf.Reset();
      continue;
    }
    ThumbImage* img = thumbOf(c.file);
    if (!img || !img->bmp) continue;
    IUnknown* of = img->bmp.Get();
    // Where it falls within a whole pixel, which the copy keeps.
    const float px = (ox + c.x) * s, py = (oy + c.y) * s;
    const float fx = std::max(0.f, px - std::floor(px + .01f)) / s, fy = std::max(0.f, py - std::floor(py + .01f)) / s;
    const std::array<float, 6> key = restKeyOf(c, *img, fx, fy);
    if (c.restOf.Get() == of && c.restKey == key) continue;
    if (!left--) {
      bakeMore_ = true;  // (the rest on the next frames)
      return;
    }
    c.rest = gfx_.bake(c.w + 1, c.h + 1, pad, [&](ID2D1DeviceContext5*) {
      CardLook look;
      look.chosen = c.chosen != 0;
      drawCardBody(c, {fx, fy, c.w, c.h}, img, look, t);
    });
    c.restOf = of;
    c.restKey = key;
  }
}

// What drawCardBody draws a card at rest from, besides its thumbnail (`restOf`): its size and where
// it falls within a pixel (in 64ths), the scale, the theme, the name and the format Ajustes shows,
// its mark, and a video's duration. Whatever else drawCardBody reads is the same for every card at
// rest (CardLook's defaults) or belongs to the card's file.
std::array<float, 6> Library::restKeyOf(const Card& c, const ThumbImage& img, float fx, float fy) const {
  const float s = gfx_.scale();
  return {c.w, c.h, std::round(fx * 64), std::round(fy * 64),
          s + (settings_.dark ? 100 : 0) + (settings_.showNames ? 200 : 0) + (settings_.hideFormat ? 400 : 0) + (c.chosen ? 800 : 0),
          float(img.duration)};
}

// Where a card is in its entrance (rising from 60 px below, fading in, both on the spring), its
// glide, catching the photo back from the viewer and the keys' nudge; none before it starts to rise.
std::optional<Library::CardMotion> Library::cardMotion(const Card& c, double t) const {
  CardMotion m;
  if (!c.risen) {
    const double q = (t - c.joined - c.delay) / kRiseTime;
    if (q <= 0) return std::nullopt;
    const float e = ease(kSpring, q);
    m.dy += 60 * (1 - e);
    m.opacity = std::min(1.f, e);
  }
  m.dx += float(c.gx.value(t));
  m.scale *= float(c.pop.value(t));
  m.opacity *= float(c.fade.value(t));
  // The card catching the photo back from the viewer: 94 % to its size on the spring.
  if (t - catchAt_ < 0.42 && samePath(c.file.path, catchPath_))
    m.scale *= 0.94f + 0.06f * ease(kSpring, (t - catchAt_) / 0.42);
  if (c.file.path == nudgePath_ && t - nudgeAt_ < 0.26) {
    // The keys' nudge toward nothing: there and back, the spring over the whole of it.
    const float q = ease(kSpring, (t - nudgeAt_) / 0.26);
    const float k = q < .5f ? 2 * q : 2 * (1 - q);
    m.dx += nudgeX_ * k;
    m.dy += nudgeY_ * k;
  }
  return m;
}

void Library::drawCard(Card& c, double t, float ox, float oy) {
  auto* dc = gfx_.dc();
  const int index = int(&c - cards_.data());
  const bool listed = index >= 0 && index < int(cards_.size());
  const RectF r{ox + c.x, oy + c.y, c.w, c.h};
  const std::optional<CardMotion> motion = cardMotion(c, t);
  if (!motion) return;
  float opacity = motion->opacity, dy = motion->dy, scale = motion->scale;
  const float dx = motion->dx;

  // The keys standing on it lift it as the mouse does (while they lead, the mouse lifts none);
  // picked, it glows and its buttons come out.
  const bool keyedHere = listed && !keyPath_.empty() && c.file.path == keyPath_ &&
                         (focus_.kind == Hot::Card || focus_.kind == Hot::CardAction);
  const bool picked = keyedHere && keyMode_ != KeyMode::On;
  const bool mouseOn = listed && hoverCard_ == index && !scrollDrag_ && !keysLead_;
  const bool hovered = mouseOn || keyedHere;
  const bool pressed = listed && pressed_.kind == Hot::Card && pressed_.a == index && hot_ == pressed_;
  c.hover.go(hovered ? 1 : 0, 0.4, kSpring);
  c.press.go(pressed ? 1 : 0, 0.4, kSpring);
  c.shadow.go(hovered ? 1 : 0, 0.3, kCssEase);
  c.actions.go((mouseOn || picked) && !menu_.isOpen() ? 1 : 0, 0.35, kSpring);  // not under an open menu
  const float lift = float(c.hover.value(t)), press = float(c.press.value(t));
  dy += -6 * lift + 4 * press;
  scale *= 1 + 0.03f * lift - 0.05f * press;
  if (c.leaving) {
    // It swells to 108 % and shrinks to nothing.
    static const Bezier kAccelerate{0.4, 0, 1, 1};
    const float q = ease(kAccelerate, c.leave.progress(t));
    scale *= keyframes(q, {{0.f, 1.f}, {.35f, 1.08f}, {1.f, 0.f}});
    opacity *= keyframes(q, {{0.f, 1.f}, {.35f, 1.f}, {1.f, 0.f}});
  }
  if (opacity <= 0 || scale <= 0.001f) return;
  dc->SetTransform(around(r.cx(), r.cy(), scale, dx, dy));
  const bool layer = opacity < 0.999f;
  if (layer)
    dc->PushLayer(D2D1::LayerParameters1(D2D1::RectF(r.x - kCardLayerMargin, r.y - kCardLayerMargin,
                                                     r.right() + kCardLayerMargin, r.bottom() + kCardLayerMargin),
                                         nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), opacity),
                  nullptr);

  // Its photo is out in the viewer: only the glass shows. Let go on its way in, the photo shows
  // again, fading in.
  CardLook look{lift, float(c.shadow.value(t))};
  look.hovered = hovered;
  look.picked = picked;
  look.chosen = c.chosen != 0 && !c.leaving;
  look.out = !outPath_.empty() && samePath(c.file.path, outPath_);
  if (t - backAt_ < 0.22 && samePath(c.file.path, backPath_)) look.back = ease(kEase, (t - backAt_) / 0.22);
  ThumbImage* img = look.out ? nullptr : thumbOf(c.file);
  const bool still = scale == 1 && !hovered && !picked && look.back == 1 && look.shadow == 0 && c.orb.value(t) == 0 && !clipOn(c);
  if (still && c.rest && img && img->bmp && img->bmp.Get() == c.restOf.Get()) {
    const float s = gfx_.scale();
    gfx_.draw(c.rest, std::floor(r.x * s + .01f) / s, std::floor(r.y * s + .01f) / s);
  } else {
    drawCardBody(c, r, img, look, t);
  }
  drawCardButtons(c, r, keyedHere, t);
  if (layer) dc->PopLayer();
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

// Its buttons pop in one after another (the heart stays on a favorite) and leave together.
void Library::drawCardButtons(Card& c, const RectF& r, bool keyedHere, double t) {
  auto* dc = gfx_.dc();
  const int index = int(&c - cards_.data());
  const bool listed = index >= 0 && index < int(cards_.size());
  const bool favorite = store().favorite(c.file.path);
  const int count = cardButtons();
  for (int b = 0; b < count; b++) {
    const bool kept = b == 0 && favorite;
    float shown = kept ? 1.f : float(c.actions.value(c.actions.to > 0.5 ? t - b * 0.045 : t));
    if (c.leaving) shown = kept ? 1.f : 0.f;
    if (shown <= 0.01f) continue;
    const float alpha = kept ? 1.f : clamp01(float(c.actions.value(t)) * 2);
    const RectF br = cardButton(r, b);
    const HotId id{Hot::CardAction, index, b};
    const float hv = listed ? hoverOf(id, t, 0.35) : 0;
    const bool down = listed && pressed_ == id && hot_ == id;
    // The button the keys are on grows to 115 % and glows (--key-glow-bubble).
    const bool choosing = keyedHere && keyMode_ == KeyMode::Button && focus_.b == b;
    float k = (0.4f + 0.6f * shown) * (1 + 0.12f * hv) * (down ? 0.9f / (1 + 0.12f * hv) : 1.f);
    if (choosing) k *= 1.15f;
    if (b == 0) {
      // heart-pop: 1.5 at 30 %, 0.85 at 55 %, then 1.
      const float q = float(c.heart.value(t));
      if (c.heart.active(t)) k *= keyframes(ease(kSpring, q), {{0.f, 1.f}, {.3f, 1.5f}, {.55f, .85f}, {1.f, 1.f}});
    }
    D2D1::Matrix3x2F world;
    dc->GetTransform(&world);
    dc->SetTransform(around(br.cx(), br.cy(), k) * world);
    drawCardBubble(br, {b, favorite, choosing, hv, alpha});
    // A ring spreads from the heart as it turns on.
    if (b == 0 && t - c.ring < 0.55) {
      const float q = float((t - c.ring) / 0.55);
      const float rk = 0.8f + 0.9f * ease(kEase, q);
      dc->DrawEllipse(D2D1::Ellipse({br.cx(), br.cy()}, 17 * rk, 17 * rk), gfx_.solid(withAlpha(kHeart, .8f * (1 - q))), 2);
    }
    dc->SetTransform(world);
  }
}

// One of a card's buttons: a glossy bubble with its icon (the heart filled on a favorite), at
// `alpha` as it pops in.
void Library::drawCardBubble(const RectF& br, const CardBubble& bubble) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const Shape s{34, 34, 17};
  Baked shadows = gfx_.shadows(s, {{0, 6, 18, 0, p.bubbleDrop},
                                   {0, 1, 1, 0, p.bubbleInset1, true},
                                   {0, -6, 10, -8, p.bubbleInset2, true}});
  const auto circle = D2D1::Ellipse({br.cx(), br.cy()}, 17, 17);
  if (bubble.alpha < 1) pushOpacity(dc, bubble.alpha);
  if (bubble.choosing) keyGlow(br, 17, {{0, 0, 16, 4, withAlpha(p.accent, .6f)}});
  dc->FillEllipse(circle, gfx_.linear(br, 160, {{0, p.bubbleA}, {1, p.bubbleB}}).Get());
  gfx_.draw(shadows, br.x, br.y);
  dc->FillEllipse(D2D1::Ellipse({br.x + 34 * .42f, br.y + 34 * .21f}, 34 * .2f, 34 * .11f),
                  gfx_.linear({br.x, br.y + 3.4f, 34, 7.5f}, 180, {{0, p.bubbleShine}, {1, kClear}}).Get());
  dc->DrawEllipse(D2D1::Ellipse({br.cx(), br.cy()}, 16.5f, 16.5f), gfx_.solid(p.bubbleBorder), 1);
  const bool heart = bubble.which == 0, filled = heart && bubble.favorite;
  const D2D1_COLOR_F ink = filled ? kHeart : bubble.choosing ? p.accent : mix(p.text, p.accent, steps(bubble.hover));
  const char* icon = heart ? "heart" : bubble.which == 1 ? "folder_open" : "x";
  const float size = bubble.which == 2 ? 14.f : 15.f;
  gfx_.draw(gfx_.icon(icon, size, ink, filled, false), br.cx() - size / 2, br.cy() - size / 2);
  if (bubble.alpha < 1) dc->PopLayer();
}

// What the buttons lie on: the shadow, the glass, the photo and its labels. A card at rest is drawn
// once and copied (bakeCards): whatever this reads then must be in restKeyOf.
void Library::drawCardBody(Card& c, const RectF& r, ThumbImage* img, const CardLook& look, double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  // Its shadow, deeper while it lifts.
  drawGlassShadow(r);
  if (look.shadow > 0) gfx_.rectShadow({r.x, r.y + 16, r.w, r.h}, 32, p.edge, look.shadow);
  // --key-glow-photo, while it is picked.
  if (look.picked) keyGlow(r, 10, {{0, 0, 22, 5, withAlpha(p.accent, .6f)}, {0, 12, 26, -10, withAlpha(p.accent, .75f)}});

  // The glass while it loads, then the photo covering the card.
  const auto rr = D2D1::RoundedRect(r.d2d(), 10, 10);
  dc->FillRoundedRectangle(rr, gfx_.solid(p.glassLight));
  dc->FillRoundedRectangle(rr, gfx_.linear({r.x, r.y, r.w, 90}, 180, {{0, rgba(255, 255, 255, p.sheen)}, {1, kClear}}).Get());
  if (look.back < 1) pushOpacity(dc, look.back);
  if (!look.out) drawCardPhoto(r, img, t);
  if (!look.out && clipOn(c)) drawClip(r);

  // Marked along with others: the accent around it and a check in its corner, which the name makes
  // room for. Its name along the top and its format at the bottom left, as Ajustes has them.
  if (look.chosen) drawCardMark(r);
  if (!look.out && settings_.showNames) {
    const float mark = look.chosen ? 30.f : 0.f;
    Baked name = gfx_.label(c.file.name, 11, Weight::Semibold, rgba(255, 255, 255), r.w - 16 - 14 - mark);
    drawCardTag({r.x + 8 + mark, r.y + 8 + (mark ? 1.5f : 0), name.w + 14, 21}, name, name.h);
  }
  if (!look.out && !settings_.hideFormat) {
    Baked tag = gfx_.label(formatTag(c.file.ext), 11, Weight::Semibold, rgba(255, 255, 255));
    drawCardTag({r.x + 8, r.bottom() - 8 - 18, tag.w + 14, 18}, tag, tag.h);
  }
  if (!look.out && isVideo(c.file.ext)) {
    drawVideoTime(r, img);
    drawPlayOrb(c, r, look, t);
  }
  if (look.back < 1) dc->PopLayer();
}

// The photo covering the card, or what stands in for it: its icon when it has none, or a shimmer
// sweeping across while it loads.
void Library::drawCardPhoto(const RectF& r, ThumbImage* img, double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const auto rr = D2D1::RoundedRect(r.d2d(), 10, 10);
  if (img && img->bmp) {
    if (!img->brush) {
      dc->CreateBitmapBrush(img->bmp.Get(),
                            D2D1::BitmapBrushProperties1(D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP,
                                                         D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC),
                            &img->brush);
    }
    const float k = std::max(r.w / img->w, r.h / img->h);
    img->brush->SetTransform(D2D1::Matrix3x2F::Scale(k, k) *
                             D2D1::Matrix3x2F::Translation(r.cx() - img->w * k / 2, r.cy() - img->h * k / 2));
    dc->FillRoundedRectangle(rr, img->brush.Get());
  } else if (img && img->failed) {
    Baked icon = gfx_.icon("image_off", 24, p.muted, false, false);
    Baked text = gfx_.label(say::noPreview(), 10, Weight::Regular, p.muted);
    const float top = r.cy() - (24 + 10 + text.h) / 2;
    gfx_.draw(icon, r.cx() - 12, top);
    gfx_.draw(text, std::round(r.cx() - text.w / 2), top + 34);
  } else {
    const float phase = gCalm ? 0.5f : float(std::fmod(t, 1.6) / 1.6);  // (still, with Animaciones off)
    const float band = r.w * 2;
    for (int i = 0; i < 2; i++) {
      const float x0 = r.x - band + band * phase + band * i - band * 0.5f;
      const RectF b{x0, r.y, band, r.h};
      dc->FillRoundedRectangle(rr, gfx_.linear(b, 110, {{.2f, kClear}, {.4f, p.hover}, {.6f, kClear}}).Get());
    }
  }
}

// A marked card's ring in the accent, and the check in its top left corner.
void Library::drawCardMark(const RectF& r) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.x + 1.5f, r.y + 1.5f, r.right() - 1.5f, r.bottom() - 1.5f), 8.5f, 8.5f),
                           gfx_.solid(p.accent), 3);
  dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.x + 3.5f, r.y + 3.5f, r.right() - 3.5f, r.bottom() - 3.5f), 6.5f, 6.5f),
                           gfx_.solid(rgba(255, 255, 255, .8f)), 1);
  const RectF b{r.x + 9, r.y + 9, 24, 24};
  gfx_.draw(gfx_.shadows({24, 24, 12}, {{0, 2, 6, 0, rgba(0, 0, 0, .35f)}}), b.x, b.y);
  dc->FillEllipse(D2D1::Ellipse({b.cx(), b.cy()}, 12, 12), gfx_.linear(b, 180, {{0, p.accentTop}, {1, p.accentBottom}}).Get());
  dc->DrawEllipse(D2D1::Ellipse({b.cx(), b.cy()}, 11.25f, 11.25f), gfx_.solid(rgba(255, 255, 255, .9f)), 1.5f);
  gfx_.draw(gfx_.icon("check", 14, p.onAccent, false, false), b.cx() - 7, b.cy() - 7);
}

// A dark label on the photo (.thumb-name, .thumb-format, .thumb-time): `content`, `height` high, 7 px
// in from its left.
void Library::drawCardTag(const RectF& box, const Baked& content, float height) {
  gfx_.dc()->FillRoundedRectangle(D2D1::RoundedRect(box.d2d(), 6, 6), gfx_.solid(kTagFill));
  gfx_.draw(content, box.x + 7, std::round(box.cy() - height / 2));
}

// How long a video is, at the bottom right (a play sign until that is known: .thumb-time).
void Library::drawVideoTime(const RectF& r, const ThumbImage* img) {
  const bool known = img && img->duration > 0;
  const Baked time = known ? gfx_.label(formatTime(img->duration), 11, Weight::Semibold, rgba(255, 255, 255), 0, true)
                           : gfx_.icon("play", 10, rgba(255, 255, 255), true, false);
  const float w = known ? time.w : 10;
  drawCardTag({r.right() - 8 - w - 14, r.bottom() - 8 - 18, w + 14, 18}, time, known ? time.h : 10);
}

// The orb that comes out while a video's card lifts (.thumb-play), none over one that plays.
void Library::drawPlayOrb(Card& c, const RectF& r, const CardLook& look, double t) {
  auto* dc = gfx_.dc();
  c.orb.go(look.hovered && !(clipOn(c) && clip_.playing) ? 1 : 0, 0.2, kCssEase);
  const float shown = float(c.orb.value(t));
  if (shown <= 0.003f) return;
  D2D1::Matrix3x2F world;
  dc->GetTransform(&world);
  dc->SetTransform(around(r.cx(), r.cy(), 0.5f + 0.5f * look.lift) * world);
  const RectF o{r.cx() - 26, r.cy() - 26, 52, 52};
  const auto circle = D2D1::Ellipse({o.cx(), o.cy()}, 26, 26);
  gfx_.draw(gfx_.shadows({52, 52, 26}, {{0, 4, 14, 0, rgba(0, 0, 0, .35f)}}), o.x, o.y, shown);
  dc->FillEllipse(circle, gfx_.solid(rgba(0, 0, 0, .3f * shown)));
  dc->FillEllipse(circle, gfx_.linear(o, 180, {{0, rgba(255, 255, 255, .4f)}, {.5f, rgba(255, 255, 255, .06f)}, {.5001f, kClear}, {1, kClear}}, shown).Get());
  dc->DrawEllipse(D2D1::Ellipse({o.cx(), o.cy()}, 25.5f, 25.5f), gfx_.solid(rgba(255, 255, 255, .7f * shown)), 1);
  gfx_.draw(gfx_.icon("play", 20, rgba(255, 255, 255), true, true), o.cx() - 10 + 1.5f, o.cy() - 10, shown);
  dc->SetTransform(world);
}

void Library::drawEmpty(double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const RectF content = contentRect();
  std::wstring text;
  switch (selected_.kind) {
    case TabKind::Recent: text = emptyRecents_(); break;
    case TabKind::Favorites: text = say::emptyFavorites(); break;
    case TabKind::Album: text = say::emptyAlbum(); break;
    case TabKind::Folder: text = folderOutOfReach(selected_.id) ? say::folderOutOfReach() : say::emptyFolder(); break;
  }
  // The creator's outline pressed into the sky: its lines a shade darker, a thin shadow on their top
  // edge and a highlight on the bottom one.
  char key[48];
  sprintf_s(key, "%d %.2f", settings_.dark, gfx_.scale());
  if (avatarKey_ != key) {
    avatarKey_ = key;
    ID2D1Bitmap1* mask = asset(kAssetCreatorOutline);
    const float w = 150, h = 150 * 536.f / 600.f;
    auto paint = [&](ID2D1DeviceContext5* d, ID2D1Bitmap1* m, D2D1_COLOR_F color, float y) {
      d->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
      d->FillOpacityMask(m, gfx_.solid(color), D2D1::RectF(0, y, w, h + y));
      d->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    };
    Baked lit = gfx_.bake(w, h, 2, [&](ID2D1DeviceContext5* d) {
      if (!mask) return;
      paint(d, mask, p.debossLight, 1);
      paint(d, mask, p.debossFill, 0);
    });
    avatar_ = gfx_.bake(w, h, 2, [&](ID2D1DeviceContext5* d) {
      if (!lit) return;
      d->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
      d->FillOpacityMask(lit.bmp.Get(), gfx_.solid(p.debossShade),
                         D2D1::RectF(-lit.pad, -lit.pad - 1, -lit.pad + lit.bw, -lit.pad + lit.bh - 1));
      d->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
      d->DrawBitmap(lit.bmp.Get(), D2D1::RectF(-lit.pad, -lit.pad, -lit.pad + lit.bw, -lit.pad + lit.bh));
    });
  }
  Baked words = gfx_.text(text, 13, Weight::Regular, p.muted, false, false, 440, DWRITE_TEXT_ALIGNMENT_CENTER, 20.8f);
  const float top = content.y + titleEnd() - scroll_;
  const float room = std::max(content.h * 0.6f, avatar_.h + 18 + words.h);
  const float y0 = top + (room - (avatar_.h + 18 + words.h)) / 2;
  const float cx = content.x + padLeft() + (content.w - padLeft() - padRight()) / 2 + float(emptyX_.value(t));  // gliding with the bar
  // card-in: up 14 px from 94 %, fading in, on the spring.
  const float q = float(emptyIn_.value(t));
  const float k = 0.94f + 0.06f * q;
  const float o = clamp01(float(emptyIn_.progress(t)) * 1.6f);
  dc->SetTransform(around(cx, y0 + avatar_.h / 2, k, 0, 14 * (1 - q)));
  gfx_.draw(avatar_, cx - avatar_.w / 2, y0, emptyIn_.active(t) ? o : 1);
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
  gfx_.draw(words, cx - words.w / 2, y0 + avatar_.h + 18);
}

void Library::drawScrollbar(double t) {
  if (!overflow_) return;
  const float seen = float(scrollSeen_.value(t));
  if (seen <= 0.003f) return;
  for (auto& r : regions_) {
    if (r.id.kind != Hot::ScrollThumb) continue;
    drawCapsule(r.r, seen);
  }
}

// The scroll bar: a glossy capsule in the accent, with no track.
void Library::drawCapsule(const RectF& lane, float opacity) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const RectF b{lane.x + 3, lane.y + 3, 8, lane.h - 6};
  const auto rr = D2D1::RoundedRect(b.d2d(), 5, 5);
  dc->FillRoundedRectangle(rr, gfx_.linear(b, 90, {{0, p.accentTop}, {1, p.accentBottom}}, opacity).Get());
  dc->FillRoundedRectangle(rr, gfx_.linear(b, 90, {{0, rgba(255, 255, 255, .65f)}, {.6f, rgba(255, 255, 255, .1f)}, {1, rgba(255, 255, 255, .1f)}}, opacity).Get());
  dc->DrawRoundedRectangle(hairline(b, 5), gfx_.solid(rgba(255, 255, 255, .45f * opacity)), 1);
}

void Library::drawMenu(double t) {
  if (!menu_.isOpen()) return;
  const Pal& p = pal(settings_.dark);
  MenuLook look;
  look.text = p.text;
  look.icon = p.muted;
  look.hover = p.hover;
  look.line = p.edge;
  look.keyFill = p.accentSoft;
  look.keyText = p.accent;
  look.capsule = [this](const RectF& lane) { drawCapsule(lane); };
  // .context-menu: the sheen over the strong glass, a highlight and the shadow.
  look.background = [this, &p](const RectF& r, float o) {
    auto* dc = gfx_.dc();
    pushOpacity(dc, o);
    drawGlassShadow(r);
    const auto rr = D2D1::RoundedRect(r.d2d(), 12, 12);
    dc->FillRoundedRectangle(rr, gfx_.solid(withAlpha(p.glassStrong, kDenseGlass)));
    dc->FillRoundedRectangle(rr, gfx_.linear({r.x, r.y, r.w, 90}, 180, {{0, rgba(255, 255, 255, p.sheen)}, {1, kClear}}).Get());
    dc->FillRectangle(D2D1::RectF(r.x + 8, r.y + 1, r.right() - 8, r.y + 2), gfx_.solid(p.highlight));
    dc->DrawRoundedRectangle(hairline(r, 12), gfx_.solid(p.glassBorder), 1);
    dc->PopLayer();
  };
  const bool hot = hot_.kind == Hot::MenuItem, down = pressed_.kind == Hot::MenuItem;
  menu_.draw(gfx_, look, t, hot ? hot_.a : -1, hot ? hot_.b : -1, down ? pressed_.a : -1, down ? pressed_.b : -1);
}

void Library::drawField(TextField& f, bool focused, double t, bool invalid) {
  const Pal& p = pal(settings_.dark);
  ::drawField(gfx_, f, {p.glass, p.edge, p.accent, withAlpha(p.accent, .3f), p.text, p.accentSoft, dangerInk(settings_.dark)},
              focused, t, invalid, settings_.calm);
}

// The error banner over the photos (`.error-banner`): the danger's tint, its text and a close
// button, staying at the top while the photos scroll under it.
void Library::drawBanner(double t) {
  if (bannerH_ <= 0) return;
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const RectF b = bannerRect();
  const D2D1_COLOR_F danger = dangerInk(settings_.dark);
  const D2D1_COLOR_F soft = settings_.dark ? rgba(120, 40, 20, .35f) : rgba(255, 214, 196, .6f);
  const auto rr = D2D1::RoundedRect(b.d2d(), 8, 8);
  // backdrop-filter: blur(16px) over the photos: the sky's own glass stands in for it.
  dc->FillRoundedRectangle(rr, gfx_.solid(withAlpha(p.glassStrong, .9f)));
  dc->FillRoundedRectangle(rr, gfx_.solid(soft));
  dc->DrawRoundedRectangle(hairline(b, 8), gfx_.solid(p.edge), 1);
  const float textW = b.w - 2 - 28 - 16 - 16;
  Baked text = gfx_.text(error_, 12, Weight::Regular, danger, false, false, std::max(40.f, textW),
                         DWRITE_TEXT_ALIGNMENT_LEADING, 19.2f);
  gfx_.draw(text, b.x + 1 + 14, std::round(b.cy() - text.h / 2));
  const HotId id{Hot::BannerClose};
  const float h = hoverOf(id, t);
  const RectF x{b.right() - 1 - 14 - 16, b.cy() - 8, 16, 16};
  const bool key = keyed(id);
  if (key) {
    keyGlow(x, 6, {{0, 0, 12, 0, withAlpha(p.accent, .3f)}});
    dc->FillRoundedRectangle(D2D1::RoundedRect(x.d2d(), 6, 6), gfx_.solid(p.accentSoft));
  } else if (h > 0) {
    dc->FillRoundedRectangle(D2D1::RoundedRect(x.d2d(), 6, 6), gfx_.solid(withAlpha(p.hover, h * .6f)));
  }
  gfx_.draw(gfx_.icon("x", 16, key ? p.accent : danger, false, false), x.x, x.y);
}

// A short notice at the bottom (`.toast`): the check and its text on glass.
void Library::drawToast(double t) {
  if (!toastShown_ || toast_.empty()) return;
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  Baked text = gfx_.label(toast_, 12, Weight::Regular, p.text, W * .8f - 2 - 36 - 26);
  const float w = std::ceil(2 + 18 + 16 + 10 + text.w + 18), h = std::ceil(2 + 11 + std::max(16.f, text.h) + 11);
  const RectF r{std::round((W - w) / 2), H - 105 - h, w, h};
  drawGlassShadow(r);
  const auto rr = D2D1::RoundedRect(r.d2d(), 8, 8);
  dc->FillRoundedRectangle(rr, gfx_.solid(withAlpha(p.glassStrong, kDenseGlass)));
  dc->FillRoundedRectangle(rr, gloss(r).Get());
  dc->DrawRoundedRectangle(hairline(r, 8), gfx_.solid(p.glassBorder), 1);
  if (toastBusy_) drawSpinner({r.x + 1 + 18 + 8, r.cy()}, t);
  else gfx_.draw(gfx_.icon("check", 16, p.text, false, false), r.x + 1 + 18, r.cy() - 8);
  gfx_.draw(text, r.x + 1 + 18 + 16 + 10, std::round(r.cy() - text.h / 2));
}

// .spinner, 14 px: a ring in the accent's tint with its top quarter in the accent. It turns once
// every 0.8 s (spin), and stands still with reduced motion.
void Library::drawSpinner(D2D1_POINT_2F c, double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  dc->DrawEllipse(D2D1::Ellipse(c, 6, 6), gfx_.solid(p.accentSoft), 2);
  ComPtr<ID2D1PathGeometry> arc;
  gfx_.factory()->CreatePathGeometry(&arc);
  ComPtr<ID2D1GeometrySink> sink;
  arc->Open(&sink);
  sink->BeginFigure({c.x - 4.24f, c.y - 4.24f}, D2D1_FIGURE_BEGIN_HOLLOW);
  sink->AddArc(D2D1::ArcSegment({c.x + 4.24f, c.y - 4.24f}, D2D1::SizeF(6, 6), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE,
                                D2D1_ARC_SIZE_SMALL));
  sink->EndFigure(D2D1_FIGURE_END_OPEN);
  sink->Close();
  const float turn = gCalm ? 0.f : float(std::fmod(t / 0.8, 1.0) * 360);
  D2D1_MATRIX_3X2_F was;
  dc->GetTransform(&was);
  dc->SetTransform(D2D1::Matrix3x2F::Rotation(turn, c) * was);
  dc->DrawGeometry(arc.Get(), gfx_.solid(p.accent), 2);
  dc->SetTransform(was);
}

// The shadow of a card of glass (a menu, a notice, a dialog, a photo): a close one and a soft one.
void Library::drawGlassShadow(const RectF& r) {
  const Pal& p = pal(settings_.dark);
  gfx_.rectShadow({r.x, r.y + 1, r.w, r.h}, 2, p.shadow1);
  gfx_.rectShadow({r.x, r.y + 6, r.w, r.h}, 18, p.shadow2);
}

// A dialog (`.modal`): the library blurs and darkens behind it, and the card pops in on the spring
// (modal-in: from 92 % and 10 px lower).
void Library::drawDialog(double t) {
  if (dialog_.kind == DialogKind::None) return;
  layoutDialog();
  // The backdrop fades in over 0.2 s.
  drawDialogBackdrop(gCalm ? 1.f : float(std::min(1.0, std::max(0.0, (t - dialog_.in.start) / 0.2))));
  if (dialog_.kind == DialogKind::Settings) {
    drawSettings(t);
    return;
  }
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const RectF& r = dialog_.r;
  const float e = float(dialog_.in.value(t));
  const float k = 0.92f + 0.08f * e;
  const float o = clamp01(float(dialog_.in.progress(t)) * 2.2f);
  dc->SetTransform(around(r.cx(), r.cy(), k, 0, 10 * (1 - e)));
  pushOpacity(dc, o);
  drawGlassShadow(r);
  const auto rr = D2D1::RoundedRect(r.d2d(), kDialogRadius, kDialogRadius);
  dc->FillRoundedRectangle(rr, gfx_.backdrop());
  dc->FillRoundedRectangle(rr, gfx_.solid(p.glassStrong));
  dc->FillRoundedRectangle(rr, gfx_.linear({r.x, r.y, r.w, 90}, 180, {{0, rgba(255, 255, 255, p.sheen)}, {1, kClear}}).Get());
  dc->DrawRoundedRectangle(hairline(r, kDialogRadius), gfx_.solid(p.glassBorder), 1);
  if (dialog_.kind == DialogKind::Help) drawHelpDialog(t);
  else drawFormDialog(t);
  dc->PopLayer();
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

// The library blurred by 6 px under a dark tint, both at `fade`.
void Library::drawDialogBackdrop(float fade) {
  auto* dc = gfx_.dc();
  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  ID2D1BitmapBrush1* blurred = gfx_.backdrop();
  blurred->SetOpacity(fade);
  dc->FillRectangle(D2D1::RectF(0, 0, W, H), blurred);
  blurred->SetOpacity(1);
  dc->FillRectangle(D2D1::RectF(0, 0, W, H), gfx_.solid(withAlpha(kDialogTint, fade)));
}

// A dialog's close button: from the keys it tints, glows and grows like the header's.
void Library::drawDialogClose(const RectF& close, double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const HotId id{Hot::DialogClose};
  const bool key = dialogKeyed(id);
  const float h = hoverOf(id, t);
  D2D1::Matrix3x2F world;
  dc->GetTransform(&world);
  if (key) dc->SetTransform(D2D1::Matrix3x2F::Scale(1.08f, 1.08f, {close.cx(), close.cy()}) * world);
  drawButtonTint(close, key, h);
  gfx_.draw(gfx_.icon("x", 20, key ? p.accent : mix(p.muted, p.text, h), false, false), close.cx() - 10, close.cy() - 10);
  dc->SetTransform(world);
}

// Atajos de teclado scrolls inside its glass, close button and all, with Chrono's own scroll bar.
void Library::drawHelpDialog(double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const RectF& r = dialog_.r;
  dc->PushAxisAlignedClip(r.d2d(), D2D1_ANTIALIAS_MODE_ALIASED);
  drawHelp(r.x + kDialogPad, r.y + kDialogPad - dialog_.scroll, r.w - 2 * kDialogPad);
  drawDialogClose({r.right() - 12 - 32, r.y + 12 - dialog_.scroll, 32, 32}, t);
  dc->PopAxisAlignedClip();
  if (dialog_.content <= 0) return;
  // Its lane ends short of the card's rounded corners.
  const float top = r.y + kDialogRadius + 3, lane = r.h - 2 * (kDialogRadius + 3);
  const float len = std::max(24.f, lane * r.h / (r.h + dialog_.content));
  const RectF b{r.right() - 11, top + (lane - len) * dialog_.scroll / dialog_.content, 8, len};
  const auto bar = D2D1::RoundedRect(b.d2d(), 4, 4);
  dc->FillRoundedRectangle(bar, gfx_.linear(b, 90, {{0, p.accentTop}, {1, p.accentBottom}}).Get());
  dc->FillRoundedRectangle(bar, gfx_.linear(b, 90, {{0, rgba(255, 255, 255, .65f)}, {.6f, rgba(255, 255, 255, .1f)}, {1, rgba(255, 255, 255, .1f)}}).Get());
  dc->DrawRoundedRectangle(hairline(b, 4), gfx_.solid(rgba(255, 255, 255, .45f)), 1);
}

// Naming an album, Cambiar tamaño or Eliminar álbum: a title, what it asks, and its buttons.
void Library::drawFormDialog(double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const RectF& r = dialog_.r;
  const float x = r.x + kDialogPad, inner = r.w - 2 * kDialogPad;
  float y = r.y + kDialogPad;
  Baked title = gfx_.label(dialogHeading(), 20, Weight::Semibold, p.text);
  gfx_.draw(title, x, y + std::round((27 - title.h) / 2));
  y += 27 + 8;
  if (dialog_.kind != DialogKind::Delete) drawDialogClose({r.right() - 12 - 32, r.y + 12, 32, 32}, t);
  if (dialog_.kind == DialogKind::Name) {
    drawNameForm(x, y, inner, t);
  } else if (dialog_.kind == DialogKind::Resize) {
    drawResizeForm(x, y, inner, t);
  } else {
    const Album* a = store().album(dialog_.albumId);
    const std::wstring text = say::with(say::deleteAlbumAsk, a ? a->name : L"");
    Baked body = gfx_.text(text, 12, Weight::Regular, p.muted, false, false, inner);
    gfx_.draw(body, x, y);
  }
  // A main button that cannot act (no name, no width) shows at 35 % (button:disabled).
  const bool off = dialog_.kind == DialogKind::Name     ? dialog_.field.text.find_first_not_of(L" \t") == std::wstring::npos
                   : dialog_.kind == DialogKind::Resize ? !resizeWidth()
                                                        : false;
  for (auto& g : regions_) {
    if (g.id.kind == Hot::DialogCancel) drawButton(g.r, say::cancel(), false, g.id, t);
    if (g.id.kind == Hot::DialogOk) {
      if (off) pushOpacity(dc, .35f);
      drawButton(g.r, dialogOk(), true, off ? HotId{Hot::None} : g.id, t);
      if (off) dc->PopLayer();
    }
  }
}

std::wstring Library::dialogHeading() const {
  if (dialog_.kind == DialogKind::Name) return dialog_.albumId.empty() ? say::newAlbum() : say::renameAlbum();
  return dialog_.kind == DialogKind::Resize ? say::resize() : say::deleteAlbum();
}

// An album's name, and why it was refused.
void Library::drawNameForm(float x, float y, float inner, double t) {
  const Pal& p = pal(settings_.dark);
  Baked label = gfx_.label(say::name(), 12, Weight::Semibold, p.text);
  gfx_.draw(label, x, y + std::round((16 - label.h) / 2));
  drawField(dialog_.field, dialog_.focus.kind == Hot::DialogField, t, !dialog_.problem.empty());
  if (dialog_.problem.empty()) return;
  Baked problem = gfx_.text(dialog_.problem, 12, Weight::Regular, dangerInk(settings_.dark), false, false, inner);
  gfx_.draw(problem, x, dialog_.field.box.bottom() + 22 - 12);
}

// The photo and its size, three sizes to pick, and the width typed with the height it gives.
void Library::drawResizeForm(float x, float y, float inner, double t) {
  const Pal& p = pal(settings_.dark);
  Baked line = gfx_.text(resizeLine(), 12, Weight::Regular, p.muted, false, false, inner);
  gfx_.draw(line, x, y);
  drawResizeChoice(t);
  const RectF& f = dialog_.field.box;
  Baked ancho = gfx_.label(say::width(), 12, Weight::Semibold, p.text);
  gfx_.draw(ancho, x, std::round(f.cy() - ancho.h / 2));
  drawField(dialog_.field, dialog_.focus.kind == Hot::DialogField, t, false);
  const UINT width = resizeWidth();
  const UINT high = width ? std::max<UINT>(1, UINT(std::lround(double(dialog_.height) * width / dialog_.width))) : 0;
  Baked tall = gfx_.label(L"× " + (width ? thousands(high) : std::wstring(L"—")) + L" px", 12, Weight::Regular, p.muted);
  gfx_.draw(tall, f.right() + 8, std::round(f.cy() - tall.h / 2));
}

// .choice: a well with the three sizes; the one that matches the width carries a glass pill, which
// slides from the last size it marked; with none it hides, and shows again where the next one is.
void Library::drawResizeChoice(double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const RectF& c = dialog_.choice;
  const auto well = D2D1::RoundedRect(c.d2d(), 8, 8);
  dc->FillRoundedRectangle(well, gfx_.solid(p.glass));
  dc->DrawRoundedRectangle(hairline(c, 8), gfx_.solid(p.edge), 1);
  const UINT width = resizeWidth();
  const int presets = int(kResizePresets.size());
  const float cw = (c.w - 8) / presets;
  int matched = -1;
  for (int i = 0; i < presets; i++)
    if (width && presetWidth(i) == width) matched = i;
  if (matched >= 0 && matched != dialog_.lastOn) {
    if (dialog_.lastOn < 0) dialog_.at.set(matched);
    else dialog_.at.go(matched, 0.45, kSpring);
  }
  if (matched >= 0) dialog_.lastOn = matched;
  else dialog_.lastOn = -1;
  for (int i = 0; i < presets; i++) {
    const bool on = i == matched;
    const RectF slot{c.x + 4 + i * cw, c.y + 4, cw, 26};
    if (on) drawPill({c.x + 4 + float(dialog_.at.value(t)) * cw, c.y + 4, cw, 26}, false);
    const float h = hoverOf({Hot::DialogChoice, i}, t);
    // From the keys a choice takes the accent and its tint.
    const bool key = dialogKeyed({Hot::DialogChoice, i});
    if (key) {
      keyGlow(slot, 6, {{0, 0, 12, 0, withAlpha(p.accent, .3f)}});
      dc->FillRoundedRectangle(D2D1::RoundedRect(slot.d2d(), 6, 6), gfx_.solid(p.accentSoft));
    }
    Baked label = gfx_.label(std::to_wstring(kResizePresets[i]) + say::percent(), 11, Weight::Semibold,
                             key ? p.accent : on ? p.text : mix(p.muted, p.text, h));
    gfx_.draw(label, std::round(slot.cx() - label.w / 2), std::round(slot.cy() - label.h / 2));
  }
}

void Library::drawTip(double t) {
  // Chrono's own tooltip, as in the viewer: a small dark pill under what the mouse rests on, or
  // above it near the bottom edge.
  if (!tipShown_ || tipText_.empty()) return;
  auto* dc = gfx_.dc();
  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  // A long one (an album's name) takes the lines it needs.
  const float wide = gfx_.textWidth(tipText_, 11.5f, Weight::Regular);
  const Baked label = gfx_.text(tipText_, 11.5f, Weight::Regular, rgba(255, 255, 255), false, false, wide > 300 ? 300.f : 0,
                                DWRITE_TEXT_ALIGNMENT_LEADING, 16);
  const float w = label.w + 20, h = label.h + 6;
  const RectF& a = tipAnchor_;
  const bool above = a.bottom() + 14 + h > H;
  const float x = std::min(std::max(a.cx(), w / 2 + 6), W - w / 2 - 6);
  const float y = above ? a.y - 6 - h : a.bottom() + 6;
  const float e = float(tipIn_.value(t));
  const float sc = 0.9f + 0.1f * e;
  dc->SetTransform(D2D1::Matrix3x2F::Translation(std::round(x - w / 2), std::round(y)) *
                   D2D1::Matrix3x2F::Scale(sc, sc, {x, above ? y + h : y}));
  const float opacity = clamp01(e);
  const Shape shape{w, h, h / 2};
  gfx_.draw(gfx_.shadows(shape, {{0, 4, 12, -2, rgba(0, 0, 0, 0.35f)}}), 0, 0, opacity);
  dc->FillGeometry(gfx_.shapeGeometry(shape).Get(), gfx_.solid(rgba(16, 22, 30, 0.88f * opacity)));
  gfx_.draw(label, 10, std::round((h - label.h) / 2), opacity);
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}
