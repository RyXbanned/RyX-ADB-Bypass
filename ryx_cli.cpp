// ryx_cli.cpp — command-line front end for RyX (C++17, Windows 11).
// Three channels, opt-in:
//   window  : humanized host mouse/keyboard into an emulator window (BlueStacks/MSI App Player/LDPlayer/Nox/MEmu)
//   console : raw evdev multitouch over an emulator's classic Android console (GameLoop/stock QEMU)
//   bridge  : direct ADB wire protocol to the emulator's own loopback bridge (5555) — shell, push, pull, screencap,
//             no adb.exe, no adb server, no adbkey, no child process
// Build: cl /nologo /std:c++17 /O2 /EHsc /MT /W4 ryx_cli.cpp /Fe:RyX.exe ws2_32.lib winmm.lib iphlpapi.lib shell32.lib
//        g++ -std=c++17 -O2 -Wall -Wextra -static -s -o RyX.exe ryx_cli.cpp -lws2_32 -lwinmm -liphlpapi -lshell32
#define WIN32_LEAN_AND_MEAN
#include "ryx.hpp"
#include "ryx_window.hpp"
#include "ryx_adb.hpp"

#include <shellapi.h>
#include <iostream>
#include <sstream>
#include <string>
#include <type_traits>
#include <vector>

#ifdef _MSC_VER
#pragma comment(lib, "shell32.lib")
#endif

namespace {

using namespace ryx;

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return ascii_to_wide(s);
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}

struct Options {
    bool list = false;
    bool check = false;
    bool stdin_mode = false;
    bool deep = false;
    bool no_human = false;
    bool no_pressure = false;
    bool help = false;
    bool focus_only = false;
    bool has_tap = false;
    bool has_swipe = false;
    bool has_click = false;
    bool has_key = false;
    bool has_rel = false;
    double tap_x = 0, tap_y = 0;
    int hold_ms = 55;
    double sx0 = 0, sy0 = 0, sx1 = 0, sy1 = 0;
    int dur_ms = 0;
    double curve = 0.0, tremor = 1.0;
    int port = 0;
    DWORD pid = 0;
    std::wstring token;
    std::wstring token_file;
    int display_w = 0, display_h = 0;
    int axis_x = 0, axis_y = 0;
    int rotation = 0;
    std::wstring backend = L"auto";
    DWORD win_pid = 0;
    std::wstring win_title;
    int key_vk = 0;
    double rel_dx = 0, rel_dy = 0;
    bool has_viewport = false;
    int vp_x = 0, vp_y = 0, vp_w = 0, vp_h = 0;
    // Guest bridge (direct ADB wire protocol to the emulator's loopback bridge).
    bool adb_check = false;
    bool has_shell = false;
    std::wstring shell_cmd;
    bool has_push = false;
    std::wstring push_local, push_remote;
    int push_mode = 0644;
    bool has_pull = false;
    std::wstring pull_remote, pull_local;
    bool has_screencap = false;
    std::wstring screencap_path;
    bool adb_stdin = false;
    int adb_port = 5555;
};

