// ryx_window.hpp — host-side humanized mouse/keyboard driver for emulator windows.
// C++17, Windows 10/11, MSVC or MinGW-w64.
// Drives BlueStacks / MSI App Player / LDPlayer / MEmu / Nox windows through the
// normal Windows input queue (SendInput) at the window's client pixels. Inside the
// emulator that input arrives on the emulator's own native touch/keymap pipeline,
// so the guest sees ordinary emulator input and nothing ADB-related exists on the host.
#pragma once
#include "ryx_console.hpp"
#include <tlhelp32.h>

namespace ryx {

struct WindowTarget {
    HWND hwnd = nullptr;
    uint32_t pid = 0;
    std::wstring exe;
    std::wstring title;
    int client_x = 0, client_y = 0, client_w = 0, client_h = 0;
};

struct WinSearch {
    uint32_t pid = 0;
    std::wstring title_sub;
    std::wstring exe_sub;
};

inline const wchar_t* const kEmulatorExes[] = {
    L"hd-player.exe", L"androidemulator.exe", L"aow_exe.exe", L"dnplayer.exe",
    L"ldplayer9.exe", L"memu.exe", L"memuheadless.exe", L"nox.exe", L"noxplayer.exe",
};

inline const wchar_t* const kEmulatorTitles[] = {
    L"msi app player", L"bluestacks", L"gameloop", L"ldplayer", L"memu", L"noxplayer", L"nox",
};

struct WinEnumCtx {
    WinSearch search;
    const std::vector<std::pair<DWORD, std::wstring>>* procs = nullptr;
    WindowTarget best;
    long long best_area = 0;
};

inline BOOL CALLBACK win_enum_proc(HWND h, LPARAM lp) {
    auto* ctx = reinterpret_cast<WinEnumCtx*>(lp);
    if (!IsWindowVisible(h) || IsIconic(h)) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (ctx->search.pid && pid != ctx->search.pid) return TRUE;

    wchar_t cls[128]{};
    GetClassNameW(h, cls, 128);
    if (wcscmp(cls, L"ConsoleWindowClass") == 0 || wcscmp(cls, L"IME") == 0 ||
        wcscmp(cls, L"MSCTFIME UI") == 0 || wcscmp(cls, L"Progman") == 0 ||
        wcscmp(cls, L"WorkerW") == 0 || wcscmp(cls, L"Shell_TrayWnd") == 0)
        return TRUE;

    std::wstring exe;
    if (ctx->procs) {
        for (const auto& p : *ctx->procs) {
            if (p.first == pid) { exe = p.second; break; }
        }
    }
    wchar_t title[512]{};
    GetWindowTextW(h, title, 512);
    std::wstring lt = to_lower(title), le = to_lower(exe);

    bool match = false;
    if (ctx->search.pid || !ctx->search.title_sub.empty() || !ctx->search.exe_sub.empty()) {
        match = true;
        if (!ctx->search.title_sub.empty() &&
            lt.find(to_lower(ctx->search.title_sub)) == std::wstring::npos) match = false;
        if (!ctx->search.exe_sub.empty() &&
            le.find(to_lower(ctx->search.exe_sub)) == std::wstring::npos) match = false;
    } else {
        for (auto* e : kEmulatorExes) {
            if (le.find(e) != std::wstring::npos) { match = true; break; }
        }
        if (!match) {
            for (auto* t : kEmulatorTitles) {
                if (lt.find(t) != std::wstring::npos) { match = true; break; }
            }
        }
    }
    if (!match) return TRUE;

    RECT rc{};
    if (!GetClientRect(h, &rc)) return TRUE;
    long long w = rc.right - rc.left, ht = rc.bottom - rc.top;
    if (w < 64 || ht < 64) return TRUE;
    LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    if (ex & WS_EX_TOOLWINDOW) return TRUE;

    long long area = w * ht;
    if (area > ctx->best_area) {
        ctx->best_area = area;
        ctx->best.hwnd = h;
        ctx->best.pid = pid;
        ctx->best.exe = exe;
        ctx->best.title = title;
        ctx->best.client_w = (int)w;
        ctx->best.client_h = (int)ht;
    }
    return TRUE;
}

inline bool find_app_window(const WinSearch& s, WindowTarget& out, std::wstring* err = nullptr) {
    std::vector<std::pair<DWORD, std::wstring>> procs;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                procs.emplace_back(pe.th32ProcessID, std::wstring(pe.szExeFile));
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }
    WinEnumCtx ctx;
    ctx.search = s;
    ctx.procs = &procs;
    EnumWindows(win_enum_proc, reinterpret_cast<LPARAM>(&ctx));
    if (!ctx.best.hwnd) {
        set_err(err, L"no matching emulator window found (is the emulator running?)");
        return false;
    }
    RECT rc{};
    GetClientRect(ctx.best.hwnd, &rc);
    POINT tl{0, 0};
    ClientToScreen(ctx.best.hwnd, &tl);
    ctx.best.client_x = tl.x;
    ctx.best.client_y = tl.y;
    ctx.best.client_w = (int)(rc.right - rc.left);
    ctx.best.client_h = (int)(rc.bottom - rc.top);
    out = ctx.best;
    return true;
}

