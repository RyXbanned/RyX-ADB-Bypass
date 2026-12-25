// ryx_console.hpp — C++17, Windows 10/11, MSVC or MinGW-w64.
// Console transport: talks to the QEMU/Android emulator's classic console
// (raw loopback TCP text protocol). No adb, no guest-side code, no files.
#pragma once
#ifndef _WIN32
#error "ryx targets Windows"
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <timeapi.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <string>
#include <thread>
#include <vector>

#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "winmm.lib")
#endif

namespace ryx {

using Clock = std::chrono::steady_clock;

inline void set_err(std::wstring* e, const std::wstring& s) { if (e) *e = s; }

inline void sleep_ms(int ms) {
    if (ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

inline void wait_until(Clock::time_point t) {
    for (;;) {
        auto now = Clock::now();
        if (now >= t) return;
        auto left = t - now;
        if (left > std::chrono::milliseconds(2))
            std::this_thread::sleep_until(t - std::chrono::milliseconds(1));
        else if (left > std::chrono::microseconds(300))
            std::this_thread::yield();
        // final <300us: spin
    }
}

inline std::wstring winerr(DWORD code) {
    wchar_t* buf = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                       FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, code, 0, reinterpret_cast<LPWSTR>(&buf), 0, nullptr);
    std::wstring s = buf ? buf : L"unknown";
    if (buf) LocalFree(buf);
    while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r' || s.back() == L' ' || s.back() == L'.'))
        s.pop_back();
    return s + L" (" + std::to_wstring(code) + L")";
}

inline std::wstring to_lower(std::wstring s) {
    for (auto& c : s) if (c >= L'A' && c <= L'Z') c = (wchar_t)(c + 32);
    return s;
}

inline std::wstring ascii_to_wide(const std::string& s) {
    std::wstring w;
    w.reserve(s.size());
    for (unsigned char c : s) w.push_back((wchar_t)c);
    return w;
}

inline std::string trim_ascii(std::string s) {
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= 0x20) ++a;
    while (b > a && (unsigned char)s[b - 1] <= 0x20) --b;
    s = s.substr(a, b - a);
    if (s.size() >= 3 && (unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB &&
        (unsigned char)s[2] == 0xBF) s.erase(0, 3);
    return s;
}

inline std::wstring env_var(const wchar_t* name) {
    wchar_t buf[1024];
    DWORD n = GetEnvironmentVariableW(name, buf, 1024);
    return (n > 0 && n < 1024) ? std::wstring(buf, n) : std::wstring();
}

inline bool read_text_file(const std::wstring& path, std::string& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    char buf[512];
    DWORD got = 0;
    BOOL ok = ReadFile(h, buf, (DWORD)sizeof(buf) - 1, &got, nullptr);
    CloseHandle(h);
    if (!ok || got == 0) return false;
    out.assign(buf, got);
    return true;
}

inline std::wstring load_console_token() {
    std::string raw;
    auto try_file = [&](const std::wstring& path) -> std::wstring {
        std::string tmp;
        if (!read_text_file(path, tmp)) return L"";
        std::string t = trim_ascii(tmp);
        if (t.empty()) return L"";
        return ascii_to_wide(t);
    };
    std::wstring f = env_var(L"RYX_TOKEN_FILE");
    if (!f.empty()) { auto t = try_file(f); if (!t.empty()) return t; }
    std::wstring emu_home = env_var(L"ANDROID_EMULATOR_HOME");
    if (!emu_home.empty()) {
        auto t = try_file(emu_home + L"\\.emulator_console_auth_token");
        if (!t.empty()) return t;
    }
    std::wstring profile = env_var(L"USERPROFILE");
    if (!profile.empty()) {
        auto t = try_file(profile + L"\\.emulator_console_auth_token");
        if (!t.empty()) return t;
    }
    std::wstring home = env_var(L"HOME");
    if (!home.empty()) {
        auto t = try_file(home + L"\\.emulator_console_auth_token");
        if (!t.empty()) return t;
    }
    (void)raw;
    return L"";
}

class WsaGuard {
public:
    WsaGuard() {
        WSADATA d{};
        ok_ = (WSAStartup(MAKEWORD(2, 2), &d) == 0);
    }
    ~WsaGuard() { if (ok_) WSACleanup(); }
    WsaGuard(const WsaGuard&) = delete;
    WsaGuard& operator=(const WsaGuard&) = delete;
    bool ok() const { return ok_; }
private:
    bool ok_ = false;
};

class Rng {
public:
    explicit Rng(uint64_t seed = 0) {
        if (seed == 0) {
            LARGE_INTEGER q; QueryPerformanceCounter(&q);
            seed = (uint64_t)q.QuadPart;
            seed ^= ((uint64_t)GetCurrentProcessId() << 32) ^ (uint64_t)(uintptr_t)this;
            FILETIME ft; GetSystemTimeAsFileTime(&ft);
            seed ^= ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
        }
        s_ = seed ? seed : 0x9E3779B97F4A7C15ull;
        for (int i = 0; i < 4; ++i) next();
    }
    uint64_t next() {
        s_ ^= s_ << 13; s_ ^= s_ >> 7; s_ ^= s_ << 17;
        return s_;
    }
    double unit() { return (double)(next() >> 11) * (1.0 / 9007199254740992.0); }
    double sym() { return unit() * 2.0 - 1.0; }
    double range(double a, double b) { return a + (b - a) * unit(); }
    int irange(int a, int b) { return a + (int)(next() % (uint64_t)(b - a + 1)); }
    double noise() { return (sym() + sym() + sym() + sym()) * 0.5; }
private:
    uint64_t s_;
};

// Raw Linux evdev codes (linux/input-event-codes.h).
constexpr int kEvSyn = 0;
constexpr int kEvKey = 1;
constexpr int kEvAbs = 3;
constexpr int kSynReport = 0;
constexpr int kBtnTouch = 0x14a;        // 330
constexpr int kAbsMtSlot = 0x2f;        // 47
constexpr int kAbsMtTouchMajor = 0x30;  // 48
constexpr int kAbsMtPositionX = 0x35;   // 53
constexpr int kAbsMtPositionY = 0x36;   // 54
constexpr int kAbsMtPressure = 0x3a;    // 58
constexpr int kAbsMtTrackingId = 0x39;  // 57

struct Ev {
    int type;
    int code;
    int value;
};

inline const char* ev_type_alias(int type) {
    if (type == kEvAbs) return "EV_ABS";
    if (type == kEvKey) return "EV_KEY";
    return "EV_SYN";
}

inline std::string ev_code_alias(const Ev& e) {
    if (e.type == kEvAbs) {
        switch (e.code) {
            case kAbsMtSlot: return "ABS_MT_SLOT";
            case kAbsMtTouchMajor: return "ABS_MT_TOUCH_MAJOR";
            case kAbsMtPositionX: return "ABS_MT_POSITION_X";
            case kAbsMtPositionY: return "ABS_MT_POSITION_Y";
            case kAbsMtPressure: return "ABS_MT_PRESSURE";
            case kAbsMtTrackingId: return "ABS_MT_TRACKING_ID";
            default: return std::to_string(e.code);
        }
    }
    if (e.type == kEvKey) {
        if (e.code == kBtnTouch) return "BTN_TOUCH";
        return std::to_string(e.code);
    }
    return "0";
}

inline std::string format_events(const std::vector<Ev>& evs, bool numeric) {
    std::string out;
    for (size_t i = 0; i < evs.size(); ++i) {
        if (i) out.push_back(' ');
        const Ev& e = evs[i];
        if (numeric) {
            out += std::to_string(e.type);
            out.push_back(':');
            out += std::to_string(e.code);
            out.push_back(':');
            out += std::to_string(e.value);
        } else {
            out += ev_type_alias(e.type);
            out.push_back(':');
            out += ev_code_alias(e);
            out.push_back(':');
            out += std::to_string(e.value);
        }
    }
    return out;
}

inline bool wait_readable(SOCKET s, int timeout_ms) {
    fd_set rd;
    FD_ZERO(&rd);
    FD_SET(s, &rd);
    timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    return select(0, &rd, nullptr, nullptr, &tv) > 0;
}

// One raw connection to an emulator console port.
// read_status returns 1 on an OK line, 0 on a KO line, -1 on transport failure/timeout.
class ConsoleLink {
public:
    ConsoleLink() = default;
    ~ConsoleLink() { close(); }
    ConsoleLink(const ConsoleLink&) = delete;
    ConsoleLink& operator=(const ConsoleLink&) = delete;

    bool open(uint16_t port, std::wstring* err = nullptr, int banner_timeout_ms = 900) {
        close();
        if (!wsa_.ok()) { set_err(err, L"WSAStartup failed"); return false; }
        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET) {
            set_err(err, L"socket(): " + winerr(WSAGetLastError()));
            return false;
        }
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(port);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
            set_err(err, L"connect(127.0.0.1:" + std::to_wstring(port) + L"): " +
                             winerr(WSAGetLastError()));
            closesocket(s);
            return false;
        }
        int one = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));
        sock_ = s;
        port_ = port;
        numeric_ = false;
        authed_ = false;

        std::string banner;
        int rc = read_status(banner, banner_timeout_ms);
        if (rc != 1) {
            set_err(err, L"port " + std::to_wstring(port) +
                             L" did not answer with an Android console banner");
            close();
            return false;
        }
        greeting_ = banner;
        auth_required_ = banner.find("Authentication required") != std::string::npos;
        return true;
    }

    bool authenticate(const std::wstring& token_override, std::wstring* err = nullptr) {
        if (!is_open()) { set_err(err, L"console not connected"); return false; }
        if (!auth_required_) { token_ = token_override; authed_ = true; return true; }
        std::wstring token = token_override;
        if (token.empty()) token = env_var(L"RYX_AUTH");
        if (token.empty()) token = load_console_token();
        if (token.empty()) {
            set_err(err, L"console requires auth, no token found; pass --token/--token-file or set RYX_AUTH");
            return false;
        }
        std::string reply;
        if (!command("auth " + to_ascii(token), reply, err)) {
            if (err) *err = L"console auth failed: " + *err + L" (override with --token / RYX_AUTH)";
            return false;
        }
        token_ = token;
        authed_ = true;
        return true;
    }

    // Re-open the last port and re-authenticate with the token kept from last time.
    bool reopen(std::wstring* err = nullptr) {
        if (port_ == 0) { set_err(err, L"no console port to reopen"); return false; }
        close();
        if (!open(port_, err)) return false;
        return authenticate(token_, err);
    }

    void close() {
        if (sock_ != INVALID_SOCKET) {
            shutdown(sock_, SD_BOTH);
            closesocket(sock_);
            sock_ = INVALID_SOCKET;
        }
    }

    bool is_open() const { return sock_ != INVALID_SOCKET; }
    uint16_t port() const { return port_; }
    bool auth_required() const { return auth_required_; }
    bool numeric_mode() const { return numeric_; }
    const std::string& greeting() const { return greeting_; }

    bool event_send(const std::vector<Ev>& evs, std::wstring* err = nullptr) {
        std::string reply;
        std::string cmd = "event send " + format_events(evs, numeric_);
        if (command(cmd, reply, err)) return true;
        if (!is_open()) return false;  // transport failure, not a syntax KO
        if (!numeric_) {
            // Older console forks may not know an alias: retry the same frame in raw numbers.
            std::wstring e2;
            if (command("event send " + format_events(evs, true), reply, &e2)) {
                numeric_ = true;
                return true;
            }
            if (err) *err = e2;
        }
        return false;
    }