void print_usage() {
    std::wcout <<
        L"RyX - emulator input (window/console) + direct ADB bridge\n"
        L"\n"
        L"Usage:\n"
        L"  RyX --list [--deep]\n"
        L"  RyX --check [selector] [geometry]\n"
        L"  RyX --tap X Y [--hold MS] [selector] [geometry]\n"
        L"  RyX --swipe X0 Y0 X1 Y1 [--ms MS] [--curve C] [--tremor K] [selector] [geometry]\n"
        L"  RyX --key VK [--hold MS] [selector]      (window backend)\n"
        L"  RyX --click [--hold MS] [selector]       (window backend, click without moving)\n"
        L"  RyX --rel DX DY [--ms MS] [selector]     (window backend, pointer-locked aim)\n"
        L"  RyX --focus [selector]                   (window backend, bring emulator to front)\n"
        L"  RyX --stdin [selector] [geometry] [--no-human] [--no-pressure]\n"
        L"\n"
        L"Guest bridge (direct ADB wire protocol to the emulator's own loopback bridge; no adb.exe, no 5037, no adbkey):\n"
        L"  RyX --adb-check [--adb-port N]             connect, handshake, run `id`\n"
        L"  RyX --shell \"CMD\" [--adb-port N]           run a guest shell command; stdout/stderr/exit code\n"
        L"  RyX --push LOCAL REMOTE [--mode OCT]       upload a file (default mode 0644)\n"
        L"  RyX --pull REMOTE LOCAL                    download a file\n"
        L"  RyX --screencap PATH|-                     capture the guest framebuffer (PNG; - = stdout)\n"
        L"  RyX --adb-stdin [--adb-port N]             script: shell CMD | push L R [mode] | pull R L | screencap P | quit\n"
        L"\n"
        L"Backend:\n"
        L"  --backend auto|console|window   auto: console if an emulator console is found, else window\n"
        L"  --win-pid N                     drive this process's window\n"
        L"  --win-title TEXT                drive the window whose title contains TEXT\n"
        L"  --deep                          probe every loopback TCP listener for a console\n"
        L"\n"
        L"Selector (console):\n"
        L"  --port N            console port (default: auto-discover)\n"
        L"  --pid N             emulator process id\n"
        L"  --token T           console auth token (or env RYX_AUTH)\n"
        L"  --token-file PATH   file holding the token (default: ~/.emulator_console_auth_token)\n"
        L"\n"
        L"Geometry:\n"
        L"  --display WxH       coordinate space of X/Y (console: default window client; window: default client)\n"
        L"  --axis-max X:Y      console raw touchscreen axis maximums (default: display size - 1)\n"
        L"  --rot DEG           console display rotation vs raw axes: 0, 90, 180, 270 (default 0)\n"
        L"  --viewport X:Y:W:H  window backend: sub-rectangle of the client that shows the guest screen\n"
        L"\n"
        L"Engine:\n"
        L"  --no-human          deterministic motion, zero jitter\n"
        L"  --no-pressure       console: omit ABS_MT_PRESSURE / ABS_MT_TOUCH_MAJOR events\n"
        L"\n"
        L"stdin protocol (one command per line, no replies on success):\n"
        L"  tap x y [hold_ms]\n"
        L"  swipe x0 y0 x1 y1 [dur_ms [curve [tremor]]]\n"
        L"  glide slot x y [dur_ms [curve [tremor]]]\n"
        L"  down slot x y        move slot x y        up slot        allup\n"
        L"  key vk [hold_ms]     click [hold_ms]        rel dx dy [dur_ms]   (window backend)\n"
        L"  sleep ms             quit\n"
        L"\n"
        L"Examples:\n"
        L"  RyX --list --deep\n"
        L"  RyX --check --win-title \"MSI App Player\" --display 1280x720\n"
        L"  RyX --tap 640 360 --win-title \"MSI App Player\" --display 1280x720\n"
        L"  RyX --key 32 --hold 80 --win-title \"MSI App Player\"\n"
        L"  RyX --swipe 720 520 940 360 --ms 160 --display 1280x720\n"
        L"  RyX --stdin --display 1600x900\n"
        L"  RyX --adb-check\n"
        L"  RyX --shell \"id; getprop ro.product.model\"\n"
        L"  RyX --push app.bin /data/local/tmp/app.bin --mode 0755\n"
        L"  RyX --screencap shot.png\n";
}

bool parse_int(const std::wstring& s, int& out) {
    wchar_t* end = nullptr;
    long v = wcstol(s.c_str(), &end, 0);
    if (end == s.c_str() || *end != 0) return false;
    out = (int)v;
    return true;
}

bool parse_dword(const std::wstring& s, DWORD& out) {
    wchar_t* end = nullptr;
    unsigned long v = wcstoul(s.c_str(), &end, 0);
    if (end == s.c_str() || *end != 0) return false;
    out = (DWORD)v;
    return true;
}

bool parse_double(const std::wstring& s, double& out) {
    wchar_t* end = nullptr;
    double v = wcstod(s.c_str(), &end);
    if (end == s.c_str() || *end != 0) return false;
    out = v;
    return true;
}

bool parse_pair(const std::wstring& s, int& a, int& b) {
    size_t p = s.find_first_of(L"xX:,");
    if (p == std::wstring::npos) return false;
    return parse_int(s.substr(0, p), a) && parse_int(s.substr(p + 1), b);
}

bool parse_quad(const std::wstring& s, int& a, int& b, int& c, int& d) {
    std::wstring t = s;
    for (auto& ch : t) if (ch == L',' || ch == L':') ch = L'x';
    std::vector<std::wstring> parts;
    size_t pos = 0;
    for (;;) {
        size_t p = t.find(L'x', pos);
        if (p == std::wstring::npos) { parts.push_back(t.substr(pos)); break; }
        parts.push_back(t.substr(pos, p - pos));
        pos = p + 1;
    }
    if (parts.size() != 4) return false;
    return parse_int(parts[0], a) && parse_int(parts[1], b) && parse_int(parts[2], c) && parse_int(parts[3], d);
}

