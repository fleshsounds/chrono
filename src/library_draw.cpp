// Everything the library window draws, with Chrono 1's values (src/style.css).
#include "library.h"
#include "library_look.h"
#include "player.h"

#include "assets.inc"

#include <ctime>

namespace {
// CHRONO2_WHOLE=1: every frame is drawn whole (to compare with the frames that draw the header alone).
bool partOff() {
  static const bool off = GetEnvironmentVariableW(L"CHRONO2_WHOLE", nullptr, 0) > 0;
  return off;
}

constexpr float kTitle = 34, kHeaderBottom = 94;

// An icon or a label is drawn anew for each color: easing to another, it goes through eight.
float steps(float h) { return std::round(h * 8) / 8; }

}  // namespace

Ink Library::ink() const {
  const Pal& p = pal(settings_.dark);
  return {p.text, p.muted, p.glassStrong, p.glassBorder, p.highlight, p.hover, p.accent, p.accentSoft, p.shadow1, p.shadow2, p.sheen};
}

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
  const double t = now();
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
  // At rest only the header moves (its waves, the logo's clock): the frame before stays and the
  // header alone is drawn over it, a small part of the work of a whole frame, thirty times a
  // second. Nothing may lie over the header then.
  if (idle && !dirty_ && fade == 1 && dialog_.kind == DialogKind::None && !menu_.isOpen() && tipText_.empty() &&
      !toastShown_ && !intro_.up && !carry_ && !activeField() && !partOff()) {
    const RectF head{16, kTitle, gfx_.widthDip() - 32, kHeaderBottom - kTitle};
    if (gfx_.beginFrame(&head)) {
      drawSky();
      drawFrame(t);
      drawHeader(t);
      gfx_.endFrame(wait);
      return;
    }
  }
  scroll_ = std::min(float(scrollTween_.value(t)), maxScroll());
  if (scrollTween_.active(t)) requestThumbs();
  layout();
  // A row of the bar that moved from under a still pointer (a new album above it, the bar
  // scrolling) gives its light to the one there now.
  if ((hot_.kind == Hot::Tab || hot_.kind == Hot::AddAlbum || hot_.kind == Hot::AddFolder) && mouseX_ >= 0 &&
      !carry_ && !barPress_ && !menu_.isOpen() && dialog_.kind == DialogKind::None && hitAt(mouseX_, mouseY_) != hot_)
    mouseMove(mouseX_, mouseY_);
  leaving_.erase(std::remove_if(leaving_.begin(), leaving_.end(), [&](const Card& c) { return !c.leave.active(t); }),
                 leaving_.end());
  for (auto& c : cards_)
    if (!c.risen && t > c.joined + c.delay + 0.55) c.risen = true;
  if (!gfx_.beginFrame()) {
    if (gfx_.init(hwnd_)) {
      assets_.clear();
      thumbCache_.clear();
      stopClip();
      clip_.deviceLost();
      frameKey_ = wordmarkKey_ = avatarKey_ = lightMarkKey_ = introLetters_.key = logoLetters_.key = "";
      for (auto& c : cards_) c.ticket = 0;
      requestThumbs();
    }
    return;
  }
  // CHRONO2_PHASES: how long each part of a frame takes, the graphics card's work included (each
  // part is waited for, so the frame itself takes longer), written to the log every 60 frames.
  static const bool phases = GetEnvironmentVariableW(L"CHRONO2_PHASES", nullptr, 0) != 0;
  static double spent[8];
  static int counted = 0;
  double mark = now();
  auto phase = [&](int i) {
    if (!phases) return;
    gfx_.dc()->Flush();
    gfx_.finish();
    spent[i] += now() - mark;
    mark = now();
  };
  phase(7);
  bakeCards(t);
  phase(0);
  // Under a dialog the library is drawn aside first, to blur it behind the dialog.
  const bool about = aboutUp(t), veil = intro_.up && !gCalm;
  const bool dialog = dialog_.kind != DialogKind::None && !about;
  if (dialog || about || veil) gfx_.beginScene();
  drawSky();
  phase(1);
  drawFrame(t);
  phase(2);
  drawContent(t);
  phase(3);
  drawHeader(t);
  phase(4);
  drawBar(t);
  drawTitlebar(t);
  drawScrollbar(t);
  phase(5);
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
  if (!gfx_.endFrame(wait)) return;  // the card was lost: the next frame starts over (above)
  phase(6);
  if (phases && ++counted == 60) {
    logLine("phases, ms a frame: baking %.2f, sky %.2f, glass %.2f, photos %.2f, header %.2f, bar %.2f, end %.2f", spent[0] / 60 * 1000,
            spent[1] / 60 * 1000, spent[2] / 60 * 1000, spent[3] / 60 * 1000, spent[4] / 60 * 1000, spent[5] / 60 * 1000,
            spent[6] / 60 * 1000);
    counted = 0;
    for (double& s : spent) s = 0;
  }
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
  if (solid < 1) sky(settings_.clearGlass && !settings_.solidLibrary ? .65f : .88f);
  if (solid <= 0) return;
  if (solid < 1)
    dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                         D2D1::IdentityMatrix(), solid),
                  nullptr);
  sky(1);
  if (solid < 1) dc->PopLayer();
}

