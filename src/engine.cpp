#include "engine.h"
#include <audioclient.h>
#include <audiopolicy.h>
#include <dwmapi.h>
#include <mmdeviceapi.h>
#include <tlhelp32.h>
#include <algorithm>
#include <map>
#include <memory>
#include "spatial.h"
#include "voice.h"

#ifndef DWMWA_CLOAKED
#define DWMWA_CLOAKED 14
#endif

#ifdef SELFTEST
extern IChannelAudioVolume* selftestVolume;
extern const GUID selftestSession;
#endif

namespace {

template <class T> struct Com {
    T* p = nullptr;
    Com() = default;
    Com(Com&& o) noexcept : p(o.p) { o.p = nullptr; }
    Com& operator=(Com&& o) noexcept { std::swap(p, o.p); return *this; }
    Com(const Com&) = delete;
    ~Com() { if (p) p->Release(); }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
    void** out() { return reinterpret_cast<void**>(&p); }
};

struct Proc { DWORD parent; std::wstring exe; };
struct Win { HWND h; DWORD pid; bool minimized; };

struct Session {
    Com<IAudioSessionControl2> control;
    Com<IChannelAudioVolume> volume;
    Com<ISimpleAudioVolume> master;
    Com<LevelMeter> meter;
    DWORD pid = 0;
    std::wstring device;
    std::wstring exe, name;
    UINT32 channels = 0;
    bool playing = false, seen = false, fresh = true, touched = false;
    HWND window = nullptr;
    bool placed = false;
    Box box;
    double target = 0, current = 0, applied = 99;
    double height = 0;
    bool ducked = false;
};

SRWLOCK g_lock = SRWLOCK_INIT;
Settings g_settings;
Snapshot g_snapshot;
HANDLE g_thread, g_wake;
volatile LONG g_quit, g_newSession;

struct Lock {
    Lock() { AcquireSRWLockExclusive(&g_lock); }
    ~Lock() { ReleaseSRWLockExclusive(&g_lock); }
};

std::wstring lower(std::wstring s) {
    if (!s.empty()) CharLowerBuffW(&s[0], (DWORD)s.size());
    return s;
}

std::map<DWORD, Proc> readProcesses(bool& conflict) {
    std::map<DWORD, Proc> out;
    conflict = false;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    PROCESSENTRY32W e{};
    e.dwSize = sizeof e;
    for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e)) {
        std::wstring exe = lower(e.szExeFile);
        if (exe.rfind(L"winpan", 0) == 0 && exe.find(L"setup") == std::wstring::npos) conflict = true;
        out[e.th32ProcessID] = {e.th32ParentProcessID, exe};
    }
    CloseHandle(snap);
    return out;
}

// "Brave Browser" rather than "brave.exe", when the program says so.
std::wstring friendlyName(DWORD pid, const std::wstring& exe) {
    std::wstring name = exe.size() > 4 && exe.substr(exe.size() - 4) == L".exe"
                      ? exe.substr(0, exe.size() - 4) : exe;
    if (!name.empty()) CharUpperBuffW(&name[0], 1);
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return name;
    wchar_t path[1024];
    DWORD n = 1024, unused;
    if (QueryFullProcessImageNameW(p, 0, path, &n)) {
        if (DWORD size = GetFileVersionInfoSizeW(path, &unused)) {
            std::vector<BYTE> data(size);
            struct { WORD lang, page; }* tr;
            UINT len;
            if (GetFileVersionInfoW(path, 0, size, data.data()) &&
                VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", (void**)&tr, &len) &&
                len >= sizeof *tr) {
                wchar_t key[80];
                wsprintfW(key, L"\\StringFileInfo\\%04x%04x\\FileDescription", tr->lang, tr->page);
                wchar_t* text;
                if (VerQueryValueW(data.data(), key, (void**)&text, &len) && len > 1 && text[0] > L' ')
                    name = text;
            }
        }
    }
    CloseHandle(p);
    return name;
}

// Store apps live inside a frame that belongs to another process.
BOOL CALLBACK findHostedPid(HWND h, LPARAM lp) {
    auto* pid = reinterpret_cast<DWORD*>(lp);
    DWORD child = 0;
    GetWindowThreadProcessId(h, &child);
    if (child && child != *pid) { *pid = child; return FALSE; }
    return TRUE;
}

