// The library window (Chrono 1's Library.svelte): the sky, the glass L of the header and the side
// bar (Álbumes, Carpetas, Recientes and Favoritos), and the grid of the section on show.
#pragma once

#include "anim.h"
#include "bar_order.h"
#include "gfx.h"
#include "image.h"
#include "player.h"
#include "settings.h"
#include "shapes.h"
#include "sounds.h"
#include "store.h"
#include "thumbs.h"
#include "widgets.h"

#include <array>
#include <map>
#include <set>

constexpr wchar_t kLibraryClass[] = L"UMA.Chrono2.Library";
constexpr UINT WM_APP_LISTED = WM_APP + 4;  // lParam: Listed* (the window takes ownership)

enum class TabKind { Recent, Favorites, Album, Folder };

struct Tab {
  TabKind kind = TabKind::Recent;
  std::wstring id;  // an album's id or a folder's path
  std::wstring key() const;
  static Tab parse(const std::wstring& key);
  bool operator==(const Tab& o) const { return kind == o.kind && id == o.id; }
};

// What a worker found on disk: the library's files that still exist, how many photos each folder
// has (-1 while it cannot be read), and the folder on show listed.
struct Listed {
  uint64_t generation = 0;
  std::map<std::wstring, Entry> files;
  std::map<std::wstring, int> counts;
  std::wstring folder;
  bool folderOk = false;
  std::vector<Entry> folderFiles;
};

// What the mouse is on.
enum class Hot {
  None, Minimize, Maximize, Close, Toggle, Tab, AddAlbum, AddFolder, HideBar, Card, CardAction,
  Clear, AskCancel, AskClear, Sort, Size, MenuItem, ScrollThumb, ScrollLane,
  EditField, BannerClose, DialogField, DialogClose, DialogCancel, DialogOk, DialogBackdrop, DialogChoice, Help,
  BarTitle, BarThumb,
  // Ajustes: its button, its categories (a: which), and in a row (a) a switch, a choice's option (b),
  // a slider or a button; then its scroll bar.
  Settings, SetTab, SetSwitch, SetOption, SetSlider, SetButton, SetThumb, SetLane,
  // "Acerca de Chrono": the logo that opens it and its music's button.
  Logo, AboutMute
};
struct HotId {
  Hot kind = Hot::None;
  int a = -1, b = -1;
  bool operator==(const HotId& o) const { return kind == o.kind && a == o.a && b == o.b; }
  bool operator!=(const HotId& o) const { return !(*this == o); }
};
struct Region {
  HotId id;
  RectF r;
  std::wstring tip;
};

// A row of the side bar.
struct BarRow {
  HotId id;
  const char* icon;
  std::wstring label, count;
  Tab tab;  // for Hot::Tab
  RectF r;
  int block = -1;  // its block, in `barBlocks_`
};
struct BarTitle {
  std::wstring text;
  RectF r;
  bool plus = false;  // "Nuevo álbum" or "Agregar carpeta" sits on its line, as a small +
};
// A block of the bar (albums, folders, library): its name and its rows, held by the name.
struct BarBlock {
  std::wstring id;
  RectF r;
};
// How a row or a block of the bar is moving while the bar is reordered.
struct BarMotion {
  Tween shift{0};        // how far from its place it is drawn (px down)
  double bumpAt = -10;   // pushed aside, a small squashed bump toward where it goes
  bool bumpDown = false;
  double wobbleAt = -10;  // moved with the keys, it wobbles in its new place
  double leanAt = -10;    // at either end it only leans that way and back
  float lean = 0;
};

// A photo of the grid.
struct Card {
  Entry file;
  int at = 0;          // its place in the list
  double joined = 0;   // when it joined the list (its rise starts from there)
  double delay = 0;    // the rise's delay
  bool risen = false;  // a card that has risen, or never needed to
  Tween hover{0}, press{0}, shadow{0}, actions{0};
  Tween orb{0};  // a video's play orb, while the card lifts
  Tween gx{0}, pop{1}, fade{1};  // gliding to a new place along its row, or popping in on another
  float x = 0, y = 0;          // its place in the grid
  float w = 0, h = 0;          // its size: every card's the same, or its photo's shape in the mosaic
  float shape = 0;             // the mosaic: its photo's width for its height (0: not known yet)
  bool placed = false;
  uint64_t ticket = 0;
  Tween heart{1};  // the favorite's pop
  double ring = -10;
  Tween leave{0};  // popping away (taken out of Recientes or an album)
  bool leaving = false;
  // Marked along with others (Ctrl+clic): since when, which gives their order; 0 when it is not.
  uint64_t chosen = 0;
  // The card at rest, drawn once (bakeCards): its thumbnail and what else it was drawn from.
  Baked rest;
  ComPtr<IUnknown> restOf;
  std::array<float, 6> restKey{};
};

