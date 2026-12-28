#include "svg.h"

#include "common.h"

#include <map>
#include <optional>
#include <string_view>

namespace {

using std::string_view;

// Elements inside one another past this are not a drawing anyone made.
constexpr size_t kMaxDepth = 512;
// The outlines of a drawing's texts may take this much; what is past it is left out.
constexpr size_t kOutlinesLimit = 64u << 20;
// Texts are laid out at this size and scaled to their own, so a tiny one keeps its shapes.
constexpr float kLayoutSize = 100;
constexpr float kDefaultFontSize = 16;  // CSS' medium
constexpr int kNormalWeight = 400, kBoldWeight = 700;

// --- The file's elements -------------------------------------------------------------------------

struct Attribute {
  string_view name, value;  // the value as written, with its entities
};

// An element, or a stretch of characters (no tag).
struct Node {
  string_view tag;  // without the prefix of the SVG elements ("rect" for "svg:rect")
  std::vector<Attribute> attributes;
  std::vector<size_t> children;
  size_t parent = SIZE_MAX;
  size_t start = 0, startEnd = 0;  // its start tag in the source (or where the characters are)
  size_t endTag = 0, end = 0;      // its end tag
  bool closed = false;             // written "<tag/>", with no end tag
  string_view characters;
  bool raw = false;  // characters from a CDATA section, with no entities in them

  string_view attribute(string_view name) const {
    for (const auto& a : attributes)
      if (a.name == name) return a.value;
    return {};
  }
};

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

string_view trimmed(string_view s) {
  while (!s.empty() && isSpace(s.front())) s.remove_prefix(1);
  while (!s.empty() && isSpace(s.back())) s.remove_suffix(1);
  return s;
}

std::vector<string_view> split(string_view s, char at) {
  std::vector<string_view> parts;
  for (size_t from = 0; from <= s.size();) {
    const size_t to = std::min(s.find(at, from), s.size());
    parts.push_back(trimmed(s.substr(from, to - from)));
    from = to + 1;
  }
  return parts;
}

// The words of a list separated by spaces or commas.
std::vector<string_view> words(string_view s) {
  std::vector<string_view> out;
  for (size_t i = 0; i < s.size();) {
    while (i < s.size() && (isSpace(s[i]) || s[i] == ',')) i++;
    const size_t from = i;
    while (i < s.size() && !isSpace(s[i]) && s[i] != ',') i++;
    if (i > from) out.push_back(s.substr(from, i - from));
  }
  return out;
}

std::string lowered(string_view s) {
  std::string out(s);
  for (char& c : out)
    if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
  return out;
}

bool startsWith(string_view s, string_view with) { return s.substr(0, with.size()) == with; }
bool contains(string_view s, string_view part) { return s.find(part) != string_view::npos; }

// Whether `word` is one of a list's, separated by spaces.
bool hasWord(string_view list, string_view word) {
  for (size_t at = list.find(word); at != string_view::npos; at = list.find(word, at + 1)) {
    const size_t end = at + word.size();
    if ((!at || isSpace(list[at - 1])) && (end == list.size() || isSpace(list[end]))) return true;
  }
  return false;
}

class Reader {
 public:
  explicit Reader(string_view source) : source_(source) {}
  // The document's nodes in its order, or none when it is not well formed.
  std::vector<Node> read() {
    while (at_ < source_.size())
      if (!step()) return {};
    if (!open_.empty()) return {};
    dropPrefixes();
    return std::move(nodes_);
  }
  // The SVG elements' prefix with its colon ("svg:"), usually none.
  std::string prefix;

 private:
  bool step() {
    if (source_[at_] != '<') return characters(std::min(source_.find('<', at_), source_.size()), false, 0, 0);
    if (rest("<!--")) return skipPast("-->");
    if (rest("<![CDATA[")) {
      const size_t to = source_.find("]]>", at_);
      return to != string_view::npos && characters(to, true, 9, 3);
    }
    if (rest("<?")) return skipPast("?>");
    if (rest("<!")) return skipDoctype();
    return rest("</") ? endTag() : startTag();
  }
  bool rest(string_view with) const { return startsWith(source_.substr(at_), with); }
  bool skipPast(string_view what) {
    const size_t to = source_.find(what, at_);
    if (to == string_view::npos) return false;
    at_ = to + what.size();
    return true;
  }
  // (its own declarations, between brackets, have > of their own)
  bool skipDoctype() {
    const size_t bracket = source_.find('[', at_), end = source_.find('>', at_);
    if (bracket != string_view::npos && bracket < end && !skipPast("]")) return false;
    return skipPast(">");
  }
  bool characters(size_t to, bool raw, size_t before, size_t after) {
    if (!open_.empty()) {
      Node n;
      n.start = at_;
      n.characters = source_.substr(at_ + before, to - at_ - before);
      n.raw = raw;
      add(std::move(n));
    }
    at_ = to + after;
    return true;
  }
  bool endTag() {
    if (open_.empty()) return false;
    Node& n = nodes_[open_.back()];
    open_.pop_back();
    n.endTag = at_;
    if (!skipPast(">")) return false;
    n.end = at_;
    return true;
  }
  bool startTag() {
    Node n;
    n.start = at_++;
    n.tag = name();
    if (n.tag.empty()) return false;
    for (;;) {
      while (at_ < source_.size() && isSpace(source_[at_])) at_++;
      if (at_ >= source_.size()) return false;
      if (source_[at_] == '>' || rest("/>")) break;
      if (!attribute(n)) return false;
    }
    n.closed = source_[at_] == '/';
    at_ += n.closed ? 2 : 1;
    n.startEnd = n.endTag = n.end = at_;
    const bool closed = n.closed;
    const size_t index = add(std::move(n));
    if (!closed) open_.push_back(index);
    return open_.size() <= kMaxDepth;
  }
  bool attribute(Node& n) {
    Attribute a;
    a.name = name();
    while (at_ < source_.size() && isSpace(source_[at_])) at_++;
    if (a.name.empty() || at_ >= source_.size() || source_[at_] != '=') return false;
    at_++;
    while (at_ < source_.size() && isSpace(source_[at_])) at_++;
    if (at_ >= source_.size() || (source_[at_] != '"' && source_[at_] != '\'')) return false;
    const size_t to = source_.find(source_[at_], at_ + 1);
    if (to == string_view::npos) return false;
    a.value = source_.substr(at_ + 1, to - at_ - 1);
    at_ = to + 1;
    n.attributes.push_back(a);
    return true;
  }
  string_view name() {
    const size_t from = at_;
    while (at_ < source_.size() && !isSpace(source_[at_]) && !contains("=/>\"'<", source_.substr(at_, 1))) at_++;
    return source_.substr(from, at_ - from);
  }
  size_t add(Node n) {
    if (!open_.empty()) {
      n.parent = open_.back();
      nodes_[open_.back()].children.push_back(nodes_.size());
    }
    nodes_.push_back(std::move(n));
    return nodes_.size() - 1;
  }
  // The root's prefix is that of the SVG elements; any other is some program's own.
  void dropPrefixes() {
    if (nodes_.empty()) return;
    const string_view root = nodes_[0].tag;
    prefix = std::string(root.substr(0, root.find(':') + 1));
    if (prefix.empty()) return;
    for (auto& n : nodes_)
      if (startsWith(n.tag, prefix)) n.tag.remove_prefix(prefix.size());
  }

