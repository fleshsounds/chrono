// The floating photo viewer: a transparent window over the work area with the desktop darkened
// behind the photo, as in Picasa 3 and Chrono 1. Logic in viewer.cpp, drawing in viewer_draw.cpp.
#pragma once

#include "anim.h"
#include "edit.h"
#include "gfx.h"
#include "giant.h"
#include "image.h"
#include "media.h"
#include "player.h"
#include "settings.h"
#include "widgets.h"

#include <optional>

#include <map>

constexpr wchar_t kViewerClass[] = L"UMA.Chrono2.Viewer";

// A decoded photo on the graphics card.
struct Photo {
  std::wstring path;
  bool ok = false;
  std::wstring error;
  UINT pw = 0, ph = 0;  // stored pixels
  bool video = false;   // a video: its picture is the player's
  // frames[f][level]: level 0 is full size, each next one half as large (still photos only). One
  // the loader left on the card is opened the first time it is drawn (Viewer::bitmapOf).
  struct Level {
    CardLevel card;
    ComPtr<ID2D1Bitmap1> bitmap;
  };
  std::vector<std::vector<Level>> frames;
  std::vector<int> delays;
  int totalDelay = 0;
  int orientation = 1;
  bool alpha = false;  // some pixel is not opaque: its shadow follows its shape
  // A light copy, on show until the whole photo comes: one level of fewer pixels than pw × ph.
  bool preview = false;
  // A giant photo (Decoded::giant): its copy on the card is small, ow × oh, laid out as pw × ph;
  // the viewer draws the pieces in view over it (Viewer::drawPieces).
  bool giant = false;
  UINT ow = 0, oh = 0;
  ComPtr<ID2D1SvgDocument> svg;
  float svgW = 0, svgH = 0;
  Camera camera;
};

enum class Act {
  None, ZoomOut, ZoomValue, ZoomIn, Prev, Slideshow, Next, RotateLeft,
  RotateRight, Edit, Versus, Wallpaper, Fullscreen, Info, Settings, Close,
  // The wallpaper's frame: its own bar.
  WallFill, WallWhole, WallTurn, WallSet, WallCancel,
  // Inside the panels.
  HideInfo, Reveal, Checker, Order0, Order1, Order2, Order3, Favorite, Library,
  // A video's toolbar and panel.
  Mute, Play, Subtitles, Mini, AudioTrack, SubtitleNone, SubtitleTrack, SubtitleFile, SubtitleLoad, Rate0, Rate1, Rate2, Rate3, Rate4, Rate5, Rate6, Rate7,
  // The editor's column and its tools' pills.
  EditCrop, EditLight, EditEffects, Undo, Redo, Compare, SaveCopy, SaveEdit, LeaveEdit, Automatic, ResetCrop,
  Ratio0, Ratio1, Ratio2, Ratio3, Ratio4,
};

struct Editor;  // viewer_edit.h
enum class EditTab;

struct Bubble {
  Act act = Act::None;
  int index = 0;         // place in the entrance's stagger
  float w = 38, h = 38;  // 38 normal, 42 big, 54 the orb; the zoom value is a pill
  bool orb = false, big = false, pill = false;
  const char* icon = nullptr;
  float iconSize = 17;
  bool filledIcon = false;
  std::wstring text;  // "1:1", the zoom value, or a pill's label
  float textSize = 11;
  std::wstring tip;
  bool disabled = false, selected = false;
  RectF rect;  // laid out each frame
  Tween hover{0}, press{0}, sel{0}, focus{0}, ty{0}, sc{1}, iconPop{1}, in{1};
};

// A clickable spot inside a panel.
struct Spot {
  Act act;
  RectF rect;
  int value = 0;  // which one, where an action has several (a track, a file)
  std::wstring tip;
};

// A row of the panel over the toolbar ("Ordenar por", a video's speed, audio and subtitles).
struct PanelRow {
  enum Kind { Title, Rates, Choice, Link } kind;
  std::wstring label, right;
  bool selected = false;
  Act act{};
  int value = 0;
  std::wstring tip;  // a file's path, or a name that is cut
  float y = 0;  // from the panel's top
};

enum class Entrance { Pop, Next, Prev };