inline bool handle_is_elevated(HANDLE proc) {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(proc, TOKEN_QUERY, &tok)) return false;
    TOKEN_ELEVATION te{};
    DWORD sz = 0;
    bool r = GetTokenInformation(tok, TokenElevation, &te, sizeof(te), &sz) &&
             te.TokenIsElevated != 0;
    CloseHandle(tok);
    return r;
}

inline bool self_is_elevated() { return handle_is_elevated(GetCurrentProcess()); }

inline bool pid_is_elevated(DWORD pid) {
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return false;
    bool r = handle_is_elevated(p);
    CloseHandle(p);
    return r;
}

// Humanized cursor + keyboard driver bound to one emulator window.
// Coordinates live in a virtual space (coord_w x coord_h, default = window client
// size) and are mapped onto the window's client rectangle on screen.
class WinInput {
public:
    WinInput(const WindowTarget& t, double coord_w = 0.0, double coord_h = 0.0, uint64_t seed = 0)
        : t_(t), rng_(seed) {
        coord_w_ = (coord_w > 0.0) ? coord_w : (double)t.client_w;
        coord_h_ = (coord_h > 0.0) ? coord_h : (double)t.client_h;
        if (coord_w_ < 2.0) coord_w_ = 2.0;
        if (coord_h_ < 2.0) coord_h_ = 2.0;
        vp_x_ = 0;
        vp_y_ = 0;
        vp_w_ = t.client_w;
        vp_h_ = t.client_h;
        if (timeBeginPeriod(1) == TIMERR_NOERROR) timer_active_ = true;
    }

    ~WinInput() {
        if (down_) {
            INPUT in{};
            in.type = INPUT_MOUSE;
            in.mi.dwFlags = MOUSEEVENTF_LEFTUP;
            SendInput(1, &in, sizeof(in));
        }
        if (timer_active_) timeEndPeriod(1);
    }

    WinInput(const WinInput&) = delete;
    WinInput& operator=(const WinInput&) = delete;

    void set_human(bool on) { human_ = on; }
    void set_emit_pressure(bool) {}
    void set_viewport(int x, int y, int w, int h) {
        vp_x_ = x;
        vp_y_ = y;
        if (w > 0) vp_w_ = w;
        if (h > 0) vp_h_ = h;
    }

    const WindowTarget& target() const { return t_; }
    bool is_down() const { return down_; }

    bool is_foreground() const {
        HWND fg = GetForegroundWindow();
        if (!fg) return false;
        if (fg == t_.hwnd) return true;
        return GetAncestor(fg, GA_ROOT) == t_.hwnd;
    }

