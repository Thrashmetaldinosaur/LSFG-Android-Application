#include "screen_pattern.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace lsfg_android {

namespace {

constexpr int kPhasesY = ScreenPattern::kPhasesY;
constexpr int kLevels = ScreenPattern::kLevels;
constexpr int kValues = ScreenPattern::kValues;
constexpr float kLevelStep = 255.0f / (kLevels - 1);

// Shares of the power at small periods that one period must have to count as a pattern.
constexpr double kMinShare = 0.3;
// The pattern must move pixels by at least this much on average (of 255).
constexpr float kMinStrength = 3.0f;
// Taking the pattern out and putting it back must explain this much of the fine detail.
constexpr float kMaxError = 0.6f;
constexpr float kMinWeight = 20.0f;
constexpr float kKeepWeight = 500.0f;
// By which share of the pattern a frame may differ from what was learned: up to the first,
// all of that still counts, from the second on, none of it.
constexpr double kSame = 0.03;
constexpr double kChanged = 0.1;
constexpr double kMinShared = 0.5;

using Profile = std::array<std::vector<double>, 3>;  // mean per column or row, by channel

// Power of each channel's profile at a frequency, added up.
double powerAt(const Profile &p, double frequency) {
    double power = 0;
    for (const auto &v : p) {
        // Goertzel
        const double c = 2 * std::cos(2 * std::numbers::pi * frequency);
        double a = 0, b = 0;
        for (const double x : v) {
            const double next = x + c * a - b;
            b = a;
            a = next;
        }
        power += a * a + b * b - c * a * b;
    }
    return power;
}

// The period of the finest regular structure, or 1.
float findPeriod(Profile p) {
    const int n = static_cast<int>(p[0].size());
    constexpr int kHalf = 12;
    double total = 0;
    for (auto &v : p) {
        std::vector<double> sum(v.size() + 1, 0.0);
        for (int i = 0; i < n; ++i) sum[i + 1] = sum[i] + v[i];
        std::vector<double> out(v.size());
        for (int i = 0; i < n; ++i) {
            const int lo = std::max(0, i - kHalf), hi = std::min(n, i + kHalf + 1);
            const double window = 0.5 - 0.5 * std::cos(2 * std::numbers::pi * (i + 0.5) / n);
            out[i] = (v[i] - (sum[hi] - sum[lo]) / (hi - lo)) * window;
            total += out[i] * out[i];
        }
        v = std::move(out);
    }
    if (total < n * 0.5) return 1;

    const double step = 0.5 / n;
    double best = 0, at = 0;
    for (double f = 1.0 / 10; f < 0.5; f += step) {
        const double power = powerAt(p, f);
        if (power > best) { best = power; at = f; }
    }
    // A Hann window leaves a sine with n/3 of its squares' sum in the peak.
    if (best / (total * n / 3) < kMinShare) return 1;
    // The strongest wave may be an overtone.
    for (const int k : {2, 3}) {
        if (at / k < 1.0 / 12) continue;
        double low = 0, lowAt = 0;
        for (double f = at / k - step; f <= at / k + step; f += step / 2) {
            const double power = powerAt(p, f);
            if (power > low) { low = power; lowAt = f; }
        }
        if (low > 0.15 * best) { at = lowAt; break; }
    }
    // Close in on the top.
    for (double d = step; d > step / 512; d /= 2) {
        const double lo = powerAt(p, at - d), mid = powerAt(p, at), hi = powerAt(p, at + d);
        if (lo > mid && lo >= hi) at -= d;
        else if (hi > mid) at += d;
    }
    const double period = 1 / at;
    const double whole = std::round(period);
    // Less than a tenth of a pixel off over the whole picture.
    return static_cast<float>(std::abs(period - whole) * n / period < 0.1 ? whole : period);
}

// Mean over one period, which is the picture without the pattern.
std::vector<float> average(const std::vector<float> &in, int width, int height, float px, float py) {
    const auto kernel = [](float period) {
        const int half = static_cast<int>(std::ceil((period - 1) / 2));
        std::vector<float> k(static_cast<size_t>(2 * half + 1));
        float sum = 0;
        for (int i = -half; i <= half; ++i) {
            const float w = std::min(i + 0.5f, period / 2) - std::max(i - 0.5f, -period / 2);
            k[static_cast<size_t>(i + half)] = std::max(w, 0.0f);
            sum += std::max(w, 0.0f);
        }
        for (auto &w : k) w /= sum;
        return k;
    };
    const auto kx = kernel(px), ky = kernel(py);
    const int hx = static_cast<int>(kx.size()) / 2, hy = static_cast<int>(ky.size()) / 2;
    const size_t row = static_cast<size_t>(width) * 3;
    std::vector<float> mid(in.size()), out(in.size());
    for (int y = 0; y < height; ++y) {
        float *to = mid.data() + y * row;
        for (int i = -hy; i <= hy; ++i) {
            const float w = ky[static_cast<size_t>(i + hy)];
            const float *from = in.data() + std::clamp(y + i, 0, height - 1) * row;
            for (size_t x = 0; x < row; ++x) to[x] += w * from[x];
        }
    }
    for (int y = 0; y < height; ++y) {
        const float *from = mid.data() + y * row;
        float *to = out.data() + y * row;
        for (int i = -hx; i <= hx; ++i) {
            const float w = kx[static_cast<size_t>(i + hx)];
            for (int x = 0; x < width; ++x) {
                const int at = std::clamp(x + i, 0, width - 1) * 3;
                for (int c = 0; c < 3; ++c) to[x * 3 + c] += w * from[at + c];
            }
        }
    }
    return out;
}

int phaseX(int x, float period, int phases) {
    if (period == std::floor(period)) return x % static_cast<int>(period);
    const float p = (static_cast<float>(x) + 0.5f) / period;
    return std::min(static_cast<int>((p - std::floor(p)) * phases), phases - 1);
}

// The two phases a row lies between, and how far along.
struct PhaseY { int a, b; float t; };
PhaseY phaseY(int y, float period) {
    const float p = (static_cast<float>(y) + 0.5f) / period;
    const float at = (p - std::floor(p)) * kPhasesY - 0.5f;
    const int a = static_cast<int>(std::floor(at));
    return {(a + kPhasesY) % kPhasesY, (a + 1) % kPhasesY, at - std::floor(at)};
}

} // namespace