// The L of glass (src/lib/frame.ts). While the bar moves, its inner edge changes along its height
// or it reaches only part of the way down.
ComPtr<ID2D1PathGeometry> Library::frameOutline(double t) const {
  const float W = gfx_.widthDip();
  const float left = 16, top = kTitle, right = W - 16, header = kHeaderBottom, bottom = barReach(t);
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
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  ComPtr<ID2D1PathGeometry> outline = frameOutline(t);

  // The glass sees the sky and its own shadow, blurred and a little more saturated
  // (`frame-under`: blur(20px) saturate(1.4)), and its shadow stays on the sky beside it. Blurred
  // this much, a quarter of the size is enough (half for the shadow). Drawn once per size and
  // theme, and on every frame while the bar changes the outline.
  auto under = [&](const std::function<void(const std::function<void(ID2D1DeviceContext5*)>&)>& onto) {
    Baked shadow = gfx_.bake(W / 2, H / 2, 0, [&](ID2D1DeviceContext5* d) {
      d->SetTransform(D2D1::Matrix3x2F::Scale(.5f, .5f));
      d->FillGeometry(outline.Get(), gfx_.solid(p.frameShadow));
    });
    ComPtr<ID2D1Effect> blur;
    dc->CreateEffect(CLSID_D2D1GaussianBlur, &blur);
    dc->Flush();  // see Gfx::icon()
    blur->SetInput(0, shadow.bmp.Get());
    blur->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, 4.5f);
    blur->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_SOFT);
    Baked sky = gfx_.bake(W / 4, H / 4, 0, [&](ID2D1DeviceContext5* d) {
      d->SetTransform(D2D1::Matrix3x2F::Scale(.25f, .25f));
      drawSky();
      d->SetTransform(D2D1::Matrix3x2F::Scale(.5f, .5f) * D2D1::Matrix3x2F::Translation(0, 1.25f));
      d->DrawImage(blur.Get());
    });
    ComPtr<ID2D1Effect> soft, vivid;
    dc->CreateEffect(CLSID_D2D1GaussianBlur, &soft);
    dc->Flush();
    soft->SetInput(0, sky.bmp.Get());
    soft->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, 5.f);
    soft->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_HARD);
    dc->CreateEffect(CLSID_D2D1Saturation, &vivid);
    vivid->SetInputEffect(0, soft.Get());
    vivid->SetValue(D2D1_SATURATION_PROP_SATURATION, 1.4f);
    Baked glass = gfx_.bake(W / 4, H / 4, 0, [&](ID2D1DeviceContext5* d) { d->DrawImage(vivid.Get()); });
    onto([&](ID2D1DeviceContext5* d) {
      d->SetTransform(D2D1::Matrix3x2F::Scale(2, 2) * D2D1::Matrix3x2F::Translation(0, 5));
      d->DrawImage(blur.Get(), D2D1_INTERPOLATION_MODE_LINEAR);
      d->SetTransform(D2D1::Matrix3x2F::Identity());
      ComPtr<ID2D1BitmapBrush1> brush;
      d->CreateBitmapBrush(glass.bmp.Get(),
                           D2D1::BitmapBrushProperties1(D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP,
                                                        D2D1_INTERPOLATION_MODE_LINEAR),
                           &brush);
      brush->SetTransform(D2D1::Matrix3x2F::Scale(4, 4));
      d->FillGeometry(outline.Get(), brush.Get());
    });
  };
  if (barMove_ != BarMove::None) {
    under([&](const std::function<void(ID2D1DeviceContext5*)>& paint) { paint(dc); });
  } else {
    char key[120];
    sprintf_s(key, "%.1f %.1f %.1f %d %d %.2f %d %.3f", W, H, barWidth(), barHidden_, settings_.dark, gfx_.scale(),
              settings_.clearGlass && !settings_.solidLibrary, solidIn_.value());
    if (frameKey_ != key) {
      frameKey_ = key;
      under([&](const std::function<void(ID2D1DeviceContext5*)>& paint) { frameUnder_ = gfx_.bake(W, H, 0, paint); });
    }
    gfx_.draw(frameUnder_, 0, 0);
  }

  // The glass: its tint, the water getting deeper down the bar, and the gloss over the header.
  const float bottom = H - 16;
  const float span = bottom - kTitle;
  const float surface = (kHeaderBottom - kTitle) / span;
  const RectF box{16, kTitle, W - 32, span};
  dc->FillGeometry(outline.Get(), gfx_.solid(p.glass));
  if (!settings_.reduceMotion) {
    dc->FillGeometry(outline.Get(), gfx_.linear(box, 180,
                                                {{0, kClear},
                                                 {surface, kClear},
                                                 {surface + 0.0001f, p.wave},
                                                 {1, p.deep}})
                                        .Get());
    const float reach = std::min(1.f, surface + 260 / span);
    dc->FillGeometry(outline.Get(), gfx_.linear(box, 180,
                                                {{0, kClear},
                                                 {surface, kClear},
                                                 {surface + 0.0001f, withAlpha(p.wave, .7f)},
                                                 {reach, withAlpha(p.wave, 0)}})
                                        .Get());
  } else {
    dc->FillGeometry(outline.Get(),
                     gfx_.linear(box, 180, {{0, kClear}, {surface, kClear}, {1, p.deep}}).Get());
  }
  const RectF head{16, kTitle, W - 32, kHeaderBottom - kTitle};
  dc->FillGeometry(outline.Get(), gfx_.linear(head, 180,
                                              {{0, rgba(255, 255, 255, p.glossTop)},
                                               {.5f, rgba(255, 255, 255, p.glossMid)},
                                               {.5001f, kClear},
                                               {1, kClear}})
                                      .Get());

  // Two broad, faint waves of light drift across the header, in opposite directions: none with
  // Animaciones off, and still with Windows' own reduced motion.
  if (!settings_.reduceMotion) {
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
        dc->SetTransform(D2D1::Matrix3x2F::Translation(x, kTitle));
        dc->FillGeometry(g, gfx_.solid(withAlpha(p.wave, opacity)));
      }
    };
    drift(waveA_.Get(), 520, -float(std::fmod(secs, 44.0) / 44.0) * 520, 1);
    drift(waveB_.Get(), 380, 120 - float(1 - std::fmod(secs, 32.0) / 32.0) * 380, .7f);
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
    dc->PopLayer();
  }

  // Its edge.
  dc->DrawGeometry(outline.Get(), gfx_.solid(p.glassBorder), 1);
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
    const RectF r{W - 138 + 46.f * i, 0, 46, kTitle};
    const float h = hoverOf({buttons[i].kind}, t, 0.1);
    const bool close = buttons[i].kind == Hot::Close;
    if (h > 0) dc->FillRectangle(r.d2d(), gfx_.solid(withAlpha(close ? rgba(0xc4, 0x2b, 0x1c) : p.hover, h)));
    const D2D1_COLOR_F ink = close ? mix(p.muted, rgba(255, 255, 255), steps(h)) : mix(p.muted, p.text, steps(h));
    Baked icon = gfx_.icon(buttons[i].icon, buttons[i].size, ink, false, false);
    gfx_.draw(icon, std::round(r.cx() - buttons[i].size / 2), std::round(r.cy() - buttons[i].size / 2));
  }
}

void Library::drawWordmark(float x, float y, float height, double t, bool light) {
  (void)t;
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
        const std::string name = part.name;
        if (name == "hour" || name == "minute" || name == "second" || name == "cap") continue;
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
    const std::string name = part.name;
    float angle;
    if (name == "hour") angle = float(std::fmod(s, 43200) / 120);
    else if (name == "minute") angle = float(std::fmod(s, 3600) / 10);
    else if (name == "cap") angle = 0;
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
  const wchar_t* step = L"Imagen anterior / siguiente";
  std::vector<Shortcut> viewer = {{L"← / → / Botones laterales", step},
                                  {L"Inicio / Fin", L"Primera / última imagen"},
                                  {L"R / Mayús+R", L"Rotar derecha / izquierda"},
                                  {L"+ / −", L"Acercar / alejar"},
                                  {L"0 / 1", L"Ajustar / tamaño real"},
                                  {L"F / F11", L"Pantalla completa"},
                                  {L"Espacio", L"Presentación automática"},
                                  {L"I", L"Información de la imagen"},
                                  {L"E", L"Editar la foto"},
                                  {L"V", L"Comparar con la siguiente"},
                                  {L"Mayús+← / →", L"Mover la línea al comparar"},
                                  {L"Esc", L"Cerrar visor"},
                                  {L"Ctrl+O", L"Abrir un archivo"},
                                  {L"Ctrl+C", L"Copiar imagen"},
                                  {L"Ctrl+Mayús+C", L"Copiar ruta"},
                                  {L"Ctrl+S", L"Guardar como"},
                                  {L"Ctrl+P", L"Imprimir"}};
  // What the wheel and a double click do, as Ajustes has them.
  if (s.wheelNavigates) {
    viewer.push_back({L"Rueda", step});
    viewer.push_back({L"Ctrl+rueda", L"Zoom hacia el cursor"});
  } else {
    viewer.push_back({L"Rueda", L"Zoom hacia el cursor"});
    viewer.push_back({L"Mayús+rueda", step});
  }
  viewer.push_back({L"Doble clic", s.doubleClickZooms ? L"Acercar / ajustar" : L"Modo concentrado"});
  const wchar_t* file = L"Archivo anterior / siguiente";
  std::vector<Shortcut> video = {{L"Espacio / K", L"Reproducir / pausar"},
                                 {L"← / →", L"Atrás / adelante 5 s"},
                                 {L"J / L", L"Atrás / adelante 10 s"},
                                 {L"↑ / ↓", L"Volumen"},
                                 {L"M", L"Silenciar"},
                                 {L", / .", L"Cuadro anterior / siguiente"},
                                 {L"[ / ]", L"Más lento / más rápido"},
                                 {L"0 – 9", L"Saltar a ese punto del video"},
                                 {L"Inicio / Fin", L"Principio / final del video"},
                                 {L"RePág / AvPág", file},
                                 {L"S", L"Detener"},
                                 {L"P", L"Mini reproductor"},
                                 {L"Ctrl+S", L"Guardar fotograma"},
                                 {L"Ctrl+C", L"Copiar fotograma"}};
  video.push_back({L"Rueda", s.wheelNavigates ? file : L"Zoom hacia el cursor"});
  if (s.wheelNavigates) video.push_back({L"Ctrl+rueda", L"Zoom hacia el cursor"});
  else video.push_back({L"Mayús+rueda", file});
  video.push_back({L"Doble clic", L"Pantalla completa"});
  return {{L"En el visor", viewer},
          {L"En el editor",
           {{L"Ctrl+Z / Ctrl+Y", L"Deshacer / rehacer"},
            {L"R / Mayús+R", L"Girar derecha / izquierda"},
            {L"Ctrl+S", L"Guardar"},
            {L"Ctrl+Mayús+S", L"Guardar copia"},
            {L"Doble clic en una barra", L"Volver a su valor inicial"},
            {L"E / Esc", L"Salir del editor"}}},
          {L"En un video", video},
          {L"En la biblioteca",
           {{L"Flechas", L"Moverse entre fotos, barra y botones"},
            {L"Inicio / Fin", L"Primera / última foto"},
            {L"Enter / Espacio", L"Elegir la foto, abrirla o activar"},
            {L"→", L"De la foto elegida a sus botones"},
            {L"Menú / Mayús+F10", L"Opciones de la foto o del álbum"},
            {L"Ctrl+clic / Ctrl+Espacio", L"Marcar varias fotos"},
            {L"Mayús+clic", L"Marcar hasta esa foto"},
            {L"Ctrl+A", L"Marcar todas"},
            {L"V", L"Comparar las dos fotos marcadas"},
            {L"Alt+↑ / ↓", L"Mover la pestaña elegida en la barra"},
            {L"Alt+Mayús+↑ / ↓", L"Mover su bloque en la barra"},
            {L"Esc", L"Soltar la foto, desmarcar, cerrar el panel o el diálogo"},
            {L"Ctrl+O", L"Abrir un archivo"}}}};
}

