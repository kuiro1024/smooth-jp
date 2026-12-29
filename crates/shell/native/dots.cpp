// The window buttons of a Mac on programs that draw their own title bar.
//
// `smooth --dots` runs this in a process of its own, so nothing that goes wrong here reaches the shell. Nothing is
// loaded into other programs. The buttons are drawn in small windows of ours:
//  * programs that draw their own title bar get a child window, so Windows moves and animates both as one. It is drawn
//    with DirectComposition, because Edge, Discord and others cover ordinary child windows.
//  * store apps such as Calculator, whose symbols lie above every child window, get one that floats above and follows.
//    Their maximize animation is off meanwhile, since Windows would show the buttons of the app during it.
//    The helper in the compositor pins the dots of these to the window itself. Then ours only takes the mouse and draws
//    what changes under it: a window of our own is always ahead of theirs while they are resized.
// Title bars of Windows itself are drawn by the helper in the compositor (refraction/). Where it does not run, they get
// a floating window as well.
// The symbols below are hidden by patches in the colour found beside them: a few pixels, read only on changes.
// Every window has its own thread, so that one frozen program does not disturb the others.
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define NOMINMAX
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#include <algorithm>
using std::max;
using std::min;
#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <objidl.h>
#define GDIPVER 0x0110
#include <gdiplus.h>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <map>
#include <memory>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <uiautomation.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dcomp.h>
#include <d2d1helper.h>

static const UINT WM_POKE = WM_APP + 1, WM_FOUND = WM_APP + 3, WM_DISCOVER = WM_APP + 4;
enum { MINB, MAXB, CLOSEB };
struct Slot {
    bool on = false, enabled = true;
    int l = 0, r = 0;
};  // px left of the window's right edge
struct Layout {
    int std = 0;
    bool ok = false, page = false;  // page: the buttons are part of a web page, as in Discord
    Slot s[3];
    int top = 0, bottom = 0, edge = 0;
    bool operator==(const Layout& o) const {
        for (int i = 0; i < 3; i++) {
            if (s[i].on != o.s[i].on || s[i].enabled != o.s[i].enabled || s[i].l != o.s[i].l || s[i].r != o.s[i].r) {
                return false;
            }
        }
        return std == o.std && ok == o.ok && page == o.page && top == o.top && bottom == o.bottom && edge == o.edge;
    }
};  // edge: visible right edge of the window
struct Overlay {
    HWND target = 0, ctl = 0, wnd = 0;
    bool child = false, noChild = false;
    Layout lay, seen[2];
    RECT rc{};
    UINT dpi = 96;
    bool zoomed = false, arranged = false;
    int hot = -1, down = -1;
    bool shown = false, dirty = true, hidden = true, dragged = false, band = false, instant = false;
    double grow[3] = {1, 1, 1}, glyph = 0, alpha = 0;
    ULONGLONG rescanAt = 0, showAt = 0, sampleAt = 0, sampled = 0, calm = 0, movedAt = 0, stackedAt = 0;  // calm: colours are unreliable until then
    int tries = 0, settle = 0, stacks = 0;
    bool asked = false, haveColor = false;
    ULONGLONG told[2] = {}, toldSize = 0;  // what the compositor knows: place in the normal / maximized window, size of the latter
    UINT toldDpi = 0;
    bool store = false, pinned = false;  // a store app; the compositor draws its dots
    ULONGLONG symbols = 0, pinHost = 0, pinTold[3] = {};  // what it was told about that, and by which number it goes
    bool owned = false, flat = false, stale = false, pressed = false;
    int pushed = 0;
    POINT from{};
    ULONGLONG stackAt = 0;
    int stackN = 0;
    bool still = false, fresh = true, active = false, haveTone[2] = {}, memoUia = false;
    DWORD tones[2][2][2] = {};
    std::wstring key;  // still: we switched the window animation off; tones: colours when inactive / active
    IDCompositionTarget* ct = 0;
    IDCompositionVisual* cv = 0;
    IDCompositionSurface* cs = 0;
    int cw = 0, ch = 0, gen = 0;
    HWND veil = 0;
    IDCompositionTarget* vt = 0;
    IDCompositionVisual* vv = 0;
    IDCompositionSurface* vs = 0;
    int vgen = 0;
    DWORD vcolor = 0;
    ULONGLONG veilUntil = 0;
    std::vector<std::pair<int, ULONGLONG>> widths;  // earlier widths of the window, and until when the app may still show them
    DWORD cand[2][2] = {};
    ULONGLONG candAt = 0;
    int candN = 0;
    int verify = 0;      // so many more looks at a colour that is new: it may have been the animation of another window
    bool again = false;  // a clearly different colour must be read twice before it is used
    DWORD drawn[2][2] = {};
    ULONGLONG drawnAt = 0;  // colour that is on the screen now, and since when
    DWORD tone[2][2] = {};  // title bar colour: [left, right][upper row, lower row]
};
static HINSTANCE g_inst;
static HWND g_main;
static volatile bool g_anim = true;
static bool g_log;
static DWORD g_only;
static std::vector<std::wstring> g_exclude;
static std::mutex g_mx, g_listMx;
static std::map<HWND, HWND> g_live;  // target -> control window of its thread
static thread_local Overlay* tl;

static bool isCloaked(HWND h) {
    DWORD c = 0;
    DwmGetWindowAttribute(h, DWMWA_CLOAKED, &c, sizeof c);
    return c != 0;
}
static bool windowAnimations() {
    ANIMATIONINFO a{sizeof a, 0};
    SystemParametersInfoW(SPI_GETANIMATION, sizeof a, &a, 0);
    return a.iMinAnimate;
}
static std::wstring lower(std::wstring s) {
    for (auto& c : s) {
        c = towlower(c);
    }
    return s;
}
static bool isArranged(HWND h) {
    static auto f = (BOOL(WINAPI*)(HWND))(void*)GetProcAddress(GetModuleHandleW(L"user32"), "IsWindowArranged");
    return f && f(h);
}

// Name of the owning program; accessible=false when it runs with higher rights than we do.
static std::wstring processName(HWND h, bool& accessible) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    accessible = false;
    std::wstring name;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) {
        return name;
    }
    wchar_t b[1024];
    DWORD n = 1024;
    if (QueryFullProcessImageNameW(p, 0, b, &n)) {
        name = b;
        name = lower(name.substr(name.find_last_of(L'\\') + 1));
    }
    auto level = [](HANDLE proc) -> DWORD {
        HANDLE t;
        if (!OpenProcessToken(proc, TOKEN_QUERY, &t)) {
            return 0xffffffff;
        }
        BYTE buf[128];
        DWORD len, r = 0xffffffff;
        if (GetTokenInformation(t, TokenIntegrityLevel, buf, sizeof buf, &len)) {
            PSID s = ((TOKEN_MANDATORY_LABEL*)buf)->Label.Sid;
            r = *GetSidSubAuthority(s, *GetSidSubAuthorityCount(s) - 1);
        }
        CloseHandle(t);
        return r;
    };
    static DWORD mine = level(GetCurrentProcess());
    accessible = level(p) <= mine;
    CloseHandle(p);
    return name;
}

static bool eligible(HWND h) {
    if (!IsWindowVisible(h) || GetAncestor(h, GA_ROOT) != h) {
        return false;
    }
    LONG st = GetWindowLongW(h, GWL_STYLE), ex = GetWindowLongW(h, GWL_EXSTYLE);
    if (!(st & (WS_SYSMENU | WS_THICKFRAME | WS_MINIMIZEBOX)) || (st & WS_CHILD) || (ex & WS_EX_TOOLWINDOW)) {
        return false;
    }
    DWORD pid;
    GetWindowThreadProcessId(h, &pid);
    if (pid == GetCurrentProcessId() || (g_only && pid != g_only)) {
        return false;
    }
    bool acc;
    std::wstring n = processName(h, acc);
    if (!acc) {
        return false;
    }
    // never touch games guarded by anti-cheat software
    for (auto e : {L"valorant-win64-shipping.exe", L"r5apex.exe", L"r5apex_dx12.exe"}) {
        if (n == e) {
            return false;
        }
    }
    if (!g_only) {
        for (auto& e : g_exclude) {
            if (e == n) {
                return false;
            }
        }
    }
    return true;
}

// ---------- apps that paint their own buttons: ask UI Automation, on a worker thread ----------
struct Job {
    HWND h, ctl;
    RECT w;
    UINT dpi;
    bool zoomed;
};
struct Found {
    Layout lay;
    bool zoomed;
    UINT dpi;
    bool uia;
};
static std::deque<Job> g_jobs, g_scans;
static std::condition_variable g_cv, g_scanCv;
static int buttonKind(std::wstring n) {
    n = lower(n);
    static const std::pair<const wchar_t*, int> w[] = {{L"\u9589\u3058\u308b", 2},
                                                       {L"close", 2},
                                                       {L"\u6700\u5c0f\u5316", 0},
                                                       {L"minimi", 0},
                                                       {L"\u6700\u5927\u5316", 1},
                                                       {L"maximi", 1},
                                                       {L"\u5143\u306e\u30b5\u30a4\u30ba", 1},
                                                       {L"\u5143\u306b\u623b\u3059", 1},
                                                       {L"restore", 1}};
    for (auto& k : w) {
        if (!n.compare(0, wcslen(k.first), k.first)) {
            return k.second;
        }
    }
    return -1;
}
static bool inPage(IUIAutomation* ua, IUIAutomationElement* e) {
    IUIAutomationTreeWalker* walk = 0;
    ua->get_ControlViewWalker(&walk);
    bool page = false;
    e->AddRef();
    for (int i = 0; walk && e && !page && i < 40; i++) {
        CONTROLTYPEID type = 0;
        e->get_CurrentControlType(&type);
        page = type == UIA_DocumentControlTypeId;
        IUIAutomationElement* up = 0;
        walk->GetParentElement(e, &up);
        e->Release();
        e = up;
    }
    if (e) {
        e->Release();
    }
    if (walk) {
        walk->Release();
    }
    return page;
}
static Layout findButtons(IUIAutomation* ua, const Job& j) {
    Layout L;
    double s = j.dpi / 96.0;
    IUIAutomationElement* root = 0;
    IUIAutomationElementArray* arr = 0;
    IUIAutomationCondition* c = 0;
    IUIAutomationCacheRequest* cr = 0;
    RECT f = j.w;
    DwmGetWindowAttribute(j.h, DWMWA_EXTENDED_FRAME_BOUNDS, &f, sizeof f);
    VARIANT v;
    v.vt = VT_I4;
    v.lVal = UIA_ButtonControlTypeId;
    ua->CreatePropertyCondition(UIA_ControlTypePropertyId, v, &c);
    ua->CreateCacheRequest(&cr);
    if (cr) {
        cr->AddProperty(UIA_NamePropertyId);
        cr->AddProperty(UIA_BoundingRectanglePropertyId);
    }
    struct B {
        RECT r;
        int kind;
    };
    std::vector<B> bs;
    LONG closeRight = LONG_MIN;
    if (c && cr && SUCCEEDED(ua->ElementFromHandle(j.h, &root)) && root && SUCCEEDED(root->FindAllBuildCache(TreeScope_Descendants, c, cr, &arr)) &&
        arr) {
        int n = 0;
        arr->get_Length(&n);
        for (int i = 0; i < n; i++) {
            IUIAutomationElement* e = 0;
            arr->GetElement(i, &e);
            if (!e) {
                continue;
            }
            RECT r{};
            BSTR nm = 0;
            e->get_CachedBoundingRectangle(&r);
            e->get_CachedName(&nm);
            if (r.right > r.left && r.top < j.w.top + 45 * s && r.right > f.right - 190 * s && r.right <= f.right + 2 && r.right - r.left < 80 * s &&
                r.bottom - r.top < 70 * s) {
                bs.push_back({r, nm ? buttonKind(nm) : -1});
                if (bs.back().kind == CLOSEB && r.right > closeRight) {
                    closeRight = r.right;
                    L.page = inPage(ua, e);
                }
            }
            SysFreeString(nm);
            e->Release();
        }
    }
    if (arr) {
        arr->Release();
    }
    if (root) {
        root->Release();
    }
    if (c) {
        c->Release();
    }
    if (cr) {
        cr->Release();
    }
    RECT got[3]{};
    bool on[3] = {};
    // the right-most match of each kind, so that a tab's own "close" is never picked
    for (auto& b : bs) {
        if (b.kind >= 0 && (!on[b.kind] || b.r.right > got[b.kind].right)) {
            on[b.kind] = true;
            got[b.kind] = b.r;
        }
    }
    if (!on[2] || f.right - got[2].right > 24 * s) {
        return L;
    }
    for (int i = 0; i < 2; i++) {
        if (on[i] && (got[i].right > got[2].left + 4 || abs((got[i].top + got[i].bottom) - (got[2].top + got[2].bottom)) > 8 * s)) {
            on[i] = false;
        }
    }
    if (!on[0] && !on[1]) {
        return L;  // a lone "close" could be anything
    }
    for (int i = 0; i < 3; i++) {
        if (on[i]) {
            L.s[i].on = true;
            L.s[i].l = j.w.right - got[i].left;
            L.s[i].r = j.w.right - got[i].right;
        }
    }
    L.top = max(0L, got[2].top - j.w.top);
    L.bottom = got[2].bottom - j.w.top;
    L.edge = j.w.right - f.right;
    L.ok = L.bottom - L.top > 12 * s && L.top < 24 * s;
    return L;
}
static void worker() {
    CoInitializeEx(0, COINIT_MULTITHREADED);
    IUIAutomation* ua = 0;
    CoCreateInstance(__uuidof(CUIAutomation), 0, CLSCTX_INPROC_SERVER, __uuidof(IUIAutomation), (void**)&ua);
    for (;;) {
        Job j;
        {
            std::unique_lock<std::mutex> l(g_mx);
            g_cv.wait(l, [] { return !g_jobs.empty(); });
            j = g_jobs.front();
            g_jobs.pop_front();
        }
        if (!ua) {
            continue;
        }
        Layout L;
        // The app builds its tree on the first request. The answer holds places on the screen, so it only counts when the
        // window stood still meanwhile, and when a second answer agrees: an app may report old places after a move.
        Layout last;
        for (int i = 0; i < 8 && !L.ok && IsWindow(j.h) && !IsIconic(j.h); i++) {
            if (i) {
                Sleep(last.ok ? 150 : 500);
            }
            RECT after{};
            GetWindowRect(j.h, &j.w);
            Layout got = findButtons(ua, j);
            GetWindowRect(j.h, &after);
            if (!EqualRect(&after, &j.w)) {
                got.ok = false;
            }
            if (got.ok && last.ok && got == last) {
                L = got;
            }
            last = got;
        }
        if (!!IsZoomed(j.h) != j.zoomed) {
            L.ok = false;  // changed meanwhile
        }
        Found* f = new Found{L, j.zoomed, j.dpi, true};
        if (!PostMessageW(j.ctl, WM_FOUND, 0, (LPARAM)f)) {
            delete f;
        }
    }
}
static std::atomic<bool> g_native{false};  // the helper in the compositor draws the buttons of ordinary title bars
static std::atomic<ULONGLONG> g_pins{0};     // it can also draw those of store apps; a new number each time it starts to
static Layout scan(HWND h, const RECT& w, UINT dpi);
// Questions to other programs are asked here, so that a slow answer never stalls the drawing.
static void scanner() {
    for (;;) {
        Job j;
        {
            std::unique_lock<std::mutex> l(g_mx);
            g_scanCv.wait(l, [] { return !g_scans.empty(); });
            j = g_scans.front();
            g_scans.pop_front();
        }
        if (!IsWindow(j.h)) {
            continue;
        }
        GetWindowRect(j.h, &j.w);
        RECT after;
        Layout L = scan(j.h, j.w, j.dpi);
        GetWindowRect(j.h, &after);
        if (after.right - after.left != j.w.right - j.w.left || !!IsZoomed(j.h) != j.zoomed) {
            L.ok = false;  // changed while we were asking
        }
        Found* f = new Found{L, j.zoomed, j.dpi, false};
        if (!PostMessageW(j.ctl, WM_FOUND, 0, (LPARAM)f)) {
            delete f;
        }
    }
}