class Viewer {
 public:
  // hidden: test mode, never shown. card: the library's card the photo flies from.
  bool create(const std::wstring& path, bool hidden = false, const ScreenCard& card = {});
  void applySettings();  // Ajustes or Windows' own changed
  // For CHRONO2_BENCH: how it moves, and waiting for the graphics card.
  float zoomNow() const { return scale_; }
  bool movingNow() const { return moving_; }
  bool waitingNow() const { return !loaded_ && error_.empty(); }  // nothing of the photo to show yet
  bool previewNow() const { return loaded_ && photo_ && photo_->preview; }
  void finish() { gfx_.finish(); }
  void capture(const std::wstring& png, bool alpha = false) {  // test mode: saves the next frame
    gfx_.captureNext(png, alpha);
    dirty_ = true;
  }
  void open(const std::wstring& path);  // another photo into this viewer
  void compareWith(const std::wstring& path);  // the photo on show against this one
  void editSoon() { editSoon_ = true; }  // "Editar" from the library: the editor opens once the photo has landed
  void wallpaperSoon() { wallSoon_ = true; }  // the same for the wallpaper's frame
  HWND hwnd() const { return hwnd_; }
  bool wantsFrame();
  DWORD msUntilWake();
  void render();
  // Before something that would end the viewer: the editor lets go first, asking about unsaved
  // changes (it may never call `then`).
  void whenFree(std::function<void()> then);
  void startOver();  // the graphics card was reset
  // Called as its window goes; without it, the app ends (a viewer with no library).
  std::function<void()> onClosed;
  // The move between the library and the viewer (Chrono 1's "Desde la tarjeta"): the photo left
  // its card (or, with none, showed), and 0.45 s later the move is over; closing, the library
  // comes back under the viewer and says where the photo's card is (`back`, empty when the photo
  // won't fly back); the photo lands on its card, or is let go on its way in.
  std::function<void(const std::wstring& path)> onEntering;
  std::function<void()> onArrived;
  std::function<ScreenCard(const std::wstring& back)> onLeaving;
  std::function<void(const std::wstring& path)> onCatch, onLetGo;
  std::function<void()> onWritten;  // the editor wrote a photo
  float windowOpacity() const { return closing_ && leave_ == Leave::Fade ? float(fade_.value()) : 1.f; }  // test mode

 private:
  static constexpr UINT_PTR kTimerSlide = 1, kTimerHide = 2, kTimerTip = 3, kTimerMenu = 4, kTimerNotice = 5,
                            kTimerWait = 6, kTimerThumbs = 20, kTimerWhole = 21;
  static LRESULT CALLBACK proc(HWND, UINT, WPARAM, LPARAM);
  LRESULT handle(UINT msg, WPARAM wp, LPARAM lp);

  // Files and loading.
  void initialize(const Entry& file);
  void load(Entrance kind);
  void onDecoded(Decoded* d);
  void onScanned(Scan* s);
  std::shared_ptr<Photo> upload(const Decoded& d);
  ID2D1Bitmap1* bitmapOf(Photo::Level& level);
  std::shared_ptr<Photo> cached(const std::wstring& path);
  std::shared_ptr<Photo> light(const std::wstring& path);
  void show(std::shared_ptr<Photo> p);
  void bubblesIn();
  void broken(const std::wstring& reason);
  void prefetch();
  void refreshNeighbors();
  void sortFiles();
  void navigate(int delta);
  void go(int next, Entrance kind);
  void choose(SortKey key);
  void pickFile();

  // View: zoom and pan (the physics of Chrono 1's viewer, from its "Visor de fotos" template).
  float baseW() const;
  float baseH() const;
  bool swapped() const { return ((rotation_ % 360) + 360) % 360 % 180 == 90; }
  float fitScale() const;
  D2D1_POINT_2F limits() const;
  float rubber(float value, float limit, float size) const;
  void step(float f);
  bool settled() const;
  void tick();
  void setZoom(float next, const POINT* at = nullptr);
  void fit(bool instant = false);
  void center();
  void rotate(int delta);
  void stopMotion();
  void release(bool momentum);
  RectF photoBox() const;  // where the photo is on screen (rotated bounds), DIPs
  bool overPhoto(float x, float y) const;

