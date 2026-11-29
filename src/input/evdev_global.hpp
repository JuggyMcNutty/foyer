#pragma once

#include <functional>
#include <string>
#include <thread>
#include <atomic>

#include "action.hpp"

namespace Foyer {
// Non-grabbing evdev reader for global Home/Volume keys while an app is
// focused. Runs on its own thread; reports actions via callback.
class EvdevGlobal {
public:
    using Callback = std::function<void(Action)>;

    EvdevGlobal();
    ~EvdevGlobal();

    void set_callback(Callback cb) { cb_ = std::move(cb); }
    // Nodes for which skip(node name, e.g. "event5") is true are not read
    // (the air mouse reader handles its own globals). Set before start().
    void set_skip(std::function<bool(const std::string&)> f) { skip_ = std::move(f); }
    void start();
    void stop();

private:
    void thread_loop();
    Callback cb_;
    std::function<bool(const std::string&)> skip_;
    std::thread thread_;
    std::atomic<bool> running_{false};
};
}