// Ask the window itself where its buttons are; use what DWM reports where DWM draws them.
static int hit(HWND h, int x, int y, bool& fail) {
    DWORD_PTR r = 0;
    if (!SendMessageTimeoutW(h, WM_NCHITTEST, 0, MAKELPARAM(x, y), SMTO_ABORTIFHUNG | SMTO_BLOCK, 60, &r)) {
        fail = true;
        return 0;
    }
    return (int)(LRESULT)r;
}

static Layout scan(HWND h, const RECT& w, UINT dpi) {
    Layout L;
    double s = dpi / 96.0;
    bool fail = false;
    RECT f = w, b{};
    DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &f, sizeof f);
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi);
    int top = IsZoomed(h) ? max((LONG)w.top, mi.rcWork.top) : f.top, right = min(f.right, w.right);
    LONG st = GetWindowLongW(h, GWL_STYLE);
    POINT c0{0, 0};
    ClientToScreen(h, &c0);
    wchar_t cls[128] = L"";
    GetClassNameW(h, cls, 128);
    bool dwm = (st & WS_CAPTION) == WS_CAPTION && (c0.y - w.top > 24 * s || !wcscmp(cls, L"CabinetWClass"));
    if (dwm && SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CAPTION_BUTTON_BOUNDS, &b, sizeof b)) && b.right - b.left > 20 * s) {
        bool all = st & (WS_MINIMIZEBOX | WS_MAXIMIZEBOX);
        int R = w.right - w.left - b.right;
        double bw = (all ? 47 : 34) * s;
        L.edge = R;
        if (g_log) {
            printf("bounds %ld-%ld R=%d\n", b.left, b.right, R);
        }
        for (int i = 0; i < 3; i++) {
            if (all || i == 2) {
                L.s[i].on = true;
                L.s[i].r = R + (int)lround(bw * (2 - i));
                L.s[i].l = R + (int)lround(bw * (3 - i));
                L.s[i].enabled = i == 2 || (st & (i == MINB ? WS_MINIMIZEBOX : WS_MAXIMIZEBOX));
            }
        }
        L.std = 1;
        L.top = top - w.top;
        L.bottom = b.bottom;
        L.ok = L.bottom - L.top > 12 * s;
        return L;
    }
    const int code[3] = {HTMINBUTTON, HTMAXBUTTON, HTCLOSE};
    int y = top + (int)(14 * s), step = max(2, (int)(3 * s)), limit = (int)(230 * s);
    int lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};
    bool seen[3] = {};
    for (int d = 1; d < limit && right - d > w.left && !fail; d += step) {
        int c = hit(h, right - d, y, fail), i = c == code[0] ? 0 : c == code[1] ? 1 : c == code[2] ? 2 : -1;
        if (i < 0) {
            if (seen[0] || (d > 90 * s && !seen[2])) {
                break;
            }
            continue;
        }
        if (!seen[i]) {
            seen[i] = true;
            lo[i] = d;
        }
        hi[i] = d;
    }
    if (seen[2] && !fail) {
        auto refine = [&](int in, int out, int v) {
            while (abs(in - out) > 1 && !fail) {
                int m = (in + out) / 2;
                (hit(h, right - m, y, fail) == v ? in : out) = m;
            }
            return in;
        };
        for (int i = 0; i < 3; i++) {
            if (seen[i]) {
                lo[i] = lo[i] > 1 ? refine(lo[i], lo[i] - step, code[i]) : 0;
                hi[i] = refine(hi[i], hi[i] + step, code[i]);
                L.s[i].on = true;
                L.s[i].l = hi[i] + (w.right - right);
                L.s[i].r = lo[i] + (w.right - right);
            }
        }
        int cx = right - (lo[2] + hi[2]) / 2, by = y, end = y + (int)(50 * s);
        while (by < end && !fail && hit(h, cx, by + 1, fail) == HTCLOSE) {
            by++;
        }
        L.top = top - w.top;
        L.bottom = by + 1 - w.top;
        L.edge = w.right - right;
        double cw = (hi[2] - lo[2]) / s;
        L.ok = !fail && cw > 18 && cw < 80;
        L.std = g_native && fabs(hi[2] - lo[2] + 1 - 23 * s) <= 2.5 && fabs(lo[2] - 9 * s) <= 4;
    }
    return L;
}

// ---------- drawing (same colours, light and glyphs as the Zen version) ----------
struct Col {
    double r, g, b;
};
static const Col BASE[4] = {{252, 181, 0}, {2, 189, 0}, {245, 82, 73}, {128, 128, 128}},
                 GLOW[4] = {{255, 207, 48}, {82, 198, 59}, {241, 106, 98}, {150, 150, 150}},
                 RIM[4] = {{255, 251, 124}, {176, 250, 146}, {255, 194, 186}, {190, 190, 190}};
static const Gdiplus::ARGB INK[3] = {0x6b3d00, 0x004d00, 0x5c0a05};
static double cl(double v) {
    return v < 0 ? 0 : v > 1 ? 1 : v;
}
static Col mix(Col a, Col b, double t) {
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
}

static void parsePath(Gdiplus::GraphicsPath& p, const char* d) {
    double x = 0, y = 0;
    char cmd = 0;
    Gdiplus::PointF cur;
    auto num = [&]() {
        while (*d == ' ' || *d == ',') {
            d++;
        }
        char* e;
        double v = strtod(d, &e);
        d = e;
        return v;
    };
    while (*d) {
        while (*d == ' ') {
            d++;
        }
        if (isalpha((unsigned char)*d)) {
            cmd = *d++;
        }
        if (cmd == 'Z') {
            p.CloseFigure();
            if (!*d) {
                break;
            }
            continue;
        }
        if (cmd == 'C') {
            double v[6];
            for (double& q : v) {
                q = num();
            }
            p.AddBezier(cur, Gdiplus::PointF(v[0], v[1]), Gdiplus::PointF(v[2], v[3]), Gdiplus::PointF(v[4], v[5]));
            x = v[4];
            y = v[5];
        } else {
            double ox = x, oy = y;
            if (cmd == 'H') {
                x = num();
            } else if (cmd == 'V') {
                y = num();
            } else {
                x = num();
                y = num();
            }
            if (cmd == 'M') {
                p.StartFigure();
                cmd = 'L';
            } else {
                p.AddLine(Gdiplus::PointF(ox, oy), Gdiplus::PointF(x, y));
            }
        }
        cur = Gdiplus::PointF(x, y);
    }
}
static const char* P_MAX =
    "M3.53068 0.433838L15.0933 12.0409C15.0933 12.0409 15.0658 5.35028 15.0658 4.01784C15.0658 1.32095 14.1813 0.433838 11.5378 0.433838C10.6462 "
    "0.433838 3.53068 0.433838 3.53068 0.433838ZM12.4409 15.5378L0.87735 3.93073C0.87735 3.93073 0.905794 10.6214 0.905794 11.9538C0.905794 14.6507 "
    "1.79024 15.5378 4.43291 15.5378C5.32535 15.5378 12.4409 15.5378 12.4409 15.5378Z";
static const char* P_RESTORE = "M8.7 7.3V1.2L14.8 7.3ZM7.3 8.7V14.8L1.2 8.7Z";
static const char* P_CLOSE =
    "M15.7522 4.44381L11.1543 9.04165L15.7494 13.6368C16.0898 13.9771 16.078 14.5407 15.724 14.8947L13.8907 16.728C13.5358 17.0829 12.9731 17.0938 "
    "12.6328 16.7534L8.03766 12.1583L3.44437 16.7507C3.10402 17.091 2.54132 17.0801 2.18645 16.7253L0.273257 14.8121C-0.0807018 14.4572 -0.0925004 "
    "13.8945 0.247845 13.5542L4.84024 8.96087L0.32499 4.44653C-0.0153555 4.10619 -0.00355681 3.54258 0.350402 3.18862L2.18373 1.35529C2.53859 "
    "1.00042 3.1013 0.989533 3.44164 1.32988L7.95689 5.84422L12.5556 1.24638C12.8951 0.906035 13.4587 0.917833 13.8126 1.27179L15.7267 "
    "3.18589C16.0807 3.53985 16.0925 4.10346 15.7522 4.44381Z";