  string_view source_;
  size_t at_ = 0;
  std::vector<Node> nodes_;
  std::vector<size_t> open_;
};

// A file's bytes as text: UTF-8, or else Latin-1.
std::wstring wide(string_view s) {
  if (s.empty()) return L"";
  UINT page = CP_UTF8;
  int n = MultiByteToWideChar(page, MB_ERR_INVALID_CHARS, s.data(), int(s.size()), nullptr, 0);
  if (!n) n = MultiByteToWideChar(page = 1252, 0, s.data(), int(s.size()), nullptr, 0);
  std::wstring out(size_t(n), L'\0');
  MultiByteToWideChar(page, 0, s.data(), int(s.size()), out.data(), n);
  return out;
}

// Characters as they read, with XML's own entities and the numbered ones in place.
std::wstring readable(string_view written) {
  const std::wstring s = wide(written);
  static const std::pair<const wchar_t*, wchar_t> named[] = {
      {L"&amp;", L'&'}, {L"&lt;", L'<'}, {L"&gt;", L'>'}, {L"&quot;", L'"'}, {L"&apos;", L'\''}};
  std::wstring out;
  for (size_t i = 0; i < s.size(); i++) {
    const size_t end = s[i] == L'&' ? s.find(L';', i) : std::wstring::npos;
    if (end == std::wstring::npos) {
      out += s[i];
      continue;
    }
    const std::wstring entity = s.substr(i, end + 1 - i);
    const auto known = std::find_if(std::begin(named), std::end(named), [&](auto& n) { return entity == n.first; });
    if (known != std::end(named)) {
      out += known->second;
    } else if (entity.size() > 3 && entity[1] == L'#') {
      const bool hex = entity[2] == L'x' || entity[2] == L'X';
      const unsigned long code = wcstoul(entity.c_str() + (hex ? 3 : 2), nullptr, hex ? 16 : 10);
      if (code > 0xffff && code <= 0x10ffff) {
        out += wchar_t(0xd800 + ((code - 0x10000) >> 10));
        out += wchar_t(0xdc00 + (code & 0x3ff));
      } else if (code && code <= 0xffff) {
        out += wchar_t(code);
      }
    } else {
      out += s[i];
      continue;
    }
    i = end;
  }
  return out;
}

// --- Numbers and colors --------------------------------------------------------------------------

// The number a text starts with, and how much of the text it took (0: there is none).
double number(string_view s, size_t& used) {
  const std::string text(s.substr(0, 64));
  char* end = nullptr;
  const double value = strtod(text.c_str(), &end);
  used = size_t(end - text.c_str());
  return std::isfinite(value) ? value : 0;
}

// A length in the drawing's units: `em` is the size of its font, and `whole` what a percentage is of.
std::optional<float> length(string_view s, float em, float whole) {
  s = trimmed(s);
  size_t used = 0;
  const double value = number(s, used);
  if (!used) return std::nullopt;
  const std::string unit = lowered(trimmed(s.substr(used)));
  static const std::pair<const char*, double> units[] = {{"", 1},   {"px", 1},         {"pt", 96 / 72.}, {"pc", 16},
                                                         {"in", 96}, {"cm", 96 / 2.54}, {"mm", 96 / 25.4}};
  for (const auto& [name, size] : units)
    if (unit == name) return float(value * size);
  if (unit == "%") return float(value / 100 * whole);
  if (unit == "em") return float(value * em);
  if (unit == "rem") return float(value * kDefaultFontSize);
  if (unit == "ex") return float(value * em / 2);
  return std::nullopt;
}

std::string hexOf(double r, double g, double b) {
  char text[8];
  auto level = [](double v) { return int(std::lround(std::clamp(v, 0.0, 1.0) * 255)); };
  snprintf(text, sizeof text, "#%02x%02x%02x", level(r), level(g), level(b));
  return text;
}

struct Color {
  std::string text;
  double alpha = 1;
};

Color fromHsl(double hue, double saturation, double light, double alpha) {
  auto channel = [&](double n) {
    const double k = std::fmod(n + hue / 30, 12);
    return light - saturation * std::min(light, 1 - light) * std::max(-1.0, std::min({k - 3, 9 - k, 1.0}));
  };
  return {hexOf(channel(0), channel(8), channel(4)), alpha};
}

// A paint as Direct2D reads it; what it reads already comes back as it is.
Color plainColor(string_view value) {
  const std::string low = lowered(trimmed(value));
  if (startsWith(low, "url(")) {
    std::string out(trimmed(value));
    std::erase_if(out, [](char c) { return c == '"' || c == '\''; });
    return {out};
  }
  if (low == "rebeccapurple") return {"#663399"};
  if (low == "transparent") return {"none"};
  if (low[0] == '#' && (low.size() == 5 || low.size() == 9)) {
    const size_t digits = low.size() == 9 ? 2 : 1;
    const double alpha = double(strtoul(low.substr(1 + 3 * digits).c_str(), nullptr, 16)) / (digits == 2 ? 255 : 15);
    return {low.substr(0, 1 + 3 * digits), alpha};
  }
  const size_t open = low.find('(');
  if (open == std::string::npos || (!startsWith(low, "rgb") && !startsWith(low, "hsl")))
    return {std::string(trimmed(value))};
  // "rgb(1, 2, 3)", "rgba(1 2 3 / 50%)", "hsl(120deg, 50%, 50%)".
  std::string inside = low.substr(open + 1, low.find(')') - open - 1);
  std::replace(inside.begin(), inside.end(), '/', ' ');
  std::vector<double> parts;
  const bool hsl = low[0] == 'h';
  for (const string_view word : words(inside)) {
    size_t used = 0;
    const double v = number(word, used);
    const bool percent = contains(word, "%"), channel = parts.size() < 3 && !hsl;
    parts.push_back(percent ? v / 100 : channel ? v / 255 : v);
  }
  if (parts.size() < 3) return {std::string(trimmed(value))};
  const double alpha = parts.size() > 3 ? std::clamp(parts[3], 0.0, 1.0) : 1;
  if (!hsl) return {hexOf(parts[0], parts[1], parts[2]), alpha};
  return fromHsl(std::fmod(std::fmod(parts[0], 360) + 360, 360), std::clamp(parts[1], 0.0, 1.0),
                 std::clamp(parts[2], 0.0, 1.0), alpha);
}

// --- Style sheets --------------------------------------------------------------------------------

struct Declaration {
  std::string name, value;
  bool important = false;
};

std::vector<Declaration> declarationsOf(string_view text) {
  std::vector<Declaration> out;
  for (size_t at = 0; at < text.size();) {
    // To the next semicolon that is not inside quotes or parentheses (a data: URL has its own).
    size_t end = at;
    char quote = 0;
    for (int depth = 0; end < text.size() && (text[end] != ';' || quote || depth); end++) {
      const char c = text[end];
      if (quote) quote = c == quote ? 0 : quote;
      else if (c == '"' || c == '\'') quote = c;
      else if (c == '(') depth++;
      else if (c == ')' && depth) depth--;
    }
    const string_view one = text.substr(at, end - at);
    at = end + 1;
    const size_t colon = one.find(':');
    if (colon == string_view::npos) continue;
    string_view value = trimmed(one.substr(colon + 1));
    const size_t mark = value.rfind('!');
    const bool important = mark != string_view::npos && lowered(trimmed(value.substr(mark + 1))) == "important";
    if (important) value = trimmed(value.substr(0, mark));
    if (!value.empty()) out.push_back({lowered(trimmed(one.substr(0, colon))), std::string(value), important});
  }
  return out;
}

// "rect.a.b#c": what an element must be.
struct Compound {
  std::string tag, id;
  std::vector<std::string> classes;
  bool child = false;  // right inside the one before it (">"), not just somewhere within
};

struct Rule {
  std::vector<Compound> path;  // from the outermost to the element itself
  int weight = 0;              // CSS' specificity
  std::shared_ptr<const std::vector<Declaration>> declarations;
};

// A selector made of tags, classes and ids; false for any other (a state such as :hover, a sibling).
bool readSelector(string_view text, Rule& rule) {
  constexpr int kIdWeight = 10000, kClassWeight = 100;
  bool child = false, next = true;
  for (size_t i = 0; i < text.size();) {
    if (isSpace(text[i]) || text[i] == '>') {
      child = child || text[i] == '>';
      next = true;
      i++;
      continue;
    }
    if (next) rule.path.push_back({{}, {}, {}, child});
    child = next = false;
    Compound& c = rule.path.back();
    const char kind = text[i];
    if (kind == '*') {
      i++;
      continue;
    }
    const size_t from = kind == '.' || kind == '#' ? i + 1 : i;
    size_t to = from;
    while (to < text.size() && (isalnum(uint8_t(text[to])) || text[to] == '-' || text[to] == '_' || text[to] < 0)) to++;
    if (to == from) return false;
    const std::string name(text.substr(from, to - from));
    if (kind == '.') c.classes.push_back(name), rule.weight += kClassWeight;
    else if (kind == '#') c.id = name, rule.weight += kIdWeight;
    else c.tag = name, rule.weight++;
    i = to;
  }
  return !rule.path.empty();
}

// The rules of a style sheet, in its order. What is not a plain rule (@media, @font-face…) is passed over.
void readSheet(string_view css, std::vector<Rule>& rules) {
  for (size_t at = 0; at < css.size();) {
    while (at < css.size() && (isSpace(css[at]) || css[at] == '}')) at++;
    const size_t open = css.find('{', at), end = css.find(';', at);
    if (at < css.size() && css[at] == '@' && end < open) {  // @import, @charset
      at = end + 1;
      continue;
    }
    if (open == string_view::npos) return;
    size_t close = open + 1;
    for (int depth = 1; close < css.size(); close++) {
      depth += css[close] == '{' ? 1 : css[close] == '}' ? -1 : 0;
      if (!depth) break;
    }
    if (css[at] != '@') {
      auto body = std::make_shared<std::vector<Declaration>>(declarationsOf(css.substr(open + 1, close - open - 1)));
      for (const string_view selector : split(css.substr(at, open - at), ',')) {
        Rule rule;
        rule.declarations = body;
        if (readSelector(selector, rule)) rules.push_back(std::move(rule));
      }
    }
    at = close + 1;
  }
}

std::string withoutComments(string_view css) {
  std::string out;
  for (size_t at = 0; at < css.size();) {
    const size_t open = std::min(css.find("/*", at), css.size()), close = css.find("*/", open);
    out += css.substr(at, open - at);
    at = close == string_view::npos ? css.size() : close + 2;
  }
  return out;
}

// --- The drawing ---------------------------------------------------------------------------------

using Properties = std::map<std::string, std::string, std::less<>>;

string_view valueOf(const Properties& p, string_view name) {
  const auto it = p.find(name);
  return it == p.end() ? string_view() : string_view(it->second);
}

// The properties a text takes from the elements around it, or from its own attributes.
constexpr string_view kFontProperties[] = {
    "font-family", "font-size", "font-weight", "font-style", "font-stretch", "letter-spacing", "text-anchor",
    "dominant-baseline", "alignment-baseline", "baseline-shift", "text-decoration", "white-space", "writing-mode"};
// Paints whose colors are written again, and the opacity each one goes with.
constexpr std::pair<string_view, string_view> kPaints[] = {
    {"fill", "fill-opacity"}, {"stroke", "stroke-opacity"}, {"stop-color", "stop-opacity"}, {"color", ""}};
// What is drawn as if it were not there: a drawing with any of them is not exact.
constexpr string_view kUndrawn[] = {"mask",       "filter",         "marker",      "marker-start", "marker-mid",
                                    "marker-end", "mix-blend-mode", "paint-order", "writing-mode", "transform"};
constexpr string_view kShapes[] = {"path", "rect", "circle", "ellipse", "line", "polyline", "polygon"};
// A style sheet, once read, goes from the drawing; so does an option of a <switch> that is not the one.
constexpr string_view kTakenOut = "style";
// Where a text or part of it goes, which its outlines already say.
constexpr string_view kPlaces[] = {"x", "y", "dx", "dy", "rotate", "textLength", "lengthAdjust"};

template <size_t N>
bool among(const string_view (&list)[N], string_view name) {
  return std::find(std::begin(list), std::end(list), name) != std::end(list);
}

// How a text's letters look, from its element and those around it.
struct Look {
  std::string family;
  float size = kDefaultFontSize;
  int weight = kNormalWeight;
  bool italic = false, underlined = false, crossed = false, keepSpaces = false;
  DWRITE_FONT_STRETCH stretch = DWRITE_FONT_STRETCH_NORMAL;
  float spacing = 0;  // between letters
  std::string anchor, baseline;
  float raised = 0;  // baseline-shift, in units, upward
};

// A letter of a text (a UTF-16 unit), with the place its element gives it.
struct Letter {
  wchar_t c = 0;
  size_t stretch = 0;  // which one it is of
  std::optional<float> x, y;
  float dx = 0, dy = 0;
};

// The letters right inside one element of a text: how they look, and their own paint over the text's.
struct Stretch {
  Look look;
  std::string paint;
  float opacity = 1;  // its gradient's
};

// --- The letters' outlines -----------------------------------------------------------------------

// Writes the outlines DirectWrite gives as an SVG path, scaled and moved into place.
class PathWriter : public IDWriteGeometrySink {
 public:
  std::string path;
  float scale = 1, x = 0, y = 0;

