// A video on show (Chrono 1's player.svelte.ts, with mpv alone): it plays with libmpv, which draws
// each frame on a thread of its own, and the viewer draws that frame where a photo would be. So a
// video zooms, moves, turns and flies like a photo, and the glass blurs it.
#pragma once

#include "gfx.h"
#include "image.h"

#include <atomic>
#include <mutex>

constexpr UINT WM_APP_MPV = WM_APP + 6;    // mpv has something to say: Player::drain
constexpr UINT WM_APP_FRAME = WM_APP + 7;  // a new frame is ready to draw
constexpr UINT WM_APP_SUBS = WM_APP + 8;   // the subtitle files beside a video: Player::beside
constexpr UINT WM_APP_BOARD = WM_APP + 9;  // the seek bar's preview has another picture
constexpr UINT WM_APP_SHOT = WM_APP + 11;  // lParam: Frame*, the one asked for (the window takes ownership)

// A video's frame, opaque; empty when it could not be read.
struct Frame {
  UINT width = 0, height = 0;
  std::vector<uint8_t> bgra;
};

struct VideoTrack {
  int64_t id = 0;
  std::wstring type;  // video, audio, sub
  std::wstring codec, profile, lang, title;
  bool def = false, forced = false, albumart = false;
  double fps = 0;
  int channels = 0;
};

// The subtitles on show: one of the video's tracks (its id), a file, or none.
struct Subtitle {
  int64_t track = 0;
  std::wstring file;
  bool none() const { return !track && file.empty(); }
  bool operator==(const Subtitle& o) const { return track == o.track && file == o.file; }
};

struct VideoChapter {
  std::wstring title;
  double time = 0;
};

constexpr double kRates[] = {0.25, 0.5, 0.75, 1, 1.25, 1.5, 1.75, 2};

// "4:05", or "1:02:09" past an hour.
std::wstring formatTime(double seconds);
// How a track is told from the others: its title, its language, or "Pista 1".
std::wstring trackName(const VideoTrack& track, int index);
// "Película.es.srt" next to "Película.mkv" reads "es.srt".
std::wstring subtitleFileName(const std::wstring& video, const std::wstring& file);
// A speed as it shows: "1,25×".
std::wstring rateName(double rate);

struct VideoCore;
namespace mpv {
struct Event;
struct EventProperty;
struct Node;
}  // namespace mpv

class Player {
 public:
  ~Player();
  // Loads the engine and starts opening `path` at `at` seconds, paused: it plays once the viewer
  // says so in onReady. `hidden` plays without sound (the test mode).
  void load(HWND hwnd, Gfx& gfx, const std::wstring& path, double at, bool hidden);
  void stop();   // no video on show: nothing plays, and the engine waits for the next
  void close();  // lets the engine go, on its own thread
  static void waitAll();  // before the app ends: the engines let go are done (two seconds at most)

  bool active() const { return !path_.empty(); }  // a video is on show, or on its way
  bool ready() const { return ready_; }           // its first frame is there

  void play();
  void pause();
  void toggle();  // at its end, from the start
  void rewind();  // Detener: paused at the start
  void seek(double to);
  void skip(double by) { seek(time + by); }
  void frameStep(int direction);
  void setRate(double rate);
  void setVolume(double volume);  // 0 to maxVolume()
  void toggleMute();
  void setBoost(bool on);
  void setLoop(bool on);
  // Reads the frame on show at the video's own size, as it shows but without subtitles and the viewer's
  // turn: it comes with WM_APP_SHOT, after which the window calls frameGrabbed.
  void grabFrame();
  void frameGrabbed();
  double maxVolume() const { return boost ? 2 : 1; }
  void setAudio(int64_t track);
  void setSubtitle(Subtitle s);
  void addSubtitle(const std::wstring& file);  // a file from anywhere, shown at once
  // How far down the picture mpv's own subtitles sit (100: its bottom edge).
  void setSubtitlePlace(int percent);

  // What the window hands over.
  void drain();
  void beside(WPARAM load, std::vector<std::wstring>* files);  // takes ownership
  // The size the frames come in, on screen pixels: what the video takes there, when it is still.
  // With subtitles of mpv's own it also makes the viewer's turn (0, 90, 180 or 270), which would
  // lay them on their side: the frame on show says in `frameTurn` which turn it already has.
  void setTarget(UINT w, UINT h, int turn);
  int frameTurn() const { return frameTurn_; }
  bool turning() const { return turning_; }  // the next frames are on their way
  // The last frame, and whether it changed since the last time (the device's own copy).
  ID2D1Bitmap1* frame(Gfx& gfx);
  void deviceLost();
  // The next load is this same video again: its speed, audio and subtitles go on (also when it was
  // being loaded again already, and was not ready yet).
  void keep() { kept_ = ready_ || again_; }

  std::function<void()> onReady;                           // the first frame is there
  std::function<void(const std::wstring& reason)> onFailed;  // it cannot play
  std::function<void()> onLost;  // the graphics card was reset while it played: load it again
  std::function<void()> onEnded;
  std::function<void(const std::wstring& text)> onProblem;  // something beside it failed; it plays on
  std::function<void()> onChange;                          // something shown changed