    bool focus(std::wstring* err = nullptr) {
        if (!IsWindow(t_.hwnd)) { set_err(err, L"emulator window disappeared"); return false; }
        if (is_foreground()) return true;
        HWND fg = GetForegroundWindow();
        DWORD fg_tid = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
        DWORD me = GetCurrentThreadId();
        bool attached = fg_tid && fg_tid != me && AttachThreadInput(me, fg_tid, TRUE);
        if (IsIconic(t_.hwnd)) ShowWindow(t_.hwnd, SW_RESTORE);
        BringWindowToTop(t_.hwnd);
        SetForegroundWindow(t_.hwnd);
        SetFocus(t_.hwnd);
        if (attached) AttachThreadInput(me, fg_tid, FALSE);
        Sleep(100);
        if (is_foreground()) return true;

        // Foreground lock: a synthetic Alt keypress releases SetForegroundWindow.
        INPUT alt[2]{};
        alt[0].type = INPUT_KEYBOARD; alt[0].ki.wVk = VK_MENU;
        alt[1].type = INPUT_KEYBOARD; alt[1].ki.wVk = VK_MENU; alt[1].ki.dwFlags = KEYEVENTF_KEYUP;
        SendInput(2, alt, sizeof(INPUT));
        BringWindowToTop(t_.hwnd);
        SetForegroundWindow(t_.hwnd);
        Sleep(120);
        if (is_foreground()) return true;

        typedef void (WINAPI *SwitchToThisWindowFn)(HWND, BOOL);
        if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
            auto sw = reinterpret_cast<SwitchToThisWindowFn>(
                reinterpret_cast<void*>(GetProcAddress(u32, "SwitchToThisWindow")));
            if (sw) { sw(t_.hwnd, TRUE); Sleep(150); }
        }
        if (is_foreground()) return true;