// .modal: 30 of padding; the wordmark 44 high; the h2 (20 px, 16 over, taking in the wordmark's 4, and 8 under);
// each section's name (12 px, 22 over and 6 under, the first 16 under); rows of 40 with a line.
constexpr float kRow = 40, kName = 16;

}  // namespace

float Library::helpHeight(float inner) {
  (void)inner;
  float h = 44 + 16 + 27 + 8;  // the wordmark's 4 px under it fold into the h2's 16 over it
  const auto list = shortcuts(settings_);
  for (size_t i = 0; i < list.size(); i++) h += (i ? 22 : 0) + kName + (i ? 6 : 16) + kRow * list[i].rows.size();
  return h;
}

void Library::drawHelp(double t, float x, float y, float inner) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  drawWordmark(x, y, 44, t, true);
  y += 44 + 16;
  Baked title = gfx_.label(L"A un gesto de distancia.", 20, Weight::Semibold, p.text);
  gfx_.draw(title, x, y + std::round((27 - title.h) / 2));
  y += 27 + 8;
  const auto list = shortcuts(settings_);
  for (size_t i = 0; i < list.size(); i++) {
    if (i) y += 22;
    Baked name = gfx_.label(list[i].name, 12, Weight::Regular, p.muted);
    gfx_.draw(name, x, y + std::round((kName - name.h) / 2));
    y += kName + (i ? 6 : 16);
    for (auto& row : list[i].rows) {
      Baked label = gfx_.label(row.label, 12, Weight::Regular, p.text);
      gfx_.draw(label, x, std::round(y + (kRow - 1 - label.h) / 2));
      // kbd: 11 px on glass, a 4 px corner and a 1 px edge under it.
      Baked key = gfx_.label(row.key, 11, Weight::Regular, p.text);
      const float kw = std::round(key.w + 14 + 2), kh = 21;
      const RectF k{x + inner - kw, std::round(y + (kRow - 1 - kh) / 2), kw, kh};
      dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(k.x, k.y + 1, k.right(), k.bottom() + 1), 4, 4), gfx_.solid(p.edge));
      const auto rr = D2D1::RoundedRect(k.d2d(), 4, 4);
      dc->FillRoundedRectangle(rr, gfx_.solid(p.glass));
      dc->FillRoundedRectangle(rr, gfx_.linear(k, 180,
                                               {{0, rgba(255, 255, 255, p.glossTop)},
                                                {.5f, rgba(255, 255, 255, p.glossMid)},
                                                {.5001f, kClear},
                                                {1, kClear}})
                                       .Get());
      dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(k.x + .5f, k.y + .5f, k.right() - .5f, k.bottom() - .5f), 3.5f, 3.5f),
                               gfx_.solid(p.glassBorder), 1);
      gfx_.draw(key, std::round(k.cx() - key.w / 2), std::round(k.cy() - key.h / 2));
      dc->FillRectangle(D2D1::RectF(x, y + kRow - 1, x + inner, y + kRow), gfx_.solid(p.edge));
      y += kRow;
    }
  }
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
    if (key) {
      keyGlow(r, 6, {{0, 0, 14, 1, withAlpha(p.accent, .45f)}});
      dc->FillRoundedRectangle(D2D1::RoundedRect(r.d2d(), 6, 6), gfx_.solid(p.accentSoft));
    } else if (h > 0) {
      dc->FillRoundedRectangle(D2D1::RoundedRect(r.d2d(), 6, 6), gfx_.solid(withAlpha(p.hover, h * show)));
    }
    Baked icon = gfx_.icon(name, 17, key ? p.accent : mix(p.muted, p.text, steps(h)), false, false);
    D2D1::Matrix3x2F world;
    dc->GetTransform(&world);
    if (turn) dc->SetTransform(D2D1::Matrix3x2F::Rotation(turn, {r.cx(), r.cy()}) * world);
    gfx_.draw(icon, r.cx() - 8.5f, r.cy() - 8.5f, show);
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
  };
  // With the bar hidden it has popped out, and the logo slides into its place.
  const float show = slim() ? 0.f : float(toggleShow_.value(t));
  if (show > 0.003f)
    iconButton({Hot::Toggle}, {33, kTitle + 14, 32, 32}, "chevrons_left", float(flip_.value(t)), float(toggleSize_.value(t)), show);
  iconButton({Hot::Settings}, settingsButton(), "sliders_horizontal", 0);
  iconButton({Hot::Help}, helpButton(), "keyboard", 0);
  // "chrono." with its clock.
  const float x = slim() ? 35.f : 79.f - 44.f * float(brand_.value(t));
  drawLogo(x, t);

  // The hidden bar comes back from a small tab of glass under the header's left end, which drops in
  // from its top edge.
  const float tab = float(tabShow_.value(t));
  if (tab > 0.003f) {
    const RectF r{30, kHeaderBottom, 46, 13};
    const float q = float(tabSize_.value(t));
    dc->SetTransform(D2D1::Matrix3x2F::Scale(0.7f + 0.3f * q, 0.2f + 0.8f * q, {r.cx(), r.y}));
    if (tab < 0.999f)
      dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                           D2D1::IdentityMatrix(), tab),
                    nullptr);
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
    gfx_.draw(icon, r.cx() - 6.5f, r.cy() - 6.5f);
    if (tab < 0.999f) dc->PopLayer();
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
  }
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
  dc->FillRoundedRectangle(rr, gfx_.linear(r, 180,
                                           {{0, rgba(255, 255, 255, p.glossTop)},
                                            {.5f, rgba(255, 255, 255, p.glossMid)},
                                            {.5001f, kClear},
                                            {1, kClear}})
                                   .Get());
  dc->FillRectangle(D2D1::RectF(r.x + 5, r.y + 1, r.right() - 5, r.y + 2), gfx_.solid(p.highlight));
  dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.x + .5f, r.y + .5f, r.right() - .5f, r.bottom() - .5f), 5.5f, 5.5f),
                           gfx_.solid(p.glassBorder), 1);
}

