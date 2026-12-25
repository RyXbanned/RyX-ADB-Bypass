#!/usr/bin/env python3
"""RyX selftest: a mock Android console that validates the wire protocol,
auth, coordinate frames, multi-touch slot state, and alias->numeric fallback.

Usage: python selftest.py [path-to-RyX.exe]
"""
import os
import socket
import socketserver
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "..", "RyX.exe")
TOKEN = "t0ken-A1b2C3"

ALIASES = {
    "EV_SYN": 0, "EV_KEY": 1, "EV_ABS": 3,
    "ABS_MT_SLOT": 47, "ABS_MT_TOUCH_MAJOR": 48,
    "ABS_MT_POSITION_X": 53, "ABS_MT_POSITION_Y": 54,
    "ABS_MT_TRACKING_ID": 57, "ABS_MT_PRESSURE": 58,
    "BTN_TOUCH": 330,
}


def parse_token(tok, reject_aliases):
    parts = tok.split(":")
    if len(parts) != 3:
        return None, "bad token"
    t, c, v = parts
    if reject_aliases and (any(ch.isalpha() for ch in t) or any(ch.isalpha() for ch in c)):
        return None, "aliases rejected by mock"
    if t in ALIASES:
        t = str(ALIASES[t])
    if c in ALIASES:
        c = str(ALIASES[c])
    try:
        return (int(t), int(c), int(v)), None
    except ValueError:
        return None, "unknown alias"