  // Window states.
  void toggleFullscreen();
  void setFullscreen(bool on);
  void toggleSlideshow();
  void restartSlideshow();
  void close();
  void wake();
  void approach(float x, float y);
  void placeOnWorkArea();

  // Input.
  void mouseDown(float x, float y, bool doubleClick);
  void mouseMove(float x, float y, bool leftDown);
  void mouseUp(float x, float y);
  void wheel(float deltaY, float deltaX, float x, float y);
  void key(WPARAM vk, bool repeat);
  void character(wchar_t c, bool repeat);
  void activate(Act act, int value = 0);
  Bubble* bubbleAt(float x, float y);
  const Spot* spotAt(float x, float y) const;
  bool overPanel(float x, float y) const;
  bool nearControls(float x, float y) const;  // a press that misses a button closes nothing
  std::vector<RectF> guarded() const;
  void drawZones();
  void moveFocus(int dir);
  void updateHover(float x, float y);
  void hideTip();

  // Drawing (viewer_draw.cpp).
  void buildBubbles();
  void dressOrb();  // the orb as Editar or as the slideshow
  void settleBubble(Bubble& b, bool focused);
  void drawChecker(const RectF& box, const D2D1::Matrix3x2F& world, float opacity);
  void layout();
  void drawScene(double t);
  void drawPhoto(double t);
  void drawChrome(double t);
  void warm();
  void drawBubble(Bubble& b, double t, float groupOpacity, float groupY);
  void drawGlassPanel(const RectF& r, float radius, float opacity, const D2D1::Matrix3x2F& world);
  void drawInfo(double t);
  // The panel over the toolbar: what it holds, where, and drawn.
  std::vector<PanelRow> panelRows(float& height) const;
  void layoutPanel(float over, float bottom);
  void openPanel(bool subtitles);
  void drawPanel(double t);
  void drawCapsule(const RectF& lane, float opacity);
  void drawError(double t);
  void askTip(const std::wstring& text, const RectF& anchor);
  void drawTip(double t);
  void drawSpinner(double t);

  // Videos (viewer_video.cpp): the player behind the one on show, its controls, keys and menu. The
  // viewer goes only through files of the kind on show.
  void wirePlayer();
  void loadVideo();
  void videoReady();
  void videoEnded();
  void keepPlace();   // before its engine starts over: the next load goes on from here
  void moveOn();      // what Al terminar (or the slideshow) says, once no menu or dialog is open
  void videoTarget();  // the frames come in the size the video takes on screen
  void setAfterEnd(Settings::AfterEnd mode);
  void setAspect(double ratio);
  void setCover(bool on);
  void skipBy(double seconds);
  void volumeBy(double delta);
  void stepRate(int direction);
  void setRate(double rate);
  bool videoKey(WPARAM vk, bool repeat);
  bool videoChar(wchar_t c, bool repeat);
  void buildVideoBubbles();
  void layoutVideo();
  int trackAt(float x, float y) const;  // kSeek, kVolume or 0
  bool trackMouse(UINT msg, float x, float y);
  double seekAt(float x) const;
  void drawVideoControls(double t);
  void drawSeekPreview(double t);
  void drawRail(const RectF& track, float played, float thick, float opacity, bool focused);
  void drawSubtitles(double t);  // the ones that are only text, under the glass
  void placeSubtitles();         // mpv's own rise over the controls too
  void pickSubtitle();
  void drawOsd(double t);
  void flash(const std::wstring& text);
  std::vector<MenuItem> videoItems();
  void rememberPlace();  // where a long video was left, or that it was seen
  void grabFrame(bool save);  // Guardar fotograma, or Copiar fotograma
  bool mediaKey(MediaKey key, double seconds, bool fromWindows);
  void tellMedia();
  void dropBoard();
  // The mini player: the video fills a small window over the others, in the corner.
  void setMini(bool on);
  void placeMini(bool corner);
  void dragMini(POINT at, bool held);
  bool idle() const;  // a video plays and nothing else shows: the pointer hides too
  bool onBlack() const { return concentrated() || settings_.opaque || (video_ && (fullscreen_ || mini_)); }
  bool locked() const { return video_ && fullscreen_; }  // a video in full screen stays put

