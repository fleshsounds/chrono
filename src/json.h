// A small JSON reader (objects, arrays, strings, numbers, booleans, null), enough for library.json.
#pragma once

#include <charconv>
#include <map>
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
    return readValue(text, i, out, 0);
  }

 private:
  static constexpr int kMaxDepth = 64;  // deeper nesting is refused rather than run out of stack

  static void skipSpace(const std::string& t, size_t& i) {
    while (i < t.size() && (t[i] == ' ' || t[i] == '\n' || t[i] == '\r' || t[i] == '\t')) i++;
  }
  static void appendUtf8(std::string& out, unsigned cp) {
    if (cp < 0x80) out += char(cp);
    else if (cp < 0x800) out += char(0xC0 | cp >> 6), out += char(0x80 | (cp & 63));
    else if (cp < 0x10000)
      out += char(0xE0 | cp >> 12), out += char(0x80 | (cp >> 6 & 63)), out += char(0x80 | (cp & 63));
    else
      out += char(0xF0 | cp >> 18), out += char(0x80 | (cp >> 12 & 63)),
          out += char(0x80 | (cp >> 6 & 63)), out += char(0x80 | (cp & 63));
  }
  // Exactly four hexadecimal digits.
  static bool readHexDigits(const std::string& t, size_t& i, unsigned& value) {
    constexpr size_t kDigits = 4;
    if (i + kDigits > t.size()) return false;
    const char* from = t.data() + i;
    if (std::from_chars(from, from + kDigits, value, 16).ptr != from + kDigits) return false;
    i += kDigits;
    return true;
  }
  // A \u escape's code point (a surrogate pair's whole), from just after its "\u".
  static bool readEscapedCodePoint(const std::string& t, size_t& i, std::string& out) {
    unsigned cp = 0;
    if (!readHexDigits(t, i, cp)) return false;
    if (cp >= 0xD800 && cp < 0xDC00 && t.compare(i, 2, "\\u") == 0) {
      size_t after = i + 2;
      unsigned lo = 0;
      if (!readHexDigits(t, after, lo)) return false;
      if (lo >= 0xDC00 && lo < 0xE000) {
        i = after;
        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
      }
    }
    appendUtf8(out, cp);
    return true;
  }
  static bool readString(const std::string& t, size_t& i, std::string& out) {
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
        case 'u':
          if (!readEscapedCodePoint(t, i, out)) return false;
          break;
        default: out += c;
      }
    }
    if (i >= t.size()) return false;
    i++;
    return true;
  }
  static bool readObject(const std::string& t, size_t& i, Json& out, int depth) {
    out.type = Object;
    i++;
    skipSpace(t, i);
    if (i < t.size() && t[i] == '}') return ++i, true;
    for (;;) {
      skipSpace(t, i);
      std::string k;
      if (i >= t.size() || !readString(t, i, k)) return false;
      skipSpace(t, i);
      if (i >= t.size() || t[i] != ':') return false;
      i++;
      if (!readValue(t, i, out.fields[k], depth + 1)) return false;
      skipSpace(t, i);
      if (i < t.size() && t[i] == ',') { i++; continue; }
      if (i < t.size() && t[i] == '}') return ++i, true;
      return false;
    }
  }
  static bool readArray(const std::string& t, size_t& i, Json& out, int depth) {
    out.type = Array;
    i++;
    skipSpace(t, i);
    if (i < t.size() && t[i] == ']') return ++i, true;
    for (;;) {
      out.items.emplace_back();
      if (!readValue(t, i, out.items.back(), depth + 1)) return false;
      skipSpace(t, i);
      if (i < t.size() && t[i] == ',') { i++; continue; }
      if (i < t.size() && t[i] == ']') return ++i, true;
      return false;
    }
  }
  static bool readValue(const std::string& t, size_t& i, Json& out, int depth) {
    if (depth > kMaxDepth) return false;
    skipSpace(t, i);
    if (i >= t.size()) return false;
    const char c = t[i];
    if (c == '{') return readObject(t, i, out, depth);
    if (c == '[') return readArray(t, i, out, depth);
    if (c == '"') {
      out.type = String;
      return readString(t, i, out.s);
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
