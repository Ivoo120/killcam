// Shared helpers: time, text, log file and user settings.
#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

// Every timestamp in the program is "100 ns units of the performance counter".
// WASAPI reports audio positions in the same clock, which is what keeps audio and video together.
constexpr int64_t kSecond = 10'000'000;
int64_t now100();

std::string narrow(const std::wstring& s);
std::wstring widen(const std::string& s);
std::wstring lower(std::wstring s);

void logOpen(const std::wstring& path);
void logLine(const char* fmt, ...) __attribute__((format(gnu_printf, 1, 2)));
std::wstring logPath();

// One thing that can end up in a clip. The order of the list matters: what is higher wins, or is drawn on top.
struct Source {
    enum Kind { Auto, App, Screen, Image, Text, GameSound, AppSound, PcSound, Mic, KindCount };
    int id = 0;
    Kind kind = Auto;
    bool on = true;
    std::wstring name;       // what the user calls it
    std::wstring what;       // App and AppSound: path of the program. Screen: its Windows name. Image: file. Text: the words. Mic: device ("" = default)
    float volume = 1;        // sounds, 0 to 1.5
    float x = .04f, y = .05f, w = .18f, opacity = 1;  // Image and Text: place and width, as parts of the picture

    bool isSound() const { return kind >= GameSound; }
    bool isCapture() const { return kind <= Screen; }
    bool isLayer() const { return kind == Image || kind == Text; }
};
constexpr int kMaxSounds = 6;

struct Settings {
    int seconds = 30;       // 15, 30, 60, 120
    int height = 1080;      // 720, 1080, 1440
    int fps = 60;           // 60, 120
    bool beep = true;
    bool stretch = false;   // save 4:3 games as 16:9, the way a stretched monitor shows them
    bool hide = true;       // close the window when a game starts
    UINT key = VK_F8, mods = 0;
    bool firstRun = true;
    std::wstring window;    // where the window was left
    uint64_t lastVisit = 0; // clips newer than this are marked as new
    int blurFps = 60, blurAmount = 100;
    bool blurInterpolate = true;
    std::vector<Source> sources;
    std::vector<std::wstring> never;  // programs that are not games, whatever they look like (see exeKey)

    int bitrate() const;    // bits per second
    int newId() const;
    Source* find(int id);
    void load();
    void save() const;

private:
    void read(const std::wstring& file, const wchar_t* section);
    void defaults(bool game, bool voice, bool mic);
};

std::wstring dataFolder();   // %APPDATA%\Killcam
std::wstring clipsFolder();  // Videos\Killcam
std::wstring layerFile(int id);  // pixels of an image or a text, ready to be drawn on the video

// "C:\...\FiveM_b3258_GTAProcess.exe" -> "fivem_gtaprocess.exe". The same program always gives the same key.
std::wstring exeKey(const std::wstring& path);

// Windows 11 "efficiency": slower, cooler cores for work that can wait. Never for the recorder while it records.
void efficient(bool on);
