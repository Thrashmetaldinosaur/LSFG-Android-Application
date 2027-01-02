#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace lsfg_android {

// Decides at which display refresh each frame should appear.
//
// Every capture is shown a fixed time ("latency") after it was taken, with the
// generated frames spread evenly in front of it. The spacing on screen then
// follows the game and not how long the GPU happened to need for each frame.
//
// A busy GPU makes a game's frames arrive a refresh early or late now and then.
// The times used here follow the game's steady rhythm instead ("content time"),
// so that this does not show up as stutter.
//
// The latency is the smallest one nearly all recent frames can meet, learned
// from when the display reports they could have been shown.
//
// All times are CLOCK_MONOTONIC nanoseconds. Not thread safe.
class PresentScheduler {
public:
    void reset() { *this = PresentScheduler{}; }

    void setPeriod(int64_t periodNs) { if (periodNs > 0) period_ = periodNs; }
    int64_t period() const { return period_; }
    // At most this many frames per second, 0 = one for every refresh.
    //
    // 60 on a 120 Hz display uses every other refresh. 90 has no such even pattern: there,
    // frames keep the refresh they would have without a limit, and generated ones are left
    // out so that no 4 refreshes in a row get more than 3.
    void setLimit(double hz) {
        const double refreshes = hz > 0 ? std::max(1e9 / static_cast<double>(period_) / hz, 1.0) : 1.0;
        const double whole = std::round(refreshes);
        every_ = 1;
        window_ = most_ = 0;
        step_ = static_cast<int64_t>(static_cast<double>(period_) * refreshes);
        if (std::abs(refreshes - whole) < 0.1) {
            every_ = static_cast<int>(whole);
            step_ = period_ * every_;
            return;
        }
        for (window_ = 2; window_ < kLongestWindow; ++window_) {
            const double frames = window_ / refreshes;
            if (std::abs(frames - std::round(frames)) < 0.1) break;
        }
        most_ = std::max(1, static_cast<int>(std::floor(window_ / refreshes + 0.1)));
    }
    // Average time between two frames at the limit.
    int64_t step() const { return step_; }
    // Longest time between two frames at the limit.
    int64_t longestGap() const { return ceilDiv(step_ - period_ / 10, period_) * period_; }
    int64_t latency() const { return latency_; }

    // A frame was on screen at `actualNs`: gives the phase of the refreshes.
    void onShown(int64_t actualNs) { if (actualNs > anchor_) anchor_ = actualNs; }

    // The first frame planned for content time `contentNs` could have been shown
    // at `earliestNs`.
    void onEarliest(int64_t contentNs, int64_t earliestNs) {
        const int64_t need = earliestNs - contentNs;
        if (need <= 0 || need > kMaxLatencyNs) return;
        // The first frames still pay for setting everything up.
        if (warmup_ < kWarmup) { ++warmup_; return; }
        needs_[needCount_++ % kWindow] = need;
        const size_t n = std::min(needCount_, kWindow);
        std::array<int64_t, kWindow> sorted = needs_;
        // Ignore the slowest ~5 %, and one of the first few: a rare hiccup should not
        // delay everything.
        const size_t idx = n - 1 - std::max<size_t>(n / 20, n >= 8 ? 1 : 0);
        std::nth_element(sorted.begin(), sorted.begin() + static_cast<long>(idx),
                         sorted.begin() + static_cast<long>(n));
        const int64_t want = sorted[idx];
        ++sinceChange_;
        // Changing the latency is itself a visible hitch. Go down only for a whole
        // refresh, and wait longer each time that turned out to be too low.
        // What counts is the refresh this latency leads to: where it lies between two
        // refreshes depends on the moment it was learned.
        const int64_t best = ceilToRefresh(contentNs + want - period_ / 4);
        spare_ = std::min(spare_, roundToRefresh(contentNs + latency_) - best);
        const bool lower = needCount_ >= kWindow && ++watched_ >= patience_ &&
                           spare_ >= period_ * 9 / 10;
        const bool raise = want > latency_ + period_ / 4;
        if (latency_ == 0 || raise || lower) {
            // Only a raise soon after going down means that it was too low.
            if (raise && lowered_ && sinceChange_ < kMaxPatience) {
                patience_ = std::min(patience_ * 2, kMaxPatience);
            }
            lowered_ = lower;
            sinceChange_ = 0;
            // Put this capture's target exactly on a refresh, as far as
            // possible from the points where rounding would flip.
            latency_ = best - contentNs;
            watched_ = 0;
            spare_ = INT64_MAX;
        } else if (watched_ >= patience_) {
            // Not lower now: look at the next stretch of frames.
            watched_ = 0;
            spare_ = INT64_MAX;
        }
    }

