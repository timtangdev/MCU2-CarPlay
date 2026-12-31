# MCU2-CarPlay

[简体中文](README.md) | [English](README.en.md)

A native CarPlay receiver running directly on a Tesla Intel MCU2 head unit. An iPhone connects through the car's USB port without an external CarPlay adapter or browser-based screen mirroring. Experimental wireless CarPlay is optional, and wired screen mirroring can use the same USB cable while the vehicle is parked.

> **Origin notice**
>
> This project was originally forked from [DooperJ/MCU2-CarPlay](https://github.com/DooperJ/MCU2-CarPlay) and is now maintained independently by [AfeiFun](https://github.com/AfeiFun). Both the upstream project and this repository are released under GPL-3.0. See [NOTICE.md](NOTICE.md) for origin and third-party acknowledgements.
>
> This repository adds full-screen/card layout switching, P-gear USB wired screen mirroring, day/night synchronization with the car, and stability and recovery improvements for mirrored audio and video. The upstream project is not responsible for these changes.

> [!IMPORTANT]
> **AI operation notice**: Use **DeepSeek** for operations involving this repository. Other models may trigger safety review or false-positive blocks.
>
> **Warranty disclaimer**: This is a personal experimental project. It is **not recommended for vehicles that are still under warranty**, because rooting and modifying the head unit may affect or void the vehicle warranty. Use it only on your own vehicle while parked, and proceed at your own risk.

> [!WARNING]
> This is a personal experimental project with no affiliation with or certification from Apple or Tesla. The program runs as root on the head unit and may affect the center display, Bluetooth, Wi-Fi, audio, and warranty coverage. Install and debug it only while parked, at your own risk.

> [!CAUTION]
> **Tested environment and model/firmware limits (read first)**
> - This fork's additional real-car testing was done on: **Tesla Model Y (China region), AMD Ryzen Embedded V1807F, firmware 2026.26.300.12**. This is **not** the upstream-verified Intel MCU2 environment. Other vehicles, chip platforms (Intel MCU2 vs AMD Ryzen), firmware versions, and regions are unverified — confirm your own head unit first; proceed at your own risk.
> - **Do not use fullscreen on firmware 2026.26.300.12**: both an app-initiated `maximizeAppWindow` call and webapp.json `appWindowDefaultOpensToMaximized: true` make QtCar log `Requesting Drive Rail Power Off, App wants to Maximize while vehicle is parked` and power off the drive rail (dropping out of P/drive state; reproduced multiple times).
> - Therefore this fork on Ryzen 300.12 is **card-only**: the code forces `fullscreen=false`, the settings panel removes the Layout (fullscreen/card) and Wired mirroring entries, and the card bottom-right quick shortcut is disabled.
> - Another cause of “shifts back to P”: **driver door open or seatbelt unbuckled** triggers Tesla auto-park (`DI_a166_driverLeft` / `EPBL_a195_parkForDriverIsLeaving`), unrelated to CarPlay.
> - Detailed test logs and commands: [docs/ryzen-300.12-experience.md](docs/ryzen-300.12-experience.md).

## Current status

- Source version: `0.9.4-rc.1`, with the independently maintained full-screen, wired mirroring, and day/night synchronization changes in this repository.
- This repository **does not include a prebuilt installation package**; build it from source.
- See [CHANGELOG.md](CHANGELOG.md) for upstream release history. New features maintained by this repository are described in this README.
- Main real-vehicle verification has been performed in the following environment. Other vehicles, firmware versions, and regions are unknown:

| Item | Verified environment |
|---|---|
| Vehicle | Tesla Model 3 Performance, Intel MCU2 (Atom A3950, `x86_64`) |
| Firmware | China region `2026.26.200.11` |
| Runtime libraries | glibc 2.41, FFmpeg 6 (`libavcodec.so.60`), OpenSSL 3 |
| iPhone | Wired CarPlay, experimental wireless CarPlay, and USB wired mirroring |

`webapp/tesla.carplay/webapp.json` shows the launcher icon only in the China region by default. Other regions must adjust `regions` themselves; this has not been verified.

## Feature overview

### CarPlay

- **Wired CarPlay (default)**: connect an iPhone to a front USB data port; no TUN, external adapter, or wireless network is required.
- **Wireless CarPlay (experimental)**: supports "Wired only" and "Prefer wired" modes; when no cable is connected, it connects wirelessly.
- H.264 / H.265 hardware decoding with 30 / 60 fps options; H.264 at 60 fps is recommended by default.
- H.264 VA-API decoding with direct EGL composition to minimize CPU and memory use.
- Touch input, music, calls, and Siri microphone support, with warnings when the microphone is muted or a call is using the car's factory Bluetooth instead of CarPlay.
- The factory media card on the left can show song titles and cover art, and steering-wheel controls can change tracks. Media takeover can be disabled in settings so CarPlay coexists with factory media.
- A native CarPlay icon in the head-unit app launcher, plus a settings panel with Simplified Chinese / English switching.

### Full-screen layout and shortcuts

- The canvas is fixed at 1920×1200 (16:10) and supports:
  - **Full screen**: maximized, with the picture filling the area below Tesla's top and bottom bars;
  - **Card**: a 1180×1040 card on the right side.
- The "Display mode" setting is saved to `settings.properties` and synchronized to `appWindowDefaultOpensToMaximized` in `webapp.json`, so the next launch opens in the same mode.
- In full screen, tapping the original bottom-right position reveals the auto-hidden "Card" shortcut. Tapping it again switches back to the card layout.
- In card mode, a hidden "Mirror" entry remains at the bottom-right corner. Tap the corner to reveal it, then tap it to enter wired screen mirroring.

### P-gear USB wired screen mirroring

- Based on Apple's USB QuickTime (Valeria) protocol, mirroring iPhone video and audio over the same USB cable.
- Reuses the wired CarPlay Lockdown pairing record; entering and leaving mirroring does not require unplugging the cable.
- Supports 60 fps H.264 video and 48 kHz little-endian LPCM audio, with a standalone `qt-mirror-probe` command-line stream diagnostic tool.
- Portrait video is always shown in full. Landscape defaults to "Video" mode; tap the screen to reveal the shortcut bar and switch between "Video / Whole / Fill".
- Mirroring exits automatically when you leave P gear (when gear state can be read), unplug the phone for more than 3 seconds, or choose to exit.
- After unplugging, the remaining picture and audio are cleared immediately. Reconnecting within 3 seconds resumes mirroring.

> **The gear interlock is not an absolute guarantee**: the code only blocks entry when a non-P gear is explicitly detected and exits when it reads that the vehicle has left P gear. If the vehicle is not powered or gear state cannot be read, it falls back to the older permissive behavior. **Exit mirroring manually before driving; do not rely on the automatic interlock.**

### Day/night and media integration

- Reads the head unit's `VAPI_isNighttime` read-only DataValue, falling back to `LOC_solarAngleDayMode` / `GUI_displayMode`, and synchronizes CarPlay dark mode through AirPlay `setNightMode`.
- Takes over the factory media card and steering-wheel media controls by default. This can be changed to "Play alongside" in Advanced Settings so steering-wheel controls continue to operate factory media.
- Does not modify car routing or DNS, and does not write files to read-only system partitions.

## Requirements

All of the following are required:

1. **An Intel MCU2 head unit with root access and SSH login already available.** This repository does not provide a rooting method.
2. **MFi certificate and private key**: provide your own `certificate.p7b` and `identity.pk8`; these files are not distributed with this repository.
3. **Build environment**: Ubuntu 24.04 x86_64 (or a Docker container with matching libraries). macOS / Windows can be used to transfer files and control the car, but binaries built in a non-matching environment will not run on the head unit.

The program accesses USB, touch, audio, Bluetooth, Wi-Fi, and the X11/EGL stack. Make sure the vehicle is parked before installing.

## Building from source

The head unit's runtime library versions are fixed, so **Ubuntu 24.04 x86_64** is required. On an Apple Silicon Mac, use `docker run --platform linux/amd64 ubuntu:24.04`, or run the same commands on Linux / WSL.

Install dependencies:

```bash
sudo apt-get update
sudo apt-get install -y --no-install-recommends \
  build-essential cmake pkg-config rsync openssh-client \
  libssl-dev libasound2-dev libopus-dev \
  libavcodec-dev libavutil-dev libswresample-dev \
  libva-dev libx11-dev libxext-dev libegl-dev libgles-dev \
  libfreetype-dev fonts-noto-cjk
```

Configure, build, and run the offline tests:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
```

Generated programs are placed in `build/`:

| File | Purpose |
|---|---|
| `carplayd` | Main program: CarPlay, display settings, USB mirroring, day/night synchronization |
| `carplay-shell` | Native X11 placeholder shell that replaces the roughly 182 MB blank Chromium window |
| `qt-mirror-probe` | USB QuickTime mirroring stream diagnostic tool, not included in the installation package |

`deploy/package.sh` checks `libavcodec.so.60`, OpenSSL 3, `GLIBC_2.41`, and `GLIBCXX_3.4.33`; it fails immediately on a version mismatch.

The repository keeps `.github/workflows/build.yml`: when GitHub Actions is enabled, every push builds, runs tests, and uploads an artifact; only a matching `v<version>` tag creates a Release. Local builds remain the primary workflow for now.

## Installing on the head unit

### Option A: deploy directly from the development machine

Put MFi credentials in a directory ignored by Git:

```text
identity/offline-mfi/certificate.p7b
identity/offline-mfi/identity.pk8
```

After building, run:

```bash
./deploy/install-to-car.sh root@<head-unit-address>
```

The script uploads binaries, scripts, and WebApp configuration over SSH/rsync, verifies SHA-256, and installs to `/home/thirdparty/carplay/`. It does not start the program automatically. Supported environment variables:

```bash
BWLIMIT=40 ./deploy/install-to-car.sh root@<head-unit-address>    # limit upload speed to 40 KB/s
WAIT_ONLINE=900 ./deploy/install-to-car.sh root@<head-unit-address> # wait up to 900 seconds for the head unit to come online
```

Then log in to the head unit and start it:

```sh
ssh root@<head-unit-address> 'sh /home/thirdparty/carplay/scripts/start-carplay.sh'
```

### Option B: build a package and upload it

```bash
./deploy/package.sh
# Output: dist/MCU2-CarPlay-0.9.4-rc.1.tar.gz
```

Copy the package, `certificate.p7b`, and `identity.pk8` to `/tmp/carplay/` on the head unit:

```sh
ssh root@<head-unit-address> 'mkdir -p /tmp/carplay && chmod 700 /tmp/carplay'
scp dist/MCU2-CarPlay-0.9.4-rc.1.tar.gz certificate.p7b identity.pk8 \
  root@<head-unit-address>:/tmp/carplay/
```

If `scp` reports `subsystem request failed`, retry with `-O`. Log in to the head unit, install, and start:

```sh
cd /tmp/carplay
tar -xzf MCU2-CarPlay-0.9.4-rc.1.tar.gz
sh MCU2-CarPlay/install.sh
sh /home/thirdparty/carplay/scripts/start-carplay.sh
```

Clean up temporary files immediately after installation so the private key does not remain in `/tmp`:

```sh
rm -rf /tmp/carplay
```

### First launch and cold reboot

- On first launch, the CarPlay icon is registered in the head-unit launcher. **The center display will go black for about 10 seconds**; do not perform this while driving.
- The program copies executables from `/home/thirdparty/carplay` to `/run/thirdparty/carplay` before running them. `/home` and `/var` are mounted `noexec`; do not run binaries directly from the persistent directory.
- After a cold reboot of the head unit, run `start-carplay.sh` again to restore the icon and running processes. Pairing records, settings, and MFi credentials are kept in `/home/thirdparty/carplay/state` and `/home/thirdparty/carplay/mfi`.
- If the icon or `webapp.json` changes, use:

```sh
sh /home/thirdparty/carplay/scripts/start-carplay.sh --refresh-icon
```

### Upgrade and rollback

- Reinstall with a newer package or run `install-to-car.sh` again. Existing MFi credentials are kept when no new credentials are supplied.
- The installer saves the previous `bin/` and `scripts/` under `/home/thirdparty/carplay/previous/`.
- To roll back, copy `previous/bin` and `previous/scripts` back to `/home/thirdparty/carplay/`, then run `start-carplay.sh` again.
- If the upgrade changes `webapp.json` or launcher configuration, run `start-carplay.sh --refresh-icon` once.

## MFi credentials

An iPhone only accepts a device that can present a valid MFi accessory certificate and sign with the corresponding private key:

| File | Contents |
|---|---|
| `certificate.p7b` | MFi accessory certificate (DER) |
| `identity.pk8` | Corresponding EC P-256 private key (PKCS#8) |

**This repository and its build artifacts do not contain any certificate or private key.** The filenames and formats match [DashPlay](https://github.com/yizhixiaoheigou/DashPlay). If you already have valid credentials, place them in a local `identity/offline-mfi/` directory, which is excluded by `.gitignore`.

Missing or malformed credentials cause the installer or `carplayd` to report `No usable MFi credentials` and exit. Never commit `certificate.p7b`, `identity.pk8`, or any pairing key to Git.

## Usage

### Wired CarPlay

1. Open **CarPlay** from the head-unit app launcher.
2. Connect an iPhone to a front USB port with a data-capable USB cable.
3. Unlock the iPhone, tap "Trust" in the prompt, and enter the passcode.
4. The phone pairing is saved after the first connection; later connections only require plugging in the cable.

### Display settings

Tap "Settings" in the upper-right corner to open the settings drawer. The interface can be switched between Simplified Chinese and English; tap "Save & Apply" after making changes. Main options:

| Setting | Options and notes |
|---|---|
| Language | Simplified Chinese / English, defaults to Simplified Chinese; the interface switches immediately after saving |
| Connection | **Wired only** (default) / **Prefer wired** (connect wirelessly when no cable is connected) |
| Display size | Largest, Larger, Default (recommended), Smaller, Smallest; changing this makes the phone renegotiate the picture size |
| Display mode | **Full screen** (default, maximized window) / **Card** (right-side card); synchronized as the WebApp default open mode |
| Wired screen mirroring | Start or stop P-gear USB wired mirroring |
| Frame rate | 60 fps (default) / 30 fps |
| Video codec | H.264 (recommended) / H.265 (experimental) |
| Paired iPhones | View wired and wireless pairings, and forget them individually or all at once |
| Advanced settings | "When minimized" pause or keep refreshing; "iPhone music playback" take over car media or play alongside |
| Connection status | Current state, phone, link type, resolution, frame rate, codec, and software version |

Changing display size, frame rate, or codec reconnects the phone; switching full-screen/card mode does not disconnect it. Connection mode and media-panel options may also take effect immediately.

### Full-screen, card, and shortcut buttons

- **Full-screen CarPlay**: the "Card" pill is shown in the bottom-right corner for about 4 seconds. After it hides, tap the original bottom-right position to show it again, then tap it to switch to the card layout and save the preference.
- **Card CarPlay**: the "Mirror" entry is hidden by default. Tap the bottom-right corner to reveal it, then tap it to enter P-gear wired screen mirroring.
- **During mirroring**: tap the picture to show "Exit mirroring" and, in landscape, the display mode button. They hide after about 4 seconds. Tap the picture again to change display mode.
- Shortcut positions avoid Tesla's bottom bar and align horizontally with the CarPlay dock row.

### P-gear USB wired screen mirroring

There are three entry points:

1. "Wired mirroring" at the top of the waiting page;
2. "Display settings → Wired mirroring → Start";
3. The hidden "Mirror" entry at the bottom-right corner in card mode.

Before starting, confirm:

- The vehicle is in **P gear**;
- The iPhone is connected with the same cable and is unlocked;
- The phone trusts the head unit; mirroring uses the same pairing record as wired CarPlay;
- No call or other important operation is in progress.

Once mirroring starts, the program pauses USB CarPlay and wireless workflows, reads the Apple USB QuickTime audio/video stream, and renders it in the 1920×1200 window. Picture modes:

- **Portrait**: shown in full with aspect ratio preserved and black bars on the sides;
- **Landscape · Video (default)**: zooms the center 16:9 video area and crops the phone UI bars on the sides;
- **Landscape · Whole**: preserves the entire landscape phone screen;
- **Landscape · Fill**: fills 1920×1200 and crops part of the content on the sides.

In landscape, the "Video / Whole / Fill" button cycles in that order to the left of "Exit mirroring". Exiting mirroring or restarting the program returns to the default "Video" mode.

Ways to exit:

- Tap the picture, then tap "Exit mirroring" in the bottom-right corner;
- Open settings and tap "Exit";
- Leave P gear (only when a non-P gear is successfully read);
- Unplug the phone for more than 3 seconds.

Exit and disconnect behavior:

- A normal exit restores the previous full-screen/card layout and wireless state without unplugging the cable;
- Unplugging the phone immediately clears residual video and audio, and after about 3 seconds shows "iPhone unplugged. Returning to CarPlay.";
- If the cable only came loose, reconnecting within 3 seconds resumes mirroring;
- Residual mirroring state is cleared through a USB port reset when exiting or reconnecting.

Single-iPhone mirroring, portrait/landscape switching, pause/resume audio, and unplug recovery have been verified. **iPad mirroring has not been verified**, and the audio clock may still drift under extreme stalls; use `qt-mirror-probe` to capture data for diagnosis if problems occur.

### Day/night mode synchronization

After startup, `carplayd` polls read-only head-unit DataValues about every 1.5 seconds:

1. `VAPI_isNighttime`;
2. Fall back to `LOC_solarAngleDayMode` when unavailable;
3. Fall back to `GUI_displayMode` if still unavailable.

On state changes, it notifies the current CarPlay session through AirPlay `setNightMode`; the current state is also sent when a new session starts. This feature does not modify the head-unit theme or write head-unit configuration.

### Wireless CarPlay (experimental)

1. Park the car, choose "Prefer wired" under "Display settings → Connection", and save.
2. On the settings page, tap "Add / Start" under "Add wireless iPhone".
3. Select the car's name in the iPhone Bluetooth list and verify the pairing code.
4. Later, it connects wirelessly automatically when no cable is connected, and prefers the cable when one is connected.

Requirements and notes:

- The head unit's **Wi-Fi switch must be on**, but it does not need to join an external Wi-Fi network. When Wi-Fi is off, the waiting page offers "Turn on Wi-Fi".
- The iPhone must not also be paired with the car's factory Bluetooth; both use the same Bluetooth address and overwrite each other's keys. If a conflict is detected, the program asks you to forget the pairing on both the car and the iPhone first.
- The head unit can stay connected to an external 5 GHz/2.4 GHz Wi-Fi network; the CarPlay hotspot follows the channel automatically. 5 GHz is usually smooth, while 2.4 GHz may drop frames; switching between 5 GHz and 2.4 GHz interrupts CarPlay for about 10–20 seconds before recovery.
- Before first using Bluetooth, the program temporarily relaxes the head-unit Bluetooth service's seccomp sandbox through `bsa-dg-overlay.sh` and restarts the Bluetooth service once. This patch does not roll back automatically and is not removed by switching back to "Wired only"; run `bsa-dg-overlay.sh revert` or reboot the head unit to restore it.
- Version 0.9.4-rc.1 fixes music packet loss and dropouts while scanning Wi-Fi in the background. **Wireless calls and more complex combinations have not yet been thoroughly verified in a real vehicle.**
- After the phone answers, a persistent hotspot is created and temporary firewall rules are added; stopping the program or switching back to wired-only closes the hotspot.

## Stopping, uninstalling, and restoring stock behavior

Run the following commands as root on the head unit:

```sh
cd /home/thirdparty/carplay/scripts

sh stop-carplay.sh                  # stop the program and keep the launcher icon
sh stop-carplay.sh --umount-icon    # stop and remove the icon (center display goes black for about 10 seconds)
sh bsa-dg-overlay.sh revert         # revert the Bluetooth sandbox patch (only needed after using wireless)
```

For a complete uninstall, run the commands above and then delete:

```sh
rm -rf /home/thirdparty/carplay
```

This directory contains MFi credentials, pairing records, settings, and the previous-version backup. The program does not write to read-only system partitions; the launcher icon and Bluetooth patch are runtime overlays that disappear after a head-unit reboot.

## Logs and troubleshooting

### Log locations

- Main log: `/run/thirdparty/carplay/carplayd.log` (rotated to keep recent runs)
- Startup log: `/tmp/start-carplay.out`
- Live view: `tail -f /run/thirdparty/carplay/carplayd.log`
- Debug launch:

```sh
sh /home/thirdparty/carplay/scripts/start-carplay.sh --debug
```

Collect a diagnostic bundle (last 6 hours by default; in-memory logs are lost after a head-unit reboot, so collect them first):

```sh
sh /home/thirdparty/carplay/scripts/collect-logs.sh
```

The script packages CarPlay, Wi-Fi, Bluetooth, networking, and audio logs into `/run/thirdparty/carplay/carplay-logs-*.tar.gz`. It tries to redact keys, passwords, hotspot names, and most addresses, but device names may remain; review the bundle before sharing it publicly.

### USB mirror stream diagnostic tool

`qt-mirror-probe` is not included in the installation package. It can be uploaded separately from the build machine to `/run` on the head unit:

```sh
scp build/qt-mirror-probe root@<head-unit-address>:/run/qt-mirror-probe
ssh root@<head-unit-address> '/run/qt-mirror-probe --seconds 10 --debug \
  --dump /run/qt.dump --pcm /run/qt.pcm'
```

Available options:

```text
--seconds N        Number of seconds to capture (0 = run until Ctrl-C)
--pairings DIR     Lockdown pairing directory, default /home/thirdparty/carplay/state/pairings
--dump FILE        Dump AVCC and video access units
--pcm FILE         Dump raw LPCM audio from the phone
--debug            Verbose logging
```

### Common issues

**There is no CarPlay in the app launcher**

Run `sh /home/thirdparty/carplay/scripts/start-carplay.sh --refresh-icon`. Outside the China region, also adjust `regions` in `webapp.json` first.

**Error: `No usable MFi credentials`**

`certificate.p7b` and `identity.pk8` are missing, do not match, or have an invalid format.

**Nothing happens after plugging in the cable**

Confirm that the cable supports data transfer, the phone is unlocked, and "Trust" has been tapped. Unplug and reconnect once.

**The message "Remove car pairing" appears**

The phone is still paired with the car's factory Bluetooth, which can break CarPlay or wireless connections. Forget the device on both the car's Bluetooth settings and the iPhone's Bluetooth settings, then retry.

**The message "Pairing needed" appears**

The phone has lost the Bluetooth key. Forget the car in the iPhone Bluetooth list if it is still listed, then tap "Pair again".

**The message "CarPlay not allowed" appears**

Allow this car under iPhone "Settings → General → CarPlay". If it is not listed, pair once more.

**The head unit cannot find Wi-Fi**

Wireless implementations in 0.9.1 and earlier may cause this problem; update and reboot the head unit once. If the current version misbehaves, run `sh bsa-dg-overlay.sh revert` and reboot first.

**Cannot enter or exit wired mirroring**

Confirm the vehicle is in P gear, the phone is unlocked, and the cable is connected; tap the picture to make "Exit mirroring" appear again. If it is still unresponsive, restart `carplayd` (settings and pairings are preserved).

**Want to return to the previous version**

Copy `/home/thirdparty/carplay/previous/bin` and `previous/scripts` back to `/home/thirdparty/carplay/`, then run `start-carplay.sh`.

## Known limitations

- Verified only on a China-region Model 3 with Intel MCU2 running `2026.26.200.11`; other regions and firmware may be incompatible.
- When shifting into reverse, Tesla QtCar may destroy the CarPlay WebApp window; after returning to P/D, tap the CarPlay icon again manually.
- Wireless CarPlay calls, Siri, sleep/wake, and complex network switching have not been thoroughly verified.
- The P-gear interlock depends on `/usr/local/bin/lv` reading `VAPI_shiftState` / `VAPI_gear`. If the vehicle is not powered or the read fails, it may return unknown and allow mirroring; it cannot replace driver judgment.
- iPad USB mirroring has not been verified.
- Wired mirroring uses a private USB QuickTime protocol; future iOS or head-unit firmware updates may break compatibility.
- Mirroring audio handling covers pause/resume, clock drift, and buffer overflow, but not every exceptional network/audio scenario.

## Security notes

- `carplayd` runs as root and accesses USB, touch, audio, Bluetooth, Wi-Fi, and the graphics stack.
- The AirPlay pairing code is fixed at `3939`; the Lockdown TLS connection currently does not verify the peer certificate and should be used only in a trusted in-vehicle environment.
- MFi private keys, pairing keys, and Bluetooth keys are stored in `/home/thirdparty/carplay`. Private keys and pairing files are readable only by root, but **do not publish the entire directory**.
- **Do not** modify the program to probe Delphi USB devices (`2996:*`): out-of-range descriptor requests can reset the car's USB hub. Do not repeatedly reset USB ports either, or the head unit will report a USB device fault.
- Do not expose this program to the public internet, and do not use it on vehicles you do not own or devices you are not authorized to access.

## Directory layout

```text
src/          Main program: USB, networking, iAP2/Lockdown, AirPlay, QuickTime mirroring, video, audio, input, UI, Tesla integration
deploy/       Build checks, packaging, installation, start/stop, icon registration, and Bluetooth patch scripts
webapp/       Head-unit launcher icon, configuration, and localized strings
assets/       Icons, placeholder covers, and screenshots
tests/        Offline tests for protocol, UI, media, wireless, links, and QuickTime mirroring
third_party/  lwIP 2.2.0 (only files required for compilation)
```

## License and acknowledgements

This repository is released under [GPL-3.0](LICENSE). See [NOTICE.md](NOTICE.md) for third-party code and license information.

To restate: this project was originally forked from [DooperJ/MCU2-CarPlay](https://github.com/DooperJ/MCU2-CarPlay) and is now maintained independently by [AfeiFun](https://github.com/AfeiFun). CarPlay, iPhone, AirPlay, and MFi are trademarks of Apple Inc.; Tesla is a trademark of Tesla, Inc.

## Related projects

- [AfeiFun/TslaRoot](https://github.com/AfeiFun/TslaRoot): USB root, RootSSH, Tailscale remote access, and OTA blocking toolkit for Tesla Intel MCU2.
- [AfeiFun/MCU2-Hongguo](https://github.com/AfeiFun/MCU2-Hongguo): Native Hongguo Drama client for Tesla Intel MCU2.
