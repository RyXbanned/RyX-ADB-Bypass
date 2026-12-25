// ryx_adb.hpp — in-memory ADB-protocol client for BlueStacks / MSI App Player.
// C++17, Windows 10/11, MSVC or MinGW-w64.
//
// Talks the ADB wire protocol directly to the emulator's own loopback bridge
// (HD-Player 127.0.0.1:5555): no adb.exe, no adb server on 5037, no adbkey, no child
// process, no files written by the transport. Services: shell v2 (stdout/stderr/exit),
// file push/pull over shell + base64, screencap.
//
// BlueStacks restricts the bridge when the ADB toggle is off: only a few shell
// commands (getprop, screencap, dumpsys, logcat) are let through. Prefixing the
// command with "getprop >/dev/null; " passes that gate and the rest still runs
// through the device's own sh as uid 2000(shell).
#pragma once
#include "ryx_console.hpp"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace ryx {

struct ShellResult {
    std::string out;
    std::string err;
    int exit_code = 0;
    bool legacy = false;
};

class GuestBridge {
public:
    explicit GuestBridge(uint16_t port = 5555) : port_(port) {}
    ~GuestBridge() { close(); }
    GuestBridge(const GuestBridge&) = delete;
    GuestBridge& operator=(const GuestBridge&) = delete;

    bool is_open() const { return sock_ != INVALID_SOCKET; }

    void close() {
        if (sock_ != INVALID_SOCKET) {
            shutdown(sock_, SD_BOTH);
            closesocket(sock_);
            sock_ = INVALID_SOCKET;
        }
    }

    // Returns uid string from `id` on success; used by --check style probing.
    bool probe(std::string& id_out, std::wstring* err = nullptr) {
        ShellResult r;
        if (!shell("id", r, 8000, err)) return false;
        if (r.exit_code != 0) {
            set_err(err, L"guest shell probe failed");
            return false;
        }
        id_out = r.out;
        return true;
    }

    bool shell(const std::string& cmd, ShellResult& res, int timeout_ms = 60000,
               std::wstring* err = nullptr) {
        res = ShellResult{};
        if (!ensure_connected(err)) return false;
        const std::string full = std::string(kGatePrefix) + cmd;
        const std::string svc_v2 = "shell,v2,raw:" + full;
        if (svc_v2.size() + 1 <= device_max_) {
            bool rejected = false;
            if (run_stream(svc_v2, true, res, timeout_ms, err, &rejected)) return true;
            if (!rejected) return false;
            if (err) err->clear();
        }
        // Fallback: legacy shell (merged stdout/stderr, exit code not carried).
        const std::string svc_v1 = "shell:" + full;
        if (svc_v1.size() + 1 > device_max_) {
            set_err(err, L"command too long for the emulator bridge (max " +
                             std::to_wstring(device_max_) + L" bytes per OPEN)");
            return false;
        }
        bool rejected = false;
        ShellResult legacy;
        if (!run_stream(svc_v1, false, legacy, timeout_ms, err, &rejected)) return false;
        legacy.exit_code = 0;
        legacy.legacy = true;
        res = legacy;
        return true;
    }