BOOL CALLBACK collectWindow(HWND h, LPARAM lp) {
    if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER)) return TRUE;
    if (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;
    if (!GetWindowTextLengthW(h)) return TRUE;
    DWORD cloaked = 0;
    DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof cloaked);
    if (cloaked) return TRUE;
    RECT r;
    const bool minimized = IsIconic(h);
    if (!minimized && (!GetWindowRect(h, &r) || r.right - r.left < 80 || r.bottom - r.top < 60)) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    wchar_t cls[64] = L"";
    GetClassNameW(h, cls, 64);
    if (!lstrcmpW(cls, L"ApplicationFrameWindow")) EnumChildWindows(h, findHostedPid, (LPARAM)&pid);
    reinterpret_cast<std::vector<Win>*>(lp)->push_back({h, pid, minimized});
    return TRUE;
}

// Windows that could be the source of a process's sound, front-most first.
std::vector<Win> windowsFor(DWORD pid, const std::vector<Win>& all, const std::map<DWORD, Proc>& procs) {
    std::vector<Win> out;
    for (auto& w : all) if (w.pid == pid) out.push_back(w);
    if (!out.empty()) return out;
    auto self = procs.find(pid);
    if (self == procs.end()) return out;
    // Browsers and Electron apps play sound from a helper process, so climb to the parent.
    DWORD at = self->second.parent;
    for (int hop = 0; hop < 6; hop++) {
        auto it = procs.find(at);
        if (it == procs.end() || it->second.exe == L"explorer.exe" || it->second.exe == L"services.exe") break;
        for (auto& w : all) if (w.pid == at) out.push_back(w);
        if (!out.empty()) return out;
        at = it->second.parent;
    }
    for (auto& w : all) {
        auto it = procs.find(w.pid);
        if (it != procs.end() && it->second.exe == self->second.exe) out.push_back(w);
    }
    return out;
}

bool windowBox(HWND h, Box& out) {
    RECT r;
    if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof r)) &&
        !GetWindowRect(h, &r)) return false;
    out = {r.left, r.top, r.right, r.bottom};
    return out.w() > 0 && out.h() > 0;
}

// Tells the engine about new sounds straight away, so they can be turned down
// before their unprocessed version is heard for long.
struct NewSession final : IAudioSessionNotification {
    volatile LONG refs = 1;
    virtual ~NewSession() = default;
    STDMETHODIMP QueryInterface(REFIID id, void** out) override {
        if (id != __uuidof(IUnknown) && id != __uuidof(IAudioSessionNotification)) { *out = nullptr; return E_NOINTERFACE; }
        *out = this;
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&refs); }
    STDMETHODIMP_(ULONG) Release() override {
        const LONG n = InterlockedDecrement(&refs);
        if (!n) delete this;
        return n;
    }
    STDMETHODIMP OnSessionCreated(IAudioSessionControl*) override {
        InterlockedExchange(&g_newSession, 1);
        SetEvent(g_wake);
        return S_OK;
    }
};

struct Endpoint {
    Com<IMMDevice> device;
    Com<IAudioSessionManager2> manager;
    Com<NewSession> watcher;
    int channels = 0;
    Endpoint() = default;
    Endpoint(Endpoint&&) = default;
    Endpoint& operator=(Endpoint&&) = default;
    ~Endpoint() { if (manager && watcher) manager->UnregisterSessionNotification(watcher.p); }
    void readChannels() {
        Com<IAudioClient> c;
        WAVEFORMATEX* f = nullptr;
        if (SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, c.out())) && SUCCEEDED(c->GetMixFormat(&f))) {
            channels = f->nChannels;
            CoTaskMemFree(f);
        }
    }
};

// One app process being played back in 3D.
struct Spatial {
    std::unique_ptr<Voice> voice;
    std::wstring device;
    ULONGLONG lastPlaying = 0, retryAt = 0;
};

