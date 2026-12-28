// Ajustes: a window of its own over the library (Chrono 1's Settings.svelte), its categories on the
// left like Windows' settings and the options of the one picked on the right, in parts under their
// names. Choices save as they are picked; a slider shows its value as it moves and saves when let go.
#include "library.h"

#include "actions.h"
#include "library_look.h"

namespace {

const struct {
  say::Text name;
  const char* icon;
} kPages[] = {{say::general, "settings_2"}, {say::library, "images"}, {say::viewer, "image"}};

constexpr float kSide = 211;           // the categories' column, with the window's border
constexpr float kSettingsRadius = 18;  // the window's corners

// CSS's `saturate()` on a color.
D2D1_COLOR_F saturate(D2D1_COLOR_F c, float s) {
  const float gray = (.213f * c.r + .715f * c.g + .072f * c.b) * (1 - s);
  return {gray + s * c.r, gray + s * c.g, gray + s * c.b, c.a};
}

RectF cellOf(const SettingRow& row, int b) {
  const float n = float(row.options.size());
  const RectF in{row.control.x + 4, row.control.y + 4, row.control.w - 8, row.control.h - 8};
  if (row.tall) return {in.x, in.y + 26 * b, in.w, 26};
  const float x = std::round(in.x + in.w / n * b);
  return {x, in.y, std::round(in.x + in.w / n * (b + 1)) - x, 26};
}

// Where a line of text goes in its box, which Chromium makes a little lower than the text's own.
float lineIn(float box, float text) { return std::floor((box - text) / 2 + .5f); }

// Where the middle of a slider's knob is.
float knobAt(const SettingRow& row, int value) {
  return row.control.x + 9 + (row.control.w - 18) * float(value - row.least) / float(row.most - row.least);
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// Its window

void Library::openSettings() {
  openDialog(DialogKind::Settings);
  dialog_.in.play(0, 1, 0.4, kSpring);
  dialog_.focus = {Hot::SetTab, 0};
  ajustes_ = {};
  ajustes_.page = -1;
  pickPage(0);
}

void Library::pickPage(int page) {
  if (ajustes_.page == page) return;
  ajustes_.page = page;
  ajustes_.scroll.set(0);
  // Its knobs and highlights start where they are.
  for (auto it = hovers_.begin(); it != hovers_.end();) it = it->first.rfind("set:", 0) == 0 ? hovers_.erase(it) : std::next(it);
  dirty_ = true;
}

void Library::changeSettings(const std::function<void(Settings&)>& change) {
  Settings next = loadSettings();
  change(next);
  saveSettings(next);
  applySettings();
  if (onSettings) onSettings();
}

// Makes the rows of a page: each with its name, what it shows and what it changes.
class Library::SettingRowMaker {
 public:
  explicit SettingRowMaker(Library& library) : lib_(library), rows_(library.ajustes_.rows), s_(library.settings_) {}

  void group(const wchar_t* name) { lib_.ajustes_.groups.push_back({name, rows_.size()}); }

  // A switch that is on while `field` is.
  void toggle(const wchar_t* name, bool Settings::*field, const wchar_t* help = L"") { addSwitch(name, field, false, help); }
  // A switch that is on while `field` is not (Animaciones on is `reduceMotion` off).
  void toggleOpposite(const wchar_t* name, bool Settings::*field, const wchar_t* help = L"") {
    addSwitch(name, field, true, help);
  }

  void choice(const wchar_t* name, std::vector<std::wstring> options, int marked, std::function<void(Settings&, int)> pick) {
    SettingRow r;
    r.kind = SettingRow::Kind::Choice;
    r.name = name;
    r.options = std::move(options);
    r.value = marked;
    r.change = [&lib = lib_, pick](int v) { lib.changeSettings([&](Settings& n) { pick(n, v); }); };
    rows_.push_back(std::move(r));
  }

  struct Slider {
    const wchar_t* name;
    int least, most, step;
    int value;  // as saved; while the mouse holds it, where it is
    const wchar_t* unit;
    bool off;   // it counts for nothing now
  };
  void slider(const Slider& spec, std::function<void(Settings&, int)> pick) {
    SettingRow r;
    r.kind = SettingRow::Kind::Slider;
    r.name = spec.name;
    r.least = spec.least;
    r.most = spec.most;
    r.step = spec.step;
    r.value = lib_.ajustes_.held == int(rows_.size()) ? lib_.ajustes_.heldValue : spec.value;
    r.unit = spec.unit;
    r.off = spec.off;
    r.change = [&lib = lib_, pick](int v) { lib.changeSettings([&](Settings& n) { pick(n, v); }); };
    rows_.push_back(std::move(r));
  }

  void button(const std::wstring& name, const std::wstring& help, const wchar_t* label, std::function<void(int)> press) {
    SettingRow r;
    r.kind = SettingRow::Kind::Button;
    r.name = name;
    r.help = help;
    r.options = {label};
    r.change = std::move(press);
    rows_.push_back(std::move(r));
  }

  SettingRow& last() { return rows_.back(); }
  const Settings& settings() const { return s_; }

 private:
  void addSwitch(const wchar_t* name, bool Settings::*field, bool opposite, const wchar_t* help) {
    SettingRow r;
    r.kind = SettingRow::Kind::Switch;
    r.name = name;
    r.help = help;
    r.value = s_.*field != opposite;
    r.change = [&lib = lib_, field](int) { lib.changeSettings([&](Settings& n) { n.*field = !(n.*field); }); };
    rows_.push_back(std::move(r));
  }

  Library& lib_;
  std::vector<SettingRow>& rows_;
  const Settings& s_;
};

void Library::settingRows() {
  ajustes_.rows.clear();
  ajustes_.groups.clear();
  SettingRowMaker add{*this};
  if (ajustes_.page == 0) generalRows(add);
  else if (ajustes_.page == 1) libraryRows(add);
  else viewerRows(add);
  auto& rows = ajustes_.rows;
  auto& groups = ajustes_.groups;
  for (size_t i = 0; i < groups.size(); i++) {
    groups[i].to = i + 1 < groups.size() ? groups[i + 1].from : rows.size();
    rows[groups[i].from].first = rows[groups[i].to - 1].last = true;
  }
}

void Library::generalRows(SettingRowMaker& add) {
  const Settings& s = add.settings();
  add.group(say::appearance());
  add.choice(say::languageRow(), {L"English", L"Español"}, int(s.language),
             [](Settings& n, int v) { n.language = Language(v); });
  add.choice(say::theme(), {say::system(), say::light(), say::dark()}, int(s.theme),
             [](Settings& n, int v) { n.theme = Settings::Theme(v); });
  add.toggleOpposite(say::animations(), &Settings::reduceMotion);
  add.toggleOpposite(say::dailyGreeting(), &Settings::skipIntro);
  add.group(say::sound());
  add.toggleOpposite(say::soundEffects(), &Settings::muteSounds);
  add.slider({say::volume(), 0, 100, 5, int(std::lround(s.soundVolume * 100)), say::percent(), s.muteSounds},
             [](Settings& n, int v) { n.soundVolume = v / 100.f; });
  add.last().change = [this, set = add.last().change](int v) {
    set(v);
    sound(Cue::Click);  // at the new volume
  };
  add.group(say::system());
  add.button(say::alwaysOpenWith(), ajustes_.failed, say::setUpInWindows(), [this](int) {
    sound(Cue::Click);
    ajustes_.failed = actions::defaultApps();
  });
}

void Library::libraryRows(SettingRowMaker& add) {
  const Settings& s = add.settings();
  add.group(say::window());
  add.choice(say::glassEffect(), {say::glassOff(), say::glassFrosted(), say::glassClear()},
             s.solidLibrary ? 0 : s.clearGlass ? 2 : 1,
             [](Settings& n, int v) {
               n.solidLibrary = v == 0;
               if (v) n.clearGlass = v == 2;
             });
  add.toggle(say::solidMaximized(), &Settings::solidMaximized);
  add.group(say::thumbnails());
  add.toggleOpposite(say::showFormat(), &Settings::hideFormat);
  add.toggle(say::showFileName(), &Settings::showNames);
  add.toggleOpposite(say::showWhole(), &Settings::cropThumbs);
  add.toggle(say::playOnHover(), &Settings::hoverVideos);
  add.group(say::startAndFolders());
  add.choice(say::startOn(), {say::recent(), say::favorites(), say::lastSeen()}, int(s.startTab),
             [](Settings& n, int v) { n.startTab = Settings::Start(v); });
  add.group(say::yourFolders());
  for (auto& path : store().folders) {
    add.button(nameOf(path), plainPath(path), say::remove(), [this, path](int) { removeFolder(path); });
    add.last().folder = true;
  }
  add.button(L"",
             store().folders.empty() ? say::noFoldersYet()
                                     : say::removingKeepsFiles(),
             say::addFolder(), [this](int) {
               // The new folder's row comes over it: the keys stay on the button.
               addFolder(false);
               layout();
               dialog_.focus = {Hot::SetButton, int(ajustes_.rows.size()) - 1};
               revealSetting(dialog_.focus);
             });
}

void Library::viewerRows(SettingRowMaker& add) {
  const Settings& s = add.settings();
  add.group(say::background());
  // One control: at 100 % the desktop is gone and the viewer sits on black (`opaque`).
  add.slider({say::dimBackground(), 30, 100, 5, s.opaque ? 100 : int(std::lround(s.dim * 100)), say::percent(), false},
             [](Settings& n, int v) {
               n.opaque = v >= 100;
               if (v < 100) n.dim = v / 100.f;
             });
  add.toggleOpposite(say::closeOnBackdrop(), &Settings::keepOnBackdrop);
  add.group(say::controls());
  add.choice(say::viewerButtons(), {say::controlsHide(), say::controlsStay()}, s.controlsAlways,
             [](Settings& n, int v) { n.controlsAlways = v == 1; });
  add.choice(say::mouseWheel(), {say::wheelZooms(), say::wheelNavigates()}, s.wheelNavigates,
             [](Settings& n, int v) { n.wheelNavigates = v == 1; });
  add.choice(say::doubleClick(), {say::focusMode(), say::wheelZooms()}, s.doubleClickZooms,
             [](Settings& n, int v) { n.doubleClickZooms = v == 1; });
  add.group(say::photos());
  add.toggle(say::fillSmall(), &Settings::fillSmall);
  add.slider({say::slideTime(), 2, 15, 1, s.slideSeconds, L" s", false},
             [](Settings& n, int v) { n.slideSeconds = v; });
  add.group(say::videos());
  add.toggleOpposite(say::autoplay(), &Settings::noAutoplay);
  add.choice(say::whenVideoEnds(), {say::stop(), say::repeat(), say::playNext()}, int(s.videoEnd),
             [](Settings& n, int v) { n.videoEnd = Settings::AfterEnd(v); });
  add.toggleOpposite(say::rememberPlace(), &Settings::noResume, say::longVideosOnly());
}

// ---------------------------------------------------------------------------------------------
// Where things are

void Library::layoutSettings() {
  settingRows();
  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  const float w = std::min(860.f, W - 48), h = std::min(640.f, H - 48);
  dialog_.r = {std::round((W - w) / 2), std::round((H - h) / 2), w, h};
  const RectF& r = dialog_.r;
  ajustes_.view = {r.x + kSide, r.y + 1, w - kSide - 1, h - 2};
  const RectF& view = ajustes_.view;
  // The scroll bar takes its 14 px from the page when it overflows.
  float bottom = placeSettings(view.w - 52) + 22;
  const bool scrolls = bottom > view.bottom() + .5f;
  if (scrolls) bottom = placeSettings(view.w - kScrollLane - 52) + 22;
  ajustes_.most = scrolls ? std::max(0.f, bottom - view.bottom()) : 0;
  if (ajustes_.scroll.to > ajustes_.most) ajustes_.scroll.set(ajustes_.most);
  const float up = std::round(float(ajustes_.scroll.value()));
  if (up <= 0) return;
  for (auto& g : ajustes_.groups) g.title.y -= up, g.r.y -= up;
  for (auto& row : ajustes_.rows) row.r.y -= up, row.control.y -= up, row.textY -= up;
}

// Each group under its name, its rows one under another, in a page `width` wide from the page's
// top; returns the bottom of the last group.
float Library::placeSettings(float width) {
  const RectF& view = ajustes_.view;
  const float x = view.x + 26;
  float y = view.y + 22 + 21 + 12;
  for (auto& g : ajustes_.groups) {
    g.title = {x + 4, y, width - 8, 15};
    y += 15 + 8;
    g.r = {x, y, width, 0};
    y += 1;
    for (size_t i = g.from; i < g.to; i++) {
      SettingRow& row = ajustes_.rows[i];
      placeSetting(row, {x, y, width, 0});
      y += row.r.h;
    }
    y += 1;
    g.r.h = y - g.r.y;
    y += 18;
  }
  return y - 18;
}

// A row from `at`'s top left, as wide as it: its text, and its control at the right, or under the
// name where the window is too narrow for both.
void Library::placeSetting(SettingRow& row, const RectF& at) {
  const float x = at.x, y = at.y, width = at.w;
  const float inner = width - 30;  // between the rows' own margins
  const float line = row.first ? 0.f : 1.f, icon = row.folder ? 32.f : 0.f;
  float cw = 38, ch = 22, value = 0;
  if (row.kind == SettingRow::Kind::Choice) {
    float widest = 0;
    for (auto& o : row.options) widest = std::max(widest, gfx_.measure(o, 11, Weight::Semibold).width);
    cw = (widest + 20) * row.options.size() + 8;
    ch = 34;
    row.tall = cw > inner;
    if (row.tall) cw = inner, ch = 8 + 26.f * row.options.size();
  } else if (row.kind == SettingRow::Kind::Slider) {
    value = 52;
    cw = std::min(190.f, inner - value);
  } else if (row.kind == SettingRow::Kind::Button) {
    cw = gfx_.textWidth(row.options[0], 12, Weight::Semibold) + 34;
    ch = 34;
  }
  row.textX = x + 15 + icon;
  row.textW = inner - icon - 16 - cw - value;
  const bool under = row.kind != SettingRow::Kind::Switch && row.textW < 100 &&
                     std::max(gfx_.textWidth(row.name, 12.5f, Weight::Semibold),
                              gfx_.textWidth(row.help, 11, Weight::Regular)) > row.textW;
  if (under) row.textW = inner - icon;
  row.nameH = textHeightIn(row.name, {12.5f, Weight::Semibold, 16.625f}, row.textW);
  row.helpH = textHeightIn(row.help, {11, Weight::Regular, 15}, row.textW);
  const float text = row.nameH + row.helpH + (row.nameH > 0 && row.helpH > 0 ? 2 : 0);
  const float content = under ? text + 8 + ch : std::max(text, ch);
  row.r = {x + 1, y, width - 2, std::max(52.f, line + 18 + content)};
  const float mid = y + line + (row.r.h - line) / 2;
  row.textY = mid - (under ? content : text) / 2;
  row.control = {under ? row.textX : std::round(x + width - 15 - value - cw),
                 std::floor((under ? row.textY + text + 8 : mid - ch / 2) + .5f), cw, ch};
}

// How tall a text is in whole lines of `font.line`, `width` wide; nothing when there is none.
float Library::textHeightIn(const std::wstring& text, const SettingFont& font, float width) {
  if (text.empty()) return 0.f;
  return std::floor(font.line * gfx_.measure(text, font.size, font.weight, std::max(1.f, width)).lines);
}

// Where the page's scroll bar runs, short of the window's rounded corners.
RectF Library::settingLane() const {
  const RectF& v = ajustes_.view;
  return {v.right() - 14, v.y + kSettingsRadius, 14, v.h - 2 * kSettingsRadius};
}

// The scroll bar's capsule, with the room around it.
RectF Library::settingThumb() const {
  const RectF lane = settingLane();
  const float len = std::max(24.f, lane.h * ajustes_.view.h / (ajustes_.view.h + ajustes_.most));
  return {lane.x, lane.y + (lane.h - len) * float(ajustes_.scroll.value()) / ajustes_.most, lane.w, len};
}

RectF Library::settingRect(const HotId& id) const {
  const RectF& r = dialog_.r;
  if (id.kind == Hot::SetTab) return {r.x + 11, r.y + 61 + 46 * id.a, 189, 44};
  if (id.kind == Hot::DialogClose) return {r.right() - 45, r.y + 13, 32, 32};
  if (id.a < 0 || id.a >= int(ajustes_.rows.size())) return {};
  const SettingRow& row = ajustes_.rows[id.a];
  if (id.kind == Hot::SetSwitch && row.kind == SettingRow::Kind::Switch) return row.r;
  if (id.kind == Hot::SetSlider && row.kind == SettingRow::Kind::Slider) return row.control;
  if (id.kind == Hot::SetButton && row.kind == SettingRow::Kind::Button) return row.control;
  if (id.kind == Hot::SetOption && row.kind == SettingRow::Kind::Choice && id.b < int(row.options.size())) return cellOf(row, id.b);
  return {};
}

void Library::settingRegions() {
  const RectF& v = ajustes_.view;
  // (What has scrolled out of the page takes no clicks.)
  auto add = [&](const HotId& id) {
    RectF r = settingRect(id);
    const float y0 = std::max(r.y, v.y), y1 = std::min(r.bottom(), v.bottom());
    if (y1 > y0) regions_.push_back({id, {r.x, y0, r.w, y1 - y0}, L""});
  };
  for (int i = 0; i < int(std::size(kPages)); i++) regions_.push_back({{Hot::SetTab, i}, settingRect({Hot::SetTab, i}), L""});
  for (int i = 0; i < int(ajustes_.rows.size()); i++) {
    const SettingRow& row = ajustes_.rows[i];
    if (row.off) continue;
    if (row.kind == SettingRow::Kind::Switch) add({Hot::SetSwitch, i});
    if (row.kind == SettingRow::Kind::Slider) add({Hot::SetSlider, i});
    if (row.kind == SettingRow::Kind::Button) add({Hot::SetButton, i});
    for (int b = 0; row.kind == SettingRow::Kind::Choice && b < int(row.options.size()); b++) add({Hot::SetOption, i, b});
  }
  if (ajustes_.most > 0) {
    regions_.push_back({{Hot::SetLane}, settingLane(), L""});
    regions_.push_back({{Hot::SetThumb}, settingThumb(), L""});
  }
  regions_.push_back({{Hot::DialogClose}, settingRect({Hot::DialogClose}), L""});
}

void Library::settingScroll(float y, bool smooth) {
  y = std::min(std::max(0.f, y), ajustes_.most);
  if (smooth) ajustes_.scroll.go(y, 0.18, kEase);
  else ajustes_.scroll.set(y);
  dirty_ = true;
}

// Scrolled into view as the browser does for the focus: out of sight it goes to the middle, cut by
// an edge it comes whole.
void Library::revealSetting(const HotId& id) {
  if (id.kind == Hot::SetTab || id.kind == Hot::DialogClose) return;
  const RectF r = settingRect(id), &v = ajustes_.view;
  if (r.w <= 0 || (r.y >= v.y && r.bottom() <= v.bottom())) return;
  const bool out = r.bottom() <= v.y || r.y >= v.bottom();
  const float by = out ? r.cy() - v.cy() : r.y < v.y ? r.y - v.y : r.bottom() - v.bottom();
  settingScroll(float(ajustes_.scroll.value()) + by, false);
}

// ---------------------------------------------------------------------------------------------
// The mouse and the keys

int Library::sliderAt(const SettingRow& row, float x) const {
  const float at = std::min(1.f, std::max(0.f, (x - row.control.x - 9) / (row.control.w - 18)));
  return row.least + int(std::lround(at * (row.most - row.least) / row.step)) * row.step;
}

// True when it was on a slider or the scroll bar, which follow the mouse until it lets go.
bool Library::settingPress(float x, float y) {
  if (dialog_.kind != DialogKind::Settings) return false;
  const HotId at = hitAt(x, y);
  if (at.kind == Hot::SetTab || at.kind == Hot::SetSwitch || at.kind == Hot::SetOption || at.kind == Hot::SetSlider ||
      at.kind == Hot::SetButton)
    dialog_.focus = at;
  if (at.kind == Hot::SetSlider) {
    const SettingRow& row = ajustes_.rows[at.a];
    // The knob keeps its place under the mouse; on the rail it jumps there.
    const float knob = knobAt(row, row.value);
    ajustes_.grab = std::fabs(x - knob) <= 9 ? x - knob : 0;
    ajustes_.held = at.a;
    ajustes_.heldValue = ajustes_.grab ? row.value : sliderAt(row, x);
  } else if (at.kind == Hot::SetThumb) {
    ajustes_.barHeld = true;
    ajustes_.grab = y - settingThumb().y;
  } else if (at.kind == Hot::SetLane) {
    // A click in the lane pages toward it.
    const float page = ajustes_.view.h * 0.9f;
    settingScroll(float(ajustes_.scroll.to) + (y < settingThumb().y ? -page : page), true);
  } else {
    return false;
  }
  dirty_ = true;
  return true;
}

bool Library::settingDrag(float x, float y) {
  if (ajustes_.held >= 0) {
    const int value = sliderAt(ajustes_.rows[ajustes_.held], x - ajustes_.grab);
    if (value != ajustes_.heldValue) dirty_ = true;
    ajustes_.heldValue = value;
    return true;
  }
  if (!ajustes_.barHeld) return false;
  const RectF lane = settingLane();
  settingScroll((y - ajustes_.grab - lane.y) * ajustes_.most / std::max(1.f, lane.h - settingThumb().h), false);
  return true;
}

bool Library::settingRelease() {
  const int at = ajustes_.held;
  if (at < 0 && !ajustes_.barHeld) return false;
  ajustes_.held = -1;
  ajustes_.barHeld = false;
  dirty_ = true;
  if (at < 0) return true;
  settingRows();  // with the value it has saved
  if (ajustes_.rows[at].value != ajustes_.heldValue) {
    auto change = ajustes_.rows[at].change;
    change(ajustes_.heldValue);
  }
  return true;
}

void Library::settingActivate(const HotId& id) {
  dialog_.focus = id;
  if (id.kind == Hot::SetTab) {
    pickPage(id.a);
    return;
  }
  if (id.a < 0 || id.a >= int(ajustes_.rows.size())) return;
  // (Copied: the rows are made again as the change shows.)
  const SettingRow& row = ajustes_.rows[id.a];
  auto change = row.change;
  if (id.kind != Hot::SetOption || row.value != id.b) change(id.b);
  if (id.kind == Hot::SetSwitch) sound(Cue::Click);  // (with Efectos de sonido now off, nothing sounds)
  dirty_ = true;
}

// The categories and the options are a column each: ↑ ↓ stay in theirs, → goes from a category
// into its options and ← back to it.
bool Library::settingKey(WPARAM vk) {
  HotId& f = dialog_.focus;
  std::vector<HotId> tabs, page;
  for (int i = 0; i < int(std::size(kPages)); i++) tabs.push_back({Hot::SetTab, i});
  for (int i = 0; i < int(ajustes_.rows.size()); i++) {
    const SettingRow& row = ajustes_.rows[i];
    if (row.off) continue;
    if (row.kind == SettingRow::Kind::Switch) page.push_back({Hot::SetSwitch, i});
    if (row.kind == SettingRow::Kind::Slider) page.push_back({Hot::SetSlider, i});
    if (row.kind == SettingRow::Kind::Button) page.push_back({Hot::SetButton, i});
    for (int b = 0; row.kind == SettingRow::Kind::Choice && b < int(row.options.size()); b++) page.push_back({Hot::SetOption, i, b});
  }
  auto go = [&](const HotId& to) {
    if (to.kind == Hot::None) return;
    f = to;
    if (f.kind == Hot::SetTab) pickPage(f.a);  // it shows as the keys reach it
    revealSetting(f);
  };
  const bool side = vk == VK_LEFT || vk == VK_RIGHT, arrows = side || vk == VK_UP || vk == VK_DOWN;
  const bool slider = f.kind == Hot::SetSlider && f.a < int(ajustes_.rows.size());
  dirty_ = true;
  if (slider && (side || vk == VK_HOME || vk == VK_END || vk == VK_PRIOR || vk == VK_NEXT)) {
    moveSlider(ajustes_.rows[f.a], vk);
    dialog_.keys = true;
    return true;
  }
  if (vk == VK_PRIOR || vk == VK_NEXT || vk == VK_HOME || vk == VK_END) {
    const float step = ajustes_.view.h * 0.875f;
    settingScroll(vk == VK_HOME ? 0 : vk == VK_END ? ajustes_.most : float(ajustes_.scroll.to) + (vk == VK_PRIOR ? -step : step), true);
    return true;
  }
  if (vk == VK_RETURN && slider) vk = VK_DOWN;  // it leaves the slider
  else if (vk == VK_RETURN || vk == VK_SPACE) {
    dialog_.keys = true;
    if (f.kind == Hot::DialogClose) {
      closeDialog();
      focusOn({Hot::Settings});
    } else if (!slider) {
      settingActivate(f);
    }
    return true;
  } else if (!arrows) {
    return true;
  }
  dialog_.keys = true;
  if (f.kind == Hot::SetTab && vk == VK_RIGHT) {
    // On the first row's marked choice, or its control.
    for (auto& id : page)
      if (id.kind != Hot::SetOption || ajustes_.rows[id.a].value == id.b) {
        go(id);
        break;
      }
  } else if (f.kind == Hot::SetTab) {
    go(beside(tabs, f, vk));
  } else {
    const HotId next = beside(page, f, vk);
    go(next.kind == Hot::None && vk == VK_LEFT ? HotId{Hot::SetTab, ajustes_.page} : next);
  }
  return true;
}

// A slider from the keys: ← → a step, RePág AvPág about a tenth of it, Inicio Fin its ends.
void Library::moveSlider(const SettingRow& row, WPARAM vk) {
  const int big = std::max(row.step, int(std::lround((row.most - row.least) / 10.0 / row.step)) * row.step);
  int to = row.value;
  if (vk == VK_LEFT) to -= row.step;
  if (vk == VK_RIGHT) to += row.step;
  if (vk == VK_NEXT) to -= big;
  if (vk == VK_PRIOR) to += big;
  if (vk == VK_HOME) to = row.least;
  if (vk == VK_END) to = row.most;
  to = std::min(row.most, std::max(row.least, to));
  auto change = row.change;  // (copied: the rows are made again as the change shows)
  if (to != row.value) change(to);
}

// ---------------------------------------------------------------------------------------------
// Drawing

// A part of a row on its way to a new place: it starts where it is when the page comes.
float Library::settingMove(const char* what, int row, float to, double duration, const Bezier& curve, double t) {
  auto [it, fresh] = hovers_.try_emplace("set:" + std::string(what) + std::to_string(row));
  if (fresh) it->second.set(to);
  else it->second.go(to, duration, curve);
  return float(it->second.value(t));
}

void Library::drawSettings(double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const RectF& r = dialog_.r;
  // What scrolled in under a still pointer lights up.
  if (ajustes_.scroll.active(t) && mouseX_ >= 0) mouseMove(mouseX_, mouseY_);

  // drop-panel: it drops in with a small bounce.
  const float e = float(dialog_.in.value(t));
  const D2D1::Matrix3x2F world = around(r.cx(), r.y + r.h * .4f, .9f + .1f * e, 0, -6 * (1 - e));
  dc->SetTransform(world);
  const float opacity = clamp01(e);
  const bool layered = opacity < 1;
  if (layered) pushOpacity(dc, opacity);
  drawSettingsGlass();
  drawSettingTabs(world, t);
  drawSettingsPage(t);
  drawSettingsClose(world, t);
  dc->DrawRoundedRectangle(hairline(r, kSettingsRadius), gfx_.solid(p.glassBorder), 1);
  if (layered) dc->PopLayer();
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

// Its glass follows the library's: the solid sky where the library has no glass, else the strong
// glass (or the light one, with Cristal) over the backdrop.
void Library::drawSettingsGlass() {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const RectF& r = dialog_.r;
  const auto rr = D2D1::RoundedRect(r.d2d(), kSettingsRadius, kSettingsRadius);
  keyGlow(r, kSettingsRadius, {{0, 1, 2, 0, p.shadow1}, {0, 6, 18, 0, p.shadow2}});
  if (solid()) {
    dc->FillRoundedRectangle(rr, gfx_.linear(r, 180, {{0, p.sky0}, {settings_.dark ? .55f : .5f, p.sky1}, {1, p.sky2}}).Get());
    dc->FillRoundedRectangle(rr, gfx_.radialEllipse(r.x, r.y + r.h * 1.05f, r.w * .6f, r.h * .5f,
                                                    {{0, p.glowB}, {.7f, withAlpha(p.glowB, 0)}})
                                     .Get());
    dc->FillRoundedRectangle(rr, gfx_.radialEllipse(r.x + r.w * .88f, r.y + r.h * -.05f, r.w * .7f, r.h * .55f,
                                                    {{0, p.glowA}, {.7f, withAlpha(p.glowA, 0)}})
                                     .Get());
  } else {
    // Over the backdrop, which its glass darkens once more, as WebView2 does with one glass inside another.
    dc->FillRoundedRectangle(rr, gfx_.solid(kDialogTint));
    dc->FillRoundedRectangle(rr, gfx_.solid(settings_.clearGlass ? p.glassLight : p.glassStrong));
  }
  dc->FillRoundedRectangle(rr, gfx_.linear({r.x, r.y, r.w, 90}, 180, {{0, rgba(255, 255, 255, p.sheen)}, {1, kClear}}).Get());
  dc->FillRectangle(D2D1::RectF(r.x + 14, r.y + 1, r.right() - 14, r.y + 2), gfx_.solid(p.highlight));
}

// The categories' column: its title, a tab for each page, and the version at its foot.
void Library::drawSettingTabs(const D2D1::Matrix3x2F& world, double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const RectF& r = dialog_.r;
  const float edge = r.x + kSide - 1;
  dc->FillRectangle(D2D1::RectF(edge, r.y + 1, edge + 1, r.bottom() - 1), gfx_.solid(p.edge));
  Baked title = gfx_.label(say::settings(), 18, Weight::Semibold, p.text);
  gfx_.draw(title, r.x + 21, r.y + 23 + lineIn(24, title.h));
  for (int i = 0; i < int(std::size(kPages)); i++) {
    const HotId id{Hot::SetTab, i};
    const RectF b = settingRect(id);
    const float k = settingMove("press", 100 + i, pressed_ == id && hot_ == id ? .96f : 1.f, 0.3, kSpring, t);
    dc->SetTransform(D2D1::Matrix3x2F::Scale(k, k, {b.cx(), b.cy()}) * world);
    drawSettingTab(i, b);
  }
  dc->SetTransform(world);
  Baked version = gfx_.label(L"v" + widen(CHRONO_VERSION), 11, Weight::Regular, p.muted);
  gfx_.draw(version, r.x + 21, r.bottom() - 34 + lineIn(15, version.h), .75f);
}

// A category: the page on show on a glass pill, the one under the mouse tinted, and its icon on the
// accent, paler while it is not on show.
void Library::drawSettingTab(int page, const RectF& b) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const HotId id{Hot::SetTab, page};
  const bool on = page == ajustes_.page, key = dialogKeyed(id), over = hot_ == id;
  const auto pill = D2D1::RoundedRect(b.d2d(), 9, 9);
  if (key) {
    keyGlow(b, 9, {{0, 0, 12, 0, withAlpha(p.accent, .3f)}});
    dc->FillRoundedRectangle(pill, gfx_.solid(p.accentSoft));
  } else if (on) {
    keyGlow(b, 9, {{0, 1, 3, 0, p.edge}});
    dc->FillRoundedRectangle(pill, gfx_.solid(p.glassStrong));
    dc->FillRoundedRectangle(pill, gloss(b).Get());
    dc->FillRectangle(D2D1::RectF(b.x + 7, b.y + 1, b.right() - 7, b.y + 2), gfx_.solid(p.highlight));
  } else if (over) {
    dc->FillRoundedRectangle(pill, gfx_.solid(p.hover));
  }
  if (on) dc->DrawRoundedRectangle(hairline(b, 9), gfx_.solid(p.glassBorder), 1);
  const RectF icon{b.x + 11, b.y + 9, 26, 26};
  const float pale = on ? 1.f : .8f;
  keyGlow(icon, 8, {{0, 1, 3, 0, withAlpha(p.edge, pale)}});
  dc->FillRoundedRectangle(D2D1::RoundedRect(icon.d2d(), 8, 8),
                           gfx_.linear(icon, 180,
                                       {{0, withAlpha(on ? p.accentTop : saturate(p.accentTop, .5f), pale)},
                                        {1, withAlpha(on ? p.accentBottom : saturate(p.accentBottom, .5f), pale)}})
                               .Get());
  gfx_.draw(gfx_.icon(kPages[page].icon, 15, rgba(255, 255, 255), false, false), icon.x + 6, icon.y + 6, pale);
  Baked name = gfx_.label(kPages[page].name(), 13, Weight::Semibold, key ? p.accent : on || over ? p.text : p.muted);
  gfx_.draw(name, icon.right() + 10, std::floor(b.cy() - name.h / 2 + 1));
}

// The page, within the window's rounded corners: its heading, and each group as a card of glass
// with its highlight, with no border and no lines between its rows.
void Library::drawSettingsPage(double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const RectF& r = dialog_.r;
  const RectF& v = ajustes_.view;
  ComPtr<ID2D1RoundedRectangleGeometry> inside;
  gfx_.factory()->CreateRoundedRectangleGeometry(
      D2D1::RoundedRect(D2D1::RectF(r.x + 1, r.y + 1, r.right() - 1, r.bottom() - 1), kSettingsRadius - 1, kSettingsRadius - 1),
      &inside);
  dc->PushLayer(D2D1::LayerParameters1(v.d2d(), inside.Get()), nullptr);
  const float up = std::round(float(ajustes_.scroll.value(t)));
  Baked heading = gfx_.label(kPages[ajustes_.page].name(), 16, Weight::Bold, p.text);
  gfx_.draw(heading, v.x + 26, v.y + 22 - up + lineIn(21, heading.h));
  for (auto& g : ajustes_.groups) {
    if (g.r.bottom() < v.y || g.title.y > v.bottom()) continue;
    Baked name = gfx_.label(g.name, 11.5f, Weight::Bold, p.muted);
    gfx_.draw(name, g.title.x, g.title.y + lineIn(15, name.h));
    dc->FillRoundedRectangle(D2D1::RoundedRect(g.r.d2d(), 12, 12), gfx_.solid(p.glass));
    dc->FillRectangle(D2D1::RectF(g.r.x + 10, g.r.y + 1, g.r.right() - 10, g.r.y + 2), gfx_.solid(p.highlight));
    for (size_t i = g.from; i < g.to; i++) drawSetting(ajustes_.rows[i], int(i), t);
  }
  if (ajustes_.most > 0) drawCapsule(settingThumb());
  dc->PopLayer();
}

// The close button stays over the page; it squishes while pressed, and grows from the keys.
void Library::drawSettingsClose(const D2D1::Matrix3x2F& world, double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const HotId close{Hot::DialogClose};
  const RectF x = settingRect(close);
  const bool key = dialogKeyed(close);
  const float h = hoverOf(close, t);
  const float k = settingMove("close", 0, pressed_ == close && hot_ == close ? .93f : key ? 1.08f : 1.f, 0.35, kSpring, t);
  dc->SetTransform(D2D1::Matrix3x2F::Scale(k, k, {x.cx(), x.cy()}) * world);
  drawButtonTint(x, key, h);
  gfx_.draw(gfx_.icon("x", 18, key ? p.accent : mix(p.muted, p.text, h), false, false), x.cx() - 9, x.cy() - 9);
  dc->SetTransform(world);
}

// A row: its name and the line under it, and its control. One that counts for nothing now shows at
// 45 %, its line too.
void Library::drawSetting(const SettingRow& row, int at, double t) {
  if (row.r.bottom() < ajustes_.view.y || row.r.y > ajustes_.view.bottom()) return;
  auto* dc = gfx_.dc();
  if (row.off) pushOpacity(dc, .45f);
  if (row.kind == SettingRow::Kind::Switch) drawSwitchRow(row, at, t);
  drawSettingText(row);
  switch (row.kind) {
    case SettingRow::Kind::Switch: drawSwitch(row, at, t); break;
    case SettingRow::Kind::Choice: drawChoice(row, at, t); break;
    case SettingRow::Kind::Slider: drawSlider(row, at, t); break;
    case SettingRow::Kind::Button: drawSettingButton(row, at, t); break;
  }
  if (row.off) dc->PopLayer();
}

// The whole row turns a switch, and lights up under the mouse or the keys, round only where it is
// the group's first or last.
void Library::drawSwitchRow(const SettingRow& row, int at, double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const RectF& r = row.r;
  const HotId id{Hot::SetSwitch, at};
  const float h = hoverOf(id, t);
  const bool key = dialogKeyed(id);
  if (key) keyGlow(r, 0, {{0, 0, 12, 0, withAlpha(p.accent, .3f)}});
  if (!key && h <= 0) return;
  dc->PushAxisAlignedClip(r.d2d(), D2D1_ANTIALIAS_MODE_ALIASED);
  const auto fill = D2D1::RoundedRect(D2D1::RectF(r.x, r.y - (row.first ? 0 : 20), r.right(), r.bottom() + (row.last ? 0 : 20)), 11, 11);
  dc->FillRoundedRectangle(fill, gfx_.solid(key ? p.accentSoft : withAlpha(p.hover, h)));
  dc->PopAxisAlignedClip();
}

// Its name, the line under it, and a folder's icon before them.
void Library::drawSettingText(const SettingRow& row) {
  const Pal& p = pal(settings_.dark);
  if (row.folder)
    gfx_.draw(gfx_.icon("folder", 16, p.text, false, false), row.textX - 32,
              std::round(row.textY + (row.nameH + 2 + row.helpH) / 2 - 8));
  float y = std::round(row.textY);
  if (row.nameH > 0) {
    Baked name = gfx_.text(row.name, 12.5f, Weight::Semibold, p.text, false, false, row.textW);
    gfx_.draw(name, row.textX, y + lineIn(row.nameH, name.h));
    y += row.nameH + 2;
  }
  if (row.helpH > 0) {
    Baked help = gfx_.text(row.help, 11, Weight::Regular, p.muted, false, false, row.textW);
    gfx_.draw(help, row.textX, y + lineIn(row.helpH, help.h));
  }
}

// A switch: its track in the accent while on, and a knob that slides with a bounce and stretches
// while pressed.
void Library::drawSwitch(const SettingRow& row, int at, double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const RectF& c = row.control;
  const HotId id{Hot::SetSwitch, at};
  const bool on = row.value != 0, down = pressed_ == id && hot_ == id;
  const auto track = D2D1::RoundedRect(c.d2d(), 11, 11);
  const float off = settingMove("track", at, on ? 0.f : 1.f, 0.2, kCssEase, t);
  if (on) dc->FillRoundedRectangle(track, gfx_.linear(c, 180, {{0, p.accentTop}, {1, p.accentBottom}}).Get());
  else dc->FillRoundedRectangle(track, gfx_.solid(withAlpha(p.edge, off)));
  gfx_.draw(gfx_.shadows({c.w, c.h, 11}, {{0, 1, 2, 0, rgba(0, 0, 0, .2f), true}}), c.x, c.y);
  const float x = c.x + 3 + settingMove("knob", at, on ? (down ? 11.f : 16.f) : 0.f, 0.4, kSpring, t);
  const float w = settingMove("wide", at, down ? 21.f : 16.f, 0.25, kSpring, t);
  const RectF knob{x, c.y + 3, w, 16};
  keyGlow(knob, 8, {{0, 1, 3, 0, rgba(0, 0, 0, .3f)}});
  // In the dark theme a white knob on a switch that is off outshone the ones that are on: it dims.
  const float dim = settings_.dark ? off : 0;
  dc->FillRoundedRectangle(D2D1::RoundedRect(knob.d2d(), 8, 8),
                           gfx_.linear(knob, 180,
                                       {{0, mix(rgba(255, 255, 255), rgba(0xa9, 0xaa, 0xb3), dim)},
                                        {1, mix(rgba(0xe6, 0xf1, 0xf8), rgba(0x8b, 0x8c, 0x96), dim)}})
                               .Get());
}

// .choice: a well with its options; a glass highlight slides to the marked one.
void Library::drawChoice(const SettingRow& row, int at, double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const RectF& c = row.control;
  D2D1::Matrix3x2F world;
  dc->GetTransform(&world);
  const auto well = D2D1::RoundedRect(c.d2d(), 8, 8);
  dc->FillRoundedRectangle(well, gfx_.solid(p.glass));
  gfx_.draw(gfx_.shadows({c.w - 2, c.h - 2, 7}, {{0, 1, 2, 0, p.edge, true}}), c.x + 1, c.y + 1);
  dc->DrawRoundedRectangle(hairline(c, 8), gfx_.solid(p.edge), 1);
  const float mark = settingMove("mark", at, float(row.value), 0.45, kSpring, t);
  RectF b = cellOf(row, 0);
  (row.tall ? b.y : b.x) += mark * (row.tall ? b.h : b.w);
  keyGlow(b, 6, {{0, 1, 3, 0, p.edge}});
  const auto pill = D2D1::RoundedRect(b.d2d(), 6, 6);
  dc->FillRoundedRectangle(pill, gfx_.solid(p.glassStrong));
  // Dark glass on a dark well hardly told the marked option from the rest: there it takes the gold.
  if (settings_.dark) dc->FillRoundedRectangle(pill, gfx_.solid(withAlpha(p.accent, .22f)));
  dc->FillRoundedRectangle(pill, gloss(b).Get());
  dc->FillRectangle(D2D1::RectF(b.x + 5, b.y + 1, b.right() - 5, b.y + 2), gfx_.solid(p.highlight));
  dc->DrawRoundedRectangle(hairline(b, 6), gfx_.solid(settings_.dark ? withAlpha(p.accent, .55f) : p.glassBorder), 1);
  for (int i = 0; i < int(row.options.size()); i++) {
    const HotId id{Hot::SetOption, at, i};
    const RectF cell = cellOf(row, i);
    const bool key = dialogKeyed(id);
    const float h = hoverOf(id, t);
    const float k = settingMove("press", at * 10 + i + 200, pressed_ == id && hot_ == id ? .93f : 1.f, 0.35, kSpring, t);
    dc->SetTransform(D2D1::Matrix3x2F::Scale(k, k, {cell.cx(), cell.cy()}) * world);
    if (key) {
      keyGlow(cell, 6, {{0, 0, 12, 0, withAlpha(p.accent, .3f)}});
      dc->FillRoundedRectangle(D2D1::RoundedRect(cell.d2d(), 6, 6), gfx_.solid(p.accentSoft));
    }
    Baked label = gfx_.label(row.options[i], 11, Weight::Semibold, key ? p.accent : i == row.value ? p.text : mix(p.muted, p.text, h));
    gfx_.draw(label, std::round(cell.cx() - label.w / 2), std::round(cell.cy() - label.h / 2));
    dc->SetTransform(world);
  }
}

// A slider: the rail fills with the accent up to the knob, the same glossy one as the switches',
// and its value goes at the right.
void Library::drawSlider(const SettingRow& row, int at, double t) {
  auto* dc = gfx_.dc();
  const Pal& p = pal(settings_.dark);
  const RectF& c = row.control;
  D2D1::Matrix3x2F world;
  dc->GetTransform(&world);
  const RectF rail{c.x, c.cy() - 3, c.w, 6};
  const float part = float(row.value - row.least) / float(row.most - row.least);
  const auto shape = D2D1::RoundedRect(rail.d2d(), 3, 3);
  dc->FillRoundedRectangle(shape, gfx_.solid(p.edge));
  dc->PushAxisAlignedClip(D2D1::RectF(rail.x, rail.y - 1, rail.x + rail.w * part, rail.bottom() + 1), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
  dc->FillRoundedRectangle(shape, gfx_.linear(rail, 180, {{0, p.accentTop}, {1, p.accentBottom}}).Get());
  dc->PopAxisAlignedClip();
  gfx_.draw(gfx_.shadows({rail.w, rail.h, 3}, {{0, 1, 2, 0, rgba(0, 0, 0, .2f), true}}), rail.x, rail.y);
  const float x = knobAt(row, row.value);
  const float k = settingMove("thumb", at, ajustes_.held == at ? 1.15f : 1.f, 0.3, kSpring, t);
  const RectF knob{x - 9, c.cy() - 9, 18, 18};
  dc->SetTransform(D2D1::Matrix3x2F::Scale(k, k, {knob.cx(), knob.cy()}) * world);
  if (dialogKeyed({Hot::SetSlider, at})) keyGlow(knob, 9, {{0, 0, 14, 1, withAlpha(p.accent, .45f)}});
  keyGlow(knob, 9, {{0, 1, 3, 0, rgba(0, 0, 0, .3f)}});
  dc->FillRoundedRectangle(D2D1::RoundedRect(knob.d2d(), 9, 9),
                           gfx_.linear(knob, 180, {{0, rgba(255, 255, 255)}, {1, rgba(0xe6, 0xf1, 0xf8)}}).Get());
  dc->SetTransform(world);
  Baked value = gfx_.label(std::to_wstring(row.value) + row.unit, 11.5f, Weight::Semibold, p.muted);
  gfx_.draw(value, std::round(c.right() + 52 - value.w), std::floor(c.cy() - (value.h + 1) / 2));
}

// A button, which squishes while pressed.
void Library::drawSettingButton(const SettingRow& row, int at, double t) {
  auto* dc = gfx_.dc();
  const RectF& c = row.control;
  D2D1::Matrix3x2F world;
  dc->GetTransform(&world);
  const HotId id{Hot::SetButton, at};
  const float k = settingMove("press", at, pressed_ == id && hot_ == id ? .93f : 1.f, 0.35, kSpring, t);
  dc->SetTransform(D2D1::Matrix3x2F::Scale(k, k, {c.cx(), c.cy()}) * world);
  drawButton(c, row.options[0], false, id, t);
  dc->SetTransform(world);
}