  // The editor (viewer_edit.cpp): there while a photo is edited, with what shows in its place.
  bool concentrated() const { return alone_ && !editor_; }
  bool cropping() const;
  RectF stage() const;  // where the photo goes: the window, less the editor's side
  bool canEdit() const;
  bool editKind() const;  // the orb is Editar, for a photo the editor takes
  void askAbout();
  void startEditing();
  void stopEditing();
  void dropEditor();
  void leaveEditing(std::function<void()> then, bool closing = false);
  void saveEdit(bool copy);
  void storeEdit(bool replace, std::function<void()> then);
  void restoreOriginal(const std::wstring& path);
  void forget(const std::wstring& path);
  void onEdit(struct EditNews* news);
  edit::Edit shownEdit() const;
  void editChanged();
  void commitEdit(const edit::Edit& next);
  void editTab(EditTab tab);
  void setSlide(int what, double value);
  void toggleEffect(int effect);
  bool reshaped() const;
  void turnEditing(int direction);
  void editAct(Act act);
  bool prepareEdit();
  void loseEdit();
  void paintEdit();
  int slideAt(float x, float y) const;
  int ballAt(float x, float y) const;
  int cropAt(float x, float y) const;
  int handleAt(const RectF& frame, float x, float y) const;  // the part of a crop frame there: an edit::Handle, or -1
  HCURSOR handleCursor(int handle) const;
  void dropHeld();
  bool editDown(float x, float y, bool twice);
  bool editMove(float x, float y, bool leftDown);
  bool editUp(float x, float y);
  HCURSOR editCursor() const;
  float knobAt(const struct EditSlide& s) const;
  double slideValue(const struct EditSlide& s, float x) const;
  std::vector<int> editFocus() const;
  void focusKept();
  bool editKey(WPARAM vk, bool repeat);
  void layoutEdit();
  bool editBusy(double t) const;
  void drawEdit(double t);
  void drawCrop(double t);
  void drawCropFrame(const RectF& photo, const RectF& frame, const edit::Crop& crop, float opacity);
  void drawSlide(const struct EditSlide& s, double t);
  void drawBall(int i, double t);
  void drawEditControls(double t);
  static constexpr int kFocusEdit = 200;  // the keyboard's focus on its controls, from here on
  std::shared_ptr<Editor> editor_;
  uint64_t editTicket_ = 0;
  bool hasOriginal_ = false;  // the photo on show has its original kept
  bool animated_ = false;     // a PNG or a WebP that moves: like a GIF, it is not edited
  int orbKind_ = -1;          // how the orb is dressed (1: Editar)
  bool keyed_ = false;        // the last press was a key's: a question shows where the keys start

  // The wallpaper's frame (viewer_wallpaper.cpp): a still frame in the screen's shape, with the
  // photo behind it as Windows will show it: whole with bands (Toda la foto, until it is touched) or
  // filling it (Rellenar pantalla), moved and zoomed as anywhere in the viewer, never leaving any of
  // the frame uncovered. The toolbar gives way to the frame's own bar.
  struct Wall {
    bool on = false;
    bool fill = false;       // Rellenar pantalla, or Toda la foto
    double shape = 16.0 / 9;  // the screen's width over its height
    RectF frame;             // on screen, its lines on whole pixels
    Tween in{1};
  } wall_;
  bool wallSoon_ = false;  // the frame opens as the photo lands
  bool canWallpaper() const;
  void startWallpaper();
  void leaveWallpaper();
  void setWallpaperNow();
  void wallMode(bool fill);
  void turnWall(int direction);
  void buildWallBubbles();
  RectF wallFrame() const;
  void layoutWall();
  bool wallDown(float x, float y);
  bool wallKey(WPARAM vk, bool repeat);
  HCURSOR wallCursor() const;
  void drawWallUnder(double t);
  void drawWall(double t);