static const double DOT = 14, FIRST = 20, STEP = 23;  // same size and spacing as the Zen version (at 100%)
static const double PATCH = 8, PROBE = 9.5;           // half size of a patch / distance of the colour rows from the glyph centre

struct Box {
    int left, W, H;
    double cx[3], cy;
};  // overlay geometry; left/cx: px left of the window's right edge / px from the overlay's left
static Box boxOf(const Overlay& o) {
    Box b{};
    double s = o.dpi / 96.0;
    int n = 0;
    for (int i = 2; i >= 0; i--) {
        if (o.lay.s[i].on) {
            b.left = max(b.left, max(o.lay.s[i].l, (int)ceil(o.lay.edge + (FIRST + STEP * n + 13) * s)));
            b.cx[i] = o.lay.edge + (FIRST + STEP * n) * s;
            n++;
        }
    }
    b.W = b.left - o.lay.edge;
    b.H = o.lay.bottom - o.lay.top;
    b.cy = b.H / 2.0;
    for (double& c : b.cx) {
        c = b.left - c;
    }
    return b;
}
// What was learned about an app is kept, so that its next window gets the buttons at once.
struct Memo {
    Layout seen[2];
    DWORD tones[2][2][2];
    bool haveTone[2], uia, flat;
};
static std::map<std::wstring, Memo> g_memo;
static std::mutex g_memoMx;
// All store apps run in windows of ApplicationFrameHost: name the app inside, or none while it is not there yet.
static std::wstring appKey(HWND target) {
    bool acc;
    wchar_t c[128] = L"";
    GetClassNameW(target, c, 128);
    HWND app = target;
    if (!wcscmp(c, L"ApplicationFrameWindow")) {
        app = FindWindowExW(target, 0, L"Windows.UI.Core.CoreWindow", 0);
        if (!app) {
            return L"";
        }
    }
    return processName(app, acc) + L"|" + c + L"|" +
           std::to_wstring(GetWindowLongW(target, GWL_STYLE) & (WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX)) + L"|";
}
static void remember(Overlay& o) {
    if (o.key.empty()) {
        o.key = appKey(o.target);
    }
    if (o.key.empty() || !o.lay.ok) {
        return;
    }
    std::lock_guard<std::mutex> l(g_memoMx);
    Memo& m = g_memo[o.key + std::to_wstring(o.dpi)];
    for (int i = 0; i < 2; i++) {
        if (o.seen[i].ok) {
            m.seen[i] = o.seen[i];
        }
        if (o.haveTone[i]) {
            memcpy(m.tones[i], o.tones[i], sizeof m.tones[i]);
            m.haveTone[i] = true;
        }
    }
    m.uia = o.memoUia;
    m.flat = o.flat;
}
static bool recall(Overlay& o) {
    std::lock_guard<std::mutex> l(g_memoMx);
    auto k = g_memo.find(o.key + std::to_wstring(o.dpi));
    if (k == g_memo.end()) {
        return false;
    }
    Memo& m = k->second;
    o.active = GetForegroundWindow() == o.target;
    int a = m.haveTone[o.active] ? o.active : !o.active;
    if (!m.seen[o.zoomed].ok || !m.haveTone[a] || (m.uia && o.rc.right - o.rc.left < 480 * (int)o.dpi / 96)) {
        return false;  // a small splash window of the same app
    }
    for (int i = 0; i < 2; i++) {
        o.seen[i] = m.seen[i];
    }
    memcpy(o.tones, m.tones, sizeof o.tones);
    memcpy(o.haveTone, m.haveTone, sizeof o.haveTone);
    o.lay = o.seen[o.zoomed];
    memcpy(o.tone, o.tones[a], sizeof o.tone);
    o.flat = m.flat;
    return o.haveColor = true;
}

static int diff(DWORD a, DWORD b) {
    int m = 0;
    for (int k = 0; k < 24; k += 8) {
        m = max(m, abs((int)((a >> k) & 255) - (int)((b >> k) & 255)));
    }
    return m;
}
// Read a few title bar pixels away from the dots; false while something covers them.
// A native button that is hovered (red, grey) differs from its surroundings and is ignored.
static bool sample(Overlay& o) {
    Box b = boxOf(o);
    double s = o.dpi / 96.0;
    int y0 = o.rc.top + o.lay.top, ya = max(1, (int)(b.cy - PROBE * s)), yb = min(b.H - 2, (int)(b.cy + PROBE * s)), yc = (int)b.cy;
    int first = o.lay.s[MINB].on ? MINB : o.lay.s[MAXB].on ? MAXB : CLOSEB;
    double dots = 0;
    for (int i = 0; i < 3; i++) {
        if (o.lay.s[i].on) {
            dots = max(dots, b.left - b.cx[i]);
        }
    }
    bool full = o.child && o.flat && o.shown;
    int l = o.lay.s[first].l;  // full: our own patch covers all of the buttons, so only look beside it
    std::vector<int> at;       // px left of the window's right edge, from left to right
    if (full) {
        at.push_back(l + (int)(10 * s));
        at.push_back(l + (int)(6 * s));
    }
    at.push_back(l + (int)(3 * s));  // just outside the button area
    if (!full) {
        for (int i = first; i < CLOSEB; i++) {
            if (o.lay.s[i].on) {
                at.push_back(o.lay.s[i].l - (int)(3 * s));  // inner edge of a native button
            }
        }
    }
    at.push_back(o.lay.edge + (int)(5 * s));  // close to the window edge
    int in = full             ? l - (int)(5 * s)
             : first < CLOSEB ? (l + o.lay.s[first].r) / 2
                              : 0;  // a point inside our patch, to see how the patch really looks
    size_t n = at.size();
    std::vector<DWORD> c[2];
    std::vector<bool> ok(n);
    HDC sc = GetDC(0), dc = CreateCompatibleDC(sc);
    int W = at[0] - at[n - 1] + 1;
    HBITMAP bm = 0;
    HGDIOBJ old = 0;
    DWORD* px = 0;
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), W, -3, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    bool good = W > 0 && (bm = CreateDIBSection(sc, &bi, DIB_RGB_COLORS, (void**)&px, 0, 0));
    if (good) {
        old = SelectObject(dc, bm);
        good = BitBlt(dc, 0, 0, W, 1, sc, o.rc.right - at[0], y0 + ya, SRCCOPY) && BitBlt(dc, 0, 1, W, 1, sc, o.rc.right - at[0], y0 + yb, SRCCOPY) &&
               BitBlt(dc, 0, 2, W, 1, sc, o.rc.right - at[0], y0 + yc, SRCCOPY);
        GdiFlush();
    }
    if (good) {
        for (size_t i = 0; i < n; i++) {
            ok[i] = i == n - 1 ? !full : at[i] > dots + 13 * s;  // out of reach of a dot and its glow
            for (int r = 0; r < 2; r++) {
                c[r].push_back(px[r * W + at[0] - at[i]] & 0xffffff);
                HWND h = WindowFromPoint(POINT{o.rc.right - at[i], y0 + (r ? yb : ya)});
                if (h != o.wnd && GetAncestor(h, GA_ROOT) != o.target) {
                    ok[i] = false;
                }
            }
        }
    }
    DWORD seen[2] = {}, painted[2] = {};  // what the screen shows inside our patch, and what we painted there
    bool check = good && o.shown && o.haveColor && !o.band && o.alpha >= 1 && in > dots + 13 * s && !memcmp(o.drawn, o.tone, sizeof o.tone) &&
                 GetTickCount64() - o.drawnAt > 40;
    if (check) {
        for (int r = 0; r < 2; r++) {
            painted[r] = o.tone[0][r];
            seen[r] = px[(full ? r : 2) * W + at[0] - in] & 0xffffff;
            if (WindowFromPoint(POINT{o.rc.right - in, y0 + (!full ? yc : r ? yb : ya)}) != o.wnd) {
                check = false;
            }
        }
        if (!full) {  // a small patch over each symbol does not reach the two rows: look at its middle, where draw() mixes the colours
            double u = (double)(b.left - in) / b.W;
            DWORD v = 0;
            for (int h = 0; h < 24; h += 8) {
                auto q = [&](int a) { return (((o.tone[a][0] >> h) & 255) + ((o.tone[a][1] >> h) & 255)) / 2.0; };
                v |= (DWORD)(q(0) * (1 - u) + q(1) * u + 0.5) << h;
            }
            painted[0] = painted[1] = v;
        }
    }
    if (old) {
        SelectObject(dc, old);
    }
    if (bm) {
        DeleteObject(bm);
    }
    DeleteDC(dc);
    ReleaseDC(0, sc);
    if (!good) {
        return false;
    }
    int best = -1, votes = -1;  // the colour most points agree on
    for (size_t i = 0; i + 1 < n; i++) {
        if (ok[i]) {
            int v = 0;
            for (size_t j = 0; j < n; j++) {
                if (ok[j] && j != i && diff(c[0][i], c[0][j]) < 12 && diff(c[1][i], c[1][j]) < 12) {
                    v++;
                }
            }
            if (v > votes) {
                votes = v;
                best = (int)i;
            }
        }
    }
    if (best < 0) {
        o.stale = true;
        return false;
    }
    DWORD out[2] = {c[0][best], c[1][best]}, t[2][2] = {{out[0], out[1]}, {out[0], out[1]}};
    bool edge = ok[n - 1] && diff(c[0][n - 1], out[0]) < 12 && diff(c[1][n - 1], out[1]) < 12;
    for (int r = 0; r < 2; r++) {
        if (check) {  // something translucent may lie above both (e.g. a program that dims windows): compare what is seen, not what was painted
            DWORD used = painted[r];
            double k = 1;
            int top = 0;
            for (int h = 0; h < 24; h += 8) {
                int u = (used >> h) & 255;
                if (u > top) {
                    top = u;
                    if (u > 24) {
                        k = min(1.1, max(0.4, ((seen[r] >> h) & 255) / (double)u));
                    }
                }
            }
            if (diff(out[r], seen[r]) <= 1) {
                t[0][r] = used;
            } else {
                t[0][r] = 0;
                for (int h = 0; h < 24; h += 8) {
                    t[0][r] |= (DWORD)min(255.0, max(0.0, ((used >> h) & 255) + ((int)((out[r] >> h) & 255) - (int)((seen[r] >> h) & 255)) / k + 0.5))
                               << h;
                }
            }
        }
        t[1][r] = 0;
        for (int h = 0; h < 24; h += 8) {
            t[1][r] |=
                (DWORD)min(255, max(0, (int)((t[0][r] >> h) & 255) + (edge ? (int)((c[r][n - 1] >> h) & 255) - (int)((out[r] >> h) & 255) : 0))) << h;
        }
    }
    int change = 0;
    for (int i = 0; i < 4; i++) {
        change = max(change, diff(t[i / 2][i % 2], o.tone[i / 2][i % 2]));
    }
    if (!o.haveColor || change > 30) {  // e.g. the screen still showed what is behind the window
        ULONGLONG now = GetTickCount64();
        int d = 0;
        for (int i = 0; i < 4; i++) {
            d = max(d, diff(t[i / 2][i % 2], o.cand[i / 2][i % 2]));
        }
        if (!o.candAt || now - o.candAt > 1000) {
            o.candN = 0;
        }
        bool same = o.candAt && now - o.candAt <= 1000 && d <= 3;
        memcpy(o.cand, t, sizeof t);
        o.candAt = now;
        if (!same) {
            o.stale = true;
            if (++o.candN < 6) {
                o.again = true;
            }
            return true;
        }
        o.verify = 2;
    }
    o.candAt = 0;
    o.stale = false;
    bool flat = diff(out[0], out[1]) < 10;
    if (!full) {
        for (size_t i = 0; i < n; i++) {
            if (ok[i] && (diff(c[0][i], out[0]) > 5 || diff(c[1][i], out[1]) > 5)) {
                flat = false;
            }
        }
    }
    if (flat != o.flat) {
        o.flat = flat;
        o.dirty = true;
    }
    if (!o.haveColor || change > 1) {
        memcpy(o.tone, t, sizeof t);
        o.dirty = true;
    }
    if (!o.haveColor) {
        o.dirty = true;
    }
    o.active = GetForegroundWindow() == o.target;
    memcpy(o.tones[o.active], o.tone, sizeof o.tone);
    o.haveTone[o.active] = true;
    remember(o);
    o.haveColor = true;
    o.sampled = GetTickCount64();
    return true;
}

