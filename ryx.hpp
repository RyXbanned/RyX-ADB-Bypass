// ryx.hpp — umbrella header. C++17, Windows 10/11, MSVC or MinGW-w64.
// RyX: emulator input + direct ADB bridge.
//   window backend : host -> emulator window (humanized SendInput mouse/keyboard through the
//                    emulator's own native input pipeline, for BlueStacks/MSI App Player and forks)
//   console backend: host -> emulator virtual touchscreen (raw evdev over the classic console)
//   guest bridge   : direct ADB wire protocol to the emulator's loopback bridge (5555) — shell,
//                    push, pull, screencap; no adb.exe, no adb server, no adbkey, no child process
// The input backends never call adb, touch adbd, the guest shell, guest files, or root.
#pragma once
#include "ryx_console.hpp"
#include "ryx_discovery.hpp"
#include "ryx_touch.hpp"
#include "ryx_window.hpp"
#include "ryx_adb.hpp"
