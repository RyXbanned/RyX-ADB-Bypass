# RyX ADB Bypass

**Direct ADB-wire bridge and humanized input driver for Android emulators on Windows.**

RyX is a single static Windows executable for MSI App Player / BlueStacks 5. It has three opt-in channels:

- **Window** — humanized host mouse and keyboard (`SendInput`) into the emulator window. Input enters through the emulator's own native input pipeline, like a person at the keyboard. No adb, no guest, no sockets.
- **Bridge** — direct ADB wire protocol to the emulator's own loopback bridge (`127.0.0.1:5555`, owned by `HD-Player.exe`): guest `shell`, `push`, `pull`, `screencap`. Works with BlueStacks' ADB toggle **off**. No `adb.exe`, no `tadb.exe`, no adb server on 5037, no `adbkey`, no child processes, no files written by the transport.
- **Console** — raw evdev multi-touch over the classic Android emulator console on loopback (GameLoop / stock QEMU emulators).

---

## Why

MSI App Player 5.22.75.6322 keeps `127.0.0.1:5555` bound to `HD-Player.exe` even when *Settings → Advanced → Android Debug Bridge (ADB)* is turned off (`bst.enable_adb_access="0"`). The socket accepts an ADB `CNXN` handshake and rejects bare shell services, but a command prefixed with `getprop >/dev/null; ` passes the bridge's ADB-off command gate and executes in the guest's own `sh` as `uid=2000(shell)`. The bridge applies that prefix automatically for every command.

Result: full `adb shell` / `adb push` / `adb pull` / `screencap` capability without the adb server stack anywhere on the machine.

---

## Features

- **Bridge**: shell v2 (separate stdout, stderr, exit status; legacy v1 automatic fallback), `push` (streamed base64 over shell v2 stdin, atomic write + chmod), `pull`, `screencap`, script mode on one persistent connection.
- **Input**: humanized motion — Bézier cursor paths, curvature, sinusoidal tremor, eased jittered ~8 ms timing, dwell drift, micro-jitter before mouse-up, eased relative aim. `--no-human` disables it.
- **Window targeting**: by process ID or title substring; elevation-aware, foreground-checked; BlueStacks/MSI App Player guest viewport auto-detected (1 px border, 33 px title bar, 33 px sidebar, letterboxed 16:9).
- **Console targeting**: auto-discovers the emulator console, authenticates with the standard token file, supports raw axis mapping and rotation, multi-touch slots over stdin.
- **Standalone**: one static executable, no installer, no runtime DLLs, no config files.

---

## Requirements

- Windows 10/11 x64
- MSI App Player / BlueStacks 5 for the window and bridge channels; GameLoop or another QEMU emulator exposing the Android console for the console channel
- For window input: the emulator runs elevated, so launch RyX from an elevated prompt (UAC)

---

## Quick start

1. Download or build `RyX.exe`.
2. Turn **off** ADB in the emulator: *Settings → Advanced → Android Debug Bridge (ADB)* → Save → restart the instance.
3. Start the emulator and the app you want to drive.
4. From an elevated PowerShell or cmd in the project folder:

```powershell
.\RyX.exe --list
.\RyX.exe --check --win-title "MSI App Player" --display 1280x720
.\RyX.exe --tap 640 360 --win-title "MSI App Player" --display 1280x720
```

Bridge:

```powershell
.\RyX.exe --adb-check
.\RyX.exe --shell "id; getprop ro.product.model"
```

`--adb-check` replies with the negotiated packet size and the guest identity:

```
bridge 127.0.0.1:5555 ready; max-packet=4096; uid=uid=2000(shell) gid=2000(shell) groups=2000(shell),1004(input),1007(log),1011(adb),1015(sdcard_rw),1028(sdcard_r),...
```

---

## Usage

### Window backend

