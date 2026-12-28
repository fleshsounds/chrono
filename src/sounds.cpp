#include "sounds.h"

#include "actions.h"
#include "anim.h"
#include "opus.h"

#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>

#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <thread>

namespace {

#include "sounds.inc"

constexpr double kRate = 48000;
// The music plays under the other sounds: 0.25 is 12 dB down, which puts its loudest moments below
// a click.
constexpr float kMusicGain = 0.25f;
constexpr double kFadeIn = 1.5, kFadeOut = 0.6, kCrossfade = 0.8;
constexpr double kHoverGap = 0.08;  // running the mouse across the grid plays at most one this often
constexpr double kIdle = 30;        // silent this long, the sound device is let rest
constexpr size_t kFrameBytes = 8;   // a stereo sample: two 32-bit floats

// ---------------------------------------------------------------------------------------------
// The mixer

struct Voice {
  std::shared_ptr<const Clip> clip;
  size_t at = 0;
  bool music = false;  // it loops, and its volume follows Ajustes while it plays
  float gain = 1, target = 1;
  size_t fading = 0;   // samples left to reach `target`
  void fade(float to, double seconds) {
    target = to;
    fading = std::max<size_t>(1, size_t(seconds * kRate));
  }
  bool leaving() const { return music && target == 0; }
};

struct Mixer {
  std::vector<Voice> voices;
  float level = 1, levelNow = 1;  // Volumen, for the music (a sound keeps the one it started with)

