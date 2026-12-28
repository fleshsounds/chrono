#include "animation.h"

#include "edit_files.h"
#include "image.h"

#include <cstring>
#include <fstream>

namespace {

using Bytes = std::vector<uint8_t>;

// A WebP or a PNG longer than this is not read whole for its frames.
constexpr std::streamoff kFileLimit = 1ll << 30;
// A frame of more pixels than this is not decoded, whatever its canvas measures.
constexpr uint64_t kFramePixels = 128ull << 20;
// Like browsers: a frame of 10 ms or less stays for 100.
constexpr int kShortestDelay = 11, kDelayInstead = 100;

int delayOf(double ms) { return ms < kShortestDelay ? kDelayInstead : int(std::min(ms, 1e8)); }

Bytes readFile(const std::wstring& path) {
  std::ifstream in(longPath(path), std::ios::binary | std::ios::ate);
  const std::streamoff size = in ? std::streamoff(in.tellg()) : 0;
  if (size <= 0 || size > kFileLimit) return {};
  Bytes file(static_cast<size_t>(size));
  in.seekg(0);
  in.read(reinterpret_cast<char*>(file.data()), size);
  return in ? file : Bytes{};
}

// A decoded frame's pixels as they show.
bool pixelsOf(IWICBitmapFrameDecode* frame, UINT& width, UINT& height, Bytes& out) {
  if (FAILED(frame->GetSize(&width, &height)) || !width || !height || uint64_t(width) * height > kFramePixels)
    return false;
  const ComPtr<IWICBitmapSource> display = toDisplay(frame, frame);
  if (!display) return false;
  out.resize(size_t(width) * height * 4);
  return SUCCEEDED(display->CopyPixels(nullptr, width * 4, UINT(out.size()), out.data()));
}

// A file in memory, which has to stay there, open to be decoded; or null.
ComPtr<IWICBitmapDecoder> decoderOf(Bytes& file) {
  ComPtr<IWICStream> stream;
  ComPtr<IWICBitmapDecoder> decoder;
  IWICImagingFactory* f = wicFactory();
  if (file.empty() || !f || FAILED(f->CreateStream(&stream)) ||
      FAILED(stream->InitializeFromMemory(file.data(), DWORD(file.size()))) ||
      FAILED(f->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)))
    return nullptr;
  return decoder;
}

// The pixels of a picture in memory.
bool pixelsOf(Bytes& file, UINT& width, UINT& height, Bytes& out) {
  const ComPtr<IWICBitmapDecoder> decoder = decoderOf(file);
  ComPtr<IWICBitmapFrameDecode> frame;
  return decoder && SUCCEEDED(decoder->GetFrame(0, &frame)) && pixelsOf(frame.Get(), width, height, out);
}

// --- GIF -----------------------------------------------------------------------------------------

struct Value {
  PROPVARIANT v;
  Value(IWICMetadataQueryReader* reader, const wchar_t* name) {
    PropVariantInit(&v);
    if (reader) reader->GetMetadataByName(name, &v);
  }
  ~Value() { PropVariantClear(&v); }
  UINT number(UINT otherwise) const { return v.vt == VT_UI2 ? v.uiVal : v.vt == VT_UI1 ? v.bVal : otherwise; }
  Bytes bytes() const {
    return v.vt == (VT_VECTOR | VT_UI1) ? Bytes(v.caub.pElems, v.caub.pElems + v.caub.cElems) : Bytes{};
  }
};

class Gif : public Animation {
 public:
  // `file`: its bytes, when the decoder reads them from memory.
  explicit Gif(IWICBitmapDecoder* decoder, Bytes file = {}) : file_(std::move(file)), decoder_(decoder) {
    UINT count = 0;
    decoder->GetFrameCount(&count);
    count_ = count;
    ComPtr<IWICBitmapFrameDecode> first;
    if (FAILED(decoder->GetFrame(0, &first))) return;
    UINT w = 0, h = 0;
    first->GetSize(&w, &h);
    ComPtr<IWICMetadataQueryReader> top;
    decoder->GetMetadataQueryReader(&top);
    width_ = std::max(1u, Value(top.Get(), L"/logscrdesc/Width").number(w));
    height_ = std::max(1u, Value(top.Get(), L"/logscrdesc/Height").number(h));
    laps_ = lapsOf(top.Get());
  }