// A group's name; folded, it keeps its height as a thin line (none above the first).
void Library::drawBarTitle(size_t i, double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const BarTitle& b = barTitles_[i];
  const bool folded = barWidth() < 100;
  float line = folded ? 1.f : 0.f;
  if (i < lineIn_.size() && (barMove_ == BarMove::Fold || folded)) line = float(lineIn_[i].value(t));
  if (!folded) {
    Baked text = gfx_.label(b.text, 11, Weight::Semibold, p.muted, b.r.w);
    const RectF box{b.r.x, b.r.y, text.w, b.r.h};
    gfx_.draw(text, b.r.x, std::round(b.r.cy() - text.h / 2), barFade(t, box, 1, false));
    if (barMove_ == BarMove::Unfold) {
      // The line shrinks back into its middle as the wave comes for it, and is gone when the name
      // may show.
      const float from = kHeaderBottom - 120, front = barFront(t), mark = foldMark(box, 1);
      const float span = std::min(120.f, mark - from);
      line = front < mark && span > 0 ? std::min(1.f, (mark - front) / span) : 0.f;
    }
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
  const bool folded = barWidth() < 100;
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
  const Pal& p = pal(settings_.dark);
  const bool folded = barWidth() < 100, moving = barMove_ != BarMove::None;
  dc->PushAxisAlignedClip(D2D1::RectF(16, kHeaderBottom, 16 + barWidth(), gfx_.heightDip() - 16),
                          D2D1_ANTIALIAS_MODE_ALIASED);
  // While it moves, its contents are cut by the glass's own outline.
  if (moving) dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), frameOutline(t).Get()), nullptr);

  // The highlight of the tab on show, sliding from tab to tab. Folding, it fades as the wave comes
  // for it and pops back in with its new width.
  const BarRow* on = nullptr;
  for (auto& r : barRows_)
    if (r.id.kind == Hot::Tab && r.tab == selected_) on = &r;
  if (on && !carry_) {
    RectF r{on->r.x, float(indicator_.value(t)) - std::min(barScrollMax_, float(barScroll_.value(t))), on->r.w, indicatorH_};
    float show = 1, size = 1;
    if (moving && (barMove_ == BarMove::Hide || barMove_ == BarMove::Show)) {
      show = barFade(t, r, 4, true);
    } else if (pillIn_.active(t) && t >= pillIn_.start) {
      show = std::min(1.f, std::max(0.f, float(pillIn_.value(t))));
      size = 0.82f + 0.18f * float(pillIn_.value(t));
      if (barMove_ == BarMove::Fold) r.x = 22, r.w = 40;
    } else if (moving && pillIn_.active(t)) {
      // Not yet: it keeps its old width and fades, gone by the time the edge would cut it.
      if (barMove_ == BarMove::Fold) {
        show = barFade(t, r, 4, false);
      } else {
        const float from = kHeaderBottom - 120, mark = foldMark(r, 4), span = std::min(120.f, mark - from);
        show = span > 0 ? std::min(1.f, std::max(0.f, (mark - barFront(t)) / span)) : 0.f;
        r.x = 22, r.w = 40;
      }
    } else if (barMove_ == BarMove::Fold) {
      r.x = 22, r.w = 40;
    }
    if (show > 0.003f) {
      const bool layer = show < 0.999f;
      dc->SetTransform(around(r.cx(), r.cy(), size));
      if (layer)
        dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                             D2D1::IdentityMatrix(), show),
                      nullptr);
      drawPill(r, focus_.kind == Hot::Tab && !moving);
      if (layer) dc->PopLayer();
      dc->SetTransform(D2D1::Matrix3x2F::Identity());
    }
  }

  // Its blocks, each with its name and its rows; what is dragged leaves its place empty.
  for (size_t b = 0; b < barBlocks_.size(); b++) {
    const std::wstring key = L"b:" + barBlocks_[b].id;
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
        const std::wstring own = L"t:" + barId(r.tab);
        if (carry_ && carry_->key == own) continue;
        dc->SetTransform(motionOf(own, r.r, t) * block);
      } else {
        dc->SetTransform(block);
      }
      drawBarRow(r, t);
    }
  }
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
  drawBarRow({{Hot::HideBar}, "chevrons_up", L"Esconder barra", L"", {}, foot_}, t);
  if (!folded && !moving && barSeen_.value(t) > 0.003)
    for (auto& r : regions_)
      if (r.id.kind == Hot::BarThumb) drawCapsule(r.r, float(barSeen_.value(t)));
  if (moving) dc->PopLayer();
  dc->PopAxisAlignedClip();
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
    if (L"b:" + b.id == c.key) at = b.r;
  for (auto& r : barRows_)
    if (r.id.kind == Hot::Tab && L"t:" + barId(r.tab) == c.key) at = r.r;
  const D2D1::Matrix3x2F go = D2D1::Matrix3x2F::Scale(sx * away, sy * away, {at.cx(), at.cy()}) *
                              D2D1::Matrix3x2F::Translation(c.box.x + c.drawX - at.x, c.box.y + c.drawY - at.y);
  dc->SetTransform(go);
  const bool layer = show < 0.999f;
  if (layer)
    dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                         D2D1::IdentityMatrix(), show),
                  nullptr);
  const float out = c.block ? 4.f : 0.f, radius = c.block ? 9.f : 6.f;
  const RectF pane{at.x - out, at.y - out, at.w + 2 * out, at.h + 2 * out};
  gfx_.draw(gfx_.shadows({pane.w, pane.h, radius}, {{0, 10, 22, -6, p.frameShadow}, {0, 2, 6, 0, p.edge}}), pane.x, pane.y);
  const auto rr = D2D1::RoundedRect(pane.d2d(), radius, radius);
  dc->FillRoundedRectangle(rr, gfx_.solid(p.glassStrong));
  dc->FillRoundedRectangle(rr, gfx_.linear(pane, 180,
                                           {{0, rgba(255, 255, 255, p.glossTop)},
                                            {.5f, rgba(255, 255, 255, p.glossMid)},
                                            {.5001f, kClear},
                                            {1, kClear}})
                                   .Get());
  dc->FillRectangle(D2D1::RectF(pane.x + radius - 1, pane.y + 1, pane.right() - radius + 1, pane.y + 2), gfx_.solid(p.highlight));
  dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(pane.x + .5f, pane.y + .5f, pane.right() - .5f, pane.bottom() - .5f),
                                             radius - .5f, radius - .5f),
                           gfx_.solid(p.glassBorder), 1);
  for (size_t b = 0; b < barBlocks_.size(); b++) {
    const bool whole = L"b:" + barBlocks_[b].id == c.key;
    if (whole && b < barTitles_.size()) drawBarTitle(b, t);
    for (auto& r : barRows_)
      if (r.block == int(b) && (whole || (r.id.kind == Hot::Tab && L"t:" + barId(r.tab) == c.key))) drawBarRow(r, t);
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
  float x = r.x + 9;
  if (icon) {
    gfx_.draw(gfx_.icon(icon, 14, ink, false, false), x, r.cy() - 7);
    x += 14 + 6;
  }
  Baked text = gfx_.label(label, 12, Weight::Semibold, ink);
  gfx_.draw(text, x, std::round(r.cy() - text.h / 2));
  if (chevron) {
    x += text.w + 6;
    Tween& flip = hovers_["chevron" + std::to_string(int(id.kind))];
    flip.go(open ? 180 : 0, 0.35, kSpring);
    dc->SetTransform(D2D1::Matrix3x2F::Rotation(float(flip.value(t)), {x + 7, r.cy()}));
    gfx_.draw(gfx_.icon("chevron_down", 14, ink, false, false), x, r.cy() - 7);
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
  const bool key = dialog_.kind != DialogKind::None ? dialog_.keys && dialog_.focus == id : keyed(id);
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
    dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.x + .5f, r.y + .5f, r.right() - .5f, r.bottom() - .5f), 5.5f, 5.5f),
                             gfx_.solid(p.accentEdge), 1);
  } else {
    keyGlow(r, 6, {{0, 1, 3, 0, p.edge}});  // (its glass lets no shadow through)
    dc->FillRoundedRectangle(rr, gfx_.solid(mix(p.glass, p.hover, h)));
    if (key) dc->FillRoundedRectangle(rr, gfx_.solid(p.accentSoft));
    dc->FillRoundedRectangle(rr, gfx_.linear(r, 180,
                                             {{0, rgba(255, 255, 255, p.glossTop)},
                                              {.5f, rgba(255, 255, 255, p.glossMid)},
                                              {.5001f, kClear},
                                              {1, kClear}})
                                     .Get());
    dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.x + .5f, r.y + .5f, r.right() - .5f, r.bottom() - .5f), 5.5f, 5.5f),
                             gfx_.solid(p.glassBorder), 1);
  }
  Baked text = gfx_.label(label, 12, Weight::Semibold, primary ? p.onAccent : p.text);
  gfx_.draw(text, std::round(r.cx() - text.w / 2), std::round(r.cy() - text.h / 2));
}