  // The right-click menu, the notices and the dialogs (viewer_ui.cpp).
  void openMenu(float x, float y);
  std::vector<MenuItem> menuItems();
  MenuItem albumItem();  // "Agregar al álbum"
  void notify(const std::wstring& text, int kind = 0);  // kind: 0 done, 1 error, 2 busy (stays)
  void onAction(struct ActionDone* done);
  void copyImage();
  void copyPath();
  void saveAs();
  void print();
  void toggleFavorite();
  void toggleAlbum(const std::wstring& id);
  void openResize();
  void openNaming();
  void closeDialog();
  void submitDialog();
  void layoutDialog();
  UINT resizeWidth() const;
  int dialogHit(float x, float y) const;  // a DialogSpot, or -1
  bool dialogMouse(UINT msg, float x, float y);
  bool dialogKey(WPARAM vk);
  bool menuMouse(UINT msg, float x, float y);
  bool menuKey(WPARAM vk);
  void drawMenu(double t);
  void drawNotice(double t);
  void drawDialog(double t);
  // A question with its answers: `then` gets the one picked, or -1.
  void ask(const std::wstring& title, const std::wstring& text, std::vector<std::wstring> answers, int start,
           std::function<void(int)> then);
  void answer(int i);
  void layoutAsk();
  bool askMouse(UINT msg, float x, float y);
  bool askKey(WPARAM vk);
  void drawAsk(double t);
  void drawPill(const RectF& r, const std::wstring& label, bool orb, float hover, float opacity, const char* icon = nullptr,
                float size = 12, float iconScale = 1, const D2D1_COLOR_F* iconInk = nullptr);
  Tween heartPop_{1};  // Guardar en favoritos: the heart pops (heart-pop, 0.6 s) as it turns on
  bool uiBusy(double t);

  HWND hwnd_ = nullptr;
  Gfx gfx_;
  Loader loader_;
  Settings settings_;
  SortOrder order_;
  bool dirty_ = true;

  // The video on show.
  enum { kSeek = 1, kVolume = 2, kPanelBar = 3 };
  static constexpr int kFocusSeek = 100, kFocusVolume = 101;  // the keyboard's focus on them
  Player player_;
  bool hidden_ = false;  // test mode
  bool video_ = false;   // the file on show is a video
  bool barVideo_ = false;  // the toolbar is a video's
  bool chained_ = false;   // it follows one that ended: it plays whatever Ajustes says
  bool autoplay_ = true;
  double resumeAt_ = 0;    // where the next load starts, playing or not as it was (keepPlace)
  int resumePlays_ = -1;
  bool ended_ = false;     // it ended, and what comes next waits for the menu or a dialog to close
  double aspect_ = 0;      // Proporción: width over height, or 0 for its own
  bool cover_ = false;     // Recortar para llenar
  Settings::AfterEnd afterEnd_ = Settings::AfterEnd::Stop;
  bool shuffle_ = false;
  Tween subtitleRise_{1};  // 1 while the controls are out, over which the subtitles sit
  RectF seekBar_, seekTrack_, volumeTrack_;
  int hotTrack_ = 0, heldTrack_ = 0;
  double scrub_ = -1, hoverAt_ = 0, lastSeek_ = 0;
  Tween seekIn_{1}, volumeIn_{1}, railSeek_{0.67}, railVolume_{0.67}, thumb_{0.6}, previewIn_{1};
  double resumed_ = 0;     // the second it goes on from, as it was left another day
  bool wasPlaying_ = false;
  bool mini_ = false;
  struct MiniPress {
    POINT at;               // on the screen
    double fx = 0, fy = 0;  // and where that is in the window, from 0 to 1
    bool twice = false, moved = false;
  };
  std::optional<MiniPress> miniPress_;
  MediaControls media_;
  bool lastFromWindows_ = false;  // where the last media key came from, and when: one press may come both ways
  double lastKeyAt_ = -10;
  std::shared_ptr<Storyboard> board_;  // the seek bar's preview, once asked for
  std::vector<ComPtr<ID2D1Bitmap1>> boardBitmaps_;
  struct Shot {
    std::wstring video;
    double at = 0;
    bool save = false;
  } shot_;  // the frame being read, to save or copy
  std::wstring osd_;
  double osdAt_ = -10;

