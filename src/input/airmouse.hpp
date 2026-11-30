#pragma once

#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <atomic>
#include <cstdint>
#include <vector>

namespace Foyer {
    // Reads 2.4G "air mouse" USB composite devices straight from /dev/input.
    //
    // Every button arrives as an EV_MSC MSC_SCAN HID usage (page<<16 | usage)
    // in its own report, normally followed by the kernel's EV_KEY translation
    // (whose value 1/0/2 gives press/release/repeat). The remap table
    // (Settings → Air mouse) is keyed by the usage, so a button is mappable
    // even when the kernel has no key for it. Usages without an EV_KEY fall
    // back to MSC pairing (step()). Pointer motion (REL_X/REL_Y) is left to
    // the compositor/SDL.
    //
    // Device match: case-insensitive substring against the USB
    // product/manufacturer strings of the device owning an event node
    // (default "XING WEI"), falling back to the evdev name.
    class Airmouse {
    public:
        enum Edge { Release = 0, Press = 1, Repeat = 2 };
        using Callback = std::function<void(int code, int edge)>;

        explicit Airmouse(Callback cb);
        ~Airmouse();

        void start();
        void stop();
        void set_match(const std::string &s);
        // Exclusively grab nodes (EVIOCGRAB) so their keys reach only us, not
        // the compositor/SDL/other evdev readers. `buttons` = keyboard and
        // consumer nodes, `system` = the Power/Sleep node (keeps acpid from
        // powering off). Pointer nodes are never grabbed. Applied
        // asynchronously by the reader thread.
        // `pointer` = the mouse node (motion, wheel, and the OK button, which is
        // BTN_LEFT). Grab it only when motion is re-sent through set_motion().
        void set_grab(bool buttons, bool system, bool pointer = false);
        // Raw EV_REL/EV_SYN from the pointer node, called on the reader
        // thread while forwarding is on. Set before start().
        using MotionCallback = std::function<void(int type, int code, int value)>;
        void set_motion(MotionCallback cb) { motion_cb_ = std::move(cb); }
        void set_forward_motion(bool on) { forward_motion_ = on; }

        bool connected() const { return connected_.load(); }
        std::string device_name() const;

        // MSC pairing: a physical press emits the same code twice (press
        // report, release report), and composite air mice mirror the same
        // code onto several HID input nodes (consumer / system / kbd / mouse
        // all advertise MSC_SCAN). step() turns the raw report stream into
        // press/release edges: the first report after DEDUP_US is a press,
        // the next is a release, and reports within DEDUP_US of the previous
        // one are mirrors of the same physical press and are ignored.
        // Returns +1 press edge, -1 release edge, 0 ignored mirror.
        static const uint64_t DEDUP_US = 100000;   // 100 ms
        static const uint64_t REPEAT_DELAY_US = 400000;
        static const uint64_t REPEAT_RATE_US = 80000;
        static int step(int code, uint64_t now, std::map<int, std::pair<bool, uint64_t>> &held);
        // Auto-release a code held for more than `window_us` (lost release).
        static void sweep(std::map<int, std::pair<bool, uint64_t>> &held, uint64_t now, uint64_t window_us,
                          std::vector<int> *released);

        // True if the event node belongs to a matching air mouse; fills name.
        static bool matches(const std::string &node, const std::string &match, std::string *name);

    private:
        void thread_loop();
        // USB product/manufacturer of the device owning an event node.
        static bool sysfs_usb_name(const std::string &node, std::string &out);

        Callback cb_;
        std::thread thread_;
        std::atomic<bool> running_{false};
        std::atomic<bool> connected_{false};
        std::atomic<bool> grab_buttons_{false}, grab_system_{false}, grab_pointer_{false};
        std::atomic<bool> forward_motion_{false};
        MotionCallback motion_cb_;
        std::string match_ = "XING WEI";
        mutable std::mutex name_mu_;
        std::string devname_;    // guarded by name_mu_
    };
}
