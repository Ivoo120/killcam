#include "audio.h"
#include "games.h"

#include <audioclient.h>
#include <audiopolicy.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <tlhelp32.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>

using Microsoft::WRL::ComPtr;

// Recording one app's sound arrived in Windows 10 2004. This compiler's headers do not have it yet.
namespace {

enum ActivationType { kActivateDefault = 0, kActivateProcessLoopback = 1 };
enum LoopbackMode { kIncludeTree = 0, kExcludeTree = 1 };
struct ActivationParams {
    int type;
    DWORD pid;
    int mode;
};
const wchar_t kProcessLoopback[] = L"VAD\\Process_Loopback";

const CLSID kEnumerator = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
const IID kIAgile = {0x94ea2b94, 0xe9cc, 0x49e0, {0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90}};

using ActivateFn = HRESULT(STDAPICALLTYPE*)(LPCWSTR, REFIID, PROPVARIANT*, IActivateAudioInterfaceCompletionHandler*, IActivateAudioInterfaceAsyncOperation**);

class Done : public IActivateAudioInterfaceCompletionHandler {
public:
    HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    STDMETHODIMP QueryInterface(REFIID id, void** o) override {
        if (id == __uuidof(IUnknown) || id == __uuidof(IActivateAudioInterfaceCompletionHandler) || id == kIAgile) {
            *o = this;
            AddRef();
            return S_OK;
        }
        *o = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++n_; }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG n = --n_;
        if (!n) delete this;
        return n;
    }
    STDMETHODIMP ActivateCompleted(IActivateAudioInterfaceAsyncOperation*) override {
        SetEvent(event);
        return S_OK;
    }

private:
    virtual ~Done() { CloseHandle(event); }
    std::atomic<ULONG> n_{1};
};

WAVEFORMATEX format() {
    WAVEFORMATEX f{};
    f.wFormatTag = WAVE_FORMAT_PCM;
    f.nChannels = 2;
    f.nSamplesPerSec = AudioBuffer::kRate;
    f.wBitsPerSample = 16;
    f.nBlockAlign = 4;
    f.nAvgBytesPerSec = f.nSamplesPerSec * 4;
    return f;
}

// AUTOCONVERTPCM makes Windows hand over 48 kHz stereo whatever the device uses.
constexpr DWORD kConvert = 0x80000000 | 0x08000000;

HRESULT prepare(IAudioClient* c, DWORD flags, HANDLE ev, ComPtr<IAudioCaptureClient>& cap) {
    WAVEFORMATEX f = format();
    HRESULT hr = c->Initialize(AUDCLNT_SHAREMODE_SHARED, flags | AUDCLNT_STREAMFLAGS_EVENTCALLBACK | kConvert, 200 * 10000, 0, &f, nullptr);
    if (SUCCEEDED(hr)) hr = c->SetEventHandle(ev);
    if (SUCCEEDED(hr)) hr = c->GetService(__uuidof(IAudioCaptureClient), (void**)cap.GetAddressOf());
    if (SUCCEEDED(hr)) hr = c->Start();
    return hr;
}

HRESULT openProcess(DWORD pid, HANDLE ev, ComPtr<IAudioClient>& client, ComPtr<IAudioCaptureClient>& cap) {
    static auto activate = (ActivateFn)(void*)GetProcAddress(LoadLibraryW(L"mmdevapi.dll"), "ActivateAudioInterfaceAsync");
    if (!activate) return E_NOTIMPL;
    ActivationParams p{kActivateProcessLoopback, pid, kIncludeTree};
    PROPVARIANT v{};
    v.vt = VT_BLOB;
    v.blob.cbSize = sizeof p;
    v.blob.pBlobData = (BYTE*)&p;
    ComPtr<Done> done;
    done.Attach(new Done);
    ComPtr<IActivateAudioInterfaceAsyncOperation> op;
    HRESULT hr = activate(kProcessLoopback, __uuidof(IAudioClient), &v, done.Get(), &op);
    if (FAILED(hr)) return hr;
    if (WaitForSingleObject(done->event, 3000) != WAIT_OBJECT_0) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    HRESULT inner = E_FAIL;
    ComPtr<IUnknown> u;
    hr = op->GetActivateResult(&inner, &u);
    if (FAILED(hr)) return hr;
    if (FAILED(inner)) return inner;
    hr = u.As(&client);
    return FAILED(hr) ? hr : prepare(client.Get(), AUDCLNT_STREAMFLAGS_LOOPBACK, ev, cap);
}