  void play(std::shared_ptr<const Clip> clip) {
    Voice v;
    v.clip = std::move(clip);
    v.gain = v.target = level;
    voices.push_back(std::move(v));
  }
  // Fades the tune in; over the one that plays (its other version, with the same bars at another
  // tempo) it crossfades at the same point of the tune. Returns where it starts.
  size_t start(std::shared_ptr<const Clip> clip) {
    Voice v;
    v.clip = std::move(clip);
    v.music = true;
    v.gain = 0;
    double fade = kFadeIn;
    for (auto& old : voices)
      if (old.music && !old.leaving()) {
        v.at = size_t(double(old.at) / old.clip->frames * v.clip->frames) % v.clip->frames;
        fade = kCrossfade;
        old.fade(0, fade);
      }
    v.fade(kMusicGain, fade);
    if (voices.empty()) levelNow = level;
    voices.push_back(std::move(v));
    return voices.back().at;
  }
  void endMusic() {
    for (auto& v : voices)
      if (v.music && !v.leaving()) v.fade(0, kFadeOut);
  }
  // Adds the next `frames` to `out` (with none, with no device, time just goes by).
  void mix(float* out, size_t frames) {
    const float step = (level - levelNow) / float(frames);
    for (auto& v : voices) {
      const Clip& c = *v.clip;
      float volume = levelNow;
      for (size_t i = 0; i < frames; i++) {
        if (v.at >= c.frames) {
          if (!v.music) break;
          v.at = 0;
        }
        if (v.fading) v.gain += (v.target - v.gain) / float(v.fading--);
        const float g = v.music ? v.gain * (volume += step) : v.gain;
        if (out) {
          out[i * 2] += c.pcm[v.at * 2] * g;
          out[i * 2 + 1] += c.pcm[v.at * 2 + 1] * g;
        }
        v.at++;
      }
    }
    levelNow = level;
    voices.erase(std::remove_if(voices.begin(), voices.end(),
                                [](const Voice& v) {
                                  return v.music ? v.leaving() && !v.fading : v.at >= v.clip->frames;
                                }),
                 voices.end());
  }
};

// ---------------------------------------------------------------------------------------------
// What plays each day

// The music's file names, and the startup sounds', start so.
bool isMusic(const char* name) { return !strncmp(name, "acerca-", 7); }
bool isStartup(const char* name) { return !strncmp(name, "inicio-", 7); }

uint32_t dayHash(const std::string& day) {
  constexpr uint32_t kFnvOffset = 2166136261u, kFnvPrime = 16777619u;  // FNV-1a
  uint32_t h = kFnvOffset;
  for (unsigned char c : day) h = (h ^ c) * kFnvPrime;
  // MurmurHash3's finalizer, as in Chrono 1, so both versions have the same day's sounds.
  h = (h ^ (h >> 16)) * 0x85ebca6bu;
  h = (h ^ (h >> 13)) * 0xc2b2ae35u;
  return h ^ (h >> 16);
}
std::string tuneOf(const std::string& day) { return dayHash(day) % 2 ? "acerca-pulso" : "acerca-acuario"; }
std::string startupOf(const std::string& day) {
  static const char* names[] = {"inicio-cristal", "inicio-burbujas", "inicio-cuerda"};
  return names[dayHash(day) % 3];
}

// One of three takes at random, never the one played before.
std::string takeOf(const char* name, int& last) {
  static std::mt19937 random{std::random_device{}()};
  int take = 1 + int(random() % (last ? 2 : 3));
  if (last && take >= last) take++;
  last = take;
  return std::string(name) + "-" + std::to_string(take);
}

int resourceOf(const std::string& name, bool dark) {
  for (auto& s : kSounds)
    if (name == s.name) return dark ? s.night : s.day;
  return 0;
}

Clip decode(int id, const std::atomic<bool>& stop) {
  HMODULE module = GetModuleHandleW(nullptr);
  HRSRC res = FindResourceW(module, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
  HGLOBAL data = res ? LoadResource(module, res) : nullptr;
  const void* bytes = data ? LockResource(data) : nullptr;
  return bytes ? decodeOpus(bytes, SizeofResource(module, res), stop) : Clip{};
}

// ---------------------------------------------------------------------------------------------
// The engine: one thread decodes and another feeds the sound device

// Windows saying that its default device is another one now.
struct Watcher : IMMNotificationClient {
  std::atomic<bool> changed{false};
  HANDLE wake = nullptr;
  ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
  ULONG STDMETHODCALLTYPE Release() override { return 1; }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
    if (id != __uuidof(IUnknown) && id != __uuidof(IMMNotificationClient)) return *out = nullptr, E_NOINTERFACE;
    *out = this;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override {
    if (flow == eRender && role == eConsole) changed = true, SetEvent(wake);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }
};

class Engine {
 public:
  Engine() : wake_(CreateEventW(nullptr, FALSE, FALSE, nullptr)), due_(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {
    watcher_.wake = wake_;
    wchar_t file[MAX_PATH];
    if (actions::gDry && GetEnvironmentVariableW(L"CHRONO2_SOUND_LOG", file, MAX_PATH)) _wfopen_s(&log_, file, L"w");
    loader_ = std::thread([this] { load(); });
    speaker_ = std::thread([this] { speak(); });
  }
  ~Engine() {
    {
      std::lock_guard lock(m_);
      quit_ = drop_ = true;
      jobs_.clear();
    }
    more_.notify_all();
    SetEvent(wake_);
    loader_.join();
    speaker_.join();
    CloseHandle(wake_);
    CloseHandle(due_);
    if (log_) fclose(log_);
  }

  void follow(bool dark, bool muted, float level) {
    if (level != level_) {
      std::lock_guard lock(m_);
      mixer_.level = level_ = level;
    }
    if (dark != dark_ || muted != muted_ || !followed_) {
      dark_ = dark;
      muted_ = muted;
      followed_ = true;
      if (!muted) preload();
    }
  }

  void play(Cue cue) {
    if (muted_) return;
    const double t = now();
    if (cue == Cue::Hover) {
      if (t - hoverAt_ < kHoverGap) return;
      hoverAt_ = t;
    }
    const std::string name = nameOf(cue);
    const int id = resourceOf(name, dark_);
    const bool dark = dark_;
    auto begin = [this, name, dark](std::shared_ptr<const Clip> clip) {  // (with `m_` held)
      note("%s %s %.2f", name.c_str(), dark ? "noche" : "dia", mixer_.level);
      mixer_.play(std::move(clip));
      SetEvent(wake_);
    };
    std::lock_guard lock(m_);
    const auto it = clips_.find(id);
    if (it != clips_.end()) begin(it->second);
    else  // not decoded yet: as soon as it is
      addFirst([this, id, begin] {
        if (auto clip = clipOf(id, quit_)) {
          std::lock_guard lock(m_);
          begin(clip);
        }
      });
  }

  void prepareStartup() {
    if (muted_) return;
    startup_ = resourceOf(startupOf(sounds::localDay()), dark_);
    std::lock_guard lock(m_);
    addFirst([this, id = startup_] { clipOf(id, quit_); });
    early_ = true;
    running_ = false;
    SetEvent(wake_);
  }
  bool startupReady() {
    std::lock_guard lock(m_);
    return !muted_ && startup_ && clips_.count(startup_) && running_;
  }

  void music(bool on) {
    on = on && !muted_;
    if (on && !wanted_) tune_ = tuneOf(sounds::localDay());  // (the same one until it closes)
    const int id = on ? resourceOf(tune_, dark_) : 0;
    if (id == wanted_) return;
    std::lock_guard lock(m_);
    wanted_ = id;
    drop_ = !on;
    if (!on) {
      if (playing_) note("music off %.1f", kFadeOut);
      playing_ = 0;
      mixer_.endMusic();
      // Decoded, a tune is some 30 MB a version: it is let go, and decoded again the next time.
      for (auto& s : kSounds)
        if (isMusic(s.name)) clips_.erase(s.day), clips_.erase(s.night);
      return;
    }
    addFirst([this, id, name = tune_, dark = dark_] {
      auto clip = clipOf(id, drop_);
      std::lock_guard lock(m_);
      // Closed, silenced or the other theme by now: it doesn't start.
      if (!clip || wanted_ != id || playing_ == id) {
        if (!wanted_) clips_.erase(id);
        return;
      }
      const bool crossing = playing_ != 0;
      playing_ = id;
      const size_t at = mixer_.start(clip);
      note("music %s %s at %.4f of it, in %.1f", name.c_str(), dark ? "noche" : "dia", double(at) / clip->frames,
           crossing ? kCrossfade : kFadeIn);
      SetEvent(wake_);
    });
  }

 private:
  // The file a cue plays (of the three takes of some, the next one).
  std::string nameOf(Cue cue) {
    switch (cue) {
      case Cue::Startup: return startupOf(sounds::localDay());
      case Cue::Hover: return takeOf("hover", hoverTake_);
      case Cue::Shift: return takeOf("correr", shiftTake_);
      case Cue::Click: return "clic";
      case Cue::Favorite: return "favorito";
      case Cue::Unfavorite: return "quitar-favorito";
      case Cue::Remove: return "eliminar";
      case Cue::Error: return "error";
      case Cue::HideBar: return "barra-esconder";
      case Cue::ShowBar: return "barra-mostrar";
      case Cue::ViewerClosed: return "cerrar-visor";
      case Cue::Lift: return "levantar";
      case Cue::Drop: return "soltar";
    }
    return "";
  }

  // A line in the hidden tests' list of what would have sounded, and when (ms).
  void note(const char* format, ...) {
    if (!log_) return;
    fprintf(log_, "%6.0f ", (now() - born_) * 1000);
    va_list args;
    va_start(args, format);
    vfprintf(log_, format, args);
    va_end(args);
    fputc('\n', log_);
    fflush(log_);
  }

  // The loader's thread. A job is added with `m_` held: ahead of the rest, or after them.
  void addFirst(std::function<void()> job) {
    jobs_.push_front(std::move(job));
    more_.notify_one();
  }
  void addLast(std::function<void()> job) {
    jobs_.push_back(std::move(job));
    more_.notify_one();
  }
  // The theme's set, but for what a day may not need: the startup sounds and the music.
  void preload() {
    std::lock_guard lock(m_);
    for (auto& s : kSounds)
      if (!isMusic(s.name) && !isStartup(s.name))
        addLast([this, id = dark_ ? s.night : s.day] { clipOf(id, quit_); });
    prepare_ = true;
    SetEvent(wake_);
  }
  std::shared_ptr<const Clip> clipOf(int id, const std::atomic<bool>& stop) {
    {
      std::lock_guard lock(m_);
      const auto it = clips_.find(id);
      if (it != clips_.end()) return it->second;
    }
    // A sound that can't be read stays silent; the library works the same without it.
    auto clip = std::make_shared<const Clip>(decode(id, stop));
    if (!clip->frames) return nullptr;
    std::lock_guard lock(m_);
    clips_[id] = clip;
    return clip;
  }
  void load() {
    for (;;) {
      std::function<void()> job;
      {
        std::unique_lock lock(m_);
        more_.wait(lock, [this] { return quit_ || !jobs_.empty(); });
        if (quit_) return;
        job = std::move(jobs_.front());
        jobs_.pop_front();
      }
      job();
    }
  }

  // A device that can't be opened is tried again kRetry seconds later (kLongAgo: at once).
  static constexpr double kRetry = 2, kLongAgo = -10;
  // The device asks for more every 10 ms: one that hasn't in kDeviceGone ms has gone. Without one,
  // time goes by in steps of kTickAlone ms.
  static constexpr DWORD kDeviceGone = 200, kTickAlone = 10;
  static constexpr REFERENCE_TIME kBuffer = 200000;  // 20 ms, in ticks of 100 ns

  // The speaker's thread. The device is the one Windows has as its default, opened ahead of the
  // first sound and started with it. When it goes or another takes its place, what plays goes on
  // in the new one; with none, time goes by all the same, so nothing piles up to sound late.
  void speak() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    DWORD task = 0;
    HANDLE priority = AvSetMmThreadCharacteristicsW(L"Audio", &task);
    double quiet = now(), tried = kLongAgo, clock = now();
    for (;;) {
      bool busy, early, prepare;
      {
        std::lock_guard lock(m_);
        if (quit_) break;
        busy = !mixer_.voices.empty();
        early = early_;
        prepare = prepare_;
        prepare_ = false;
      }
      double t = now();
      if (watcher_.changed.exchange(false)) {
        if (client_) prepare = true;
        close();
        tried = kLongAgo;
      }
      if (!client_ && (busy || early || prepare) && t - tried > kRetry) {
        tried = t;
        open();
        t = now();
      }
      if (busy || early) quiet = t;
      if (client_ && !started_ && (busy || early)) start();
      if (client_ && started_) {
        if (!feed()) {
          // Unplugged, or set to another format: it is opened again, or the next one is.
          close();
          tried = kLongAgo;
          if (!open()) tried = t;
          continue;
        }
        if (t - quiet > kIdle) {
          client_->Stop();
          started_ = false;
        }
      } else if (busy) {
        std::lock_guard lock(m_);
        if (const auto gone = size_t(std::min(1.0, t - clock) * kRate)) mixer_.mix(nullptr, gone);
      }
      clock = t;
      if (early) {  // it runs by now, or there is none
        std::lock_guard lock(m_);
        early_ = false;
        running_ = true;
      }
      HANDLE events[] = {wake_, due_};
      if (started_) WaitForMultipleObjects(2, events, FALSE, kDeviceGone);
      else WaitForSingleObject(wake_, busy ? kTickAlone : INFINITE);
    }
    close();
    if (devices_) devices_->UnregisterEndpointNotificationCallback(&watcher_);
    devices_.Reset();
    if (priority) AvRevertMmThreadCharacteristics(priority);
    CoUninitialize();
  }

  bool open() {
    if (actions::gDry) return false;  // the hidden tests open no device
    if (!devices_) {
      if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices_)))) return false;
      devices_->RegisterEndpointNotificationCallback(&watcher_);
    }
    ComPtr<IMMDevice> device;
    // Windows takes care of a device with another rate or more speakers.
    WAVEFORMATEX f{WAVE_FORMAT_IEEE_FLOAT, 2, DWORD(kRate), DWORD(kRate) * kFrameBytes, kFrameBytes, 32, 0};
    const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                        AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    if (SUCCEEDED(devices_->GetDefaultAudioEndpoint(eRender, eConsole, &device)) &&
        SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client_)) &&
        SUCCEEDED(client_->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, kBuffer, 0, &f, nullptr)) &&
        SUCCEEDED(client_->SetEventHandle(due_)) && SUCCEEDED(client_->GetBufferSize(&size_)) &&
        SUCCEEDED(client_->GetService(IID_PPV_ARGS(&render_))))
      return true;
    close();
    return false;
  }
  void start() {
    client_->Reset();
    started_ = feed() && SUCCEEDED(client_->Start());
    if (!started_) close();
  }
  // Fills what the device has played. False when it has gone.
  bool feed() {
    UINT32 waiting = 0;
    if (FAILED(client_->GetCurrentPadding(&waiting))) return false;
    const UINT32 frames = size_ - waiting;
    if (!frames) return true;
    BYTE* out = nullptr;
    if (FAILED(render_->GetBuffer(frames, &out))) return false;
    memset(out, 0, size_t(frames) * kFrameBytes);
    {
      std::lock_guard lock(m_);
      mixer_.mix(reinterpret_cast<float*>(out), frames);
    }
    return SUCCEEDED(render_->ReleaseBuffer(frames, 0));
  }
  void close() {
    if (client_ && started_) client_->Stop();
    started_ = false;
    render_.Reset();
    client_.Reset();
  }

  // The window's thread.
  bool dark_ = false, muted_ = false, followed_ = false;
  float level_ = 1;
  double hoverAt_ = -10;
  int hoverTake_ = 0, shiftTake_ = 0, startup_ = 0;
  std::string tune_;  // the one picked when the music was last asked for
  const double born_ = now();

  // Everyone's.
  std::mutex m_;
  std::condition_variable more_;
  std::deque<std::function<void()>> jobs_;
  std::map<int, std::shared_ptr<const Clip>> clips_;  // decoded, by resource
  Mixer mixer_;
  int wanted_ = 0, playing_ = 0;                // the tune asked for, and the one that plays
  bool early_ = false, prepare_ = false;        // the device has to run, or to be open, ahead of the first sound
  bool running_ = false;                        // that first one no longer has to wait for it
  std::atomic<bool> quit_{false}, drop_{false};  // `drop_`: the tune being decoded is no longer wanted
  FILE* log_ = nullptr;

  // The speaker's thread.
  Watcher watcher_;
  HANDLE wake_, due_;
  ComPtr<IMMDeviceEnumerator> devices_;
  ComPtr<IAudioClient> client_;
  ComPtr<IAudioRenderClient> render_;
  UINT32 size_ = 0;
  bool started_ = false;

  std::thread loader_, speaker_;
};