bool parse_args(const std::vector<std::wstring>& args, Options& o, std::wstring& err) {
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        auto next = [&](std::wstring& out) -> bool {
            if (i + 1 >= args.size()) { err = L"missing value after " + a; return false; }
            out = args[++i];
            return true;
        };
        std::wstring v;
        if (a == L"--list") o.list = true;
        else if (a == L"--check") o.check = true;
        else if (a == L"--stdin") o.stdin_mode = true;
        else if (a == L"--deep") o.deep = true;
        else if (a == L"--no-human") o.no_human = true;
        else if (a == L"--no-pressure") o.no_pressure = true;
        else if (a == L"--focus") o.focus_only = true;
        else if (a == L"--help" || a == L"-h" || a == L"/?") o.help = true;
        else if (a == L"--adb-check") o.adb_check = true;
        else if (a == L"--adb-stdin") o.adb_stdin = true;
        else if (a == L"--adb-port") { if (!next(v) || !parse_int(v, o.adb_port) || o.adb_port <= 0 || o.adb_port > 65535) { err = L"bad --adb-port"; return false; } }
        else if (a == L"--shell") { if (!next(o.shell_cmd)) return false; o.has_shell = true; }
        else if (a == L"--push") {
            if (i + 2 >= args.size()) { err = L"--push needs LOCAL REMOTE"; return false; }
            o.push_local = args[i + 1]; o.push_remote = args[i + 2]; i += 2; o.has_push = true;
        }
        else if (a == L"--pull") {
            if (i + 2 >= args.size()) { err = L"--pull needs REMOTE LOCAL"; return false; }
            o.pull_remote = args[i + 1]; o.pull_local = args[i + 2]; i += 2; o.has_pull = true;
        }
        else if (a == L"--mode") {
            std::wstring m;
            if (!next(m)) return false;
            wchar_t* end = nullptr;
            long mv = wcstol(m.c_str(), &end, 8);
            if (end == m.c_str() || *end != 0 || mv < 0 || mv > 07777) { err = L"bad --mode (octal, e.g. 0755)"; return false; }
            o.push_mode = (int)mv;
        }
        else if (a == L"--screencap") { if (!next(o.screencap_path)) return false; o.has_screencap = true; }
        else if (a == L"--port") { if (!next(v) || !parse_int(v, o.port) || o.port <= 0 || o.port > 65535) { err = L"bad --port"; return false; } }
        else if (a == L"--pid") { if (!next(v) || !parse_dword(v, o.pid)) { err = L"bad --pid"; return false; } }
        else if (a == L"--win-pid") { if (!next(v) || !parse_dword(v, o.win_pid)) { err = L"bad --win-pid"; return false; } }
        else if (a == L"--win-title") { if (!next(o.win_title)) return false; }
        else if (a == L"--backend") {
            if (!next(v) || (v != L"auto" && v != L"console" && v != L"window")) { err = L"bad --backend (auto|console|window)"; return false; }
            o.backend = v;
        }
        else if (a == L"--hold") { if (!next(v) || !parse_int(v, o.hold_ms)) { err = L"bad --hold"; return false; } }
        else if (a == L"--ms") { if (!next(v) || !parse_int(v, o.dur_ms)) { err = L"bad --ms"; return false; } }
        else if (a == L"--curve") { if (!next(v) || !parse_double(v, o.curve)) { err = L"bad --curve"; return false; } }
        else if (a == L"--tremor") { if (!next(v) || !parse_double(v, o.tremor)) { err = L"bad --tremor"; return false; } }
        else if (a == L"--token") { if (!next(o.token)) return false; }
        else if (a == L"--token-file") { if (!next(o.token_file)) return false; }
        else if (a == L"--display") { if (!next(v) || !parse_pair(v, o.display_w, o.display_h)) { err = L"bad --display (want WxH)"; return false; } }
        else if (a == L"--axis-max") { if (!next(v) || !parse_pair(v, o.axis_x, o.axis_y)) { err = L"bad --axis-max (want X:Y)"; return false; } }
        else if (a == L"--viewport") {
            if (!next(v) || !parse_quad(v, o.vp_x, o.vp_y, o.vp_w, o.vp_h) || o.vp_w <= 0 || o.vp_h <= 0) {
                err = L"bad --viewport (want X:Y:W:H)"; return false;
            }
            o.has_viewport = true;
        }
        else if (a == L"--rot") {
            if (!next(v) || !parse_int(v, o.rotation) ||
                (o.rotation != 0 && o.rotation != 90 && o.rotation != 180 && o.rotation != 270)) {
                err = L"bad --rot (want 0, 90, 180 or 270)"; return false;
            }
        }
        else if (a == L"--tap") {
            if (i + 2 >= args.size()) { err = L"--tap needs X Y"; return false; }
            if (!parse_double(args[i + 1], o.tap_x) || !parse_double(args[i + 2], o.tap_y)) { err = L"bad --tap values"; return false; }
            i += 2; o.has_tap = true;
        }
        else if (a == L"--click") o.has_click = true;
        else if (a == L"--swipe") {
            if (i + 4 >= args.size()) { err = L"--swipe needs X0 Y0 X1 Y1"; return false; }
            if (!parse_double(args[i + 1], o.sx0) || !parse_double(args[i + 2], o.sy0) ||
                !parse_double(args[i + 3], o.sx1) || !parse_double(args[i + 4], o.sy1)) {
                err = L"bad --swipe values"; return false;
            }
            i += 4; o.has_swipe = true;
        }
        else if (a == L"--key") {
            if (i + 1 >= args.size() || !parse_int(args[i + 1], o.key_vk)) { err = L"--key needs a virtual-key code (e.g. 32 space, 87 W)"; return false; }
            i += 1; o.has_key = true;
        }
        else if (a == L"--rel") {
            if (i + 2 >= args.size()) { err = L"--rel needs DX DY"; return false; }
            if (!parse_double(args[i + 1], o.rel_dx) || !parse_double(args[i + 2], o.rel_dy)) { err = L"bad --rel values"; return false; }
            i += 2; o.has_rel = true;
        }
        else { err = L"unknown argument: " + a; return false; }
    }
    if (!o.token_file.empty()) {
        std::string raw;
        if (read_text_file(o.token_file, raw)) {
            o.token = ascii_to_wide(trim_ascii(raw));
        } else if (o.token.empty()) {
            err = L"cannot read --token-file " + o.token_file;
            return false;
        }
    }
    return true;
}