HRESULT device(EDataFlow flow, const std::wstring& id, ComPtr<IMMDevice>& d) {
    ComPtr<IMMDeviceEnumerator> e;
    HRESULT hr = CoCreateInstance(kEnumerator, nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)e.GetAddressOf());
    if (FAILED(hr)) return hr;
    if (!id.empty()) return e->GetDevice(id.c_str(), &d);
    return e->GetDefaultAudioEndpoint(flow, eConsole, &d);
}

std::wstring defaultDevice(EDataFlow flow) {
    ComPtr<IMMDevice> d;
    LPWSTR id = nullptr;
    std::wstring s;
    if (SUCCEEDED(device(flow, L"", d)) && SUCCEEDED(d->GetId(&id)) && id) s = id;
    CoTaskMemFree(id);
    return s;
}

HRESULT openDevice(EDataFlow flow, const std::wstring& id, HANDLE ev, ComPtr<IAudioClient>& client, ComPtr<IAudioCaptureClient>& cap) {
    ComPtr<IMMDevice> d;
    HRESULT hr = device(flow, id, d);
    if (SUCCEEDED(hr)) hr = d->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)client.GetAddressOf());
    return FAILED(hr) ? hr : prepare(client.Get(), flow == eRender ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0, ev, cap);
}

// Discord and browsers run as several processes; the sound belongs to the family, so we need the first one.
DWORD findProgram(const std::wstring& what) {
    std::wstring key = exeKey(what);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    std::map<DWORD, DWORD> found;  // pid -> parent
    PROCESSENTRY32W p{};
    p.dwSize = sizeof p;
    for (BOOL ok = Process32FirstW(snap, &p); ok; ok = Process32NextW(snap, &p))
        if (exeKey(p.szExeFile) == key) found[p.th32ProcessID] = p.th32ParentProcessID;
    CloseHandle(snap);
    for (auto& [pid, parent] : found)
        if (!found.count(parent)) return pid;
    return 0;
}

}  // namespace

