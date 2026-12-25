// ryx_discovery.hpp — C++17, Windows 10/11.
// Finds the emulator's console listener on loopback by probing the banner, so
// nothing is fd by port number alone. Also maps coordinates to raw touch axes.
#pragma once
#include "ryx_console.hpp"

#include <iphlpapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#ifdef _MSC_VER
#pragma comment(lib, "iphlpapi.lib")
#endif

namespace ryx {

struct Instance {
    uint16_t port = 0;
    DWORD pid = 0;
    std::wstring image;
    bool auth_required = false;
    int window_x = 0, window_y = 0, window_w = 0, window_h = 0;
    std::string greeting;
};

struct Listener {
    uint16_t port;
    DWORD pid;
};

// Connect, read only the greeting, disconnect. A console answers immediately
// with "Android Console: ..."; every other loopback service is ignored.
inline bool probe_console(uint16_t port, std::string& greeting, int timeout_ms = 400) {
    WsaGuard wsa;
    if (!wsa.ok()) return false;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return false;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
        closesocket(s);
        return false;
    }
    std::string data;
    auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    while (data.find("Android Console") == std::string::npos) {
        auto left = deadline - Clock::now();
        if (left <= std::chrono::milliseconds(0)) break;
        int wait_ms = (int)std::chrono::duration_cast<std::chrono::milliseconds>(left).count();
        if (wait_ms > 120) wait_ms = 120;
        if (wait_ms < 1) wait_ms = 1;
        if (!wait_readable(s, wait_ms)) continue;
        char buf[1024];
        int n = recv(s, buf, (int)sizeof(buf), 0);
        if (n <= 0) break;
        data.append(buf, n);
        if (data.size() > 8192) break;
    }
    shutdown(s, SD_BOTH);
    closesocket(s);
    if (data.find("Android Console") == std::string::npos) return false;
    greeting = data;
    return true;
}

struct WindowBox {
    int x = 0, y = 0, w = 0, h = 0;
};

struct WindowEnumCtx {
    DWORD pid;
    HWND best;
    long long best_area;
};

inline BOOL CALLBACK enum_window_proc(HWND h, LPARAM lp) {
    auto* ctx = reinterpret_cast<WindowEnumCtx*>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != ctx->pid || !IsWindowVisible(h)) return TRUE;
    LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    if (ex & WS_EX_TOOLWINDOW) return TRUE;
    wchar_t cls[128];
    if (GetClassNameW(h, cls, 128)) {
        if (wcscmp(cls, L"ConsoleWindowClass") == 0 || wcscmp(cls, L"IME") == 0 ||
            wcscmp(cls, L"MSCTFIME UI") == 0) return TRUE;
    }
    RECT rc{};
    if (!GetClientRect(h, &rc)) return TRUE;
    long long w = rc.right - rc.left, hgt = rc.bottom - rc.top;
    if (w < 64 || hgt < 64) return TRUE;
    long long area = w * hgt;
    if (area > ctx->best_area) {
        ctx->best = h;
        ctx->best_area = area;
    }
    return TRUE;
}

inline WindowBox window_box_for_pid(DWORD pid) {
    WindowEnumCtx ctx{pid, nullptr, 0};
    EnumWindows(enum_window_proc, reinterpret_cast<LPARAM>(&ctx));
    WindowBox out;
    if (ctx.best) {
        RECT rc{};
        GetClientRect(ctx.best, &rc);
        POINT tl{0, 0};
        ClientToScreen(ctx.best, &tl);
        out.x = tl.x; out.y = tl.y;
        out.w = rc.right - rc.left; out.h = rc.bottom - rc.top;
    }
    return out;
}

// Incoming points live in display space (the game window's client pixels, or
// any consistent WxH grid). Raw axis values are what the virtual touchscreen
// expects. rotation = clockwise angle of the display relative to the raw axes.
struct Geometry {
    int display_w = 1280;
    int display_h = 720;
    int axis_x_max = 0;  // 0 => derived from display/rotation
    int axis_y_max = 0;
    int rotation = 0;    // 0, 90, 180, 270

    void resolve() {
        if (display_w < 2) display_w = 2;
        if (display_h < 2) display_h = 2;
        bool swap = (rotation == 90 || rotation == 270);
        if (axis_x_max <= 0) axis_x_max = (swap ? display_h : display_w) - 1;
        if (axis_y_max <= 0) axis_y_max = (swap ? display_w : display_h) - 1;
        if (axis_x_max < 1) axis_x_max = 1;
        if (axis_y_max < 1) axis_y_max = 1;
    }