void Library::drawContent(double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const RectF content = contentRect();
  dc->PushAxisAlignedClip(content.d2d(), D2D1_ANTIALIAS_MODE_ALIASED);
  const float sy = content.y + padTop() - scroll_;

  // The title, and the links on its right.
  const std::wstring title = titleOf(selected_);
  const float linksLeft = [&] {
    float l = content.right();
    for (auto& r : regions_)
      if (r.id.kind == Hot::Sort || r.id.kind == Hot::Size || r.id.kind == Hot::Clear || r.id.kind == Hot::AskCancel)
        l = std::min(l, r.r.x);
    return l;
  }();
  Baked head = gfx_.label(title, 16, Weight::Semibold, p.text, std::max(40.f, linksLeft - 12 - (content.x + padLeft())));
  // It glides with the photos as the bar gives or takes its room, or grows from its start.
  const float headSize = float(headSize_.value(t));
  dc->SetTransform(D2D1::Matrix3x2F::Scale(headSize, headSize, {content.x + padLeft(), sy + 10.5f}) *
                   D2D1::Matrix3x2F::Translation(float(headX_.value(t)), 0));
  gfx_.draw(head, content.x + padLeft(), std::round(sy + 10.5f - head.h / 2), float(headShow_.value(t)));
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
  for (auto& r : regions_) {
    if (r.id.kind == Hot::Size) {
      const std::wstring& s = store().thumbs;
      drawLink(r.id, "layout_grid", s == L"small" ? L"Chicas" : s == L"large" ? L"Grandes" : L"Medianas", true, t);
    } else if (r.id.kind == Hot::Sort) {
      const std::wstring o = orderOf(selected_);
      drawLink(r.id, "arrow_down_up", orderName(o), true, t);
    } else if (r.id.kind == Hot::Clear) {
      drawLink(r.id, nullptr, L"Borrar historial", false, t);
    }
  }
  if (asking_) {
    // "¿Vaciar Recientes?" drops in from its right end, in place of "Borrar historial".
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
    const float o = std::min(1.f, std::max(0.f, a));
    dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                         D2D1::IdentityMatrix(), o),
                  nullptr);
    Baked q = gfx_.label(L"¿Vaciar Recientes?", 12, Weight::Regular, p.muted);
    gfx_.draw(q, cancel.x - 8 - 4 - q.w, std::round(cancel.cy() - q.h / 2));
    drawButton(cancel, L"Cancelar", false, {Hot::AskCancel}, t);
    drawButton(clear, L"Borrar", true, {Hot::AskClear}, t);
    dc->PopLayer();
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
  }

  // The grid. Another tab rises whole, 16 px and fading in.
  const float swapO = gCalm ? 1.f : float(std::fmin(1.0, std::fmax(0.0, (t - swapStart_) / 0.3)));
  const float ox = content.x + padLeft(), oy = gridOffset(t);
  if (swapO < 1)
    dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                         D2D1::IdentityMatrix(), swapO),
                  nullptr);
  for (auto& c : leaving_) drawCard(c, t, ox, oy);
  for (auto& c : cards_) {
    const float y = oy + c.y;
    if (y > content.bottom() + 70 || y + c.h < content.y - 70) continue;
    drawCard(c, t, ox, oy);
  }
  if (swapO < 1) dc->PopLayer();
  if (cards_.empty() && listed_ && !folderListing_) drawEmpty(t);
  drawBanner(t);
  dc->PopAxisAlignedClip();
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
  const float s = gfx_.scale(), ox = content.x + padLeft(), oy = gridOffset(t), pad = std::ceil(34 * s) / s;
  int left = 6;
  for (auto& c : cards_) {
    const float y = oy + c.y;
    if (y > content.bottom() + 70 || y + c.h < content.y - 70) {
      c.rest = {};
      c.restOf.Reset();
      continue;
    }
    ThumbImage* img = thumbOf(c.file);
    if (!img || !img->bmp) continue;
    IUnknown* of = img->bmp.Get();
    const float px = (ox + c.x) * s, py = y * s;
    const float fx = std::max(0.f, px - std::floor(px + .01f)) / s, fy = std::max(0.f, py - std::floor(py + .01f)) / s;
    const std::array<float, 6> key{c.w, c.h, std::round(fx * 64), std::round(fy * 64),
                                   s + (settings_.dark ? 100 : 0) + (settings_.showNames ? 200 : 0) + (settings_.hideFormat ? 400 : 0) +
                                       (c.chosen ? 800 : 0),
                                   float(img->duration)};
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

void Library::drawCard(Card& c, double t, float ox, float oy) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const int index = int(&c - cards_.data());
  const bool listed = index >= 0 && index < int(cards_.size());
  const RectF r{ox + c.x, oy + c.y, c.w, c.h};

  // Where it is in its entrance, its glide, its lift and its exit.
  float opacity = 1, dy = 0, scale = 1, dx = 0;
  if (!c.risen) {
    const double q = (t - c.joined - c.delay) / 0.55;
    if (q <= 0) return;
    // card-rise: from 60 px below, fading in, both on the spring.
    const float e = ease(kSpring, q);
    dy += 60 * (1 - e);
    opacity = std::min(1.f, e);
  }
  dx += float(c.gx.value(t));
  scale *= float(c.pop.value(t));
  opacity *= float(c.fade.value(t));
  // The card catching the photo back from the viewer: 94 % to its size on the spring.
  if (t - catchAt_ < 0.42 && samePath(c.file.path, catchPath_))
    scale *= 0.94f + 0.06f * ease(kSpring, (t - catchAt_) / 0.42);
  if (c.file.path == nudgePath_ && t - nudgeAt_ < 0.26) {
    // The keys' nudge toward nothing: there and back, the spring over the whole of it.
    const float q = ease(kSpring, (t - nudgeAt_) / 0.26);
    const float k = q < .5f ? 2 * q : 2 * (1 - q);
    dx += nudgeX_ * k;
    dy += nudgeY_ * k;
  }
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
    dc->PushLayer(D2D1::LayerParameters1(D2D1::RectF(r.x - 70, r.y - 70, r.right() + 70, r.bottom() + 70), nullptr,
                                         D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), opacity),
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

  // Its buttons pop in one after another (the heart stays on a favorite) and leave together.
  const bool favorite = store().favorite(c.file.path);
  const int count = selected_.kind == TabKind::Recent || selected_.kind == TabKind::Album ? 3 : 2;
  for (int b = 0; b < count; b++) {
    const bool kept = b == 0 && favorite;
    float shown = kept ? 1.f : float(c.actions.value(c.actions.to > 0.5 ? t - b * 0.045 : t));
    if (c.leaving) shown = kept ? 1.f : 0.f;
    if (shown <= 0.01f) continue;
    const float alpha = kept ? 1.f : std::min(1.f, std::max(0.f, float(c.actions.value(t)) * 2));
    const RectF br{r.right() - 10 - 34, r.y + 10 + b * 41.f, 34, 34};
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
    const Shape s{34, 34, 17};
    Baked shadows = gfx_.shadows(s, {{0, 6, 18, 0, p.bubbleDrop},
                                     {0, 1, 1, 0, p.bubbleInset1, true},
                                     {0, -6, 10, -8, p.bubbleInset2, true}});
    const auto circle = D2D1::Ellipse({br.cx(), br.cy()}, 17, 17);
    if (alpha < 1)
      dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                           D2D1::IdentityMatrix(), alpha),
                    nullptr);
    if (choosing) keyGlow(br, 17, {{0, 0, 16, 4, withAlpha(p.accent, .6f)}});
    dc->FillEllipse(circle, gfx_.linear(br, 160, {{0, p.bubbleA}, {1, p.bubbleB}}).Get());
    gfx_.draw(shadows, br.x, br.y);
    dc->FillEllipse(D2D1::Ellipse({br.x + 34 * .42f, br.y + 34 * .21f}, 34 * .2f, 34 * .11f),
                    gfx_.linear({br.x, br.y + 3.4f, 34, 7.5f}, 180, {{0, p.bubbleShine}, {1, kClear}}).Get());
    dc->DrawEllipse(D2D1::Ellipse({br.cx(), br.cy()}, 16.5f, 16.5f), gfx_.solid(p.bubbleBorder), 1);
    const D2D1_COLOR_F ink = b == 0 && favorite ? kHeart : choosing ? p.accent : mix(p.text, p.accent, steps(hv));
    const char* icon = b == 0 ? "heart" : b == 1 ? "folder_open" : "x";
    const float size = b == 2 ? 14.f : 15.f;
    gfx_.draw(gfx_.icon(icon, size, ink, b == 0 && favorite, false), br.cx() - size / 2, br.cy() - size / 2);
    if (alpha < 1) dc->PopLayer();
    // A ring spreads from the heart as it turns on.
    if (b == 0 && t - c.ring < 0.55) {
      const float q = float((t - c.ring) / 0.55);
      const float rk = 0.8f + 0.9f * ease(kEase, q);
      dc->DrawEllipse(D2D1::Ellipse({br.cx(), br.cy()}, 17 * rk, 17 * rk), gfx_.solid(withAlpha(kHeart, .8f * (1 - q))), 2);
    }
    dc->SetTransform(world);
  }
  if (layer) dc->PopLayer();
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