// A thumbnail on the graphics card.
struct ThumbImage {
  ComPtr<ID2D1Bitmap1> bmp;
  ComPtr<ID2D1BitmapBrush1> brush;
  float w = 0, h = 0;
  bool failed = false;
  bool rough = false;   // the small picture kept inside the photo, until its thumbnail comes
  double duration = 0;  // a video's, in seconds
  uint64_t used = 0;
};

// A dialog over the library: naming an album (folded bar, or "Nuevo álbum…" from a photo's
// menu) or confirming that one goes.
enum class DialogKind { None, Name, Delete, Resize, Help, Settings, About };
struct Dialog {
  DialogKind kind = DialogKind::None;
  std::wstring albumId;             // the album renamed or deleted
  std::vector<std::wstring> paths;  // the photos a new album starts with
  TextField field;
  std::wstring problem;  // why the name was refused
  std::wstring path;     // Cambiar tamaño: the photo, and its size
  UINT width = 0, height = 0;
  RectF choice;  // 25 %, 50 %, 75 %
  Tween in{0};
  RectF r;
  Tween at{0};      // the choice's pill, sliding to the size that matches (0.45 s on the spring)
  int lastOn = -1;
  HotId focus;        // what the keys are on inside it
  bool keys = false;  // opened or moved with the keys: the focus shows
  float scroll = 0, content = 0;  // Atajos de teclado scrolls inside its card
};

// A row of Ajustes: its name, maybe a line under it, and its control.
struct SettingRow {
  enum class Kind { Switch, Choice, Slider, Button } kind = Kind::Switch;
  std::wstring name, help;
  std::vector<std::wstring> options;  // a choice's; a button's name
  int value = 0;                      // a switch's 0 or 1, a choice's marked option, a slider's number
  std::function<void(int)> change;    // picks a value, or presses the button
  int least = 0, most = 0, step = 1;  // a slider's
  const wchar_t* unit = L"";
  bool off = false;                   // it counts for nothing now
  bool folder = false;                // one of Tus carpetas
  // Where it is, as it scrolls.
  RectF r, control;
  float textX = 0, textW = 0, textY = 0, nameH = 0, helpH = 0;
  bool first = false, last = false;   // in its group
  bool tall = false;                  // a choice too wide for the window: its options one under another
};
struct SettingGroup {
  const wchar_t* name = L"";
  size_t from = 0, to = 0;  // its rows
  RectF title, r;
};
// Ajustes while it is open (library_settings.cpp).
struct SettingsWindow {
  int page = 0;  // General, Biblioteca, Visor
  std::vector<SettingRow> rows;
  std::vector<SettingGroup> groups;
  RectF view;           // where the page shows
  float most = 0;       // how far it scrolls
  Tween scroll{0};
  int held = -1;        // the slider the mouse holds, its value so far, and where on its knob
  int heldValue = 0;
  float grab = 0;
  bool barHeld = false;  // the mouse holds the scroll bar, `grab` from its top
  std::wstring failed;  // Windows did not open its page
};

// The colors "Acerca de Chrono" and the intro share with the rest of the library (its palette is in
// library_draw.cpp).
struct Ink {
  D2D1_COLOR_F text, muted, glassStrong, glassBorder, highlight, hover, accent, accentSoft, shadow1, shadow2;
  float sheen;
};