  UINT width = 0, height = 0;  // as it shows, upright
  double time = 0, duration = 0;
  bool silent = false;  // a card's in the library: the picture alone, no sound nor subtitles
  bool playing = false, ended = false, muted = false, boost = false, loop = false;
  double volume = 1, rate = 1;
  double waitingSince = 0;  // since when it waits for the file, or 0
  std::vector<VideoTrack> tracks;
  std::vector<VideoChapter> chapters;
  // For the tests: of the engine's frames, those drawn, those the window showed, and those mpv dropped
  // for coming late or did not decode.
  struct FrameCounts {
    int64_t drawn = 0, shown = 0, late = 0, undecoded = 0;
  };
  FrameCounts frameCounts() const;
  const VideoTrack* video() const;
  const VideoTrack* audio() const;  // the one that plays
  std::vector<const VideoTrack*> tracksOf(const wchar_t* type) const;
  Subtitle subtitle;
  std::vector<std::wstring> subtitleFiles;  // the ones beside the video, then the ones loaded
  // The lines to show now, in ASS's notation. Empty when mpv draws them into the picture itself:
  // the ones with a style of their own and the ones that are pictures.
  std::wstring cue;
  bool drawsSubtitles() const { return inPicture_; }

 private:
  void startCore(Gfx& gfx);
  void letCoreGo();
  void readSound();
  void findSubtitleFiles();
  void openFile();
  void command(std::initializer_list<const char*> args);
  void set(const char* name, double value);
  void set(const char* name, bool value);
  void set(const char* name, const char* value);
  void property(const char* name, int format, void* data);
  void sendVolume();
  void saveSound();
  void fail(const wchar_t* reason);  // it cannot play: the window is told why

  // What drain makes of each of mpv's events. Gone: the video on show went with it (another took
  // its place, or none did), so the events left are not read.
  enum class Heard { Nothing, Changed, Gone };
  void watch();
  bool mine(const mpv::Event& e) const;  // a reply to the current load
  Heard hear(const mpv::Event& e);
  Heard commandDone(const mpv::Event& e);
  Heard fileEnded(const mpv::Event& e);
  void fileLoaded();
  void playbackRestarted();
  void askPicture();       // its size, once mpv has its first frame
  Heard pictureMissing();  // it has none: it is asked for again, and in the end the video cannot play
  Heard propertyRead(const mpv::Event& e);
  void durationRead(double seconds);
  bool tracksRead(const mpv::Node& list);  // false: there is no video in it
  void chaptersRead(const mpv::Node& list);
  bool videoParamsRead(const mpv::Node& params);  // false: there is no picture
  Heard propertyChanged(const mpv::EventProperty& p);
  Heard numberChanged(const std::string& name, double value);
  Heard flagChanged(const std::string& name, bool value);
  Heard reachedEnd();

  // With the core's mutex held: the frame it drew last becomes the one on show.
  void takeFrame(Gfx& gfx);
  void uploadFrame(Gfx& gfx);
  void openSharedFrame(Gfx& gfx);

  void chooseSubtitle();  // at the start, once the tracks and the files are known
  void applySubtitle();
  void askFrame();
  void hold();  // the screen stays awake while a video plays

  HWND hwnd_ = nullptr;
  bool hidden_ = false;
  std::shared_ptr<VideoCore> core_;
  std::wstring path_;
  uint64_t load_ = 0;       // the current load: replies to older ones are dropped
  uint64_t loading_ = 0;    // the load mpv's events are about
  double start_ = 0;
  bool opened_ = false;     // loadfile went to mpv
  bool restarted_ = false;  // its first frame is in mpv; waiting for it to come at its size
  bool ready_ = false;
  uint64_t awaited_ = 0;    // the frame that makes it ready
  bool paused_ = true;
  double seeking_ = 0;      // when the last seek went, until mpv gets there: its times wait
  double lastTime_ = 0;     // the last time mpv gave, also while `time` does not follow it
  double pictureDue_ = 0;   // until when a picture that is missing is waited for, or 0
  bool soundRead_ = false;
  int64_t audioId_ = 0;
  bool kept_ = false, again_ = false;  // the next load goes on from this one, and the current one from the last
  bool tracksKnown_ = false, filesKnown_ = false, chosen_ = false;
  bool inPicture_ = false;
  int place_ = 100;
  int turn_ = 0, nextTurn_ = 0, frameTurn_ = 0;  // asked of mpv, the awaited frame's, and the one on show's
  bool turning_ = false;
  double turnedAt_ = 0;  // when mpv said its picture has turned
  bool awakeHeld_ = false;
  uint64_t grabbing_ = 0;  // the load whose frame is being read

  // The frames on this window's device.
  struct Opened {
    uint64_t serial = 0;
    ComPtr<ID2D1Bitmap1> bitmap;
  };
  std::vector<Opened> bitmaps_;
  ComPtr<ID2D1Bitmap1> software_;
  ComPtr<ID2D1Bitmap1> current_;
  uint64_t shown_ = 0;
};

// A frame for a video's card in the library, a tenth of the way in (30 s at most), and how long
// the video is; `quit` gives it up. Runs on the caller's thread.
bool videoThumb(const std::wstring& path, UINT side, const std::atomic<bool>& quit, UINT& width, UINT& height,
                std::vector<uint8_t>& pixels, double& duration);

// The pictures of the seek bar's preview: at most 100 key frames along the video, made on a thread of
// their own the first time the mouse passes over the bar, the one under it first, and kept on disk
// with the thumbnails.
struct Storyboard {
  static constexpr int kMost = 100;
  // `scale`: the screen's, so each picture is made in the pixels it takes.
  static std::shared_ptr<Storyboard> start(HWND hwnd, const Entry& video, double duration, UINT shownW, UINT shownH,
                                           float scale);
  double interval = 1;  // seconds between two of them
  UINT w = 0, h = 0;    // each one's pixels
  std::atomic<int> wanted{0};
  std::atomic<bool> quit{false};
  std::mutex mutex;
  std::vector<std::vector<uint8_t>> pictures;  // BGRA; empty until made
  int nearest(int index);                      // the closest one made so far, or -1

 private:
  void make(HWND hwnd, const Entry& video);
};
