#include "airmouse.hpp"
#include "../render/logger.hpp"

#include <libevdev/libevdev.h>
#include <linux/input-event-codes.h>
#include <unistd.h>
#include <poll.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <linux/input.h>
#include <sys/inotify.h>
#include <time.h>
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <cerrno>
#include <vector>

namespace fs = std::filesystem;

namespace Foyer {

    Airmouse::Airmouse(Callback cb): cb_(std::move(cb)) {}

    Airmouse::~Airmouse()
    {
        stop();
    }

    void Airmouse::set_match(const std::string &s)
    {
        match_ = s;
    }

    std::string Airmouse::device_name() const
    {
        std::lock_guard l(name_mu_);
        return devname_;
    }

    int Airmouse::step(int code, uint64_t now, std::map<int, std::pair<bool, uint64_t>> &held)
    {
        auto &h = held[code];
        int out;
        if (h.first) {
            h.first = false;          // release report (or a mirrored press)
            out = -1;
        } else if (now - h.second > DEDUP_US) {
            h.first = true;           // a genuinely new press
            out = 1;
        } else {
            out = 0;                  // mirror of the press we just handled
        }
        h.second = now;
        return out;
    }

    void Airmouse::sweep(std::map<int, std::pair<bool, uint64_t>> &held, uint64_t now, uint64_t ms,
                         std::vector<int> *released)
    {
        for (auto &kv : held)
            if (kv.second.first && now - kv.second.second > ms) {
                kv.second.first = false;
                if (released) released->push_back(kv.first);
            }
    }

    static std::string to_lower(std::string s)
    {
        for (char &c : s) c = (char) std::tolower((unsigned char) c);
        return s;
    }