 private:
  // Netscape's extension says how many times it plays again; without one it plays once.
  static int lapsOf(IWICMetadataQueryReader* top) {
    for (int i = 0;; i++) {
      const std::wstring block = L"/[" + std::to_wstring(i) + L"]appext/";
      const Bytes name = Value(top, (block + L"Application").c_str()).bytes();
      if (name.empty()) return 1;
      const std::string is(name.begin(), name.end());
      if (is != "NETSCAPE2.0" && is != "ANIMEXTS1.0") continue;
      // Its block's size, a 1, and the count in two bytes.
      const Bytes data = Value(top, (block + L"Data").c_str()).bytes();
      if (data.size() < 4 || data[1] != 1) return 1;
      const int again = data[2] | data[3] << 8;
      return again ? again + 1 : 0;
    }
  }

  bool read(size_t index, Frame& out) override {
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICMetadataQueryReader> own;
    if (FAILED(decoder_->GetFrame(UINT(index), &frame)) ||
        !pixelsOf(frame.Get(), out.width, out.height, out.pixels))
      return false;
    frame->GetMetadataQueryReader(&own);
    out.left = Value(own.Get(), L"/imgdesc/Left").number(0);
    out.top = Value(own.Get(), L"/imgdesc/Top").number(0);
    out.delay = delayOf(Value(own.Get(), L"/grctlext/Delay").number(0) * 10.0);
    constexpr UINT kToBackground = 2, kToPrevious = 3;
    const UINT disposal = Value(own.Get(), L"/grctlext/Disposal").number(0);
    out.after = disposal == kToBackground ? After::Cleared : disposal == kToPrevious ? After::Undone : After::Stays;
    return true;
  }

  Bytes file_;
  ComPtr<IWICBitmapDecoder> decoder_;
};

// --- WebP ----------------------------------------------------------------------------------------

size_t little(const Bytes& file, size_t at, int bytes) {
  size_t v = 0;
  for (int i = 0; i < bytes; i++) v |= size_t(file[at + i]) << 8 * i;
  return v;
}
size_t big(const Bytes& file, size_t at, int bytes) {
  size_t v = 0;
  for (int i = 0; i < bytes; i++) v = v << 8 | file[at + i];
  return v;
}
void appendLittle(Bytes& out, size_t v, int bytes) {
  for (int i = 0; i < bytes; i++) out.push_back(uint8_t(v >> 8 * i));
}
void appendBig(Bytes& out, size_t v, int bytes) {
  for (int i = bytes; i-- > 0;) out.push_back(uint8_t(v >> 8 * i));
}
void append(Bytes& out, const char* text) { out.insert(out.end(), text, text + strlen(text)); }

// A chunk of a file: where its contents are.
struct Chunk {
  char kind[5] = {};
  size_t at = 0, size = 0;
  bool is(const char* other) const { return !memcmp(kind, other, 4); }
};

class Webp : public Animation {
 public:
  explicit Webp(Bytes file) : file_(std::move(file)) {
    for (const Chunk& c : chunks(12, file_.size())) {
      if (c.is("VP8X") && c.size >= 10) {
        width_ = UINT(little(file_, c.at + 4, 3) + 1);
        height_ = UINT(little(file_, c.at + 7, 3) + 1);
      } else if (c.is("ICCP")) {
        profile_ = c;
      } else if (c.is("ANIM") && c.size >= 6) {
        laps_ = int(little(file_, c.at + 4, 2));
      } else if (c.is("ANMF") && c.size > kFrameHead) {
        frames_.push_back(c);
      }
    }
    count_ = width_ ? frames_.size() : 0;
  }

 private:
  static constexpr size_t kFrameHead = 16;  // its place, its size, its delay and its flags

  std::vector<Chunk> chunks(size_t from, size_t to) const {
    std::vector<Chunk> found;
    for (size_t at = from; at + 8 <= to;) {
      Chunk c;
      memcpy(c.kind, &file_[at], 4);
      c.size = little(file_, at + 4, 4);
      c.at = at + 8;
      if (c.size > to - c.at) break;
      found.push_back(c);
      at = c.at + c.size + (c.size & 1);
    }
    return found;
  }

  bool read(size_t index, Frame& out) override {
    const Chunk& frame = frames_[index];
    out.left = UINT(little(file_, frame.at, 3) * 2);
    out.top = UINT(little(file_, frame.at + 3, 3) * 2);
    out.delay = delayOf(double(little(file_, frame.at + 12, 3)));
    const uint8_t flags = file_[frame.at + 15];
    out.after = flags & 1 ? After::Cleared : After::Stays;
    out.blended = !(flags & 2);
    Bytes alone = pictureOf(frame);
    return pixelsOf(alone, out.width, out.height, out.pixels);
  }

