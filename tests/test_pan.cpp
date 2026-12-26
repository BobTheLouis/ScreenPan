#include <cstdio>
#include "../src/pan.h"
static int bad = 0;
static void near(const char* what, double got, double want) {
    const bool ok = std::fabs(got - want) < 0.01;
    if (!ok) bad++;
    printf("%s %s: %.3f (want %.3f)\n", ok ? "ok  " : "FAIL", what, got, want);
}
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
    puts(bad ? "FAILED" : "all passed");
    return bad != 0;
}