class Library {
 public:
  bool create(bool offscreen = false);  // offscreen: test mode, never shown
  void finish() { gfx_.finish(); }
  // For the tests: of the cards in view, how many have no picture yet and how many only a rough one.
  void seen(int& cards, int& empty, int& rough) const;
  void capture(const std::wstring& png, bool alpha = false) {  // test mode: saves the next frame
    gfx_.captureNext(png, alpha);
    dirty_ = true;
  }
  // CHRONO2_REST: the frame saved is the next one that comes by itself, so a window at rest shows
  // what its frames of the header alone have left on screen.
  void captureAtRest(const std::wstring& png) { gfx_.captureNext(png, false); }
  bool capturing() const { return gfx_.capturing(); }
  void show();  // brings the window back (the viewer closed)
  void hide();  // a photo opens: one screen at a time
  void back() {  // the viewer it was hidden for is gone
    show();
    sound(Cue::ViewerClosed);
  }
  // The move to and from the viewer: where a photo's card is (lifted as it shows), the card
  // emptied and the library fading out as the photo leaves it, the library back under the viewer
  // (its card brought into view, and emptied when the photo flies back to it) fading in, the
  // card catching the photo, or showing its own again when the photo was let go on its way in.
  ScreenCard cardFor(const std::wstring& path);
  void flyOut(const std::wstring& path);
  ScreenCard showUnder(HWND viewer, const std::wstring& back);
  void catchPhoto(const std::wstring& path);
  void photoBack(const std::wstring& path);
  float windowOpacity() const { return float(windowFade_.value()); }  // test mode: what DirectComposition shows
  void close();
  HWND hwnd() const { return hwnd_; }
  bool visible() const { return hwnd_ && (offscreen_ || IsWindowVisible(hwnd_)); }
  bool wantsFrame();
  DWORD msUntilWake();
  // idle: a frame nothing asked for, drawn for the header's waves and the logo's clock.
  void render(bool wait = true, bool idle = false);
  // In front of the user (or a test's window): only then do the header's waves drift.
  bool front() const { return hwnd_ && (offscreen_ || GetForegroundWindow() == hwnd_); }
  void refresh();  // the library changed (a photo opened, a favorite...): read it again
  void sound(Cue cue) {
    syncSound();
    sounds::play(cue);
  }

  // A photo picked in the grid; the window around it is `files` (the section's list).
  std::function<void(const Entry& file)> onOpen;
  std::function<void(const Entry& file)> onEdit;  // opened with the editor out
  std::function<void(const Entry& file)> onWallpaper;  // opened with the wallpaper's frame out
  std::function<void(const Entry& a, const Entry& b)> onCompare;  // two marked photos, compared in the viewer
  std::function<void()> onClosed;
  std::function<void()> onSettings;  // Ajustes changed: a viewer on screen follows
  void applySettings();              // Ajustes or Windows' own changed

 private:
  static LRESULT CALLBACK proc(HWND, UINT, WPARAM, LPARAM);
  LRESULT handle(UINT msg, WPARAM wp, LPARAM lp);
  LRESULT hitTest(int x, int y);

  // Data.
  void onListed(Listed* l);
  void onThumb(Thumb* t);
  void pick(const Tab& tab);
  void rebuild(bool together);  // the list on show changed
  std::vector<Entry> filesOf(const Tab& tab) const;
  std::wstring titleOf(const Tab& tab) const;
  bool sortable() const;
  std::wstring orderOf(const Tab& tab) const;
  const wchar_t* orderName(const std::wstring& order) const;  // as the viewer's "Ordenar por" calls it
  void setOrder(const std::wstring& order);
  void setThumbs(const std::wstring& size);
  void toggleFavorite(int card);
  void takeOut(int card);
  void takeOutAll(const std::vector<std::wstring>& paths);
  // Several photos marked at once (Ctrl+clic, Mayús+clic for a run of them; Ctrl+Espacio and Ctrl+A
  // from the keys): their menu works on all of them, and with two it compares them in the viewer.
  uint64_t chosenClock_ = 0;
  WPARAM pressKeys_ = 0;  // Ctrl and Mayús as the mouse went down
  float pressX_ = 0, pressY_ = 0;  // where it went down
  WPARAM moveKeys_ = 0;            // the buttons held, while a mouse move is answered
  // A photo or a video carried out of the window to another program (library.cpp, dragOut).
  void dragOut(int card);
  bool draggingOut_ = false;
  std::vector<int> chosenCards() const;  // in the order they were marked
  void choose(int card, bool run);
  void chooseAll();
  bool clearChosen();
  bool compareChosen();
  std::vector<MenuItem> chosenItems();
  std::vector<MenuItem> photoMenu(int card);  // a photo's menu, or the marked photos' when it is one of them
  void showInFolder(const std::wstring& path);
  void save();

