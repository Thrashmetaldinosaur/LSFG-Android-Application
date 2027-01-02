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
        if (count_ == 1 && !started_) {
            // The very first capture shows whatever was on screen, not a new frame.
            started_ = true;
        } else if (count_ > 0) {
            const int64_t interval = (captureNs - last_) / (skipped + 1);
            const int64_t average = count_ <= kMinimum ? 0 : trimmedMean();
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
            started_ = false;
        }
        last_ = captureNs;
    }

    // The picture stood still until this capture. That says nothing about the game's rhythm.
    void pause(int64_t captureNs) { last_ = captureNs; }

    // 0 for the first two frames. A gap of two frames counts as two: the game
    // skipped one, and its rhythm goes on as before. Other long gaps are left out if
    // the game is regular.
    int64_t intervalNs(int64_t periodNs) const {
        if (count_ <= 2) return 0;
        if (count_ <= kMinimum) return median();
        const bool pauses = regular(periodNs);
        const double typical = static_cast<double>(trimmedMean());
        int64_t sum = 0, frames = 0;
        for (size_t i = first(); i < filled(); ++i) {
            // Above 1.75 and not 1.5: 60 fps on 120 Hz gives 3 + 1 refreshes for a late frame.
            const auto n = std::max<int64_t>(1, static_cast<int64_t>(intervals_[i] / typical + 0.25));
            if (pauses && std::abs(static_cast<double>(intervals_[i]) - static_cast<double>(n) * typical) >
                              static_cast<double>(periodNs) * 1.25) continue;
            sum += intervals_[i];
            frames += n;
        }
        return frames > 0 ? sum / frames : 0;
    }

    // Whether nearly all frames come at one distance, apart from a few longer gaps. A
    // steady rate the display cannot show evenly is off by less than a refresh.
    bool regular(int64_t periodNs) const {
        if (count_ <= kMinimum) return false;
        const int64_t typical = trimmedMean();
        size_t longer = 0, shorter = 0;
        for (size_t i = first(); i < filled(); ++i) {
            if (intervals_[i] > typical + periodNs * 5 / 4) ++longer;
            if (intervals_[i] < typical - periodNs * 5 / 4) ++shorter;
        }
        const size_t n = filled() - first();
        return longer <= n / 3 && shorter <= 1;
    }

    // For choosing the multiplier. 0 until there are enough frames. A game that repeats
    // a picture or pauses now and then has not become slower.
    int64_t typicalNs(int64_t periodNs) const {
        if (count_ <= kSettled) return 0;
        return regular(periodNs) ? intervalNs(periodNs) : trimmedMean();
    }

private:
    size_t filled() const { return std::min(count_, kWindow); }
    // Slot 0 holds no interval until the window wrapped.
    size_t first() const { return count_ > kWindow ? 0 : 1; }

    int64_t median() const {
        auto sorted = intervals_;
        const auto begin = sorted.begin() + static_cast<long>(first());
        const auto middle = begin + static_cast<long>((filled() - first()) / 2);
        std::nth_element(begin, middle, sorted.begin() + static_cast<long>(filled()));
        return std::max<int64_t>(1, *middle);
    }

    // Without the shortest and longest sixth.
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
    bool started_ = false;
};

// Picks the multiplier that fills every refresh of the display: on a 120 Hz screen
// 2x for a 60 fps game, 3x for 40 to 50 and 4x for 30. It waits until the game's new
// rate has settled, so that it does not go back and forth.
//
// With a limit on the frames per second, the "refreshes" are the ones that may get a
// frame, and a game that already fills them gets no generated frames (1x).
class AutoMultiplier {
public:
    static constexpr int kMax = 5;

    // Called once per capture with the time between captures, the refresh period
    // and the time spent on it. Returns the multiplier to use (least..most).
    int update(int64_t intervalNs, int64_t periodNs, int current,
               int64_t otherNs, int64_t framegenNs, int64_t blitNs,
               int least = 2, int most = kMax) {
        const auto follow = [](double &avg, double v) { avg += (v - avg) / (avg == 0 ? 1 : 16); };
        follow(otherNs_, static_cast<double>(otherNs));
        // Part of this does not grow with the multiplier, so this errs on the safe side.
        if (current > 1) follow(perGenerated_, static_cast<double>(framegenNs) / (current - 1));
        follow(perShown_, static_cast<double>(blitNs) / current);

        const int want = pick(static_cast<double>(intervalNs), static_cast<double>(periodNs), current,
                              least, most);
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

    int pick(double interval, double period, int current, int least, int most) const {
        const double ratio = interval / period;
        // So slow that it is a menu or a loading screen.
        if (ratio > 8) return current;
        if (least == 1 && ratio < (current == 1 ? 1.2 : 1.12)) return 1;
        // 50 fps on 120 Hz is 2.4 refreshes per frame: 3x has a frame for each
        // refresh, and the scheduler leaves out the ones that are too many.
        // A 60 fps game that repeats a picture now and then measures a little slower
        // (2.2 refreshes), hence the tolerance.
        constexpr double kTolerance = 0.3;
        const int refreshes = static_cast<int>(std::ceil(ratio - kTolerance));
        const bool even = std::abs(ratio - refreshes) <= kTolerance;
        for (int m = std::min(refreshes, most); m > 2; --m) {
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
