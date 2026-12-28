// A small lossless WebP (VP8L) encoder, since Windows reads WebP but cannot write it. Like
// Chrono 1's (the `image` crate's), it writes every pixel as literals: the subtract-green transform,
// then one set of Huffman codes for the whole picture, with no backward references or color cache.
#include "webp.h"

#include <algorithm>
#include <cstring>
#include <queue>

namespace {

constexpr uint32_t kMaxSide = 16384;  // VP8L keeps the width and the height in 14 bits
constexpr uint32_t kSignature = 0x2f;
// The green alphabet holds the literals and the backward references' length prefixes (none used
// here, but the alphabet is that size all the same); the distance alphabet is never used either.
constexpr int kLiterals = 256, kLengthPrefixes = 24, kDistancePrefixes = 40;
constexpr int kMaxCodeLength = 15, kMaxLengthCodeLength = 7;
constexpr int kCodeLengthSymbols = 19;

class Bits {
 public:
  std::vector<uint8_t> out;
  void put(uint32_t value, int n) {  // least significant bit first
    acc_ |= uint64_t(value) << used_;
    used_ += n;
    while (used_ >= 8) {
      out.push_back(uint8_t(acc_));
      acc_ >>= 8;
      used_ -= 8;
    }
  }
  void flush() {
    if (used_ > 0) out.push_back(uint8_t(acc_));
    acc_ = 0;
    used_ = 0;
  }