    std::pair<int, int> to_raw(double x, double y) const {
        double nx = std::clamp(x / (double)display_w, 0.0, 1.0);
        double ny = std::clamp(y / (double)display_h, 0.0, 1.0);
        double fx = nx, fy = ny;
        switch (rotation) {
            case 90:  fx = ny;       fy = 1.0 - nx; break;
            case 180: fx = 1.0 - nx; fy = 1.0 - ny; break;
            case 270: fx = 1.0 - ny; fy = nx;       break;
            default: break;
        }
        int rx = (int)std::lround(fx * axis_x_max);
        int ry = (int)std::lround(fy * axis_y_max);
        rx = std::clamp(rx, 0, axis_x_max);
        ry = std::clamp(ry, 0, axis_y_max);
        return {rx, ry};
    }
};

inline std::vector<Listener> tcp_listeners() {
    std::vector<Listener> out;
    DWORD size = 0;
    DWORD rc = GetExtendedTcpTable(nullptr, &size, FALSE, AF_INET,
                                   TCP_TABLE_OWNER_PID_LISTENER, 0);
    if (rc != ERROR_INSUFFICIENT_BUFFER && rc != NO_ERROR) return out;
    std::vector<unsigned char> buf(size ? size : 1);
    rc = GetExtendedTcpTable(buf.data(), &size, FALSE, AF_INET,
                             TCP_TABLE_OWNER_PID_LISTENER, 0);
    if (rc != NO_ERROR) return out;
    auto* table = reinterpret_cast<MIB_TCPTABLE_OWNER_PID*>(buf.data());
    for (DWORD i = 0; i < table->dwNumEntries; ++i) {
        const MIB_TCPROW_OWNER_PID& r = table->table[i];
        uint16_t port = (uint16_t)ntohs((u_short)r.dwLocalPort);
        out.push_back({port, r.dwOwningPid});
    }
    return out;
}

inline std::vector<Instance> find_instances(bool deep_scan = false) {
    static const wchar_t* kProcNames[] = {
        L"androidemulator", L"gameloop", L"txgameassistant", L"aow_exe",
        L"hd-player", L"dnplayer", L"ldvboxheadless", L"nox", L"memu",
    };
    std::vector<std::pair<DWORD, std::wstring>> procs;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                std::wstring low = to_lower(pe.szExeFile);
                for (auto* n : kProcNames) {
                    if (low.find(n) != std::wstring::npos) {
                        procs.emplace_back(pe.th32ProcessID, std::wstring(pe.szExeFile));
                        break;
                    }
                }
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }

    auto listeners = tcp_listeners();
    std::vector<std::pair<uint16_t, DWORD>> cand;
    for (const Listener& l : listeners) {
        bool owned = false;
        for (const auto& p : procs) if (p.first == l.pid) { owned = true; break; }
        // Android console lives on even ports 5554..5584; odd ports are adbd, 5037 is the adb server.
        // Never touch an adb port: probing it would create exactly the connection we exist to avoid.
        if (l.port == 5037 || l.port == 5555 || l.port == 5557) continue;
        bool classic_port = (l.port >= 5554 && l.port <= 5584 && (l.port % 2) == 0);
        if (owned || classic_port || deep_scan) cand.emplace_back(l.port, l.pid);
    }
    std::sort(cand.begin(), cand.end());
    cand.erase(std::unique(cand.begin(), cand.end(),
                           [](const auto& a, const auto& b) { return a.first == b.first; }),
               cand.end());

    std::vector<Instance> found;
    for (const auto& [port, pid] : cand) {
        std::string greeting;
        if (!probe_console(port, greeting)) continue;
        Instance inst;
        inst.port = port;
        inst.pid = pid;
        inst.auth_required = greeting.find("Authentication required") != std::string::npos;
        inst.greeting = greeting;
        for (const auto& p : procs) if (p.first == pid) inst.image = p.second;
        WindowBox wb = window_box_for_pid(pid);
        inst.window_x = wb.x; inst.window_y = wb.y;
        inst.window_w = wb.w; inst.window_h = wb.h;
        found.push_back(inst);
    }
    return found;
}

}  // namespace ryx