// True if every channel is at exactly the level ScreenPan turns apps down to.
bool isDucked(IChannelAudioVolume* v) {
    UINT32 n = 0;
    if (!v || FAILED(v->GetChannelCount(&n)) || !n) return false;
    for (UINT32 c = 0; c < n; c++) {
        float level = 1;
        if (FAILED(v->GetChannelVolume(c, &level)) || std::fabs(level - DUCK) > DUCK * .01f) return false;
    }
    return true;
}

struct Engine {
    Com<IMMDeviceEnumerator> devices;
    std::map<std::wstring, Endpoint> endpoints;
    std::map<DWORD, Spatial> spatial;
    std::map<std::wstring, Session> sessions;
    std::map<DWORD, Proc> procs;
    std::vector<Screen> screens;
    std::vector<Win> windows;
    bool conflict = false, audioError = false;

    void refreshDevices() {
        audioError = false;
        if (!devices && FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                                __uuidof(IMMDeviceEnumerator), devices.out()))) {
            audioError = true;
            return;
        }
        Com<IMMDeviceCollection> list;
        if (FAILED(devices->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &list.p))) { audioError = true; return; }
        UINT n = 0;
        list->GetCount(&n);
        std::map<std::wstring, Endpoint> next;
        for (UINT i = 0; i < n; i++) {
            Com<IMMDevice> d;
            LPWSTR id = nullptr;
            if (FAILED(list->Item(i, &d.p)) || FAILED(d->GetId(&id))) continue;
            std::wstring key = id;
            CoTaskMemFree(id);
            auto old = endpoints.find(key);
            if (old != endpoints.end()) { next[key] = std::move(old->second); next[key].readChannels(); continue; }
            Endpoint e;
            if (FAILED(d->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, e.manager.out()))) continue;
            e.device = std::move(d);
            e.readChannels();
            auto* watcher = new NewSession;
            if (SUCCEEDED(e.manager->RegisterSessionNotification(watcher))) e.watcher.p = watcher;
            else watcher->Release();
            next[key] = std::move(e);
        }
        endpoints.swap(next);
    }

    void adopt(const std::wstring& device, IAudioSessionControl* c) {
        Com<IAudioSessionControl2> c2;
        if (FAILED(c->QueryInterface(__uuidof(IAudioSessionControl2), c2.out()))) return;
        AudioSessionState state;
        DWORD pid = 0;
        if (FAILED(c2->GetState(&state)) || state == AudioSessionStateExpired) return;
        if (FAILED(c2->GetProcessId(&pid)) || !pid || c2->IsSystemSoundsSession() == S_OK) return;
#ifndef SELFTEST
        if (pid == GetCurrentProcessId()) return;        // our own playback of other apps
#endif
        LPWSTR id = nullptr;
        std::wstring key = device + L"|" + std::to_wstring(pid);
        if (SUCCEEDED(c2->GetSessionInstanceIdentifier(&id)) && id) { key += id; CoTaskMemFree(id); }
        Session& s = sessions[key];
        if (!s.control) {
            s.pid = pid;
            s.device = device;
            auto p = procs.find(pid);
            s.exe = p != procs.end() ? p->second.exe : L"unknown";
            s.name = friendlyName(pid, s.exe);
            c2->QueryInterface(__uuidof(IChannelAudioVolume), s.volume.out());
            c2->QueryInterface(__uuidof(ISimpleAudioVolume), s.master.out());
            c2->QueryInterface(IID_LevelMeter, s.meter.out());
            if (isDucked(s.volume.p)) s.touched = true;  // left behind by a crash: put it right
#ifdef SELFTEST
            if (!s.volume && selftestVolume) { selftestVolume->AddRef(); s.volume.p = selftestVolume; }
#endif
            s.control = std::move(c2);
        }
        if (s.volume) s.volume->GetChannelCount(&s.channels);
        s.seen = true;
        if (s.touched) s.applied = 99;                   // re-assert once a second
    }

    void refreshSessions() {
        for (auto& s : sessions) s.second.seen = false;
        for (auto& m : endpoints) {
            Com<IAudioSessionEnumerator> list;
            int n = 0;
            if (FAILED(m.second.manager->GetSessionEnumerator(&list.p)) || FAILED(list->GetCount(&n))) continue;
            for (int i = 0; i < n; i++) {
                Com<IAudioSessionControl> c;
                if (SUCCEEDED(list->GetSession(i, &c.p))) adopt(m.first, c.p);
            }
        }
#ifdef SELFTEST   // Wine can't list sessions, so test builds pass in their own
        for (auto& m : endpoints) {
            Com<IAudioSessionControl> c;
            if (SUCCEEDED(m.second.manager->GetAudioSessionControl(&selftestSession, 0, &c.p))) adopt(m.first, c.p);
        }
#endif
        for (auto it = sessions.begin(); it != sessions.end();)
            it = it->second.seen ? std::next(it) : sessions.erase(it);
    }

    void placeSession(Session& s, const Settings& cfg, int center) {
        if (s.window && !IsWindow(s.window)) s.window = nullptr;
        if (!s.window || !cfg.stick) {
            auto options = windowsFor(s.pid, windows, procs);
            HWND pick = nullptr;
            for (auto& w : options) if (!w.minimized) { pick = w.h; break; }
            if (pick) s.window = pick;
            else if (options.empty()) { s.window = nullptr; s.placed = false; }
        }
        // While a window is minimized its sound stays wherever it was.
        if (s.window && !IsIconic(s.window)) s.placed = windowBox(s.window, s.box);
        std::vector<Box> boxes;
        for (auto& m : screens) boxes.push_back(m.box);
        const bool active = cfg.enabled && !cfg.excluded.count(s.exe);
        s.target = active && s.placed
                 ? windowPan(boxes, center, s.box, cfg.strength / 100.0, cfg.sway / 100.0) : 0;
        s.height = active && s.placed ? windowHeight(boxes, center, s.box, cfg.strength / 100.0) : 0;
        if (s.fresh) { s.current = s.target; s.fresh = false; }
    }

    // Capturing a process also captures its children. If a child has sound of its
    // own (a launcher and its game, say), the parent can't be captured separately.
    bool hasAudibleChild(DWORD pid) const {
        auto under = [&](DWORD at) {
            for (int hop = 0; hop < 32; hop++) {
                auto it = procs.find(at);
                if (it == procs.end() || it->second.parent == at) return false;
                at = it->second.parent;
                if (at == pid) return true;
            }
            return false;
        };
        if (under(GetCurrentProcessId())) return true;   // would capture our own output
        for (auto& it : sessions) if (it.second.pid != pid && under(it.second.pid)) return true;
        return false;
    }

    // Decides which apps are played back in 3D and starts or stops their voices.
    void updateSpatial(const Settings& cfg, ULONGLONG now) {
        std::map<DWORD, std::vector<Session*>> byPid;
        for (auto& it : sessions) byPid[it.second.pid].push_back(&it.second);
        for (auto it = spatial.begin(); it != spatial.end();)
            it = byPid.count(it->first) ? std::next(it) : spatial.erase(it);
        for (auto& app : byPid) {
            Session* lead = nullptr;
            bool possible = cfg.enabled && cfg.spatial, playing = false;
            std::vector<Voice::Source> sources;
            for (Session* s : app.second) {
                possible &= s->volume && s->master && s->meter && s->channels && !cfg.excluded.count(s->exe);
                if (s->meter && s->master) sources.push_back({s->meter.p, s->master.p});
                if (!s->playing) continue;
                if (playing && s->device != lead->device) possible = false;   // on two devices at once
                playing = true;
                lead = s;
            }
            if (!lead) lead = app.second.front();
            auto end = endpoints.find(lead->device);
            // The cues are made for two ears; surround setups keep plain panning.
            possible &= end != endpoints.end() && end->second.channels == 2;
            const bool offCenter = lead->target != 0 || lead->current != 0 || lead->height != 0;
            auto found = spatial.find(app.first);
            if (found == spatial.end() && !(possible && playing && offCenter)) continue;

            Spatial& v = spatial[app.first];
            if (playing) v.lastPlaying = now;
            if (v.voice && (v.voice->failed() || v.voice->silent())) {
                v.retryAt = v.voice->silent() ? ~0ull : now + 10000;
                v.voice.reset();
            }
            // An open stream keeps the PC awake, so let go of apps that went quiet.
            const bool idle = !playing && now - v.lastPlaying > (offCenter ? 10000u : 2000u);
            if (v.voice && (!possible || idle || v.device != lead->device || hasAudibleChild(app.first))) v.voice.reset();
            if (!v.voice && possible && playing && offCenter && now >= v.retryAt && !hasAudibleChild(app.first)) {
                v.device = lead->device;
                v.voice = std::make_unique<Voice>(end->second.device.p, app.first);
            }
            if (v.voice) { v.voice->sources(sources); v.voice->place(lead->current, lead->height); }
        }
    }

    bool isSpatial(DWORD pid) const {
        auto it = spatial.find(pid);
        return it != spatial.end() && it->second.voice && it->second.voice->ready();
    }

    void apply(Session& s) {
        if (!s.volume) return;
        const bool duck = isSpatial(s.pid);
        if (duck != s.ducked) { s.ducked = duck; s.applied = 99; }
        if (duck) {              // its voice plays the real thing
            if (s.applied == 99) for (UINT32 c = 0; c < s.channels; c++) s.volume->SetChannelVolume(c, DUCK, nullptr);
            s.applied = 0;
            s.touched = true;
            return;
        }
        if (!s.touched && s.current == 0) return;                // never touch apps that don't need it
        if (std::fabs(s.current - s.applied) < 0.0005) return;
        const Gains g = panGains(s.current);
        for (UINT32 c = 0; c < s.channels; c++) {
            const int side = channelSide(c, s.channels);
            s.volume->SetChannelVolume(c, side < 0 ? g.left : side > 0 ? g.right : 1.f, nullptr);
        }
        s.applied = s.current;
        s.touched = s.current != 0;
    }

    void publish(const Settings& cfg, int center) {
        Snapshot out;
        out.screens = screens;
        out.center = center;
        out.conflict = conflict;
        out.audioError = audioError;
        std::map<std::wstring, AppView> apps;
        for (auto& it : sessions) {
            const Session& s = it.second;
            auto found = apps.find(s.exe);
            if (found != apps.end() && (found->second.playing || !s.playing)) continue;
            AppView v;
            v.exe = s.exe; v.name = s.name; v.pan = s.target; v.height = s.height; v.spatial = s.ducked; v.playing = s.playing;
            v.placed = s.placed; v.window = s.box;
            v.excluded = cfg.excluded.count(s.exe) > 0;
            apps[s.exe] = v;
        }
        for (auto& e : cfg.excluded) if (!apps.count(e)) {
            AppView v;
            v.exe = v.name = e; v.excluded = true;
            apps[e] = v;
        }
        for (auto& a : apps) out.apps.push_back(a.second);
        std::stable_sort(out.apps.begin(), out.apps.end(), [](const AppView& a, const AppView& b) {
            return lstrcmpiW(a.name.c_str(), b.name.c_str()) < 0;
        });
        Lock l;
        g_snapshot = std::move(out);
    }

    void run() {
        ULONGLONG lastSlow = 0, lastDevices = 0, lastWindows = 0, last = GetTickCount64();
        while (!g_quit) {
            Settings cfg;
            { Lock l; cfg = g_settings; }
            const ULONGLONG now = GetTickCount64();
            if (InterlockedExchange(&g_newSession, 0) || now - lastSlow >= 1000 || !lastSlow) {
                lastSlow = now;
                procs = readProcesses(conflict);
                screens = engine::readScreens();
                if (now - lastDevices >= 4000 || !lastDevices) { lastDevices = now; refreshDevices(); }
                refreshSessions();
                lastWindows = 0;
            }
            if (now - lastWindows >= 250 || !lastWindows) {
                lastWindows = now;
                windows.clear();
                EnumWindows(collectWindow, (LPARAM)&windows);
            }
            const int center = engine::centerIndex(screens, cfg.center);
            const double dt = (double)(now - last);
            last = now;
            bool busy = false;
            for (auto& it : sessions) {
                Session& s = it.second;
                AudioSessionState state;
                if (SUCCEEDED(s.control->GetState(&state))) {
                    const bool playing = state == AudioSessionStateActive;
                    if (playing && !s.playing) s.window = nullptr;   // sound just started: pick its window again
                    s.playing = playing;
                }
                placeSession(s, cfg, center);
                const double k = cfg.glide <= 0 ? 1 : 1 - std::exp(-dt / cfg.glide);
                s.current += (s.target - s.current) * k;
                if (std::fabs(s.target - s.current) < 0.003) s.current = s.target;
                busy |= s.playing || s.current != s.target;
            }
            updateSpatial(cfg, now);
            for (auto& it : sessions) apply(it.second);
            publish(cfg, center);
            WaitForSingleObject(g_wake, busy ? 30 : 250);
        }
        spatial.clear();
        for (auto& it : sessions) if (it.second.touched) { it.second.current = 0; it.second.applied = 99; apply(it.second); }
    }
};

