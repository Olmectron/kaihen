// SPDX-License-Identifier: GPL-2.0-only
// (nx2 fork) Whether the rescue's buttons (rescue.hpp) have been held long
// enough. Apart from the console's services, for the host test.
#pragma once

#include <cstdint>

class RescueHold {
  public:
    RescueHold(uint64_t buttons, uint64_t hold_ms) : buttons_(buttons), hold_ms_(hold_ms) {}

    /// One look at the controllers. True once for each hold: the buttons
    /// must be let go before another counts. A look that comes late does not
    /// count for more than MostStepMs, so that a thread that was stopped for
    /// a while does not take two short presses for a long one.
    bool look(bool held, uint64_t now_ms) {
        const uint64_t step = now_ms > last_ms_ ? now_ms - last_ms_ : 0;
        last_ms_ = now_ms;
        if (!held) {
            holding_ = done_ = false;
            return false;
        }
        if (!holding_) {
            holding_ = true;
            held_ms_ = 0;
            return false;
        }
        if (done_) return false;
        held_ms_ += step < MostStepMs ? step : MostStepMs;
        done_ = held_ms_ >= hold_ms_;
        return done_;
    }

    /// Whether one controller's buttons are the ones: all of them, whatever else is pressed.
    bool matches(uint64_t pressed) const { return buttons_ && (pressed & buttons_) == buttons_; }

    static constexpr uint64_t MostStepMs = 500;

  private:
    uint64_t buttons_;
    uint64_t hold_ms_;
    uint64_t last_ms_ = 0;
    uint64_t held_ms_ = 0;
    bool holding_ = false;
    bool done_ = false;
};