  // Layout and input.
  void layout();
  void layoutBar();
  void layoutGrid();
  float barWidth() const;
  // The mosaic (library_mosaic.cpp; Ajustes › Biblioteca › Miniaturas, "Mostrar las fotos enteras"): rows as
  // wide as the page, each photo in its own shape.
  bool mosaic() const { return !settings_.cropThumbs; }
  void layoutMosaic();
  void readShapes();          // each card's shape, as far as it is known
  void onShapes(Shapes::News* news);
  void relayMosaic();
  int cardToward(int at, WPARAM vk) const;  // the card that way, or -1
  bool rowStart(int at) const;
  bool topRow(int at) const;
  bool slim() const { return gfx_.widthDip() < 760; }    // a narrow window always folds the bar
  // The room around the section, its photos after the title row, and smaller cards in a narrow window.
  float padLeft() const { return slim() ? 12.f : 24.f; }
  float padRight() const { return slim() ? 16.f : 32.f; }
  float padTop() const { return slim() ? 20.f : 24.f; }
  float padBottom() const { return slim() ? 20.f : 32.f; }
  float titleEnd() const { return padTop() + 39; }
  RectF contentRect() const;
  float contentHeight() const;
  float maxScroll() const;
  void scrollTo(float y, bool smooth);
  HotId hitAt(float x, float y) const;
  bool inMenu(float x, float y) const;
  RectF bannerRect() const;
  void mouseMove(float x, float y);
  void mouseDown(float x, float y, WPARAM keys = 0);
  void mouseUp(float x, float y);
  void activate(const HotId& id);
  void openSortMenu(Hot owner);
  void openMenu(std::vector<MenuItem> items, float x, float y, bool end, Hot owner = Hot::None);
  void closeMenu();
  void contextMenu(float x, float y);
  std::vector<MenuItem> cardItems(int card);

  // The side bar's moves (library_bar.cpp): hiding into the header, folding to icons, scrolling,
  // and reordering it by dragging or with Alt and the arrows.
  void initBar();
  void toggleHidden();
  void toggleFolded();
  void tickBar(double t);  // ends a move, and moves what is dragged one frame
  bool barBusy(double t) const;
  double barProgress(double t) const;       // of the move, eased in and out (0 to 1)
  float barFront(double t) const;           // where the folding wave is
  float edgeFor(float front, float y) const;  // the bar's inner edge at a height, with the wave there
  float barReach(double t) const;           // how far down the bar reaches
  float barRound(double t) const;           // how round the header's lower left corner is
  float barFade(double t, const RectF& box, float room, bool icon) const;
  float foldMark(const RectF& box, float room) const;
  std::vector<std::pair<float, float>> cardSpots() const;
  void glideCards(const std::vector<std::pair<float, float>>& before, float edge,
                  const std::vector<bool>* placed = nullptr);
  void relayBar(const std::function<void()>& change);  // the photos glide to where it leaves them
  void barScrollTo(float y, bool smooth);
  void revealBar(const HotId& id);
  static std::wstring barId(const Tab& tab);
  std::vector<std::wstring> orderedIds(const std::wstring& group) const;
  void applyOrder(const std::wstring& group, const std::vector<std::wstring>& ids);
  std::vector<RectF> itemBoxes(const std::wstring& group) const;
  void lift(float x, float y);
  void dropCarried(bool cancel);
  bool keyMove(bool block, int delta);
  bool reordering(double t) const { return carry_ != nullptr || t < settleUntil_; }

  // Albums and folders (library_ui.cpp).
  void newAlbum(const std::vector<std::wstring>& paths = {});
  void renameAlbum(const std::wstring& id);
  void commitEdit();
  void cancelEdit();
  void toggleAlbum(const std::wstring& id, const std::wstring& path);
  void deleteAlbum(const std::wstring& id);
  void removeFolder(const std::wstring& path);
  void openDialog(DialogKind kind, const std::wstring& albumId = L"", const std::vector<std::wstring>& paths = {});
  void closeDialog();
  void submitDialog();
  void showError(const std::wstring& text);
  void notify(const std::wstring& text, bool busy = false);  // busy: stays, with a spinner
  void openResize(const std::wstring& path);
  void onAction(struct ActionDone* done);
  void changed();  // the library's data changed: save, list again, and redraw
  TextField* activeField();
  void layoutDialog();
  UINT resizeWidth() const;
  std::wstring dialogOk() const;  // the dialog's main button
  std::wstring resizeLine() const;
  float bannerHeight();
  float textHeight(const std::wstring& s, float width, float lineHeight);
  void addFolder(bool show);  // asks which, and shows it
  void requestThumbs();
  void restThumbs();
  ThumbImage* thumbOf(const Entry& e);
  void setTip(const Region* r);
  void hideTip();
  void updateCursor();