```powershell
RyX --list [--deep]
RyX --check --win-title "MSI App Player" [--display 1280x720]
RyX --focus --win-title "MSI App Player"
RyX --tap X Y [--hold MS] --win-title "MSI App Player" --display 1280x720
RyX --swipe X0 Y0 X1 Y1 [--ms MS] [--curve C] [--tremor K] --win-title "MSI App Player" --display 1280x720
RyX --key VK [--hold MS] --win-title "MSI App Player"
RyX --click [--hold MS] --win-title "MSI App Player"
RyX --rel DX DY [--ms MS] --win-title "MSI App Player"
RyX --stdin --win-title "MSI App Player" --display 1280x720
```

- `--display WxH` selects the coordinate space (guest resolution). Coordinates are guest coordinates; the viewport inside the window client is auto-detected and printed by `--check`. Override with `--viewport X:Y:W:H`.
- `--key VK` uses Windows virtual-key codes (`32` space, `87/65/83/68` W/A/S/D, `16` shift, `17` ctrl, letters = ASCII).
- `--rel DX DY` moves the pointer relative to its current position for pointer-locked aim/camera motion; `--click` clicks without moving.
- `--win-pid N` targets a window by process ID instead of title.
- `--backend auto|console|window` forces a backend; `auto` prefers the console if one is found, otherwise the window.

**Stdin protocol** — one command per line, silent on success, errors on stderr:

```
tap x y [hold_ms]
swipe x0 y0 x1 y1 [dur_ms [curve [tremor]]]
glide slot x y [dur_ms [curve [tremor]]]
down slot x y        move slot x y        up slot        allup
key vk [hold_ms]     click [hold_ms]      rel dx dy [dur_ms]
sleep ms             quit
```

### Bridge backend

```powershell
RyX --adb-check [--adb-port N]             connect, handshake, run `id`
RyX --shell "CMD" [--adb-port N]           run a guest shell command; stdout/stderr split, exit code propagated
RyX --push LOCAL REMOTE [--mode OCT]       upload a file (default mode 0644)
RyX --pull REMOTE LOCAL                    download a file
RyX --screencap PATH|-                     capture the guest framebuffer (PNG; - = stdout)
RyX --adb-stdin [--adb-port N]             script mode on a single connection
```

Script mode (`--adb-stdin`) accepts:

```
shell CMD
push LOCAL REMOTE [octal-mode]
pull REMOTE LOCAL
screencap PATH|-
quit
```

The tokenizer honors double and single quotes:

```
push "C:\my files\x.bin" "/data/local/tmp/x y.bin" 0755
```

One `CNXN` handshake is kept for the whole script. `--shell` exits with the guest command's exit code.

**Push mechanics**: preferred path is a single shell v2 service whose stdin is fed framed stdin packets (5-byte header, id 0) over pipelined `WRTE` packets, closed with the close-stdin frame (id 4). The guest runs `getprop >/dev/null; mkdir -p ...; base64 -d > tmp && chmod M tmp && mv -f tmp dst`, so the target appears atomically with its final mode. Measured 5 MB in ~1.1–2.9 s (~4–4.5 MB/s). If a bridge rejects shell v2 stdin, the bridge falls back to chunked `echo '<b64>' | base64 -d` appends. Pull streams `base64 FILE` back over shell v2.

### Console backend (GameLoop / QEMU)

```powershell
RyX --check
RyX --tap 720 520
RyX --swipe 720 520 940 360 --ms 160
```

Authentication uses `%USERPROFILE%\.emulator_console_auth_token`, or `RYX_AUTH`, `--token T`, or `--token-file PATH`. Coordinates map display space to raw touch axes (`--axis-max X:Y`, `--rot 0|90|180|270`).

---

## Repository layout

| File | Role |
|---|---|
| `ryx.hpp` | Umbrella header |
| `ryx_window.hpp` | Window finder + humanized `SendInput` mouse/keyboard driver |
| `ryx_console.hpp` | Winsock console link, banner parse, auth, alias→numeric fallback, high-res sleep |
| `ryx_discovery.hpp` | Process + loopback listener enumeration, banner probe, window client box, console geometry |
| `ryx_touch.hpp` | Console multi-slot evdev touch engine |
| `ryx_adb.hpp` | Direct ADB-protocol client for the emulator's loopback bridge |
| `ryx_cli.cpp` | CLI + stdin command servers |
| `build.bat` | MSVC or MinGW-w64 build script |
| `selftest/selftest.py` | Mock Android console end-to-end test |
| `selftest/win_mock.ps1` | WinForms mock window for the window backend |
| `RyX.exe` | Prebuilt static binary |

