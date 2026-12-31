# MCU2-CarPlay

[简体中文](README.md) | [English](README.en.md)

A **personal fork** of a native Tesla MCU2 CarPlay receiver (upstream: `DooperJ/MCU2-CarPlay` → `AfeiFun/MCU2-CarPlay`, GPL-3.0, see [NOTICE.md](NOTICE.md)).

## Conclusion (2026-12-31)

**Not a good fit for this car; no longer maintained.** On my Model Y 2022 refresh (AMD Ryzen, China region, firmware 2026.26.300.12), wired CarPlay works, but the project's main selling point — **wireless CarPlay — does not work, and the root cause is Bluetooth**. I switched to [allplay-tesla](https://github.com/XiaoMiku01/allplay-tesla) ([my fork](https://github.com/timtangdev/allplay-tesla)), which does wireless on the same car. This repo is no longer maintained or debugged; the code and test notes stay for reference, or for going back to the wired setup.

### Why it does not fit this car (mainly Bluetooth)

1. **The wireless handshake needs Broadcom's BSA Bluetooth stack, which this car does not use.** Wireless CarPlay first hands the phone the hotspot name and password over Bluetooth, and only then does the phone connect to project. This project is written for the Intel MCU2 and talks directly to Broadcom's `bsa_server` over its private protocol (the local socket at `/var/run/bsa_server/`) to do that handshake. This Ryzen head unit's front Bluetooth is a **Qualcomm QCA radio** driven by `btd` + BlueZ (`bluetoothd`); `bsa_server` is installed but kept shut down, with an empty socket. So the wireless code has nothing to connect to and fails. Wired CarPlay goes over USB and skips this Bluetooth handshake, so it works.

2. **Even audio has to bypass CarPlay and go over the car's Bluetooth.** On this car, routing sound through CarPlay makes the iPhone hand calls to CarPlay as well, while the head unit does not play CarPlay's audio during a call — so both sides hear nothing. Music and calls must go over the car's own Bluetooth instead: the phone stays on the cable and connected to Bluetooth, the media source is set to Bluetooth, and voice input has quirks (Amap often says the function is unsupported). It works, but it is always a workaround.

In short, this project's Bluetooth is built for Intel head units and does not match this Ryzen car's Qualcomm stack. allplay-tesla does the opposite — it temporarily switches the front radio to the car's own BlueZ before the handshake, so wireless works on this car.

> [!IMPORTANT]
> **Not the upstream core maintainer's repository**: this is a personal fork used to adapt and document one new vehicle model, for personal use only. It does not represent upstream and does not guarantee compatibility with other vehicles, firmware versions, or regions. Use at your own risk; rooting/modifying the head unit may affect warranty. Debug only while parked on your own vehicle.

> [!NOTE]
> **Tested car**: Tesla **Model Y 2022 refresh (AMD Ryzen V1807F, China region)**, firmware **2026.26.300.12**. Upstream verified Model 3 Intel MCU2 (`2026.26.200.11`); the two platforms are not interchangeable.
>
> **What this fork fixes**:
> - Touch did not respond: the real touchscreen is now found automatically
> - No sound: adapted to the audio system of the newer firmware
> - Music paused by itself, the pause button did nothing, and the play button kept spinning
> - Silent calls, and silent music after a call: sound now goes over the car's Bluetooth, CarPlay is the picture only
> - Fullscreen makes the car cut drive power, so CarPlay always uses the right-side card; the fullscreen and wired-mirroring entries are removed
>
> How sound is routed and why (Chinese): [docs/audio.md](docs/audio.md). Full test notes: [docs/ryzen-300.12-experience.md](docs/ryzen-300.12-experience.md).

## Current status