  // Drawing (library_draw.cpp).
  void drawSky();
  void drawFrame(double t);
  void drawTitlebar(double t);
  void drawHeader(double t);
  void drawBar(double t);
  void drawPill(const RectF& r, bool key);  // the highlight of the tab on show
  void drawBarRow(const BarRow& r, double t);
  void drawBarTitle(size_t i, double t);
  void drawGhost(double t);  // what is dragged, on its pane of glass
  D2D1::Matrix3x2F motionOf(const std::wstring& key, const RectF& box, double t) const;
  void drawContent(double t);
  float gridOffset(double t) const;
  void bakeCards(double t);
  void drawCard(Card& c, double t, float ox, float oy);
  struct CardLook {
    float lift = 0, shadow = 0, back = 1;
    bool hovered = false, picked = false, out = false, chosen = false;
  };
  void drawCardBody(Card& c, const RectF& r, ThumbImage* img, const CardLook& look, double t);
  void drawEmpty(double t);
  void drawScrollbar(double t);
  void drawCapsule(const RectF& lane, float opacity = 1);
  // The scroll bars of the photos and of the side bar show only while they scroll, are dragged or
  // have the mouse in their lane: they fade in (0.15 s) and, a second later, out (0.4 s).
  Tween scrollSeen_{0}, barSeen_{0};
  double scrollAt_ = -10, barScrolledAt_ = -10;
  void syncScrollbars(double t);
  void drawMenu(double t);
  void drawField(TextField& f, bool focused, double t, bool invalid);  // in the library's look
  void drawBanner(double t);
  void drawToast(double t);
  void drawDialog(double t);
  void drawTip(double t);
  void drawHelp(double t, float x, float y, float inner);
  float helpHeight(float inner);
  void keyGlow(const RectF& r, float radius, const std::vector<BoxShadow>& glow);  // what the keys reach glows
  RectF helpButton() const;
  RectF settingsButton() const;

  // Ajustes (library_settings.cpp): a window of its own over the library.
  void openSettings();
  void pickPage(int page);
  void changeSettings(const std::function<void(Settings&)>& change);
  void settingRows();      // what the page on show has
  void layoutSettings();
  void settingRegions();
  RectF settingRect(const HotId& id) const;
  void settingScroll(float y, bool smooth);
  void revealSetting(const HotId& id);
  bool settingPress(float x, float y);  // the mouse on a slider or the scroll bar
  bool settingDrag(float x, float y);
  bool settingRelease();
  void settingActivate(const HotId& id);
  bool settingKey(WPARAM vk);
  int sliderAt(const SettingRow& row, float x) const;
  RectF settingThumb() const;
  void drawSettings(double t);
  void drawSetting(const SettingRow& row, int at, double t);
  float settingMove(const char* what, int row, float to, double duration, const Bezier& curve, double t);

  // A video that plays on its card while the mouse rests on it (library_clip.cpp).
  void restOnCard();
  void clipTimer();
  void stopClip();
  void drawClip(const RectF& r);
  bool clipOn(const Card& c) const { return !clipPath_.empty() && clip_.ready() && c.file.path == clipPath_; }