void AudioCapture::start(DWORD gamePid, std::vector<TrackPtr> tracks, int seconds, Live* live, bool levelsOnly) {
    stop();
    gamePid_ = gamePid;
    tracks_ = std::move(tracks);
    live_ = live;
    levelsOnly_ = levelsOnly;
    stop_ = false;
    wake_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (tracks_.size() > kMaxSounds) tracks_.resize(kMaxSounds);
    for (size_t i = 0; i < tracks_.size(); i++) {
        tracks_[i]->buf.resize(levelsOnly ? 0 : seconds + 6);
        if (live_) {
            live_->level[i].peak = 0;
            live_->level[i].id = tracks_[i]->id;
        }
        poke_.push_back(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    }
    for (size_t i = 0; i < tracks_.size(); i++) threads_.emplace_back([this, i] { loop((int)i); });
}

void AudioCapture::stop() {
    if (!wake_) return;
    stop_ = true;
    SetEvent(wake_);
    for (auto& t : threads_) t.join();
    threads_.clear();
    for (HANDLE h : poke_) CloseHandle(h);
    poke_.clear();
    tracks_.clear();
    CloseHandle(wake_);
    wake_ = nullptr;
    if (live_) for (auto& l : live_->level) l.id = 0;
}

void AudioCapture::nudge() {
    for (HANDLE h : poke_) SetEvent(h);
}

void AudioCapture::loop(int index) {
    Track& tr = *tracks_[index];
    const Source::Kind kind = tr.kind;
    if (levelsOnly_ && kind == Source::GameSound) return;  // no game, nothing to listen to
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    DWORD task = 0;
    HANDLE mm = AvSetMmThreadCharacteristicsW(L"Audio", &task);
    const std::string label = narrow(tr.name);
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HRESULT reported = S_OK;
    bool wholePc = kind == Source::PcSound || (kind == Source::GameSound && gamePid_ == 0);
    tr.everything = wholePc;
    HANDLE idle[2] = {wake_, poke_[index]};
    std::vector<int16_t> scaled;

    while (!stop_) {
        if (tr.gain == 0) {  // muted: the microphone is not even open
            WaitForMultipleObjects(2, idle, FALSE, 4000);
            continue;
        }
        ComPtr<IAudioClient> client;
        ComPtr<IAudioCaptureClient> cap;
        HRESULT hr;
        DWORD pid = 0;
        std::wstring used;
        EDataFlow flow = kind == Source::Mic ? eCapture : eRender;
        if (kind == Source::Mic || wholePc) {
            std::wstring chosen = kind == Source::Mic || kind == Source::PcSound ? tr.what : L"";  // a particular device, or the one Windows uses
            hr = openDevice(flow, chosen, ev, client, cap);
            if (FAILED(hr) && !chosen.empty()) {  // that microphone is not plugged in: the default one is better than nothing
                client.Reset();
                cap.Reset();
                chosen.clear();
                hr = openDevice(flow, chosen, ev, client, cap);
            }
            if (chosen.empty()) used = defaultDevice(flow);
        } else {
            pid = kind == Source::GameSound ? gamePid_ : findProgram(tr.what);
            if (!pid) {  // that program is closed: look again later
                WaitForMultipleObjects(2, idle, FALSE, 4000);
                continue;
            }
            hr = openProcess(pid, ev, client, cap);
        }
        if (FAILED(hr)) {
            if (hr != reported) logLine("audio, %s: %08lx", label.c_str(), (unsigned long)hr);
            reported = hr;
            if (kind == Source::GameSound && !wholePc) {
                logLine("audio: recording the whole PC instead of only the game");
                wholePc = true;
                tr.everything = true;
                continue;
            }
            WaitForMultipleObjects(2, idle, FALSE, 4000);
            continue;
        }
        reported = S_OK;
        if (!levelsOnly_) logLine("audio, %s: recording%s", label.c_str(), pid ? (" process " + std::to_string(pid)).c_str() : "");
        HANDLE proc = pid ? OpenProcess(SYNCHRONIZE, FALSE, pid) : nullptr;
        int64_t checkAt = now100() + 3 * kSecond;
        bool closed = false;
        float peak = 0;

        while (!stop_ && tr.gain > 0) {
            HANDLE h[3] = {ev, wake_, poke_[index]};
            WaitForMultipleObjects(3, h, FALSE, 500);
            UINT32 n = 0;
            while (SUCCEEDED(hr = cap->GetNextPacketSize(&n)) && n) {
                BYTE* data = nullptr;
                DWORD flags = 0;
                UINT64 pos = 0, qpc = 0;
                hr = cap->GetBuffer(&data, &n, &flags, &pos, &qpc);
                if (hr != S_OK) break;
                int64_t t = (int64_t)qpc, now = now100(), len = (int64_t)n * kSecond / AudioBuffer::kRate;
                if (!t || (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) || t > now + kSecond || t < now - 2 * kSecond) t = now - len;
                const int16_t* pcm = (flags & AUDCLNT_BUFFERFLAGS_SILENT) ? nullptr : (const int16_t*)data;
                float g = tr.gain;
                if (pcm && g != 1) {
                    scaled.resize(n * 2);
                    for (UINT32 i = 0; i < n * 2; i++) scaled[i] = (int16_t)std::clamp(pcm[i] * g, -32768.f, 32767.f);
                    pcm = scaled.data();
                }
                if (!levelsOnly_) tr.buf.write(t, pcm, (int)n);
                if (live_ && live_->watched()) {
                    int top = 0;
                    if (pcm) for (UINT32 i = 0; i < n * 2; i++) top = std::max(top, std::abs((int)pcm[i]));
                    peak = std::max(top / 32768.f, peak * .82f);
                    live_->level[index].peak = peak;
                    live_->level[index].time = now;
                }
                cap->ReleaseBuffer(n);
            }
            if (FAILED(hr)) {
                logLine("audio, %s: stopped %08lx", label.c_str(), (unsigned long)hr);
                break;
            }
            if (now100() > checkAt) {
                checkAt = now100() + 3 * kSecond;
                if (proc && WaitForSingleObject(proc, 0) == WAIT_OBJECT_0) {  // the app was closed
                    closed = true;
                    break;
                }
                if (kind == Source::AppSound && !proc && findProgram(tr.what) != pid) break;
                if (!used.empty() && defaultDevice(flow) != used) {
                    logLine("audio, %s: the default device changed", label.c_str());
                    break;
                }
            }
        }
        if (proc) CloseHandle(proc);
        client->Stop();
        if (closed && kind == Source::GameSound) break;  // never fall back to the whole PC because the game ended
        if (!stop_ && tr.gain > 0) WaitForSingleObject(wake_, 300);
    }
    CloseHandle(ev);
    if (mm) AvRevertMmThreadCharacteristics(mm);
    CoUninitialize();
}

namespace {

const PROPERTYKEY kFriendly = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};       // "Micrófono (HyperX QuadCast S)"
const PROPERTYKEY kHardware = {{0x026e516e, 0xb814, 0x414b, {0x83, 0xcd, 0x85, 0x6d, 0x6f, 0xef, 0x48, 0x22}}, 2};        // "HyperX QuadCast S"
const PROPERTYKEY kFormFactor = {{0x1da5d803, 0xd492, 0x4edd, {0x8c, 0x23, 0xe0, 0xc0, 0xff, 0xee, 0x7f, 0x0e}}, 0};      // speakers, headphones...

std::wstring text(IPropertyStore* p, const PROPERTYKEY& k) {
    PROPVARIANT v{};
    std::wstring o;
    if (SUCCEEDED(p->GetValue(k, &v)) && v.vt == VT_LPWSTR && v.pwszVal) o = v.pwszVal;
    PropVariantClear(&v);
    return o;
}

SoundChoice describe(IMMDevice* d) {
    SoundChoice c;
    LPWSTR id = nullptr;
    ComPtr<IPropertyStore> p;
    if (SUCCEEDED(d->GetId(&id)) && id) c.what = id;
    CoTaskMemFree(id);
    if (FAILED(d->OpenPropertyStore(STGM_READ, &p))) return c;
    c.name = text(p.Get(), kHardware);
    if (c.name.empty()) c.name = text(p.Get(), kFriendly);
    PROPVARIANT v{};
    if (SUCCEEDED(p->GetValue(kFormFactor, &v)) && v.vt == VT_UI4) c.headphones = v.ulVal == 3 || v.ulVal == 5;  // headphones, headset
    PropVariantClear(&v);
    while (!c.name.empty() && iswspace(c.name.back())) c.name.pop_back();
    return c;
}

std::vector<SoundChoice> devices(EDataFlow flow) {
    std::vector<SoundChoice> o;
    ComPtr<IMMDeviceEnumerator> e;
    ComPtr<IMMDeviceCollection> c;
    UINT n = 0;
    if (FAILED(CoCreateInstance(kEnumerator, nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)e.GetAddressOf())) || FAILED(e->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &c))) return o;
    c->GetCount(&n);
    for (UINT i = 0; i < n; i++) {
        ComPtr<IMMDevice> d;
        if (SUCCEEDED(c->Item(i, &d))) o.push_back(describe(d.Get()));
    }
    return o;
}

}  // namespace