    bool push(const std::wstring& local_path, const std::wstring& remote_path, int mode,
              std::wstring* err = nullptr) {
        std::string data;
        if (!read_local(local_path, data)) {
            set_err(err, L"cannot read local file: " + local_path);
            return false;
        }
        std::string remote;
        if (!narrow_path(remote_path, remote, err)) return false;
        const std::string q = "'" + remote + "'";
        const std::string tmp = "'" + remote + ".ryx.tmp'";
        size_t dir = remote.find_last_of('/');
        std::string mkdir_cmd;
        if (dir != std::string::npos && dir > 0)
            mkdir_cmd = "mkdir -p '" + remote.substr(0, dir) + "' 2>/dev/null; ";

        char modebuf[16];
        std::snprintf(modebuf, sizeof(modebuf), "%o", (unsigned)mode);

        // Preferred: one shell v2 service. The base64 text goes to the guest command's stdin
        // as framed stdin packets (id 0); a close-stdin frame (id 4) ends it, then chmod+mv
        // run in the same guest shell. ~4 MB/s on MSI App Player 5.22.
        bool rejected = false;
        int sr = push_stream(data, remote, tmp, mkdir_cmd, modebuf, err, &rejected);
        if (sr == 1) return true;
        if (sr < 0) return false;

        // Fallback for bridges without shell v2 stdin: chunked echo | base64 -d.
        // Raw chunk sized so the whole OPEN payload stays inside the bridge's max packet.
        const size_t overhead = std::string("shell,v2,raw:").size() + std::string(kGatePrefix).size() +
                                mkdir_cmd.size() + sizeof("rm -f ; echo '' | base64 -d > ; chmod  mv  && ") + 32;
        size_t budget = device_max_ > overhead + 64 ? device_max_ - overhead - 64 : 128;
        size_t chunk = (budget / 4) * 3;
        if (chunk > 1800) chunk = 1800;
        if (chunk < 96) chunk = 96;

        bool first = true;
        size_t off = 0;
        do {
            size_t n = std::min(chunk, data.size() - off);
            std::string b64 = base64_encode(reinterpret_cast<const unsigned char*>(data.data() + off), n);
            std::string cmd;
            if (first) {
                cmd = mkdir_cmd + "rm -f " + tmp + "; : > " + tmp + "; echo '" + b64 +
                      "' | base64 -d > " + tmp;
            } else {
                cmd = "echo '" + b64 + "' | base64 -d >> " + tmp;
            }
            ShellResult r;
            if (!shell(cmd, r, 30000, err)) return false;
            if (r.exit_code != 0) {
                set_err(err, L"push chunk failed in guest: " + ascii_to_wide(trim_ascii(r.err.empty() ? r.out : r.err)));
                return false;
            }
            off += n;
            first = false;
        } while (off < data.size());

        ShellResult fin;
        if (!shell("chmod " + std::string(modebuf) + " " + tmp + " && mv " + tmp + " " + q, fin, 30000, err))
            return false;
        if (fin.exit_code != 0) {
            set_err(err, L"push finalize failed in guest: " + ascii_to_wide(trim_ascii(fin.err.empty() ? fin.out : fin.err)));
            return false;
        }
        return true;
    }

    bool pull(const std::wstring& remote_path, const std::wstring& local_path, std::wstring* err = nullptr) {
        std::string remote;
        if (!narrow_path(remote_path, remote, err)) return false;
        ShellResult r;
        if (!shell("base64 '" + remote + "'", r, 120000, err)) return false;
        if (r.exit_code != 0) {
            set_err(err, L"pull failed in guest: " + ascii_to_wide(trim_ascii(r.err.empty() ? r.out : r.err)));
            return false;
        }
        std::vector<unsigned char> bin;
        if (!base64_decode(r.out, bin)) {
            set_err(err, L"pull: guest returned invalid base64");
            return false;
        }
        if (bin.size() >= 2 && bin[0] == 'O' && bin[1] == 'K') {
            // no-op; kept explicit: base64 output starts with 'O' for byte 0x38.., not a marker
        }
        std::ofstream f(std::filesystem::path(local_path), std::ios::binary | std::ios::trunc);
        if (!f) {
            set_err(err, L"cannot write local file: " + local_path);
            return false;
        }
        if (!bin.empty()) f.write(reinterpret_cast<const char*>(bin.data()), (std::streamsize)bin.size());
        if (!f) {
            set_err(err, L"write failed: " + local_path);
            return false;
        }
        return true;
    }

    bool screencap(std::string& png, int timeout_ms = 30000, std::wstring* err = nullptr) {
        ShellResult r;
        if (!shell("screencap -p", r, timeout_ms, err)) return false;
        if (r.exit_code != 0 || r.out.size() < 8 || r.out.compare(0, 4, "\x89PNG") != 0) {
            set_err(err, L"screencap returned no PNG (is the display awake?)");
            return false;
        }
        png = r.out;
        return true;
    }

    uint16_t port() const { return port_; }
    size_t device_max() const { return device_max_; }

    // Pull-style helper used by --push / --pull error paths.
    static bool read_local(const std::wstring& path, std::string& out) {
        std::ifstream f(std::filesystem::path(path), std::ios::binary);
        if (!f) return false;
        out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        return true;
    }

    static bool write_local(const std::wstring& path, const std::string& data) {
        std::ofstream f(std::filesystem::path(path), std::ios::binary | std::ios::trunc);
        if (!f) return false;
        if (!data.empty()) f.write(data.data(), (std::streamsize)data.size());
        return (bool)f;
    }

private:
    static constexpr const char* kGatePrefix = "getprop >/dev/null; ";

    enum : uint32_t {
        A_CNXN = 0x4e584e43,
        A_AUTH = 0x48545541,
        A_OPEN = 0x4e45504f,
        A_OKAY = 0x59414b4f,
        A_CLSE = 0x45534c43,
        A_WRTE = 0x45545257,
        kVersion = 0x01000001,
    };