void print_instance(const Instance& in) {
    std::wcout << L"console 127.0.0.1:" << in.port
               << L"  pid " << in.pid
               << L"  auth=" << (in.auth_required ? L"yes" : L"no")
               << L"  window=" << in.window_w << L"x" << in.window_h
               << L"@(" << in.window_x << L"," << in.window_y << L")";
    if (!in.image.empty()) std::wcout << L"  image=" << in.image;
    std::wcout << L"\n";
}

void print_window(const WindowTarget& wt) {
    std::wcout << L"window \"" << wt.title << L"\"  pid " << wt.pid
               << L"  client=" << wt.client_w << L"x" << wt.client_h
               << L"@(" << wt.client_x << L"," << wt.client_y << L")";
    if (!wt.exe.empty()) std::wcout << L"  exe=" << wt.exe;
    std::wcout << L"\n";
}

template <typename Engine>
int run_stdin(Engine& eng, ryx::ConsoleLink* link, const Options& o) {
    std::string line;
    bool failed = false;
    std::wstring err;
    while (std::getline(std::cin, line)) {
        std::istringstream iss(line);
        std::string cmd;
        if (!(iss >> cmd)) continue;
        bool ok = true;
        err.clear();
        if (cmd == "tap") {
            double x = 0, y = 0; int hold = o.hold_ms;
            if (!(iss >> x >> y)) { err = L"tap x y [hold_ms]"; ok = false; }
            else { if (iss >> hold) {} ok = eng.tap(x, y, hold, &err); }
        } else if (cmd == "swipe") {
            double x0 = 0, y0 = 0, x1 = 0, y1 = 0, curve = 0.0, tremor = 1.0; int ms = 0;
            if (!(iss >> x0 >> y0 >> x1 >> y1)) { err = L"swipe x0 y0 x1 y1 [ms [curve [tremor]]]"; ok = false; }
            else {
                if (iss >> ms) { if (iss >> curve) { if (iss >> tremor) {} } }
                ok = eng.swipe(x0, y0, x1, y1, ms, curve, tremor, &err);
            }
        } else if (cmd == "glide") {
            int slot = 0, ms = 0; double x = 0, y = 0, curve = 0.0, tremor = 1.0;
            if (!(iss >> slot >> x >> y)) { err = L"glide slot x y [ms [curve [tremor]]]"; ok = false; }
            else {
                if (iss >> ms) { if (iss >> curve) { if (iss >> tremor) {} } }
                ok = eng.glide(slot, x, y, ms, curve, tremor, &err);
            }
        } else if (cmd == "down") {
            int slot = 0; double x = 0, y = 0;
            if (!(iss >> slot >> x >> y)) { err = L"down slot x y"; ok = false; }
            else ok = eng.down(slot, x, y, &err);
        } else if (cmd == "move") {
            int slot = 0; double x = 0, y = 0;
            if (!(iss >> slot >> x >> y)) { err = L"move slot x y"; ok = false; }
            else ok = eng.move(slot, x, y, &err);
        } else if (cmd == "up") {
            int slot = 0;
            if (!(iss >> slot)) { err = L"up slot"; ok = false; }
            else ok = eng.up(slot, &err);
        } else if (cmd == "allup") {
            ok = eng.release_all(&err);
        } else if (cmd == "sleep") {
            int ms = 0;
            if (!(iss >> ms) || ms < 0 || ms > 600000) { err = L"sleep ms"; ok = false; }
            else ryx::sleep_ms(ms);
        } else if (cmd == "click") {
            if constexpr (std::is_same_v<Engine, ryx::WinInput>) {
                int hold = o.hold_ms;
                if (iss >> hold) {}
                ok = eng.click(hold, &err);
            } else {
                err = L"command not supported by console backend";
                ok = false;
            }
        } else if (cmd == "key" || cmd == "rel") {
            if constexpr (std::is_same_v<Engine, ryx::WinInput>) {
                if (cmd == "key") {
                    int vk = 0, hold = o.hold_ms;
                    if (!(iss >> vk)) { err = L"key vk [hold_ms]"; ok = false; }
                    else { if (iss >> hold) {} ok = eng.key(vk, hold, &err); }
                } else {
                    int dx = 0, dy = 0, ms = 0;
                    if (!(iss >> dx >> dy)) { err = L"rel dx dy [ms]"; ok = false; }
                    else { if (iss >> ms) {} ok = eng.move_rel(dx, dy, ms, &err); }
                }
            } else {
                err = L"command not supported by console backend";
                ok = false;
            }
        } else if (cmd == "quit") {
            break;
        } else {
            err = L"unknown command";
            ok = false;
        }
        if (!ok) {
            std::wcerr << L"RyX: " << err << L"\n";
            failed = true;
            break;
        }
    }
    std::wstring e2;
    if (link && link->is_open()) eng.release_all(&e2);
    else eng.release_all(&e2);
    return failed ? 4 : 0;
}

