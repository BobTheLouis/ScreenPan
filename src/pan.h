// Pure panning maths. No Windows headers, so it can be unit-tested anywhere.
#pragma once
#include <algorithm>
#include <cmath>
#include <vector>

struct Box {
    int l = 0, t = 0, r = 0, b = 0;
    int w() const { return r - l; }
    int h() const { return b - t; }
    double cx() const { return (l + r) / 2.0; }
    double cy() const { return (t + b) / 2.0; }
};

// How far each screen sits from the center screen: -1 = furthest left,
// 0 = center (or stacked above/below it), +1 = furthest right.
inline std::vector<double> screenPositions(const std::vector<Box>& s, int center) {
    std::vector<double> out(s.size(), 0.0);
    if (center < 0 || center >= (int)s.size()) return out;
    const double c = s[center].cx(), dead = s[center].w() * 0.25;
    double maxL = 0, maxR = 0;
    for (auto& b : s) {
        maxL = std::max(maxL, c - b.cx());
        maxR = std::max(maxR, b.cx() - c);
    }
    for (size_t i = 0; i < s.size(); i++) {
        const double d = s[i].cx() - c;
        if ((int)i == center || std::fabs(d) <= dead) continue;
        out[i] = d < 0 ? d / maxL : d / maxR;
    }
    return out;
}

// How far each screen sits above (+1) or below (-1) the center screen.
inline std::vector<double> screenHeights(const std::vector<Box>& s, int center) {
    std::vector<double> out(s.size(), 0.0);
    if (center < 0 || center >= (int)s.size()) return out;
    const double c = s[center].cy(), dead = s[center].h() * 0.5;
    double up = 0, down = 0;
    for (auto& b : s) {
        up = std::max(up, c - b.cy());
        down = std::max(down, b.cy() - c);
    }
    for (size_t i = 0; i < s.size(); i++) {
        const double d = c - s[i].cy();
        if ((int)i == center || std::fabs(d) <= dead) continue;
        out[i] = d > 0 ? d / up : d / down;
    }
    return out;
}

// Height for a window, -1..1, blended across screens like windowPan.
inline double windowHeight(const std::vector<Box>& s, int center, const Box& w, double strength) {
    const auto pos = screenHeights(s, center);
    double area = 0, sum = 0;
    for (size_t i = 0; i < s.size(); i++) {
        const double ow = std::min(w.r, s[i].r) - std::max(w.l, s[i].l);
        const double oh = std::min(w.b, s[i].b) - std::max(w.t, s[i].t);
        if (ow <= 0 || oh <= 0) continue;
        area += ow * oh;
        sum += ow * oh * pos[i];
    }
    return area <= 0 ? 0 : sum / area * std::clamp(strength, 0.0, 1.0);
}

// Pan for a window, -1..1. A window that straddles two screens gets a blend
// weighted by how much of it is on each, so dragging it across sounds smooth.
//   strength: how far side screens pull the sound (0..1)
//   sway:     how much position *within* a screen matters (0..1)
inline double windowPan(const std::vector<Box>& s, int center, const Box& w,
                        double strength, double sway) {
    const auto pos = screenPositions(s, center);
    double area = 0, pan = 0;
    for (size_t i = 0; i < s.size(); i++) {
        const double ow = std::min(w.r, s[i].r) - std::max(w.l, s[i].l);
        const double oh = std::min(w.b, s[i].b) - std::max(w.t, s[i].t);
        if (ow <= 0 || oh <= 0) continue;
        double p = pos[i];
        if (sway > 0 && s[i].w() > 0) {
            const double within = (w.cx() - s[i].cx()) / (s[i].w() / 2.0);
            p += sway * std::clamp(within, -1.0, 1.0);
        }
        area += ow * oh;
        pan += ow * oh * std::clamp(p, -1.0, 1.0);
    }
    if (area <= 0) return 0;
    return std::clamp(pan / area, -1.0, 1.0) * std::clamp(strength, 0.0, 1.0);
}

// Constant-power ratio between the ears, scaled so the near ear stays at full
// volume. That way sound in the center is never quieter than without the app.
struct Gains { float left, right; };
inline Gains panGains(double pan) {
    pan = std::clamp(pan, -1.0, 1.0);
    const double far_ = std::fabs(pan) >= 1.0 ? 0.0
                      : std::tan((1.0 - std::fabs(pan)) * 0.7853981633974483);
    return pan < 0 ? Gains{1.f, (float)far_}
         : pan > 0 ? Gains{(float)far_, 1.f} : Gains{1.f, 1.f};
}

// -1 = left speaker, 1 = right, 0 = center/sub, for the usual Windows layouts.
inline int channelSide(unsigned ch, unsigned count) {
    if (count < 2) return 0;
    if (ch < 2) return ch == 0 ? -1 : 1;
    if (count == 4) return ch == 2 ? -1 : 1;
    if (count >= 6 && ch >= 4) return ch % 2 == 0 ? -1 : 1;
    return 0;
}