    // The next frames pay for setting something up: learn from the ones after them.
    void onSetup() { warmup_ = 0; needCount_ = 0; }

    // When to show a real frame that plan() skipped, if no other one followed it.
    int64_t afterLast() {
        last_ += longestGap();
        if (window_ > 0) remember(last_);
        return last_;
    }

    // Content time of the last capture given to plan().
    int64_t contentTime() const { return content_; }

    // Plans one capture: `generated` interpolated frames, then the real one.
    // `intervalNs` is the average time between captures, `regular` says that most are
    // that far apart (see CaptureRate). Returns generated + 1
    // refresh times. 0 means "skip this frame": another one already has that
    // refresh. The real frame is only skipped when the game is faster than setEvery()
    // allows. Returns an empty vector while the latency is not known yet.
    std::vector<int64_t> plan(int64_t captureNs, int generated, int64_t intervalNs, bool regular) {
        const int64_t sinceLast = advanceContent(captureNs, intervalNs, regular);
        if (latency_ == 0 || anchor_ == 0) return {};
        const int64_t slots = generated + 1;
        const int64_t base = content_ + latency_;
        const int64_t real = base + intervalNs * generated / slots;
        std::vector<int64_t> out(static_cast<size_t>(slots), 0);

        if (every_ > 1) followPhase(real);
        int64_t next = roundToStep(real);
        if (last_ != 0 && next < last_ + period_ / 2) {
            if (every_ > 1) return out;
            next = last_ + period_;
        }
        if (generated == 0 && full(next, 0)) return out;
        out.back() = next;
        for (int i = generated - 1; i >= 0; --i) {
            const int64_t ideal = real - sinceLast * (generated - i) / slots;
            const int64_t t = roundToStep(std::max(ideal, base));
            if (t > next - period_ / 2 || t < last_ + period_ / 2) continue;
            out[static_cast<size_t>(i)] = t;
            next = t;
        }
        last_ = out.back();
        if (window_ > 0) {
            for (int i = 0; i < generated; ++i) {
                int64_t &t = out[static_cast<size_t>(i)];
                // Leave room for the real frame, too.
                if (t == 0) continue;
                if (full(t, 0) || full(last_, t)) t = 0;
                else remember(t);
            }
            remember(last_);
        }
        return out;
    }

private:
    // Moves the content time on to this capture. Returns by how much.
    int64_t advanceContent(int64_t captureNs, int64_t intervalNs, bool regular) {
        const int64_t previous = content_;
        // Frames may be missing in between. Rounding favours "late" over
        // "missing": a late one is caught up by the next.
        const int64_t steps = std::max<int64_t>(1, static_cast<int64_t>(
            static_cast<double>(captureNs - previous) / static_cast<double>(intervalNs) + 0.4));
        const int64_t expected = previous + steps * intervalNs;
        const int64_t off = captureNs - expected;
        // A 30 fps film in a 50 fps game changes after 20 or 40 ms in turn: that is
        // still one steady rhythm. In a regular game, a frame that is so far off is a
        // pause after which the rhythm starts anew.
        const int64_t tolerance = regular ? period_ * 5 / 4
                                          : std::max(period_ * 3 / 2, intervalNs * 6 / 10);
        if (previous == 0 || steps > 4 || std::abs(off) > tolerance) {
            content_ = captureNs;  // start, pause, or a different rhythm
            steady_ = 1;
        } else {
            // Follow the first frames closely: the interval is not known well yet.
            steady_ = std::min(steady_ + 1, kFollow);
            content_ = expected + off / steady_;
        }
        return previous == 0 ? intervalNs : std::max<int64_t>(content_ - previous, 1);
    }

