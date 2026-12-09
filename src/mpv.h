// libmpv, the engine that plays Chrono 2's videos: libmpv-2.dll, next to Chrono.exe, loaded the
// first time a video needs it. Without it photos still work. Only what Chrono uses is declared
// here (mpv's client.h and render.h, API version 2).
#pragma once

#include "common.h"

namespace mpv {

struct Handle;
struct RenderContext;

enum Format { kNone = 0, kString = 1, kFlag = 3, kInt64 = 4, kDouble = 5, kNode = 6, kArray = 7, kMap = 8 };
enum EventId {
  kShutdown = 1,
  kGetPropertyReply = 3,
  kSetPropertyReply = 4,
  kStartFile = 6,
  kEndFile = 7,
  kFileLoaded = 8,
  kPlaybackRestart = 21,
  kPropertyChange = 22,
};
enum RenderParamType {
  kRenderEnd = 0,
  kRenderApiType = 1,
  kRenderGlInit = 2,
  kRenderGlFbo = 3,
  kRenderBlockForTime = 12,
  kRenderSwSize = 17,
  kRenderSwFormat = 18,
  kRenderSwStride = 19,
  kRenderSwPointer = 20,
};
constexpr uint64_t kUpdateFrame = 1;

struct NodeList;
struct Node {
  union {
    char* string;
    int flag;
    int64_t int64;
    double number;
    NodeList* list;
  } u;
  int format;
};
struct NodeList {
  int num;
  Node* values;
  char** keys;
};
struct Event {
  int id;
  int error;
  uint64_t reply;
  void* data;
};
struct EventProperty {
  const char* name;
  int format;
  void* data;
};
struct EventEndFile {
  int reason;  // 0 the end, 2 stopped, 3 quit, 4 an error, 5 redirected
  int error;
};
struct RenderParam {
  int type;
  void* data;
};
struct GlInit {
  void* (*getProcAddress)(void* ctx, const char* name);
  void* ctx;
};
struct GlFbo {
  int fbo, w, h, internalFormat;
};

struct Api {
  Handle* (*create)();
  int (*initialize)(Handle*);
  void (*terminate_destroy)(Handle*);
  int (*set_option_string)(Handle*, const char*, const char*);
  int (*command)(Handle*, const char**);
  int (*command_async)(Handle*, uint64_t, const char**);
  int (*set_property_async)(Handle*, uint64_t, const char*, int, void*);
  int (*get_property)(Handle*, const char*, int, void*);
  int (*get_property_async)(Handle*, uint64_t, const char*, int);
  int (*observe_property)(Handle*, uint64_t, const char*, int);
  void (*free_node_contents)(Node*);
  Event* (*wait_event)(Handle*, double);
  void (*set_wakeup_callback)(Handle*, void (*)(void*), void*);
  int (*render_context_create)(RenderContext**, Handle*, RenderParam*);
  void (*render_context_set_update_callback)(RenderContext*, void (*)(void*), void*);
  uint64_t (*render_context_update)(RenderContext*);
  int (*render_context_render)(RenderContext*, RenderParam*);
  void (*render_context_free)(RenderContext*);
};

// The engine, or null when its file is missing (or is another version).
const Api* api();
// An instance with the options every use of mpv here shares (nothing read from the user's own
// mpv, no scripts, no network, no window of its own) and `more`; null when it cannot start.
Handle* open(std::initializer_list<std::pair<const char*, const char*>> more);

extern const wchar_t* kMissing;  // "Falta el motor de video de Chrono. Reinstalá la aplicación."

// What a map of properties holds under a key.
const Node* find(const Node& map, const char* key);
std::wstring text(const Node& map, const char* key);
double number(const Node& map, const char* key, double none = 0);
bool flag(const Node& map, const char* key);

}  // namespace mpv
