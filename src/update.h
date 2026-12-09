// Updates come from the releases of the project on GitHub: the newest one with a Killcam.exe attached.
// Nothing else is sent or received. Turned off in Configuración, it never connects.
#pragma once
#include "common.h"

#include <atomic>

constexpr const wchar_t* kUpdateRepo = L"Ivoo120/killcam";

struct Release {
    bool ok = false;           // GitHub answered
    std::wstring version;      // "0.7.1", without the v
    std::wstring url;          // of Killcam.exe
    std::string error;
};

Release latestRelease();
bool isNewer(const std::wstring& version, const std::wstring& than);  // "0.10.0" is newer than "0.9.2"
// Downloads, checks it is a Windows program, puts it in place of this one and starts it. The new one closes this one.
std::string installUpdate(const Release& r, std::atomic<float>* progress);
void cleanOldVersion();  // removes Killcam.exe.old, left by the last update