- Source version: `0.9.4-rc.1`; fixes for Model Y Ryzen `2026.26.300.12` are described above and in `docs/ryzen-300.12-experience.md`.
- **No prebuilt installation package**; build from source (pushing the fork to GitHub triggers Actions).
- **Works**: wired CarPlay video and touch, shifting gears in card mode, music and phone calls.
- **Sound goes over the car's Bluetooth**: keep the phone on the cable and connected to the car's Bluetooth, and choose Bluetooth as the car's media source. Starting with `CARPLAY_AUDIO=1` puts sound back on CarPlay, but calls are then silent.
- **Voice input**: goes over the car's Bluetooth. ChatGPT voice conversations work; Amap hears you but often answers that the function is not supported.
- **Comes back after reversing**: the car closes CarPlay in reverse; it opens again once back in Drive. Can be switched off under Advanced.
- **Does not work**: fullscreen; wireless CarPlay (it needs Broadcom's `bsa_server` Bluetooth stack; this Ryzen car's front Bluetooth is Qualcomm QCA + BlueZ and `bsa_server` is not running — see "Conclusion" above).
- **No Wi-Fi or Premium Connectivity needed**: with sound over Bluetooth, the steering wheel changes tracks and pauses without restrictions.
- **Not tested**: Amap voice guidance and recovery after a head-unit reboot.

`webapp/tesla.carplay/webapp.json` shows the launcher icon only in the China region by default; adjust `regions` for other regions (unverified).

## Feature overview

### CarPlay

- **Wired CarPlay (default)**: connect an iPhone to a front USB data port; no TUN, external adapter, or wireless network is required.
- **Wireless CarPlay (experimental)**: supports "Wired only" and "Prefer wired" modes; when no cable is connected, it connects wirelessly. **Not usable on this car (Ryzen 300.12); see the section below.**
- H.264 / H.265 hardware decoding with 30 / 60 fps options; H.264 at 60 fps is recommended by default.
- H.264 VA-API decoding with direct EGL composition to minimize CPU and memory use.
- Touch input, music, calls; voice input goes over the car's Bluetooth (see Known limitations).
- With sound over CarPlay, the factory media card on the left can show song titles and cover art, and steering-wheel controls can change tracks. Media takeover can be disabled in settings so CarPlay coexists with factory media.
- A native CarPlay icon in the head-unit app launcher, plus a settings panel with Simplified Chinese / English switching.

### Display layout (this fork is card-only)

- Upstream supports fullscreen/card switching; **this fork is fixed to the right-side card** (1180×1040) on Model Y Ryzen 300.12: code forces `fullscreen=false`, and the settings layout option and bottom-right shortcuts are removed.
- Reason: on this firmware fullscreen (via D-Bus or manifest auto-maximize) triggers QtCar drive-rail power off. See test notes.

### P-gear USB wired screen mirroring (upstream feature, not enabled in this fork)

- Upstream feature; this fork removed its UI entries on Model Y Ryzen 300.12 (not enabled). Upstream documentation follows.
- Based on Apple's USB QuickTime (Valeria) protocol, mirroring iPhone video and audio over the same USB cable.
- Reuses the wired CarPlay Lockdown pairing record; entering and leaving mirroring does not require unplugging the cable.
- Supports 60 fps H.264 video and 48 kHz little-endian LPCM audio, with a standalone `qt-mirror-probe` command-line stream diagnostic tool.
- Portrait video is always shown in full. Landscape defaults to "Video" mode; tap the screen to reveal the shortcut bar and switch between "Video / Whole / Fill".
- Mirroring exits automatically when you leave P gear (when gear state can be read), unplug the phone for more than 3 seconds, or choose to exit.
- After unplugging, the remaining picture and audio are cleared immediately. Reconnecting within 3 seconds resumes mirroring.

> **The gear interlock is not an absolute guarantee**: the code only blocks entry when a non-P gear is explicitly detected and exits when it reads that the vehicle has left P gear. If the vehicle is not powered or gear state cannot be read, it falls back to the older permissive behavior. **Exit mirroring manually before driving; do not rely on the automatic interlock.**

### Day/night and media integration

- Reads the head unit's `VAPI_isNighttime` read-only DataValue, falling back to `LOC_solarAngleDayMode` / `GUI_displayMode`, and synchronizes CarPlay dark mode through AirPlay `setNightMode`.
- With sound over CarPlay (`CARPLAY_AUDIO=1`), takes over the factory media card and steering-wheel media controls by default. This can be changed to "Play alongside" in Advanced Settings so steering-wheel controls continue to operate factory media.
- Does not modify car routing or DNS, and does not write files to read-only system partitions.

