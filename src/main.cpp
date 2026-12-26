// ScreenPan: settings window (Direct2D) and tray icon.
#include "engine.h"
#include <windowsx.h>
#include <d2d1.h>
#include <dwmapi.h>
#include <dwrite.h>
#include <shellapi.h>
#include <shlobj.h>
#include <functional>
#include "../res/resource.h"

static const wchar_t* APP = L"ScreenPan";
static const wchar_t* CLASS_NAME = L"ScreenPanWindow";
static const wchar_t* RUN_KEY = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
enum { WM_TRAY = WM_APP + 1, WM_SHOWME, TIMER_LIVE = 1, TIMER_SAVE, CMD_OPEN = 100, CMD_TOGGLE, CMD_QUIT };

// ---------- settings ----------
static Settings cfg;

static std::wstring iniPath() {
    wchar_t dir[MAX_PATH];
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, dir))) return L"screenpan.ini";
    std::wstring p = std::wstring(dir) + L"\\ScreenPan";
    CreateDirectoryW(p.c_str(), nullptr);
    p += L"\\settings.ini";
    // A UTF-16 marker makes Windows store non-English names correctly.
    HANDLE f = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE) { DWORD n; WriteFile(f, "\xFF\xFE", 2, &n, nullptr); CloseHandle(f); }
    return p;
}

static void loadSettings() {
    const std::wstring p = iniPath();
    auto num = [&](const wchar_t* k, int d, int lo, int hi) {
        return std::clamp((int)GetPrivateProfileIntW(APP, k, d, p.c_str()), lo, hi);
    };
    cfg.enabled = num(L"Enabled", 1, 0, 1);
    cfg.strength = num(L"Strength", 80, 0, 100);
    cfg.sway = num(L"Sway", 0, 0, 100);
    cfg.glide = num(L"Glide", 120, 0, 500);
    cfg.spatial = num(L"SpatialSound", 1, 0, 1);
    cfg.stick = num(L"StickToWindow", 1, 0, 1);
    std::vector<wchar_t> buf(16384);
    GetPrivateProfileStringW(APP, L"CenterScreen", L"", buf.data(), (DWORD)buf.size(), p.c_str());
    cfg.center = buf.data();
    GetPrivateProfileStringW(APP, L"Excluded", L"", buf.data(), (DWORD)buf.size(), p.c_str());
    std::wstring all = buf.data(), one;
    for (wchar_t c : all + L"|") {
        if (c == L'|') { if (!one.empty()) cfg.excluded.insert(one); one.clear(); } else one += c;
    }
}

static void saveSettings() {
    const std::wstring p = iniPath();
    auto put = [&](const wchar_t* k, const std::wstring& v) { WritePrivateProfileStringW(APP, k, v.c_str(), p.c_str()); };
    put(L"Enabled", std::to_wstring(cfg.enabled));
    put(L"Strength", std::to_wstring(cfg.strength));
    put(L"Sway", std::to_wstring(cfg.sway));
    put(L"Glide", std::to_wstring(cfg.glide));
    put(L"SpatialSound", std::to_wstring(cfg.spatial));
    put(L"StickToWindow", std::to_wstring(cfg.stick));
    put(L"CenterScreen", cfg.center);
    std::wstring all;
    for (auto& e : cfg.excluded) all += (all.empty() ? L"" : L"|") + e;
    put(L"Excluded", all);
}