        if (!IsIconic(t_.hwnd)) {
            ShowWindow(t_.hwnd, SW_MINIMIZE);
            Sleep(80);
            ShowWindow(t_.hwnd, SW_RESTORE);
            Sleep(120);
        }
        SetForegroundWindow(t_.hwnd);
        if (is_foreground()) return true;
        set_err(err, L"could not bring the emulator window to the foreground; click it once and retry");
        return false;
    }

    bool preflight(std::wstring* err = nullptr) const {
        if (!IsWindow(t_.hwnd)) { set_err(err, L"emulator window disappeared"); return false; }
        if (!self_is_elevated() && pid_is_elevated(t_.pid)) {
            set_err(err, L"emulator runs elevated (Administrator); launch RyX from an elevated prompt");
            return false;
        }
        return true;
    }

    bool tap(double x, double y, int hold_ms = 55, std::wstring* err = nullptr) {
        if (down_) { set_err(err, L"left button already down; release it first"); return false; }
        if (!ensure_foreground(err)) return false;
        POINT tp = to_screen(x, y);
        POINT cur{};
        GetCursorPos(&cur);
        glide_screen(cur.x, cur.y, tp.x, tp.y, 0, 0.0, 1.0);
        sleep_ms(human_ ? rng_.irange(18, 70) : 5);
        if (!send_button(true)) {
            set_err(err, L"SendInput mouse down failed: " + winerr(GetLastError()));
            return false;
        }
        down_ = true;
        int dwell = human_ ? std::clamp(hold_ms + rng_.irange(-8, 14), 24, 4000) : hold_ms;
        sleep_ms(std::max(1, dwell));
        if (human_) {
            POINT j = tp;
            j.x += rng_.irange(-1, 1);
            j.y += rng_.irange(-1, 1);
            send_mouse_abs_screen(j.x, j.y);
        }
        bool ok = send_button(false);
        down_ = false;
        if (!ok) { set_err(err, L"SendInput mouse up failed"); return false; }
        return true;
    }

    // Left click at the current cursor position without moving it (pointer-locked fire).
    bool click(int hold_ms = 55, std::wstring* err = nullptr) {
        if (down_) { set_err(err, L"left button already down; release it first"); return false; }
        if (!ensure_foreground(err)) return false;
        if (!send_button(true)) { set_err(err, L"SendInput mouse down failed"); return false; }
        down_ = true;
        int dwell = human_ ? std::clamp(hold_ms + rng_.irange(-8, 14), 24, 4000) : hold_ms;
        sleep_ms(std::max(1, dwell));
        bool ok = send_button(false);
        down_ = false;
        if (!ok) { set_err(err, L"SendInput mouse up failed"); return false; }
        return true;
    }

    bool swipe(double x0, double y0, double x1, double y1, int duration_ms = 0,
               double curve = 0.0, double tremor = 1.0, std::wstring* err = nullptr) {
        if (down_) { set_err(err, L"left button already down; release it first"); return false; }
        if (!ensure_foreground(err)) return false;
        POINT a = to_screen(x0, y0), b = to_screen(x1, y1);
        POINT cur{};
        GetCursorPos(&cur);
        glide_screen(cur.x, cur.y, a.x, a.y, 0, 0.0, 1.0);
        sleep_ms(human_ ? rng_.irange(15, 45) : 5);
        if (!send_button(true)) { set_err(err, L"SendInput mouse down failed"); return false; }
        down_ = true;
        glide_screen(a.x, a.y, b.x, b.y, duration_ms, curve, tremor);
        sleep_ms(human_ ? rng_.irange(12, 34) : 5);
        bool ok = send_button(false);
        down_ = false;
        if (!ok) { set_err(err, L"SendInput mouse up failed"); return false; }
        return true;
    }

    bool down(int /*slot*/, double x, double y, std::wstring* err = nullptr) {
        if (down_) { set_err(err, L"left button already down"); return false; }
        if (!ensure_foreground(err)) return false;
        POINT tp = to_screen(x, y);
        POINT cur{};
        GetCursorPos(&cur);
        glide_screen(cur.x, cur.y, tp.x, tp.y, 0, 0.0, 1.0);
        sleep_ms(human_ ? rng_.irange(15, 50) : 5);
        if (!send_button(true)) { set_err(err, L"SendInput mouse down failed"); return false; }
        down_ = true;
        return true;
    }

    bool move(int slot, double x, double y, std::wstring* err = nullptr) {
        return glide(slot, x, y, 0, 0.0, 1.0, err);
    }

    bool glide(int /*slot*/, double x, double y, int duration_ms = 0,
               double curve = 0.0, double tremor = 1.0, std::wstring* err = nullptr) {
        if (down_ && !ensure_foreground(err)) return false;
        POINT tp = to_screen(x, y);
        POINT cur{};
        GetCursorPos(&cur);
        glide_screen(cur.x, cur.y, tp.x, tp.y, duration_ms, curve, tremor);
        return true;
    }

    bool up(int /*slot*/, std::wstring* err = nullptr) {
        if (!down_) { set_err(err, L"left button is not down"); return false; }
        if (!ensure_foreground(err)) return false;
        bool ok = send_button(false);
        down_ = false;
        if (!ok) { set_err(err, L"SendInput mouse up failed"); return false; }
        return true;
    }

    bool release_all(std::wstring* err = nullptr) {
        if (!down_) return true;
        bool ok = send_button(false);
        down_ = false;
        if (!ok) { set_err(err, L"SendInput mouse up failed"); return false; }
        return true;
    }

    // Keyboard tap: SendInput keyboard events using scan codes.
    bool key(int vk, int hold_ms = 55, std::wstring* err = nullptr) {
        if (!ensure_foreground(err)) return false;
        if (vk <= 0 || vk > 0xFF) { set_err(err, L"bad virtual-key code"); return false; }
        WORD scan = (WORD)MapVirtualKeyW((UINT)vk, MAPVK_VK_TO_VSC);
        INPUT in[2]{};
        for (auto& k : in) {
            k.type = INPUT_KEYBOARD;
            k.ki.wVk = (WORD)vk;
            k.ki.wScan = scan;
            k.ki.dwFlags = KEYEVENTF_SCANCODE;
        }
        bool ext = (vk >= VK_PRIOR && vk <= VK_DOWN) || vk == VK_INSERT || vk == VK_DELETE ||
                   vk == VK_HOME || vk == VK_END || vk == VK_RCONTROL || vk == VK_RMENU ||
                   vk == VK_NUMLOCK || vk == VK_DIVIDE || vk == VK_LWIN || vk == VK_RWIN;
        if (ext) {
            in[0].ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
            in[1].ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        }
        in[1].ki.dwFlags |= KEYEVENTF_KEYUP;
        if (SendInput(1, &in[0], sizeof(INPUT)) != 1) {
            set_err(err, L"SendInput key down failed: " + winerr(GetLastError()));
            return false;
        }
        int hold = human_ ? std::clamp(hold_ms + rng_.irange(-8, 12), 12, 5000) : hold_ms;
        sleep_ms(std::max(1, hold));
        if (SendInput(1, &in[1], sizeof(INPUT)) != 1) {
            set_err(err, L"SendInput key up failed: " + winerr(GetLastError()));
            return false;
        }
        return true;
    }

    // Relative mouse move (for pointer-locked FPS camera / aim motion).
    bool move_rel(int dx, int dy, int duration_ms = 0, std::wstring* err = nullptr) {
        if (!ensure_foreground(err)) return false;
        if (dx == 0 && dy == 0) return true;
        int dur = duration_ms;
        if (dur <= 0) {
            double dist = std::sqrt((double)dx * dx + (double)dy * dy);
            dur = human_ ? std::clamp((int)std::lround(dist * 2.2) + rng_.irange(-15, 25), 30, 600) : 60;
        }
        dur = std::clamp(dur, 8, 5000);
        if (!human_) {
            INPUT in{};
            in.type = INPUT_MOUSE;
            in.mi.dx = dx;
            in.mi.dy = dy;
            in.mi.dwFlags = MOUSEEVENTF_MOVE;
            if (SendInput(1, &in, sizeof(in)) != 1) {
                set_err(err, L"SendInput relative move failed: " + winerr(GetLastError()));
                return false;
            }
            return true;
        }
        int n = std::max(4, (int)std::lround(dur / 8.0));
        int sent_x = 0, sent_y = 0;
        double warp = rng_.range(0.88, 1.14);
        auto t0 = Clock::now();
        for (int i = 1; i <= n; ++i) {
            double t = (double)i / n;
            wait_until(t0 + std::chrono::microseconds((long long)std::llround(dur * 1000.0 * t)));
            double e = std::pow(t, warp);
            e = e * e * (3.0 - 2.0 * e);
            double jx = (i == n) ? 0.0 : rng_.range(-0.35, 0.35);
            double jy = (i == n) ? 0.0 : rng_.range(-0.35, 0.35);
            int ix = (int)std::lround(dx * e + jx);
            int iy = (int)std::lround(dy * e + jy);
            int stepx = ix - sent_x, stepy = iy - sent_y;
            if (stepx == 0 && stepy == 0) continue;
            INPUT in{};
            in.type = INPUT_MOUSE;
            in.mi.dx = stepx;
            in.mi.dy = stepy;
            in.mi.dwFlags = MOUSEEVENTF_MOVE;
            if (SendInput(1, &in, sizeof(in)) != 1) {
                set_err(err, L"SendInput relative move failed: " + winerr(GetLastError()));
                return false;
            }
            sent_x = ix;
            sent_y = iy;
        }
        return true;
    }

