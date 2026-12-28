// The library's welcome and its signature: the day's intro (Chrono 1's Intro.svelte), the logo with
// its letters that wave under the mouse, and "Acerca de Chrono" (About.svelte) with its music.
#include "library.h"

#include "actions.h"
#include "library_look.h"

#include <array>

#include "assets.inc"

namespace {

constexpr double kHeld = 1e12;  // `joined` of the photos while the intro holds them back

// CSS keyframes, with the curve over each stretch between two of them: {progress, value...}.
template <size_t N>
std::array<float, N> frames(double p, const Bezier& curve, std::initializer_list<std::pair<float, std::array<float, N>>> list) {
  auto prev = *list.begin();
  for (auto& f : list) {
    if (p < f.first) {
      const float k = ease(curve, (p - prev.first) / (f.first - prev.first));
      std::array<float, N> out;
      for (size_t i = 0; i < N; i++) out[i] = prev.second[i] + (f.second[i] - prev.second[i]) * k;
      return out;
    }
    prev = f;
  }
  return prev.second;
}

// Where the clock's hands are: hours, minutes and seconds, in degrees.
std::array<float, 3> clockHands() {
  SYSTEMTIME now;
  GetLocalTime(&now);
  const int s = now.wHour * 3600 + now.wMinute * 60 + now.wSecond;
  return {s % 43200 / 120.f, s % 3600 / 10.f, s % 60 * 6.f};
}

D2D1::Matrix3x2F pose(D2D1_POINT_2F middle, float sx, float sy, float dx, float dy, float turn = 0) {
  return D2D1::Matrix3x2F::Rotation(turn, middle) * D2D1::Matrix3x2F::Scale(sx, sy, middle) *
         D2D1::Matrix3x2F::Translation(dx, dy);
}

// "Acerca de Chrono", paragraph by paragraph (the divider is the one with no text).
struct Row {
  say::Text text;
  float size;
  Weight weight;
  float line;   // the line's height
  float above, below;
  enum { Text, Muted, Accent } ink;
  bool centered;
  double delay;
};
const Row kRows[] = {
    {say::aboutHello, 18, Weight::Bold, 28.8f, 0, 2, Row::Accent, true, .42},
    {say::aboutTranscend, 12.5f, Weight::Regular, 20, 0, 14, Row::Muted, true, .52},
    {say::aboutTribute, 15.5f, Weight::Semibold, 22.475f, 0, 9, Row::Text, false, .62},
    {say::aboutWhy, 13.5f, Weight::Regular, 21.6f, 0, 0, Row::Text, false, .72},
    {nullptr, 0, Weight::Regular, 30, 14, 12, Row::Accent, false, .82},
    {say::aboutAi, 12.5f, Weight::Regular, 20, 0, 9, Row::Muted, false, .94},
    {say::aboutBye, 14, Weight::Semibold, 21, 0, 9, Row::Accent, true, 1.04},
};
constexpr float kPad = 33, kOrb = 140, kMark = 46;  // the card's sides (with its border), the orb, the wordmark
constexpr float kAboutRadius = 22;                   // the card's corners

// The wordmark and the paragraphs come in one after another, as a card does: from 94 % and 14 px
// lower, fading in, on the spring. `since` is the time since it started; what is drawn while it
// lives comes in with it.
class Entrance {
 public:
  Entrance(ID2D1DeviceContext5* dc, const D2D1::Matrix3x2F& card, const RectF& box, double since) : dc_(dc) {
    const float q = ease(kSpring, since / .5);
    shown_ = clamp01(q);
    if (shown_ <= 0) return;
    dc->SetTransform(pose({box.cx(), box.cy()}, .94f + .06f * q, .94f + .06f * q, 0, 14 * (1 - q)) * card);
    if (shown_ < 1) pushOpacity(dc, shown_);
  }
  ~Entrance() {
    if (shown_ > 0 && shown_ < 1) dc_->PopLayer();
  }
  Entrance(const Entrance&) = delete;
  Entrance& operator=(const Entrance&) = delete;
  explicit operator bool() const { return shown_ > 0; }

 private:
  ID2D1DeviceContext5* dc_;
  float shown_ = 0;
};

}  // namespace

// ---------------------------------------------------------------------------------------------
// The sounds

void Library::syncSound() {
  sounds::follow(settings_);
  sounds::music(dialog_.kind == DialogKind::About && !musicOff_);
}