std::vector<SoundChoice> listMics() { return devices(eCapture); }
std::vector<SoundChoice> listOutputs() { return devices(eRender); }

std::wstring deviceName(bool capture, const std::wstring& id) {
    // Asking Windows takes a moment, and names do not change while the program runs.
    static std::mutex m;
    static std::map<std::wstring, std::pair<std::wstring, int64_t>> seen;
    std::lock_guard<std::mutex> l(m);
    std::wstring key = (capture ? L"c" : L"r") + id;
    auto it = seen.find(key);
    if (it != seen.end() && (!id.empty() || now100() - it->second.second < 3 * kSecond)) return it->second.first;
    ComPtr<IMMDevice> d;
    std::wstring name;
    if (SUCCEEDED(device(capture ? eCapture : eRender, id, d))) name = describe(d.Get()).name;
    seen[key] = {name, now100()};
    return name;
}

std::wstring soundLabel(const Source& s) {
    bool generic = s.name.empty() || s.name == L"Micrófono" || s.name == L"Toda la PC" || s.name == L"Salida de audio";
    if (generic && (s.kind == Source::Mic || s.kind == Source::PcSound)) {
        std::wstring d = deviceName(s.kind == Source::Mic, s.what);
        if (!d.empty()) return d;
    }
    return s.name.empty() ? L"Sonido" : s.name;
}

