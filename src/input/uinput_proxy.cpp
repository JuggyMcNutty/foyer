#include "uinput_proxy.hpp"
#include "../render/logger.hpp"

#include <libevdev/libevdev.h>
#include <libevdev/libevdev-uinput.h>
#include <cstring>

namespace Foyer {

    UinputProxy::~UinputProxy()
    {
        if (kbd_) libevdev_uinput_destroy(kbd_);
        if (mouse_) libevdev_uinput_destroy(mouse_);
    }

    static libevdev_uinput *create(libevdev *dev, const char *what)
    {
        libevdev_uinput *ui = nullptr;
        int rc = libevdev_uinput_create_from_device(dev, LIBEVDEV_UINPUT_OPEN_MANAGED, &ui);
        libevdev_free(dev);
        if (rc != 0) {
            Foyer::logger::warn("uinput: cannot create {}: {}", what, strerror(-rc));
            return nullptr;
        }
        return ui;
    }

    bool UinputProxy::open()
    {
        std::lock_guard l(mu_);
        if (kbd_) return true;
        // Keyboard: the whole KEY_ESC..KEY_F12 block so udev/libinput classify
        // it as a real keyboard (ID_INPUT_KEYBOARD), plus the arrows.
        libevdev *k = libevdev_new();
        libevdev_set_name(k, "Foyer remote keyboard");
        libevdev_set_id_bustype(k, BUS_VIRTUAL);
        libevdev_enable_event_type(k, EV_KEY);
        for (int c = KEY_ESC; c <= KEY_F12; c++) libevdev_enable_event_code(k, EV_KEY, c, nullptr);
        for (int c : {KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_HOME, KEY_END, KEY_PAGEUP, KEY_PAGEDOWN})
            libevdev_enable_event_code(k, EV_KEY, c, nullptr);
        kbd_ = create(k, "keyboard");
        if (!kbd_) return false;

        libevdev *m = libevdev_new();
        libevdev_set_name(m, "Foyer remote pointer");
        libevdev_set_id_bustype(m, BUS_VIRTUAL);
        libevdev_enable_event_type(m, EV_REL);
        for (int c : {REL_X, REL_Y, REL_WHEEL, REL_HWHEEL, REL_WHEEL_HI_RES, REL_HWHEEL_HI_RES})
            libevdev_enable_event_code(m, EV_REL, c, nullptr);
        libevdev_enable_event_type(m, EV_KEY);
        for (int c : {BTN_LEFT, BTN_RIGHT, BTN_MIDDLE})
            libevdev_enable_event_code(m, EV_KEY, c, nullptr);
        mouse_ = create(m, "pointer");   // optional: buttons work without it
        Foyer::logger::info("uinput: remote proxy ready (keyboard {}, pointer {})",
                            libevdev_uinput_get_devnode(kbd_) ? libevdev_uinput_get_devnode(kbd_) : "?",
                            mouse_ && libevdev_uinput_get_devnode(mouse_) ? libevdev_uinput_get_devnode(mouse_) : "none");
        return true;
    }

    void UinputProxy::key(int code, bool down)
    {
        std::lock_guard l(mu_);
        if (!kbd_ || code <= 0) return;
        libevdev_uinput_write_event(kbd_, EV_KEY, code, down ? 1 : 0);
        libevdev_uinput_write_event(kbd_, EV_SYN, SYN_REPORT, 0);
    }

    void UinputProxy::mouse(int type, int code, int value)
    {
        std::lock_guard l(mu_);
        if (!mouse_) return;
        if (type == EV_REL && code != REL_X && code != REL_Y && code != REL_WHEEL && code != REL_HWHEEL &&
            code != REL_WHEEL_HI_RES && code != REL_HWHEEL_HI_RES) return;
        libevdev_uinput_write_event(mouse_, type, code, value);
    }
}