  STDMETHOD_(ULONG, AddRef)() override { return 1; }
  STDMETHOD_(ULONG, Release)() override { return 1; }
  STDMETHOD(QueryInterface)(REFIID, void** out) override {
    *out = nullptr;
    return E_NOINTERFACE;
  }
  STDMETHOD_(void, SetFillMode)(D2D1_FILL_MODE) override {}
  STDMETHOD_(void, SetSegmentFlags)(D2D1_PATH_SEGMENT) override {}
  STDMETHOD_(void, BeginFigure)(D2D1_POINT_2F at, D2D1_FIGURE_BEGIN) override { add('M', &at, 1); }
  STDMETHOD_(void, AddLines)(const D2D1_POINT_2F* to, UINT count) override {
    for (UINT i = 0; i < count; i++) add('L', to + i, 1);
  }
  STDMETHOD_(void, AddBeziers)(const D2D1_BEZIER_SEGMENT* to, UINT count) override {
    for (UINT i = 0; i < count; i++) add('C', &to[i].point1, 3);
  }
  STDMETHOD_(void, EndFigure)(D2D1_FIGURE_END) override { path += 'Z'; }
  STDMETHOD(Close)() override { return S_OK; }

  void rectangle(float left, float top, float width, float height) {
    const float right = left + width, bottom = top + height;
    const D2D1_POINT_2F corners[] = {{left, top}, {right, top}, {right, bottom}, {left, bottom}};
    BeginFigure(corners[0], D2D1_FIGURE_BEGIN_FILLED);
    AddLines(corners + 1, 3);
    EndFigure(D2D1_FIGURE_END_CLOSED);
  }