  // A frame as a WebP of its own: the header that says what it has, the profile and its picture.
  Bytes pictureOf(const Chunk& frame) const {
    constexpr size_t kHasProfile = 0x20, kHasAlpha = 0x10;
    Bytes parts;
    auto add = [&](const Chunk& c) {
      parts.insert(parts.end(), &file_[c.at - 8], file_.data() + c.at + c.size);
      parts.resize(parts.size() + (c.size & 1));
    };
    size_t flags = 0;
    if (profile_.size) flags |= kHasProfile, add(profile_);
    for (const Chunk& c : chunks(frame.at + kFrameHead, frame.at + frame.size)) {
      constexpr uint8_t kUsesAlpha = 0x10;  // in the fourth byte of a lossless picture's sizes
      if (c.is("ALPH") || (c.is("VP8L") && c.size > 4 && file_[c.at + 4] & kUsesAlpha)) flags |= kHasAlpha;
      add(c);
    }
    Bytes whole;
    append(whole, "RIFF");
    appendLittle(whole, 4 + 18 + parts.size(), 4);
    append(whole, "WEBPVP8X");
    appendLittle(whole, 10, 4);
    appendLittle(whole, flags, 4);
    whole.insert(whole.end(), &file_[frame.at + 6], &file_[frame.at + 12]);  // its size
    whole.insert(whole.end(), parts.begin(), parts.end());
    return whole;
  }

  Bytes file_;
  Chunk profile_;
  std::vector<Chunk> frames_;
};

// --- PNG -----------------------------------------------------------------------------------------

class Png : public Animation {
 public:
  explicit Png(Bytes file) : file_(std::move(file)) {
    for (size_t at = kSignature; at + 12 <= file_.size();) {
      Chunk c;
      c.size = big(file_, at, 4);
      memcpy(c.kind, &file_[at + 4], 4);
      c.at = at + 8;
      if (c.size > file_.size() - c.at - 4) break;
      take(c);
      at = c.at + c.size + 4;
    }
    // (The first picture is no frame when no frame's header comes before it.)
    std::erase_if(frames_, [](const Part& p) { return p.data.empty(); });
    count_ = width_ && height_ ? frames_.size() : 0;
  }

 private:
  static constexpr size_t kSignature = 8, kHeaderSize = 13, kFrameHead = 26;
  static constexpr size_t kSequence = 4;  // a number each piece of a later frame starts with

  struct Part {
    size_t head = 0;  // its fcTL chunk
    std::vector<Chunk> data;
  };

  void take(const Chunk& c) {
    if (c.is("IHDR") && c.size == kHeaderSize) {
      header_ = c;
      width_ = UINT(big(file_, c.at, 4));
      height_ = UINT(big(file_, c.at + 4, 4));
    } else if (c.is("acTL") && c.size >= 8) {
      laps_ = int(std::min<size_t>(big(file_, c.at + 4, 4), INT_MAX));
    } else if (c.is("fcTL") && c.size >= kFrameHead) {
      frames_.push_back({c.at});
    } else if (c.is("IDAT") || (c.is("fdAT") && c.size > kSequence)) {
      pictures_ = true;
      if (!frames_.empty()) frames_.back().data.push_back(c);
    } else if (!pictures_) {
      for (const char* shared : {"PLTE", "tRNS", "gAMA", "cHRM", "sRGB", "iCCP", "sBIT"})
        if (c.is(shared)) shared_.push_back(c);
    }
  }

  bool read(size_t index, Frame& out) override {
    const Part& part = frames_[index];
    out.left = UINT(big(file_, part.head + 12, 4));
    out.top = UINT(big(file_, part.head + 16, 4));
    const double over = double(big(file_, part.head + 22, 2));
    out.delay = delayOf(1000.0 * double(big(file_, part.head + 20, 2)) / (over ? over : 100));
    const uint8_t disposal = file_[part.head + 24];
    out.after = disposal == 1 ? After::Cleared : disposal == 2 ? After::Undone : After::Stays;
    out.blended = file_[part.head + 25] != 0;
    Bytes alone = pictureOf(part);
    return pixelsOf(alone, out.width, out.height, out.pixels);
  }

