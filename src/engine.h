#pragma once
#ifndef UNICODE
#define UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <set>
#include <string>
#include <vector>
#include "pan.h"

struct Settings {
    bool enabled = true;
    int strength = 80;       // %
    int sway = 0;            // %, movement within a screen
    int glide = 120;         // ms
    bool spatial = true;     // timing and tone cues, not just volume
    bool stick = true;       // multi-window apps: stay with the window that started the sound
    std::wstring center;     // display device name; empty = primary
    std::set<std::wstring> excluded;  // lower-case exe names
};

struct Screen { Box box; bool primary; std::wstring device; };

struct AppView {
    std::wstring exe, name;
    double pan = 0, height = 0;
    bool spatial = false;    // being played back in 3D right now
    bool playing = false, excluded = false, placed = false;
    Box window;
};

struct Snapshot {
    std::vector<Screen> screens;
    int center = 0;
    std::vector<AppView> apps;
    bool conflict = false;   // another window-panning app is running
    bool audioError = false;
};

namespace engine {
void start(const Settings&);
void stop();                 // restores every app's balance
void restoreAfterCrash();    // un-mutes apps if ScreenPan was killed
void update(const Settings&);
Snapshot snapshot();
std::vector<Screen> readScreens();
int centerIndex(const std::vector<Screen>&, const std::wstring& device);
}
