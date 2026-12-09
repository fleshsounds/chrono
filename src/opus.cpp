// Ogg pages here, and the sound itself with libopus's own CELT decoder (third_party/opus, only the
// files that decode CELT).
#include "opus.h"

#include <cstdint>
#include <cstring>
#include <memory>

#include "celt.h"

Clip decodeOpus(const void* data, size_t size, const std::atomic<bool>& stop) {
  const auto* p = static_cast<const uint8_t*>(data);
  const auto* end = p + size;
  // The pages' packets, one after another, and the sample the last page ends at.
  std::vector<uint8_t> bytes;
  std::vector<size_t> ends;
  uint64_t last = 0;
  while (end - p >= 27 && !memcmp(p, "OggS", 4)) {
    memcpy(&last, p + 6, 8);
    const int segments = p[26];
    const uint8_t* body = p + 27 + segments;
    for (int i = 0; i < segments; i++) {
      const uint8_t n = p[27 + i];
      if (body + n > end) return {};
      bytes.insert(bytes.end(), body, body + n);
      body += n;
      if (n < 255) ends.push_back(bytes.size());
    }
    p = body;
  }
  // The first packet is OpusHead and the second the tags.
  if (ends.size() < 3 || ends[0] < 19 || memcmp(bytes.data(), "OpusHead", 8) || bytes[9] != 2) return {};
  uint16_t skip = 0;
  memcpy(&skip, bytes.data() + 10, 2);
  if (last <= skip) return {};

  std::unique_ptr<uint8_t[]> room(new uint8_t[celt_decoder_get_size(2)]);
  auto* decoder = reinterpret_cast<CELTDecoder*>(room.get());
  if (celt_decoder_init(decoder, 48000, 2) != OPUS_OK) return {};
  celt_decoder_ctl(decoder, CELT_SET_SIGNALLING(0));
  Clip clip;
  clip.pcm.resize((ends.size() - 2) * 960 * 2);
  size_t done = 0;
  for (size_t i = 2; i < ends.size(); i++) {
    if (stop) return {};
    const uint8_t* packet = bytes.data() + ends[i - 1];
    const int length = int(ends[i] - ends[i - 1]);
    // Its first byte: the mode and the frame's length (16 on is CELT, from 2.5 to 20 ms for each
    // bandwidth), stereo, and how many frames (0: one).
    const int config = length ? packet[0] >> 3 : 0;
    if (length < 2 || config < 16 || (packet[0] & 3)) return {};
    static const int bands[] = {13, 17, 19, 21};  // up to 4, 8, 12 and 20 kHz
    celt_decoder_ctl(decoder, CELT_SET_END_BAND(bands[(config - 16) >> 2]));
    celt_decoder_ctl(decoder, CELT_SET_CHANNELS(packet[0] & 4 ? 2 : 1));
    const int frames = 120 << (config & 3);
    if (celt_decode_with_ec(decoder, packet + 1, length - 1, clip.pcm.data() + done * 2, frames, nullptr, 0) != frames)
      return {};
    done += frames;
  }
  const size_t stopAt = size_t(last) < done ? size_t(last) : done;
  if (stopAt <= skip) return {};
  clip.frames = stopAt - skip;
  clip.pcm.erase(clip.pcm.begin(), clip.pcm.begin() + skip * 2);
  clip.pcm.resize(clip.frames * 2);
  clip.pcm.shrink_to_fit();
  return clip;
}