 private:
  void add(char command, const D2D1_POINT_2F* points, int count) {
    path += command;
    char text[64];
    for (int i = 0; i < count; i++) {
      snprintf(text, sizeof text, "%s%.6g %.6g", i ? " " : "", x + points[i].x * scale, y + points[i].y * scale);
      path += text;
    }
  }
};

// Takes a laid out text's glyphs and lines to a PathWriter, its baseline at the writer's place.
class OutlineRenderer : public IDWriteTextRenderer {
 public:
  explicit OutlineRenderer(PathWriter& out) : out_(out) {}

  STDMETHOD_(ULONG, AddRef)() override { return 1; }
  STDMETHOD_(ULONG, Release)() override { return 1; }
  STDMETHOD(QueryInterface)(REFIID, void** out) override {
    *out = nullptr;
    return E_NOINTERFACE;
  }
  STDMETHOD(IsPixelSnappingDisabled)(void*, BOOL* disabled) override {
    *disabled = TRUE;
    return S_OK;
  }
  STDMETHOD(GetCurrentTransform)(void*, DWRITE_MATRIX* m) override {
    *m = {1, 0, 0, 1, 0, 0};
    return S_OK;
  }
  STDMETHOD(GetPixelsPerDip)(void*, FLOAT* pixels) override {
    *pixels = 1;
    return S_OK;
  }
  STDMETHOD(DrawGlyphRun)(void*, FLOAT x, FLOAT, DWRITE_MEASURING_MODE, const DWRITE_GLYPH_RUN* run,
                          const DWRITE_GLYPH_RUN_DESCRIPTION*, IUnknown*) override {
    const float from = out_.x;
    out_.x += x * out_.scale;
    const HRESULT hr =
        run->fontFace->GetGlyphRunOutline(run->fontEmSize, run->glyphIndices, run->glyphAdvances, run->glyphOffsets,
                                          run->glyphCount, run->isSideways, run->bidiLevel % 2, &out_);
    out_.x = from;
    return hr;
  }
  STDMETHOD(DrawUnderline)(void*, FLOAT x, FLOAT, const DWRITE_UNDERLINE* u, IUnknown*) override {
    out_.rectangle(x, u->offset, u->width, u->thickness);
    return S_OK;
  }
  STDMETHOD(DrawStrikethrough)(void*, FLOAT x, FLOAT, const DWRITE_STRIKETHROUGH* s, IUnknown*) override {
    out_.rectangle(x, s->offset, s->width, s->thickness);
    return S_OK;
  }
  STDMETHOD(DrawInlineObject)(void*, FLOAT, FLOAT, IDWriteInlineObject*, BOOL, BOOL, IUnknown*) override {
    return S_OK;
  }

