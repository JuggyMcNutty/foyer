#pragma once

#include <cstdint>

namespace Foyer {
    // When the launcher dims itself after a time without input. Time spent in
    // an app does not count: the launcher sees no input then, and without this
    // it would come back already dimmed and swallow the first key press.
    class IdleDimmer {
    public:
        void touch(uint64_t now) { last_input_ = now; }

        // A key press: true if it only woke the screen (and is used up by that).
        bool wake(uint64_t now)
        {
            last_input_ = now;
            bool was = dimmed_;
            dimmed_ = false;
            return was;
        }

        // Once per main-loop pass. in_app: something other than the launcher
        // is on screen. True when the dimmed state changed (repaint).
        bool tick(uint64_t now, bool in_app, bool enabled, uint64_t idle_ms)
        {
            bool was = dimmed_;
            if (in_app) { last_input_ = now; dimmed_ = false; }
            else if (!enabled) dimmed_ = false;
            else if (now - last_input_ > idle_ms) dimmed_ = true;
            return dimmed_ != was;
        }

        bool dimmed() const { return dimmed_; }

    private:
        uint64_t last_input_ = 0;
        bool dimmed_ = false;
    };
}