// ---------------------------------------------------------------------------------------------
// The wordmark, letter by letter

void Library::drawLetters(Letters& mark, const WordmarkInfo& info, float x, float y, float height,
                          const std::function<D2D1::Matrix3x2F(int, D2D1_POINT_2F, float&)>& poseOf,
                          std::initializer_list<float> hands) {
  auto* dc = gfx_.dc();
  const float k = height / info.height;
  const bool dark = settings_.dark;
  auto picture = [&](const GlyphPart& part) { return asset(dark ? part.dark : part.light); };
  auto box = [&](const GlyphPart& part) {
    return D2D1::RectF(part.x * k, part.y * k, (part.x + part.w) * k, (part.y + part.h) * k);
  };
  // The letters and the dot come first in the list, then the hands and their cap.
  int letters = 0;
  while (strcmp(info.parts[letters].name, "hour")) letters++;
  char key[96];
  sprintf_s(key, "%p %d %.2f %.1f", &info, dark, gfx_.scale(), height);
  if (mark.key != key) {
    mark.key = key;
    mark.baked.clear();
    for (int i = 0; i < letters; i++)
      mark.baked.push_back(gfx_.bake(info.width * k, height, 0, [&](ID2D1DeviceContext5* d) {
        if (ID2D1Bitmap1* bmp = picture(info.parts[i]))
          d->DrawBitmap(bmp, box(info.parts[i]), 1, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
      }));
  }
  D2D1::Matrix3x2F world;
  dc->GetTransform(&world);
  for (int i = 0; i < letters; i++) {
    const GlyphPart& part = info.parts[i];
    float opacity = 1;
    const auto at = poseOf(i, {x + (part.x + part.w / 2) * k, y + (part.y + part.h / 2) * k}, opacity) * world;
    if (opacity <= 0) continue;
    dc->SetTransform(at);
    gfx_.draw(mark.baked[i], x, y, opacity);
    if (strcmp(part.name, "o3")) continue;
    // The clock's hands travel with the first "o".
    static const char* names[] = {"hour", "minute", "second"};
    for (int j = letters; j < info.count; j++) {
      const GlyphPart& hand = info.parts[j];
      float angle = 0;
      bool shown = !strcmp(hand.name, "cap");
      for (size_t h = 0; h < hands.size(); h++)
        if (!strcmp(hand.name, names[h])) angle = hands.begin()[h], shown = true;
      ID2D1Bitmap1* bmp = shown ? picture(hand) : nullptr;
      if (!bmp) continue;
      dc->SetTransform(D2D1::Matrix3x2F::Translation(x, y) *
                       D2D1::Matrix3x2F::Rotation(angle, {x + (hand.x + hand.w / 2) * k, y + (hand.y + hand.h / 2) * k}) * at);
      dc->DrawBitmap(bmp, box(hand), opacity, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
    }
  }
  dc->SetTransform(world);
}

// ---------------------------------------------------------------------------------------------
// The logo, the button of "Acerca de Chrono"

RectF Library::logoBox() const {
  const WordmarkInfo& info = slim() ? kCondensedWordmark : kBoldWordmark;
  const float x = slim() ? 35.f : 79.f - 44.f * float(brand_.to);
  return {x - 2, 34 + 11, 2 + info.width * 34 / info.height + 6, 38};
}

void Library::drawLogo(float x, double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const HotId id{Hot::Logo};
  const bool key = keyed(id), on = hot_ == id;
  logoPress_.go(on && pressed_ == id ? 0.93 : 1, 0.35, kSpring);
  RectF box = logoBox();
  box.x = x - 2;
  const float press = float(logoPress_.value(t));
  if (press != 1) dc->SetTransform(D2D1::Matrix3x2F::Scale(press, press, {box.cx(), box.cy()}));
  if (key) {
    keyGlow(box, 10, {{0, 0, 14, 1, withAlpha(p.accent, .45f)}});
    dc->FillRoundedRectangle(D2D1::RoundedRect(box.d2d(), 10, 10), gfx_.solid(p.accentSoft));
  }
  // (The app's icon stood before the letters, as in Chrono 1: it was taken out.)
  // Under the mouse its letters wave once, one after another.
  if (!on || gCalm) waveAt_ = -10;
  else if (waveAt_ < 0) waveAt_ = t;
  if (waveAt_ < 0 && !slim()) {
    drawWordmark(x, box.y + 2, 34);
  } else {
    const auto hands = clockHands();
    drawLetters(logoLetters_, slim() ? kCondensedWordmark : kBoldWordmark, x, box.y + 2, 34,
                [&](int i, D2D1_POINT_2F middle, float&) {
                  const double q = waveAt_ < 0 ? 1 : (t - waveAt_ - i * 0.045) / 0.6;
                  const auto v = frames<2>(q, kSpring, {{0.f, {0, 0}}, {.35f, {-.09f, -3}}, {.65f, {.02f, 0}}, {1.f, {0, 0}}});
                  return pose(middle, 1, 1, 0, v[0] * 34, v[1]);
                },
                {hands[0], hands[1]});
  }
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

// ---------------------------------------------------------------------------------------------
// The day's intro

void Library::startIntro() {
  // Once a day, for the first library window of the day. (The hidden tests have it only on the day
  // they are given.)
  if (settings_.skipIntro || (actions::gDry && !GetEnvironmentVariableW(L"CHRONO2_TODAY", nullptr, 0))) return;
  const std::string day = sounds::localDay();
  if (store().introDay == widen(day)) return;
  store().introDay = widen(day);
  save();
  syncSound();
  sounds::prepareStartup();
  intro_ = {};
  intro_.up = true;
  intro_.since = now();
}

void Library::tickIntro(double t) {
  if (!intro_.up) return;
  // With Animaciones off there is no veil and no letters, only the day's sound, as in Chrono 1.
  if (intro_.go < 0 && intro_.leave < 0 && (intro_.drawn || gCalm)) {
    // The letters start on the frame the sound does. One that is not ready in time is left out
    // rather than played late.
    const bool ready = !settings_.muteSounds && sounds::startupReady();
    if (ready || settings_.muteSounds || t - intro_.since > 0.8) {
      intro_.go = t;
      if (ready) sound(Cue::Startup);
    }
  }
  if (gCalm) {
    if (intro_.go >= 0) leaveIntro(true), intro_.up = false;
    return;
  }
  if (intro_.go >= 0) {
    // The hands spin from twelve to the time, then go on with the seconds. They only go forward.
    if (const int second = int(t - intro_.go); second != intro_.second) {
      intro_.second = second;
      const auto to = clockHands();
      const bool spinning = t - intro_.go < 1.6;
      for (int i = 0; i < 3; i++) {
        double angle = std::floor(intro_.hands[i].to / 360) * 360 + to[i];
        if (angle < intro_.hands[i].to - 0.01) angle += 360;
        intro_.hands[i].go(angle, spinning ? 1.2 : 0.35, kSpring, spinning ? 0.35 : 0);
      }
    }
    if (intro_.leave < 0 && t - intro_.go >= 1.3) leaveIntro(false);
  }
  if (intro_.leave >= 0 && t >= intro_.end) intro_.up = false;
}

void Library::leaveIntro(bool quick) {
  if (!intro_.up) return;
  const double t = now();
  if (intro_.leave < 0) {
    intro_.leave = t;
    intro_.fade = quick ? 0.25 : 0.45;
    intro_.end = t + (quick ? 0.26 : 0.48);
    // The photos come in as the logo starts to fade.
    for (auto& c : cards_)
      if (c.joined == kHeld) c.joined = t;
    if (mouseX_ >= 0) mouseMove(mouseX_, mouseY_);
  } else if (quick) {
    intro_.end = std::min(intro_.end, t + 0.26);
  }
  dirty_ = true;
}

double Library::joinTime() const { return introCovers() ? kHeld : now(); }

void Library::drawIntro(double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  const double out = intro_.leave < 0 ? 0 : (t - intro_.leave) / intro_.fade;
  const float opacity = 1 - ease(kCssEase, out);
  if (opacity <= 0) return;
  if (opacity < 1) pushOpacity(dc, opacity);
  dc->FillRectangle(D2D1::RectF(0, 0, W, H), gfx_.backdrop());
  dc->FillRectangle(D2D1::RectF(0, 0, W, H), gfx_.solid(p.glassStrong));
  const double since = intro_.go < 0 ? -1 : t - intro_.go;
  if (since >= 0) {
    // A soft light behind the letters.
    const float g = ease(kEaseOut, since / 1.2), r = std::min(W, H) * .35f * (.7f + .3f * g);
    const RectF glow{W / 2 - r, H / 2 - r, 2 * r, 2 * r};
    dc->FillEllipse(D2D1::Ellipse({W / 2, H / 2}, r, r),
                    gfx_.radialCircle(glow, .5f, .5f, {{0, p.accentSoft}, {.65f, withAlpha(p.accentSoft, 0)}}, g).Get());
  }
  const float height = std::round(std::min(150.f, std::max(80.f, W * .11f)));
  const float width = kExtendedWordmark.width * height / kExtendedWordmark.height;
  const float grown = 1 + .06f * ease(kEase, out);
  if (grown != 1) dc->SetTransform(D2D1::Matrix3x2F::Scale(grown, grown, {W / 2, H / 2}));
  // Drawn unseen with the veil alone first, so the letters are ready when they start.
  drawLetters(introLetters_, kExtendedWordmark, std::round(W / 2 - width / 2), std::round(H / 2 - height / 2), height,
              [&](int i, D2D1_POINT_2F middle, float& shown) {
                if (i == 6) {
                  const auto v = frames<2>((since - .58) / .55, kSpring, {{0.f, {0, 0}}, {.6f, {1, 1.5f}}, {1.f, {1, 1}}});
                  shown = since < 0 ? 0 : clamp01(v[0]);
                  return pose(middle, v[1], v[1], 0, 0);
                }
                const auto v = frames<4>((since - i * .07 - .06) / .62, kSpring,
                                         {{0.f, {0, -.34f, .7f, .7f}},
                                          {.55f, {1, .03f, 1.04f, .95f}},
                                          {.78f, {1, -.01f, .99f, 1.02f}},
                                          {1.f, {1, 0, 1, 1}}});
                shown = since < 0 ? 0 : clamp01(v[0]);
                return pose(middle, v[2], v[3], 0, v[1] * height);
              },
              {float(intro_.hands[0].value(t)), float(intro_.hands[1].value(t)), float(intro_.hands[2].value(t))});
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
  if (opacity < 1) dc->PopLayer();
  if (!intro_.drawn) {
    intro_.drawn = true;
    intro_.since = t;
  }
}

// ---------------------------------------------------------------------------------------------
// "Acerca de Chrono"

void Library::openAbout() {
  sound(Cue::Click);
  openDialog(DialogKind::About);
  about_ = {};
  about_.at = now();
}

bool Library::aboutScroll(float by) {
  if (about_.content <= 0) return false;
  about_.scroll = std::max(0.f, std::min(about_.content, about_.scroll + by));
  dirty_ = true;
  return true;
}

void Library::layoutAbout() {
  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  const float w = std::min(470.f, W - 48), inner = w - 2 * kPad;
  float y = 1 + 28 + kOrb + 12 + kMark + 12;
  about_.rows.clear();
  for (auto& row : kRows) {
    y += row.above;
    about_.rows.push_back(y);
    float h = row.line;
    if (row.text) h *= gfx_.measure(row.text(), row.size, row.weight, inner, row.line).lines;
    y += h + row.below;
  }
  y += 24 + 1;
  const float h = std::min(y, H - 48);
  about_.content = y - h;
  about_.scroll = std::min(about_.scroll, about_.content);
  about_.r = {std::round((W - w) / 2), std::round((H - h) / 2), w, std::round(h)};
}

void Library::drawAbout(double t) {
  auto* dc = gfx_.dc();
  layoutAbout();
  const RectF& r = about_.r;
  const double age = gCalm ? 1e6 : t - about_.at;  // with Animaciones off everything stands in its place
  // It goes as it came, backwards: the card a little smaller, fading with its backdrop.
  const bool leaving = dialog_.kind != DialogKind::About;
  const float stay = leaving ? ease(kEase, 1 - (t - about_.leave) / 0.25) : 1.f;
  const float fade = ease(kCssEase, age / .2) * stay;

  // The backdrop: the library blurred by 6 px under a dark tint. The card's glass sees that tint
  // alone (in a browser a glass on another one sees no further than it), so it lies there twice.
  gfx_.endScene(true, 6, 1);
  drawDialogBackdrop(fade);

  const float in = ease(kSpring, age / .55);
  const auto card = pose({r.cx(), r.cy()}, (.92f + .08f * in) * (.94f + .06f * stay), (.92f + .08f * in) * (.94f + .06f * stay), 0,
                         10 * (1 - in) + 6 * (1 - stay));
  dc->SetTransform(card);
  pushOpacity(dc, clamp01(in) * fade);
  drawAboutGlass();

  // What it holds scrolls inside it in a short window, with no bar.
  const RectF inside{r.x + 1, r.y + 1, r.w - 2, r.h - 2};
  ComPtr<ID2D1RoundedRectangleGeometry> clip;
  gfx_.factory()->CreateRoundedRectangleGeometry(D2D1::RoundedRect(inside.d2d(), kAboutRadius - 1, kAboutRadius - 1), &clip);
  pushOpacity(dc, 1, clip.Get());
  if (!gCalm) drawAboutBubbles(inside, age);
  drawCreatorOrb(card, age);
  drawAboutText(card, age);
  if (!settings_.muteSounds)
    drawAboutButton({{Hot::AboutMute}, aboutMute(), musicOff_ ? "volume_x" : "volume_2", &mutePress_}, card, t);
  drawAboutButton({{Hot::DialogClose}, aboutClose(), "x", &closePress_}, card, t);
  dc->SetTransform(card);
  dc->PopLayer();
  dc->DrawRoundedRectangle(hairline(r, kAboutRadius), gfx_.solid(pal(settings_.dark).glassBorder), 1);
  dc->PopLayer();
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

// The card's glass: its shadow, the backdrop's tint again, the strong glass, its sheen and the
// highlight along its top.
void Library::drawAboutGlass() {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const RectF& r = about_.r;
  gfx_.draw(gfx_.shadows({r.w, r.h, kAboutRadius}, {{0, 1, 2, 0, p.shadow1}, {0, 6, 18, 0, p.shadow2}}), r.x, r.y);
  const auto outside = D2D1::RoundedRect(r.d2d(), kAboutRadius, kAboutRadius);
  dc->FillRoundedRectangle(outside, gfx_.solid(kDialogTint));
  dc->FillRoundedRectangle(outside, gfx_.solid(p.glassStrong));
  dc->FillRoundedRectangle(outside, gfx_.linear({r.x, r.y + 1, r.w, 90}, 180, {{0, rgba(255, 255, 255, p.sheen)}, {1, rgba(255, 255, 255, 0)}}).Get());
  const RectF inside{r.x + 1, r.y + 1, r.w - 2, r.h - 2};
  gfx_.draw(gfx_.shadows({inside.w, inside.h, kAboutRadius - 1}, {{0, 1, 0, 0, p.highlight, true}}), inside.x, inside.y);
}

// Soap bubbles rise behind it all, each with a slow sway.
void Library::drawAboutBubbles(const RectF& inside, double age) {
  auto* dc = gfx_.dc();
  struct Bubble {
    float left;  // %
    float size;
    float start;  // how far along it starts
    float rise, sway;  // how long it takes to rise, and to sway
  };
  static const Bubble bubbles[] = {{8, 18, 2, 13, 3.2f},   {22, 10, 7, 11, 2.6f}, {36, 26, 4, 16, 3.8f},
                                   {64, 14, 10, 12, 2.9f}, {78, 22, 1, 15, 3.5f}, {90, 12, 5, 12.5f, 2.7f},
                                   {50, 9, 8, 11.5f, 2.4f}};
  for (auto& b : bubbles) {
    const float s = b.size, rise = float(std::fmod((age + b.start) / b.rise, 1.0));
    const double sway = age / b.sway;
    const float back = float(std::fmod(sway, 1.0)), side = ease(kEaseInOut, int64_t(sway) % 2 ? 1 - back : back);
    const RectF o{inside.x + inside.w * b.left / 100 - 7 + 14 * side, inside.y - about_.scroll + inside.h - (inside.h + s) * rise, s, s};
    const auto circle = D2D1::Ellipse({o.cx(), o.cy()}, s / 2, s / 2);
    dc->FillEllipse(circle, gfx_.radialCircle({o.x + 1, o.y + 1, s - 2, s - 2}, .3f, .3f,
                                              {{0, rgba(255, 255, 255, .7f)},
                                               {.4f, rgba(150, 220, 255, .2f)},
                                               {.7f, rgba(120, 200, 255, .05f)}},
                                              .8f)
                                .Get());
    dc->DrawEllipse(D2D1::Ellipse({o.cx(), o.cy()}, s / 2 - .5f, s / 2 - .5f), gfx_.solid(rgba(255, 255, 255, .7f * .8f)), 1);
  }
}

// The creator hops into a glass orb and floats there.
void Library::drawCreatorOrb(const D2D1::Matrix3x2F& card, double age) {
  auto* dc = gfx_.dc();
  const RectF& r = about_.r;
  const auto hop = frames<4>((age - .1) / .7, kSpring, {{0.f, {0, 60, .6f, .6f}}, {.6f, {1, -8, 1.05f, .95f}}, {1.f, {1, 0, 1, 1}}});
  float bob = 0;
  if (!gCalm && age > 1) {
    const double q = std::fmod((age - 1) / 3, 1.0) * 2;
    bob = -7 * ease(kEaseInOut, q < 1 ? q : 2 - q);
  }
  const RectF o{std::round(r.cx() - kOrb / 2), r.y - about_.scroll + 29, kOrb, kOrb};
  dc->SetTransform(pose({o.cx(), o.cy()}, hop[2], hop[3], 0, hop[1] + bob) * card);
  const float shown = clamp01(hop[0]);
  if (shown < 1) pushOpacity(dc, shown);
  const auto circle = D2D1::Ellipse({o.cx(), o.cy()}, kOrb / 2, kOrb / 2);
  gfx_.draw(gfx_.shadows({kOrb, kOrb, kOrb / 2}, {{0, 12, 30, 0, rgba(0, 40, 80, .3f)}}), o.x, o.y);
  const RectF glass{o.x + 1, o.y + 1, kOrb - 2, kOrb - 2};
  dc->FillEllipse(circle, gfx_.radialCircle(glass, .5f, 1.2f, {{0, rgba(120, 220, 255, .6f)}, {.7f, rgba(17, 115, 196, .25f)}}).Get());
  gfx_.draw(gfx_.shadows({glass.w, glass.h, glass.w / 2}, {{0, 1, 1, 0, rgba(255, 255, 255, .8f), true},
                                                           {0, -10, 18, -10, rgba(160, 220, 255, .7f), true}}),
            glass.x, glass.y);
  dc->DrawEllipse(D2D1::Ellipse({o.cx(), o.cy()}, kOrb / 2 - .5f, kOrb / 2 - .5f), gfx_.solid(rgba(255, 255, 255, .75f)), 1);
  const float s = glass.w * 1.18f;
  if (ID2D1Bitmap1* avatar = asset(kAssetCreatorAvatar))
    dc->DrawBitmap(avatar, RectF{o.cx() - s / 2, glass.y - glass.w * .08f, s, s}.d2d(), 1, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
  const RectF gloss{glass.x + glass.w * .2f, glass.y + glass.w * .07f, glass.w * .46f, glass.w * .2f};
  dc->FillEllipse(D2D1::Ellipse({gloss.cx(), gloss.cy()}, gloss.w / 2, gloss.h / 2),
                  gfx_.linear(gloss, 180, {{0, rgba(255, 255, 255, .65f)}, {1, rgba(255, 255, 255, 0)}}).Get());
  if (shown < 1) dc->PopLayer();
}

// The wordmark, then the paragraphs and the divider, each coming in after the one before.
void Library::drawAboutText(const D2D1::Matrix3x2F& card, double age) {
  const Pal& p = pal(settings_.dark);
  const RectF& r = about_.r;
  const float x = r.x + kPad, inner = r.w - 2 * kPad, top = r.y - about_.scroll;
  const float markW = kLightWordmark.width * kMark / kLightWordmark.height;
  const RectF mark{std::round(r.cx() - markW / 2), std::round(top + 29 + kOrb + 12), markW, kMark};
  if (Entrance entrance{gfx_.dc(), card, mark, age - .3}) drawWordmark(mark.x, mark.y, kMark, true);
  for (size_t i = 0; i < std::size(kRows); i++) {
    const Row& row = kRows[i];
    const float y = std::round(top + about_.rows[i]);
    const D2D1_COLOR_F color = row.ink == Row::Accent ? p.accent : row.ink == Row::Muted ? p.muted : p.text;
    if (row.text) {
      const Baked text = gfx_.text(row.text(), row.size, row.weight, color, false, false, inner,
                                   row.centered ? DWRITE_TEXT_ALIGNMENT_CENTER : DWRITE_TEXT_ALIGNMENT_LEADING, row.line);
      if (Entrance entrance{gfx_.dc(), card, {x, y, inner, text.h}, age - row.delay}) gfx_.draw(text, x, y);
      continue;
    }
    const RectF line{x, y, inner, 30};
    if (Entrance entrance{gfx_.dc(), card, line, age - row.delay}) drawAboutDivider(line, age);
  }
}

// A wavy line draws itself to each side from a little robot, which sets the note on the AI apart.
void Library::drawAboutDivider(const RectF& line, double age) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const float x = line.x, y = line.y, inner = line.w;
  D2D1::Matrix3x2F world;
  dc->GetTransform(&world);
  const float drawn = 140 * ease(kEaseOut, (age - .95) / .8);
  const float w = (inner - 30 - 16) / 2;
  ComPtr<ID2D1PathGeometry> wave;
  gfx_.factory()->CreatePathGeometry(&wave);
  ComPtr<ID2D1GeometrySink> s;
  wave->Open(&s);
  s->BeginFigure({0, 5}, D2D1_FIGURE_BEGIN_HOLLOW);
  for (int k = 0; k < 8; k++)
    s->AddQuadraticBezier(D2D1::QuadraticBezierSegment({k * 15 + 7.5f, k % 2 ? 10.f : 0.f}, {k * 15 + 15.f, 5}));
  s->EndFigure(D2D1_FIGURE_END_OPEN);
  s->Close();
  for (int side = 0; side < 2 && drawn > 0; side++) {
    // (A dash longer than the line, let out from the robot's end; both are in strokes' widths.)
    const float dashes[] = {140 / 1.6f, 140 / 1.6f};
    const float offset = (side ? 140 - drawn : drawn - 140) / 1.6f;
    ComPtr<ID2D1StrokeStyle> style;
    gfx_.factory()->CreateStrokeStyle(
        D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_MITER,
                                    10, D2D1_DASH_STYLE_CUSTOM, offset),
        dashes, 2, &style);
    dc->SetTransform(D2D1::Matrix3x2F::Scale(w / 120, 1) *
                     D2D1::Matrix3x2F::Translation(side ? x + inner - w : x, y + 10) * world);
    dc->PushAxisAlignedClip(D2D1::RectF(0, 0, 120, 10), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);  // (as an SVG's box does)
    dc->DrawGeometry(wave.Get(), gfx_.solid(withAlpha(p.accent, .55f)), 1.6f, style.Get());
    dc->PopAxisAlignedClip();
  }
  const auto pop = frames<2>((age - .85) / .5, kSpring, {{0.f, {0, 0}}, {.6f, {1, 1.5f}}, {1.f, {1, 1}}});
  const RectF b{about_.r.cx() - 15, y, 30, 30};
  dc->SetTransform(pose({b.cx(), b.cy()}, pop[1], pop[1], 0, 0) * world);
  const float shown = clamp01(pop[0]);
  if (shown > 0) {
    dc->FillEllipse(D2D1::Ellipse({b.cx(), b.cy()}, 15, 15),
                    gfx_.linear(b, 160, {{0, rgba(255, 255, 255, .34f)}, {1, rgba(255, 255, 255, .08f)}}, shown).Get());
    gfx_.draw(gfx_.shadows({28, 28, 14}, {{0, 1, 0, 0, p.highlight, true}}), b.x + 1, b.y + 1, shown);
    dc->DrawEllipse(D2D1::Ellipse({b.cx(), b.cy()}, 14.5f, 14.5f), gfx_.solid(withAlpha(p.glassBorder, shown)), 1);
    gfx_.draw(gfx_.icon("bot", 17, p.accent, false, false), std::round(b.cx() - 8.5f), std::round(b.cy() - 8.5f), shown);
  }
  dc->SetTransform(world);
}

// The speaker that silences the music, only while there are sounds, or the close button. It
// squishes while pressed, and from the keys it tints, glows and grows.
void Library::drawAboutButton(const AboutButton& button, const D2D1::Matrix3x2F& card, double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const HotId& id = button.id;
  const RectF& b = button.box;
  const bool key = dialog_.kind == DialogKind::About && dialogKeyed(id);
  button.press->go(hot_ == id && pressed_ == id ? 0.93 : 1, 0.35, kSpring);
  const float h = hoverOf(id, t), k = float(button.press->value(t)) * (key ? 1.08f : 1);
  dc->SetTransform(pose({b.cx(), b.cy()}, k, k, 0, 0) * card);
  drawButtonTint(b, key, h);
  gfx_.draw(gfx_.icon(button.icon, 20, key ? p.accent : mix(p.muted, p.text, h), false, false), b.cx() - 10, b.cy() - 10);
}