  // A frame as a PNG of its own: the header with its size, what all of them share, and its picture.
  Bytes pictureOf(const Part& part) const {
    Bytes whole(file_.begin(), file_.begin() + kSignature);
    auto add = [&](const char* kind, const uint8_t* data, size_t size) {
      appendBig(whole, size, 4);
      const size_t from = whole.size();
      append(whole, kind);
      whole.insert(whole.end(), data, data + size);
      appendBig(whole, crc32(&whole[from], whole.size() - from), 4);
    };
    Bytes header(&file_[part.head + 4], &file_[part.head + 12]);
    header.insert(header.end(), &file_[header_.at + 8], &file_[header_.at] + kHeaderSize);
    add("IHDR", header.data(), header.size());
    for (const Chunk& c : shared_) add(c.kind, &file_[c.at], c.size);
    for (const Chunk& c : part.data) {
      const size_t skip = c.is("fdAT") ? kSequence : 0;
      add("IDAT", &file_[c.at + skip], c.size - skip);
    }
    add("IEND", nullptr, 0);
    return whole;
  }

  Bytes file_;
  Chunk header_;
  std::vector<Chunk> shared_;
  std::vector<Part> frames_;
  bool pictures_ = false;  // the first picture has come
};

// A WebP's or a PNG's animation.
std::unique_ptr<Animation> fromChunks(Bytes file) {
  if (file.size() > 8 && !memcmp(file.data(), "\x89PNG", 4)) return std::make_unique<Png>(std::move(file));
  if (file.size() > 12 && !memcmp(file.data(), "RIFF", 4)) return std::make_unique<Webp>(std::move(file));
  return nullptr;
}

}  // namespace

std::unique_ptr<Animation> Animation::open(const std::wstring& path, IWICBitmapDecoder* decoder) {
  GUID container{};
  decoder->GetContainerFormat(&container);
  std::unique_ptr<Animation> found;
  if (container == GUID_ContainerFormatGif) found = std::make_unique<Gif>(decoder);
  else if (edit::animated(path)) found = fromChunks(readFile(path));
  return found && found->count_ > 1 ? std::move(found) : nullptr;
}

std::unique_ptr<Animation> Animation::openWhole(const std::wstring& path) {
  Bytes file = readFile(path);
  std::unique_ptr<Animation> found;
  if (file.size() > 4 && !memcmp(file.data(), "GIF8", 4)) {
    // (Moved, the bytes stay where the decoder reads them.)
    if (const ComPtr<IWICBitmapDecoder> decoder = decoderOf(file))
      found = std::make_unique<Gif>(decoder.Get(), std::move(file));
  } else {
    found = fromChunks(std::move(file));
  }
  return found && found->count_ > 1 ? std::move(found) : nullptr;
}

bool Animation::next() {
  Frame frame;
  if (next_ >= count_ || !read(next_, frame)) return false;
  if (canvas_.empty()) canvas_.resize(size_t(width_) * height_ * 4);
  if (shown_.after == After::Cleared) clear(shown_);
  else if (shown_.after == After::Undone) canvas_ = before_;
  if (frame.after == After::Undone) before_ = canvas_;
  draw(frame);
  shown_ = std::move(frame);
  next_++;
  return true;
}

void Animation::rewind() {
  next_ = 0;
  shown_ = {};
  std::fill(canvas_.begin(), canvas_.end(), uint8_t(0));
}

void Animation::clear(const Frame& frame) {
  const UINT from = std::min(width_, frame.left), columns = std::min(width_ - from, frame.width);
  for (UINT y = 0; columns && y < frame.height && frame.top + y < height_; y++)
    memset(&canvas_[(size_t(frame.top + y) * width_ + from) * 4], 0, size_t(columns) * 4);
}

void Animation::draw(const Frame& frame) {
  const UINT from = std::min(width_, frame.left), columns = std::min(width_ - from, frame.width);
  for (UINT y = 0; columns && y < frame.height && frame.top + y < height_; y++) {
    const uint8_t* s = &frame.pixels[size_t(y) * frame.width * 4];
    uint8_t* t = &canvas_[(size_t(frame.top + y) * width_ + from) * 4];
    if (!frame.blended) {
      memcpy(t, s, size_t(columns) * 4);
      continue;
    }
    for (UINT x = 0; x < columns; x++, s += 4, t += 4) {
      const unsigned a = s[3];
      if (a == 255) memcpy(t, s, 4);
      else if (a)
        for (int k = 0; k < 4; k++) t[k] = uint8_t(s[k] + t[k] * (255 - a) / 255);
    }
  }
}