// ---------- output for attached buttons ----------
static struct {
    std::mutex m;
    ID3D11Device* d = 0;
    ID3D11DeviceContext* c = 0;
    IDCompositionDevice* dc = 0;
    int gen = 1;
    bool bad = false;
} g_gfx;
template <class X>
static void drop(X*& x) {
    if (x) {
        x->Release();
    }
    x = 0;
}
static void dropVisuals(Overlay& o) {
    std::lock_guard<std::mutex> l(g_gfx.m);
    drop(o.cs);
    drop(o.cv);
    drop(o.ct);
    drop(o.vs);
    drop(o.vv);
    drop(o.vt);
    o.vcolor = 0;
    o.cw = o.ch = 0;
    if (g_gfx.dc) {
        g_gfx.dc->Commit();
    }
}
static bool gfx() {  // call with the lock held
    if (g_gfx.dc) {
        return true;
    }
    if (g_gfx.bad) {
        return false;
    }
    // The dots are drawn by the processor anyway and copied once, so the graphics card would only cost memory: 50 MB instead of 7.
    for (auto t : {D3D_DRIVER_TYPE_WARP, D3D_DRIVER_TYPE_HARDWARE}) {
        if (FAILED(D3D11CreateDevice(0, t, 0, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS, 0, 0,
                                     D3D11_SDK_VERSION, &g_gfx.d, 0, &g_gfx.c))) {
            continue;
        }
        IDXGIDevice* x = 0;
        g_gfx.d->QueryInterface(__uuidof(IDXGIDevice), (void**)&x);
        HRESULT r = DCompositionCreateDevice(x, __uuidof(IDCompositionDevice), (void**)&g_gfx.dc);
        drop(x);
        if (SUCCEEDED(r)) {
            return true;
        }
        drop(g_gfx.c);
        drop(g_gfx.d);
    }
    g_gfx.bad = true;
    return false;
}
static bool present(Overlay& o, const DWORD* px, int W, int H) {
    std::lock_guard<std::mutex> l(g_gfx.m);
    for (int go = 0; go < 2; go++) {
        if (!gfx()) {
            return false;
        }
        if (o.gen != g_gfx.gen) {
            drop(o.cs);
            drop(o.cv);
            drop(o.ct);
            o.cw = o.ch = 0;
            o.gen = g_gfx.gen;
        }
        HRESULT r = S_OK;
        if (!o.ct) {
            r = g_gfx.dc->CreateTargetForHwnd(o.wnd, TRUE, &o.ct);
            if (SUCCEEDED(r)) {
                r = g_gfx.dc->CreateVisual(&o.cv);
            }
            if (SUCCEEDED(r)) {
                r = o.ct->SetRoot(o.cv);
            }
        }
        if (SUCCEEDED(r) && (o.cw != W || o.ch != H)) {
            drop(o.cs);
            r = g_gfx.dc->CreateSurface(W, H, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_ALPHA_MODE_PREMULTIPLIED, &o.cs);
            if (SUCCEEDED(r)) {
                o.cv->SetContent(o.cs);
                o.cw = W;
                o.ch = H;
            }
        }
        if (SUCCEEDED(r)) {
            POINT at;
            ID3D11Texture2D* x = 0;
            r = o.cs->BeginDraw(0, __uuidof(ID3D11Texture2D), (void**)&x, &at);
            if (SUCCEEDED(r)) {
                D3D11_BOX b{(UINT)at.x, (UINT)at.y, 0, (UINT)at.x + W, (UINT)at.y + H, 1};
                g_gfx.c->UpdateSubresource(x, 0, &b, px, W * 4, 0);
                x->Release();
                r = o.cs->EndDraw();
            }
        }
        if (SUCCEEDED(r)) {
            r = g_gfx.dc->Commit();
        }
        if (SUCCEEDED(r)) {
            return true;
        }
        if (g_log) {
            printf("%p present failed %lx\n", (void*)o.target, r);
            fflush(stdout);
        }
        drop(o.cs);
        drop(o.cv);
        drop(o.ct);
        o.cw = o.ch = 0;
        if (!IsWindow(o.wnd)) {
            return true;
        }
        drop(g_gfx.dc);
        drop(g_gfx.c);
        drop(g_gfx.d);
        g_gfx.gen++;  // e.g. the graphics driver was restarted: start over
    }
    return false;
}

// Discord and others draw their buttons as part of the page, and the page follows the window late while it is resized:
// up to 150 px were seen. So the symbols show up beside the dots, where an earlier width of the window had them. A plain
// piece of title bar right below the dots covers all these places until the app has caught up.
static bool paintVeil(Overlay& o, DWORD color) {
    std::lock_guard<std::mutex> l(g_gfx.m);
    if (!gfx()) {
        return false;
    }
    if (o.vgen != g_gfx.gen) {
        drop(o.vs);
        drop(o.vv);
        drop(o.vt);
        o.vcolor = 0;
        o.vgen = g_gfx.gen;
    }
    if (o.vcolor == color) {
        return true;
    }
    HRESULT r = S_OK;
    if (!o.vs) {
        drop(o.vv);
        drop(o.vt);
        r = g_gfx.dc->CreateTargetForHwnd(o.veil, TRUE, &o.vt);
        if (SUCCEEDED(r)) {
            r = g_gfx.dc->CreateVisual(&o.vv);
        }
        if (SUCCEEDED(r)) {
            r = g_gfx.dc->CreateSurface(4, 4, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_ALPHA_MODE_PREMULTIPLIED, &o.vs);
        }
        if (SUCCEEDED(r)) {
            o.vv->SetBitmapInterpolationMode(DCOMPOSITION_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
            o.vv->SetBorderMode(DCOMPOSITION_BORDER_MODE_HARD);
            o.vv->SetTransform(D2D1::Matrix3x2F::Scale(2000, 2000));  // the window cuts it to size
            o.vv->SetContent(o.vs);
            r = o.vt->SetRoot(o.vv);
        }
    }
    if (SUCCEEDED(r)) {
        POINT at;
        ID3D11Texture2D* x = 0;
        r = o.vs->BeginDraw(0, __uuidof(ID3D11Texture2D), (void**)&x, &at);
        if (SUCCEEDED(r)) {
            DWORD px[16];
            std::fill(px, px + 16, color);
            D3D11_BOX b{(UINT)at.x, (UINT)at.y, 0, (UINT)at.x + 4, (UINT)at.y + 4, 1};
            g_gfx.c->UpdateSubresource(x, 0, &b, px, 16, 0);
            x->Release();
            r = o.vs->EndDraw();
        }
    }
    if (SUCCEEDED(r)) {
        r = g_gfx.dc->Commit();
    }
    if (FAILED(r)) {
        drop(o.vs);
        drop(o.vv);
        drop(o.vt);
        return false;
    }
    o.vcolor = color;
    return true;
}
static void unveil(Overlay& o) {
    if (o.veilUntil) {
        o.veilUntil = 0;
        o.widths.clear();
        if (o.veil) {
            ShowWindow(o.veil, SW_HIDE);
        }
    }
}
static void veil(Overlay& o, int was, ULONGLONG now) {  // the window was this wide until now
    if (!o.child || !o.wnd || !o.shown || !o.lay.page || !o.lay.ok || !o.haveColor) {
        return;
    }
    const ULONGLONG LATE = 400;
    const int width = o.rc.right - o.rc.left, jump = 420 * (int)o.dpi / 96;
    o.widths.erase(std::remove_if(o.widths.begin(), o.widths.end(), [&](auto& w) { return w.second <= now; }), o.widths.end());
    if (abs(width - was) > jump) {
        o.widths.clear();  // maximized, restored: only the place it had before
    }
    o.widths.push_back({was, now + LATE});
    int lo = was, hi = was, l = 0, r = 1 << 20;
    for (auto& w : o.widths) {
        lo = min(lo, w.first);
        hi = max(hi, w.first);
    }
    if (abs(width - was) <= jump) {
        lo = min(lo, width);
        hi = max(hi, width);
    }
    for (auto& q : o.lay.s) {
        if (q.on) {
            l = max(l, q.l);
            r = min(r, q.r);
        }
    }
    int from = max(0, lo - l), to = min(hi - r, width - o.lay.edge);
    o.veilUntil = now + LATE;
    if (to <= from) {
        if (o.veil) {
            ShowWindow(o.veil, SW_HIDE);
        }
        return;
    }
    if (!o.veil) {
        DPI_AWARENESS_CONTEXT ctx = SetThreadDpiAwarenessContext(GetWindowDpiAwarenessContext(o.target));
        o.veil = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_NOACTIVATE | WS_EX_NOPARENTNOTIFY | WS_EX_TRANSPARENT, L"SmoothMacVeil", L"",
                                 WS_CHILD, 0, 0, 1, 1, o.target, 0, g_inst, 0);  // not cut out below the dots: their edge is soft
        SetThreadDpiAwarenessContext(ctx);
        if (!o.veil) {
            return;
        }
    }
    DWORD color = 0xff000000;
    for (int k = 0; k < 24; k += 8) {
        color |= ((((o.tone[0][0] >> k) & 255) + ((o.tone[0][1] >> k) & 255) + 1) / 2) << k;
    }
    if (!paintVeil(o, color)) {
        return;
    }
    POINT p{o.rc.left + from, o.rc.top + o.lay.top};
    ScreenToClient(o.target, &p);
    SetWindowPos(o.veil, o.wnd, p.x, p.y, to - from, o.lay.bottom - o.lay.top, SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOREDRAW);
}