static bool startsWithWindows() {
    return RegGetValueW(HKEY_CURRENT_USER, RUN_KEY, APP, RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
}
static void setStartsWithWindows(bool on) {
    if (!on) { RegDeleteKeyValueW(HKEY_CURRENT_USER, RUN_KEY, APP); return; }
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    const std::wstring v = L"\"" + std::wstring(path) + L"\" --tray";
    RegSetKeyValueW(HKEY_CURRENT_USER, RUN_KEY, APP, REG_SZ, v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
}

// ---------- drawing ----------
struct Theme { bool dark; D2D1_COLOR_F bg, card, line, text, dim, track, accent, onAccent, warnBg; };
struct Hit {
    std::wstring id;
    D2D1_RECT_F r;
    std::function<void()> click;            // buttons and toggles
    std::function<void(int)> slide;         // sliders: receives the new value
    int lo = 0, hi = 0, value = 0, step = 5;
};

static HWND g_wnd;
static HICON g_iconOn, g_iconOff;
static ID2D1Factory* d2d;
static IDWriteFactory* dw;
static ID2D1HwndRenderTarget* rt;
static ID2D1SolidColorBrush* brush;
static IDWriteTextFormat *fTitle, *fBody, *fSmall, *fHead;
static Theme th;
static std::vector<Hit> hits;
static std::wstring hot, focusId, dragging;
static bool showFocus, autoStart;
static float scrollY, contentH;
static UINT dpi = 96;
static UINT msgTaskbar;

static D2D1_COLOR_F rgb(UINT c, float a = 1) {
    return {((c >> 16) & 255) / 255.f, ((c >> 8) & 255) / 255.f, (c & 255) / 255.f, a};
}
static D2D1_RECT_F box(float x, float y, float w, float h) { return {x, y, x + w, y + h}; }

static float luminance(D2D1_COLOR_F c) {
    auto f = [](float v) { return v <= .03928f ? v / 12.92f : std::pow((v + .055f) / 1.055f, 2.4f); };
    return .2126f * f(c.r) + .7152f * f(c.g) + .0722f * f(c.b);
}

static void loadTheme() {
    DWORD light = 1, accent = 0xFFD47800, n = sizeof(DWORD);   // accent is stored as ABGR
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &n);
    n = sizeof(DWORD);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", RRF_RT_REG_DWORD, nullptr, &accent, &n);
    D2D1_COLOR_F a = {(accent & 255) / 255.f, ((accent >> 8) & 255) / 255.f, ((accent >> 16) & 255) / 255.f, 1};
    // Nudge the system accent until it is readable against the window.
    for (int i = 0; i < 12; i++) {
        const float l = luminance(a);
        if (light ? l < .22f : l > .24f) break;
        const float to = light ? 0.f : 1.f;
        a = {a.r + (to - a.r) * .12f, a.g + (to - a.g) * .12f, a.b + (to - a.b) * .12f, 1};
    }
    if (light) th = {false, rgb(0xF3F3F3), rgb(0xFFFFFF), rgb(0xDEDEDE), rgb(0x1B1B1B), rgb(0x5E5E5E), rgb(0x8A8A8A), a, {}, rgb(0xFFF1CC)};
    else th = {true, rgb(0x202020), rgb(0x2B2B2B), rgb(0x3D3D3D), rgb(0xF5F5F5), rgb(0xB4B4B4), rgb(0x8E8E8E), a, {}, rgb(0x4A3B12)};
    th.onAccent = luminance(a) > .2f ? rgb(0x101010) : rgb(0xFFFFFF);
    BOOL dark = th.dark;
    DwmSetWindowAttribute(g_wnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
    COLORREF cap = th.dark ? RGB(0x20, 0x20, 0x20) : RGB(0xF3, 0xF3, 0xF3);
    DwmSetWindowAttribute(g_wnd, 35 /* DWMWA_CAPTION_COLOR */, &cap, sizeof cap);
}

static IDWriteTextFormat* font(float size, DWRITE_FONT_WEIGHT w) {
    IDWriteTextFormat* f = nullptr;
    dw->CreateTextFormat(L"Segoe UI", nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &f);
    if (f) {
        f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        DWRITE_TRIMMING t{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        IDWriteInlineObject* dots = nullptr;
        dw->CreateEllipsisTrimmingSign(f, &dots);
        f->SetTrimming(&t, dots);
        if (dots) dots->Release();
    }
    return f;
}

enum Align { LEFT, CENTER, RIGHT };
static void text(const std::wstring& s, IDWriteTextFormat* f, D2D1_RECT_F r, D2D1_COLOR_F c, Align a = LEFT, bool wrap = false) {
    f->SetTextAlignment(a == LEFT ? DWRITE_TEXT_ALIGNMENT_LEADING : a == RIGHT ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_CENTER);
    f->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    brush->SetColor(c);
    rt->DrawText(s.c_str(), (UINT32)s.size(), f, r, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}
static void fill(D2D1_RECT_F r, float rad, D2D1_COLOR_F c) { brush->SetColor(c); rt->FillRoundedRectangle({r, rad, rad}, brush); }
static void stroke(D2D1_RECT_F r, float rad, D2D1_COLOR_F c, float w = 1) {
    brush->SetColor(c);
    rt->DrawRoundedRectangle({{r.left + w / 2, r.top + w / 2, r.right - w / 2, r.bottom - w / 2}, rad, rad}, brush, w);
}
static void dot(float x, float y, float rad, D2D1_COLOR_F c) { brush->SetColor(c); rt->FillEllipse({{x, y}, rad, rad}, brush); }

static void focusRing(const std::wstring& id, D2D1_RECT_F r, float rad) {
    if (showFocus && focusId == id) stroke({r.left - 3, r.top - 3, r.right + 3, r.bottom + 3}, rad + 3, th.text, 2);
}

static void changed() {
    engine::update(cfg);
    SetTimer(g_wnd, TIMER_SAVE, 400, nullptr);
    InvalidateRect(g_wnd, nullptr, FALSE);
}

static void updateTray(DWORD op) {
    NOTIFYICONDATAW n{};
    n.cbSize = sizeof n;
    n.hWnd = g_wnd;
    n.uID = 1;
    n.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    n.uCallbackMessage = WM_TRAY;
    n.hIcon = cfg.enabled ? g_iconOn : g_iconOff;
    lstrcpyW(n.szTip, cfg.enabled ? L"ScreenPan: on" : L"ScreenPan: off");
    Shell_NotifyIconW(op, &n);
}

static void toggleEnabled() { cfg.enabled = !cfg.enabled; changed(); updateTray(NIM_MODIFY); }

static void toggle(const std::wstring& id, float right, float midY, bool on, std::function<void()> f, D2D1_RECT_F row) {
    const auto r = box(right - 40, midY - 10, 40, 20);
    if (on) fill(r, 10, th.accent);
    else { fill(r, 10, hot == id ? th.line : th.card); stroke(r, 10, th.track); }
    dot(on ? r.right - 10 : r.left + 10, midY, hot == id ? 7.f : 6.f, on ? th.onAccent : th.track);
    focusRing(id, r, 10);
    hits.push_back({id, row, f, nullptr});
}

static void slider(const std::wstring& id, float x, float y, float w, const std::wstring& label, const std::wstring& note,
                   int value, int lo, int hi, int step, const std::wstring& shown, std::function<void(int)> f) {
    text(label, fBody, box(x, y, w - 70, 20), th.text);
    text(shown, fBody, box(x + w - 90, y, 90, 20), th.text, RIGHT);
    text(note, fSmall, box(x, y + 20, w, 18), th.dim);
    const float ty = y + 54, left = x + 9, span = w - 18, at = left + span * (value - lo) / (hi - lo);
    fill(box(x, ty - 2, w, 4), 2, th.track);
    fill(box(x, ty - 2, at - x, 4), 2, th.accent);
    dot(at, ty, 10, th.card);
    brush->SetColor(th.track);
    rt->DrawEllipse({{at, ty}, 9.5f, 9.5f}, brush, 1);
    dot(at, ty, hot == id || dragging == id ? 7.f : 5.5f, th.accent);
    focusRing(id, box(at - 10, ty - 10, 20, 20), 10);
    hits.push_back({id, box(x, ty - 14, w, 28), nullptr, f, lo, hi, value, step});
}

static std::wstring panLabel(double p) {
    const int v = (int)std::lround(std::fabs(p) * 100);
    return !v ? L"Center" : (p < 0 ? L"Left " : L"Right ") + std::to_wstring(v) + L"%";
}

static std::wstring placeLabel(double pan, double height) {
    const std::wstring up = height > .005 ? L"Above" : height < -.005 ? L"Below" : L"";
    if (up.empty()) return panLabel(pan);
    return std::fabs(pan) < .005 ? up : panLabel(pan) + (height > 0 ? L", above" : L", below");
}

// The windows that are playing sound, where they really are on this screen and
// to scale.
static void drawWindows(const Snapshot& s, const Box& screen, D2D1_RECT_F r, bool center) {
    const float kx = (r.right - r.left) / screen.w(), ky = (r.bottom - r.top) / screen.h();
    D2D1_COLOR_F tint = !center ? th.text : luminance(th.onAccent) > .5f ? rgb(0x000000) : rgb(0xFFFFFF);
    for (auto& a : s.apps) {
        if (!a.playing || !a.placed || a.excluded) continue;
        const D2D1_RECT_F w = {r.left + std::max(0, a.window.l - screen.l) * kx, r.top + std::max(0, a.window.t - screen.t) * ky,
                               r.right - std::max(0, screen.r - a.window.r) * kx, r.bottom - std::max(0, screen.b - a.window.b) * ky};
        if (w.right - w.left < 2 || w.bottom - w.top < 2) continue;
        tint.a = center ? .24f : .12f;
        fill(w, 5, tint);
        tint.a = .5f;
        stroke(w, 5, tint);
    }
}

static void drawMap(const Snapshot& s, float x, float y, float w, float h) {
    if (s.screens.empty()) return;
    std::vector<Box> all;
    for (auto& m : s.screens) all.push_back(m.box);
    Box u = all[0];
    for (auto& b : all) u = {std::min(u.l, b.l), std::min(u.t, b.t), std::max(u.r, b.r), std::max(u.b, b.b)};
    const float labelH = 40, k = std::min(w / u.w(), (h - labelH) / u.h());
    const float ox = x + (w - u.w() * k) / 2, oy = y + (h - labelH - u.h() * k) / 2;
    const int center = engine::centerIndex(s.screens, cfg.center);
    const auto pos = screenPositions(all, center), high = screenHeights(all, center);
    for (size_t i = 0; i < all.size(); i++) {
        const auto r = box(ox + (all[i].l - u.l) * k + 3, oy + (all[i].t - u.t) * k + 3, all[i].w() * k - 6, all[i].h() * k - 6);
        const std::wstring id = L"screen" + std::to_wstring(i);
        const bool c = (int)i == center;
        fill(r, 6, c ? th.accent : hot == id ? th.line : th.bg);
        drawWindows(s, all[i], r, c);
        if (!c) stroke(r, 6, th.track);
        // Labels go under the screen, or inside it when another screen is stacked below.
        bool below = false;
        for (auto& o : all) below |= o.t >= all[i].b - 8 && o.l < all[i].r && o.r > all[i].l;
        const float ly = below ? (r.top + r.bottom) / 2 - 20 : r.bottom + 5;
        const auto ink = below && c ? th.onAccent : th.text;
        text(c ? L"Center" : placeLabel(pos[i] * cfg.strength / 100, cfg.spatial ? high[i] * cfg.strength / 100 : 0), fHead, {r.left, ly, r.right, ly + 20}, ink, CENTER);
        text(s.screens[i].primary ? L"Primary screen" : L"Side screen", fSmall, {r.left, ly + 19, r.right, ly + 36}, below && c ? ink : th.dim, CENTER);
        focusRing(id, r, 6);
        const Screen pick = s.screens[i];
        hits.push_back({id, r, [pick] { cfg.center = pick.primary ? L"" : pick.device; changed(); }, nullptr});
    }
}

static void draw() {
    if (!rt) {
        RECT c;
        GetClientRect(g_wnd, &c);
        auto p = D2D1::RenderTargetProperties();
        p.dpiX = p.dpiY = (float)dpi;
        if (FAILED(d2d->CreateHwndRenderTarget(p, D2D1::HwndRenderTargetProperties(g_wnd, D2D1::SizeU(c.right, c.bottom)), &rt))) return;
        rt->CreateSolidColorBrush(D2D1::ColorF(0), &brush);
    }
    const Snapshot s = engine::snapshot();
    hits.clear();
    rt->BeginDraw();
    rt->Clear(th.bg);
    const auto size = rt->GetSize();
    const float M = 20, P = 16, w = size.width - 2 * M, ix = M + P, iw = w - 2 * P;
    float y = 14 - scrollY;
    auto card = [&](float h) { fill(box(M, y, w, h), 8, th.card); stroke(box(M, y, w, h), 8, th.line); };

    text(cfg.enabled ? L"On" : L"Off", fTitle, box(M, y, w - 60, 34), th.text);
    toggle(L"enabled", M + w, y + 17, cfg.enabled, toggleEnabled, box(M, y, w, 34));
    y += 46;

    if (s.conflict || s.audioError) {
        fill(box(M, y, w, 48), 8, th.warnBg);
        text(s.conflict ? L"WinPan X.2 is running too. Quit it from the tray, or the two apps will fight over the sound."
                        : L"Can't reach Windows audio right now. Still trying.",
             fSmall, box(ix, y + 4, iw, 40), th.text, LEFT, true);
        y += 58;
    }

    card(216);
    text(L"Center screen", fHead, box(ix, y + 12, iw, 20), th.text);
    text(L"Sound is even here. Click a screen to change it.", fSmall, box(ix, y + 32, iw, 18), th.dim);
    drawMap(s, ix, y + 60, iw, 142);
    y += 228;

    card(252);
    slider(L"strength", ix, y + 12, iw, L"Side screen strength", L"How far sound moves toward a side screen",
           cfg.strength, 0, 100, 5, std::to_wstring(cfg.strength) + L"%", [](int v) { cfg.strength = v; });
    slider(L"sway", ix, y + 90, iw, L"Movement within a screen", L"At 0%, only the screen matters, not the spot on it",
           cfg.sway, 0, 100, 5, std::to_wstring(cfg.sway) + L"%", [](int v) { cfg.sway = v; });
    slider(L"glide", ix, y + 168, iw, L"Glide", L"How gradually sound follows a window",
           cfg.glide, 0, 500, 20, cfg.glide ? std::to_wstring(cfg.glide) + L" ms" : L"Instant", [](int v) { cfg.glide = v; });
    y += 264;

    const float appsH = 44 + (s.apps.empty() ? 40.f : 44.f * s.apps.size() + 4);
    card(appsH);
    text(L"Apps", fHead, box(ix, y + 12, iw, 20), th.text);
    if (s.apps.empty()) text(L"Apps show up here once they play sound.", fSmall, box(ix, y + 42, iw, 20), th.dim);
    float ay = y + 40;
    for (auto& a : s.apps) {
        const std::wstring exe = a.exe;
        text(a.name, fBody, box(ix, ay + 3, iw - 56, 20), th.text);
        text(a.excluded ? L"Left alone" : !cfg.enabled ? L"Paused" : (!a.playing ? L"Quiet, " : a.spatial ? L"Playing in 3D, " : L"Playing, ") +
             (a.placed ? placeLabel(a.pan, a.spatial ? a.height : 0) : std::wstring(L"no window")), fSmall, box(ix, ay + 22, iw - 56, 17), th.dim);
        toggle(L"app:" + exe, ix + iw, ay + 22, !a.excluded, [exe] {
            if (!cfg.excluded.erase(exe)) cfg.excluded.insert(exe);
            changed();
        }, box(ix, ay, iw, 44));
        ay += 44;
    }
    y += appsH + 12;

    card(164);
    text(L"3D sound", fBody, box(ix, y + 9, iw - 56, 20), th.text);
    text(L"Adds timing and tone, not just volume. Best on headphones", fSmall, box(ix, y + 28, iw - 50, 17), th.dim);
    toggle(L"spatial", ix + iw, y + 28, cfg.spatial, [] { cfg.spatial = !cfg.spatial; changed(); }, box(ix, y + 4, iw, 48));
    text(L"Stay with one window", fBody, box(ix, y + 61, iw - 56, 20), th.text);
    text(L"Browser sound follows the window it started in", fSmall, box(ix, y + 80, iw - 50, 17), th.dim);
    toggle(L"stick", ix + iw, y + 80, cfg.stick, [] { cfg.stick = !cfg.stick; changed(); }, box(ix, y + 56, iw, 48));
    text(L"Start with Windows", fBody, box(ix, y + 113, iw - 56, 20), th.text);
    text(L"Opens quietly in the tray", fSmall, box(ix, y + 132, iw - 56, 17), th.dim);
    toggle(L"startup", ix + iw, y + 132, autoStart, [] {
        setStartsWithWindows(!autoStart);
        autoStart = startsWithWindows();
        InvalidateRect(g_wnd, nullptr, FALSE);
    }, box(ix, y + 108, iw, 48));
    y += 176;

    contentH = y + scrollY + 6;
    const float maxS = std::max(0.f, contentH - size.height);
    if (maxS > 0) {
        const float bar = std::max(30.f, size.height * size.height / contentH);
        fill(box(size.width - 7, 3 + (size.height - bar - 6) * scrollY / maxS, 3, bar), 1.5f, th.track);
    }
    if (rt->EndDraw() == (HRESULT)D2DERR_RECREATE_TARGET) {
        brush->Release(); rt->Release(); brush = nullptr; rt = nullptr;
        InvalidateRect(g_wnd, nullptr, FALSE);
    }
    if (scrollY > maxS) { scrollY = maxS; InvalidateRect(g_wnd, nullptr, FALSE); }
}

// ---------- input ----------
static Hit* find(const std::wstring& id) { for (auto& h : hits) if (h.id == id) return &h; return nullptr; }
static Hit* at(float x, float y) {
    for (auto& h : hits) if (x >= h.r.left && x < h.r.right && y >= h.r.top && y < h.r.bottom) return &h;
    return nullptr;
}
static void setSlider(Hit h, int v) {
    v = std::clamp(v, h.lo, h.hi);
    if (v != h.value) { h.slide(v); changed(); }
}
static void dragTo(float x) {
    Hit* h = find(dragging);
    if (!h) return;
    const float f = (x - h->r.left - 9) / (h->r.right - h->r.left - 18);
    setSlider(*h, h->lo + (int)std::lround(std::clamp(f, 0.f, 1.f) * (h->hi - h->lo) / h->step) * h->step);
}
static void scrollBy(float d) {
    RECT c;
    GetClientRect(g_wnd, &c);
    scrollY = std::clamp(scrollY + d, 0.f, std::max(0.f, contentH - c.bottom * 96.f / dpi));
    InvalidateRect(g_wnd, nullptr, FALSE);
}
static void onKey(WPARAM k) {
    showFocus = true;
    if (k == VK_ESCAPE) { ShowWindow(g_wnd, SW_HIDE); return; }
    if (k == VK_TAB && !hits.empty()) {
        int i = -1, n = (int)hits.size();
        for (int j = 0; j < n; j++) if (hits[j].id == focusId) i = j;
        const bool back = GetKeyState(VK_SHIFT) < 0;
        i = i < 0 ? (back ? n - 1 : 0) : (i + (back ? n - 1 : 1)) % n;
        focusId = hits[i].id;
        RECT c;
        GetClientRect(g_wnd, &c);
        const float h = c.bottom * 96.f / dpi;
        if (hits[i].r.top < 10) scrollBy(hits[i].r.top - 60);
        else if (hits[i].r.bottom > h - 10) scrollBy(hits[i].r.bottom - h + 60);
    } else if (Hit* p = find(focusId)) {
        Hit h = *p;
        if (h.slide && (k == VK_LEFT || k == VK_DOWN)) setSlider(h, h.value - h.step);
        else if (h.slide && (k == VK_RIGHT || k == VK_UP)) setSlider(h, h.value + h.step);
        else if (h.click && (k == VK_SPACE || k == VK_RETURN)) h.click();
    }
    InvalidateRect(g_wnd, nullptr, FALSE);
}

static void showWindow() {
    ShowWindow(g_wnd, IsIconic(g_wnd) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(g_wnd);
    SetTimer(g_wnd, TIMER_LIVE, 40, nullptr);
}

static void trayMenu() {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, CMD_OPEN, L"Open settings");
    AppendMenuW(m, MF_STRING | (cfg.enabled ? MF_CHECKED : 0), CMD_TOGGLE, L"On");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CMD_QUIT, L"Quit");
    SetMenuDefaultItem(m, CMD_OPEN, FALSE);
    POINT p;
    GetCursorPos(&p);
    SetForegroundWindow(g_wnd);
    const int c = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, g_wnd, nullptr);
    DestroyMenu(m);
    if (c == CMD_OPEN) showWindow();
    if (c == CMD_TOGGLE) toggleEnabled();
    if (c == CMD_QUIT) DestroyWindow(g_wnd);
}

static LRESULT CALLBACK wndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == msgTaskbar && m) { updateTray(NIM_ADD); return 0; }
    const float mx = GET_X_LPARAM(l) * 96.f / dpi, my = GET_Y_LPARAM(l) * 96.f / dpi;
    switch (m) {
    case WM_PAINT: { PAINTSTRUCT p; BeginPaint(h, &p); draw(); EndPaint(h, &p); return 0; }
    case WM_ERASEBKGND: return 1;
    case WM_SIZE:
        if (rt) rt->Resize(D2D1::SizeU(LOWORD(l), HIWORD(l)));
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_GETMINMAXINFO: {
        auto* i = reinterpret_cast<MINMAXINFO*>(l);
        i->ptMinTrackSize = {MulDiv(400, dpi, 96), MulDiv(420, dpi, 96)};
        i->ptMaxTrackSize.x = MulDiv(620, dpi, 96);
        return 0;
    }
    case WM_DPICHANGED: {
        dpi = HIWORD(w);
        if (rt) rt->SetDpi((float)dpi, (float)dpi);
        auto* r = reinterpret_cast<RECT*>(l);
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_SETTINGCHANGE: loadTheme(); InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_TIMER:
        if (w == TIMER_SAVE) { KillTimer(h, TIMER_SAVE); saveSettings(); }
        else if (!IsWindowVisible(h)) KillTimer(h, TIMER_LIVE);
        else if (!IsIconic(h)) InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_LBUTTONDOWN:
        showFocus = false;
        if (Hit* p = at(mx, my)) {
            focusId = p->id;
            if (p->slide) { dragging = p->id; SetCapture(h); dragTo(mx); }
            else { auto f = p->click; f(); }
        }
        return 0;
    case WM_MOUSEMOVE: {
        if (!dragging.empty()) { dragTo(mx); return 0; }
        Hit* p = at(mx, my);
        const std::wstring now = p ? p->id : L"";
        if (now != hot) { hot = now; InvalidateRect(h, nullptr, FALSE); }
        TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, h, 0};
        TrackMouseEvent(&t);
        return 0;
    }
    case WM_MOUSELEAVE: hot.clear(); InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_LBUTTONUP: if (!dragging.empty()) ReleaseCapture(); return 0;
    case WM_CAPTURECHANGED: dragging.clear(); InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_MOUSEWHEEL: scrollBy(-GET_WHEEL_DELTA_WPARAM(w) * 0.6f); return 0;
    case WM_KEYDOWN: onKey(w); return 0;
    case WM_SHOWME: showWindow(); return 0;
    case WM_COMMAND: if (LOWORD(w) == CMD_QUIT) DestroyWindow(h); return 0;   // sent by the installer
    case WM_TRAY:
        if (l == WM_LBUTTONUP) showWindow();
        if (l == WM_RBUTTONUP) trayMenu();
        return 0;
    case WM_CLOSE: ShowWindow(h, SW_HIDE); return 0;        // keeps running in the tray
    case WM_ENDSESSION: if (w) { saveSettings(); engine::stop(); } return 0;
    case WM_DESTROY:
        updateTray(NIM_DELETE);
        saveSettings();
        engine::stop();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

#ifdef SELFTEST
void selftestStart(HWND);
#endif

// A second copy of ScreenPan that waits for the first to end. Apps playing in 3D
// are turned down at the source, so if ScreenPan is killed this turns them back up.
static void startGuard() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring line = L"\"" + std::wstring(path) + L"\" --guard " + std::to_wstring(GetCurrentProcessId());
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(path, &line[0], nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR args, int) {
    if (const wchar_t* g = wcsstr(args, L"--guard ")) {
        if (HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, wcstoul(g + 8, nullptr, 10))) {
            WaitForSingleObject(p, INFINITE);
            CloseHandle(p);
        }
        engine::restoreAfterCrash();
        return 0;
    }
    HANDLE once = CreateMutexW(nullptr, TRUE, L"ScreenPan.SingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND other = FindWindowW(CLASS_NAME, nullptr)) {
            AllowSetForegroundWindow(ASFW_ANY);
            PostMessageW(other, WM_SHOWME, 0, 0);
        }
        return 0;
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2d)) ||
        FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&dw))) {
        MessageBoxW(nullptr, L"ScreenPan couldn't start its graphics. Try updating your display driver.", APP, MB_ICONERROR);
        return 1;
    }
    fTitle = font(22, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    fHead = font(14, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    fBody = font(14, DWRITE_FONT_WEIGHT_NORMAL);
    fSmall = font(12, DWRITE_FONT_WEIGHT_NORMAL);
    loadSettings();
    autoStart = startsWithWindows();
    if (autoStart) setStartsWithWindows(true);               // follow the .exe if it was moved

    const int small_ = GetSystemMetrics(SM_CXSMICON), big = GetSystemMetrics(SM_CXICON);
    g_iconOn = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_ON), IMAGE_ICON, small_, small_, 0);
    g_iconOff = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_OFF), IMAGE_ICON, small_, small_, 0);
    WNDCLASSEXW c{};
    c.cbSize = sizeof c;
    c.lpfnWndProc = wndProc;
    c.hInstance = inst;
    c.hIcon = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_ON), IMAGE_ICON, big, big, 0);
    c.hIconSm = g_iconOn;
    c.hCursor = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW);
    c.lpszClassName = CLASS_NAME;
    RegisterClassExW(&c);
    msgTaskbar = RegisterWindowMessageW(L"TaskbarCreated");

    dpi = GetDpiForSystem();
    RECT work;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const int ww = MulDiv(460, dpi, 96), wh = std::min((int)MulDiv(860, dpi, 96), (int)(work.bottom - work.top) - 40);
    g_wnd = CreateWindowExW(0, CLASS_NAME, APP, WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX,
                            work.left + (work.right - work.left - ww) / 2, work.top + (work.bottom - work.top - wh) / 2,
                            ww, wh, nullptr, nullptr, inst, nullptr);
    if (!g_wnd) return 1;
    loadTheme();
    updateTray(NIM_ADD);
    startGuard();
    engine::start(cfg);
#ifdef SELFTEST
    selftestStart(g_wnd);
#endif
    if (!wcsstr(args, L"--tray")) showWindow();

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    CloseHandle(once);
    return 0;
}
