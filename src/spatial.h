// Pure spatial-sound maths: where a sound is -> what each ear hears.
// No Windows headers, so it can be unit-tested anywhere.
#pragma once
#include <algorithm>
#include <cmath>

// What the head does to a sound on its way to one ear.
struct EarCue {
    double delay;   // seconds later than the near ear (ITD)
    double gain;    // level at low frequencies (ILD)
    double treble;  // extra level at high frequencies (head shadow)
};

// side: -1 = left ear, 1 = right ear. pan: -1 = hard left (90 degrees), 1 = hard right.
inline EarCue earCue(double pan, int side) {
    pan = std::clamp(pan, -1.0, 1.0);
    const double angle = std::fabs(pan) * 1.5707963267948966, s = std::sin(angle);
    if (pan * side >= 0) return {0, 1, 1 + .25 * s};
    // Woodworth's spherical head: 8.75 cm radius, sound at 343 m/s.
    return {.0875 / 343 * (angle + s), std::pow(10, -5 * s / 20), std::pow(10, -14 * s / 20)};
}

// The app's sound is turned down this much at the source, then captured and
// brought back up after processing, so the unprocessed original can't be heard.
constexpr float DUCK = 1.f / 1024;

// Boosting sound that was NOT turned down would be painfully loud. This compares
// each block with the level Windows reports for the app, and lets it through only
// when it is plausible.
class LeakGuard {
    int good = 0;
public:
    bool pass(float boostedPeak, float appPeak) {
        good = boostedPeak <= appPeak * 3 + 1e-5f ? good + 1 : 0;
        return good >= 2;
    }
};

class Spatializer {
    static constexpr int N = 256, STEP = 16;
    struct Ear {
        float line[N] = {};
        double delay = 0, gain = 1;            // current, moving smoothly
        double shelf = 0, z1 = 0, z2 = 0;      // filter memories
        double b0 = 1, b1 = 0, a1 = 0;         // head-shadow shelf
    } ear[2];
    double rate, pan = 0, height = 0;
    double p0 = 1, p1 = 0, p2 = 0, q1 = 0, q2 = 0;  // height filter
    int at = 0;

    void prepare(double toPan, double toHeight, double (&dDelay)[2], double (&dGain)[2]) {
        const double k = 1 - std::exp(-STEP / (.015 * rate));
        pan += (toPan - pan) * k;
        height += (toHeight - height) * k;
        if (std::fabs(toPan - pan) < 1e-5) pan = toPan;
        if (std::fabs(toHeight - height) < 1e-5) height = toHeight;
        for (int e = 0; e < 2; e++) {
            const EarCue c = earCue(pan, e ? 1 : -1);
            dDelay[e] = (c.delay * rate - ear[e].delay) / STEP;
            dGain[e] = (c.gain - ear[e].gain) / STEP;
            const double w = 2 * 343 / .0875, f = 2 * rate, n = w + f;
            ear[e].b0 = (w + c.treble * f) / n;
            ear[e].b1 = (w - c.treble * f) / n;
            ear[e].a1 = (w - f) / n;
        }
        // The outer ear makes sounds from above stronger around 7.5 kHz.
        const double A = std::pow(10, 6 * height / 40), w = 6.283185307179586 * 7500 / rate;
        const double alpha = std::sin(w) / 2, n = 1 + alpha / A;
        p0 = (1 + alpha * A) / n; p1 = q1 = -2 * std::cos(w) / n;
        p2 = (1 - alpha * A) / n; q2 = (1 - alpha / A) / n;
    }

public:
    explicit Spatializer(double sampleRate = 48000) : rate(sampleRate) {}

    // Interleaved stereo, in place. `gain` moves from g0 to g1 across the block.
    void process(float* x, int frames, double toPan, double toHeight, float g0 = 1, float g1 = 1) {
        double dDelay[2], dGain[2];
        for (int i = 0; i < frames; i += STEP) {
            prepare(toPan, toHeight, dDelay, dGain);
            // Off to one side, a stereo recording narrows towards a single point,
            // so nothing recorded for only the far ear gets lost.
            const double width = 1 - .75 * std::fabs(std::sin(pan * 1.5707963267948966));
            for (int j = i; j < std::min(frames, i + STEP); j++) {
                const double g = g0 + (g1 - g0) * (j + 1) / frames;
                const double mid = (x[2 * j] + x[2 * j + 1]) * .5 * g, half = (x[2 * j] - x[2 * j + 1]) * .5 * g * width;
                at = (at + 1) & (N - 1);
                for (int e = 0; e < 2; e++) {
                    Ear& r = ear[e];
                    r.line[at] = (float)(e ? mid - half : mid + half);
                    r.delay += dDelay[e];
                    r.gain += dGain[e];
                    // Cubic interpolation gives delays between whole samples.
                    const double d = std::max(0.0, r.delay);
                    const int n = (int)d;
                    const double t = d - n;
                    auto tap = [&](int k) { return (double)r.line[(at - k) & (N - 1)]; };
                    const double a = tap(n), b = tap(n + 1), c = tap(n + 2), z = tap(n + 3);
                    // Four taps around n+1; both ears share that one-sample offset.
                    double v = a * (-t * (1 - t) * (2 - t) / 6) + b * ((1 + t) * (1 - t) * (2 - t) / 2)
                      + c * ((1 + t) * t * (2 - t) / 2) + z * (-(1 + t) * t * (1 - t) / 6);
                    v *= r.gain;
                    double y = r.b0 * v + r.shelf;
                    r.shelf = r.b1 * v - r.a1 * y;
                    v = y;
                    y = p0 * v + r.z1;
                    r.z1 = p1 * v - q1 * y + r.z2;
                    r.z2 = p2 * v - q2 * y;
                    x[2 * j + e] = (float)y;
                }
            }
        }
    }
};