// While DWM maximizes or restores a window it stretches a picture of it, dots and all. The helper in the compositor
// draws them at their own size above that. This tells it where they are; see MacButtonHandler.cpp there.
// It may handle a change earlier or later than we do, so it gets the places in the normal and in the maximized window,
// with the size of the latter.
static const wchar_t *PLACE[2] = {L"Smooth.MacDots", L"Smooth.MacDots.Max"}, *MAXSIZE = L"Smooth.MacDots.MaxSize";
static void property(HWND h, const wchar_t* name, ULONGLONG v, ULONGLONG& was) {
    if (v != was && (v ? SetPropW(h, name, (HANDLE)v) : RemovePropW(h, name) || true)) {
        was = v;
    }
}
static void tell(Overlay& o, bool there) {
    ULONGLONG v = 0;
    if (there && (o.child || (o.store && g_pins)) && o.haveColor && o.lay.ok) {
        double s = o.dpi / 96.0;
        auto part = [](double p, int at) { return (ULONGLONG)(USHORT)(SHORT)lround(p) << at; };
        v = 1ull << 63 | part(o.lay.edge + FIRST * s, 0) | part((o.lay.top + o.lay.bottom) / 2.0, 16);
        for (int k = 0; k < 24; k += 8) {
            int c = 0;
            for (auto& side : o.tone) {
                for (DWORD t : side) {
                    c += (t >> k) & 255;
                }
            }
            v |= (ULONGLONG)((c + 2) / 4) << (32 + k);
        }
        for (int i = 0; i < 3; i++) {
            if (o.lay.s[i].on) {
                v |= 1ull << (56 + i);
            }
            if (o.lay.s[i].enabled) {
                v |= 1ull << (59 + i);
            }
        }
    }
    ULONGLONG other = 0, size = 0;
    if (v) {
        const ULONGLONG colour = 0xffffffull << 32;
        if (o.told[!o.zoomed] && o.toldDpi == o.dpi) {
            other = (o.told[!o.zoomed] & ~colour) | (v & colour);
        }
        size = o.zoomed ? (ULONG)(o.rc.right - o.rc.left) | (ULONGLONG)(ULONG)(o.rc.bottom - o.rc.top) << 32 : other ? o.toldSize : 0;
    }
    o.toldDpi = o.dpi;
    property(o.target, PLACE[!o.zoomed], other, o.told[!o.zoomed]);
    property(o.target, PLACE[o.zoomed], v, o.told[o.zoomed]);
    property(o.target, MAXSIZE, size, o.toldSize);
}
// Has the compositor draw the dots of a store app, or stop it. Waits for the answer, so there is no frame without dots.
static const wchar_t* SYMBOLS = L"Smooth.MacDots.Symbols";
static const WPARAM PIN = 0x534D4F54;
static void pin(Overlay& o, bool there) {
    const ULONGLONG host = g_pins;
    ULONGLONG v = 0;
    if (there && o.store && host && o.told[o.zoomed]) {
        double s = o.dpi / 96.0, dot = o.lay.edge + FIRST * s;
        v = 1ull << 63 | (ULONGLONG)(BYTE)lround(PATCH * s) << 48;
        for (int i = 0; i < 3; i++) {
            v |= (ULONGLONG)(USHORT)(SHORT)lround((o.lay.s[i].l + o.lay.s[i].r) / 2.0 - dot) << (16 * i);
        }
    }
    const ULONGLONG told[3] = {o.told[0], o.told[1], o.toldSize};
    if (v ? o.pinHost == host && v == o.symbols && !memcmp(told, o.pinTold, sizeof told) : !o.symbols) {
        return;
    }
    property(o.target, SYMBOLS, v, o.symbols);
    memcpy(o.pinTold, told, sizeof told);
    o.pinHost = v ? host : 0;
    DWORD_PTR r = 0;
    HWND d = FindWindowW(L"DWM", 0);
    bool ok = d && SendMessageTimeoutW(d, WM_DWMCOLORIZATIONCOLORCHANGED, PIN, (LPARAM)o.target, SMTO_ABORTIFHUNG | SMTO_ERRORONEXIT, 300, &r) &&
              r == PIN && v;
    if (ok && !o.pinned) {
        DwmFlush();
    }
    if (g_log && ok != o.pinned) {
        printf("%p pinned=%d\n", (void*)o.target, ok);
        fflush(stdout);
    }
    o.pinned = ok;
}
static void draw(Overlay& o) {
    double s = o.dpi / 96.0;
    Box b = boxOf(o);
    int left = b.left, W = b.W, H = b.H;
    if (W <= 0 || H <= 0) {
        return;
    }
    tell(o, true);
    pin(o, true);
    const bool still = o.pinned && o.glyph == 0 && o.grow[0] == 1 && o.grow[1] == 1 && o.grow[2] == 1;
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), W, -H, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    DWORD* px = nullptr;
    HDC sc = GetDC(0), dc = CreateCompatibleDC(sc);
    HBITMAP bmp = CreateDIBSection(sc, &bi, DIB_RGB_COLORS, (void**)&px, 0, 0);
    if (!bmp) {
        DeleteDC(dc);
        ReleaseDC(0, sc);
        return;
    }
    HGDIOBJ old = SelectObject(dc, bmp);
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            px[y * W + x] = o.child ? 0 : 0x01000000;  // alpha 1 = invisible, but keeps the mouse away from the native buttons
        }
    }
    auto patch = [&](double xa, double xb, double R) {  // blend native glyphs away, with soft edges
        double soft = 2 * s;
        int y0 = max(0, (int)(b.cy - R)), y1 = min(H - 1, (int)ceil(b.cy + R));
        for (int y = y0; y <= y1; y++) {
            for (int x = max(0, (int)xa); x <= min(W - 1, (int)ceil(xb)); x++) {
                double e = cl(min(min(x + 0.5 - xa, xb - x - 0.5), R - fabs(y + 0.5 - b.cy)) / soft + 0.2),
                       t = cl((y + 0.5 - b.cy + PROBE * s) / (2 * PROBE * s)), u = (double)x / W;
                DWORD v = max((DWORD)(255 * e + 0.5), 1ul) << 24;
                for (int sh = 0; sh < 24; sh += 8) {
                    auto q = [&](int a, int d) { return (double)((o.tone[a][d] >> sh) & 255); };
                    v |= (DWORD)(((q(0, 0) * (1 - t) + q(0, 1) * t) * (1 - u) + (q(1, 0) * (1 - t) + q(1, 1) * t) * u) * e + 0.5) << sh;
                }
                px[y * W + x] = v;
            }
        }
    };
    if (o.haveColor && !o.pinned) {
        if (o.band) {
            int l = 0;
            for (auto& q : o.lay.s) {
                if (q.on) {
                    l = max(l, q.l);
                }
            }
            patch(left - l + s, W - 2 * s, PATCH * s);
        }  // while moving: one wide patch, so that nothing peeks out if we are a frame late
        else if (o.child && o.flat) {
            int l = 0;
            for (auto& q : o.lay.s) {
                if (q.on) {
                    l = max(l, q.l);
                }
            }
            patch(left - l, W + 3 * s, H / 2.0 + 3 * s);
        }  // even colour: cover the whole native buttons, so that their hover colour cannot show either
        else {
            for (auto& q : o.lay.s) {
                if (q.on) {
                    double g = left - (q.l + q.r) / 2.0;
                    patch(g - PATCH * s, g + PATCH * s, PATCH * s);
                }
            }
        }
    }
    {
        Gdiplus::Bitmap gb(W, H, W * 4, PixelFormat32bppPARGB, (BYTE*)px);
        Gdiplus::Graphics g(&gb);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias8x8);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
        for (int i = 0; i < 3; i++) {
            Slot& q = o.lay.s[i];
            if (!q.on || still) {
                continue;
            }
            int c = q.enabled ? i : 3;
            double cx = b.cx[i], cy = b.cy, k = s * DOT / 14 * o.grow[i], hov = cl((o.grow[i] - 1) / 0.22);
            int R = (int)(12 * k) + 1;
            for (int y = max(0, (int)cy - R); y < min(H, (int)cy + R + 1); y++) {
                for (int x = max(0, (int)cx - R); x < min(W, (int)cx + R + 1); x++) {
                    double u = (x + 0.5 - cx) / k, v = (y + 0.5 - cy) / k, d = hypot(u, v), cov = cl((7 - d) * k + 0.5);
                    double sh = 0.35 * 0.5 * erfc((d - 7) / 0.354), hl = 0.11 * hov * erfc((d - 7) / 2.83);
                    if (d > 11) {
                        sh = hl = 0;
                    }
                    Col col = mix(BASE[c], GLOW[c], cl((8.79 - hypot(u, v - 5.32)) / 6.24));
                    col = mix(col, RIM[c], cl((hypot(u, v - 1.1) - 7.1) / 0.6 + 0.5));
                    col = mix(col, RIM[c], cl((hypot(u, v + 1.1) - 7.1) / 0.6 + 0.5));
                    double ua = hl + sh * (1 - hl), a = cov + ua * (1 - cov);
                    if (a < 1 / 255.0) {
                        continue;
                    }
                    auto ch = [&](double fg, double b) { return (DWORD)(fg * cov + b * hl * (1 - sh) * (1 - cov) + 0.5); };
                    DWORD& D = px[y * W + x];
                    double rest = 1 - a;
                    auto bg = [&](int sh) { return ((D >> sh) & 255) * rest; };
                    D = ((DWORD)(a * 255 + bg(24) + 0.5) << 24) | ((DWORD)min(255.0, ch(col.r, BASE[c].r) + bg(16)) << 16) |
                        ((DWORD)min(255.0, ch(col.g, BASE[c].g) + bg(8)) << 8) | (DWORD)min(255.0, ch(col.b, BASE[c].b) + bg(0));
                }
            }
            if (o.glyph > 0.004 && q.enabled) {
                double e = k * (0.5 + 0.5 * o.glyph);
                Gdiplus::GraphicsPath p(Gdiplus::FillModeWinding);
                g.ResetTransform();
                g.TranslateTransform((float)cx, (float)cy);
                g.ScaleTransform((float)e, (float)e);
                double bw = 16, bh = 16, w = 7;
                if (i == MINB) {
                    p.AddRectangle(Gdiplus::RectF(-3.65f, -0.9f, 7.3f, 1.8f));
                } else {
                    if (i == CLOSEB) {
                        bh = 18;
                        w = 6.5;
                        parsePath(p, P_CLOSE);
                    } else if (o.zoomed) {
                        w = 10.5;
                        parsePath(p, P_RESTORE);
                    } else {
                        parsePath(p, P_MAX);
                    }
                    g.ScaleTransform((float)(w / bw), (float)(w / bw));
                    g.TranslateTransform((float)(-bw / 2), (float)(-bh / 2));
                }
                Gdiplus::SolidBrush br(Gdiplus::Color(((DWORD)(o.glyph * 255) << 24) | INK[i]));
                g.FillPath(&br, &p);
            }
        }
    }
    GdiFlush();
    if (memcmp(o.drawn, o.tone, sizeof o.tone)) {
        memcpy(o.drawn, o.tone, sizeof o.tone);
        o.drawnAt = GetTickCount64();
    }
    if (o.child) {
        if (o.alpha < 1) {
            for (int i = 0; i < W * H; i++) {
                DWORD v = px[i], r = 0;
                for (int k = 0; k < 32; k += 8) {
                    r |= (DWORD)(((v >> k) & 255) * o.alpha + 0.5) << k;
                }
                px[i] = r;
            }
        }
        if (o.cw != W || o.ch != H) {
            SetWindowPos(o.wnd, 0, 0, 0, W, H, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        if (!present(o, px, W, H)) {
            o.noChild = true;
        }
    } else {
        POINT z{0, 0};
        ::SIZE sz{W, H};
        BLENDFUNCTION bf{AC_SRC_OVER, 0, (BYTE)(o.alpha * 255 + 0.5), AC_SRC_ALPHA};
        UpdateLayeredWindow(o.wnd, sc, 0, &sz, dc, &z, 0, &bf, ULW_ALPHA);
    }
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
    ReleaseDC(0, sc);
    o.dirty = false;
}

// ---------- following one window (everything below runs on that window's own thread) ----------
static POINT spot(const Overlay& o) {
    POINT p{o.rc.right - boxOf(o).left, o.rc.top + o.lay.top};
    if (o.child) {
        ScreenToClient(o.target, &p);
    }
    return p;
}
static void place(Overlay& o) {
    if (!o.wnd) {
        return;
    }
    POINT p = spot(o);
    SetWindowPos(o.wnd, 0, p.x, p.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOREDRAW);
}

// Is anything between the window and our buttons that would really cover them?
static void restack(Overlay& o) {
    if (!o.wnd || !o.shown) {
        return;
    }
    if (!o.hidden && !IsWindowVisible(o.wnd) && IsWindowVisible(o.target)) {
        ShowWindow(o.wnd, SW_SHOWNOACTIVATE);
    }
    RECT d, r, x;
    GetWindowRect(o.wnd, &d);
    double s = o.dpi / 96.0;
    Box b = boxOf(o);
    d.right = d.left + (int)(b.cx[CLOSEB] + 9 * s);
    d.left = d.right - (int)(64 * s);
    if (o.child) {
        for (HWND q = GetWindow(o.wnd, GW_HWNDPREV); q; q = GetWindow(q, GW_HWNDPREV)) {
            if (IsWindowVisible(q) && GetWindowRect(q, &r) && IntersectRect(&x, &r, &d)) {
                SetWindowPos(o.wnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                break;
            }
        }
        return;
    }
    HWND prev = GetWindow(o.target, GW_HWNDPREV), q = prev;
    bool ok = true;
    for (int i = 0; q && q != o.wnd && i < 400; i++, q = GetWindow(q, GW_HWNDPREV)) {
        if (ok && IsWindowVisible(q) && GetWindowRect(q, &r) && IntersectRect(&x, &r, &d) && !isCloaked(q)) {
            ok = false;  // small helpers such as corner decorations are fine
        }
    }
    if (q == o.wnd && ok) {
        return;
    }
    ULONGLONG now = GetTickCount64();
    if (now - o.stackedAt > 1000) {
        o.stackedAt = now;
        o.stacks = 0;
    }
    if (++o.stacks > 8) {
        return;  // never fight with another program
    }
    bool tt = GetWindowLongW(o.target, GWL_EXSTYLE) & WS_EX_TOPMOST, pt = prev && (GetWindowLongW(prev, GWL_EXSTYLE) & WS_EX_TOPMOST);
    SetWindowPos(o.wnd,
                 !prev         ? (tt ? HWND_TOPMOST : HWND_TOP)
                 : (pt && !tt) ? HWND_TOP
                               : prev,
                 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOSENDCHANGING);
}
// The helper in the compositor says so on DWM's window while it draws the buttons of ordinary title bars.
static bool nativeMod() {
    HWND d = FindWindowW(L"DWM", 0);
    return d && GetPropW(d, L"Smooth.MacDots.Native");
}
static ULONGLONG pinMod() {
    HWND d = FindWindowW(L"DWM", 0);
    return d ? (ULONGLONG)GetPropW(d, L"Smooth.MacDots.Pins") : 0;
}
// It looks for our window when it hears this. Waits until it has.
static void tellNative() {
    DWORD_PTR r;
    if (HWND d = FindWindowW(L"DWM", 0)) {
        SendMessageTimeoutW(d, WM_DWMCOLORIZATIONCOLORCHANGED, 0, 0, SMTO_ABORTIFHUNG | SMTO_ERRORONEXIT, 1500, &r);
    }
}
static bool off(const Overlay& o) {
    return g_native && o.lay.std;
}
static void hide(Overlay& o) {
    unveil(o);
    tell(o, false);
    pin(o, false);
    if (o.shown) {
        ShowWindow(o.wnd, SW_HIDE);
        o.shown = false;
        o.alpha = 0;
        o.hot = o.down = -1;
        for (double& g : o.grow) {
            g = 1;
        }
        o.glyph = 0;
    }
}
static bool fullscreen(const Overlay& o) {
    MONITORINFO m{sizeof m};
    GetMonitorInfoW(MonitorFromWindow(o.target, MONITOR_DEFAULTTONEAREST), &m);
    return !o.zoomed && o.rc.left <= m.rcMonitor.left && o.rc.top <= m.rcMonitor.top && o.rc.right >= m.rcMonitor.right &&
           o.rc.bottom >= m.rcMonitor.bottom;
}
static bool inClient(const Overlay& o) {  // does the app itself own the pixels under the buttons?
    RECT c;
    POINT p{0, 0};
    if (!GetClientRect(o.target, &c) || !ClientToScreen(o.target, &p)) {
        return false;
    }
    Box b = boxOf(o);
    return p.y <= o.rc.top + o.lay.top && p.x + c.right >= o.rc.right - o.lay.edge - 3 && o.rc.right - b.left >= p.x &&
           p.y + c.bottom >= o.rc.top + o.lay.bottom;
}
static void calmWindow(Overlay& o, bool on) {
    BOOL v = on;
    if (o.still != on && SUCCEEDED(DwmSetWindowAttribute(o.target, DWMWA_TRANSITIONS_FORCEDISABLED, &v, sizeof v))) {
        o.still = on;
    }
}
static bool animates(const Overlay& o) {
    return windowAnimations() && !o.still;
}
static void makeWindow(Overlay& o) {
    wchar_t cls[64] = L"";
    GetClassNameW(o.target, cls, 64);
    if (!wcscmp(cls, L"ApplicationFrameWindow")) {
        o.noChild = o.store = true;  // store apps (Calculator) draw their symbols above every child window
    }
    bool child =
        !o.noChild && GetAwarenessFromDpiAwarenessContext(GetWindowDpiAwarenessContext(o.target)) == DPI_AWARENESS_PER_MONITOR_AWARE && inClient(o);
    if (o.wnd && o.child == child) {
        return;
    }
    if (o.wnd) {
        hide(o);
        dropVisuals(o);
        DestroyWindow(o.wnd);
        o.wnd = 0;
        if (o.veil) {
            DestroyWindow(o.veil);
            o.veil = 0;
        }
    }
    o.child = child;
    o.dirty = true;
    if (child) {
        DPI_AWARENESS_CONTEXT was = SetThreadDpiAwarenessContext(GetWindowDpiAwarenessContext(o.target));
        o.wnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_NOACTIVATE | WS_EX_NOPARENTNOTIFY, L"SmoothMacDot", L"", WS_CHILD | WS_CLIPSIBLINGS,
                                0, 0, 1, 1, o.target, 0, g_inst, 0);
        SetThreadDpiAwarenessContext(was);
        if (!o.wnd) {
            o.noChild = true;
            o.child = false;
        }
    }
    if (!o.wnd) {
        o.wnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"SmoothMacDot", L"", WS_POPUP, 0, 0, 1, 1, o.target, 0, g_inst,
                                0);  // owned by the target: Windows itself keeps it above and hides it together with it
    }
    o.owned = !o.child && o.wnd;
    if (!o.wnd) {
        o.wnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"SmoothMacDot", L"", WS_POPUP, 0, 0, 1, 1, 0, 0, g_inst, 0);
    }
    calmWindow(o, !o.child && !off(o));
    SetThreadPriority(GetCurrentThread(),
                      o.child ? THREAD_PRIORITY_ABOVE_NORMAL : THREAD_PRIORITY_TIME_CRITICAL);  // this thread sleeps unless its window changes
    if (g_log) {
        printf("%p mode=%s\n", (void*)o.target, o.child ? "child" : "floating");
        fflush(stdout);
    }
}
static void soonest(ULONGLONG& at, ULONGLONG t) {
    if (!at || t < at) {
        at = t;
    }
}

