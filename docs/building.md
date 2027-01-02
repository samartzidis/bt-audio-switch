# Building

## One-time setup

Requires `git` and CMake 3.25+ on PATH. Then run:

```powershell
.\setup-pico.ps1                # add -WithOpenOCD for debugging with a probe
```

This installs the pinned Pico SDK and build tools into `C:\pico`, with one folder per version so other projects can share them. Downloads are checked against pinned SHA-256 hashes, and the SDK clone against a pinned commit. Nothing is added to PATH and no environment variables are set. `CMakePresets.json` points CMake at these folders directly. If the folders are already there, as for magicstick, the script leaves them alone.

| Component | Version |
|---|---|
| pico-sdk (with BTstack, cyw43-driver) | 2.3.1 |
| Arm GNU toolchain | 15.2.Rel1 |
| picotool, pioasm | 2.3.1 |
| Ninja | 1.13.2 |

No pico-extras: the I2S output is this project's own PIO program (`src/audio/i2s_out.pio`).

To upgrade, change the versions in `setup-pico.ps1` and the matching `C:/pico/...` paths in `CMakePresets.json`, `.vscode/launch.json` and `.vscode/tasks.json`.

## Build

```powershell
cmake --preset debug   ; cmake --build --preset debug
cmake --preset release ; cmake --build --preset release
```

Output goes to `build/debug` or `build/release`. Release file names include the version, e.g. `audio-switch.0.1.<N>+release.<sha>.uf2`. The major and minor version are in `version.cmake`. `<N>` is the git commit count, or 0 before the first commit. In VS Code, CMake Tools picks up the presets.

Pins and the values you may want to change (switch-off delay, silence threshold, default volume, built-in presets) are in `src/board.h`.

## Host tests

```sh
sh tests/run_tests.sh     # from WSL or Linux, needs g++
```

These test `power_ctrl` (when the relay switches), `button` (debounce, short, long and very long press), `audio/dsp` (equalizer response, width, leveller, limiter), `settings` (commands, saving), `device_names`, `usb_drive` (its contents) and `usb_audio` (buffering, and how fast the computer should send). Keep these modules free of Pico SDK dependencies.

## Flashing and serial console

- **First flash:** hold BOOTSEL while plugging in the Pico, then copy the `.uf2` to the RPI-RP2 drive, or run `picotool load -x <file>.uf2`.
- **Debug builds** have a console on the Pico's own USB port, as a USB serial (CDC) device: open its COM port in any terminal (the baud rate doesn't matter). At boot the firmware waits up to 2 s for a terminal, so the startup log isn't lost. To use UART0 with a USB-serial adapter instead (GP0 = TX, GP1 = RX, 115200 baud), configure with `cmake --preset debug -DDEBUG_STDIO=uart`.
- **Reflashing a debug build:** the **Upload** task runs `picotool load -f -x`, which reboots a running debug build into BOOTSEL over USB by itself. Esc in the console does the same.
- Single-key console commands:

  | Key | Action |
  |---|---|
  | Esc | Reboot into BOOTSEL |
  | `p` | Open the 2-minute pairing window (same as a single click of the button) |
  | `d` | Disconnect the current Bluetooth source and pause reconnecting to the preferred device (same as a long press) |
  | `f` | Forget all pairings and disconnect the current source (same as holding the button 10 s) |
  | `s` | Status: relay, connection, preferred device, volume, audio underruns, and the load of core 1 since the last status |
  | `e` | Next sound preset, until a source connects |
  | `b` | Equalizer benchmark: the time to process one 5.8 ms output buffer. The console pauses briefly |

- **Release builds** have no console, but use the same USB serial port for the settings page, so they can be reflashed over USB in the same way.
- **USB drive:** the firmware contains `web/audio-switch.html` and shows it on a read-only drive, so rebuild and flash after changing the page. While working on it, open the file from `web/` directly. Debug builds with `DEBUG_STDIO=uart` have no USB, so no drive or speaker either.
- **Settings commands** also work in a terminal, in both kinds of build: lines starting with `@`, such as `@get`. They are listed in `src/settings.h`.
- Debug builds are compiled for debugging (`-Og`), so their load figures are higher than a release build's.
- Pairings (link keys) are kept in the last two flash sectors (BTstack's flash bank). Flashing a UF2 doesn't touch them, so they survive firmware updates. Use `f` to clear them.