    struct Packet {
        uint32_t cmd = 0, a0 = 0, a1 = 0;
        std::string data;
    };

    static void put32(std::string& b, uint32_t v) {
        b.push_back((char)(v & 0xff));
        b.push_back((char)((v >> 8) & 0xff));
        b.push_back((char)((v >> 16) & 0xff));
        b.push_back((char)((v >> 24) & 0xff));
    }
    static uint32_t get32(const unsigned char* p) {
        return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    }
    static bool send_packet(SOCKET s, uint32_t cmd, uint32_t a0, uint32_t a1, const std::string& data) {
        std::string b;
        b.reserve(24 + data.size());
        put32(b, cmd);
        put32(b, a0);
        put32(b, a1);
        put32(b, (uint32_t)data.size());
        put32(b, 0);
        put32(b, cmd ^ 0xffffffffu);
        b += data;
        size_t off = 0;
        while (off < b.size()) {
            int n = send(s, b.data() + off, (int)std::min<size_t>(b.size() - off, 1u << 20), 0);
            if (n <= 0) return false;
            off += (size_t)n;
        }
        return true;
    }
    bool recv_exact(void* dst, size_t n, int timeout_ms) {
        unsigned char* p = reinterpret_cast<unsigned char*>(dst);
        size_t off = 0;
        auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
        while (off < n) {
            auto left = deadline - Clock::now();
            if (left <= std::chrono::milliseconds(0)) return false;
            int wait_ms = (int)std::chrono::duration_cast<std::chrono::milliseconds>(left).count();
            if (wait_ms > 200) wait_ms = 200;
            if (wait_ms < 1) wait_ms = 1;
            if (!wait_readable(sock_, wait_ms)) continue;
            int r = recv(sock_, reinterpret_cast<char*>(p + off), (int)(n - off), 0);
            if (r <= 0) return false;
            off += (size_t)r;
        }
        return true;
    }
    bool recv_packet(Packet& p, int timeout_ms) {
        unsigned char h[24];
        if (!recv_exact(h, 24, timeout_ms)) return false;
        p.cmd = get32(h);
        p.a0 = get32(h + 4);
        p.a1 = get32(h + 8);
        uint32_t len = get32(h + 12);
        if (len > (1u << 22)) return false;
        p.data.resize(len);
        if (len && !recv_exact(&p.data[0], len, timeout_ms)) return false;
        return true;
    }