std::vector<SoundChoice> listSoundApps() {
    std::vector<SoundChoice> o;
    ComPtr<IMMDevice> d;
    ComPtr<IAudioSessionManager2> m;
    ComPtr<IAudioSessionEnumerator> l;
    int n = 0;
    if (FAILED(device(eRender, L"", d)) || FAILED(d->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, (void**)m.GetAddressOf())) || FAILED(m->GetSessionEnumerator(&l)) || FAILED(l->GetCount(&n))) return o;
    for (int i = 0; i < n; i++) {
        ComPtr<IAudioSessionControl> a;
        ComPtr<IAudioSessionControl2> b;
        DWORD pid = 0;
        if (FAILED(l->GetSession(i, &a)) || FAILED(a.As(&b)) || b->IsSystemSoundsSession() == S_OK || FAILED(b->GetProcessId(&pid)) || !pid) continue;
        std::wstring p = processPath(pid);
        if (p.empty() || pid == GetCurrentProcessId()) continue;
        bool known = false;
        for (auto& c : o) known = known || exeKey(c.what) == exeKey(p);
        if (!known) o.push_back({p, programName(p)});
    }
    return o;
}

// Three seconds from the microphone, then the same three seconds out of the speakers. Runs on its own thread.
void testMic(const std::wstring& id, MicTest* t) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::vector<int16_t> pcm;
    const size_t want = AudioBuffer::kRate * 3;  // frames
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    bool ok = false;
    {
        ComPtr<IAudioClient> c;
        ComPtr<IAudioCaptureClient> cap;
        HRESULT hr = openDevice(eCapture, id, ev, c, cap);
        if (SUCCEEDED(hr)) {
            t->phase = MicTest::Listening;
            int64_t until = now100() + 4 * kSecond;
            while (pcm.size() / 2 < want && now100() < until && !t->stop) {
                WaitForSingleObject(ev, 100);
                BYTE* data;
                UINT32 n;
                DWORD flags;
                while (cap->GetBuffer(&data, &n, &flags, nullptr, nullptr) == S_OK) {
                    float peak = 0;
                    auto* s = (const int16_t*)data;
                    for (UINT32 k = 0; k < n * 2; k++) {
                        int16_t v = (flags & AUDCLNT_BUFFERFLAGS_SILENT) ? 0 : s[k];
                        pcm.push_back(v);
                        peak = std::max(peak, std::abs(v) / 32768.f);
                    }
                    t->level = peak;
                    t->done = (float)std::min<size_t>(pcm.size() / 2, want) / want;
                    cap->ReleaseBuffer(n);
                }
            }
            c->Stop();
            ok = pcm.size() / 2 >= want / 2;
        } else logLine("mic test: %08lx", (unsigned long)hr);
    }
    if (ok && !t->stop) {
        ComPtr<IMMDevice> d;
        ComPtr<IAudioClient> c;
        ComPtr<IAudioRenderClient> out;
        WAVEFORMATEX f = format();
        HRESULT hr = device(eRender, L"", d);
        if (SUCCEEDED(hr)) hr = d->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)c.GetAddressOf());
        if (SUCCEEDED(hr)) hr = c->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | kConvert, 100 * 10000, 0, &f, nullptr);
        if (SUCCEEDED(hr)) hr = c->SetEventHandle(ev);
        if (SUCCEEDED(hr)) hr = c->GetService(__uuidof(IAudioRenderClient), (void**)out.GetAddressOf());
        UINT32 size = 0;
        if (SUCCEEDED(hr)) hr = c->GetBufferSize(&size);
        if (SUCCEEDED(hr)) hr = c->Start();
        if (SUCCEEDED(hr)) {
            t->phase = MicTest::Playing;
            size_t at = 0, frames = pcm.size() / 2;
            while (at < frames && !t->stop) {
                WaitForSingleObject(ev, 100);
                UINT32 pad = 0;
                if (FAILED(c->GetCurrentPadding(&pad))) break;
                UINT32 n = std::min<UINT32>(size - pad, (UINT32)(frames - at));
                BYTE* data;
                if (!n || FAILED(out->GetBuffer(n, &data))) continue;
                memcpy(data, pcm.data() + at * 2, n * 4);
                float peak = 0;
                for (UINT32 k = 0; k < n * 2; k++) peak = std::max(peak, std::abs(pcm[at * 2 + k]) / 32768.f);
                t->level = peak;
                out->ReleaseBuffer(n, 0);
                at += n;
                t->done = (float)at / frames;
            }
            Sleep(150);  // let the last piece leave the speakers
            c->Stop();
        } else {
            logLine("mic test playback: %08lx", (unsigned long)hr);
            ok = false;
        }
    }
    CloseHandle(ev);
    t->level = 0;
    t->phase = ok ? MicTest::Done : MicTest::Failed;
    CoUninitialize();
}
