#include "mpv.h"

namespace mpv {

namespace {

constexpr DWORD kLongestPath = 32768;  // Windows' own limit, in characters

// What a map of properties holds under a key.
const Node* find(const Node& map, const char* key) {
  if (map.format != kMap || !map.u.list) return nullptr;
  for (int i = 0; i < map.u.list->num; i++)
    if (!strcmp(map.u.list->keys[i], key)) return &map.u.list->values[i];
  return nullptr;
}

}  // namespace


const Api* api() {
  static Api table{};
  static const bool ok = [] {
    wchar_t exe[kLongestPath];
    const DWORD n = GetModuleFileNameW(nullptr, exe, kLongestPath);
    if (!n || n >= kLongestPath) return false;
    std::wstring path(exe, n);
    path = path.substr(0, path.find_last_of(L'\\') + 1) + L"libmpv-2.dll";
    // Only the one beside Chrono, never another found on the PATH.
    HMODULE dll = LoadLibraryExW(path.c_str(), nullptr,
                                 LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) {
      logLine("mpv: no dll (%lu)", GetLastError());
      return false;
    }
    bool all = true;
    auto get = [&](auto& f, const char* name) {
      f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(GetProcAddress(dll, name));
      all = all && f;
    };
    get(table.create, "mpv_create");
    get(table.initialize, "mpv_initialize");
    get(table.terminate_destroy, "mpv_terminate_destroy");
    get(table.set_option_string, "mpv_set_option_string");
    get(table.command, "mpv_command");
    get(table.command_async, "mpv_command_async");
    get(table.set_property_async, "mpv_set_property_async");
    get(table.get_property, "mpv_get_property");
    get(table.get_property_async, "mpv_get_property_async");
    get(table.observe_property, "mpv_observe_property");
    get(table.free_node_contents, "mpv_free_node_contents");
    get(table.wait_event, "mpv_wait_event");
    get(table.set_wakeup_callback, "mpv_set_wakeup_callback");
    get(table.render_context_create, "mpv_render_context_create");
    get(table.render_context_set_update_callback, "mpv_render_context_set_update_callback");
    get(table.render_context_update, "mpv_render_context_update");
    get(table.render_context_render, "mpv_render_context_render");
    get(table.render_context_free, "mpv_render_context_free");
    return all;
  }();
  return ok ? &table : nullptr;
}

Handle* open(std::initializer_list<std::pair<const char*, const char*>> more) {
  const Api* a = api();
  Handle* h = a ? a->create() : nullptr;
  if (!h) return nullptr;
  static const std::pair<const char*, const char*> base[] = {
      {"config", "no"},          {"load-scripts", "no"},  {"ytdl", "no"},
      {"osc", "no"},             {"terminal", "no"},      {"input-default-bindings", "no"},
      {"input-vo-keyboard", "no"}, {"access-references", "no"}, {"vo", "libmpv"},
      {"idle", "yes"},           {"osd-level", "0"},      {"osd-on-seek", "no"},
      {"sub-auto", "no"},        {"audio-file-auto", "no"}, {"cover-art-auto", "no"},
      // A subtitle file that is not UTF-8 (or UTF-16) is how most Spanish ones were saved.
      {"sub-codepage", "cp1252"},
      // The viewer gives the picture its shape (Proporción), so mpv fills what it is given.
      {"keepaspect", "no"},      {"background-color", "#000000"}};
  for (auto& [k, v] : base) a->set_option_string(h, k, v);
  for (auto& [k, v] : more) a->set_option_string(h, k, v);
  if (a->initialize(h) < 0) {
    a->terminate_destroy(h);
    return nullptr;
  }
  return h;
}

std::wstring text(const Node& map, const char* key) {
  const Node* n = find(map, key);
  return n && n->format == kString && n->u.string ? widen(n->u.string) : L"";
}

double number(const Node& map, const char* key, double none) {
  const Node* n = find(map, key);
  if (!n) return none;
  return n->format == kInt64 ? double(n->u.int64) : n->format == kDouble ? n->u.number : none;
}

bool flag(const Node& map, const char* key) {
  const Node* n = find(map, key);
  return n && n->format == kFlag && n->u.flag;
}

}  // namespace mpv
