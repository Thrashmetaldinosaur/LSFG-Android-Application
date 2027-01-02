#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace lsfg_android {

// Average time between a game's new frames over the last ~24 of them, so that an
// uneven rhythm (a 30 fps film in a 50 fps game) still gives one steady number.
class CaptureRate {
public:
    void reset() { count_ = 0; }

    // `skipped`: captures thrown away since the last call. They count as frames,
    // or falling behind would look like a slower game.
    void add(int64_t captureNs, int skipped) {
        if (count_ > 0) {
            const int64_t interval = (captureNs - last_) / (skipped + 1);
            const int64_t average = intervalNs();
            const bool differs = average > 0 &&
                (interval > average * 8 / 5 || interval * 8 / 5 < average);
            // A few in a row: the game changed its rate, so start over.
            unlike_ = differs ? unlike_ + 1 : 0;
            if (unlike_ >= 5) { count_ = 1; unlike_ = 0; }
            for (int i = 0; i <= skipped; ++i) intervals_[count_++ % kWindow] = interval;
        } else {
            count_ = 1;
            intervals_[0] = 0;
            unlike_ = 0;
        }
        last_ = captureNs;
    }

    // 0 until there are enough frames. A gap of two frames counts as two: the game
    // skipped one, and its rhythm goes on as before.
    int64_t intervalNs() const {
        if (count_ <= kMinimum) return 0;
        const double typical = static_cast<double>(trimmedMean());
        int64_t sum = 0, frames = 0;
        for (size_t i = first(); i < filled(); ++i) {
            sum += intervals_[i];
            // Above 1.75 and not 1.5: 60 fps on 120 Hz gives 3 + 1 refreshes for a late frame.
            frames += std::max<int64_t>(1, static_cast<int64_t>(intervals_[i] / typical + 0.25));
        }
        return sum / frames;
    }

    // Without the shortest and longest sixth: a game that repeats a picture now and
    // then has not become slower. 0 until there are enough frames.
    int64_t typicalNs() const { return count_ <= kSettled ? 0 : trimmedMean(); }

private:
    size_t filled() const { return std::min(count_, kWindow); }
    // Slot 0 holds no interval until the window wrapped.
    size_t first() const { return count_ > kWindow ? 0 : 1; }

    int64_t trimmedMean() const {
        auto sorted = intervals_;
        const size_t n = filled() - first();
        std::sort(sorted.begin() + static_cast<long>(first()), sorted.begin() + static_cast<long>(filled()));
        int64_t sum = 0;
        for (size_t i = n / 6; i < n - n / 6; ++i) sum += sorted[first() + i];
        return std::max<int64_t>(1, sum / static_cast<int64_t>(n - 2 * (n / 6)));
    }

    static constexpr size_t kWindow = 24;
    static constexpr size_t kMinimum = 8;
    static constexpr size_t kSettled = 12;
    std::array<int64_t, kWindow> intervals_{};
    size_t count_ = 0;
    int64_t last_ = 0;
    int unlike_ = 0;
};

// Picks the multiplier that fills every refresh of the display: on a 120 Hz screen
// 2x for a 60 fps game, 3x for 40 to 50 and 4x for 30. It waits until the game's new
// rate has settled, so that it does not go back and forth.
class AutoMultiplier {
public:
    static constexpr int kMax = 5;

    // Called once per capture with the time between captures, the refresh period
    // and the time spent on it. Returns the multiplier to use (2..kMax).
    int update(int64_t intervalNs, int64_t periodNs, int current,
               int64_t otherNs, int64_t framegenNs, int64_t blitNs) {
        const int generated = current - 1;
        const auto follow = [](double &avg, double v) { avg += (v - avg) / (avg == 0 ? 1 : 16); };
        follow(otherNs_, static_cast<double>(otherNs));
        // Part of this does not grow with the multiplier, so this errs on the safe side.
        follow(perGenerated_, static_cast<double>(framegenNs) / generated);
        follow(perShown_, static_cast<double>(blitNs) / current);

        const int want = pick(static_cast<double>(intervalNs), static_cast<double>(periodNs), current);
        if (want == current) { same_ = 0; return current; }
        same_ = want == candidate_ ? same_ + 1 : 1;
        candidate_ = want;
        // Too many frames for the time there is hurts more than too few. A frame too
        // many that does fit is harmless.
        const bool urgent = cost(current) > intervalNs * 0.95 ||
                            static_cast<double>(intervalNs) / periodNs < current - 1.5;
        // A big step is a game that really changed its rate.
        const int wait = std::abs(want - current) >= 2 && (want > current || urgent) ? kBigStepAfter
            : want > current ? (current > 2 ? kCalmAfter : kUpAfter)
                             : (urgent ? kDownAfter : kCalmAfter);
        if (same_ < wait) return current;
        same_ = 0;
        perGenerated_ = perShown_ = otherNs_ = 0;
        return want;
    }

private:
    static constexpr int kUpAfter = 16;
    static constexpr int kDownAfter = 12;
    static constexpr int kBigStepAfter = 6;
    static constexpr int kCalmAfter = 60;

    double cost(int m) const { return otherNs_ + perGenerated_ * (m - 1) + perShown_ * m; }

    int pick(double interval, double period, int current) const {
        const double ratio = interval / period;
        // So slow that it is a menu or a loading screen.
        if (ratio > 8) return current;
        // 50 fps on 120 Hz is 2.4 refreshes per frame: 3x has a frame for each
        // refresh, and the scheduler leaves out the ones that are too many.
        // A 60 fps game that repeats a picture now and then measures a little slower
        // (2.2 refreshes), hence the tolerance.
        constexpr double kTolerance = 0.3;
        const int refreshes = static_cast<int>(std::ceil(ratio - kTolerance));
        const bool even = std::abs(ratio - refreshes) <= kTolerance;
        for (int m = std::min(refreshes, kMax); m > 2; --m) {
            if (even && refreshes % m != 0) continue;
            if (cost(m) < interval * (m > current ? 0.8 : 0.95)) return m;
        }
        return 2;
    }

    double otherNs_ = 0;
    double perGenerated_ = 0;
    double perShown_ = 0;
    int candidate_ = 0;
    int same_ = 0;
};

}  // namespace lsfg_android
