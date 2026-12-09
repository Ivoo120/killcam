#include "library.h"

#include <shlobj.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstring>

std::wstring safeFileName(std::wstring s) {
    std::wstring o;
    for (wchar_t c : s)
        if (c >= 32 && !wcschr(L"<>:\"/\\|?*", c) && c != 0x2122 && c != 0xAE && c != 0xA9) o += c;
    while (!o.empty() && (o.back() == L'.' || o.back() == L' ')) o.pop_back();
    while (!o.empty() && o.front() == L' ') o.erase(o.begin());
    if (o.size() > 60) o.resize(60);
    return o.empty() ? L"Juego" : o;
}

static uint64_t num(const FILETIME& f) { return (uint64_t)f.dwHighDateTime << 32 | f.dwLowDateTime; }

std::wstring clipTitle(const std::wstring& game, const std::wstring& stem, SYSTEMTIME* when) {
    if (stem.size() < game.size() + 20 || stem.compare(0, game.size(), game) || stem[game.size()] != L' ') return stem;
    int y, mo, d, h, mi, s, used = 0;
    const wchar_t* p = stem.c_str() + game.size() + 1;
    if (swscanf(p, L"%4d-%2d-%2d %2d.%2d.%2d%n", &y, &mo, &d, &h, &mi, &s, &used) != 6 || used != 19) return stem;
    if (mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59) return stem;
    if (when) {
        *when = {};
        when->wYear = (WORD)y;
        when->wMonth = (WORD)mo;
        when->wDay = (WORD)d;
        when->wHour = (WORD)h;
        when->wMinute = (WORD)mi;
        when->wSecond = (WORD)s;
    }
    wchar_t t[40];
    swprintf(t, 40, L"Clip de las %d:%02d", h, mi);
    return t + std::wstring(p + used);
}

std::vector<ClipFile> scanClips(const std::wstring& root) {
    std::vector<ClipFile> out;
    auto folder = [&](const std::wstring& dir, const std::wstring& game) {
        WIN32_FIND_DATAW f;
        HANDLE h = FindFirstFileExW((dir + L"\\*.mp4").c_str(), FindExInfoBasic, &f, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            if (f.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN)) continue;
            std::wstring name = f.cFileName;
            if (name.size() < 5 || lower(name.substr(name.size() - 4)) != L".mp4") continue;
            ClipFile c;
            c.path = dir + L"\\" + name;
            c.game = game;
            c.bytes = (uint64_t)f.nFileSizeHigh << 32 | f.nFileSizeLow;
            c.written = num(f.ftLastWriteTime);
            SYSTEMTIME utc;
            FileTimeToSystemTime(&f.ftLastWriteTime, &utc);
            SystemTimeToTzSpecificLocalTime(nullptr, &utc, &c.when);
            c.title = clipTitle(game, name.substr(0, name.size() - 4), &c.when);
            FILETIME local;
            if (SystemTimeToFileTime(&c.when, &local)) c.stamp = num(local);
            out.push_back(std::move(c));
        } while (FindNextFileW(h, &f));
        FindClose(h);
    };
    folder(root, L"Otros");
    WIN32_FIND_DATAW d;
    HANDLE h = FindFirstFileW((root + L"\\*").c_str(), &d);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if ((d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && d.cFileName[0] != L'.' && !(d.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN)) folder(root + L"\\" + d.cFileName, d.cFileName);
        } while (FindNextFileW(h, &d));
        FindClose(h);
    }
    std::sort(out.begin(), out.end(), [](auto& a, auto& b) { return a.stamp != b.stamp ? a.stamp > b.stamp : a.path > b.path; });
    return out;
}

std::wstring dayName(const SYSTEMTIME& t) {
    SYSTEMTIME now, a = t;
    GetLocalTime(&now);
    a.wHour = a.wMinute = a.wSecond = a.wMilliseconds = 0;
    now.wHour = now.wMinute = now.wSecond = now.wMilliseconds = 0;
    FILETIME x, y;
    if (!SystemTimeToFileTime(&a, &x) || !SystemTimeToFileTime(&now, &y)) return L"";
    int64_t days = ((int64_t)num(y) - (int64_t)num(x)) / (86400 * kSecond);
    if (days == 0) return L"Hoy";
    if (days == 1) return L"Ayer";
    FileTimeToSystemTime(&x, &a);  // fills in the day of the week
    static const wchar_t* week[] = {L"Domingo", L"Lunes", L"Martes", L"Miércoles", L"Jueves", L"Viernes", L"Sábado"};
    static const wchar_t* month[] = {L"enero", L"febrero", L"marzo", L"abril", L"mayo", L"junio", L"julio", L"agosto", L"septiembre", L"octubre", L"noviembre", L"diciembre"};
    std::wstring s = std::wstring(week[a.wDayOfWeek]) + L" " + std::to_wstring(a.wDay) + L" de " + month[a.wMonth - 1];
    return a.wYear == now.wYear ? s : s + L" de " + std::to_wstring(a.wYear);
}