void PatternLearner::restart(float periodX, float periodY) {
    periodX_ = periodX;
    periodY_ = periodY;
    phasesX_ = periodX == std::floor(periodX) ? static_cast<int>(periodX) : ScreenPattern::kMaxPhasesX;
    weight_.assign(static_cast<size_t>(kPhasesY * phasesX_ * 3 * kLevels), 0.0f);
    offset_ = weight_;
}

std::optional<ScreenPattern> PatternLearner::learn(const uint8_t *rgba, int width, int height) {
    Profile columns, rows;
    for (auto &v : columns) v.assign(static_cast<size_t>(width), 0.0);
    for (auto &v : rows) v.assign(static_cast<size_t>(height), 0.0);
    std::vector<float> frame(static_cast<size_t>(width) * height * 3);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            for (int c = 0; c < 3; ++c) {
                const uint8_t v = rgba[(static_cast<size_t>(y) * width + x) * 4 + c];
                frame[(static_cast<size_t>(y) * width + x) * 3 + c] = v;
                columns[c][x] += v;
                rows[c][y] += v;
            }
        }
    }
    for (auto &v : columns) for (auto &s : v) s /= height;
    for (auto &v : rows) for (auto &s : v) s /= width;

    const float px = findPeriod(columns), py = findPeriod(rows);
    const auto same = [](float a, float b, int n) {
        return std::abs(n / a - n / b) < 0.25f;  // in step over the whole picture
    };
    if (px == 1 && py == 1) {
        ++misses_;
        return std::nullopt;
    }
    if (weight_.empty() || !same(px, periodX_, width) || !same(py, periodY_, height)) {
        if (!weight_.empty() && misses_ < kGone) {
            ++misses_;
            return std::nullopt;
        }
        restart(px, py);
    }

    // Learn from the places where nothing but the pattern changes.
    const auto mean = average(frame, width, height, periodX_, periodY_);
    const int dx = std::max(1, static_cast<int>(std::lround(periodX_)));
    const int dy = std::max(1, static_cast<int>(std::lround(periodY_)));
    const size_t row = static_cast<size_t>(width) * 3;
    const auto before = weight_, offsetBefore = offset_;
    constexpr float kFlat = 6.0f;
    for (int y = dy; y < height - dy; ++y) {
        const auto ph = phaseY(y, periodY_);
        for (int x = dx; x < width - dx; ++x) {
            const int fx = phaseX(x, periodX_, phasesX_);
            for (int c = 0; c < 3; ++c) {
                const size_t i = y * row + static_cast<size_t>(x * 3 + c);
                const float m = mean[i];
                if (std::abs(m - mean[i - dx * 3]) > kFlat || std::abs(m - mean[i + dx * 3]) > kFlat ||
                    std::abs(m - mean[i - dy * row]) > kFlat || std::abs(m - mean[i + dy * row]) > kFlat) continue;
                const float off = frame[i] - m;
                const float l = m / kLevelStep;
                const int l0 = std::min(static_cast<int>(l), kLevels - 2);
                const float lt = l - static_cast<float>(l0);
                for (const auto &[phase, w] : {std::pair{ph.a, 1 - ph.t}, std::pair{ph.b, ph.t}}) {
                    const size_t at = static_cast<size_t>(((phase * phasesX_ + fx) * 3 + c) * kLevels + l0);
                    weight_[at] += w * (1 - lt);
                    offset_[at] += w * (1 - lt) * off;
                    weight_[at + 1] += w * lt;
                    offset_[at + 1] += w * lt * off;
                }
            }
        }
    }

    // Does the pattern still look the way it was learned? An emulator can lay a veil over the
    // whole picture, as RetroArch does at the start of a game. Mixed with what comes after,
    // that would spoil the pattern for many more looks, so the old look counts less then.
    double apart = 0, size = 0, both = 0, all = 0;
    for (size_t i = 0; i < weight_.size(); ++i) {
        const float now = weight_[i] - before[i];
        all += now;
        if (now < kMinWeight || before[i] < kMinWeight) continue;
        both += now;
        const float off = offset_[i] - offsetBefore[i];
        apart += std::abs(off - offsetBefore[i] / before[i] * now);
        size += std::abs(off);
    }
    // A scene that shares few brightness levels with the ones before says nothing about that.
    const double apartBy = size > 0 && both > all * kMinShared ? apart / size : 0;
    const auto trust = static_cast<float>(std::clamp((kChanged - apartBy) / (kChanged - kSame), 0.0, 1.0));
    changed_ = trust < 0.5f;
    if (trust < 1) {
        for (size_t i = 0; i < weight_.size(); ++i) {
            weight_[i] -= before[i] * (1 - trust);
            offset_[i] -= offsetBefore[i] * (1 - trust);
        }
    }

    // Forget slowly, for when the filter's settings change. But only what this frame shows
    // anew: after a white screen, the next scene needs the darker levels again. A level that
    // only few pixels ever had is too unsure to keep.
    const auto forget = [&] {
        for (size_t i = 0; i < weight_.size(); ++i) {
            if (weight_[i] - before[i] < kMinWeight && weight_[i] > kKeepWeight) continue;
            weight_[i] *= 0.8f;
            offset_[i] *= 0.8f;
        }
    };

    double strength = 0, seen = 0;
    for (size_t i = 0; i < weight_.size(); ++i) {
        if (weight_[i] < kMinWeight) continue;
        strength += std::abs(offset_[i]);
        seen += weight_[i];
    }
    if (seen < 1000 || strength / seen < kMinStrength) {
        forget();
        ++misses_;
        return std::nullopt;
    }
    ScreenPattern pattern = build();
    forget();

    // Does it explain this frame?
    double error = 0, detail = 0;
    for (int y = 0; y < height; y += 5) {
        const auto ph = phaseY(y, periodY_);
        for (int x = 0; x < width; ++x) {
            const int fx = phaseX(x, periodX_, phasesX_);
            for (int c = 0; c < 3; ++c) {
                const size_t i = y * row + static_cast<size_t>(x * 3 + c);
                const float l = mean[i] / kLevelStep;
                const int l0 = std::min(static_cast<int>(l), kLevels - 2);
                float put = 0;
                for (const auto &[phase, w] : {std::pair{ph.a, 1 - ph.t}, std::pair{ph.b, ph.t}}) {
                    const float *curve = pattern.curve.data() + ((phase * phasesX_ + fx) * 3 + c) * kLevels + l0;
                    put += w * std::lerp(curve[0], curve[1], l - static_cast<float>(l0)) * 255;
                }
                error += std::abs(frame[i] - put);
                detail += std::abs(frame[i] - mean[i]);
            }
        }
    }
    if (error > detail * kMaxError) {
        ++misses_;
        return std::nullopt;
    }
    misses_ = 0;
    return pattern;
}