// What the buttons lie on: the shadow, the glass, the photo and its labels.
void Library::drawCardBody(Card& c, const RectF& r, ThumbImage* img, const CardLook& look, double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  // Its shadow, deeper while it lifts.
  gfx_.rectShadow({r.x, r.y + 1, r.w, r.h}, 2, p.shadow1);
  gfx_.rectShadow({r.x, r.y + 6, r.w, r.h}, 18, p.shadow2);
  if (look.shadow > 0) gfx_.rectShadow({r.x, r.y + 16, r.w, r.h}, 32, p.edge, look.shadow);
  // --key-glow-photo, while it is picked.
  if (look.picked) keyGlow(r, 10, {{0, 0, 22, 5, withAlpha(p.accent, .6f)}, {0, 12, 26, -10, withAlpha(p.accent, .75f)}});

  // The glass while it loads, then the photo covering the card.
  const auto rr = D2D1::RoundedRect(r.d2d(), 10, 10);
  dc->FillRoundedRectangle(rr, gfx_.solid(p.glassLight));
  dc->FillRoundedRectangle(rr, gfx_.linear({r.x, r.y, r.w, 90}, 180, {{0, rgba(255, 255, 255, p.sheen)}, {1, kClear}}).Get());
  if (look.back < 1)
    dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                         D2D1::IdentityMatrix(), look.back),
                  nullptr);
  if (look.out) {
  } else if (img && img->bmp) {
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
    Baked text = gfx_.label(L"Sin vista previa", 10, Weight::Regular, p.muted);
    const float top = r.cy() - (24 + 10 + text.h) / 2;
    gfx_.draw(icon, r.cx() - 12, top);
    gfx_.draw(text, std::round(r.cx() - text.w / 2), top + 34);
  } else {
    // A shimmer sweeps across while it loads.
    const float phase = float(std::fmod(t, 1.6) / 1.6);
    const float band = r.w * 2;
    for (int i = 0; i < 2; i++) {
      const float x0 = r.x - band + band * phase + band * i - band * 0.5f;
      const RectF b{x0, r.y, band, r.h};
      dc->FillRoundedRectangle(rr, gfx_.linear(b, 110, {{.2f, kClear}, {.4f, p.hover}, {.6f, kClear}}).Get());
    }
  }

  if (!look.out && clipOn(c)) drawClip(r);

  // Its name along the top and its format at the bottom left, as Ajustes has them.
  // Marked along with others: the accent around it and a check in its corner, which the name makes room for.
  const float mark = look.chosen ? 30.f : 0.f;
  if (look.chosen) {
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
  if (!look.out && settings_.showNames) {
    Baked name = gfx_.label(c.file.name, 11, Weight::Semibold, rgba(255, 255, 255), r.w - 16 - 14 - mark);
    const RectF nr{r.x + 8 + mark, r.y + 8 + (mark ? 1.5f : 0), name.w + 14, 21};
    dc->FillRoundedRectangle(D2D1::RoundedRect(nr.d2d(), 6, 6), gfx_.solid(rgba(0, 0, 0, .62f)));
    gfx_.draw(name, nr.x + 7, std::round(nr.cy() - name.h / 2));
  }
  if (!look.out && !settings_.hideFormat) {
    std::wstring format = c.file.ext;
    for (auto& ch : format) ch = (wchar_t)towupper(ch);
    if (format == L"JPEG") format = L"JPG";
    if (format == L"TIF") format = L"TIFF";
    Baked tag = gfx_.label(format, 11, Weight::Semibold, rgba(255, 255, 255));
    const RectF tr{r.x + 8, r.bottom() - 8 - 18, tag.w + 14, 18};
    dc->FillRoundedRectangle(D2D1::RoundedRect(tr.d2d(), 6, 6), gfx_.solid(rgba(0, 0, 0, .62f)));
    gfx_.draw(tag, tr.x + 7, std::round(tr.cy() - tag.h / 2));
  }
  if (!look.out && isVideo(c.file.ext)) {
    // How long a video is, at the bottom right (a play sign until that is known), and the orb that
    // comes out while the card lifts (.thumb-time, .thumb-play).
    const bool known = img && img->duration > 0;
    const Baked time = known ? gfx_.label(formatTime(img->duration), 11, Weight::Semibold, rgba(255, 255, 255), 0, true)
                             : gfx_.icon("play", 10, rgba(255, 255, 255), true, false);
    const float w = known ? time.w : 10;
    const RectF tr{r.right() - 8 - w - 14, r.bottom() - 8 - 18, w + 14, 18};
    dc->FillRoundedRectangle(D2D1::RoundedRect(tr.d2d(), 6, 6), gfx_.solid(rgba(0, 0, 0, .62f)));
    gfx_.draw(time, tr.x + 7, std::round(tr.cy() - (known ? time.h : 10) / 2));
    c.orb.go(look.hovered && !(clipOn(c) && clip_.playing) ? 1 : 0, 0.2, kCssEase);  // (none over one that plays)
    const float shown = float(c.orb.value(t));
    if (shown > 0.003f) {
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
  }
  if (look.back < 1) dc->PopLayer();
}

void Library::drawEmpty(double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const RectF content = contentRect();
  std::wstring text;
  switch (selected_.kind) {
    case TabKind::Recent: text = emptyRecents_; break;
    case TabKind::Favorites: text = L"Cero favoritos. Exigente, eh."; break;
    case TabKind::Album: text = L"Este álbum está vacío. Agregale fotos desde su menú."; break;
    case TabKind::Folder: text = L"No hay fotos en esta carpeta."; break;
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
  const float o = std::min(1.f, std::max(0.f, float(emptyIn_.progress(t)) * 1.6f));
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
  dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(b.x + .5f, b.y + .5f, b.right() - .5f, b.bottom() - .5f), 4.5f, 4.5f),
                           gfx_.solid(rgba(255, 255, 255, .45f * opacity)), 1);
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
    dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                         D2D1::IdentityMatrix(), o),
                  nullptr);
    gfx_.rectShadow({r.x, r.y + 1, r.w, r.h}, 2, p.shadow1);
    gfx_.rectShadow({r.x, r.y + 6, r.w, r.h}, 18, p.shadow2);
    const auto rr = D2D1::RoundedRect(r.d2d(), 12, 12);
    dc->FillRoundedRectangle(rr, gfx_.solid(withAlpha(p.glassStrong, 1 / .86f * .95f)));
    dc->FillRoundedRectangle(rr, gfx_.linear({r.x, r.y, r.w, 90}, 180, {{0, rgba(255, 255, 255, p.sheen)}, {1, kClear}}).Get());
    dc->FillRectangle(D2D1::RectF(r.x + 8, r.y + 1, r.right() - 8, r.y + 2), gfx_.solid(p.highlight));
    dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.x + .5f, r.y + .5f, r.right() - .5f, r.bottom() - .5f), 11.5f, 11.5f),
                             gfx_.solid(p.glassBorder), 1);
    dc->PopLayer();
  };
  const bool hot = hot_.kind == Hot::MenuItem, down = pressed_.kind == Hot::MenuItem;
  menu_.draw(gfx_, look, t, hot ? hot_.a : -1, hot ? hot_.b : -1, down ? pressed_.a : -1, down ? pressed_.b : -1);
}