int run_window_backend(const Options& o, const WindowTarget& wt) {
    std::wstring err;
    double cw = 0, ch = 0;
    if (o.display_w > 0 && o.display_h > 0) { cw = o.display_w; ch = o.display_h; }
    WinInput win(wt, cw, ch);
    win.set_human(!o.no_human);
    int vpx = o.vp_x, vpy = o.vp_y, vpw = o.vp_w, vph = o.vp_h;
    bool auto_vp = false;
    if (o.has_viewport) {
        win.set_viewport(vpx, vpy, vpw, vph);
    } else {
        // BlueStacks / MSI App Player 5 frame inside the window client: 33 px top title bar,
        // 33 px right sidebar, 1 px left/bottom border; the guest screen is letterboxed 16:9
        // inside what remains.
        std::wstring le = to_lower(wt.exe), lt = to_lower(wt.title);
        bool bs = le.find(L"hd-player") != std::wstring::npos ||
                  lt.find(L"msi app player") != std::wstring::npos ||
                  lt.find(L"bluestacks") != std::wstring::npos;
        if (bs && wt.client_w >= 200 && wt.client_h >= 200) {
            const int left = 1, top = 33, right = 33, bottom = 1;
            int aw = wt.client_w - left - right, ah = wt.client_h - top - bottom;
            double dw = (cw > 0 ? cw : wt.client_w), dh = (ch > 0 ? ch : wt.client_h);
            double aspect = dw / dh;
            int fw = aw, fh = (int)std::lround(aw / aspect);
            if (fh > ah) { fh = ah; fw = (int)std::lround(ah * aspect); }
            vpx = left + (aw - fw) / 2;
            vpy = top + (ah - fh) / 2;
            vpw = fw;
            vph = fh;
            auto_vp = true;
            win.set_viewport(vpx, vpy, vpw, vph);
        }
    }
    if (o.check) {
        std::wcout << L"window \"" << wt.title << L"\" pid " << wt.pid
                   << L" client " << wt.client_w << L"x" << wt.client_h
                   << L"@(" << wt.client_x << L"," << wt.client_y << L")"
                   << L"; coords " << (o.display_w > 0 ? o.display_w : wt.client_w)
                   << L"x" << (o.display_h > 0 ? o.display_h : wt.client_h)
                   << L"; viewport " << (o.has_viewport || auto_vp
                                         ? (std::to_wstring(vpx) + L":" + std::to_wstring(vpy) + L":" +
                                            std::to_wstring(vpw) + L":" + std::to_wstring(vph) +
                                            (auto_vp ? L" (auto)" : L" (explicit)"))
                                         : L"full-client")
                   << L"; foreground=" << (win.is_foreground() ? L"yes" : L"no")
                   << L"; self-elevated=" << (self_is_elevated() ? L"yes" : L"no")
                   << L"\n";
        return 0;
    }
    if (!win.preflight(&err)) {
        std::wcerr << L"RyX: " << err << L"\n";
        return 3;
    }
    if (o.focus_only) {
        if (!win.focus(&err)) {
            std::wcerr << L"RyX: " << err << L"\n";
            return 4;
        }
        std::wcout << L"focused \"" << wt.title << L"\" pid " << wt.pid << L"\n";
        return 0;
    }
    if (o.has_tap) {
        if (!win.tap(o.tap_x, o.tap_y, o.hold_ms, &err)) {
            std::wcerr << L"RyX: " << err << L"\n";
            return 4;
        }
        return 0;
    }
    if (o.has_swipe) {
        if (!win.swipe(o.sx0, o.sy0, o.sx1, o.sy1, o.dur_ms, o.curve, o.tremor, &err)) {
            std::wcerr << L"RyX: " << err << L"\n";
            return 4;
        }
        return 0;
    }
    if (o.has_click) {
        if (!win.click(o.hold_ms, &err)) {
            std::wcerr << L"RyX: " << err << L"\n";
            return 4;
        }
        return 0;
    }
    if (o.has_key) {
        if (!win.key(o.key_vk, o.hold_ms, &err)) {
            std::wcerr << L"RyX: " << err << L"\n";
            return 4;
        }
        return 0;
    }
    if (o.has_rel) {
        if (!win.move_rel((int)std::lround(o.rel_dx), (int)std::lround(o.rel_dy), o.dur_ms, &err)) {
            std::wcerr << L"RyX: " << err << L"\n";
            return 4;
        }
        return 0;
    }
    return run_stdin(win, nullptr, o);
}

