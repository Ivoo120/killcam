#include "update.h"
#include "resource.h"

#include <winhttp.h>

#include <memory>
#include <vector>

namespace {

struct Handle {
    HINTERNET h = nullptr;
    ~Handle() { if (h) WinHttpCloseHandle(h); }
};

// GET over HTTPS. Redirects (GitHub sends the file from another server) are followed.
std::string get(const std::wstring& url, std::vector<char>& body, std::atomic<float>* progress, size_t limit) {
    URL_COMPONENTS c{};
    c.dwStructSize = sizeof c;
    wchar_t host[256], path[2048];
    c.lpszHostName = host;
    c.dwHostNameLength = 256;
    c.lpszUrlPath = path;
    c.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &c) || c.nScheme != INTERNET_SCHEME_HTTPS) return "dirección rara";
    Handle s, con, req;
    s.h = WinHttpOpen(L"Killcam/" VERSION_TEXT_W, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s.h) s.h = WinHttpOpen(L"Killcam", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s.h) return "sin conexión";
    WinHttpSetTimeouts(s.h, 8000, 8000, 15000, 30000);
    con.h = WinHttpConnect(s.h, host, c.nPort, 0);
    if (!con.h) return "sin conexión";
    req.h = WinHttpOpenRequest(con.h, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!req.h) return "sin conexión";
    const wchar_t* head = L"Accept: application/vnd.github+json, application/octet-stream\r\n";
    if (!WinHttpSendRequest(req.h, head, (DWORD)-1, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) || !WinHttpReceiveResponse(req.h, nullptr)) return "sin conexión";
    DWORD status = 0, size = sizeof status;
    WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
    if (status == 404) return "no hay versiones publicadas";
    if (status != 200) return "GitHub respondió " + std::to_string(status);
    DWORD total = 0;
    size = sizeof total;
    WinHttpQueryHeaders(req.h, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &total, &size, WINHTTP_NO_HEADER_INDEX);
    body.clear();
    for (;;) {
        DWORD n = 0;
        if (!WinHttpQueryDataAvailable(req.h, &n)) return "se cortó la descarga";
        if (!n) break;
        size_t at = body.size();
        body.resize(at + n);
        DWORD got = 0;
        if (!WinHttpReadData(req.h, body.data() + at, n, &got)) return "se cortó la descarga";
        body.resize(at + got);
        if (body.size() > limit) return "el archivo es demasiado grande";
        if (progress && total) *progress = (float)body.size() / total;
    }
    return "";
}

// The few fields we need from GitHub's answer, without a JSON library.
std::string field(const std::string& j, const std::string& name, size_t from = 0, size_t* where = nullptr) {
    size_t k = j.find("\"" + name + "\"", from);
    if (k == std::string::npos) return "";
    size_t q = j.find('"', j.find(':', k) + 1);
    size_t e = j.find('"', q + 1);
    if (q == std::string::npos || e == std::string::npos) return "";
    if (where) *where = e;
    return j.substr(q + 1, e - q - 1);
}

std::wstring self() {
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    return p;
}

}  // namespace

Release latestRelease() {
    Release r;
    std::vector<char> body;
    r.error = get(std::wstring(L"https://api.github.com/repos/") + kUpdateRepo + L"/releases/latest", body, nullptr, 4 << 20);
    if (!r.error.empty()) return r;
    std::string j(body.begin(), body.end());
    std::string tag = field(j, "tag_name");
    while (!tag.empty() && !isdigit((unsigned char)tag[0])) tag.erase(0, 1);
    r.version = widen(tag);
    // The asset called Killcam.exe; its download address comes a few fields after its name.
    for (size_t at = 0;;) {
        size_t end = 0;
        std::string name = field(j, "name", at, &end);
        if (name.empty()) break;
        if (_stricmp(name.c_str(), "Killcam.exe") == 0) {
            std::string u = field(j, "browser_download_url", end);
            if (u.rfind("https://github.com/", 0) == 0) r.url = widen(u);
            break;
        }
        at = end + 1;
    }
    r.ok = !r.version.empty();
    if (r.ok && r.url.empty()) r.error = "la versión nueva no trae Killcam.exe";
    if (!r.ok && r.error.empty()) r.error = "respuesta rara de GitHub";
    return r;
}

bool isNewer(const std::wstring& v, const std::wstring& than) {
    const wchar_t *a = v.c_str(), *b = than.c_str();
    for (int i = 0; i < 4; i++) {
        wchar_t *ea, *eb;
        long x = wcstol(a, &ea, 10), y = wcstol(b, &eb, 10);
        if (x != y) return x > y;
        a = *ea == L'.' ? ea + 1 : ea;
        b = *eb == L'.' ? eb + 1 : eb;
    }
    return false;
}

std::string installUpdate(const Release& r, std::atomic<float>* progress) {
    if (r.url.empty()) return "no hay nada para descargar";
    std::vector<char> body;
    std::string e = get(r.url, body, progress, 200 << 20);
    if (!e.empty()) return e;
    if (body.size() < (1 << 20) || body[0] != 'M' || body[1] != 'Z') return "lo que bajó no es un programa de Windows";
    std::wstring exe = self(), fresh = exe + L".nuevo", old = exe + L".old";
    HANDLE h = CreateFileW(fresh.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return "no puedo escribir en la carpeta de Killcam";
    DWORD n = 0;
    bool ok = WriteFile(h, body.data(), (DWORD)body.size(), &n, nullptr) && n == body.size();
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(fresh.c_str());
        return "no pude guardar la versión nueva";
    }
    // A running program cannot be overwritten, but it can be renamed: the old one steps aside.
    DeleteFileW(old.c_str());
    if (!MoveFileExW(exe.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(fresh.c_str());
        return "Windows no me dejó reemplazar el programa";
    }
    if (!MoveFileExW(fresh.c_str(), exe.c_str(), 0)) {
        MoveFileExW(old.c_str(), exe.c_str(), 0);
        return "Windows no me dejó reemplazar el programa";
    }
    logLine("updated to %s", narrow(r.version).c_str());
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + exe + L"\"";
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return "la versión nueva quedó instalada: abrí Killcam de nuevo";
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return "";
}

void cleanOldVersion() {
    std::wstring old = self() + L".old";
    if (GetFileAttributesW(old.c_str()) != INVALID_FILE_ATTRIBUTES) DeleteFileW(old.c_str());
}