std::unique_ptr<Engine> engine;

// ---------------------------------------------------------------------------------------------
// Chrono.exe --sounds

constexpr int kDaysListed = 800;
constexpr uint64_t kTicksPerDay = 864000000000ull;  // in FILETIME's ticks of 100 ns

bool writeFloats(const std::wstring& folder, const std::string& name, const std::vector<float>& pcm) {
  FILE* f = nullptr;
  _wfopen_s(&f, (folder + L"\\" + widen(name) + L".f32").c_str(), L"wb");
  if (!f) return false;
  fwrite(pcm.data(), sizeof(float), pcm.size(), f);
  return fclose(f) == 0;
}

using Clips = std::map<std::string, std::shared_ptr<const Clip>>;

// Every file, day and night ("dia-clic", "noche-clic"), and how long each took to decode (ms).
struct Decoded {
  Clips clips;
  std::string times;
};

// Each file as it decodes, written as it is; none when one can't be decoded or written.
std::optional<Decoded> writeDecoded(const std::wstring& folder) {
  const std::atomic<bool> stop{false};
  Decoded decoded;
  for (auto& s : kSounds)
    for (const bool dark : {false, true}) {
      const double t = now();
      auto clip = std::make_shared<const Clip>(decode(dark ? s.night : s.day, stop));
      const std::string name = std::string(dark ? "noche-" : "dia-") + s.name;
      decoded.times += name + " " + std::to_string((now() - t) * 1000) + "\n";
      if (!clip->frames || !writeFloats(folder, name, clip->pcm)) return std::nullopt;
      decoded.clips[name] = clip;
    }
  return decoded;
}