std::wstring decimal(double v, int digits) {
    wchar_t b[40];
    swprintf(b, 40, L"%.*f", digits, v);
    for (wchar_t* p = b; *p; p++) if (*p == L'.') *p = L',';
    return b;
}

std::wstring sizeText(uint64_t bytes) {
    double mb = bytes / 1e6;
    if (mb >= 1000) return decimal(mb / 1000, 1) + L" GB";
    return (mb < 10 ? decimal(mb, 1) : decimal(mb, 0)) + L" MB";
}

std::wstring lengthText(double s) {
    int n = (int)std::lround(s);
    wchar_t b[24];
    swprintf(b, 24, L"%d:%02d", n / 60, n % 60);
    return b;
}

std::wstring freePath(const std::wstring& wanted) {
    if (GetFileAttributesW(wanted.c_str()) == INVALID_FILE_ATTRIBUTES) return wanted;
    std::wstring stem = wanted.substr(0, wanted.size() - 4), p;
    for (int i = 2; i < 1000; i++) {
        p = stem + L" (" + std::to_wstring(i) + L").mp4";
        if (GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) break;
    }
    return p;
}

bool moveToBin(const std::wstring& path) {
    std::wstring two = path + L'\0';
    SHFILEOPSTRUCTW o{};
    o.wFunc = FO_DELETE;
    o.pFrom = two.c_str();
    o.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
    int r = SHFileOperationW(&o);
    if (r || o.fAnyOperationsAborted) logLine("could not move to the bin (%d): %s", r, narrow(path).c_str());
    return !r && !o.fAnyOperationsAborted;
}

bool deleteForGood(const std::wstring& path) {
    for (int k = 0; k < 12; k++) {
        if (DeleteFileW(path.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND) return true;
        Sleep(80);
    }
    logLine("could not delete (%lu), trying the bin: %s", GetLastError(), narrow(path).c_str());
    return moveToBin(path);
}

bool copyFileToClipboard(HWND owner, const std::wstring& path) { return copyFilesToClipboard(owner, {path}); }

bool copyFilesToClipboard(HWND owner, const std::vector<std::wstring>& paths) {
    std::wstring all;
    for (auto& p : paths) all += p + L'\0';  // each name ends in a zero, and the list in one more
    size_t bytes = sizeof(DROPFILES) + (all.size() + 1) * sizeof(wchar_t);
    HGLOBAL g = GlobalAlloc(GHND, bytes);
    if (!g) return false;
    auto* d = (DROPFILES*)GlobalLock(g);
    d->pFiles = sizeof(DROPFILES);
    d->fWide = TRUE;
    memcpy((BYTE*)d + sizeof(DROPFILES), all.c_str(), all.size() * sizeof(wchar_t));
    GlobalUnlock(g);
    if (!OpenClipboard(owner)) {
        GlobalFree(g);
        return false;
    }
    EmptyClipboard();
    bool ok = SetClipboardData(CF_HDROP, g) != nullptr;
    CloseClipboard();
    if (!ok) GlobalFree(g);
    return ok;
}

void copyFileTime(const std::wstring& from, const std::wstring& to) {
    HANDLE a = CreateFileW(from.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    HANDLE b = CreateFileW(to.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    FILETIME c, r, w;
    if (a != INVALID_HANDLE_VALUE && b != INVALID_HANDLE_VALUE && GetFileTime(a, &c, &r, &w)) SetFileTime(b, &c, &r, &w);
    if (a != INVALID_HANDLE_VALUE) CloseHandle(a);
    if (b != INVALID_HANDLE_VALUE) CloseHandle(b);
}

void showInFolder(const std::wstring& path) {
    if (PIDLIST_ABSOLUTE id = ILCreateFromPathW(path.c_str())) {
        SHOpenFolderAndSelectItems(id, 0, nullptr, 0);
        ILFree(id);
    }
}

void dragOut(HWND owner, const std::wstring& path) {
    IShellItem* item = nullptr;
    IDataObject* data = nullptr;
    if (SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr, __uuidof(IShellItem), (void**)&item)) && SUCCEEDED(item->BindToHandler(nullptr, BHID_DataObject, __uuidof(IDataObject), (void**)&data))) {
        DWORD effect = 0;
        SHDoDragDrop(owner, data, nullptr, DROPEFFECT_COPY, &effect);
    }
    if (data) data->Release();
    if (item) item->Release();
}
