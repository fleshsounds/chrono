// Ogg pages here, and the sound itself with libopus's own CELT decoder (third_party/opus, only the
// files that decode CELT).
#include "opus.h"

#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>

#include "celt.h"

namespace {

constexpr int kRate = 48000, kChannels = 2;

// An Ogg page: "OggS", the sample it ends at (8 bytes at kGranuleAt), the number of its segments
// at kSegmentCountAt, their sizes, then the segments. A packet ends with a segment under 255 bytes.
constexpr int kPageHeader = 27, kGranuleAt = 6, kSegmentCountAt = 26;
constexpr uint8_t kFullSegment = 255;

// OpusHead, the first packet: its channels at kHeadChannelsAt and its pre-skip at kHeadPreSkipAt.
constexpr size_t kOpusHeadSize = 19, kHeadChannelsAt = 9, kHeadPreSkipAt = 10;

// A packet's first byte: the mode and the frame's length (16 on is CELT, from 2.5 to 20 ms for each
// bandwidth), stereo, and how many frames (0: one).
constexpr int kFirstCelt = 16, kStereo = 4, kFrameCountBits = 3;
constexpr int kShortestFrame = 120, kLongestFrame = 960;  // samples: 2.5 and 20 ms

// The pages' packets, one after another, and the sample the last page ends at.
struct Packets {
  std::vector<uint8_t> bytes;
  std::vector<size_t> ends;  // where each packet ends in `bytes`
  uint64_t last = 0;
};

// None when a page is cut short.
std::optional<Packets> readPages(const uint8_t* p, const uint8_t* end) {
  Packets packets;
  while (end - p >= kPageHeader && !memcmp(p, "OggS", 4)) {
    memcpy(&packets.last, p + kGranuleAt, 8);
    const int segments = p[kSegmentCountAt];
    const uint8_t* body = p + kPageHeader + segments;
    for (int i = 0; i < segments; i++) {
      const uint8_t n = p[kPageHeader + i];
      if (body + n > end) return std::nullopt;
      packets.bytes.insert(packets.bytes.end(), body, body + n);
      body += n;
      if (n < kFullSegment) packets.ends.push_back(packets.bytes.size());
    }
    p = body;
  }
  return packets;
}

// The sound packets (all but the first two) one after another: `frames` are the ones decoded, and
// `pcm` keeps room for the longest all the same. Empty when one can't be read, or when `stop` turns
// true meanwhile.
Clip decodePackets(const Packets& packets, const std::atomic<bool>& stop) {
  std::unique_ptr<uint8_t[]> room(new uint8_t[celt_decoder_get_size(kChannels)]);
  auto* decoder = reinterpret_cast<CELTDecoder*>(room.get());
  if (celt_decoder_init(decoder, kRate, kChannels) != OPUS_OK) return {};
  celt_decoder_ctl(decoder, CELT_SET_SIGNALLING(0));
  const std::vector<size_t>& ends = packets.ends;
  Clip clip;
  clip.pcm.resize((ends.size() - 2) * kLongestFrame * kChannels);
  for (size_t i = 2; i < ends.size(); i++) {
    if (stop) return {};
    const uint8_t* packet = packets.bytes.data() + ends[i - 1];
    const int length = int(ends[i] - ends[i - 1]);
    const int config = length ? packet[0] >> 3 : 0;
    if (length < 2 || config < kFirstCelt || (packet[0] & kFrameCountBits)) return {};
    static const int bands[] = {13, 17, 19, 21};  // up to 4, 8, 12 and 20 kHz
    celt_decoder_ctl(decoder, CELT_SET_END_BAND(bands[(config - kFirstCelt) >> 2]));
    celt_decoder_ctl(decoder, CELT_SET_CHANNELS(packet[0] & kStereo ? 2 : 1));
    const int frames = kShortestFrame << (config & 3);
    if (celt_decode_with_ec(decoder, packet + 1, length - 1, clip.pcm.data() + clip.frames * kChannels, frames,
                            nullptr, 0) != frames)
      return {};
    clip.frames += frames;
  }
  return clip;
}

}  // namespace

Clip decodeOpus(const void* data, size_t size, const std::atomic<bool>& stop) {
  const auto* start = static_cast<const uint8_t*>(data);
  const std::optional<Packets> packets = readPages(start, start + size);
  if (!packets) return {};
  // The first packet is OpusHead and the second the tags.
  const std::vector<uint8_t>& head = packets->bytes;
  if (packets->ends.size() < 3 || packets->ends[0] < kOpusHeadSize || memcmp(head.data(), "OpusHead", 8) ||
      head[kHeadChannelsAt] != kChannels)
    return {};
  uint16_t skip = 0;
  memcpy(&skip, head.data() + kHeadPreSkipAt, 2);
  if (packets->last <= skip) return {};

  Clip clip = decodePackets(*packets, stop);
  if (clip.pcm.empty()) return {};
  const size_t done = clip.frames;
  const size_t stopAt = size_t(packets->last) < done ? size_t(packets->last) : done;
  if (stopAt <= skip) return {};
  clip.frames = stopAt - skip;
  clip.pcm.erase(clip.pcm.begin(), clip.pcm.begin() + skip * kChannels);
  clip.pcm.resize(clip.frames * kChannels);
  clip.pcm.shrink_to_fit();
  return clip;
}