// The mixer, fed in pieces of uneven sizes as a device asks for them.
std::vector<float> mixed(Mixer& m, double seconds) {
  std::vector<float> out(size_t(seconds * kRate) * 2, 0.f);
  size_t at = 0, n = 441;
  while (at < out.size() / 2) {
    n = std::min(n % 1031 + 97, out.size() / 2 - at);
    m.mix(out.data() + at * 2, n);
    at += n;
  }
  return out;
}

void append(std::vector<float>& to, const std::vector<float>& more) { to.insert(to.end(), more.begin(), more.end()); }

// Two laps and a half of a tune: the fade in, then each splice.
bool writeLaps(const std::wstring& folder, const char* name, const std::shared_ptr<const Clip>& tune) {
  Mixer m;
  m.start(tune);
  return writeFloats(folder, std::string("vueltas-") + name, mixed(m, tune->frames / kRate * 2.5));
}

// The day's tune for 5 s, its night version crossfaded, 3 s later the end; and 1 s after it has gone.
bool writeThemeChange(const std::wstring& folder, const Clips& clips) {
  Mixer m;
  m.start(clips.at("dia-acerca-pulso"));
  std::vector<float> out = mixed(m, 5);
  m.start(clips.at("noche-acerca-pulso"));
  append(out, mixed(m, 3));
  m.endMusic();
  append(out, mixed(m, 1.6));
  return m.voices.empty() && writeFloats(folder, "cambio-de-tema", out);
}