  // Files.
  std::vector<Entry> files_;
  int index_ = 0;
  Entry current_;
  uint64_t request_ = 0, scanTicket_ = 0;
  std::shared_ptr<Photo> photo_;
  std::vector<std::shared_ptr<Photo>> cache_;
  // Light copies of the photos around the one on show (and of those passed by), to show at once.
  std::vector<std::shared_ptr<Photo>> previews_;
  // The giant photo on show: where its pieces come from, those on the card (at most kPieces, the
  // least recently drawn out first) and those that came and wait their turn to go there.
  struct Piece {
    ComPtr<ID2D1Bitmap1> bitmap;
    UINT left = 0, top = 0, cols = 0, rows = 0;
    uint64_t used = 0;
  };
  struct Sharp {
    std::unique_ptr<Giant> giant;
    std::map<TileKey, Piece> pieces;
    std::deque<std::unique_ptr<Tile>> in;
    void clear() {
      giant.reset();
      pieces.clear();
      in.clear();
    }
  };
  Sharp sharp_, sharpB_;  // the photo on show's, and those of the one it is compared with
  uint64_t pieceFrame_ = 0;
  void syncGiant(Sharp& s, const Photo* photo);
  void takePieces(Sharp& s);
  // `shown`: the photo's device pixels per stored pixel.
  // Between `left` and `right` of the window, where the photo shows.
  void drawPieces(Sharp& s, const Photo& photo, float shown, const D2D1::Matrix3x2F& world, float k, float opacity,
                  bool ask, float left, float right);

  // Comparing (viewer_compare.cpp): another photo lies over the one on show, fitted to its box,
  // and a line across the stage, dragged, uncovers one or the other: the photo on show to its
  // left, the other to its right. Zoom, pan and the turns move both.
  struct Versus {
    bool on = false;
    std::wstring path;             // the other photo
    std::shared_ptr<Photo> photo;  // once it is read (its light copy first)
    float split = 0.5f;            // the line, across the stage
    bool dragging = false;
    bool inMemory = false;         // the window could not open its textures: its pixels, then
    float grab = 0;                // where on the line the mouse took it
    double since = 0, start = 0;   // when it was asked for, and when it came (its animation's start)
    Bubble knob;                   // the bubble on the line
  };
  Versus versus_;
  bool canCompare() const;
  void toggleCompare();
  void leaveCompare();
  void stepCompare(int delta);  // another photo on the other side
  void nudgeCompare(int way);   // the line, from the keys
  void syncCompare();
  bool comparing() const;                             // on, and with something of the other photo to show
  float compareLine() const;                          // the line's x
  bool compareSpan(float& top, float& bottom) const;  // where it shows
  RectF compareKnob() const;
  bool overCompare(float x, float y) const;
  bool compareDown(float x, float y, bool doubleClick);
  bool compareMove(float x, float y, bool leftDown);
  bool compareUp();
  void drawOther(const RectF& box, const D2D1::Matrix3x2F& E, float opacity, double t, bool entering);
  void drawCompareLine(double t);
  double waitSince_ = 0;  // when the photo on its way was asked for
  double softSince_ = 0;  // when a light copy came on show
  bool loaded_ = false;
  std::wstring error_;
  Entrance entrance_ = Entrance::Pop;
  Tween enter_{1};
  double gifStart_ = 0;
  double lastNavigation_ = 0;

  // View.
  struct Point {
    float x = 0, y = 0;
  };
  Point pos_, raw_, vel_, anchor_;
  float scale_ = 1, target_ = 1;
  bool homing_ = false, fitted_ = true, oversized_ = false;
  int rotation_ = 0;
  struct Sample {
    float x, y;
    double t;
  };
  struct Drag {
    float sx, sy, px, py;  // where the press started, and the photo then
    float prevX, prevY;
    float travel = 0;
    std::vector<Sample> samples;
    bool backdrop = false;
  };
  std::unique_ptr<Drag> drag_;
  double lastStep_ = 0, refresh_ = 1.0 / 60;  // the last frame that moved it, and the screen's own rate
  bool moving_ = false;
  int late_ = 0;  // frames in a row that came late as it moved: past three it is drawn the plain way until it rests
  Tween lift_{0};        // the photo lifts while held