// Best guess for a new state until the window has been asked again.
static void adapt(Overlay& o, UINT oldDpi) {
    if (oldDpi == o.dpi && o.seen[o.zoomed].ok) {
        o.lay = o.seen[o.zoomed];
        return;
    }
    double k = (double)o.dpi / oldDpi;
    RECT f = o.rc;
    DwmGetWindowAttribute(o.target, DWMWA_EXTENDED_FRAME_BOUNDS, &f, sizeof f);
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromWindow(o.target, MONITOR_DEFAULTTONEAREST), &mi);
    Layout& L = o.lay;
    int edge = max(0L, o.rc.right - min(f.right, o.zoomed ? mi.rcMonitor.right : f.right)), top = o.zoomed ? max(0L, mi.rcWork.top - o.rc.top) : 0;
    for (auto& q : L.s) {
        if (q.on) {
            q.l = (int)lround((q.l - L.edge) * k) + edge;
            q.r = (int)lround((q.r - L.edge) * k) + edge;
        }
    }
    int h = (int)lround((L.bottom - L.top) * k);
    L.edge = edge;
    L.top = top;
    L.bottom = top + h;
}
static void apply(Overlay& o, const Layout& L, ULONGLONG now, bool uia = false) {
    if (!L.ok) {
        if (o.lay.ok && o.tries < 4) {
            return;
        }
        o.lay.ok = false;
        hide(o);
        return;
    }  // one failed answer (busy app) is no reason to drop the buttons
    bool changed = !(L == o.lay);
    o.lay = o.seen[o.zoomed] = L;
    o.tries = 0;
    if (off(o)) {
        hide(o);
        if (o.wnd) {
            calmWindow(o, false);
        }
        o.hidden = true;
        return;
    }
    makeWindow(o);
    o.memoUia = uia;
    if (o.haveColor) {
        remember(o);
    }
    if (changed) {
        o.dirty = true;
        place(o);
        soonest(o.sampleAt, now);
        o.settle = 0;
    } else if (!o.haveColor) {
        soonest(o.sampleAt, now);
    }
}
static void look(Overlay& o) {  // full check of the window's state
    HWND h = o.target;
    ULONGLONG now = GetTickCount64();
    if (!IsWindow(h)) {
        PostQuitMessage(0);
        return;
    }
    if (o.wnd) {
        calmWindow(o, !o.child && !off(o));
    }
    if (off(o) || !IsWindowVisible(h) || IsIconic(h) || isCloaked(h)) {
        if (!(o.child || (o.owned && IsIconic(h))) || off(o)) {
            hide(o);
        }
        o.hidden = true;
        return;
    }
    bool back = o.hidden;
    if (o.hidden) {
        o.hidden = false;
        bool an = o.fresh ? windowAnimations() : animates(o);
        o.fresh = false;
        o.instant = o.haveColor;
        o.calm = now + (an ? 350 : 100);
        o.showAt = o.child || !an ? now : now + 310;
        soonest(o.sampleAt, o.calm);
        if (!o.lay.ok) {
            o.tries = 0;
            o.asked = false;
            soonest(o.rescanAt, now + 60);
        }
    }
    RECT r;
    GetWindowRect(h, &r);
    UINT dpi = GetDpiForWindow(h), oldDpi = o.dpi;
    bool z = IsZoomed(h), ar = isArranged(h);
    bool moved = !EqualRect(&r, &o.rc), state = dpi != o.dpi || z != o.zoomed,
         sized = r.right - r.left != o.rc.right - o.rc.left || r.bottom - r.top != o.rc.bottom - o.rc.top;
    const int was = o.rc.right - o.rc.left;
    bool glide = state || (sized && (ar || o.arranged) && !o.dragged);  // Windows animates maximize, restore and snap
    o.rc = r;
    o.dpi = dpi;
    o.zoomed = z;
    o.arranged = ar;
    if (fullscreen(o)) {
        hide(o);
        o.lay.ok = false;
        o.tries = 0;
        o.asked = false;
        if (sized || state) {
            o.rescanAt = now + 300;
        }
        return;
    }
    if (state) {
        o.asked = o.seen[z].ok && dpi == oldDpi;
        if (dpi != oldDpi) {
            o.seen[0].ok = o.seen[1].ok = false;
        }
        o.tries = 0;
        o.rescanAt = now;
        if (o.lay.ok) {
            adapt(o, oldDpi);
            o.dirty = true;
        }
    } else if (sized) {
        soonest(o.rescanAt, now + 120);
        o.tries = 0;
    }
    if (glide && !o.dragged) {
        bool an = animates(o);
        o.calm = now + (an ? 350 : 100);
        if (an && !o.child) {
            hide(o);
            o.instant = o.haveColor;
            o.showAt = now + 310;
        }
    }
    if (glide) {
        o.sampleAt = now + 60;
        o.settle = 0;
    }
    if (o.lay.ok && (moved || state)) {
        if (was != r.right - r.left && dpi == oldDpi) {
            veil(o, was, now);  // before the dots leave the old place
            if (o.veilUntil) {
                o.calm = max(o.calm, o.veilUntil + 60);  // no colours are read meanwhile
            }
        }
        place(o);
        if (!o.child && o.shown && !glide) {
            o.movedAt = now;
        }
    }
    if (o.lay.ok && !o.shown && !o.showAt) {
        o.showAt = now;
    }
    if (!o.child && (state || glide || back)) {
        restack(o);
        o.stackAt = now + 20;
        o.stackN = 0;
    }
}
// The hot path: a window being dragged. Nothing here may wait for anybody.
static void follow(Overlay& o) {
    if (o.hidden) {
        look(o);
        return;
    }  // coming back from the taskbar: its position is the old one, so the test below would miss it
    RECT r;
    if (!GetWindowRect(o.target, &r)) {
        return;
    }
    if (r.right - r.left == o.rc.right - o.rc.left && r.bottom - r.top == o.rc.bottom - o.rc.top && !!IsZoomed(o.target) == o.zoomed &&
        GetDpiForWindow(o.target) == o.dpi) {
        if (EqualRect(&r, &o.rc)) {
            return;
        }
        o.rc = r;
        if (!o.child && o.shown) {
            place(o);
            o.movedAt = GetTickCount64();
        }
        return;
    }
    look(o);
}
static void tick(Overlay& o, ULONGLONG now) {
    if (off(o) || o.hidden) {
        return;
    }
    if (o.stackAt && now >= o.stackAt) {
        restack(o);
        static const int next[] = {20, 40, 80, 200, 0};
        int n = next[min(o.stackN++, 4)];
        o.stackAt = n ? now + n : 0;
    }
    if (o.veilUntil && now >= o.veilUntil) {
        unveil(o);
    }
    bool band = o.movedAt && now - o.movedAt < 160;
    if (band != o.band) {
        o.band = band;
        o.dirty = true;
        if (!band) {
            o.movedAt = 0;
            soonest(o.sampleAt, now);
            o.settle = 0;
        }
    }
    if (o.rescanAt && now >= o.rescanAt) {
        o.rescanAt = 0;
        {
            std::lock_guard<std::mutex> l(g_mx);
            g_scans.push_back({o.target, o.ctl, o.rc, o.dpi, o.zoomed});
        }
        g_scanCv.notify_one();
    }
    if (o.sampleAt && o.sampleAt < o.calm) {
        o.sampleAt = o.calm;
    }
    if (o.sampleAt && now >= o.sampleAt && !o.band) {
        o.sampleAt = 0;
        if (o.pinned && (o.dragged || now - o.movedAt < 200)) {
            o.sampleAt = now + 100;  // the screen still shows the old size, and our points lie elsewhere
        } else if (o.lay.ok && o.wnd) {
            bool was = o.dirty;
            o.dirty = false;
            o.again = false;
            DwmFlush();
            bool got = sample(o);
            if (o.again) {
                o.sampleAt = now + 70;
            } else if (o.dirty && ++o.settle < 6) {
                o.sampleAt = now + 300;
            } else if (!got && !o.haveColor) {
                o.sampleAt = now + 400;
            } else if (!o.dirty) {
                o.settle = 0;
                if (got && o.verify) {
                    o.sampleAt = now + (o.verify-- == 2 ? 700 : 2500);
                }
            }
            o.dirty |= was;
        }
    }  // look again until the colour has settled
    if (o.lay.ok && o.haveColor && o.wnd && !o.shown && o.showAt && now >= o.showAt) {
        o.showAt = 0;
        o.shown = true;
        o.alpha = o.instant ? 1 : 0;
        o.instant = false;
        place(o);
        draw(o);
        ShowWindow(o.wnd, SW_SHOWNOACTIVATE);
        if (o.child) {
            SetWindowPos(o.wnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }
        restack(o);
        o.dirty = true;
    }
}
static void scanned(Overlay& o, Layout L, ULONGLONG now) {
    if (o.hidden) {
        return;
    }
    if (!L.ok) {
        if (o.seen[o.zoomed].ok && o.asked) {
            apply(o, o.seen[o.zoomed], now, true);
            if (!o.shown && !o.showAt) {
                o.showAt = now;
            }
            return;
        } else if (!o.asked && !fullscreen(o) && o.rc.right - o.rc.left > 200 * (int)o.dpi / 96 && o.rc.bottom - o.rc.top > 120 * (int)o.dpi / 96) {
            o.asked = true;
            {
                std::lock_guard<std::mutex> l(g_mx);
                g_jobs.push_back({o.target, o.ctl, o.rc, o.dpi, o.zoomed});
            }
            g_cv.notify_one();
        }
        if (!L.ok && ++o.tries < 5) {
            soonest(o.rescanAt, now + 200 * o.tries);
        }
    }
    apply(o, L, now);
    if (o.lay.ok && !o.shown && !o.showAt) {
        o.showAt = now;
    }
}
static bool animate(Overlay& o, double dt) {
    bool busy = false;
    if (!o.shown) {
        return false;
    }
    bool ch = o.dirty;
    auto go = [&](double& v, double to, double ms) {
        if (v == to) {
            return false;
        }
        double f = g_anim ? 1 - exp(-dt * 4.2 / ms) : 1;
        v += (to - v) * f;
        if (fabs(v - to) < 0.002) {
            v = to;
        } else {
            busy = true;
        }
        return true;
    };
    for (int i = 0; i < 3; i++) {
        bool h = o.hot == i && o.lay.s[i].enabled;
        ch |= go(o.grow[i], h ? (o.down == i ? 1.06 : 1.22) : 1, h && o.down == i ? 100 : 200);
    }
    ch |= go(o.glyph, o.hot >= 0 || o.down >= 0, 180);
    ch |= go(o.alpha, 1, 120);
    if (ch) {
        draw(o);
        if (o.child && o.noChild) {
            makeWindow(o);
            o.showAt = GetTickCount64();
        }
    }
    return busy;
}

static int slotAt(Overlay& o, int x) {
    Box b = boxOf(o);
    double half = STEP / 2 * o.dpi / 96.0;  // like Zen: 23px each, the last one reaches the window edge
    for (int i = 0; i < 3; i++) {
        if (o.lay.s[i].on && x >= b.cx[i] - half && (x < b.cx[i] + half || i == CLOSEB)) {
            return i;
        }
    }
    return -1;
}
static bool onGrip(Overlay& o, int y) {
    return !o.zoomed && y + o.lay.top < 4 * (int)o.dpi / 96 && (GetWindowLongW(o.target, GWL_STYLE) & WS_THICKFRAME);
}  // the window's top edge stays usable for resizing
static LRESULT CALLBACK ovProc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    if (!tl || tl->wnd != w) {
        return DefWindowProcW(w, m, wp, lp);
    }
    Overlay& o = *tl;
    HWND t = o.target;
    RECT c;
    GetClientRect(w, &c);
    POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    switch (m) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_SETCURSOR: {
            POINT q;
            GetCursorPos(&q);
            ScreenToClient(w, &q);
            SetCursor(LoadCursor(0, onGrip(o, q.y) ? IDC_SIZENS : IDC_ARROW));
            return TRUE;
        }
        case WM_MOUSEMOVE: {
            if (!(wp & MK_LBUTTON)) {
                o.pressed = false;
            } else if (o.pressed && o.pushed < 2) {  // once the app moves its window, it gets the mouse and we hear nothing more
                POINT q;
                GetCursorPos(&q);
                int d = abs(q.x - o.from.x) + abs(q.y - o.from.y);
                if (!o.pushed && d >= 4) {
                    o.pushed = 1;
                    ReleaseCapture();
                    PostMessageW(t, WM_SYSCOMMAND, SC_MOVE | HTCAPTION, MAKELPARAM(o.from.x, o.from.y));
                } else if (o.pushed == 1 && d >= 40) {
                    o.pushed = 2;
                    if (g_log) {
                        printf("%p second way to move\n", (void*)t);
                        fflush(stdout);
                    }
                    ReleaseCapture();
                    PostMessageW(t, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(q.x, q.y));
                }
            }
            if (o.hot < 0) {
                soonest(o.sampleAt, GetTickCount64() + 60);
                o.settle = 0;
            }
            o.hot = PtInRect(&c, p) && (o.down >= 0 || !onGrip(o, p.y)) ? slotAt(o, p.x) : -1;
            if (g_only && lp && wp == 0xffff) {
                return 0;  // synthetic hover from the tests
            }
            TRACKMOUSEEVENT te{sizeof te, TME_LEAVE, w, 0};
            TrackMouseEvent(&te);
            return 0;
        }
        case WM_MOUSELEAVE:
            if (GetCapture() != w) {
                o.hot = -1;
            }
            return 0;
        case WM_CAPTURECHANGED:
            o.down = -1;
            return 0;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK: {
            int i = slotAt(o, p.x);
            POINT q;
            GetCursorPos(&q);
            bool grip = onGrip(o, p.y);
            if (i < 0 || grip) {  // where the native buttons were: now plain title bar
                if (!IsWindowEnabled(t)) {
                    return 0;
                }
                SetForegroundWindow(t);
                if (m == WM_LBUTTONDBLCLK && !grip) {
                    if (o.lay.s[MAXB].on && o.lay.s[MAXB].enabled) {
                        PostMessageW(t, WM_SYSCOMMAND, IsZoomed(t) ? SC_RESTORE : SC_MAXIMIZE, 0);
                    }
                } else if (grip) {
                    ReleaseCapture();
                    PostMessageW(t, WM_NCLBUTTONDOWN, HTTOP, MAKELPARAM(q.x, q.y));
                } else {
                    o.pressed = true;
                    o.pushed = 0;
                    o.from = q;
                }  // the window starts to move with the first mouse move
                return 0;
            }
            o.hot = o.down = i;
            SetCapture(w);
            return 0;
        }
        case WM_LBUTTONUP: {
            int i = PtInRect(&c, p) ? slotAt(o, p.x) : -1, d = o.down;
            ReleaseCapture();
            if (i < 0 || i != d || !o.lay.s[i].enabled) {
                return 0;
            }
            if (!IsWindowEnabled(t)) {
                MessageBeep(MB_OK);
                return 0;
            }  // blocked by a dialog
            if (i == MAXB) {
                SetForegroundWindow(t);
            }
            PostMessageW(t, WM_SYSCOMMAND, i == MINB ? SC_MINIMIZE : i == CLOSEB ? SC_CLOSE : IsZoomed(t) ? SC_RESTORE : SC_MAXIMIZE, 0);
            return 0;
        }
        case WM_DESTROY:
            dropVisuals(o);
            o.wnd = 0;
            o.shown = false;
            return 0;  // the app destroyed its children; look() decides what is next
    }
    return DefWindowProcW(w, m, wp, lp);
}
static void tint(Overlay& o, ULONGLONG now) {  // focus changed: use the colour already known for that state
    bool a = GetForegroundWindow() == o.target;
    if (a == o.active) {
        return;
    }
    o.active = a;
    if (!o.haveTone[a]) {
        o.stale = true;
    }
    if (o.stale) {
        soonest(o.sampleAt, now + 30);
        o.settle = 0;
    }
    if (o.haveTone[a] && memcmp(o.tone, o.tones[a], sizeof o.tone)) {
        memcpy(o.tone, o.tones[a], sizeof o.tone);
        o.dirty = true;
    }
}
static LRESULT CALLBACK ctlProc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    if (!tl) {
        return DefWindowProcW(w, m, wp, lp);
    }
    Overlay& o = *tl;
    ULONGLONG now = GetTickCount64();
    switch (m) {
        case WM_POKE:
            if (wp == 2) {
                o.seen[0].ok = o.seen[1].ok = false;
                o.tries = 0;
                o.asked = false;
                soonest(o.rescanAt, now + 400);
            }  // the native buttons moved
            tint(o, now);
            if (o.stale) {
                soonest(o.sampleAt, now + 30);
            }
            if (o.store && o.shown && o.pinHost != g_pins) {
                o.dirty = true;
            }
            look(o);
            restack(o);
            if (wp && o.shown) {
                soonest(o.sampleAt, now + 200);
                o.settle = 0;
            }
            return 0;  // wp: focus changed, title bars change colour
        case WM_TIMER:
            look(o);
            restack(o);
            if (o.stale) {
                soonest(o.sampleAt, now);
            }
            if (!o.wnd && o.lay.ok && !off(o) && IsWindow(o.target)) {
                makeWindow(o);
                o.showAt = now;
            }
            return 0;
        case WM_FOUND: {
            std::unique_ptr<Found> f((Found*)lp);
            if (g_log) {
                printf("%p %s ok=%d", (void*)o.target, f->uia ? "uia" : "scan", f->lay.ok);
                for (auto& q : f->lay.s) {
                    printf(" (%d %d-%d)", q.on, q.r, q.l);
                }
                printf("\n");
                fflush(stdout);
            }
            if (f->zoomed == o.zoomed && f->dpi == o.dpi) {
                if (!f->uia) {
                    scanned(o, f->lay, now);
                } else if (f->lay.ok) {
                    o.rescanAt = 0;
                    apply(o, f->lay, now, true);
                    if (!o.shown && !o.showAt) {
                        o.showAt = now;
                    }
                }
            } else {
                if (f->uia) {
                    o.asked = false;
                }
                soonest(o.rescanAt, now + 100);
            }
            return 0;
        }
        case WM_CLOSE:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}