// Two sounds one over the other at 60 %.
bool writeOverlap(const std::wstring& folder, const Clips& clips) {
  Mixer m;
  m.level = 0.6f;
  m.play(clips.at("dia-clic"));
  std::vector<float> out = mixed(m, 0.1);
  m.play(clips.at("dia-favorito"));
  append(out, mixed(m, 1));
  return m.voices.empty() && writeFloats(folder, "encimados", out);
}

// Which tune and which startup sound each day has, from 2026-01-01 on.
std::string daysList() {
  std::string days;
  SYSTEMTIME day{2026, 1, 0, 1};
  FILETIME ft;
  SystemTimeToFileTime(&day, &ft);
  for (int i = 0; i < kDaysListed; i++) {
    SYSTEMTIME d;
    FileTimeToSystemTime(&ft, &d);
    char text[16];
    sprintf_s(text, "%04d-%02d-%02d", d.wYear, d.wMonth, d.wDay);
    days += std::string(text) + " " + tuneOf(text) + " " + startupOf(text) + "\n";
    ULARGE_INTEGER n{{ft.dwLowDateTime, ft.dwHighDateTime}};
    n.QuadPart += kTicksPerDay;
    ft = {n.LowPart, n.HighPart};
  }
  return days;
}

}  // namespace

namespace sounds {

void follow(const Settings& s) {
  if (!engine) engine = std::make_unique<Engine>();
  engine->follow(s.dark, s.muteSounds, s.soundVolume);
}

void play(Cue cue) {
  if (engine) engine->play(cue);
}

void prepareStartup() {
  if (engine) engine->prepareStartup();
}

bool startupReady() { return engine && engine->startupReady(); }

void music(bool on) {
  if (engine) engine->music(on);
}

void stop() { engine.reset(); }

std::string localDay() {
  char day[32];
  if (actions::gDry && GetEnvironmentVariableA("CHRONO2_TODAY", day, sizeof day) == 10) return day;
  SYSTEMTIME t;
  GetLocalTime(&t);
  sprintf_s(day, "%04d-%02d-%02d", t.wYear, t.wMonth, t.wDay);
  return day;
}

int writeAll(const std::wstring& folder) {
  const std::optional<Decoded> decoded = writeDecoded(folder);
  if (!decoded) return 1;
  const auto& clips = decoded->clips;
  for (auto name : {"dia-acerca-acuario", "dia-acerca-pulso", "noche-acerca-acuario", "noche-acerca-pulso"})
    if (!writeLaps(folder, name, clips.at(name))) return 1;
  if (!writeThemeChange(folder, clips) || !writeOverlap(folder, clips)) return 1;
  const std::string days = daysList();
  for (auto& [name, text] : {std::pair{L"\\tiempos.txt", decoded->times}, std::pair{L"\\dias.txt", days}}) {
    FILE* f = nullptr;
    _wfopen_s(&f, (folder + name).c_str(), L"wb");
    if (!f) return 1;
    fwrite(text.data(), 1, text.size(), f);
    fclose(f);
  }
  return 0;
}

}  // namespace sounds
