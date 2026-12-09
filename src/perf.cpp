#include "perf.h"

#include <pdh.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <set>

struct UsageMeter::Impl {
    std::map<DWORD, uint64_t> busy;  // processor time per process at the last sample
    int64_t at = 0;
    PDH_HQUERY query = nullptr;
    PDH_HCOUNTER engines = nullptr;
    bool gpuReady = false;
};

UsageMeter::UsageMeter() : p_(std::make_unique<Impl>()) {
    // Per-process use of the graphics card is a Windows 10 counter. Without it the row just shows a dash.
    if (PdhOpenQueryW(nullptr, 0, &p_->query) == ERROR_SUCCESS)
        if (PdhAddEnglishCounterW(p_->query, L"\\GPU Engine(*)\\Utilization Percentage", 0, &p_->engines) != ERROR_SUCCESS) {
            PdhCloseQuery(p_->query);
            p_->query = nullptr;
        }
}

UsageMeter::~UsageMeter() {
    if (p_->query) PdhCloseQuery(p_->query);
}

static uint64_t ticks(const FILETIME& f) { return (uint64_t)f.dwHighDateTime << 32 | f.dwLowDateTime; }

Usage UsageMeter::sample() {
    Usage u;
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring name = lower(self);
    name = name.substr(name.find_last_of(L'\\') + 1);

    std::set<DWORD> pids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W e{};
        e.dwSize = sizeof e;
        for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e))
            if (lower(e.szExeFile) == name) pids.insert(e.th32ProcessID);
        CloseHandle(snap);
    }
    int64_t now = now100();
    double wall = p_->at ? (now - p_->at) / 1e7 : 0;
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    std::map<DWORD, uint64_t> busy;
    double used = 0;
    for (DWORD pid : pids) {
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!h) continue;
        FILETIME c, x, k, us;
        if (GetProcessTimes(h, &c, &x, &k, &us)) {
            uint64_t t = ticks(k) + ticks(us);
            busy[pid] = t;
            auto old = p_->busy.find(pid);
            if (old != p_->busy.end() && t >= old->second) used += (t - old->second) / 1e7;
            else if (wall > 0) used += 0;  // started since the last look: counted from the next one
        }
        PROCESS_MEMORY_COUNTERS_EX m{};
        if (GetProcessMemoryInfo(h, (PROCESS_MEMORY_COUNTERS*)&m, sizeof m)) u.ram += m.PrivateUsage ? m.PrivateUsage : m.WorkingSetSize;
        CloseHandle(h);
        u.processes++;
    }
    if (wall > 0) u.cpu = std::min(100.0, used / wall / std::max<DWORD>(1, si.dwNumberOfProcessors) * 100);
    p_->busy = busy;
    p_->at = now;

    if (p_->query && PdhCollectQueryData(p_->query) == ERROR_SUCCESS) {
        if (p_->gpuReady) {
            DWORD bytes = 0, count = 0;
            PdhGetFormattedCounterArrayW(p_->engines, PDH_FMT_DOUBLE, &bytes, &count, nullptr);
            std::vector<BYTE> buf(bytes + 16);
            auto* items = (PDH_FMT_COUNTERVALUE_ITEM_W*)buf.data();
            if (bytes && PdhGetFormattedCounterArrayW(p_->engines, PDH_FMT_DOUBLE, &bytes, &count, items) == ERROR_SUCCESS) {
                std::map<std::wstring, double> byEngine;  // "3D", "VideoEncode"... added up over our processes
                for (DWORD i = 0; i < count; i++) {
                    std::wstring n = items[i].szName ? items[i].szName : L"";  // pid_1234_luid_..._engtype_3D
                    if (n.compare(0, 4, L"pid_")) continue;
                    DWORD pid = wcstoul(n.c_str() + 4, nullptr, 10);
                    size_t e = n.find(L"engtype_");
                    if (!pids.count(pid) || e == std::wstring::npos || items[i].FmtValue.CStatus != ERROR_SUCCESS) continue;
                    byEngine[n.substr(e + 8)] += items[i].FmtValue.doubleValue;
                }
                u.gpu = 0;
                for (auto& [k, v] : byEngine) u.gpu = std::max(u.gpu, v);
                u.gpu = std::min(100.0, u.gpu);
                u.encode = std::min(100.0, byEngine.count(L"VideoEncode") ? byEngine[L"VideoEncode"] : 0.0);
            }
        }
        p_->gpuReady = true;
    }
    return u;
}
