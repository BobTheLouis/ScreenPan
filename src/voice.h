// Plays one app's sound back with spatial cues: captures what the app plays,
// runs it through Spatializer, and plays the result on the same device.
// The caller turns the app itself down to DUCK while ready() is true.
#pragma once
#ifndef UNICODE
#define UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <atomic>
#include <vector>

// The app's own level, before ScreenPan turns it down.
struct LevelMeter : IUnknown {   // IAudioMeterInformation; some MinGW versions leave it out
    virtual HRESULT STDMETHODCALLTYPE GetPeakValue(float*) = 0;
};
extern const GUID IID_LevelMeter;

class Voice {
public:
    struct Source { LevelMeter* meter; ISimpleAudioVolume* volume; };

    Voice(IMMDevice* device, DWORD pid);
    ~Voice();
    Voice(const Voice&) = delete;

    void place(double pan, double height) { m_pan = pan; m_height = height; }
    void sources(const std::vector<Source>&);   // every session the app has
    bool ready() const { return m_state == READY; }
    bool failed() const { return m_state == FAILED; }   // e.g. the device went away; worth retrying
    bool silent() const { return m_silent; }            // Windows won't let this app be captured

    struct Stats { unsigned blocks, blocked, underruns; };
    Stats stats() const { return {m_blocks, m_blocked, m_underruns}; }

private:
    enum State { STARTING, READY, FAILED };
    static DWORD WINAPI threadMain(void*);
    bool run();
    float appPeak();

    IMMDevice* m_device;
    DWORD m_pid;
    HANDLE m_thread = nullptr, m_quit;
    SRWLOCK m_lock = SRWLOCK_INIT;
    std::vector<Source> m_sources;
    std::atomic<int> m_state{STARTING};
    std::atomic<bool> m_silent{false};
    std::atomic<double> m_pan{0}, m_height{0};
    std::atomic<unsigned> m_blocks{0}, m_blocked{0}, m_underruns{0};
};