private:
    static std::string to_ascii(const std::wstring& w) {
        std::string s;
        s.reserve(w.size());
        for (wchar_t c : w) if (c < 128) s.push_back((char)c);
        return s;
    }

    bool send_all(const std::string& data) {
        size_t off = 0;
        while (off < data.size()) {
            int n = send(sock_, data.data() + off, (int)(data.size() - off), 0);
            if (n <= 0) return false;
            off += (size_t)n;
        }
        return true;
    }

    int read_status(std::string& out, int timeout_ms) {
        out.clear();
        auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
        std::string buf;
        for (;;) {
            size_t pos = 0;
            for (;;) {
                size_t nl = out.find('\n', pos);
                if (nl == std::string::npos) break;
                std::string line = out.substr(pos, nl - pos);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line == "OK") return 1;
                if (line.rfind("KO", 0) == 0) return 0;
                pos = nl + 1;
            }
            auto left = deadline - Clock::now();
            if (left <= std::chrono::milliseconds(0)) return -1;
            int wait_ms = (int)std::chrono::duration_cast<std::chrono::milliseconds>(left).count();
            if (wait_ms > 250) wait_ms = 250;
            if (wait_ms < 1) wait_ms = 1;
            if (!wait_readable(sock_, wait_ms)) continue;
            char tmp[2048];
            int n = recv(sock_, tmp, (int)sizeof(tmp), 0);
            if (n <= 0) return -1;
            out.append(tmp, n);
            if (out.size() > 65536) return -1;
        }
    }

    bool command(const std::string& cmd, std::string& reply, std::wstring* err, int timeout_ms = 1500) {
        if (!is_open()) { set_err(err, L"console not connected"); return false; }
        if (!send_all(cmd + "\r\n")) {
            set_err(err, L"console send failed");
            close();
            return false;
        }
        int rc = read_status(reply, timeout_ms);
        if (rc == 1) return true;
        if (rc == 0) {
            set_err(err, L"console replied: " + ascii_to_wide(trim_ascii(reply)));
            return false;
        }
        set_err(err, L"console connection lost");
        close();
        return false;
    }

    WsaGuard wsa_;
    SOCKET sock_ = INVALID_SOCKET;
    uint16_t port_ = 0;
    bool auth_required_ = false;
    bool authed_ = false;
    bool numeric_ = false;
    std::wstring token_;
    std::string greeting_;
};

}  // namespace ryx
