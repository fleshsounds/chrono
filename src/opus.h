// Decodes an Ogg Opus file held in memory, the format of Chrono's sounds (assets/sounds).
#pragma once

#include <atomic>
#include <cstddef>
#include <vector>

// Interleaved stereo at 48 kHz, as Opus decodes.
struct Clip {
  std::vector<float> pcm;
  size_t frames = 0;
};

// The file whole, to the sample: its pre-skip cut from the start and its end trimmed where the last
// page says, so a loop follows its own end without a gap. Empty when it can't be read, or when
// `stop` turns true meanwhile. Only what FFmpeg's libopus writes at these rates is read: CELT, one
// frame in each packet.
Clip decodeOpus(const void* data, size_t size, const std::atomic<bool>& stop);