static void CALLBACK onTarget(HWINEVENTHOOK, DWORD ev, HWND h, LONG obj, LONG child, DWORD, DWORD) {
    if (!tl || h != tl->target || child) {
        return;
    }
    if (ev == EVENT_OBJECT_REORDER) {
        if (tl->child) {
            restack(*tl);
        }
        return;
    }  // reported for the client area
    if (obj != OBJID_WINDOW) {
        return;
    }
    Overlay& o = *tl;
    ULONGLONG now = GetTickCount64();
    switch (ev) {
        case EVENT_OBJECT_LOCATIONCHANGE:
            follow(o);
            return;
        case EVENT_SYSTEM_MOVESIZESTART:
            o.dragged = true;
            return;
        case EVENT_SYSTEM_MOVESIZEEND:
            o.dragged = false;
            look(o);
            soonest(o.sampleAt, now + 60);
            o.settle = 0;
            return;
        case EVENT_SYSTEM_MINIMIZESTART:
            if (!o.child && !o.owned) {
                hide(o);
            }
            o.hidden = true;
            return;
        case EVENT_OBJECT_NAMECHANGE:
            if (!o.sampleAt) {
                o.sampleAt = max(now + 150, o.sampled + 700);
            }
            return;  // e.g. another tab
        case EVENT_SYSTEM_FOREGROUND:
            tint(o, now);
            look(o);
            restack(o);
            soonest(o.sampleAt, now + 200);
            o.settle = 0;
            return;
        default:
            look(o);
            restack(o);
    }
}
static void overlayThread(HWND target) {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Overlay o;
    o.target = target;
    tl = &o;
    o.ctl = CreateWindowExW(0, L"SmoothMacDotCtl", 0, 0, 0, 0, 0, 0, HWND_MESSAGE, 0, g_inst, 0);
    {
        std::lock_guard<std::mutex> l(g_listMx);
        g_live[target] = o.ctl;
    }
    GetWindowRect(target, &o.rc);
    o.dpi = GetDpiForWindow(target);
    o.zoomed = IsZoomed(target);
    o.arranged = isArranged(target);
    DWORD pid, tid = GetWindowThreadProcessId(target, &pid);
    std::vector<HWINEVENTHOOK> hooks;
    DWORD ev[][2] = {{EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND},     {EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MOVESIZEEND},
                     {EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND}, {EVENT_OBJECT_DESTROY, EVENT_OBJECT_REORDER},
                     {EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_NAMECHANGE}, {EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED}};
    for (auto& e : ev) {
        hooks.push_back(SetWinEventHook(e[0], e[1], 0, onTarget, pid, tid, WINEVENT_OUTOFCONTEXT));
    }
    o.key = appKey(target);
    if (recall(o) && !fullscreen(o)) {
        makeWindow(o);
        if (g_log) {
            printf("%p known app\n", (void*)target);
            fflush(stdout);
        }
    }
    SetCoalescableTimer(o.ctl, 1, 3000, 0, 1500);  // for what no event tells; Windows may put these together
    look(o);
    soonest(o.rescanAt, GetTickCount64() + 60);
    LARGE_INTEGER fq, last, t;
    QueryPerformanceFrequency(&fq);
    QueryPerformanceCounter(&last);
    bool busy = false, run = true;
    MSG msg;
    while (run) {
        while (PeekMessageW(&msg, 0, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                run = false;
                break;
            }
            DispatchMessageW(&msg);
        }
        if (!run) {
            break;
        }
        ULONGLONG now = GetTickCount64();
        tick(o, now);
        QueryPerformanceCounter(&t);
        double dt = busy ? min(50.0, (t.QuadPart - last.QuadPart) * 1000.0 / fq.QuadPart) : 6;
        last = t;
        busy = animate(o, dt);
        o.dirty = o.dirty && !o.shown;
        if (busy && !o.band) {
            DwmFlush();
            continue;
        }
        ULONGLONG at = 0;
        if (!o.hidden) {
            if (o.rescanAt) {
                soonest(at, o.rescanAt);
            }
            if (o.stackAt) {
                soonest(at, o.stackAt);
            }
            if (o.veilUntil) {
                soonest(at, o.veilUntil);
            }
            if (o.sampleAt && !o.band) {
                soonest(at, max(o.sampleAt, o.calm));
            }
            if (o.lay.ok && o.haveColor && !o.shown && o.showAt) {
                soonest(at, o.showAt);
            }
            if (o.band) {
                soonest(at, o.movedAt + 161);
            }
        }
        bool sizing = o.dragged && o.veilUntil > GetTickCount64() + 360;  // changed its width within the last 40 ms
        if (!o.pinned && (sizing || (o.band && GetTickCount64() - o.movedAt < 40))) {  // being moved right now: watch closely, so that both windows land in the same frame
            LARGE_INTEGER s0, s1;
            QueryPerformanceCounter(&s0);
            s1 = s0;
            while (!HIWORD(GetQueueStatus(QS_ALLINPUT)) && s1.QuadPart - s0.QuadPart < fq.QuadPart / 250) {
                follow(o);
                LARGE_INTEGER e;
                do {
                    YieldProcessor();
                    QueryPerformanceCounter(&e);
                } while (e.QuadPart - s1.QuadPart < fq.QuadPart / 25000);
                s1 = e;
            }
            continue;
        }
        DWORD wait = busy ? 4 : !at ? INFINITE : at > now ? (DWORD)(at - now) : 1;
        MsgWaitForMultipleObjectsEx(0, 0, wait, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
    for (auto h : hooks) {
        UnhookWinEvent(h);
    }
    if (IsWindow(target)) {
        calmWindow(o, false);
        tell(o, false);
        pin(o, false);
    }
    dropVisuals(o);
    HWND w = o.wnd, v = o.veil;
    tl = 0;
    if (v && IsWindow(v)) {
        DestroyWindow(v);
    }
    if (w && IsWindow(w)) {
        DestroyWindow(w);
    }
    DestroyWindow(o.ctl);
    std::lock_guard<std::mutex> l(g_listMx);
    g_live.erase(target);
}

// ---------- main thread: finds windows ----------
static std::map<HWND, std::pair<LONG, ULONGLONG>> g_skip;  // windows already found unsuitable
static void consider(HWND h) {
    if (!IsWindowVisible(h)) {
        return;
    }
    {
        std::lock_guard<std::mutex> l(g_listMx);
        if (g_live.count(h)) {
            return;
        }
    }
    LONG st = GetWindowLongW(h, GWL_STYLE);
    ULONGLONG now = GetTickCount64();
    auto k = g_skip.find(h);
    if (k != g_skip.end() && k->second.first == st && now - k->second.second < 120000) {
        return;
    }
    if (!eligible(h)) {
        g_skip[h] = {st, now};
        return;
    }
    {
        std::lock_guard<std::mutex> l(g_listMx);
        g_live[h] = 0;
    }
    std::thread(overlayThread, h).detach();
}
static void broadcast(UINT m, WPARAM wp) {
    std::lock_guard<std::mutex> l(g_listMx);
    for (auto& k : g_live) {
        if (k.second) {
            PostMessageW(k.second, m, wp, 0);
        }
    }
}
// 0 in the registry means that nothing at all may be there, which is for games. Without a value there is no helper in the
// compositor, and all title bars are done here.
static bool allowed() {
    DWORD v = 1, n = sizeof v;
    return RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\DWM", L"SmoothMacButtons", RRF_RT_REG_DWORD, 0, &v, &n) || v;
}
static bool g_allowed = true;
static bool g_poke, g_focus, g_find;
static void CALLBACK onGlobal(HWINEVENTHOOK, DWORD ev, HWND h, LONG obj, LONG child, DWORD, DWORD) {
    if (obj != OBJID_WINDOW || child || !h) {
        return;
    }
    if (GetAncestor(h, GA_ROOT) != h && ev != EVENT_SYSTEM_FOREGROUND) {
        return;
    }
    if (ev == EVENT_SYSTEM_FOREGROUND) {
        g_focus = true;
    }
    g_skip.erase(h);  // look at this one again
    if (!g_find) {
        g_find = true;
        PostMessageW(g_main, WM_DISCOVER, 0, 0);
    }
    if (ev == EVENT_SYSTEM_FOREGROUND && !g_poke) {
        g_poke = true;
        SetTimer(g_main, 2, USER_TIMER_MINIMUM, 0);
    }
}

static LRESULT CALLBACK mainProc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
        case WM_DISCOVER: {
            g_find = false;
            if (bool a = g_only || allowed(); a != g_allowed) {
                g_allowed = a;
                g_skip.clear();
                if (!a) {
                    broadcast(WM_CLOSE, 0);
                }
            }
            if (!g_allowed) {
                return 0;
            }
            ULONGLONG pins = pinMod();
            if (g_pins.exchange(pins) != pins) {
                broadcast(WM_POKE, 0);
            }
            bool nat = nativeMod();
            if (nat != g_native) {
                g_native = nat;
                if (g_log) {
                    printf("native=%d\n", nat);
                    fflush(stdout);
                }
                broadcast(WM_POKE, 2);
            }
            EnumWindows(
                [](HWND h, LPARAM) -> BOOL {
                    consider(h);
                    return TRUE;
                },
                0);
            return 0;
        }
        case WM_TIMER:
            if (wp == 2) {
                KillTimer(w, 2);
                g_poke = false;
                broadcast(WM_POKE, g_focus);
                g_focus = false;
                return 0;
            }
            for (auto i = g_skip.begin(); i != g_skip.end();) {
                i = IsWindow(i->first) ? std::next(i) : g_skip.erase(i);
            }
            SendMessageW(w, WM_DISCOVER, 0, 0);
            return 0;
        case WM_SETTINGCHANGE: {
            BOOL a = TRUE;
            SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &a, 0);
            g_anim = a;
            broadcast(WM_POKE, 1);
            return 0;
        }
        case WM_CLOSE:
            DestroyWindow(w);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}