---

## Build

```bat
build.bat
```

or explicitly:

```bat
cl /nologo /std:c++17 /O2 /EHsc /MT /W4 ryx_cli.cpp /Fe:RyX.exe ws2_32.lib winmm.lib iphlpapi.lib shell32.lib
```

```bat
g++ -std=c++17 -O2 -Wall -Wextra -static -s -o RyX.exe ryx_cli.cpp -lws2_32 -lwinmm -liphlpapi -lshell32
```

The release binary is built with MinGW-w64 g++ 16.2.0, static, stripped.

---

## Verified results

Live environment: MSI App Player 5.22.75.6322 (BlueStacks 5 engine, Android 9 / SDK 28, kernel 4.19.195, 1280×720 guest), ADB toggle off (`bst.enable_adb_access="0"`).

- `--adb-check` → `bridge 127.0.0.1:5555 ready; max-packet=4096; uid=uid=2000(shell) ...`
- `--shell "id; getprop ro.product.model"` → uid 2000, `ASUS_Z01QD`; `--shell "false"` → exit 1; split streams and exit codes verified (`exit 7`, `exit 9`).
- Guest commands available through the bridge: `pm path`, `wm size` (1280x720), `dumpsys activity activities` (`mResumedActivity`), `am`, `input`, `getprop`, `screencap`.
- 5,000,000-byte random file pushed with mode 0755 in ~1.1–2.9 s: guest `md5sum` matched, mode `-rwxr-xr-x`, pulled back bit-identical. 0-byte files, paths with spaces, mode 0600, and `rm` verified in one `--adb-stdin` session on a single connection.
- `--screencap` → valid 1280×720 PNG; `--pull /system/build.prop` works.
- Window backend validated against the WinForms mock (`check`, `tap`, `swipe`, `key`, `rel`, `click`, `stdin`) and live against the MSI App Player lobby (settings gear opens and closes via guest coordinates; auto viewport `1:33:1024:576`).
- Console selftest: 8/8 pass (discovery, auth, tap, swipe, human swipe, multi-touch stdin, alias fallback, rotation).

---

## Detection and footprint audit

### Static binary

- PE32+ x86-64, 9 sections, no overlay, no Debug/Resource/Security directories, zero TimeDateStamp, no Rich header.
- Imports (194): `KERNEL32` (64), `msvcrt` (88), `USER32` (22), `WS2_32` (14), `ADVAPI32` (2), `WINMM` (2), `IPHLPAPI` (1), `SHELL32` (1).
- No registry APIs, no `CreateProcess`, no `SetWindowsHookEx`, no `VirtualAllocEx` / `WriteProcessMemory` / `CreateRemoteThread`.
- No URLs, IPs, PDB paths, user paths, or test markers in ASCII or UTF-16 strings; only compiler/toolchain identifiers (`GCC: (GNU) 16.2.0`).
- No temp-file APIs (`GetTempPath`, `GetTempFileName`, `tmpfile`, `_tempnam`) — the tool never writes to `%TEMP%`.
- Sockets are used only by the channel you invoke: window input opens zero sockets; bridge flags connect only to `127.0.0.1:<--adb-port>` (default 5555); console discovery refuses adb ports (5037, 5555, 5557) and probes only even console ports 5554–5584.

### Runtime footprint

Bridge run (`--shell "sleep 6"`):

- 4 threads, 105 handles, ~6.6 MB working set.
- 22 loaded modules: `RyX.exe` + 21 stock `C:\Windows\System32` DLLs; no non-system modules.
- Network: 0 UDP; one loopback TCP connection `127.0.0.1:<ephemeral> → 127.0.0.1:5555`.
- Children: only Windows' own `conhost.exe` when launched without a console; no background processes left after exit.

### Host traces