std::vector<std::string> split_tokens(const std::string& s) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r')) ++i;
        if (i >= s.size()) break;
        std::string tok;
        if (s[i] == '"' || s[i] == '\'') {
            char q = s[i++];
            while (i < s.size() && s[i] != q) tok.push_back(s[i++]);
            if (i < s.size()) ++i;
        } else {
            while (i < s.size() && s[i] != ' ' && s[i] != '\t' && s[i] != '\r') tok.push_back(s[i++]);
        }
        out.push_back(tok);
    }
    return out;
}

void emit_shell_result(const ShellResult& r) {
    if (!r.out.empty()) std::cout.write(r.out.data(), (std::streamsize)r.out.size());
    if (!r.err.empty()) std::cerr.write(r.err.data(), (std::streamsize)r.err.size());
    std::cout.flush();
    std::cerr.flush();
}

int run_adb(const Options& o) {
    GuestBridge br((uint16_t)o.adb_port);
    std::wstring err;
    auto fail = [&](const std::wstring& e) {
        std::wcerr << L"RyX: " << e << L"\n";
    };

    if (o.adb_check) {
        std::string id;
        if (!br.probe(id, &err)) { fail(err); return 3; }
        std::wcout << L"bridge 127.0.0.1:" << o.adb_port << L" ready"
                   << L"; max-packet=" << br.device_max()
                   << L"; uid=" << ascii_to_wide(trim_ascii(id)) << L"\n";
        return 0;
    }
    if (o.has_shell) {
        ShellResult r;
        if (!br.shell(wide_to_utf8(o.shell_cmd), r, 120000, &err)) { fail(err); return 3; }
        emit_shell_result(r);
        return r.exit_code & 0xff;
    }
    if (o.has_push) {
        if (!br.push(o.push_local, o.push_remote, o.push_mode, &err)) { fail(err); return 3; }
        std::wcout << L"pushed " << o.push_local << L" -> " << o.push_remote << L"\n";
        return 0;
    }
    if (o.has_pull) {
        if (!br.pull(o.pull_remote, o.pull_local, &err)) { fail(err); return 3; }
        std::wcout << L"pulled " << o.pull_remote << L" -> " << o.pull_local << L"\n";
        return 0;
    }
    if (o.has_screencap) {
        std::string png;
        if (!br.screencap(png, 30000, &err)) { fail(err); return 3; }
        if (o.screencap_path == L"-") {
            std::cout.write(png.data(), (std::streamsize)png.size());
            std::cout.flush();
        } else if (!GuestBridge::write_local(o.screencap_path, png)) {
            fail(L"cannot write " + o.screencap_path);
            return 5;
        } else {
            std::wcout << L"screencap " << png.size() << L" bytes -> " << o.screencap_path << L"\n";
        }
        return 0;
    }

    // --adb-stdin script: shell CMD | push LOCAL REMOTE [octal-mode] | pull REMOTE LOCAL | screencap PATH|- | quit
    std::string line;
    while (std::getline(std::cin, line)) {
        size_t a = line.find_first_not_of(" \t\r");
        if (a == std::string::npos) continue;
        line.erase(0, a);
        if (line == "quit") break;
        if (line.rfind("shell ", 0) == 0) {
            ShellResult r;
            if (!br.shell(line.substr(6), r, 120000, &err)) { fail(err); return 3; }
            emit_shell_result(r);
            continue;
        }
        std::vector<std::string> t = split_tokens(line);
        if (t.empty()) continue;
        if (t[0] == "push" && (t.size() == 3 || t.size() == 4)) {
            int mode = 0644;
            if (t.size() == 4) {
                char* end = nullptr;
                long mv = std::strtol(t[3].c_str(), &end, 8);
                if (end == t[3].c_str() || *end != 0 || mv < 0 || mv > 07777) { fail(L"push: bad octal mode"); return 64; }
                mode = (int)mv;
            }
            if (!br.push(utf8_to_wide(t[1]), utf8_to_wide(t[2]), mode, &err)) { fail(err); return 3; }
            continue;
        }
        if (t[0] == "pull" && t.size() == 3) {
            if (!br.pull(utf8_to_wide(t[1]), utf8_to_wide(t[2]), &err)) { fail(err); return 3; }
            continue;
        }
        if (t[0] == "screencap" && t.size() == 2) {
            std::string png;
            if (!br.screencap(png, 30000, &err)) { fail(err); return 3; }
            if (t[1] == "-") {
                std::cout.write(png.data(), (std::streamsize)png.size());
                std::cout.flush();
            } else if (!GuestBridge::write_local(utf8_to_wide(t[1]), png)) {
                fail(L"screencap: cannot write " + utf8_to_wide(t[1]));
                return 5;
            }
            continue;
        }
        fail(L"bad bridge script line: " + ascii_to_wide(line));
        return 64;
    }
    return 0;
}

