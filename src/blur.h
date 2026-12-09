// Blur: turns a clip into a smoother one by blending many in-between pictures into each frame, as f0e/blur does.
// It runs as a separate process (Killcam.exe --blur job.ini), so the window and the recorder never wait for it.
#pragma once
#include "common.h"

struct BlurJob {
    std::wstring file;          // the job itself, in %APPDATA%\Killcam\blur
    std::wstring in, out;       // out: written when it is done
    int fps = 60;               // of the result
    int amount = 100;           // percent of each result frame's time that is blended into it
    bool interpolate = true;    // invent the pictures in between, so the blur is a smooth streak and not copies
    bool replace = true;        // the result takes the place of the original, under its name
    double at = -1;             // only for a preview: the second to show
    std::wstring state;         // espera, trabajando, listo, error
    int progress = 0;           // 0 to 1000
    DWORD pid = 0;
    std::wstring error;
    uint64_t made = 0;

    bool load(const std::wstring& file);
    void save() const;
    void set(const wchar_t* key, const std::wstring& value) const;
};

std::wstring blurFolder();
std::wstring previewFile();                 // width, height, then the picture with blur and without it
std::vector<BlurJob> blurJobs();            // oldest first, without the preview
bool alive(const BlurJob& j);               // its process is still working on it
bool startBlur(const BlurJob& j, bool preview);
void nextBlur();                            // starts the oldest waiting job, unless one is already working
int runBlur(const std::wstring& file, bool preview);

constexpr UINT GM_BLUR = WM_APP + 22;       // to the window: a job moved on (wParam 1: the preview)
constexpr UINT RM_BLURDONE = WM_APP + 14;   // to the recorder, when no window is open (wParam 1: it worked)