 private:
  PathWriter& out_;
};

// A font of this PC, as DirectWrite is asked for it.
struct Face {
  std::wstring family;
  DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_NORMAL;
  DWRITE_FONT_STYLE style = DWRITE_FONT_STYLE_NORMAL;
  DWRITE_FONT_STRETCH stretch = DWRITE_FONT_STRETCH_NORMAL;
};

class Fonts {
 public:
  Fonts() {
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory3),
                        reinterpret_cast<IUnknown**>(factory_.GetAddressOf()));
    if (!factory_) return;
    factory_->GetSystemFontCollection(&families_);
    factory_->GetSystemFontSet(&all_);
  }
  bool ready() const { return families_ && all_; }

  // The text laid out at kLayoutSize on one line, or null.
  ComPtr<IDWriteTextLayout> layout(const std::wstring& text, const Look& look) {
    constexpr float kNoLimit = 1e7f;
    const Face face = find(look);
    ComPtr<IDWriteTextFormat> format;
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(factory_->CreateTextFormat(face.family.c_str(), nullptr, face.weight, face.style, face.stretch,
                                          kLayoutSize, L"", &format)) ||
        FAILED(format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP)) ||
        FAILED(factory_->CreateTextLayout(text.c_str(), UINT32(text.size()), format.Get(), kNoLimit, kNoLimit,
                                          &layout)))
      return nullptr;
    const DWRITE_TEXT_RANGE all{0, UINT32(text.size())};
    if (look.underlined) layout->SetUnderline(TRUE, all);
    if (look.crossed) layout->SetStrikethrough(TRUE, all);
    ComPtr<IDWriteTextLayout1> spaced;
    if (look.spacing && SUCCEEDED(layout.As(&spaced)))
      spaced->SetCharacterSpacing(0, look.spacing * kLayoutSize / look.size, 0, all);
    return layout;
  }

  // How far below its place the baseline goes for `dominant-baseline`, in units.
  float below(const Look& look) {
    constexpr string_view kItself[] = {"", "auto", "alphabetic", "baseline"};
    if (among(kItself, look.baseline)) return 0;
    const Face face = find(look);
    UINT32 index = 0;
    BOOL exists = FALSE;
    ComPtr<IDWriteFontFamily> family;
    ComPtr<IDWriteFont> font;
    families_->FindFamilyName(face.family.c_str(), &index, &exists);
    if (!exists || FAILED(families_->GetFontFamily(index, &family)) ||
        FAILED(family->GetFirstMatchingFont(face.weight, face.stretch, face.style, &font)))
      return 0;
    DWRITE_FONT_METRICS m{};
    font->GetMetrics(&m);
    const float unit = look.size / m.designUnitsPerEm;
    if (look.baseline == "middle") return m.xHeight * unit / 2;
    if (look.baseline == "central") return (m.ascent - m.descent) * unit / 2;
    if (look.baseline == "hanging") return m.ascent * unit * 0.8f;
    if (contains(look.baseline, "before") || look.baseline == "text-top") return m.ascent * unit;
    if (contains(look.baseline, "after") || look.baseline == "text-bottom" || look.baseline == "ideographic")
      return -(m.descent * unit);
    return 0;
  }

 private:
  // The first font of the list that this PC has, or the one a browser falls back to.
  Face find(const Look& look) {
    static const std::pair<const char*, const wchar_t*> generic[] = {
        {"serif", L"Times New Roman"}, {"sans-serif", L"Arial"},        {"monospace", L"Consolas"},
        {"cursive", L"Comic Sans MS"}, {"fantasy", L"Impact"},          {"system-ui", L"Segoe UI"},
        {"helvetica", L"Arial"},       {"times", L"Times New Roman"},   {"courier", L"Courier New"}};
    const std::string key = look.family + '|' + std::to_string(look.weight) + (look.italic ? 'i' : 'n') +
                            std::to_string(look.stretch);
    if (const auto known = found_.find(key); known != found_.end()) return known->second;
    Face face{L"Times New Roman", DWRITE_FONT_WEIGHT(look.weight),
              look.italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL, look.stretch};
    for (const string_view quoted : split(look.family, ',')) {
      std::string name(quoted);
      std::erase_if(name, [](char c) { return c == '"' || c == '\''; });
      if (name.empty()) continue;
      const std::wstring given = widen(name);
      UINT32 index = 0;
      BOOL exists = FALSE;
      families_->FindFamilyName(given.c_str(), &index, &exists);
      if (exists) {
        face.family = given;
        break;
      }
      const std::string low = lowered(name);
      const auto alias = std::find_if(std::begin(generic), std::end(generic), [&](auto& g) { return low == g.first; });
      if (alias != std::end(generic)) {
        face.family = alias->second;
        break;
      }
      if (findFace(given, face)) break;
    }
    return found_[key] = face;
  }

  // A font by the name of one of its faces: "Arial Black", "Segoe UI Semibold", "ArialMT".
  bool findFace(const std::wstring& name, Face& face) {
    for (const DWRITE_FONT_PROPERTY_ID kind :
         {DWRITE_FONT_PROPERTY_ID_WIN32_FAMILY_NAME, DWRITE_FONT_PROPERTY_ID_FULL_NAME,
          DWRITE_FONT_PROPERTY_ID_POSTSCRIPT_NAME}) {
      const DWRITE_FONT_PROPERTY wanted{kind, name.c_str(), L""};
      ComPtr<IDWriteFontSet> matching;
      ComPtr<IDWriteFontFaceReference> reference;
      ComPtr<IDWriteFontFace3> font;
      ComPtr<IDWriteLocalizedStrings> names;
      UINT32 size = 0;
      if (FAILED(all_->GetMatchingFonts(&wanted, 1, &matching)) || !matching->GetFontCount() ||
          FAILED(matching->GetFontFaceReference(0, &reference)) || FAILED(reference->CreateFontFace(&font)) ||
          FAILED(font->GetFamilyNames(&names)) || FAILED(names->GetStringLength(0, &size)))
        continue;
      face.family.resize(size + 1);
      names->GetString(0, face.family.data(), size + 1);
      face.family.resize(size);
      face.weight = std::max(face.weight, font->GetWeight());
      face.stretch = font->GetStretch();
      if (font->GetStyle() != DWRITE_FONT_STYLE_NORMAL) face.style = font->GetStyle();
      return true;
    }
    return false;
  }

  ComPtr<IDWriteFactory3> factory_;
  ComPtr<IDWriteFontCollection> families_;
  ComPtr<IDWriteFontSet> all_;
  std::map<std::string, Face> found_;
};

// --- Writing it again ----------------------------------------------------------------------------

class Rewriter {
 public:
  Rewriter(std::string source, float width, float height)
      : source_(std::move(source)), width_(width), height_(height) {}

  PlainSvg run() {
    Reader reader(source_);
    nodes_ = reader.read();
    prefix_ = reader.prefix;
    if (nodes_.empty()) return {std::move(source_)};
    declared_.resize(nodes_.size());
    readSheets();
    for (size_t i = 0; i < nodes_.size();) i = element(i);
    return {assembled(), exact_};
  }

 private:
  struct Change {
    size_t from, to;
    std::string text;
  };

  void readSheets() {
    for (const auto& n : nodes_) {
      if (n.tag != kTakenOut) continue;
      std::string css;
      for (const size_t c : n.children) {
        const Node& text = nodes_[c];
        css += text.raw ? std::string(text.characters) : narrow(readable(text.characters));
      }
      readSheet(withoutComments(css), rules_);
      changes_.push_back({n.start, n.end, ""});
    }
    std::stable_sort(rules_.begin(), rules_.end(), [](const Rule& a, const Rule& b) { return a.weight < b.weight; });
    for (const auto& n : nodes_)
      if (n.tag == "pattern" || n.tag == "symbol") undrawable_.push_back(n.attribute("id"));
  }

  // Writes one element as it must be, and answers with the next to look at.
  size_t element(size_t i) {
    const Node& n = nodes_[i];
    if (n.tag == "text") {
      changes_.push_back({n.start, n.end, outlines(i)});
      return pastSubtree(i);
    }
    if (n.tag == kTakenOut) return pastSubtree(i);
    if (n.tag == "switch") pickOne(n);
    if (n.tag == "foreignObject") {
      exact_ = false;
      return pastSubtree(i);
    }
    if (!n.tag.empty()) restyle(i);
    return i + 1;
  }

  size_t pastSubtree(size_t i) const {
    size_t next = i + 1;
    while (next < nodes_.size() && nodes_[next].start < nodes_[i].end) next++;
    return next;
  }

  // Only the first of a <switch> that can be drawn shows: the rest go.
  void pickOne(const Node& n) {
    bool picked = false;
    for (const size_t c : n.children) {
      Node& option = nodes_[c];
      if (option.tag.empty()) continue;
      const bool fits = !picked && option.tag != "foreignObject" && option.attribute("requiredExtensions").empty();
      if (!fits) changes_.push_back({option.start, option.end, ""}), option.tag = kTakenOut;
      picked = picked || fits;
    }
  }

  bool matches(const Compound& c, const Node& n) const {
    if (!c.tag.empty() && c.tag != n.tag) return false;
    if (!c.id.empty() && c.id != n.attribute("id")) return false;
    return std::all_of(c.classes.begin(), c.classes.end(),
                       [&](string_view one) { return hasWord(n.attribute("class"), one); });
  }

  bool matches(const Rule& rule, size_t i) const {
    if (!matches(rule.path.back(), nodes_[i])) return false;
    bool child = rule.path.back().child;
    size_t at = nodes_[i].parent;
    for (size_t step = rule.path.size() - 1; step-- > 0;) {
      while (at != SIZE_MAX && !child && !matches(rule.path[step], nodes_[at])) at = nodes_[at].parent;
      if (at == SIZE_MAX || !matches(rule.path[step], nodes_[at])) return false;
      child = rule.path[step].child;
      at = nodes_[at].parent;
    }
    return true;
  }

  // What an element's own style ends up saying, with its style sheets in it and its paints as
  // Direct2D reads them; `touched` when that is not what the file says.
  struct Declared {
    Properties properties;
    bool touched = false;
  };

