// A small JSON reader (objects, arrays, strings, numbers, booleans, null), enough for library.json.
#pragma once

#include <map>
#include <memory>
#include <string>
#include <vector>

struct Json {
  enum Type { Null, Bool, Number, String, Array, Object } type = Null;
  bool b = false;
  double n = 0;
  std::string s;
  std::vector<Json> items;
  std::map<std::string, Json> fields;

  const Json& operator[](const std::string& k) const {
    static const Json none;
    auto it = fields.find(k);
    return it == fields.end() ? none : it->second;
  }
  bool boolean(bool fallback = false) const { return type == Bool ? b : fallback; }
  double number(double fallback = 0) const { return type == Number ? n : fallback; }
  std::string string(const std::string& fallback = "") const { return type == String ? s : fallback; }

  static bool parse(const std::string& text, Json& out) {
    size_t i = 0;
    return value(text, i, out, 0);
  }

 private:
  static void space(const std::string& t, size_t& i) {
    while (i < t.size() && (t[i] == ' ' || t[i] == '\n' || t[i] == '\r' || t[i] == '\t')) i++;
  }
  static bool str(const std::string& t, size_t& i, std::string& out) {
    if (t[i] != '"') return false;
    i++;
    while (i < t.size() && t[i] != '"') {
      char c = t[i++];
      if (c != '\\') {
        out += c;
        continue;
      }
      if (i >= t.size()) return false;
      c = t[i++];
      switch (c) {
        case 'n': out += '\n'; break;
        case 't': out += '\t'; break;
        case 'r': out += '\r'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'u': {
          if (i + 4 > t.size()) return false;
          unsigned cp = std::stoul(t.substr(i, 4), nullptr, 16);
          i += 4;
          if (cp >= 0xD800 && cp < 0xDC00 && i + 6 <= t.size() && t[i] == '\\' && t[i + 1] == 'u') {
            unsigned lo = std::stoul(t.substr(i + 2, 4), nullptr, 16);
            i += 6;
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
          }
          if (cp < 0x80) out += char(cp);
          else if (cp < 0x800) out += char(0xC0 | cp >> 6), out += char(0x80 | (cp & 63));
          else if (cp < 0x10000)
            out += char(0xE0 | cp >> 12), out += char(0x80 | (cp >> 6 & 63)), out += char(0x80 | (cp & 63));
          else
            out += char(0xF0 | cp >> 18), out += char(0x80 | (cp >> 12 & 63)),
                out += char(0x80 | (cp >> 6 & 63)), out += char(0x80 | (cp & 63));
          break;
        }
        default: out += c;
      }
    }
    if (i >= t.size()) return false;
    i++;
    return true;
  }
  static bool value(const std::string& t, size_t& i, Json& out, int depth) {
    if (depth > 64) return false;
    space(t, i);
    if (i >= t.size()) return false;
    const char c = t[i];
    if (c == '{') {
      out.type = Object;
      i++;
      space(t, i);
      if (i < t.size() && t[i] == '}') return ++i, true;
      for (;;) {
        space(t, i);
        std::string k;
        if (i >= t.size() || !str(t, i, k)) return false;
        space(t, i);
        if (i >= t.size() || t[i] != ':') return false;
        i++;
        if (!value(t, i, out.fields[k], depth + 1)) return false;
        space(t, i);
        if (i < t.size() && t[i] == ',') { i++; continue; }
        if (i < t.size() && t[i] == '}') return ++i, true;
        return false;
      }
    }
    if (c == '[') {
      out.type = Array;
      i++;
      space(t, i);
      if (i < t.size() && t[i] == ']') return ++i, true;
      for (;;) {
        out.items.emplace_back();
        if (!value(t, i, out.items.back(), depth + 1)) return false;
        space(t, i);
        if (i < t.size() && t[i] == ',') { i++; continue; }
        if (i < t.size() && t[i] == ']') return ++i, true;
        return false;
      }
    }
    if (c == '"') {
      out.type = String;
      return str(t, i, out.s);
    }
    if (t.compare(i, 4, "true") == 0) return out.type = Bool, out.b = true, i += 4, true;
    if (t.compare(i, 5, "false") == 0) return out.type = Bool, out.b = false, i += 5, true;
    if (t.compare(i, 4, "null") == 0) return out.type = Null, i += 4, true;
    size_t used = 0;
    try {
      out.n = std::stod(t.substr(i, 40), &used);
    } catch (...) {
      return false;
    }
    out.type = Number;
    i += used;
    return true;
  }
};