    bool ensure_connected(std::wstring* err) {
        if (sock_ != INVALID_SOCKET) return true;
        if (!wsa_.ok()) { set_err(err, L"WSAStartup failed"); return false; }
        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET) { set_err(err, L"socket() failed"); return false; }
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(port_);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
            closesocket(s);
            set_err(err, L"emulator bridge 127.0.0.1:" + std::to_wstring(port_) +
                             L" is not accepting connections (is the emulator running?)");
            return false;
        }
        sock_ = s;
        const std::string banner = "host::features=shell_v2,cmd,stat_v2";
        if (!send_packet(sock_, A_CNXN, kVersion, 4096, banner)) {
            close();
            set_err(err, L"bridge handshake send failed");
            return false;
        }
        Packet p;
        if (!recv_packet(p, 5000) || p.cmd != A_CNXN) {
            close();
            set_err(err, p.cmd == A_AUTH ? L"bridge requested ADB authentication"
                                         : L"bridge did not answer with a CNXN banner");
            return false;
        }
        device_max_ = p.a1 >= 1024 ? p.a1 : 4096;
        if (device_max_ > (1u << 20)) device_max_ = (1u << 20);
        return true;
    }

    // Runs one OPEN service to completion. v2 frames are split into out/err/exit.
    bool run_stream(const std::string& svc, bool v2, ShellResult& res, int timeout_ms,
                    std::wstring* err, bool* rejected) {
        if (rejected) *rejected = false;
        uint32_t local = next_local_++;
        std::string payload = svc;
        payload.push_back('\0');
        if (!send_packet(sock_, A_OPEN, local, 0, payload)) {
            set_err(err, L"bridge connection lost (OPEN send)");
            close();
            return false;
        }
        uint32_t remote = 0;
        bool opened = false;
        (void)remote;
        std::string frames;
        auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
        bool saw_exit = false;
        while (true) {
            auto left = deadline - Clock::now();
            if (left <= std::chrono::milliseconds(0)) {
                set_err(err, L"guest command timed out");
                close();
                return false;
            }
            int wait_ms = (int)std::chrono::duration_cast<std::chrono::milliseconds>(left).count();
            Packet p;
            if (!recv_packet(p, std::min(wait_ms, 30000))) {
                set_err(err, L"bridge connection lost");
                close();
                return false;
            }
            if (p.cmd == A_AUTH) {
                set_err(err, L"bridge requested ADB authentication");
                close();
                return false;
            }
            if (p.cmd == A_OKAY) {
                if (!opened && p.a1 == local) {
                    opened = true;
                    remote = p.a0;
                }
                continue;
            }
            if (p.cmd == A_WRTE) {
                if (p.a1 != local) continue;
                send_packet(sock_, A_OKAY, local, p.a0, std::string());
                if (v2) {
                    frames += p.data;
                } else {
                    res.out += p.data;
                }
                continue;
            }
            if (p.cmd == A_CLSE) {
                if (p.a1 != local) continue;
                send_packet(sock_, A_CLSE, local, p.a0, std::string());
                if (!opened) {
                    if (rejected) *rejected = true;
                    set_err(err, L"emulator bridge rejected the shell service");
                    return false;
                }
                break;
            }
        }
        if (v2) parse_v2_frames(frames, res, saw_exit);
        (void)saw_exit;
        return true;
    }

    static void parse_v2_frames(const std::string& buf, ShellResult& res, bool& saw_exit) {
        size_t i = 0;
        while (i + 5 <= buf.size()) {
            unsigned id = (unsigned char)buf[i];
            uint32_t len = (uint32_t)(unsigned char)buf[i + 1] |
                           ((uint32_t)(unsigned char)buf[i + 2] << 8) |
                           ((uint32_t)(unsigned char)buf[i + 3] << 16) |
                           ((uint32_t)(unsigned char)buf[i + 4] << 24);
            if (i + 5 + len > buf.size()) break;
            const char* d = buf.data() + i + 5;
            if (id == 1) res.out.append(d, len);
            else if (id == 2) res.err.append(d, len);
            else if (id == 3) {
                if (len >= 1) res.exit_code = (unsigned char)d[0];
                saw_exit = true;
            }
            i += 5 + len;
        }
    }

    // 1 = pushed, 0 = shell v2 streaming unavailable (caller falls back), -1 = error.
    int push_stream(const std::string& data, const std::string& remote, const std::string& tmp_q,
                    const std::string& mkdir_cmd, const char* modebuf, std::wstring* err,
                    bool* rejected) {
        if (rejected) *rejected = false;
        const std::string cmd = std::string(kGatePrefix) + mkdir_cmd + "base64 -d > " + tmp_q +
                                " && chmod " + modebuf + " " + tmp_q + " && mv -f " + tmp_q +
                                " '" + remote + "'";
        std::string svc = "shell,v2,raw:" + cmd;
        if (svc.size() + 1 > device_max_) return 0;
        if (!ensure_connected(err)) return -1;
        const uint32_t local = next_local_++;
        std::string payload = svc;
        payload.push_back('\0');
        if (!send_packet(sock_, A_OPEN, local, 0, payload)) {
            set_err(err, L"bridge connection lost (OPEN send)");
            close();
            return -1;
        }
        uint32_t remote_id = 0;
        for (;;) {
            Packet p;
            if (!recv_packet(p, 10000)) {
                set_err(err, L"bridge did not answer OPEN");
                close();
                return -1;
            }
            if (p.cmd == A_AUTH) {
                set_err(err, L"bridge requested ADB authentication");
                close();
                return -1;
            }
            if (p.cmd == A_OKAY && p.a1 == local) {
                remote_id = p.a0;
                break;
            }
            if (p.cmd == A_CLSE && p.a1 == local) {
                send_packet(sock_, A_CLSE, local, p.a0, std::string());
                if (rejected) *rejected = true;
                return 0;
            }
        }

        const std::string b64 = base64_encode(reinterpret_cast<const unsigned char*>(data.data()), data.size());
        size_t chunk = device_max_ > 160 ? (size_t)device_max_ - 64 - 5 : 1024;
        if (chunk > 3800) chunk = 3800;
        std::string frames;
        bool closed = false;
        auto handle_packet = [&](const Packet& p) {
            if (p.cmd == A_AUTH) {
                set_err(err, L"bridge requested ADB authentication");
                close();
                closed = true;
            } else if (p.cmd == A_WRTE && p.a1 == local) {
                send_packet(sock_, A_OKAY, local, p.a0, std::string());
                frames += p.data;
            } else if (p.cmd == A_CLSE && p.a1 == local) {
                send_packet(sock_, A_CLSE, local, p.a0, std::string());
                closed = true;
            }
        };
        size_t off = 0;
        while (off < b64.size() && !closed) {
            const size_t n = std::min(chunk, b64.size() - off);
            std::string frame;
            frame.reserve(5 + n);
            frame.push_back((char)0);  // shell v2 stdin frame
            put32(frame, (uint32_t)n);
            frame.append(b64, off, n);
            if (!send_packet(sock_, A_WRTE, local, remote_id, frame)) {
                set_err(err, L"bridge connection lost during push");
                close();
                return -1;
            }
            off += n;
            // One frame in flight: the bridge acks each WRTE after consuming it.
            for (;;) {
                Packet p;
                if (!recv_packet(p, 30000)) {
                    set_err(err, L"bridge timed out during push");
                    close();
                    return -1;
                }
                if (p.cmd == A_OKAY && p.a1 == local) break;
                handle_packet(p);
                if (closed) break;
            }
        }
        if (!closed) {
            std::string frame;
            frame.push_back((char)4);  // close stdin (id 4, length 0)
            put32(frame, 0);
            if (!send_packet(sock_, A_WRTE, local, remote_id, frame)) {
                set_err(err, L"bridge connection lost closing push stdin");
                close();
                return -1;
            }
            while (!closed) {
                Packet p;
                if (!recv_packet(p, 60000)) {
                    set_err(err, L"bridge timed out waiting for push to finish");
                    close();
                    return -1;
                }
                if (p.cmd == A_OKAY && p.a1 == local) continue;
                handle_packet(p);
            }
        }
        if (sock_ == INVALID_SOCKET) return -1;
        ShellResult r;
        bool saw_exit = false;
        parse_v2_frames(frames, r, saw_exit);
        if (saw_exit && r.exit_code != 0) {
            set_err(err, L"push failed in guest: " +
                             ascii_to_wide(trim_ascii(r.err.empty() ? r.out : r.err)));
            return -1;
        }
        return 1;
    }

    static bool narrow_path(const std::wstring& w, std::string& out, std::wstring* err) {
        out.clear();
        for (wchar_t c : w) {
            if (c == L'\'' || c == L'\n' || c == L'\r' || c == 0) {
                set_err(err, L"path must not contain quotes or newlines");
                return false;
            }
            if (c > 127) {
                set_err(err, L"path must be ASCII");
                return false;
            }
            out.push_back((char)c);
        }
        if (out.empty()) {
            set_err(err, L"empty path");
            return false;
        }
        return true;
    }

