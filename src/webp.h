// Writing a lossless WebP (webp.cpp).
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// The whole file, from straight (not premultiplied) BGRA rows.
bool encodeWebpLossless(const uint8_t* bgra, uint32_t width, uint32_t height, size_t stride,
                        std::vector<uint8_t>& file);