  // The day's intro, "Acerca de Chrono", the logo that opens it, and the sounds (library_about.cpp).
  void startIntro();
  void tickIntro(double t);
  void leaveIntro(bool quick);  // a click or a key skips ahead
  bool introCovers() const { return intro_.up && !gCalm && intro_.leave < 0; }
  double joinTime() const;  // when a photo joins the list: the intro holds them back
  void drawIntro(double t);
  void openAbout();
  bool aboutUp(double t) const { return dialog_.kind == DialogKind::About || t - about_.leave < 0.25; }
  RectF aboutMute() const { return {about_.r.x + 13, about_.r.y + 13 - about_.scroll, 32, 32}; }
  RectF aboutClose() const { return {about_.r.right() - 45, about_.r.y + 13 - about_.scroll, 32, 32}; }
  bool aboutScroll(float by);
  void layoutAbout();
  void drawAbout(double t);
  RectF logoBox() const;
  void drawLogo(float x, double t);
  // A wordmark letter by letter: `pose` says where each one is, from its own center, and `hands`
  // how far the hours, the minutes and (the intro's alone) the seconds have turned.
  struct Letters;
  void drawLetters(Letters& mark, const struct WordmarkInfo& info, float x, float y, float height,
                   const std::function<D2D1::Matrix3x2F(int letter, D2D1_POINT_2F middle, float& opacity)>& pose,
                   std::initializer_list<float> hands);
  Ink ink() const;
  void syncSound();  // the theme, Sonidos and Volumen as they are now, and the music they leave

  // The keyboard (library_keys.cpp), as in Chrono 1: the arrows go everywhere, Tab does nothing.
  // On a photo of the grid the keys stand on it (`On`, as under the mouse), Enter picks it
  // (`Picked`: it glows and its buttons come out) and opens it the second time, and → goes into its
  // buttons (`Button`).
  enum class KeyMode { On, Picked, Button };
  bool keyDown(WPARAM vk, bool repeat);
  bool gridKey(WPARAM vk, bool repeat);
  bool controlKey(WPARAM vk);
  bool dialogKey(WPARAM vk);
  void focusCard(int at, KeyMode mode = KeyMode::On, int button = 0);
  void focusOn(const HotId& id);
  void letGo();
  int keyedCard();  // the photo the keys are on, or -1
  bool photoKey(const std::wstring& keys);  // a shortcut of the photo menu, for the photo the keys or the mouse are on
  bool toGrid();
  bool barEntry();
  std::vector<HotId> headerItems() const;
  std::vector<HotId> aboveItems() const;
  std::vector<HotId> barItems() const;
  std::vector<HotId> dialogItems() const;
  RectF rectOf(const HotId& id) const;
  HotId beside(const std::vector<HotId>& items, const HotId& from, WPARAM vk) const;
  HotId overhead(const RectF& from) const;
  void revealCard(int at);
  void pickFile();
  bool keyed(const HotId& id) const { return focus_ == id && focus_.kind != Hot::None; }
  int cardButtons() const;
  void drawWordmark(float x, float y, float height, double t, bool light = false);  // Bold, or Light
  ComPtr<ID2D1PathGeometry> frameOutline(double t) const;
  float hoverOf(const HotId& id, double t, double duration = 0.16);
  void drawButton(const RectF& r, const std::wstring& label, bool primary, const HotId& id, double t);
  void drawLink(const HotId& id, const char* icon, const std::wstring& label, bool chevron, double t);
  ID2D1Bitmap1* asset(int id);

  HWND hwnd_ = nullptr;
  Gfx gfx_;
  Thumbs thumbs_;
  Shapes shapes_;
  Settings settings_;
  bool dirty_ = true;
  bool bakeMore_ = false;  // cards still to draw at rest (bakeCards)
  bool maximized_ = false;
  bool offscreen_ = false;
  SettingsWindow ajustes_;
  // Its glass: the solid sky fading in over the translucent one (0.35 s).
  bool solid() const { return settings_.solidLibrary || (settings_.solidMaximized && maximized_); }
  Tween solidIn_{0};
  // The video on the card under the mouse: the one it rests on, the one that plays (once it rested
  // there), and the fade as it starts.
  Player clip_;
  std::wstring restPath_, clipPath_;
  Tween clipIn_{0};

  // Data.
  Tab selected_;
  std::map<std::wstring, Entry> files_;  // what exists of the library's files
  std::map<std::wstring, int> counts_;   // photos per folder
  std::vector<Entry> folderFiles_;       // the folder on show
  std::wstring folderListed_;
  bool folderListing_ = false;
  bool listed_ = false;
  uint64_t generation_ = 0;
  std::wstring emptyRecents_;

