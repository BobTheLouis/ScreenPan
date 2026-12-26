#include <cstdio>
#include "../src/pan.h"
#include "../src/spatial.h"
static int bad = 0;
static void near(const char* what, double got, double want) {
    const bool ok = std::fabs(got - want) < 0.01;
    if (!ok) bad++;
    printf("%s %s: %.3f (want %.3f)\n", ok ? "ok  " : "FAIL", what, got, want);
}

// Runs a tone (the same in both channels) through the spatializer. Reports each
// ear's level, and how much later the right ear hears it, in microseconds.
struct Heard { double left, right, lateUs; };
static Heard hear(double pan, double height, double hz) {
    const int n = 48000;
    std::vector<float> x(n * 2);
    for (int i = 0; i < n; i++) x[2 * i] = x[2 * i + 1] = (float)(.5 * std::sin(6.283185307179586 * hz * i / 48000));
    Spatializer s;
    for (int i = 0; i < n; i += 480) s.process(&x[2 * i], 480, pan, height);
    double re[2] = {}, im[2] = {};
    for (int i = n / 2; i < n; i++) for (int e = 0; e < 2; e++) {
        const double a = 6.283185307179586 * hz * i / 48000;
        re[e] += x[2 * i + e] * std::sin(a); im[e] += x[2 * i + e] * std::cos(a);
    }
    const double k = 4.0 / (n / 2);
    double turn = std::atan2(im[0], re[0]) - std::atan2(im[1], re[1]);
    turn = std::remainder(turn, 6.283185307179586);
    return {std::hypot(re[0], im[0]) * k, std::hypot(re[1], im[1]) * k, turn / 6.283185307179586 / hz * 1e6};
}
static double db(double v) { return 20 * std::log10(v); }

int main() {
    // Left screen plus a primary, the layout this app was made for.
    std::vector<Box> two{{-1920, 0, 0, 1080}, {0, 0, 1920, 1080}};
    near("primary, middle", windowPan(two, 1, {500, 100, 1400, 900}, .8, 0), 0);
    near("primary, hugging left edge", windowPan(two, 1, {0, 100, 600, 900}, .8, 0), 0);
    near("primary, hugging right edge", windowPan(two, 1, {1300, 100, 1920, 900}, .8, 0), 0);
    near("left, anywhere", windowPan(two, 1, {-700, 100, -100, 900}, .8, 0), -.8);
    near("left, maximized", windowPan(two, 1, {-1920, 0, 0, 1040}, .8, 0), -.8);
    near("half dragged across", windowPan(two, 1, {-400, 100, 400, 900}, .8, 0), -.4);
    near("center set to left screen", windowPan(two, 0, {500, 100, 1400, 900}, .8, 0), .8);
    near("off every screen", windowPan(two, 1, {5000, 100, 5600, 900}, .8, 0), 0);
    near("no screens", windowPan({}, 0, {0, 0, 10, 10}, .8, 0), 0);
    near("sway on primary", windowPan(two, 1, {0, 0, 960, 1080}, 1, .5), -.25);
    std::vector<Box> four{{-3840, 0, -1920, 1080}, {-1920, 0, 0, 1080}, {0, 0, 1920, 1080}, {0, -1080, 1920, 0}};
    near("second left", windowPan(four, 2, {-1900, 0, -100, 900}, 1, 0), -.5);
    near("furthest left", windowPan(four, 2, {-3800, 0, -2000, 900}, 1, 0), -1);
    near("stacked above center", windowPan(four, 2, {100, -1000, 900, -100}, 1, 0), 0);
    near("center L", panGains(0).left, 1); near("center R", panGains(0).right, 1);
    near("full left R", panGains(-1).right, 0); near("full left L", panGains(-1).left, 1);
    near("80% left R", panGains(-.8).right, .158);
    near("7.1 rear right", channelSide(5, 8), 1); near("7.1 sub", channelSide(3, 8), 0);
    near("height above center", windowHeight(four, 2, {100, -1000, 900, -100}, 1), 1);
    near("height beside center", windowHeight(four, 2, {-1900, 0, -100, 900}, 1), 0);
    // Centered sound must come through untouched, one sample late.
    {
        Spatializer sp;
        std::vector<float> in(2000), out;
        for (size_t i = 0; i < in.size(); i++) in[i] = (float)std::sin(i * i * .01);
        out = in;
        sp.process(out.data(), 1000, 0, 0);
        double worst = 0;
        for (size_t i = 2; i < in.size(); i++) worst = std::max(worst, (double)std::fabs(out[i] - in[i - 2]));
        near("center is untouched", worst * 1000, 0);
    }
    const Heard low = hear(-1, 0, 200), high = hear(-1, 0, 8000), mirror = hear(1, 0, 200), half = hear(-.5, 0, 200);
    near("ILD at 200 Hz is small", db(low.left / low.right) > 4 && db(low.left / low.right) < 7, 1);
    near("ILD at 8 kHz is large", db(high.left / high.right) > 18, 1);
    printf("     ILD %.1f dB at 200 Hz, %.1f dB at 8 kHz; right ear late by %.0f us\n",
           db(low.left / low.right), db(high.left / high.right), low.lateUs);
    near("far ear is late", low.lateUs > 600 && low.lateUs < 850, 1);
    near("half way is less late", half.lateUs > 250 && half.lateUs < low.lateUs, 1);
    near("mirrored", mirror.lateUs, -low.lateUs); near("mirrored level", mirror.right, low.left);
    near("above is brighter at 7.5 kHz, dB", db(hear(0, 1, 7500).left), 6);
    near("below is duller at 7.5 kHz, dB", db(hear(0, -1, 7500).left), -6);
    near("ITD at 90 degrees, us", earCue(-1, 1).delay * 1e6, 655.815);
    LeakGuard g;
    g.pass(.5f, .5f);
    near("guard passes turned-down sound", g.pass(.5f, .5f), 1);
    near("guard blocks full-volume sound", g.pass(.5f / DUCK, .5f), 0);
    near("guard blocks quiet full-volume sound", g.pass(.0005f / DUCK, .0005f), 0);
    near("guard waits before resuming", g.pass(.5f, .5f), 0);
    puts(bad ? "FAILED" : "all passed");
    return bad != 0;
}