 private:
  uint64_t acc_ = 0;
  int used_ = 0;
};

// Huffman code lengths for `counts`, none longer than `limit` (flattening the counts until they
// fit), with at least two symbols so the code is complete.
std::vector<int> lengths(std::vector<uint32_t> counts, int limit) {
  const int n = int(counts.size());
  int used = 0;
  for (auto c : counts) used += c > 0;
  if (used < 2) {
    // Pad with another symbol, so every code here has two leaves of one bit.
    for (int i = 0; i < n && used < 2; i++)
      if (!counts[i]) counts[i] = 1, used++;
  }
  for (uint32_t floor = 1;; floor *= 2) {
    std::vector<uint32_t> c = counts;
    for (auto& v : c)
      if (v) v = std::max(v, floor);
    struct Node {
      uint64_t weight;
      int left, right;
    };
    std::vector<Node> nodes;
    using Item = std::pair<uint64_t, int>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> heap;
    for (int i = 0; i < n; i++)
      if (c[i]) {
        nodes.push_back({c[i], -1 - i, -1});
        heap.push({c[i], int(nodes.size()) - 1});
      }
    while (heap.size() > 1) {
      auto a = heap.top();
      heap.pop();
      auto b = heap.top();
      heap.pop();
      nodes.push_back({a.first + b.first, a.second, b.second});
      heap.push({a.first + b.first, int(nodes.size()) - 1});
    }
    std::vector<int> len(n, 0);
    int deepest = 0;
    // Walk down from the root.
    std::vector<std::pair<int, int>> stack{{heap.top().second, 0}};
    while (!stack.empty()) {
      auto [i, depth] = stack.back();
      stack.pop_back();
      const Node& node = nodes[i];
      if (node.right < 0) {
        len[-1 - node.left] = depth;
        deepest = std::max(deepest, depth);
      } else {
        stack.push_back({node.left, depth + 1});
        stack.push_back({node.right, depth + 1});
      }
    }
    if (deepest <= limit) return len;
  }
}

// Canonical codes for the lengths, bit-reversed for the least-significant-first writer.
std::vector<uint32_t> codes(const std::vector<int>& len) {
  int maxLen = 0;
  for (int l : len) maxLen = std::max(maxLen, l);
  std::vector<int> count(maxLen + 1, 0);
  for (int l : len)
    if (l) count[l]++;
  std::vector<uint32_t> next(maxLen + 2, 0);
  uint32_t code = 0;
  for (int bits = 1; bits <= maxLen; bits++) {
    code = (code + count[bits - 1]) << 1;
    next[bits] = code;
  }
  std::vector<uint32_t> out(len.size(), 0);
  for (size_t i = 0; i < len.size(); i++) {
    const int l = len[i];
    if (!l) continue;
    uint32_t c = next[l]++, r = 0;
    for (int b = 0; b < l; b++) r |= ((c >> b) & 1) << (l - 1 - b);
    out[i] = r;
  }
  return out;
}

// Each symbol's code and its length in bits.
struct PrefixCode {
  std::vector<int> len;
  std::vector<uint32_t> code;
  void put(Bits& w, uint8_t symbol) const { w.put(code[symbol], len[symbol]); }
};

// One prefix code: a simple one for one or two symbols under 256, otherwise its code lengths,
// themselves coded with the code-length code. Gives back the code, for writing the symbols.
PrefixCode writeCode(Bits& w, const std::vector<uint32_t>& counts) {
  std::vector<int> used;
  for (size_t i = 0; i < counts.size(); i++)
    if (counts[i]) used.push_back(int(i));
  PrefixCode prefix{std::vector<int>(counts.size(), 0), std::vector<uint32_t>(counts.size(), 0)};
  std::vector<int>& len = prefix.len;
  std::vector<uint32_t>& code = prefix.code;
  if (used.size() <= 2 && (used.empty() || used.back() < kLiterals)) {
    if (used.empty()) used.push_back(0);
    w.put(1, 1);  // simple
    w.put(uint32_t(used.size() - 1), 1);
    const bool wide = used[0] > 1;
    w.put(wide ? 1 : 0, 1);
    w.put(used[0], wide ? 8 : 1);
    if (used.size() == 2) {
      w.put(used[1], 8);
      len[used[0]] = len[used[1]] = 1;
      code[used[0]] = 0;
      code[used[1]] = 1;
    }
    return prefix;
  }
  w.put(0, 1);  // normal
  len = lengths(counts, kMaxCodeLength);
  code = codes(len);
  // The code-length code, every length written as itself (symbols 0 to 15).
  std::vector<uint32_t> lc(kCodeLengthSymbols, 0);
  for (int l : len) lc[l]++;
  const std::vector<int> llen = lengths(lc, kMaxLengthCodeLength);
  const std::vector<uint32_t> lcode = codes(llen);
  static const int order[kCodeLengthSymbols] = {17, 18, 0, 1, 2, 3, 4, 5, 16, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
  w.put(kCodeLengthSymbols - 4, 4);
  for (int i = 0; i < kCodeLengthSymbols; i++) w.put(uint32_t(llen[order[i]]), 3);
  w.put(0, 1);  // max_symbol: every symbol
  for (int l : len) w.put(lcode[l], llen[l]);
  return prefix;
}

}  // namespace

bool encodeWebpLossless(const uint8_t* bgra, uint32_t width, uint32_t height, size_t stride,
                        std::vector<uint8_t>& file) {
  if (!width || !height || width > kMaxSide || height > kMaxSide) return false;
  // Subtract green: red and blue are kept as their difference from green.
  const size_t n = size_t(width) * height;
  std::vector<uint8_t> g(n), r(n), b(n), a(n);
  bool alpha = false;
  for (uint32_t y = 0; y < height; y++) {
    const uint8_t* row = bgra + y * stride;
    for (uint32_t x = 0; x < width; x++) {
      const size_t i = size_t(y) * width + x;
      const uint8_t* p = row + x * 4;
      g[i] = p[1];
      r[i] = uint8_t(p[2] - p[1]);
      b[i] = uint8_t(p[0] - p[1]);
      a[i] = p[3];
      alpha |= p[3] != 255;
    }
  }
  std::vector<uint32_t> cg(kLiterals + kLengthPrefixes, 0), cr(kLiterals, 0), cb(kLiterals, 0), ca(kLiterals, 0),
      cd(kDistancePrefixes, 0);
  for (size_t i = 0; i < n; i++) cg[g[i]]++, cr[r[i]]++, cb[b[i]]++, ca[a[i]]++;

  Bits w;
  w.put(kSignature, 8);
  w.put(width - 1, 14);
  w.put(height - 1, 14);
  w.put(alpha ? 1 : 0, 1);
  w.put(0, 3);  // version
  w.put(1, 1);  // a transform:
  w.put(2, 2);  // subtract green
  w.put(0, 1);  // no more
  w.put(0, 1);  // no color cache
  w.put(0, 1);  // one set of codes for the whole picture
  const PrefixCode green = writeCode(w, cg), red = writeCode(w, cr), blue = writeCode(w, cb), alphas = writeCode(w, ca);
  writeCode(w, cd);  // (the distances')
  for (size_t i = 0; i < n; i++) {
    green.put(w, g[i]);
    red.put(w, r[i]);
    blue.put(w, b[i]);
    alphas.put(w, a[i]);
  }
  w.flush();

  const uint32_t chunk = uint32_t(w.out.size());
  const uint32_t padded = chunk + (chunk & 1);
  auto u32 = [&](uint32_t v) {
    for (int k = 0; k < 4; k++) file.push_back(uint8_t(v >> (8 * k)));
  };
  file.clear();
  file.insert(file.end(), {'R', 'I', 'F', 'F'});
  u32(4 + 8 + padded);
  file.insert(file.end(), {'W', 'E', 'B', 'P', 'V', 'P', '8', 'L'});
  u32(chunk);
  file.insert(file.end(), w.out.begin(), w.out.end());
  if (chunk & 1) file.push_back(0);
  return true;
}