  // The grid.
  std::vector<Card> cards_;
  std::vector<Card> leaving_;  // popping away
  std::map<std::wstring, ThumbImage> thumbCache_;  // by thumbKey
  size_t wanted_ = 0;  // how many cards are close enough to the screen to have their thumbnail asked for
  std::map<std::wstring, std::wstring> lastThumb_;  // path -> the key its card showed last
  uint64_t useClock_ = 0, tickets_ = 0;
  std::vector<uint64_t> asked_;  // the tickets of the cards said to wait, as last told to thumbs_
  int around_ = 0;               // the first card on show, as last told to thumbs_
  bool aside_ = false;           // hidden for a viewer: until it is gone, nothing is made ahead of time
  bool rising_ = true;         // the window's first photos rise one by one
  double swapStart_ = -10;     // another tab: the whole grid rises at once
  // The move to and from the viewer.
  std::wstring outPath_;        // the card whose photo is out in the viewer: only its glass shows
  std::wstring catchPath_, backPath_;
  double catchAt_ = -10, backAt_ = -10;  // the card catching the photo, or showing its own again
  Tween windowFade_{1};         // the whole window's opacity (fading under the viewer and back)
  float shownOpacity_ = 1;
  float colWidth_ = 180, cardHeight_ = 206;
  int cols_ = 1;
  float gridTop_ = 0, gridHeight_ = 0;
  float scroll_ = 0;
  Tween scrollTween_{0};
  bool overflow_ = false;

  // The side bar.
  std::vector<BarTitle> barTitles_;
  std::vector<BarRow> barRows_;
  std::vector<BarBlock> barBlocks_;
  RectF foot_;
  Tween indicator_{0};  // from the top of the bar's contents, so scrolling doesn't slide it
  float indicatorH_ = 32;
  bool indicatorReady_ = false;
  // The bar as it is laid out. It follows the library's settings (`navHidden`, `navFolded`) except
  // while it moves: the photos take its room once it is gone, and give it before it comes.
  bool barHidden_ = false, barFolded_ = false;
  enum class BarMove { None, Hide, Show, Fold, Unfold };
  BarMove barMove_ = BarMove::None;
  double barMoveAt_ = -10;
  Tween pillIn_{1};            // the highlight popping back in with its new width
  std::vector<Tween> lineIn_;  // each group's thin line, drawn from its middle
  // The header follows where the bar is going: «» pops out, the logo slides into its place, and
  // the tab that brings the bar back drops in once it is gone.
  Tween brand_{0}, toggleSize_{1}, toggleShow_{1}, flip_{0}, tabSize_{0}, tabShow_{0};
  // The section's title and an empty section's words glide with the photos.
  Tween headX_{0}, headSize_{1}, headShow_{1}, emptyX_{0};
  Tween barScroll_{0};
  float barScrollMax_ = 0;
  // Reordering it: a press that may become a drag, what is being dragged (then flying home or
  // landing), and how the rest make way.
  struct BarPress {
    bool block;
    int at;  // the row, or the block
    float x, y;
  };
  std::unique_ptr<BarPress> barPress_;
  struct Carry {
    enum class Phase { Drag, Home, Land } phase = Phase::Drag;
    bool block = false;
    std::wstring group, key;           // the list it moves in; its key in `barMotion_`
    std::vector<std::wstring> ids;
    std::vector<bar_order::Slot> slots;
    int start = 0, at = 0;
    float step = 0;
    RectF box;                          // where it was lifted from
    float fromX = 0, fromY = 0, x = 0, y = 0, movedX = 0, movedY = 0;
    double speedX = 0, speedY = 0;
    bar_order::Jelly jelly;
    bar_order::Home home;
    bool out = false;
    Tween awaySize{1}, awayShow{1};
    float goalX = 0, goalY = 0;         // landing: where it goes, from `box`
    Tween landX{0}, landY{0};
    float scaleX = 1, scaleY = 1;       // as drawn; landing starts its wobble from them
    float drawX = 0, drawY = 0;
    double time = 0, since = 0;
  };
  std::unique_ptr<Carry> carry_;
  std::map<std::wstring, BarMotion> barMotion_;  // "t:" and a tab's id, or "b:" and a block's
  double settleUntil_ = -10;

  // The section's title row.
  bool asking_ = false;  // "¿Vaciar Recientes?"
  Tween askIn_{1};
  PopupMenu menu_;