  const Declared& declared(size_t i) {
    if (declared_[i]) return *declared_[i];
    Declared d;
    const Node& n = nodes_[i];
    // From the least to the most binding: attributes, the sheets' rules, the element's own style, and
    // then what is !important in the same order.
    for (const auto& a : n.attributes) {
      const bool paint =
          std::any_of(std::begin(kPaints), std::end(kPaints), [&](auto& p) { return p.first == a.name; });
      if (paint && plainColor(a.value).text != a.value) d.properties[std::string(a.name)] = a.value, d.touched = true;
    }
    std::vector<const Rule*> matching;
    for (const auto& rule : rules_)
      if (matches(rule, i)) matching.push_back(&rule);
    const auto own = declarationsOf(narrow(readable(n.attribute("style"))));
    for (const bool important : {false, true}) {
      auto take = [&](const std::vector<Declaration>& list) {
        for (const auto& one : list)
          if (one.important == important) setProperty(d.properties, one);
      };
      for (const Rule* rule : matching) take(*rule->declarations);
      take(own);
    }
    d.touched = d.touched || !matching.empty() || contains(n.attribute("style"), "!");
    plainPaints(n, d);
    return declared_[i].emplace(std::move(d));
  }

  void setProperty(Properties& to, const Declaration& one) {
    // (A value worked out from others cannot be: the one from before stays.)
    if (contains(one.value, "var(") || contains(one.value, "calc(")) {
      exact_ = false;
      return;
    }
    if (one.name == "font") readFont(to, one.value);
    else to[one.name] = one.value;
  }

  // "italic bold 12px/1.2 Arial, sans-serif", each part apart.
  static void readFont(Properties& to, string_view value) {
    to["font-weight"] = to["font-style"] = "normal";
    for (const string_view word : words(value)) {
      if (isdigit(uint8_t(word[0])) || word[0] == '.') {
        const string_view size = word.substr(0, word.find('/'));
        size_t used = 0;
        if (number(size, used) >= 100 && used == size.size()) {  // a weight
          to["font-weight"] = size;
          continue;
        }
        to["font-size"] = size;
        to["font-family"] = trimmed(value.substr(size_t(word.data() + word.size() - value.data())));
        return;
      }
      if (word == "italic" || word == "oblique") to["font-style"] = word;
      if (word == "bold" || word == "bolder" || word == "lighter") to["font-weight"] = word;
    }
  }

  void plainPaints(const Node& n, Declared& d) {
    for (const auto& [paint, opacity] : kPaints) {
      const auto it = d.properties.find(paint);
      if (it == d.properties.end()) continue;
      const Color color = plainColor(it->second);
      if (color.text != it->second) d.touched = true;
      it->second = color.text;
      if (color.alpha >= 1 || opacity.empty()) continue;
      const string_view given = d.properties.count(opacity) ? valueOf(d.properties, opacity) : n.attribute(opacity);
      char text[32];
      snprintf(text, sizeof text, "%.4g", color.alpha * length(given, 1, 1).value_or(1));
      d.properties[std::string(opacity)] = text;
    }
  }

  // Whether the element uses what is not drawn: a mask, a filter, a pattern, a symbol.
  void judge(const Node& n, const Properties& own) {
    auto value = [&](string_view name) { return own.count(name) ? valueOf(own, name) : n.attribute(name); };
    for (const string_view name : kUndrawn) {
      // (a transform is drawn from the attribute, not from the style)
      const string_view v = name == "transform" ? valueOf(own, name) : value(name);
      constexpr string_view kNothing[] = {"", "none", "normal", "horizontal-tb", "lr-tb", "lr"};
      if (!among(kNothing, v)) exact_ = false;
    }
    // (a picture of another file is not looked for)
    const string_view picture = n.attribute("xlink:href").empty() ? n.attribute("href") : n.attribute("xlink:href");
    if (n.tag == "image" && !startsWith(trimmed(picture), "data:")) exact_ = false;
    constexpr string_view kReferences[] = {"fill", "stroke", "href", "xlink:href"};
    for (const string_view name : kReferences) {
      const string_view v = value(name);
      const size_t hash = v.find('#');
      if (hash == string_view::npos || (!startsWith(v, "url(") && hash)) continue;
      const string_view id = v.substr(hash + 1, v.find(')') - hash - 1);
      if (std::find(undrawable_.begin(), undrawable_.end(), id) != undrawable_.end()) exact_ = false;
    }
  }

  // An element's own property, from its style or its attribute; `inherited`, that of the nearest element
  // around it that says one.
  string_view own(size_t i, string_view name) {
    const Properties& p = declared(i).properties;
    return p.count(name) ? valueOf(p, name) : nodes_[i].attribute(name);
  }
  string_view inherited(size_t i, string_view name) {
    for (; i != SIZE_MAX; i = nodes_[i].parent)
      if (const string_view v = own(i, name); !v.empty() && v != "inherit") return v;
    return {};
  }

  static float opacityOf(string_view v) { return std::clamp(length(v, 1, 1).value_or(1), 0.f, 1.f); }

  // How opaque the gradient an element is painted with is, which Direct2D leaves out (a plain color it does
  // fade): none for one with no gradient.
  std::optional<float> gradientPaint(size_t i) {
    const string_view fill = inherited(i, "fill"), stroke = inherited(i, "stroke");
    const bool byFill = startsWith(fill, "url("), byStroke = startsWith(stroke, "url(");
    if (!byFill && !byStroke) return std::nullopt;
    const float filled = byFill ? opacityOf(inherited(i, "fill-opacity")) : 1;
    const float stroked = byStroke ? opacityOf(inherited(i, "stroke-opacity")) : 1;
    if (fill == "none" || stroke.empty() || stroke == "none") return filled * stroked;
    if (filled < 1 || stroked < 1) exact_ = false;  // (its fill and its stroke, each its own)
    return 1.f;
  }
  // And with the element's own opacity, which it leaves out as well.
  float gradientOpacity(size_t i) {
    const auto paint = gradientPaint(i);
    return paint ? *paint * opacityOf(own(i, "opacity")) : 1;
  }

  // (With a single thing inside, Direct2D hands a group's opacity to it, and a gradient loses it. The name
  // goes with the group, so a <use> of the shape fades as well.)
  std::string faded(string_view id, float opacity) const {
    std::string group = "<" + prefix_ + "g";
    if (!id.empty()) attribute(group, "id", id);
    char text[16];
    snprintf(text, sizeof text, "%.4g", opacity);
    attribute(group, "opacity", text);
    return group + "><" + prefix_ + "g/>";
  }

  bool fewInside(const Node& n) const {
    return std::count_if(n.children.begin(), n.children.end(), [&](size_t c) { return !nodes_[c].tag.empty(); }) < 2;
  }

