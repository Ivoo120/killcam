#include "live.h"

static const wchar_t kName[] = L"Local\\KillcamLive";

Live* createLive() {
    HANDLE h = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Live), kName);
    auto* l = h ? (Live*)MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Live)) : nullptr;  // the handle stays open as long as the recorder lives
    if (l) l->version = kLiveVersion;
    return l;
}

Live* openLive() {
    HANDLE h = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, kName);
    if (!h) return nullptr;
    auto* l = (Live*)MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Live));
    CloseHandle(h);
    if (l && l->version != kLiveVersion) {
        UnmapViewOfFile(l);
        return nullptr;
    }
    return l;
}

void closeLive(Live* l) {
    if (l) UnmapViewOfFile(l);
}