class Server(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


def make_handler(state):
    class Handler(socketserver.StreamRequestHandler):
        def handle(self):
            try:
                self.serve_events()
            except (ConnectionError, OSError):
                pass

        def send_line(self, text):
            self.wfile.write((text + "\r\n").encode("ascii"))

        def send_ok(self, pre=None):
            if pre:
                self.send_line(pre)
            self.send_line("OK")
            self.wfile.flush()

        def serve_events(self):
            with state["lock"]:
                state["connections"] += 1
            self.send_line("Android Console: Authentication required")
            self.send_line("Android Console: type 'auth <auth_token>' to authenticate")
            self.send_line("Android Console: you can find your <auth_token> in '/tmp/.token'")
            self.send_line("OK")
            self.wfile.flush()
            authed = False
            while True:
                line = self.rfile.readline()
                if not line:
                    break
                cmd = line.decode("ascii", "replace").strip()
                if not cmd:
                    continue
                with state["lock"]:
                    state["commands"].append(cmd)
                if cmd.startswith("auth "):
                    if cmd[5:] == TOKEN:
                        authed = True
                        self.send_ok("Android Console: type 'help' for a list of commands")
                    else:
                        self.send_line("KO: bad auth")
                        self.wfile.flush()
                elif cmd.startswith("event send "):
                    if not authed:
                        self.send_line("KO: not authenticated")
                        self.wfile.flush()
                        continue
                    events = []
                    err = None
                    for tok in cmd[len("event send "):].split():
                        ev, err = parse_token(tok, state["reject_aliases"])
                        if err:
                            break
                        events.append(ev)
                    if err:
                        self.send_line("KO: " + err)
                        self.wfile.flush()
                        continue
                    if not events or events[-1] != (0, 0, 0):
                        self.send_line("KO: frame has no trailing SYN_REPORT")
                        self.wfile.flush()
                        continue
                    with state["lock"]:
                        state["frames"].append((time.perf_counter(), events))
                    self.send_line("OK")
                    self.wfile.flush()
                elif cmd == "ping":
                    self.send_line("OK")
                    self.wfile.flush()
                elif cmd.startswith("help"):
                    self.send_line("Android Console command help: event redir ...")
                    self.send_line("OK")
                    self.wfile.flush()
                else:
                    self.send_line("KO: unknown command")
                    self.wfile.flush()
    return Handler


class MockConsole:
    def __init__(self, port, reject_aliases=False):
        self.state = {
            "lock": threading.Lock(), "frames": [], "commands": [],
            "connections": 0, "reject_aliases": reject_aliases,
        }
        self.port = port
        self.server = Server(("127.0.0.1", port), make_handler(self.state))
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()

    def reset(self, reject_aliases=False):
        with self.state["lock"]:
            self.state["frames"].clear()
            self.state["commands"].clear()
            self.state["connections"] = 0
            self.state["reject_aliases"] = reject_aliases

    def frames(self):
        with self.state["lock"]:
            return list(self.state["frames"])

    def commands(self):
        with self.state["lock"]:
            return list(self.state["commands"])

    def close(self):
        self.server.shutdown()
        self.server.server_close()


def find_free_console_port():
    for port in range(5554, 5586, 2):
        s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        try:
            s.bind(("127.0.0.1", port))
            s.close()
            return port
        except OSError:
            s.close()
    raise RuntimeError("no free console port in 5554..5585")


def run(args, stdin_text=None, timeout=20):
    cmd = [EXE] + args
    p = subprocess.run(cmd, input=(stdin_text.encode() if stdin_text is not None else None),
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout)
    return p.returncode, p.stdout.decode("utf-8", "replace"), p.stderr.decode("utf-8", "replace")


def summarize(frames):
    """Turn a list of event frames into touch-level facts for assertions."""
    names = {0: "SYN", 1: "KEY", 3: "ABS"}
    out = []
    for _, evs in frames:
        f = {
            "slot": None, "tid": None, "x": None, "y": None, "btn": [],
            "codes": [e[1] for e in evs if e[0] == 3],
        }
        for t, c, v in evs:
            if t == 3 and c == 47:
                f["slot"] = v
            elif t == 3 and c == 57:
                f["tid"] = v
            elif t == 3 and c == 53:
                f["x"] = v
            elif t == 3 and c == 54:
                f["y"] = v
            elif t == 1 and c == 330:
                f["btn"].append(v)
        out.append(f)
    return out


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


def main():
    check(os.path.exists(EXE), f"missing exe: {EXE}")
    port = find_free_console_port()
    mock = MockConsole(port)
    try:
        # 1. Discovery sees the console banner and reports it.
        rc, out, err = run(["--list"])
        check(rc == 0, f"--list rc={rc} err={err}")
        check(f"127.0.0.1:{port}" in out, f"--list did not find port {port}: {out!r}")
        print("ok  discovery: console found via banner probe on port", port)

        # 2. Check mode authenticates and reports geometry.
        mock.reset()
        rc, out, err = run(["--check", "--port", str(port), "--token", TOKEN, "--display", "1280x720"])
        check(rc == 0, f"--check rc={rc} err={err}")
        check("ready" in out and "auth=ok" in out, f"--check output: {out!r}")
        print("ok  auth: token handshake accepted")

        # 3. Deterministic tap: exact down/up frames, proper device protocol.
        mock.reset()
        rc, out, err = run(["--tap", "640", "360", "--port", str(port), "--token", TOKEN,
                            "--display", "1280x720", "--no-human"])
        check(rc == 0 and not out, f"tap rc={rc} out={out!r} err={err!r}")
        fs = mock.frames()
        check(len(fs) == 2, f"tap produced {len(fs)} frames, expected 2")
        s = summarize(fs)
        down, up = s[0], s[1]
        check(down["slot"] == 0 and down["tid"] >= 0, f"tap down slot/tid: {down}")
        check(abs(down["x"] - 640) <= 2 and abs(down["y"] - 360) <= 2, f"tap down xy: {down}")
        check(down["btn"] == [1], f"tap down BTN_TOUCH: {down['btn']}")
        check(up["tid"] == -1 and up["btn"] == [0], f"tap up: {up}")
        print("ok  tap: down/up frames, BTN_TOUCH 1->0, raw coordinates 640,360")

        # 4. Deterministic swipe: smooth monotonic path, SYN every frame, sane timing.
        mock.reset()
        rc, out, err = run(["--swipe", "300", "200", "900", "500", "--ms", "120", "--port", str(port),
                            "--token", TOKEN, "--display", "1280x720", "--no-human"])
        check(rc == 0 and not out, f"swipe rc={rc} err={err!r}")
        fs = mock.frames()
        s = summarize(fs)
        check(len(fs) >= 10, f"swipe only {len(fs)} frames")
        check(s[0]["tid"] >= 0 and s[0]["btn"] == [1], f"swipe down: {s[0]}")
        check(s[-1]["tid"] == -1 and s[-1]["btn"] == [0], f"swipe up: {s[-1]}")
        xs = [f["x"] for f in s[1:-1]]
        ys = [f["y"] for f in s[1:-1]]
        check(all(a <= b for a, b in zip(xs, xs[1:])), f"swipe x not monotonic: {xs}")
        check(all(a <= b for a, b in zip(ys, ys[1:])), f"swipe y not monotonic: {ys}")
        check(xs[-1] >= 897 and ys[-1] >= 497, f"swipe did not reach target: {xs[-1]},{ys[-1]}")
        span = fs[-1][0] - fs[0][0]
        check(0.09 <= span <= 0.35, f"swipe timing off: {span:.3f}s")
        print(f"ok  swipe: {len(fs)} frames, monotonic path, target reached, {span*1000:.0f} ms overall")

        # 5. Humanized swipe: still valid protocol, variable timing, bounded coords.
        mock.reset()
        rc, out, err = run(["--swipe", "400", "300", "800", "450", "--ms", "140", "--port", str(port),
                            "--token", TOKEN, "--display", "1280x720"])
        check(rc == 0 and not out, f"human swipe rc={rc} err={err!r}")
        fs = mock.frames()
        s = summarize(fs)
        check(0 <= min(f["x"] for f in s[1:-1] if f["x"] is not None) and
              max(f["x"] for f in s[1:-1] if f["x"] is not None) <= 1279, "human swipe X out of range")
        check(0 <= min(f["y"] for f in s[1:-1] if f["y"] is not None) and
              max(f["y"] for f in s[1:-1] if f["y"] is not None) <= 719, "human swipe Y out of range")
        moves = fs[1:-1]
        check(len(moves) >= 8, f"human swipe too few move frames: {len(moves)}")
        dts = [round((moves[i + 1][0] - moves[i][0]) * 1000, 1) for i in range(len(moves) - 1)]
        check(max(dts) < 30, f"human swipe had stalled move frame: max gap {max(dts)}ms")
        print(f"ok  human swipe: {len(fs)} frames, max move-frame gap {max(dts):.1f} ms")

        # 6. stdin multi-touch: BTN_TOUCH stays down while another finger remains.
        script = "\n".join([
            "down 0 100 100", "move 0 200 150", "glide 0 300 220 80", "up 0",
            "down 1 500 300", "down 0 700 300", "up 0", "up 1", "quit", "",
        ])
        mock.reset()
        rc, out, err = run(["--stdin", "--port", str(port), "--token", TOKEN,
                            "--display", "1280x720", "--no-human"], stdin_text=script)
        check(rc == 0 and not out and not err, f"stdin rc={rc} out={out!r} err={err!r}")
        fs = mock.frames()
        s = summarize(fs)
        # up 0 (first) must carry BTN_TOUCH 0; up 0 while slot 1 is held must NOT.
        ups = [(i, f) for i, f in enumerate(s) if f["tid"] == -1]
        check(len(ups) == 3, f"expected 3 up frames, got {len(ups)}")
        check(ups[0][1]["btn"] == [0], f"first up should release BTN_TOUCH: {ups[0][1]}")
        check(ups[1][1]["btn"] == [], f"second finger up must not clear BTN_TOUCH: {ups[1][1]}")
        check(ups[2][1]["btn"] == [0], f"last up should clear BTN_TOUCH: {ups[2][1]}")
        # slot 1 down then slot 0 down -> no BTN_TOUCH 1 needed while slot 1 active
        downs = [(i, f) for i, f in enumerate(s) if f["tid"] is not None and f["tid"] >= 0]
        check(len(downs) == 3, f"expected 3 down frames, got {len(downs)}")
        check(downs[1][1]["slot"] == 1 and downs[2][1]["slot"] == 0, "slot order in stdin script")
        print("ok  stdin multi-touch: 2 slots, BTN_TOUCH held/released correctly")

        # 7. Alias fallback: console rejects aliases once -> numeric retry, then numeric only.
        mock.reset(reject_aliases=True)
        rc, out, err = run(["--tap", "100", "120", "--port", str(port), "--token", TOKEN,
                            "--display", "1280x720", "--no-human"])
        check(rc == 0, f"fallback rc={rc} err={err!r}")
        cmds = mock.commands()
        ev_cmds = [c for c in cmds if c.startswith("event send ")]
        check(len(ev_cmds) == 3, f"expected alias-reject + 2 numeric frames, got {ev_cmds}")
        check("EV_ABS" in ev_cmds[0], f"first try should be aliases: {ev_cmds[0]}")
        check(":" in ev_cmds[1] and "EV_" not in ev_cmds[1] and "ABS_" not in ev_cmds[1],
              f"retry should be numeric: {ev_cmds[1]}")
        check("EV_" not in ev_cmds[2] and "ABS_" not in ev_cmds[2],
              f"second frame should stay numeric: {ev_cmds[2]}")
        check(len(mock.frames()) == 2, "fallback tap should record 2 frames")
        print("ok  alias fallback: KO on aliases -> numeric frame, remembered")

        # 8. Rotation mapping: rot 90 sends swapped normalized coordinates.
        mock.reset()
        rc, out, err = run(["--tap", "0", "0", "--port", str(port), "--token", TOKEN,
                            "--display", "1280x720", "--axis-max", "719:1279", "--rot", "90", "--no-human"])
        check(rc == 0, f"rot rc={rc} err={err!r}")
        s = summarize(mock.frames())
        # display (0,0) under 90deg -> raw fx=0, fy=1 -> x=0, y=1279
        check(s[0]["x"] == 0 and s[0]["y"] == 1279, f"rot90 mapping: {s[0]}")
        print("ok  rotation mapping: display (0,0) -> raw (0,1279) at rot 90")

        print("ALL SELFTESTS PASSED")
        return 0
    finally:
        mock.close()


if __name__ == "__main__":
    try:
        sys.exit(main())
    except AssertionError as e:
        print("FAIL:", e)
        sys.exit(1)
