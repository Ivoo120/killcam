// Finds programs and decides which ones are games. It only asks Windows for names and sizes; it never opens or touches a game.
#pragma once
#include "library.h"

struct AppInfo {
    HWND window = nullptr;
    DWORD pid = 0;
    std::wstring exe;    // see exeKey
    std::wstring path;
    std::wstring title;  // only in openWindows
};

std::wstring processPath(DWORD pid);
std::wstring programName(const std::wstring& path);  // "Counter-Strike 2" for cs2.exe, the maker's own name for the rest

AppInfo foregroundApp();
std::vector<AppInfo> openWindows();                  // the ones a person would call "open", front to back, without ours
bool isGame(const AppInfo& a, const Settings& s);

// True when nothing else is in front of the window, so recording its part of the screen records only it.
bool inView(HWND w, DWORD pid);