void Library::drawField(TextField& f, bool focused, double t, bool invalid) {
  const Pal& p = pal(settings_.dark);
  const D2D1_COLOR_F danger = settings_.dark ? rgba(0xff, 0xb5, 0x9c) : rgba(0xa3, 0x36, 0x1c);
  ::drawField(gfx_, f, {p.glass, p.edge, p.accent, withAlpha(p.accent, .3f), p.text, p.accentSoft, danger}, focused, t,
              invalid, settings_.calm);
}

// The error banner over the photos (`.error-banner`): the danger's tint, its text and a close
// button, staying at the top while the photos scroll under it.
void Library::drawBanner(double t) {
  if (bannerH_ <= 0) return;
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const RectF b = bannerRect();
  const D2D1_COLOR_F danger = settings_.dark ? rgba(0xff, 0xb5, 0x9c) : rgba(0xa3, 0x36, 0x1c);
  const D2D1_COLOR_F soft = settings_.dark ? rgba(120, 40, 20, .35f) : rgba(255, 214, 196, .6f);
  const auto rr = D2D1::RoundedRect(b.d2d(), 8, 8);
  // backdrop-filter: blur(16px) over the photos: the sky's own glass stands in for it.
  dc->FillRoundedRectangle(rr, gfx_.solid(withAlpha(p.glassStrong, .9f)));
  dc->FillRoundedRectangle(rr, gfx_.solid(soft));
  dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(b.x + .5f, b.y + .5f, b.right() - .5f, b.bottom() - .5f), 7.5f, 7.5f),
                           gfx_.solid(p.edge), 1);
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
  gfx_.rectShadow({r.x, r.y + 1, r.w, r.h}, 2, p.shadow1);
  gfx_.rectShadow({r.x, r.y + 6, r.w, r.h}, 18, p.shadow2);
  const auto rr = D2D1::RoundedRect(r.d2d(), 8, 8);
  dc->FillRoundedRectangle(rr, gfx_.solid(withAlpha(p.glassStrong, 1 / .86f * .95f)));
  dc->FillRoundedRectangle(rr, gfx_.linear(r, 180,
                                           {{0, rgba(255, 255, 255, p.glossTop)},
                                            {.5f, rgba(255, 255, 255, p.glossMid)},
                                            {.5001f, kClear},
                                            {1, kClear}})
                                   .Get());
  dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.x + .5f, r.y + .5f, r.right() - .5f, r.bottom() - .5f), 7.5f, 7.5f),
                           gfx_.solid(p.glassBorder), 1);
  if (toastBusy_) {
    // .spinner, 14 px: a ring in the accent's tint with its top quarter in the accent.
    const D2D1_POINT_2F c{r.x + 1 + 18 + 8, r.cy()};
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
    // It turns once every 0.8 s (spin), and stands still with reduced motion.
    const float turn = gCalm ? 0.f : float(std::fmod(t / 0.8, 1.0) * 360);
    D2D1_MATRIX_3X2_F was;
    dc->GetTransform(&was);
    dc->SetTransform(D2D1::Matrix3x2F::Rotation(turn, c) * was);
    dc->DrawGeometry(arc.Get(), gfx_.solid(p.accent), 2);
    dc->SetTransform(was);
  } else {
    gfx_.draw(gfx_.icon("check", 16, p.text, false, false), r.x + 1 + 18, r.cy() - 8);
  }
  gfx_.draw(text, r.x + 1 + 18 + 16 + 10, std::round(r.cy() - text.h / 2));
}

