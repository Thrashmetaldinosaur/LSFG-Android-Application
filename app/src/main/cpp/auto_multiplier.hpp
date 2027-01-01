#pragma once

#include <cmath>
#include <cstdint>

namespace lsfg_android {

// Picks the multiplier that fills the display evenly: on a 120 Hz screen 2x for
// a 60 fps game, 3x for 40 and 4x for 30. Changing it interrupts the generated
// frames for a moment, so it waits until the game's new rate has settled.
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
        // Too many frames for the time there is hurts more than too few.
        if (same_ < (want > current ? kUpAfter : kDownAfter)) return current;
        same_ = 0;
        perGenerated_ = perShown_ = otherNs_ = 0;
        return want;
    }

private:
    static constexpr int kUpAfter = 40;
    static constexpr int kDownAfter = 12;

    int pick(double interval, double period, int current) const {
        const double ratio = interval / period;
        const int refreshes = static_cast<int>(std::lround(ratio));
        // No steady rhythm, or so slow that it is a menu or a loading screen.
        if (refreshes > 8 || std::abs(ratio - refreshes) > 0.25) return current;
        for (int m = kMax; m > 2; --m) {
            if (refreshes % m != 0) continue;
            const double cost = otherNs_ + perGenerated_ * (m - 1) + perShown_ * m;
            if (cost < interval * (m > current ? 0.8 : 0.95)) return m;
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
