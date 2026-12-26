#include "voice.h"
#include <audioclient.h>
#include <avrt.h>
#include <propidl.h>
#include "spatial.h"

extern const GUID IID_LevelMeter = {0xC02216F6, 0x8C67, 0x4B5B, {0x9D, 0x00, 0xD0, 0x08, 0xE7, 0x3E, 0x00, 0x64}};

namespace {

constexpr int RATE = 48000, BLOCK = 480, CUSHION = 720;   // frames

template <class T> void drop(T*& p) { if (p) p->Release(); p = nullptr; }

// AUDIOCLIENT_ACTIVATION_PARAMS, which MinGW doesn't have yet.
struct LoopbackParams { int type; DWORD pid; int mode; };

struct Activated final : IActivateAudioInterfaceCompletionHandler, IAgileObject {
    volatile LONG refs = 1;
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    virtual ~Activated() { CloseHandle(done); }
    STDMETHODIMP QueryInterface(REFIID id, void** out) override {
        if (id == __uuidof(IUnknown) || id == __uuidof(IActivateAudioInterfaceCompletionHandler))
            *out = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
        else if (id == __uuidof(IAgileObject)) *out = static_cast<IAgileObject*>(this);
        else { *out = nullptr; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&refs); }
    STDMETHODIMP_(ULONG) Release() override {
        const LONG n = InterlockedDecrement(&refs);
        if (!n) delete this;
        return n;
    }
    STDMETHODIMP ActivateCompleted(IActivateAudioInterfaceAsyncOperation*) override { SetEvent(done); return S_OK; }
};

// Needs Windows 10 version 2004 or later; returns null on anything older.
IAudioClient* captureProcess(DWORD pid) {
    using Activate = HRESULT(WINAPI*)(LPCWSTR, REFIID, PROPVARIANT*, IActivateAudioInterfaceCompletionHandler*,
                                      IActivateAudioInterfaceAsyncOperation**);
    static const auto activate = reinterpret_cast<Activate>(reinterpret_cast<void*>(
        GetProcAddress(LoadLibraryExW(L"mmdevapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32), "ActivateAudioInterfaceAsync")));
    if (!activate) return nullptr;
    LoopbackParams params{1 /* process loopback */, pid, 0 /* with its child processes */};
    PROPVARIANT v{};
    v.vt = VT_BLOB;
    v.blob.cbSize = sizeof params;
    v.blob.pBlobData = reinterpret_cast<BYTE*>(&params);
    auto* handler = new Activated;
    IActivateAudioInterfaceAsyncOperation* op = nullptr;
    IAudioClient* client = nullptr;
    if (SUCCEEDED(activate(L"VAD\\Process_Loopback", __uuidof(IAudioClient), &v, handler, &op)) &&
        WaitForSingleObject(handler->done, 3000) == WAIT_OBJECT_0) {
        HRESULT result = E_FAIL;
        IUnknown* u = nullptr;
        if (SUCCEEDED(op->GetActivateResult(&result, &u)) && SUCCEEDED(result) && u)
            u->QueryInterface(__uuidof(IAudioClient), reinterpret_cast<void**>(&client));
        drop(u);
    }
    drop(op);
    handler->Release();
    return client;
}

}  // namespace

Voice::Voice(IMMDevice* device, DWORD pid) : m_device(device), m_pid(pid) {
    m_device->AddRef();
    m_quit = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_thread = CreateThread(nullptr, 0, threadMain, this, 0, nullptr);
    if (!m_thread) m_state = FAILED;
}

Voice::~Voice() {
    SetEvent(m_quit);
    if (m_thread) { WaitForSingleObject(m_thread, INFINITE); CloseHandle(m_thread); }
    CloseHandle(m_quit);
    sources({});
    m_device->Release();
}

void Voice::sources(const std::vector<Source>& next) {
    for (auto& s : next) { s.meter->AddRef(); s.volume->AddRef(); }
    AcquireSRWLockExclusive(&m_lock);
    auto old = std::move(m_sources);
    m_sources = next;
    ReleaseSRWLockExclusive(&m_lock);
    for (auto& s : old) { s.meter->Release(); s.volume->Release(); }
}

float Voice::appPeak() {
    float sum = 0;
    AcquireSRWLockShared(&m_lock);
    for (auto& s : m_sources) {
        float peak = 0, volume = 1;
        if (SUCCEEDED(s.meter->GetPeakValue(&peak)) && SUCCEEDED(s.volume->GetMasterVolume(&volume))) {
            BOOL mute = FALSE;
            s.volume->GetMute(&mute);
            if (!mute) sum += peak * volume;
        }
    }
    ReleaseSRWLockShared(&m_lock);
    return sum;
}

DWORD WINAPI Voice::threadMain(void* p) {
    auto* v = static_cast<Voice*>(p);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (!v->run()) v->m_state = FAILED;
    CoUninitialize();
    return 0;
}

// Returns false if something broke, true if asked to stop.
bool Voice::run() {
    WAVEFORMATEX f{WAVE_FORMAT_IEEE_FLOAT, 2, RATE, RATE * 8, 8, 32, 0};
    IAudioClient *in = captureProcess(m_pid), *out = nullptr;
    IAudioCaptureClient* reader = nullptr;
    IAudioRenderClient* writer = nullptr;
    HANDLE arrived = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    UINT32 room = 0;
    const DWORD convert = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    bool ok = in &&
        SUCCEEDED(in->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK | convert, 200000, 0, &f, nullptr)) &&
        SUCCEEDED(in->SetEventHandle(arrived)) &&
        SUCCEEDED(in->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&reader))) &&
        SUCCEEDED(m_device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&out))) &&
        SUCCEEDED(out->Initialize(AUDCLNT_SHAREMODE_SHARED, convert, 1000000, 0, &f, nullptr)) &&
        SUCCEEDED(out->GetBufferSize(&room)) &&
        SUCCEEDED(out->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&writer))) &&
        SUCCEEDED(out->Start()) && SUCCEEDED(in->Start());

    DWORD taskIndex = 0;
    HANDLE task = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
    Spatializer dsp(RATE);
    LeakGuard guard;
    std::vector<float> buf;
    float level = 0, held = 0;       // output fade; recent peak of the app itself
    int missing = 0;                 // frames the app was playing but nothing was captured
    if (ok) m_state = READY;

    HANDLE waits[] = {m_quit, arrived};
    while (ok) {
        const DWORD w = WaitForMultipleObjects(2, waits, FALSE, 500);
        if (w == WAIT_OBJECT_0) break;
        UINT32 waiting = 0;
        if (w == WAIT_TIMEOUT) {     // also how a vanished device shows up
            ok = SUCCEEDED(reader->GetNextPacketSize(&waiting)) && SUCCEEDED(out->GetCurrentPadding(&waiting));
            continue;
        }
        while ((ok = SUCCEEDED(reader->GetNextPacketSize(&waiting))) && waiting) {
            BYTE* data;
            UINT32 frames = 0;
            DWORD flags = 0;
            const HRESULT got = reader->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
            if (got == AUDCLNT_S_BUFFER_EMPTY) break;
            if (FAILED(got)) { ok = false; break; }
            buf.assign(frames * 2, 0.f);
            if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT)) memcpy(buf.data(), data, frames * 8);
            reader->ReleaseBuffer(frames);

            float peak = 0;
            for (float& s : buf) {
                if (!std::isfinite(s)) s = 0;
                peak = std::max(peak, std::fabs(s) / DUCK);
            }
            const float app = appPeak();
            held = std::max(app, held * std::exp(-(float)frames / (.1f * RATE)));
            const bool pass = guard.pass(peak, held);
            m_blocks++;
            if (!pass) m_blocked++;
            missing = app > .003f && peak < app * .001f ? missing + (int)frames : 0;
            if (missing > RATE) m_silent = true;

            // Mute at once if the guard trips; fade back in over one block.
            const float to = pass ? 1.f : 0.f;
            if (!pass) level = 0;
            dsp.process(buf.data(), (int)frames, m_pan, m_height, level / DUCK, to / DUCK);
            level = to;

            UINT32 queued = 0;
            if (FAILED(out->GetCurrentPadding(&queued))) { ok = false; break; }
            BYTE* dest;
            if (!queued) {           // ran dry: rebuild the cushion
                m_underruns++;
                if (SUCCEEDED(writer->GetBuffer(CUSHION, &dest))) writer->ReleaseBuffer(CUSHION, AUDCLNT_BUFFERFLAGS_SILENT);
            } else if (queued > CUSHION && (!pass || peak < 1e-4f)) continue;   // shed extra delay while nothing is heard
            else if (queued > CUSHION + 4 * BLOCK) continue;                    // fell far behind: skip to catch up
            if (queued + CUSHION + frames > room) continue;
            const HRESULT gave = writer->GetBuffer(frames, &dest);
            if (FAILED(gave)) { ok = false; break; }
            memcpy(dest, buf.data(), frames * 8);
            writer->ReleaseBuffer(frames, 0);
        }
    }
    if (in) in->Stop();
    if (out) out->Stop();
    if (task) AvRevertMmThreadCharacteristics(task);
    drop(reader); drop(writer); drop(in); drop(out);
    CloseHandle(arrived);
    return ok;
}
