#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace frame_hash {

// Sample spacing in pixels for a width x height frame.
inline uint32_t sampleStep(uint32_t width, uint32_t height) {
    return std::max<uint32_t>(4u, std::min(width, height) / 240u);
}

// Hash of the RGB values (alpha ignored) of an RGBA8 image, sampled every
// sampleStep() pixels in both directions. Never returns 0.
inline uint32_t hashRgba8(const uint8_t *pixels, uint32_t width, uint32_t height,
                          uint32_t strideBytes) {
    const uint32_t step = sampleStep(width, height);
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint32_t y = 0; y < height; y += step) {
        const uint8_t *row = pixels + static_cast<size_t>(y) * strideBytes;
        for (uint32_t x = 0; x < width; x += step) {
            uint32_t px;
            std::memcpy(&px, row + static_cast<size_t>(x) * 4u, sizeof(px));
            h = (h ^ (px & 0x00ffffffu)) * 0x100000001b3ull;
        }
        h ^= h >> 32;  // fold high bits back in: a multiply only carries upwards
    }
    const uint32_t out = static_cast<uint32_t>(h ^ (h >> 32));
    return out == 0u ? 1u : out;
}

}  // namespace frame_hash