// A dialog (`.modal`): the library blurs and darkens behind it, and the card pops in on the spring
// (modal-in: from 92 % and 10 px lower).
void Library::drawDialog(double t) {
  if (dialog_.kind == DialogKind::None) return;
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  layoutDialog();
  const RectF& r = dialog_.r;
  // The backdrop fades in over 0.2 s: the library blurred by 6 px, under a dark tint.
  const float fade = gCalm ? 1.f : float(std::min(1.0, std::max(0.0, (t - dialog_.in.start) / 0.2)));
  ID2D1BitmapBrush1* blurred = gfx_.backdrop();
  blurred->SetOpacity(fade);
  dc->FillRectangle(D2D1::RectF(0, 0, W, H), blurred);
  blurred->SetOpacity(1);
  dc->FillRectangle(D2D1::RectF(0, 0, W, H), gfx_.solid(rgba(5, 20, 35, .35f * fade)));
  if (dialog_.kind == DialogKind::Settings) {
    drawSettings(t);
    return;
  }
  const float e = float(dialog_.in.value(t));
  const float k = 0.92f + 0.08f * e;
  const float o = std::min(1.f, std::max(0.f, float(dialog_.in.progress(t)) * 2.2f));
  dc->SetTransform(around(r.cx(), r.cy(), k, 0, 10 * (1 - e)));
  dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                       D2D1::IdentityMatrix(), o),
                nullptr);
  gfx_.rectShadow({r.x, r.y + 1, r.w, r.h}, 2, p.shadow1);
  gfx_.rectShadow({r.x, r.y + 6, r.w, r.h}, 18, p.shadow2);
  const auto rr = D2D1::RoundedRect(r.d2d(), 12, 12);
  dc->FillRoundedRectangle(rr, gfx_.backdrop());
  dc->FillRoundedRectangle(rr, gfx_.solid(p.glassStrong));
  dc->FillRoundedRectangle(rr, gfx_.linear({r.x, r.y, r.w, 90}, 180, {{0, rgba(255, 255, 255, p.sheen)}, {1, kClear}}).Get());
  dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.x + .5f, r.y + .5f, r.right() - .5f, r.bottom() - .5f), 11.5f, 11.5f),
                           gfx_.solid(p.glassBorder), 1);
  const float x = r.x + 30, inner = r.w - 60;
  float y = r.y + 30;
  // The close button: from the keys it tints, glows and grows like the header's.
  auto closeButton = [&](const RectF& close) {
    const HotId id{Hot::DialogClose};
    const bool key = dialog_.keys && dialog_.focus == id;
    const float h = hoverOf(id, t);
    D2D1::Matrix3x2F world;
    dc->GetTransform(&world);
    if (key) {
      dc->SetTransform(D2D1::Matrix3x2F::Scale(1.08f, 1.08f, {close.cx(), close.cy()}) * world);
      keyGlow(close, 6, {{0, 0, 14, 1, withAlpha(p.accent, .45f)}});
      dc->FillRoundedRectangle(D2D1::RoundedRect(close.d2d(), 6, 6), gfx_.solid(p.accentSoft));
    } else if (h > 0) {
      dc->FillRoundedRectangle(D2D1::RoundedRect(close.d2d(), 6, 6), gfx_.solid(withAlpha(p.hover, h)));
    }
    gfx_.draw(gfx_.icon("x", 20, key ? p.accent : mix(p.muted, p.text, h), false, false), close.cx() - 10, close.cy() - 10);
    dc->SetTransform(world);
  };
  if (dialog_.kind == DialogKind::Help) {
    // It scrolls inside its glass, close button and all, with Chrono's own scroll bar.
    dc->PushAxisAlignedClip(r.d2d(), D2D1_ANTIALIAS_MODE_ALIASED);
    drawHelp(t, x, y - dialog_.scroll, inner);
    closeButton({r.right() - 12 - 32, r.y + 12 - dialog_.scroll, 32, 32});
    dc->PopAxisAlignedClip();
    if (dialog_.content > 0) {
      const float len = std::max(24.f, r.h * r.h / (r.h + dialog_.content));
      const RectF b{r.right() - 11, r.y + 3 + (r.h - 6 - len) * dialog_.scroll / dialog_.content, 8, len};
      const auto bar = D2D1::RoundedRect(b.d2d(), 4, 4);
      dc->FillRoundedRectangle(bar, gfx_.linear(b, 90, {{0, p.accentTop}, {1, p.accentBottom}}).Get());
      dc->FillRoundedRectangle(bar, gfx_.linear(b, 90, {{0, rgba(255, 255, 255, .65f)}, {.6f, rgba(255, 255, 255, .1f)}, {1, rgba(255, 255, 255, .1f)}}).Get());
      dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(b.x + .5f, b.y + .5f, b.right() - .5f, b.bottom() - .5f), 3.5f, 3.5f),
                               gfx_.solid(rgba(255, 255, 255, .45f)), 1);
    }
    dc->PopLayer();
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
    return;
  }
  const bool naming = dialog_.kind == DialogKind::Name, resizing = dialog_.kind == DialogKind::Resize;
  const std::wstring heading = naming     ? (dialog_.albumId.empty() ? L"Nuevo álbum" : L"Renombrar álbum")
                               : resizing ? L"Cambiar tamaño"
                                          : L"Eliminar álbum";
  Baked title = gfx_.label(heading, 20, Weight::Semibold, p.text);
  gfx_.draw(title, x, y + std::round((27 - title.h) / 2));
  y += 27 + 8;
  if (dialog_.kind != DialogKind::Delete) closeButton({r.right() - 12 - 32, r.y + 12, 32, 32});
  const bool fieldFocus = dialog_.focus.kind == Hot::DialogField;
  bool off = false;
  if (naming) {
    Baked label = gfx_.label(L"Nombre", 12, Weight::Semibold, p.text);
    gfx_.draw(label, x, y + std::round((16 - label.h) / 2));
    drawField(dialog_.field, fieldFocus, t, !dialog_.problem.empty());
    if (!dialog_.problem.empty()) {
      const D2D1_COLOR_F danger = settings_.dark ? rgba(0xff, 0xb5, 0x9c) : rgba(0xa3, 0x36, 0x1c);
      Baked problem = gfx_.text(dialog_.problem, 12, Weight::Regular, danger, false, false, inner);
      gfx_.draw(problem, x, dialog_.field.box.bottom() + 22 - 12);
    }
    off = dialog_.field.text.find_first_not_of(L" \t") == std::wstring::npos;
  } else if (resizing) {
    Baked line = gfx_.text(resizeLine(), 12, Weight::Regular, p.muted, false, false, inner);
    gfx_.draw(line, x, y);
    // .choice: a well with the three sizes; the one that matches the width carries a glass pill.
    const RectF& c = dialog_.choice;
    const auto well = D2D1::RoundedRect(c.d2d(), 8, 8);
    dc->FillRoundedRectangle(well, gfx_.solid(p.glass));
    dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(c.x + .5f, c.y + .5f, c.right() - .5f, c.bottom() - .5f), 7.5f, 7.5f),
                             gfx_.solid(p.edge), 1);
    static const int presets[3] = {25, 50, 75};
    const UINT width = resizeWidth();
    const float cw = (c.w - 8) / 3;
    int matched = -1;
    for (int i = 0; i < 3; i++)
      if (width && UINT(std::lround(dialog_.width * presets[i] / 100.0)) == width) matched = i;
    // .choice-indicator: it slides from the last size it marked; with none it hides, and shows
    // again where the next one is.
    if (matched >= 0 && matched != dialog_.lastOn) {
      if (dialog_.lastOn < 0) dialog_.at.set(matched);
      else dialog_.at.go(matched, 0.45, kSpring);
    }
    if (matched >= 0) dialog_.lastOn = matched;
    else dialog_.lastOn = -1;
    for (int i = 0; i < 3; i++) {
      const bool on = i == matched;
      const RectF slot{c.x + 4 + i * cw, c.y + 4, cw, 26};
      const RectF b{c.x + 4 + float(dialog_.at.value(t)) * cw, c.y + 4, cw, 26};
      if (on) {
        gfx_.rectShadow({b.x, b.y + 1, b.w, b.h}, 3, p.edge);
        const auto pill = D2D1::RoundedRect(b.d2d(), 6, 6);
        dc->FillRoundedRectangle(pill, gfx_.solid(p.glassStrong));
        dc->FillRoundedRectangle(pill, gfx_.linear(b, 180,
                                                   {{0, rgba(255, 255, 255, p.glossTop)},
                                                    {.5f, rgba(255, 255, 255, p.glossMid)},
                                                    {.5001f, kClear},
                                                    {1, kClear}})
                                           .Get());
        dc->FillRectangle(D2D1::RectF(b.x + 5, b.y + 1, b.right() - 5, b.y + 2), gfx_.solid(p.highlight));
        dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(b.x + .5f, b.y + .5f, b.right() - .5f, b.bottom() - .5f), 5.5f, 5.5f),
                                 gfx_.solid(p.glassBorder), 1);
      }
      const float h = hoverOf({Hot::DialogChoice, i}, t);
      // From the keys a choice takes the accent and its tint.
      const bool key = dialog_.keys && dialog_.focus == HotId{Hot::DialogChoice, i};
      if (key) {
        keyGlow(slot, 6, {{0, 0, 12, 0, withAlpha(p.accent, .3f)}});
        dc->FillRoundedRectangle(D2D1::RoundedRect(slot.d2d(), 6, 6), gfx_.solid(p.accentSoft));
      }
      Baked label = gfx_.label(std::to_wstring(presets[i]) + L" %", 11, Weight::Semibold,
                               key ? p.accent : on ? p.text : mix(p.muted, p.text, h));
      gfx_.draw(label, std::round(slot.cx() - label.w / 2), std::round(slot.cy() - label.h / 2));
    }
    const RectF& f = dialog_.field.box;
    Baked ancho = gfx_.label(L"Ancho", 12, Weight::Semibold, p.text);
    gfx_.draw(ancho, x, std::round(f.cy() - ancho.h / 2));
    drawField(dialog_.field, fieldFocus, t, false);
    const UINT high = width ? std::max<UINT>(1, UINT(std::lround(double(dialog_.height) * width / dialog_.width))) : 0;
    Baked tall = gfx_.label(L"× " + (width ? thousands(high) : std::wstring(L"—")) + L" px", 12, Weight::Regular, p.muted);
    gfx_.draw(tall, f.right() + 8, std::round(f.cy() - tall.h / 2));
    off = !width;
  } else {
    const Album* a = store().album(dialog_.albumId);
    const std::wstring text = L"«" + (a ? a->name : L"") + L"» se va de la biblioteca. Las fotos y los videos quedan donde están.";
    Baked body = gfx_.text(text, 12, Weight::Regular, p.muted, false, false, inner);
    gfx_.draw(body, x, y);
  }
  for (auto& g : regions_) {
    if (g.id.kind == Hot::DialogCancel) drawButton(g.r, L"Cancelar", false, g.id, t);
    if (g.id.kind == Hot::DialogOk) {
      // A button that cannot act shows at 35 % (button:disabled).
      if (off)
        dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                             D2D1::IdentityMatrix(), .35f),
                      nullptr);
      drawButton(g.r, dialogOk(), true, off ? HotId{Hot::None} : g.id, t);
      if (off) dc->PopLayer();
    }
  }
  dc->PopLayer();
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

void Library::drawTip(double t) {
  // Chrono's own tooltip, as in the viewer: a small dark pill under what the mouse rests on, or
  // above it near the bottom edge.
  if (!tipShown_ || tipText_.empty()) return;
  auto* dc = gfx_.dc();
  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  const Baked label = gfx_.text(tipText_, 11.5f, Weight::Regular, rgba(255, 255, 255), false, false, 0,
                                DWRITE_TEXT_ALIGNMENT_LEADING, 16);
  const float w = std::min(320.f, label.w + 20), h = 22;
  const RectF& a = tipAnchor_;
  const bool above = a.bottom() + 36 > H;
  const float x = std::min(std::max(a.cx(), w / 2 + 6), W - w / 2 - 6);
  const float y = above ? a.y - 6 - h : a.bottom() + 6;
  const float e = float(tipIn_.value(t));
  const float sc = 0.9f + 0.1f * e;
  dc->SetTransform(D2D1::Matrix3x2F::Translation(std::round(x - w / 2), std::round(y)) *
                   D2D1::Matrix3x2F::Scale(sc, sc, {x, above ? y + h : y}));
  const float opacity = std::min(1.f, std::max(0.f, e));
  const Shape shape{w, h, h / 2};
  gfx_.draw(gfx_.shadows(shape, {{0, 4, 12, -2, rgba(0, 0, 0, 0.35f)}}), 0, 0, opacity);
  dc->FillGeometry(gfx_.shapeGeometry(shape).Get(), gfx_.solid(rgba(16, 22, 30, 0.88f * opacity)));
  gfx_.draw(label, 10, std::round((h - label.h) / 2), opacity);
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}