## Requirements

All of the following are required:

1. **A Tesla head unit with root access and SSH login already available** (this fork tested Model Y 2022 refresh AMD Ryzen / 2026.26.300.12; upstream used Intel MCU2). This repository does not provide a rooting method.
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
| Display mode | This fork is **Card only** (fullscreen option removed; unusable on this firmware) |
| Wired screen mirroring | Entry removed in this fork (upstream feature, not enabled) |
| Frame rate | 60 fps (default) / 30 fps |
| Video codec | H.264 (recommended) / H.265 (experimental) |
| Paired iPhones | View wired and wireless pairings, and forget them individually or all at once |
| Advanced settings | "When minimized" pause or keep refreshing; "iPhone music playback" take over car media or play alongside |
| Connection status | Current state, phone, link type, resolution, frame rate, codec, and software version |

Changing display size, frame rate, or codec reconnects the phone. Connection mode and media-panel options may also take effect immediately.

### Shortcut buttons (disabled in this fork)

- Upstream fullscreen “Card” shortcut and card bottom-right “Mirror” entry are removed/disabled in this fork (card-only on this firmware; prevents accidental wired-mirror entry).

### P-gear USB wired screen mirroring (upstream notes; not available in this fork)

Upstream has three entry points (**all removed in this fork; upstream docs kept below**):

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

> **Not usable on this car (Model Y Ryzen `2026.26.300.12`); the steps below are upstream's.**
> The program only talks to Intel head units' `bsa_server` Bluetooth service, while this Ryzen car runs `btd` — `bsa_server` is installed but not running, so pairing fails at the very first step and it stays wired-only.
> The hardware itself could support wireless (the Wi-Fi chip can open a 5 GHz hotspot and the Bluetooth type is in range); the program's Bluetooth layer would have to be rewritten. Another approach (PlaidBox, or a USB Bluetooth adapter) and a pre-test checklist are in [docs/wireless.md](docs/wireless.md) (Chinese) — not tried on the car yet.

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

- **Verified only on a Tesla Model Y 2022 refresh (AMD Ryzen V1807F, China region), firmware `2026.26.300.12`**; other vehicles/platforms (Intel MCU2, etc.), regions, and firmware may be incompatible.
- **Fullscreen is not usable on this firmware**: both the D-Bus `maximizeAppWindow` call and manifest auto-maximize trigger QtCar `Requesting Drive Rail Power Off`; this fork is card-only and removed the fullscreen/wired-mirror UI entries.
- **Voice input only works over the car's Bluetooth**: with sound over CarPlay (`CARPLAY_AUDIO=1`) Amap hears nothing; the cause was not found. While an app records, the car shows its phone-call window, which is normal. The car's own voice button belongs to Tesla and is not intercepted.
- **With sound over CarPlay, media buttons in the car are limited without Wi-Fi and Premium Connectivity**: the car refuses play and track changes with a pop-up, and the pause button does nothing. The music itself keeps playing. Use the CarPlay screen, or connect the car to Wi-Fi.
- Wireless CarPlay does not work on this car (stays `WiredOnly`): the program only supports `bsa_server`, this car runs `btd`. On Intel head units, upstream also notes calls/Siri/sleep-wake are not fully verified.
- After a cold reboot `/run` is cleared and `start-carplay.sh` must be re-run manually (icon/process/connection); this cold-reboot scenario is not finally tested.
- When shifting into reverse, Tesla QtCar may destroy the CarPlay WebApp window; after returning to P/D, tap the CarPlay icon again manually.
- The P-gear interlock depends on `/usr/local/bin/lv` reading `VAPI_shiftState` / `VAPI_gear`; unknown gear state falls back to permissive behavior and cannot replace driver judgment.
- Wired mirroring uses a private USB QuickTime protocol (not enabled in this fork); future iOS or firmware updates may break compatibility.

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
