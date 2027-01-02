#pragma once

// CRT and LCD filters draw lines or dots that stay in place while the game moves behind
// them. Framegen knows nothing about that: it moves them along with the game, which
// blurs and bends them in every generated frame, and next to the clean real frames that
// is a visible wobble. So the pattern is learned from the frames, taken out before
// framegen and put back after it (see pattern_pass.hpp).
//
// The pattern repeats every periodX by periodY pixels. How strongly it shows depends on
// the brightness (bright lines are wider, and clip), so for each place in the period it
// is a curve: brightness without the pattern -> what the filter makes of it there.

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace lsfg_android {

struct ScreenPattern {
    static constexpr int kPhasesY = 16;
    static constexpr int kMaxPhasesX = 16;
    static constexpr int kLevels = 33;
    static constexpr int kValues = 256;

    float periodX = 1;
    float periodY = 1;
    int phasesX = 1;
    // [phaseY][phaseX][channel][level], 0..1
    std::vector<float> curve;
    // [phaseY][phaseX][channel][value]: the brightness that gives this value, and how well
    // the value tells it, both as 16 bits (low half, high half).
    std::vector<uint32_t> inverse;
};

// Not thread-safe; meant for a thread of its own (about 50 ms per frame).
class PatternLearner {
public:
    // One RGBA frame without padding. Returns the pattern when it is known well enough,
    // nothing when this frame has none or too little of it can be seen yet.
    std::optional<ScreenPattern> learn(const uint8_t *rgba, int width, int height);

    // So many frames in a row without the pattern, and it is gone. Until then another one
    // does not replace it: what shows through a menu can look like one.
    static constexpr int kGone = 10;
    int misses() const { return misses_; }

    // Whether the last frame had the pattern in another look than before.
    bool changed() const { return changed_; }

private:
    void restart(float periodX, float periodY);
    ScreenPattern build() const;

    float periodX_ = 0;
    float periodY_ = 0;
    int phasesX_ = 1;
    int misses_ = 0;
    bool changed_ = false;
    std::vector<float> weight_;
    std::vector<float> offset_;
};

} // namespace lsfg_android