  // An element's start tag as Direct2D wants it, when it is not so already.
  void restyle(size_t i) {
    const Node& n = nodes_[i];
    const Declared& d = declared(i);
    judge(n, d.properties);
    // (A link and the option that shows of a <switch> are groups of shapes.)
    const bool group = n.tag == "a" || n.tag == "switch";
    const bool link = !n.attribute("href").empty() && n.tag != "a" && n.attribute("xlink:href").empty();
    const bool clips = n.parent != SIZE_MAX && nodes_[n.parent].tag == "clipPath";
    const float opacity = among(kShapes, n.tag) && !clips ? gradientOpacity(i) : 1;
    const bool holds = (n.tag == "g" || n.tag == "svg" || group) && !n.closed;
    const bool lone = holds && fewInside(n) && opacityOf(own(i, "opacity")) < 1;
    if (!d.touched && !group && !link && !lone && opacity >= 1) return;
    std::string tag = opacity < 1 ? faded(n.attribute("id"), opacity) : "";
    ((tag += '<') += prefix_) += group ? "g" : n.tag;
    Properties properties = d.properties;
    if (opacity < 1) properties.erase("opacity");
    for (const auto& a : n.attributes) {
      if (a.name == "style" || a.name == "class") continue;
      if (opacity < 1 && (a.name == "opacity" || a.name == "id")) continue;
      if (a.name == "href" && link) {
        attribute(tag, "xmlns:xlink", "http://www.w3.org/1999/xlink");
        attribute(tag, "xlink:href", a.value);
      } else if (a.name != "xmlns:xlink" || !link) {
        attribute(tag, a.name, a.value);
      }
    }
    if (const std::string style = styleOf(properties); !style.empty()) attribute(tag, "style", style);
    changes_.push_back({n.start, n.startEnd, tag + (n.closed ? "/>" : ">") + (lone ? "<" + prefix_ + "g/>" : "")});
    if (opacity < 1) changes_.push_back({n.end, n.end, "</" + prefix_ + "g>"});
    if (group && !n.closed) changes_.push_back({n.endTag, n.end, "</" + prefix_ + "g>"});
  }

  static void attribute(std::string& tag, string_view name, string_view value) {
    const char quote = contains(value, "\"") ? '\'' : '"';
    ((((tag += ' ') += name) += '=') += quote) += value;
    tag += quote;
  }

  // (The fonts are in the outlines already. What Direct2D takes has no quotes or marks of its own.)
  static std::string styleOf(const Properties& properties) {
    std::string out;
    for (const auto& [name, value] : properties)
      if (!among(kFontProperties, name) && value.find_first_of("\"<&") == std::string::npos)
        (((out += name) += ':') += value) += ';';
    return out;
  }

  // --- Texts ---

  // A text as a group with the outlines of its letters, a path for each stretch of them. (One that clips
  // is the paths alone, each with the text's own place: a group clips everything away.)
  std::string outlines(size_t i) {
    const Node& n = nodes_[i];
    const Declared& d = declared(i);
    judge(n, d.properties);
    const bool clips = n.parent != SIZE_MAX && nodes_[n.parent].tag == "clipPath";
    std::string group, paths;
    for (const auto& a : n.attributes)
      if (a.name != "style" && a.name != "class" && !among(kPlaces, a.name) && !among(kFontProperties, a.name))
        attribute(group, a.name, a.value);
    pathTag_ = "<" + prefix_ + "path" + (clips ? group : "");
    if (const std::string style = styleOf(d.properties); !style.empty()) attribute(group, "style", style);
    letters_.clear();
    stretches_.clear();
    collect(i, lookOf(i), "");
    if (clips)
      for (Stretch& s : stretches_) s.opacity = 1;
    while (!letters_.empty() && letters_.back().c == L' ' && !lookOf(letters_.back()).keepSpaces) letters_.pop_back();
    place();
    draw(paths);
    if (clips) return paths;
    return "<" + prefix_ + "g" + group + "><" + prefix_ + "g/>" + paths + "</" + prefix_ + "g>";
  }

  const Look& lookOf(const Letter& l) const { return stretches_[l.stretch].look; }

  // The look a text inherits: its ancestors' and its own properties, from the outermost in.
  Look lookOf(size_t i) {
    std::vector<size_t> line;
    for (size_t at = i; at != SIZE_MAX; at = nodes_[at].parent) line.push_back(at);
    Look look;
    for (auto it = line.rbegin(); it != line.rend(); ++it) look = changed(look, *it);
    return look;
  }

  // `look` as element `i` changes it.
  Look changed(Look look, size_t i) {
    const Properties& own = declared(i).properties;
    const Node& n = nodes_[i];
    auto value = [&](string_view name) { return trimmed(own.count(name) ? valueOf(own, name) : n.attribute(name)); };
    if (const auto v = value("font-family"); !v.empty()) look.family = narrow(readable(v));
    if (const auto v = value("font-size"); !v.empty()) look.size = fontSize(v, look.size);
    if (const auto v = value("font-weight"); !v.empty()) look.weight = fontWeight(v, look.weight);
    if (const auto v = value("font-style"); !v.empty()) look.italic = v != "normal";
    if (const auto v = value("font-stretch"); !v.empty()) look.stretch = stretchOf(v);
    if (const auto v = value("letter-spacing"); !v.empty()) look.spacing = length(v, look.size, look.size).value_or(0);
    if (const auto v = value("text-anchor"); !v.empty()) look.anchor = v;
    for (const string_view name : {string_view("dominant-baseline"), string_view("alignment-baseline")})
      if (const auto v = value(name); !v.empty()) look.baseline = v;
    if (const auto v = value("text-decoration"); !v.empty())
      look.underlined = contains(v, "underline"), look.crossed = contains(v, "line-through");
    if (const auto v = n.attribute("xml:space"); !v.empty()) look.keepSpaces = v == "preserve";
    if (const auto v = value("white-space"); !v.empty()) look.keepSpaces = startsWith(v, "pre");
    constexpr float kSuper = 0.33f, kSub = -0.2f;  // of the letters' size
    if (const auto v = value("baseline-shift"); !v.empty())
      look.raised += v == "super" ? look.size * kSuper
                     : v == "sub" ? look.size * kSub
                                  : length(v, look.size, look.size).value_or(0);
    return look;
  }

  static float fontSize(string_view v, float inherited) {
    static const std::pair<string_view, float> named[] = {
        {"xx-small", 9.f}, {"x-small", 10.f}, {"small", 13.f},   {"medium", kDefaultFontSize},
        {"large", 18.f},   {"x-large", 24.f}, {"xx-large", 32.f}};
    for (const auto& [name, size] : named)
      if (v == name) return size;
    constexpr float kStep = 1.2f;  // from one of those sizes to the next
    const float size = v == "larger"    ? inherited * kStep
                       : v == "smaller" ? inherited / kStep
                                        : length(v, inherited, inherited).value_or(inherited);
    return size >= 0 ? size : inherited;
  }

  static int fontWeight(string_view v, int inherited) {
    if (v == "normal") return kNormalWeight;
    if (v == "bold") return kBoldWeight;
    if (v == "bolder") return inherited < 600 ? kBoldWeight : 900;
    if (v == "lighter") return inherited > 500 ? kNormalWeight : 100;
    size_t used = 0;
    const double weight = number(v, used);
    return used ? std::clamp(int(weight), 1, 999) : inherited;
  }