  // An album's name typed in its row of the bar (`id` empty: a new album).
  struct Edit {
    bool active = false;
    std::wstring id;
    TextField field;
  } edit_;
  Dialog dialog_;
  std::wstring error_;  // the banner over the photos
  Tween errorIn_{1};
  float bannerH_ = 0;
  std::wstring toast_;  // a short notice at the bottom ("Ya está en «Viaje».")
  Tween toastIn_{0};
  bool toastShown_ = false;
  bool toastBusy_ = false;
  int caretPhase_ = -1;  // the caret blinks: a frame when it turns on or off

  // Input.
  std::vector<Region> regions_;
  HotId hot_, pressed_;
  std::map<std::string, Tween> hovers_;  // fades of hover backgrounds, by region
  // Ajustes, "Acerca de" and the shortcuts are drawn once ahead of time (warmDialogs).
  void warmDialogs();
  int warm_ = 0;         // the next one to draw; 5 once all are
  int warmWaited_ = 0;   // times it gave way to the user's own input
  float mouseX_ = -1, mouseY_ = -1;
  bool tracking_ = false, ncTracking_ = false;
  struct ScrollDrag {
    float startY, startScroll;
    bool bar = false;  // the side bar's, not the photos'
  };
  std::unique_ptr<ScrollDrag> scrollDrag_;
  int hoverCard_ = -1;

  // The keyboard.
  HotId focus_;  // what the keys are on (a card: {Card, i} or its button {CardAction, i, b})
  std::wstring keyPath_, lastCard_;  // the photo the keys are on, and the last one they were
  KeyMode keyMode_ = KeyMode::On;
  WPARAM nudged_ = 0;      // an arrow toward nothing, pressed once
  std::wstring nudgePath_;  // the photo leaning that way (6 px and back in 0.26 s, on the spring)
  double nudgeAt_ = -10;
  float nudgeX_ = 0, nudgeY_ = 0;
  bool keysLead_ = false;  // the keys have the grid: a resting pointer lifts no card
  HotId touched_;          // what the mouse last touched since the last key
  std::wstring touchedPath_;

  // Tooltip.
  std::wstring tipText_;
  RectF tipAnchor_;
  bool tipShown_ = false;
  double tipHiddenAt_ = -10;
  Tween tipIn_{1};

  // Pictures carried in the exe, and the wordmark's clock.
  std::map<int, ComPtr<ID2D1Bitmap1>> assets_;
  double startTime_ = 0;
  double waveTime_ = 0, waveSeen_ = 0;  // how long the header's waves have drifted, and the last frame's time
  // Drawn once and kept until the size, the scale or the theme change.
  Baked frameUnder_, wordmark_, avatar_, lightMark_;
  std::string frameKey_, wordmarkKey_, avatarKey_, lightMarkKey_;
  ComPtr<ID2D1PathGeometry> waveA_, waveB_;
  Tween emptyIn_{1};
  bool wasEmpty_ = false;

  // The day's intro: the veil, then the letters with the startup sound, then both leave.
  struct Intro {
    bool up = false;
    bool drawn = false;  // the veil has been on screen, with the letters ready to drop in
    double since = 0, go = -1, leave = -1, end = 0, fade = 0.45;
    Tween hands[3] = {Tween(0), Tween(0), Tween(0)};  // they spin from twelve to the time
    int second = -1;
  } intro_;
  // "Acerca de Chrono" (its own box and scroll, which it keeps while it leaves).
  struct About {
    double at = -10, leave = -10;
    RectF r;
    float scroll = 0, content = 0;
    std::vector<float> rows;  // the top of each paragraph, from the card's
  } about_;
  bool musicOff_ = false;  // its speaker, until Chrono closes
  struct Letters {
    std::string key;
    std::vector<Baked> baked;
  } introLetters_, logoLetters_;
  double waveAt_ = -10;  // the logo under the mouse: its letters wave once
  Tween logoPress_{1}, mutePress_{1}, closePress_{1};
  float pointerX_ = -1, pointerY_ = -1;  // where the mouse was last, for the photos' blip
};

// A tween's key in `hovers_`.
std::string hoverKey(const HotId& id);
constexpr UINT_PTR kTimerTip = 1, kTimerMenu = 2, kTimerToast = 3, kTimerClip = 8, kTimerWarm = 9, kTimerDrag = 10;