DWORD WINAPI threadMain(void*) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    { Engine e; e.run(); }
    CoUninitialize();
    return 0;
}

BOOL CALLBACK addScreen(HMONITOR m, HDC, LPRECT, LPARAM lp) {
    MONITORINFOEXW i{};
    i.cbSize = sizeof i;
    if (GetMonitorInfoW(m, &i))
        reinterpret_cast<std::vector<Screen>*>(lp)->push_back(
            {{i.rcMonitor.left, i.rcMonitor.top, i.rcMonitor.right, i.rcMonitor.bottom},
             (i.dwFlags & MONITORINFOF_PRIMARY) != 0, i.szDevice});
    return TRUE;
}

}  // namespace

namespace engine {

std::vector<Screen> readScreens() {
    std::vector<Screen> out;
    EnumDisplayMonitors(nullptr, nullptr, addScreen, (LPARAM)&out);
#ifdef SELFTEST   // split one virtual screen into a left screen and a primary
    if (out.size() == 1) {
        Screen left = out[0];
        const int mid = (left.box.l + left.box.r) / 2;
        left.box.r = out[0].box.l = mid;
        left.primary = false;
        left.device = L"LEFT";
        out.push_back(left);
    }
#endif
    std::sort(out.begin(), out.end(), [](const Screen& a, const Screen& b) { return a.box.l < b.box.l; });
    return out;
}

int centerIndex(const std::vector<Screen>& s, const std::wstring& device) {
    int primary = 0;
    for (size_t i = 0; i < s.size(); i++) {
        if (!device.empty() && s[i].device == device) return (int)i;
        if (s[i].primary) primary = (int)i;
    }
    return primary;
}

void restoreAfterCrash() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    {
        Com<IMMDeviceEnumerator> all;
        Com<IMMDeviceCollection> list;
        UINT n = 0;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), all.out())) &&
            SUCCEEDED(all->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &list.p))) list->GetCount(&n);
        for (UINT i = 0; i < n; i++) {
            Com<IMMDevice> d;
            Com<IAudioSessionManager2> m;
            Com<IAudioSessionEnumerator> found;
            int count = 0;
            if (FAILED(list->Item(i, &d.p)) || FAILED(d->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, m.out())) ||
                FAILED(m->GetSessionEnumerator(&found.p)) || FAILED(found->GetCount(&count))) continue;
            for (int j = 0; j < count; j++) {
                Com<IAudioSessionControl> c;
                Com<IChannelAudioVolume> v;
                UINT32 channels = 0;
                if (FAILED(found->GetSession(j, &c.p)) || FAILED(c->QueryInterface(__uuidof(IChannelAudioVolume), v.out())) || !isDucked(v.p)) continue;
                v->GetChannelCount(&channels);
                for (UINT32 k = 0; k < channels; k++) v->SetChannelVolume(k, 1.f, nullptr);
            }
        }
    }
    CoUninitialize();
}

void start(const Settings& s) {
    g_settings = s;
    g_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_thread = CreateThread(nullptr, 0, threadMain, nullptr, 0, nullptr);
}

void stop() {
    if (!g_thread) return;
    InterlockedExchange(&g_quit, 1);
    SetEvent(g_wake);
    WaitForSingleObject(g_thread, 4000);
    CloseHandle(g_thread);
    g_thread = nullptr;
}

void update(const Settings& s) {
    { Lock l; g_settings = s; }
    SetEvent(g_wake);
}

Snapshot snapshot() { Lock l; return g_snapshot; }

}  // namespace engine