  static DWRITE_FONT_STRETCH stretchOf(string_view v) {
    static const string_view named[] = {"ultra-condensed", "extra-condensed", "condensed",
                                        "semi-condensed",  "normal",          "semi-expanded",
                                        "expanded",        "extra-expanded",  "ultra-expanded"};
    for (size_t i = 0; i < std::size(named); i++)
      if (v == named[i]) return DWRITE_FONT_STRETCH(i + 1);
    return DWRITE_FONT_STRETCH_NORMAL;
  }

  // The letters of a text element and of those inside it, in order, with its spaces run together.
  void collect(size_t i, const Look& look, const std::string& paint) {
    const size_t stretch = stretches_.size();
    // (The text's own opacity is its group's.)
    stretches_.push_back({look, paint, nodes_[i].tag == "text" ? gradientPaint(i).value_or(1) : gradientOpacity(i)});
    ranges_.push_back({i, letters_.size(), 0});
    const size_t range = ranges_.size() - 1;
    for (const size_t c : nodes_[i].children) {
      const Node& child = nodes_[c];
      if (child.tag == "tspan" || child.tag == "a") {
        const Declared& d = declared(c);
        judge(child, d.properties);
        if (valueOf(d.properties, "display") == "none" || child.attribute("display") == "none") continue;
        std::string own = paint;
        for (const auto& [name, opacity] : kPaints)
          for (const string_view one : {name, opacity})
            if (!one.empty() && !child.attribute(one).empty()) (((own += one) += ':') += child.attribute(one)) += ';';
        collect(c, changed(look, c), own + styleOf(d.properties));
      } else if (!child.tag.empty()) {
        if (child.tag != "title" && child.tag != "desc" && !contains(child.tag, ":")) exact_ = false;  // (along a path)
      } else {
        for (wchar_t letter : child.raw ? wide(child.characters) : readable(child.characters)) {
          if (letter == L'\n' || letter == L'\r' || letter == L'\t') letter = L' ';
          if (letter == L' ' && !look.keepSpaces && (letters_.empty() || letters_.back().c == L' ')) continue;
          letters_.push_back({letter, stretch});
        }
      }
    }
    ranges_[range].end = letters_.size();
  }

  // The places the elements give their letters, those further in having the last word.
  void place() {
    for (const Range& r : ranges_) {
      const Node& n = nodes_[r.node];
      auto each = [&](string_view name, float whole, auto&& set) {
        size_t at = r.begin;
        const size_t end = std::min(r.end, letters_.size());
        for (const string_view word : words(n.attribute(name))) {
          if (at >= end) break;
          if (const auto v = length(word, lookOf(letters_[at]).size, whole)) set(letters_[at], *v);
          at++;
          while (at < end && IS_LOW_SURROGATE(letters_[at].c)) at++;
        }
      };
      each("x", width_, [](Letter& l, float v) { l.x = v; });
      each("y", height_, [](Letter& l, float v) { l.y = v; });
      each("dx", width_, [](Letter& l, float v) { l.dx = v; });
      each("dy", height_, [](Letter& l, float v) { l.dy = v; });
    }
    ranges_.clear();
  }

  // Lays the letters out along the line and writes their outlines. A place of its own (x or y) starts
  // a part of the text anchored by itself.
  void draw(std::string& out) {
    if (letters_.empty()) return;
    if (!fonts_) fonts_ = std::make_unique<Fonts>();
    if (!fonts_->ready() || outlineBytes_ > kOutlinesLimit) {
      exact_ = false;
      return;
    }
    float x = 0, y = 0;
    for (size_t at = 0; at < letters_.size();) {
      x = letters_[at].x.value_or(x);
      y = letters_[at].y.value_or(y);
      const float from = x;
      std::vector<Piece> part;
      do {
        size_t end = at + 1;
        while (end < letters_.size() && follows(letters_[end], letters_[at])) end++;
        std::wstring text;
        for (size_t k = at; k < end; k++) text += letters_[k].c;
        x += letters_[at].dx;
        y += letters_[at].dy;
        const Stretch& stretch = stretches_[letters_[at].stretch];
        Piece piece{stretch.look.size > 0 ? fonts_->layout(text, stretch.look) : nullptr, &stretch, x, y};
        DWRITE_TEXT_METRICS m{};
        if (piece.layout && SUCCEEDED(piece.layout->GetMetrics(&m)))
          x += m.widthIncludingTrailingWhitespace * stretch.look.size / kLayoutSize;
        part.push_back(std::move(piece));
        at = end;
      } while (at < letters_.size() && !letters_[at].x && !letters_[at].y);
      const std::string& anchor = part.front().stretch->look.anchor;
      const float back = anchor == "middle" ? (x - from) / 2 : anchor == "end" ? x - from : 0;
      for (const Piece& piece : part) write(piece, back, out);
      x -= back;
    }
  }

  struct Piece {
    ComPtr<IDWriteTextLayout> layout;
    const Stretch* stretch;
    float x, y;
  };

  static bool follows(const Letter& l, const Letter& first) {
    return l.stretch == first.stretch && !l.x && !l.y && !l.dx && !l.dy;
  }

  void write(const Piece& piece, float back, std::string& out) {
    if (!piece.layout) return;
    const Look& look = piece.stretch->look;
    PathWriter path;
    path.scale = look.size / kLayoutSize;
    path.x = piece.x - back;
    path.y = piece.y + fonts_->below(look) - look.raised;
    OutlineRenderer renderer(path);
    piece.layout->Draw(nullptr, &renderer, 0, 0);
    if (path.path.empty()) return;  // (spaces)
    outlineBytes_ += path.path.size();
    const float opacity = piece.stretch->opacity;
    if (opacity < 1) out += faded("", opacity);
    out += pathTag_;
    attribute(out, "style", piece.stretch->paint + "fill-rule:nonzero;");
    attribute(out, "d", path.path);
    out += "/>";
    if (opacity < 1) out += "</" + prefix_ + "g>";
  }

  // The source with its changes in place.
  std::string assembled() {
    if (changes_.empty()) return std::move(source_);
    // (What closes an element goes before the end tag of the one around it.)
    std::stable_sort(changes_.begin(), changes_.end(),
                     [](const Change& a, const Change& b) { return std::tie(a.from, a.to) < std::tie(b.from, b.to); });
    std::string out;
    size_t at = 0;
    for (const auto& c : changes_) {
      if (c.from < at) continue;  // inside something taken out whole
      out.append(source_, at, c.from - at).append(c.text);
      at = c.to;
    }
    return out.append(source_, at);
  }

  std::string source_, prefix_;
  float width_, height_;
  bool exact_ = true;
  std::vector<Node> nodes_;
  std::vector<std::optional<Declared>> declared_;
  std::vector<Rule> rules_;
  std::vector<string_view> undrawable_;  // the ids of patterns and symbols
  std::vector<Change> changes_;
  // The text being written.
  struct Range {
    size_t node, begin, end;
  };
  std::vector<Letter> letters_;
  std::vector<Stretch> stretches_;
  std::vector<Range> ranges_;
  std::string pathTag_;  // how each of its paths begins
  std::unique_ptr<Fonts> fonts_;
  size_t outlineBytes_ = 0;
};

}  // namespace

PlainSvg plainSvg(std::string source, float width, float height) {
  return Rewriter(std::move(source), width, height).run();
}