- Windows Defender (real-time on, signatures 1.467.146.0): custom scan of the final binary → `found no threats`; zero detections; zero Defender Operational-log mentions.
- Registry: UserAssist 0, MuiCache 0, `HKCU\...\Explorer` recursive search 0 hits.
- Event logs: Application/System 0 hits; Security 4688 (process creation) not audited on this host.
- Files: `%TEMP%` and `C:\Windows\Temp` untouched by the tool; BlueStacks logs (3 files) 0 hits; port 5037 closed and no `adb`/`tadb` processes when the emulator's ADB is off.
- `C:\Windows\Prefetch\RYX.EXE-*.pf` is created by Windows on launch (normal OS behavior; requires elevation to delete and reappears on next run).
- PowerShell's own ScriptBlock/Operational logging records command lines that mention `RyX` when you invoke it *from PowerShell*. Launch from `cmd.exe`, a `.bat`, or Explorer to keep PowerShell logs clean.

### Guest traces

- `logcat` grep for transport markers (`shell,v2`, gate prefix, base64 decode, pushed names) → 0 hits.
- BlueStacks host logs → 0 hits.
- `/data/local/tmp` restored to baseline after tests.
- Guest baseline untouched (engine defaults, not changed by RyX): `ro.debuggable=1`, `ro.secure=0`, SELinux Disabled, `init.svc.adbd=running`, `settings get global adb_enabled` → `null`.

### Anticheat context

Free Fire's ACE stack (`libanogs.so` + `libanort.so`) operates entirely inside the guest process: APK hash checks, signing-certificate checks, on-disk `.text` integrity, foreign libraries in the game's `/proc/self/maps`, and server-validated reports. RyX touches none of those: no APK edit, no re-sign, no game-process hook, no injected library, no guest property changes. Window input reaches the guest as ordinary `MotionEvent`/`KeyEvent` streams through BlueStacks' own input pipeline. Bridge commands run as `uid=2000(shell)` and anything pushed or launched inside the guest lives there and is visible to guest-side software while it exists. The transport adds no logs.

---

## Limitations — stated plainly

- The bridge relies on a BlueStacks engine behavior specific to MSI App Player 5.22.75.6322 (5555 stays bound with ADB off and accepts the gated command set). On another build or emulator, `--adb-check` fails cleanly and nothing changes.
- While `RyX.exe` runs it is a normal Windows process; an administrator-level host monitor can see it. UAC elevation is required for window input because the emulator runs elevated.
- The emulator's own fingerprints (model `ASUS_Z01QD`, etc.) make it identifiable as an emulator regardless of how input is delivered.
- Bridge usage is visible inside the guest to the extent of what you do with it: shell commands run as uid 2000, pushed files sit on the guest filesystem, launched binaries run as guest processes.
- Console backend (GameLoop/QEMU) is validated against the mock console in `selftest/selftest.py`, not against a live GameLoop install.
- Windows Prefetch is created on every launch and is outside the tool's control.

---

## Selftest

```powershell
cd "RyX ADB Bypass"
python selftest\selftest.py .\RyX.exe
```

Expected: `ALL SELFTESTS PASSED`.

Window backend mock:

```powershell
powershell -ExecutionPolicy Bypass -File .\selftest\win_mock.ps1 -LogPath .\mock.log -LifeSeconds 60
.\RyX.exe --check --win-title "RyX Test Window"
.\RyX.exe --tap 60 70 --win-title "RyX Test Window"
```

---

## Cleanup

From an elevated prompt:

```powershell
Remove-Item C:\Windows\Prefetch\RYX.EXE-*.pf -Force
```

Optional inside the guest after bridge work:

```powershell
.\RyX.exe --shell "rm -f /data/local/tmp/<your-file>"
```

---

## Final release

- `RyX.exe` — 1,225,216 bytes, built 24 Dec 2026 18:04:12 (MinGW-w64 g++ 16.2.0, static, stripped).
- SHA-256: `14BD0F8742DAE5C11A525C16243F9B4F6CDABD7852ADFDB47988318DF9B7A2C5`
- Checks: console selftest 8/8, window mock all pass, bridge push/pull/screencap/shell pass, Windows Defender custom scan `found no threats`.