// Runs until standard input ends: the shell holds the other end, so this goes with it, however it ends.
// For tests: `only` is the process whose windows are used, 0 for all.
extern "C" int smooth_dots(DWORD only, bool log) {
    g_inst = GetModuleHandleW(0);
    g_only = only;
    g_log = log;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HANDLE mx = CreateMutexW(0, FALSE, only ? L"Local\\SmoothMacDotsTest" : L"Local\\SmoothMacDots");  // an earlier one may still be leaving
    if (WaitForSingleObject(mx, 10000) == WAIT_TIMEOUT) {
        return 1;
    }
    if (HWND w = only ? 0 : FindWindowW(L"MacButtonsMain", 0)) {  // the program this comes from does the same
        PostMessageW(w, WM_CLOSE, 0, 0);
        for (int i = 0; i < 100 && IsWindow(w); i++) {
            Sleep(50);
        }
    }
    g_exclude.push_back(L"zen.exe");  // has such buttons of its own
    Gdiplus::GdiplusStartupInput gi;
    ULONG_PTR tok;
    if (Gdiplus::GdiplusStartup(&tok, &gi, 0) != Gdiplus::Ok) {
        return 1;
    }
    WNDCLASSW c{};
    c.hInstance = g_inst;
    c.style = CS_DBLCLKS;
    c.lpfnWndProc = ovProc;
    c.lpszClassName = L"SmoothMacDot";
    RegisterClassW(&c);
    c.lpfnWndProc = [](HWND w, UINT m, WPARAM a, LPARAM b) -> LRESULT { return m == WM_NCHITTEST ? HTTRANSPARENT : DefWindowProcW(w, m, a, b); };
    c.lpszClassName = L"SmoothMacVeil";
    RegisterClassW(&c);
    c.style = 0;
    c.lpfnWndProc = ctlProc;
    c.lpszClassName = L"SmoothMacDotCtl";
    RegisterClassW(&c);
    c.lpfnWndProc = mainProc;
    c.lpszClassName = only ? L"SmoothMacDotsTest" : L"SmoothMacDots";
    RegisterClassW(&c);
    g_main = CreateWindowExW(WS_EX_TOOLWINDOW, c.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0, 0, 0, g_inst, 0);
    if (!g_main) {
        return 1;
    }
    BOOL an = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &an, 0);
    g_anim = an;
    std::thread([] {
        char b[16];
        DWORD n;
        while (ReadFile(GetStdHandle(STD_INPUT_HANDLE), b, sizeof b, &n, 0) && n) {
        }
        PostMessageW(g_main, WM_CLOSE, 0, 0);
    }).detach();
    if (!only) {
        tellNative();
    }
    g_native = nativeMod();
    g_pins = pinMod();
    std::thread(worker).detach();
    std::thread(scanner).detach();
    DWORD ev[][2] = {
        {EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND}, {EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW}, {EVENT_OBJECT_UNCLOAKED, EVENT_OBJECT_UNCLOAKED}};
    for (auto& e : ev) {
        SetWinEventHook(e[0], e[1], 0, onGlobal, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    }
    SetCoalescableTimer(g_main, 1, 5000, 0, 1500);
    PostMessageW(g_main, WM_DISCOVER, 0, 0);
    MSG msg;
    while (GetMessageW(&msg, 0, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    broadcast(WM_CLOSE, 0);  // let every thread remove its window
    for (int i = 0; i < 60; i++) {
        {
            std::lock_guard<std::mutex> l(g_listMx);
            if (g_live.empty()) {
                break;
            }
        }
        Sleep(20);
    }
    if (!only) {
        tellNative();  // the window is gone
    }
    ReleaseMutex(mx);
    ExitProcess(0);
}