int run_cli(int argc, wchar_t** argv) {
    Options o;
    std::wstring err;
    std::vector<std::wstring> args;
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
    if (!parse_args(args, o, err)) {
        std::wcerr << L"RyX: " << err << L"\nTry: RyX --help\n";
        return 64;
    }
    if (o.help) { print_usage(); return 0; }
    const bool has_adb = o.adb_check || o.has_shell || o.has_push || o.has_pull || o.has_screencap || o.adb_stdin;
    const bool has_mode = o.list || o.check || o.has_tap || o.has_swipe || o.has_click ||
                          o.has_key || o.has_rel || o.focus_only || o.stdin_mode || has_adb;
    if (!has_mode) { print_usage(); return 64; }
    if (has_adb) return run_adb(o);

    WinSearch ws;
    ws.pid = o.win_pid ? o.win_pid : (o.backend == L"window" ? o.pid : 0);
    ws.title_sub = o.win_title;
    const bool window_filter = ws.pid || !ws.title_sub.empty();

    std::vector<Instance> consoles;
    std::vector<WindowTarget> windows;
    // Window selector or explicit window backend: never run console discovery in a normal command;
    // its loopback banner probes are the only sockets this tool can open and the window path needs none.
    const bool console_wanted = (o.backend != L"window") &&
                                (o.backend == L"console" || o.list || !window_filter);
    if (console_wanted) consoles = find_instances(o.deep);
    if (o.backend != L"console" && (o.list || o.backend == L"window" || window_filter || consoles.empty())) {
        WindowTarget wt;
        std::wstring werr;
        if (find_app_window(ws, wt, &werr)) windows.push_back(wt);
    }

    if (o.list) {
        bool any = false;
        for (const auto& in : consoles) {
            if (o.pid && in.pid != o.pid) continue;
            print_instance(in);
            any = true;
        }
        for (const auto& wt : windows) {
            print_window(wt);
            any = true;
        }
        if (!any) {
            std::wcerr << L"RyX: no emulator console or emulator window found on this machine\n";
            return 2;
        }
        return 0;
    }

    // Choose backend: explicit, or console when a console was discovered, else window.
    bool use_window = (o.backend == L"window");
    if (o.backend == L"auto") {
        if (window_filter) use_window = true;
        else if (!consoles.empty()) use_window = false;
        else use_window = true;
    }

    if (use_window) {
        if (windows.empty()) {
            if (!find_app_window(ws, windows.emplace_back(), &err) || !windows.back().hwnd) {
                std::wcerr << L"RyX: " << err << L"\n";
                return 2;
            }
        }
        return run_window_backend(o, windows.front());
    }

    if (o.has_key || o.has_rel || o.has_click) {
        std::wcerr << L"RyX: --key / --rel / --click need the window backend (use --backend window)\n";
        return 64;
    }

    Instance inst;
    if (o.port > 0) {
        inst.port = (uint16_t)o.port;
        inst.pid = o.pid;
        for (const auto& in : consoles) {
            if (in.port == o.port) {
                inst.window_x = in.window_x; inst.window_y = in.window_y;
                inst.window_w = in.window_w; inst.window_h = in.window_h;
                inst.auth_required = in.auth_required;
                if (!inst.pid) inst.pid = in.pid;
                break;
            }
        }
    } else {
        bool picked = false;
        for (const auto& in : consoles) {
            if (o.pid && in.pid != o.pid) continue;
            inst = in;
            picked = true;
            break;
        }
        if (!picked) {
            std::wcerr << L"RyX: no Android emulator console found; start the emulator or use --backend window\n";
            return 2;
        }
    }

    ConsoleLink link;
    if (!link.open(inst.port, &err)) {
        std::wcerr << L"RyX: " << err << L"\n";
        return 3;
    }
    if (!link.authenticate(o.token, &err)) {
        std::wcerr << L"RyX: " << err << L"\n";
        return 3;
    }

    Geometry geo;
    geo.display_w = o.display_w;
    geo.display_h = o.display_h;
    if (geo.display_w <= 0 || geo.display_h <= 0) {
        if (inst.window_w > 0 && inst.window_h > 0) {
            geo.display_w = inst.window_w;
            geo.display_h = inst.window_h;
        } else {
            geo.display_w = 1280;
            geo.display_h = 720;
        }
    }
    geo.axis_x_max = o.axis_x;
    geo.axis_y_max = o.axis_y;
    geo.rotation = o.rotation;
    geo.resolve();

    TouchEngine touch(&link, geo);
    touch.set_human(!o.no_human);
    touch.set_emit_pressure(!o.no_pressure);

    if (o.check) {
        std::wcout << L"console 127.0.0.1:" << inst.port << L" ready"
                   << L"; display " << geo.display_w << L"x" << geo.display_h
                   << L"; axis-max " << geo.axis_x_max << L":" << geo.axis_y_max
                   << L"; rot " << geo.rotation
                   << L"; auth=" << (link.auth_required() ? L"ok" : L"not-required") << L"\n";
        return 0;
    }
    if (o.focus_only) {
        std::wcerr << L"RyX: --focus only applies to the window backend\n";
        return 64;
    }
    if (o.has_tap) {
        if (!touch.tap(o.tap_x, o.tap_y, o.hold_ms, &err)) {
            std::wcerr << L"RyX: " << err << L"\n";
            return 4;
        }
        return 0;
    }
    if (o.has_swipe) {
        if (!touch.swipe(o.sx0, o.sy0, o.sx1, o.sy1, o.dur_ms, o.curve, o.tremor, &err)) {
            std::wcerr << L"RyX: " << err << L"\n";
            return 4;
        }
        return 0;
    }
    return run_stdin(touch, &link, o);
}

}  // namespace

int main() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 1;
    int rc = run_cli(argc, argv);
    LocalFree(argv);
    return rc;
}