    static std::string read_sysfs_file(const fs::path &p)
    {
        std::ifstream in(p);
        std::string s((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        return s;
    }

    // Walk up from the event node's device until a USB device (with a
    // `product` file) is found; return "manufacturer product".
    bool Airmouse::sysfs_usb_name(const std::string &node, std::string &out)
    {
        fs::path p = fs::weakly_canonical(fs::path("/sys/class/input") / node / "device");
        for (int i = 0; i < 12 && !p.empty(); i++) {
            if (fs::is_regular_file(p / "product")) {
                std::string m = read_sysfs_file(p / "manufacturer");
                std::string pr = read_sysfs_file(p / "product");
                out = (m + " " + pr);
                while (out.find("  ") != std::string::npos) out.replace(out.find("  "), 1, "");
                return !out.empty();
            }
            if (p == "/sys" || p == "/") return false;
            p = p.parent_path();
        }
        return false;
    }

    bool Airmouse::matches(const std::string &node, const std::string &match, std::string *name)
    {
        if (match.empty()) return false;
        std::string usb;
        if (sysfs_usb_name(node, usb)) {
            if (name) *name = usb;
            if (to_lower(usb).find(to_lower(match)) != std::string::npos) return true;
        }
        // Fallback: evdev name (some devices report one)
        fs::path np = fs::path("/sys/class/input") / node / "device" / "name";
        std::string evname = read_sysfs_file(np);
        if (name && usb.empty()) *name = evname;
        return !evname.empty() && to_lower(evname).find(to_lower(match)) != std::string::npos;
    }

    void Airmouse::start()
    {
        if (running_) return;
        running_ = true;
        thread_ = std::thread(&Airmouse::thread_loop, this);
    }

    void Airmouse::stop()
    {
        running_ = false;
        if (thread_.joinable())
            thread_.join();
    }

    void Airmouse::set_grab(bool buttons, bool system, bool pointer)
    {
        grab_buttons_ = buttons;
        grab_system_ = system;
        grab_pointer_ = pointer;
    }

    static bool test_bit(const unsigned long *bits, int b)
    {
        const int w = 8 * sizeof(long);
        return bits[b / w] & (1ul << (b % w));
    }

    // The type of ioctl()'s request parameter: unsigned long in glibc, int in
    // musl. A request number has 32 bits, and one that reads from the device
    // has the top one set (_IOC_READ: EVIOCGBIT), so it does not fit in an
    // int. Passed as it is, the constant overflows on musl; GCC says so under
    // -Wpedantic, which is an error in the CI build (FOYER_WERROR). The cast
    // at the two calls says that the conversion is meant; the 32 bits stay
    // the same.
    template <typename Req> Req ioctl_request(int (*)(int, Req, ...));   // declared only, for decltype
    using ioctl_req_t = decltype(ioctl_request(ioctl));

    // A node whose only keys are KEY_POWER / KEY_SLEEP / KEY_WAKEUP (the HID
    // System Control collection). Grabbing it keeps acpid/logind from acting
    // on the remote's Power button.
    static bool is_system_node(int fd)
    {
        unsigned long keys[(KEY_MAX + 8 * sizeof(long)) / (8 * sizeof(long))] = {};
        if (ioctl(fd, (ioctl_req_t) EVIOCGBIT(EV_KEY, sizeof keys), keys) < 0) return false;
        bool any = false;
        for (int k = 1; k <= KEY_MAX; k++) {
            if (!test_bit(keys, k)) continue;
            if (k != KEY_POWER && k != KEY_SLEEP && k != KEY_WAKEUP) return false;
            any = true;
        }
        return any;
    }

    // Pointer nodes (REL_X) are never grabbed: motion goes to the compositor.
    static bool is_pointer_node(int fd)
    {
        unsigned long rel[(REL_MAX + 8 * sizeof(long)) / (8 * sizeof(long))] = {};
        if (ioctl(fd, (ioctl_req_t) EVIOCGBIT(EV_REL, sizeof rel), rel) < 0) return false;
        return test_bit(rel, REL_X);
    }

    void Airmouse::thread_loop()
    {
        struct Node {
            std::string name;
            bool pointer = false, system = false, grabbed = false, grab_warned = false;
            bool moved = false;  // REL forwarded since the last SYN
            int msc = -1;        // MSC_SCAN code of the report being assembled
            int key = -1;        // EV_KEY value (0/1/2) in that report, -1 = none
        };
        int epfd = epoll_create1(EPOLL_CLOEXEC);
        std::map<int, Node> nodes;                       // fd -> node
        std::map<int, std::pair<bool, uint64_t>> held;   // msc-only code -> (pressed, t)
        std::map<int, std::pair<bool, uint64_t>> kheld;  // key-backed code -> (pressed, t)
        std::map<int, uint64_t> next_rep;                // key-backed code -> next repeat (0 = arm)
        bool grab_b = false, grab_s = false, grab_p = false;
        auto want_for = [&](const Node &nd) { return nd.system ? grab_s : nd.pointer ? grab_p : grab_b; };
        auto now_us = []() -> uint64_t {
            struct timespec ts{};
            clock_gettime(CLOCK_MONOTONIC, &ts);
            return (uint64_t) ts.tv_sec * 1000000ull + ts.tv_nsec / 1000ull;
        };
        auto apply_grab = [&](int fd, Node &nd, bool on) {
            if (nd.grabbed == on) return;
            if (ioctl(fd, EVIOCGRAB, on ? 1 : 0) == 0) { nd.grabbed = on; nd.grab_warned = false; }
            else if (on && !nd.grab_warned) {
                nd.grab_warned = true;
                Foyer::logger::warn("airmouse: cannot grab {} yet: {}", nd.name, strerror(errno));
            }
        };
        auto update_conn = [&] {
            connected_ = !nodes.empty();
            if (nodes.empty()) { std::lock_guard l(name_mu_); devname_.clear(); }
        };
        auto remove_fd = [&](int fd) {
            epoll_ctl(epfd, EPOLL_CTL_DEL, fd, nullptr);
            close(fd);
            nodes.erase(fd);
            update_conn();
        };
        auto add = [&](const std::string &name) {
            if (name.rfind("event", 0) != 0) return;
            for (auto &kv : nodes) if (kv.second.name == name) return;
            std::string path = "/dev/input/" + name;
            int fd = -1;
            for (int i = 0; i < 20 && fd < 0; i++) {
                fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
                if (fd < 0) usleep(50000);
            }
            if (fd < 0) return;
            std::string n;
            if (!matches(name, match_, &n)) {
                close(fd);
                return;
            }
            struct epoll_event ev{};
            ev.events = EPOLLIN;
            ev.data.fd = fd;
            if (epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev) != 0) { close(fd); return; }
            Node nd;
            nd.name = name;
            nd.pointer = is_pointer_node(fd);
            nd.system = is_system_node(fd);
            auto &ref = nodes[fd] = nd;
            apply_grab(fd, ref, want_for(ref));
            {
                std::lock_guard l(name_mu_);
                devname_ = n;
            }
            connected_ = true;
            Foyer::logger::info("airmouse: matched {} ({}{})", name, n,
                                ref.pointer ? ", pointer" : ref.system ? ", system" : "");
        };
        auto drop = [&](const std::string &name) {
            for (auto &kv : nodes)
                if (kv.second.name == name) { remove_fd(kv.first); return; }
        };
        if (DIR *dir = opendir("/dev/input")) {
            while (struct dirent *ent = readdir(dir)) add(ent->d_name);
            closedir(dir);
        }
        int ino = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (ino >= 0) {
            inotify_add_watch(ino, "/dev/input", IN_CREATE | IN_DELETE);
            struct epoll_event ev{};
            ev.events = EPOLLIN;
            ev.data.fd = ino;
            epoll_ctl(epfd, EPOLL_CTL_ADD, ino, &ev);
        }
        if (nodes.empty())
            Foyer::logger::info("airmouse: no matching device (match '{}')", match_);

        // One finished input report: an MSC_SCAN usage, usually followed by
        // the kernel's EV_KEY translation whose value gives the real edge.
        auto report = [&](Node &nd, uint64_t now) {
            int code = nd.msc, key = nd.key;
            nd.msc = nd.key = -1;
            if (code < 0 || !cb_) return;
            if (key < 0) {                        // usage the kernel doesn't map
                int edge = step(code, now, held);
                if (edge != 0) cb_(code, edge > 0 ? Press : Release);
                return;
            }
            auto &h = kheld[code];
            if (key == 1) {
                if (h.first && now - h.second < DEDUP_US) return;   // mirrored node
                h = {true, now};
                next_rep[code] = 0;
                cb_(code, Press);
            } else if (key == 0) {
                if (!h.first) return;
                h = {false, now};
                cb_(code, Release);
            }
        };

        struct epoll_event events[16];
        uint64_t last_sweep = 0, last_retry = 0;
        std::map<int, uint64_t> key_last;   // plain EV_KEY press dedup (per code)
        while (running_) {
            if (grab_buttons_.load() != grab_b || grab_system_.load() != grab_s || grab_pointer_.load() != grab_p) {
                grab_b = grab_buttons_.load();
                grab_s = grab_system_.load();
                grab_p = grab_pointer_.load();
                for (auto &[fd, nd] : nodes) apply_grab(fd, nd, want_for(nd));
                Foyer::logger::info("airmouse: grab buttons={} system={} pointer={}", grab_b, grab_s, grab_p);
            }
            if (now_us() - last_retry > 250000) {
                // A grab can fail with EBUSY while the other Foyer instance
                // (launcher <-> quick-panel overlay) still holds the node.
                last_retry = now_us();
                for (auto &[fd, nd] : nodes) if (want_for(nd) != nd.grabbed) apply_grab(fd, nd, want_for(nd));
            }
            bool any_held = false;
            for (auto &kv : kheld) any_held |= kv.second.first;
            int n = epoll_wait(epfd, events, 16, any_held ? 20 : 100);
            uint64_t now = now_us();
            // Synthesised autorepeat for held key-backed buttons (the consumer
            // node has no EV_REP); App only honours it for the D-pad actions.
            for (auto &[c, h] : kheld) {
                if (!h.first) continue;
                auto &t = next_rep[c];
                if (t == 0) t = now + REPEAT_DELAY_US;
                if (now >= t) { t = now + REPEAT_RATE_US; if (cb_) cb_(c, Repeat); }
            }
            if (now - last_sweep > 1000) {
                last_sweep = now;
                std::vector<int> rel;
                sweep(held, now, 500000, &rel);   // MSC-only codes: release a stuck press after 500 ms
                for (int code : rel) if (cb_) cb_(code, Release);
            }
            for (int i = 0; i < n; i++) {
                int fd = events[i].data.fd;
                if (fd == ino) {
                    alignas(struct inotify_event) char buf[4096];
                    ssize_t len;
                    while ((len = read(ino, buf, sizeof buf)) > 0) {
                        for (char *p = buf; p < buf + len;) {
                            auto *ie = (struct inotify_event*) p;
                            std::string name = ie->len ? ie->name : "";
                            if (ie->mask & IN_CREATE) add(name);
                            else if (ie->mask & IN_DELETE) drop(name);
                            p += sizeof(struct inotify_event) + ie->len;
                        }
                    }
                    continue;
                }
                auto it = nodes.find(fd);
                if (it == nodes.end()) continue;
                Node &nd = it->second;
                input_event e;
                ssize_t r;
                while ((r = read(fd, &e, sizeof(e))) == sizeof(e)) {
                    if (e.type == EV_MSC && e.code == MSC_SCAN) {
                        if (nd.msc >= 0) report(nd, now);   // two usages in one report
                        nd.msc = e.value;
                    }
                    else if (e.type == EV_KEY && e.code != 0) {
                        if (nd.msc >= 0) { nd.key = e.value; continue; }
                        // A key with no MSC_SCAN: kernel autorepeat (ignored, we
                        // repeat ourselves below) or an air mouse that sends
                        // real keys only (report press edges, deduped).
                        if (e.value == 1) {
                            uint64_t &last = key_last[e.code];
                            if (now - last > DEDUP_US) { last = now; if (cb_) cb_(e.code, Press); }
                        }
                    }
                    else if (e.type == EV_SYN && e.code == SYN_REPORT) {
                        report(nd, now);
                        if (nd.pointer && nd.moved) {
                            nd.moved = false;
                            if (motion_cb_ && forward_motion_) motion_cb_(EV_SYN, SYN_REPORT, 0);
                        }
                    }
                    else if (e.type == EV_REL && nd.pointer) {
                        // Grabbed pointer node: motion/wheel only reach the
                        // compositor through Foyer's virtual pointer.
                        if (motion_cb_ && forward_motion_) { motion_cb_(EV_REL, e.code, e.value); nd.moved = true; }
                    }
                }
                if (r < 0 && errno == ENODEV) remove_fd(fd);
            }
        }
        for (auto &[fd, nd] : nodes) {
            if (nd.grabbed) ioctl(fd, EVIOCGRAB, 0);
            close(fd);
        }
        if (ino >= 0) close(ino);
        close(epfd);
    }
}