    // Which of the refreshes get the frames: the ones the game's own frames fall on. Half
    // way between two of them, every bit of noise would change which one is nearer.
    void followPhase(int64_t real) {
        const int64_t later = roundToStep(real) - real;
        // Earlier than planned is worse than later: the frame may not be ready then.
        const bool away = later > step() * 2 / 5 || later < -period_ * 6 / 10;
        awayFromPhase_ = away ? awayFromPhase_ + 1 : 0;
        if (phase_ != 0 && steady_ > 1 && awayFromPhase_ < 6) return;
        phase_ = roundToRefresh(real);
        awayFromPhase_ = 0;
    }

    // Whether the refreshes up to `t` have all the frames the limit allows. `also` is one
    // more frame among them, 0 = none.
    bool full(int64_t t, int64_t also) const {
        if (window_ == 0) return false;
        const int64_t start = t - period_ * window_ + period_ / 2;
        int frames = also > start ? 1 : 0;
        for (const int64_t r : recent_) if (r > start && r < t) ++frames;
        return frames >= most_;
    }
    void remember(int64_t t) { recent_[recentCount_++ % recent_.size()] = t; }

    static int64_t ceilDiv(int64_t a, int64_t b) { return (a + b - 1) / b; }

    static constexpr int kLongestWindow = 12;
    static constexpr int64_t kMaxLatencyNs = 150'000'000;
    static constexpr size_t kWindow = 60;
    static constexpr int kWarmup = 12;
    static constexpr int kMaxPatience = 1920;
    static constexpr int kFollow = 10;

    int64_t roundToRefresh(int64_t t) const {
        return anchor_ + static_cast<int64_t>(std::llround(
            static_cast<double>(t - anchor_) / static_cast<double>(period_))) * period_;
    }
    int64_t roundToStep(int64_t t) const {
        if (every_ == 1) return roundToRefresh(t);
        return roundToRefresh(phase_ + static_cast<int64_t>(std::llround(
            static_cast<double>(t - phase_) / static_cast<double>(step()))) * step());
    }
    int64_t ceilToRefresh(int64_t t) const {
        return anchor_ + static_cast<int64_t>(std::ceil(
            static_cast<double>(t - anchor_) / static_cast<double>(period_))) * period_;
    }

    int64_t period_ = 16'666'667;
    int64_t step_ = 16'666'667;
    int every_ = 1;    // limit: only every n-th refresh gets a frame ...
    int window_ = 0;   // ... or only `most_` of this many in a row (0 = no such limit)
    int most_ = 0;
    std::array<int64_t, kLongestWindow> recent_{};  // the last frames, for window_
    size_t recentCount_ = 0;
    int64_t phase_ = 0;  // one of the refreshes that get a frame, if not all do
    int awayFromPhase_ = 0;
    int64_t anchor_ = 0;
    int64_t latency_ = 0;
    int64_t spare_ = INT64_MAX;  // least refresh time to spare since the last change
    int watched_ = 0;
    int64_t last_ = 0;
    int64_t content_ = 0;
    int steady_ = 1;  // frames since the rhythm started, up to kFollow
    std::array<int64_t, kWindow> needs_{};
    size_t needCount_ = 0;
    int warmup_ = 0;
    int sinceChange_ = 0;
    int patience_ = 60;
    bool lowered_ = false;
};

}  // namespace lsfg_android