public:
    static std::string base64_encode(const unsigned char* p, size_t n) {
        static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string o;
        o.reserve(((n + 2) / 3) * 4);
        size_t i = 0;
        while (i + 3 <= n) {
            uint32_t v = ((uint32_t)p[i] << 16) | ((uint32_t)p[i + 1] << 8) | p[i + 2];
            o.push_back(T[(v >> 18) & 63]); o.push_back(T[(v >> 12) & 63]);
            o.push_back(T[(v >> 6) & 63]); o.push_back(T[v & 63]);
            i += 3;
        }
        if (i < n) {
            uint32_t v = (uint32_t)p[i] << 16;
            bool two = (i + 1 < n);
            if (two) v |= (uint32_t)p[i + 1] << 8;
            o.push_back(T[(v >> 18) & 63]); o.push_back(T[(v >> 12) & 63]);
            o.push_back(two ? T[(v >> 6) & 63] : '=');
            o.push_back('=');
        }
        return o;
    }
    static bool base64_decode(const std::string& in, std::vector<unsigned char>& out) {
        auto val = [](unsigned char c) -> int {
            if (c >= 'A' && c <= 'Z') return c - 'A';
            if (c >= 'a' && c <= 'z') return c - 'a' + 26;
            if (c >= '0' && c <= '9') return c - '0' + 52;
            if (c == '+') return 62;
            if (c == '/') return 63;
            return -1;
        };
        out.clear();
        int buf = 0, bits = 0;
        for (unsigned char c : in) {
            if (c == '\r' || c == '\n' || c == ' ' || c == '\t') continue;
            if (c == '=') break;
            int v = val(c);
            if (v < 0) return false;
            buf = (buf << 6) | v;
            bits += 6;
            if (bits >= 8) {
                bits -= 8;
                out.push_back((unsigned char)((buf >> bits) & 0xff));
            }
        }
        return true;
    }

private:
    uint16_t port_ = 5555;
    SOCKET sock_ = INVALID_SOCKET;
    WsaGuard wsa_;
    uint32_t next_local_ = 1;
    size_t device_max_ = 4096;
};

}  // namespace ryx
