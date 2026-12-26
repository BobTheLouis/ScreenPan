// Test builds only: plays a steady tone from ScreenPan's own process, so panning
// can be measured on a recording while the window is moved between screens.
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <cmath>

IChannelAudioVolume* selftestVolume;   // Wine doesn't offer this from the session itself
extern const GUID selftestSession = {0x5c3e0a11, 0x1b2c, 0x4d3e, {1, 2, 3, 4, 5, 6, 7, 8}};

static DWORD WINAPI tone(void*) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IMMDeviceEnumerator* e; IMMDevice* d; IAudioClient* c; IAudioRenderClient* r; WAVEFORMATEX* f; UINT32 n, pad;
    CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&e);
    e->GetDefaultAudioEndpoint(eRender, eConsole, &d);
    d->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&c);
    c->GetMixFormat(&f);   // 32-bit float
    if (FAILED(c->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 2000000, 0, f, &selftestSession))) return 1;
    c->GetBufferSize(&n);
    c->GetService(__uuidof(IAudioRenderClient), (void**)&r);
    c->GetService(__uuidof(IChannelAudioVolume), (void**)&selftestVolume);
    c->Start();
    for (double t = 0;;) {
        c->GetCurrentPadding(&pad);
        BYTE* raw;
        if (n > pad && SUCCEEDED(r->GetBuffer(n - pad, &raw))) {
            auto* o = (float*)raw;
            for (UINT32 i = 0; i < n - pad; i++, t += 440.0 / f->nSamplesPerSec)
                for (int ch = 0; ch < f->nChannels; ch++) *o++ = (float)(.27 * std::sin(6.283185307 * t));
            r->ReleaseBuffer(n - pad, 0);
        }
        Sleep(40);
    }
}
void selftestStart(HWND) { CreateThread(nullptr, 0, tone, nullptr, 0, nullptr); }