ScreenPattern PatternLearner::build() const {
    ScreenPattern p;
    p.periodX = periodX_;
    p.periodY = periodY_;
    p.phasesX = phasesX_;
    p.curve.resize(weight_.size());
    p.inverse.resize(static_cast<size_t>(kPhasesY * phasesX_ * 3 * kValues));
    for (int k = 0; k < kPhasesY * phasesX_ * 3; ++k) {
        const float *w = weight_.data() + k * kLevels, *o = offset_.data() + k * kLevels;
        float *curve = p.curve.data() + k * kLevels;
        // Brighter never comes out darker. Where the levels disagree on that, they meet at
        // their mean by weight, so that a level hardly seen can't push up all above it.
        struct Level { float value, weight; int first, last; };
        std::array<Level, kLevels> seen;
        int n = 0;
        for (int l = 1; l < kLevels; ++l) {
            if (w[l] < kMinWeight) continue;
            seen[n++] = {l * kLevelStep + o[l] / w[l], w[l], l, l};
            for (; n > 1 && seen[n - 2].value > seen[n - 1].value; --n) {
                const Level &a = seen[n - 2], &b = seen[n - 1];
                const float weight = a.weight + b.weight;
                seen[n - 2] = {(a.value * a.weight + b.value * b.weight) / weight, weight, a.first, b.last};
            }
        }
        // Straight lines between the levels that were seen; black stays black.
        int last = 0;
        float lastValue = 0;
        curve[0] = 0;
        for (int s = 0; s < n; ++s) {
            const float value = std::clamp(seen[s].value, 0.0f, 255.0f);
            for (int i = last + 1; i <= seen[s].first; ++i) {
                curve[i] = std::lerp(lastValue, value, static_cast<float>(i - last) / static_cast<float>(seen[s].first - last));
            }
            for (int i = seen[s].first + 1; i <= seen[s].last; ++i) curve[i] = value;
            last = seen[s].last;
            lastValue = value;
        }
        for (int l = last + 1; l < kLevels; ++l) {  // brighter than seen: keep the ratio
            const float ratio = last > 0 ? lastValue / (last * kLevelStep) : 1;
            curve[l] = std::clamp(l * kLevelStep * ratio, lastValue, 255.0f);
        }
        const auto levelOf = [&](float value) {
            int l = static_cast<int>(std::upper_bound(curve, curve + kLevels, value) - curve);
            if (l == 0) return 0.0f;
            if (l == kLevels) {  // clipped: somewhere in the flat part at the top
                const int first = static_cast<int>(std::lower_bound(curve, curve + kLevels, curve[kLevels - 1]) - curve);
                return static_cast<float>(first + kLevels - 1) / 2;
            }
            const float d = curve[l] - curve[l - 1];
            return static_cast<float>(l - 1) + (d > 0 ? (value - curve[l - 1]) / d : 0.0f);
        };
        for (int v = 0; v < kValues; ++v) {
            const auto value = static_cast<float>(v);
            const float level = levelOf(value) / (kLevels - 1);
            // How far off the brightness would be if the value were.
            const float spread = (levelOf(value + 1.5f) - levelOf(value - 1.5f)) * kLevelStep / 3;
            float sure = 1 / (1 + spread * spread);
            if (v >= 253) sure *= 0.02f;  // clipped
            const auto pack = [](float f) { return static_cast<uint32_t>(std::lround(std::clamp(f, 0.0f, 1.0f) * 65535)); };
            p.inverse[static_cast<size_t>(k * kValues + v)] = pack(level) | std::max(pack(sure), 1u) << 16;
        }
        for (int l = 0; l < kLevels; ++l) curve[l] /= 255;
    }
    return p;
}

} // namespace lsfg_android
