#pragma once

#include <linux/input-event-codes.h>
#include <mutex>

#include "action.hpp"

struct libevdev_uinput;

namespace Foyer {
    // Virtual keyboard + mouse (uinput) through which Foyer re-sends the air
    // mouse to the apps it launches. While an app runs, Foyer keeps the
    // remote's nodes grabbed and translates each button through the remap
    // into one plain key, so every app sees the same keys (OK = Enter,
    // Back = Esc, D-pad = arrows) and never the remote's raw events (no
    // double presses, no "OK is a mouse click" in Jellyfin).
    class UinputProxy {
    public:
        UinputProxy() = default;
        ~UinputProxy();
        UinputProxy(const UinputProxy&) = delete;
        UinputProxy& operator=(const UinputProxy&) = delete;

        bool open();                       // create both devices; false if /dev/uinput is unusable
        bool ok() const { return kbd_ != nullptr; }

        void key(int code, bool down);     // keyboard key + SYN
        void mouse(int type, int code, int value);   // EV_REL / EV_KEY (buttons) / EV_SYN passthrough

        // Key an app receives for a remapped action (0 = not sent to apps:
        // Home/Menu/Power/volume are handled by Foyer itself).
        static constexpr int key_for(Action a)
        {
            switch (a) {
                case Action::Up: return KEY_UP;
                case Action::Down: return KEY_DOWN;
                case Action::Left: return KEY_LEFT;
                case Action::Right: return KEY_RIGHT;
                case Action::Accept: return KEY_ENTER;
                case Action::Back: return KEY_ESC;
                default: return 0;
            }
        }

    private:
        std::mutex mu_;   // keys come from the main thread, motion from the air mouse thread
        libevdev_uinput *kbd_ = nullptr;
        libevdev_uinput *mouse_ = nullptr;
    };
}
