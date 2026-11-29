#pragma once

#include <cctype>
#include <cstdint>
#include <cstddef>
#include <string>

namespace Foyer {
    // Semantic input actions. All input sources (keyboard, gamepad, evdev,
    // CEC) are mapped to these before reaching screens. Text input is handled
    // separately via SDL text events.
    enum class Action {
        None,
        Up, Down, Left, Right,
        Accept, Back, Home, Menu,
        VolUp, VolDown, Mute,
        Power,     // power options (sleep / restart / shut down)
    };


    inline const char* action_name(Action a)
    {
        switch (a) {
            case Action::Up: return "Up";
            case Action::Down: return "Down";
            case Action::Left: return "Left";
            case Action::Right: return "Right";
            case Action::Accept: return "Accept";
            case Action::Back: return "Back";
            case Action::Home: return "Home";
            case Action::Menu: return "Menu";
            case Action::VolUp: return "VolUp";
            case Action::VolDown: return "VolDown";
            case Action::Mute: return "Mute";
            case Action::Power: return "Power";
            default: return "None";
        }
    }

    // Parse an action name (case-insensitive). "" or "None" -> Action::None.
    inline Action parse_action(const std::string &s)
    {
        // lowered names, matched against a lowered input
        static const std::pair<const char*, Action> table[] = {
            {"none", Action::None}, {"up", Action::Up}, {"down", Action::Down},
            {"left", Action::Left}, {"right", Action::Right},
            {"accept", Action::Accept}, {"back", Action::Back},
            {"home", Action::Home}, {"menu", Action::Menu},
            {"volup", Action::VolUp}, {"voldown", Action::VolDown}, {"mute", Action::Mute},
            {"power", Action::Power},
        };
        std::string l = s;
        for (char &c : l) c = (char) std::tolower((unsigned char) c);
        for (auto &[n, a] : table)
            if (l == n) return a;
        return Action::None;
    }

    // Actions assignable in the air mouse remap, in cycle order.
    inline const Action* remap_actions(size_t &count)
    {
        static const Action list[] = {
            Action::None, Action::Up, Action::Down, Action::Left, Action::Right,
            Action::Accept, Action::Back, Action::Home, Action::Menu,
            Action::VolUp, Action::VolDown, Action::Mute, Action::Power,
        };
        count = std::size(list);
        return list;
    }

    // Air mouse defaults, from a full XING WEI 2.4G (4842:0001) capture.
    // Every button arrives as MSC_SCAN HID usage (page<<16 | usage) plus the
    // kernel's EV_KEY translation (in brackets):
    //   0x0C0042..45 Menu Up/Down/Left/Right  D-pad   [KEY_UP/DOWN/LEFT/RIGHT]
    //   0x0C0041     Menu Pick                Select  [KEY_SELECT]
    //   0x090001     Button 1                 OK      [BTN_LEFT, pointer node]
    //   0x0C0224     AC Back                  Back    [KEY_BACK]
    //   0x07002A     Keyboard Backspace       Backspace [KEY_BACKSPACE]
    //   0x0C0223     AC Home                  Home    [KEY_HOMEPAGE]
    //   0x070065     Keyboard Application     Menu    [KEY_COMPOSE]
    //   0x0C00CF     Voice Command            Mic     [KEY_VOICECOMMAND]
    //   0x0C00E2/E9/EA Mute / Vol up / Vol down       [KEY_MUTE/VOLUMEUP/DOWN]
    //   0x010081     System Power Down        Power   [KEY_POWER, system node]
    inline std::string airmouse_default_label(int code)
    {
        switch (code) {
            case 0x0C0042: return "Up";
            case 0x0C0043: return "Down";
            case 0x0C0044: return "Left";
            case 0x0C0045: return "Right";
            case 0x0C0041: return "Select";
            case 0x090001: return "OK";
            case 0x0C0224: return "Back";
            case 0x07002A: return "Backspace";
            case 0x0C0223: return "Home";
            case 0x070065: return "Menu";
            case 0x0C00CF: return "Mic";
            case 0x0C00E2: return "Mute";
            case 0x0C00E9: return "Vol up";
            case 0x0C00EA: return "Vol down";
            case 0x010081: return "Power";
            default: return "Button";
        }
    }

    // Default action for an air mouse code ("None" = unassigned by default).
    inline std::string airmouse_default_action(int code)
    {
        switch (code) {
            case 0x0C0042: return "Up";
            case 0x0C0043: return "Down";
            case 0x0C0044: return "Left";
            case 0x0C0045: return "Right";
            case 0x0C0041: return "Accept";
            case 0x090001: return "Accept";
            case 0x0C0224: return "Back";
            case 0x07002A: return "Back";     // also erases in text fields
            case 0x0C0223: return "Home";
            case 0x070065: return "Menu";
            case 0x0C00E2: return "Mute";
            case 0x0C00E9: return "VolUp";
            case 0x0C00EA: return "VolDown";
            case 0x010081: return "Power";
            default: return "None";           // Mic, unknown
        }
    }
}