private:
    bool ensure_foreground(std::wstring* err) {
        if (!preflight(err)) return false;
        if (is_foreground()) return true;
        return focus(err);
    }

    POINT to_screen(double x, double y) const {
        double cx_cl = std::clamp(x, 0.0, coord_w_ - 1.0);
        double cy_cl = std::clamp(y, 0.0, coord_h_ - 1.0);
        double cxp = vp_x_ + cx_cl * (double)vp_w_ / coord_w_;
        double cyp = vp_y_ + cy_cl * (double)vp_h_ / coord_h_;
        cxp = std::clamp(cxp, 0.0, (double)(t_.client_w - 1));
        cyp = std::clamp(cyp, 0.0, (double)(t_.client_h - 1));
        POINT p{};
        p.x = t_.client_x + (LONG)std::lround(cxp);
        p.y = t_.client_y + (LONG)std::lround(cyp);
        return p;
    }

    static bool send_mouse_abs_screen(int sx, int sy) {
        int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
        int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
        int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        if (vw < 2) vw = 2;
        if (vh < 2) vh = 2;
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.dx = (LONG)std::llround((double)(sx - vx) * 65535.0 / (double)(vw - 1));
        in.mi.dy = (LONG)std::llround((double)(sy - vy) * 65535.0 / (double)(vh - 1));
        in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
        return SendInput(1, &in, sizeof(in)) == 1;
    }

    static bool send_button(bool down) {
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
        return SendInput(1, &in, sizeof(in)) == 1;
    }

    void glide_screen(double x0, double y0, double x1, double y1, int duration_ms,
                      double curve, double tremor) {
        double dx = x1 - x0, dy = y1 - y0;
        double dist = std::sqrt(dx * dx + dy * dy);
        if (dist < 0.5) {
            send_mouse_abs_screen((int)std::lround(x1), (int)std::lround(y1));
            SetCursorPos((int)std::lround(x1), (int)std::lround(y1));
            return;
        }
        int dur = duration_ms;
        if (dur <= 0) {
            if (human_) {
                dur = (int)std::lround(std::clamp(130.0 + dist * 0.42, 130.0, 520.0) *
                                       rng_.range(0.90, 1.14));
            } else {
                dur = 60;
            }
        }
        dur = std::clamp(dur, 8, 5000);
        int n = std::max(1, (int)std::lround(dur / 8.0));

        if (!human_) {
            auto t0 = Clock::now();
            for (int i = 1; i <= n; ++i) {
                double u = (double)i / n;
                wait_until(t0 + std::chrono::microseconds((long long)std::llround(u * dur * 1000.0)));
                send_mouse_abs_screen((int)std::lround(x0 + dx * u), (int)std::lround(y0 + dy * u));
            }
            SetCursorPos((int)std::lround(x1), (int)std::lround(y1));
            return;
        }

        const double ux = dx / dist, uy = dy / dist;
        const double px = -uy, py = ux;
        double bow = (curve == 0.0) ? rng_.range(-0.05, 0.05) : curve + rng_.range(-0.012, 0.012);
        const double c1off = bow * dist * rng_.range(0.85, 1.25);
        const double c2off = bow * dist * rng_.range(0.45, 0.85);
        const double c1x = x0 + dx / 3.0 + px * c1off, c1y = y0 + dy / 3.0 + py * c1off;
        const double c2x = x0 + dx * 2.0 / 3.0 + px * c2off, c2y = y0 + dy * 2.0 / 3.0 + py * c2off;
        const double warp = rng_.range(0.86, 1.16);
        const double amp = tremor * std::clamp(0.4 + dist * 0.004, 0.4, 2.4);
        const double f1 = rng_.range(5.5, 8.5), f2 = rng_.range(11.0, 16.0), f3 = rng_.range(4.0, 7.0);
        const double ph1 = rng_.range(0.0, 6.283185307179586);
        const double ph2 = rng_.range(0.0, 6.283185307179586);
        const double ph3 = rng_.range(0.0, 6.283185307179586);

        std::vector<double> times(n);
        for (int i = 0; i < n; ++i) {
            if (i == n - 1) { times[i] = (double)dur; break; }
            double base = (double)dur * (i + 1) / n;
            double t = base + rng_.range(-1.4, 1.4);
            t = (i == 0) ? std::max(3.0, t) : std::max(times[i - 1] + 1.5, t);
            times[i] = t;
        }

        auto t0 = Clock::now();
        for (int i = 0; i < n; ++i) {
            const double tms = times[i];
            const double u = std::clamp(tms / (double)dur, 0.0, 1.0);
            const double uw = std::pow(u, warp);
            const double s = uw * uw * (3.0 - 2.0 * uw);
            const double m = 1.0 - s;
            double bx = m * m * m * x0 + 3 * m * m * s * c1x + 3 * m * s * s * c2x + s * s * s * x1;
            double by = m * m * m * y0 + 3 * m * m * s * c1y + 3 * m * s * s * c2y + s * s * s * y1;
            const double ts = tms / 1000.0;
            const double env = std::min(1.0, 0.15 + u * 8.0);
            const double lat = amp * (0.62 * std::sin(6.283185307179586 * f1 * ts + ph1) +
                                      0.28 * std::sin(6.283185307179586 * f2 * ts + ph2) +
                                      0.30 * rng_.noise());
            const double lon = amp * 0.5 * std::sin(6.283185307179586 * f3 * ts + ph3);
            bx += px * lat * env + ux * lon * env;
            by += py * lat * env + uy * lon * env;
            wait_until(t0 + std::chrono::microseconds((long long)std::llround(tms * 1000.0)));
            send_mouse_abs_screen((int)std::lround(bx), (int)std::lround(by));
        }
        SetCursorPos((int)std::lround(x1), (int)std::lround(y1));
    }

    WindowTarget t_;
    Rng rng_;
    double coord_w_ = 2.0, coord_h_ = 2.0;
    int vp_x_ = 0, vp_y_ = 0, vp_w_ = 1, vp_h_ = 1;
    bool human_ = true;
    bool down_ = false;
    bool timer_active_ = false;
};

}  // namespace ryx