  // Chrome.
  std::vector<Bubble> bubbles_;
  Bubble close_;
  RectF toolbar_;
  bool showInfo_ = false, showOrder_ = false, checker_ = false;
  bool subtitlePanel_ = false;  // the panel that shows is Subtítulos
  Tween panelScroll_{0};
  float panelMax_ = 0;       // how far it scrolls
  RectF panelBar_;           // its scroll bar's capsule
  float panelGrab_ = 0;
  Tween infoIn_{1}, orderIn_{1};
  RectF infoRect_, orderRect_, errorRect_;
  std::vector<Spot> spots_, infoSpots_;
  int hoverSpot_ = -1;
  bool awake_ = true;
  Tween controls_{1}, drop_{0};  // the toolbar showing: its opacity, and how far it dropped
  Tween scrim_{0}, cinema_{0}, glowOpacity_{0}, glowScale_{0.6}, closeScale_{1}, chrome_{1};
  float near_ = 0;
  bool playing_ = false;
  bool fullscreen_ = false, alone_ = false, closing_ = false;
  Tween fade_{1};

  // The photo's flight from its card and back to it (src/lib/transition.ts in Chrono 1): a box
  // moves from `from` to `to`, its position eased and (on the way in) its size on the spring,
  // never past the screen's edges around where it is, its corners going from the card's radius
  // to none or back, and the photo covers it like the card's thumbnail. It runs on the frames
  // that reach the screen: a frame more than 40 ms after the one before, and the three after it,
  // leave it where it is (eight at most).
  struct Flight {
    bool active = false, back = false, moved = false, caught = false;
    RectF from, to;
    float r0 = 0, r1 = 0;
    double total = 0.45, ms = 0, last = -1;
    int steady = 0, held = 0;
  } flight_;
  ScreenCard origin_;        // the card it was opened from, until the photo takes off
  bool held_ = false;        // waiting for the photo with nothing on screen (at most 15 s)
  double heldSince_ = 0;
  bool entering_ = true;     // onEntering still to be called
  bool editSoon_ = false;    // the editor is to open as the photo lands
  double arriveAt_ = 0;      // when onArrived is due
  enum class Leave { Fade, Fly, LetGo } leave_ = Leave::Fade;
  Tween chromeOut_{1}, letGo_{0};
  float leaveScrim_ = 1, leaveCinema_ = 0;
  RectF letBox_;
  void takeOff();
  void release();
  void entered();
  void stepFlight(double t);
  RectF flightBox(float& radius) const;
  RectF toStage(const ScreenCard& card) const;
  bool onStage(const RectF& r) const;
  float scrimNow(double t) const;
  float cinemaNow(double t) const;
  RECT windowed_{};
  Bubble* pressed_ = nullptr;
  std::optional<Spot> pressedSpot_;
  Bubble* hovered_ = nullptr;
  int focus_ = -1;  // keyboard focus: index in bubbles_, or bubbles_.size() for the close button
  bool pendingDouble_ = false;
  float mouseX_ = -1, mouseY_ = -1;
  bool tracking_ = false;
  double breatheStart_ = 0;
  void updateControls();
  void setCursor();

  // Menu, notice and dialogs.
  PopupMenu menu_;
  int menuHotPanel_ = -1, menuHotItem_ = -1, menuDownPanel_ = -1, menuDownItem_ = -1;
  std::wstring notice_;
  int noticeKind_ = 0;
  bool noticeShown_ = false;
  enum class DialogKind { None, Name, Resize, Ask };
  enum DialogSpot { kDlgClose, kDlgCancel, kDlgOk, kDlgField, kDlgChoice0, kDlgChoice1, kDlgChoice2, kDlgOutside };
  struct Dialog {
    DialogKind kind = DialogKind::None;
    TextField field;
    std::wstring problem, path;
    UINT width = 0, height = 0;
    RectF r, choice, close, cancel, ok;
    Tween in{0};
    Tween at{0};  // the choice's pill, sliding to the size that matches (0.45 s on the spring)
    int lastOn = -1;
    int hot = -1, down = -1;
    std::vector<Tween> hover = std::vector<Tween>(8, Tween{0});
    // A question's.
    std::wstring title, text;
    std::vector<std::wstring> answers;
    std::vector<RectF> buttons;
    std::function<void(int)> then;
    int on = 0;          // the answer the keys are on
    bool keyed = false;  // and whether that shows
  } dialog_;
  int caretPhase_ = 0;

  // Tooltip.
  std::wstring tipText_;
  RectF tipAnchor_;
  bool tipShown_ = false;
  double tipHiddenAt_ = -10;
  Tween tipIn_{1};
};
