# MCU2-CarPlay 实测经验记录（Tesla AMD Ryzen / 2026.26.300.12）

整理时间：2026-12-31
适用对象：在 **Tesla 2026.26.300.12（INFOZ，AMD Ryzen）** 车机上，基于 `AfeiFun/MCU2-CarPlay` fork 安装、调试验证 CarPlay 的经验。
上游项目：<https://github.com/AfeiFun/MCU2-CarPlay>（fork 自 `DooperJ/MCU2-CarPlay`）
本次使用的 fork：<https://github.com/timtangdev/MCU2-CarPlay>（分支 `main`，基于 `0.9.4-rc.1`）

> ⚠️ 本文是个人实测记录。涉及 root、修改车机运行时挂载，风险自负；仅在驻车（P 档）时操作。

---

## 0. 结论摘要（先看这里）

**适用环境（非常重要）**：Tesla **Model Y**，**AMD Ryzen Embedded V1807F**（x86_64），车机固件 **2026.26.300.12**（中国区），glibc 2.41。上游官方主要验证的是 **Intel MCU2（Atom A3950）+ 较旧固件**；本文的很多结论（尤其“全屏不可用”）**只在这台 Ryzen 300.12 上实测**，其他车型/固件/地区请先自己确认，不要直接套用，风险自负。

1. **推荐/唯一可用形态：有线 CarPlay + 右侧卡片模式**（`fullscreen=false`）。
2. **这台 2026.26.300.12 上全屏不可用，两种方式都实测触发了 drive rail 断电**：
   - 应用发 D-Bus `maximizeAppWindow string:CarPlay boolean:true` → QtCar 打 `Requesting Drive Rail Power Off, App wants to Maximize while vehicle is parked` → `VAPI_driveRailOn=false`、`VAPI_shiftState=<invalid>`。**门全关、安全带系好、驾驶员在座、P 档**条件下依然复现（见 §3.4）。
   - **manifest `appWindowDefaultOpensToMaximized: true`（不发任何 D-Bus）**：QtCar 重启后 CarPlay 以 1920×1200 全屏打开时，QtCar 同样报 `Requesting Drive Rail Power Off...` 并断电（实测 2 次）。所以本 fork 已强制 `fullscreen=false`，并**从设置 UI 移除“全屏/卡片”和“有线投屏”入口、禁用卡片右下角快捷按钮**（防误触）。
3. **“挂 D 自动回 P”还有一个和 CarPlay 无关的原因**：驾驶位车门打开或安全带未系 → Tesla 自动驻车（`DI_a166_driverLeft` / `EPBL_a195_parkForDriverIsLeaving`，“自动驻车以防止溜车｜系紧安全带并关闭车门…”）。关门+系安全带后 P/D/R 正常。
4. **音频**：`browser` PCM + audiod stream `chromium`（`chromium-voice` 为麦克风）；每次 start/stop 先试 `chromium1` 失败是旧的 W 日志噪音，`9da4d85` 起已缓存回退。QtCar 重启/刷新 UI 会外部 `disable chromium`，正在播放的音频会暂时没声，`1d7f664` 起窗口重新可见时会 `reassert_route()` 重新 enable。
5. **触摸**：真正触摸屏是 `/dev/input/event2`（`NVTCapacitiveTouchScreen`），启动脚本已自动探测。
6. **PlaidBox**：`carplay.native` 已从本车卸载（程序目录已删），数据目录 `/opt/games/var/Plugin.carplay.native` 保留（证书/配对记录在，卸载时未勾“清除数据”）；不要同时运行两套 CarPlay；`--umount-icon` / `mount-webapp.sh umount` 依然不要用（会卸掉 PlaidBox 的 merged-webapps bind）。

---

## 1. 车辆与环境事实

| 项目 | 实测值 |
| --- | --- |
| CPU | `AMD Ryzen Embedded V1807F with Radeon Vega Gfx`（x86_64） |
| 内核 | `Linux infoz 5.4.302-INFOZ #1 SMP PREEMPT Tue Jan 1 00:00:00 UTC 1980 x86_64` |
| 固件 | `2026.26.300.12`（`/etc/customer-version`），Buildroot |
| 运行库 | glibc 2.41（crosstool-NG 1.27.0）、`GLIBCXX_3.4.33` |
| 显示/GPU | X11 + EGL 1.5（`AMD Radeon Vega 1 Graphics (radeonsi, raven, ACO)`） |
| 音频架构 | **PipeWire 1.2.2 + WirePlumber**（不是旧版直连 ALSA 的 media1 loop 方案） |
| 车机应用环境 | 已 root，安装 PlaidBox v2.9.9（`/opt/games/usr/appstore`）、Tailscale、PlaidBox 应用（`tailscale.vpn` 等） |
| 远程访问 | Tailscale 主机名 `tesla-car.tailbcfcb9.ts.net`（局域网 IP `192.168.239.77`）；`ssh root@<host>` 可免密登录 |
| MFi 证书 | `certificate.p7b`（607 B，MD5 `1c086dbd6461cf7852e1491d85df1bfe`）、`identity.pk8`（67 B，MD5 `8686bc96c046f7c1cea589d99cb1f225`） |

**兼容性说明**：上游/fork 的 README 只声明验证过 Intel MCU2（Atom A3950）+ 中国区 `2026.26.200.11`。AfeiFun fork 相比 DooperJ 版本去掉了安装脚本里的 Intel Atom 硬检查（`deploy/install.sh` 只检查 `uname -m = x86_64`），源码也没有 CPU 自检，因此 AMD Ryzen 车机可以安装；但属于未官方验证环境，实际以本文实测为准。

---

## 2. 构建与安装流程

### 2.1 编译（本机无 x86_64 Docker 时用 GitHub Actions）

fork 仓库自带 `.github/workflows/build.yml`：`ubuntu-24.04` 上安装依赖、CMake 编译、`ctest`、`deploy/package.sh` 打包 artifact（名字 `package`）。

```bash
# fork + 触发 build（push 到 fork 的 main 即可触发）
gh repo fork AfeiFun/MCU2-CarPlay --clone=false --default-branch-only
gh repo clone timtangdev/MCU2-CarPlay /path/to/MCU2-CarPlay-fork
# 修改后 push：
cd /path/to/MCU2-CarPlay-fork && git push origin HEAD:main

# 查看/等待构建、下载产物
gh run list -R timtangdev/MCU2-CarPlay -L 3
gh run view <RUN_ID> -R timtangdev/MCU2-CarPlay --json status,conclusion
gh run download <RUN_ID> -R timtangdev/MCU2-CarPlay -n package -D ./MCU2-CarPlay-build
# 产物：MCU2-CarPlay-0.9.4-rc.1.tar.gz（约 788 KB）
```

### 2.2 部署到车机

```bash
ssh root@tesla-car.tailbcfcb9.ts.net 'mkdir -p /tmp/carplay && chmod 700 /tmp/carplay'
scp MCU2-CarPlay-0.9.4-rc.1.tar.gz certificate.p7b identity.pk8 \
    root@tesla-car.tailbcfcb9.ts.net:/tmp/carplay/
ssh root@tesla-car.tailbcfcb9.ts.net '
  cd /tmp/carplay && tar -xzf MCU2-CarPlay-0.9.4-rc.1.tar.gz
  sh MCU2-CarPlay/install.sh
  sh /home/thirdparty/carplay/scripts/start-carplay.sh
  rm -rf /tmp/carplay
'
```

- 安装目录：`/home/thirdparty/carplay`（持久；`/home`、`/var` 是 `noexec`，启动脚本会把二进制和证书复制到 tmpfs `/run/thirdparty/carplay` 再运行）。
- 升级时可不传证书（保留 `/home/thirdparty/carplay/mfi` 里已安装的）。
- `install.sh` 会把上一版 `bin/`、`scripts/` 备份到 `previous/`。
- 首次 `start-carplay.sh` 会挂载 `WebApp.tesla.carplay` 菜单图标并重启 `/service/qtcar`（中控黑屏约 10 秒）。
- 运行状态：`/run/thirdparty/carplay/carplayd.log`；pid 文件 `/run/thirdparty/carplay/carplayd.pid`。

### 2.3 启停命令

```bash
# 启动（也用于车机冷重启后恢复 CarPlay 图标和进程；配对/设置/证书持久保留）
ssh root@<car> 'sh /home/thirdparty/carplay/scripts/start-carplay.sh'
# 刷新图标
ssh root@<car> 'sh /home/thirdparty/carplay/scripts/start-carplay.sh --refresh-icon'
# 停止 CarPlay（保留菜单图标）
ssh root@<car> 'sh /home/thirdparty/carplay/scripts/stop-carplay.sh'
# 停止并卸载菜单图标（⚠️ 与 PlaidBox 共存时慎用，见第 4 节）
ssh root@<car> 'sh /home/thirdparty/carplay/scripts/stop-carplay.sh --umount-icon'
```

> 注意：`stop-carplay.sh` 里的 rollback 命令现在会尝试 `disable chromium1` → 失败则 `disable chromium` 再 `disable chromium-voice`（见 commit `0459477`）。

---

## 3. 在 AMD Ryzen / 2026.26.300.12 上发现并修复的 bug

本次在 fork 上提交并部署的修复：

- `391a22a` — `fix: Ryzen/2026.26.300 pipewire audio + touch autodetect`
- `0459477` — `fix: touch device path + stop-carplay chromium fallback`
- 车机持久脚本（`/home/thirdparty/carplay/scripts/start-carplay.sh`）已手动同步为 `/dev/input/event2` 修正版；
  ⚠️ 注意：`391a22a` 的那次 Actions 产物里 start 脚本的触摸路径误写成 `/dev/event2`，已在车机上手动修正并在 `0459477` 源码中改正；以后从 fork 最新代码重新构建即可。

### 3.1 触摸屏幕无反应（已修）

**原代码**：`deploy/start-carplay.sh` 写死 `--touch-dev "/dev/input/event1"`。  
**这台车实际**：

```
/dev/input/event0  Power Button
/dev/input/event1  Video Bus                     ← 不是触摸屏
/dev/input/event2  NVTCapacitiveTouchScreen       ← 真正的触摸屏 (ABS X 0..1920, Y 0..1200)
```

原日志：`I/touch passive touch opened /dev/input/event1 (X=0..0 Y=0..0, NO EVIOCGRAB)`（没有坐标范围，无触摸事件发往 iPhone）。

**修复**：启动脚本按 `/sys/class/input/event*/device/name` 自动查找匹配 `*CapacitiveTouchScreen*|*TouchScreen*|*Touchscreen*` 的 event 节点，找不到才回退 `/dev/input/event1`。

修复后日志：

```
I/touch   passive touch opened /dev/input/event2 (X=0..1920 Y=0..1200, NO EVIOCGRAB)
I/airplay first touch HID sent: (953,912) down=1 event_ready=1
```

### 3.2 音频播放无声（已修）

**原因**：原版硬编码旧固件的 ALSA PCM 名字（`media1_out_loop` / `app_out_media1` / `app_out_media`）和 audiod stream `chromium1`；`2026.26.300.12` 上这些都是不存在的：

```
W/audio snd_pcm_open(media1_out_loop) failed: No such file or directory
W/audio AudiodService.stream(audio-manager, enable chromium1 cabin) failed rc=256
qtcar log: stream_enable:chromium1 is not a valid stream
```

**这台车的实际音频配置**：

- ALSA 配置：`/var/lib/alsa/asound.conf`（同 `/etc/asound-pipewire.conf`），`type pipewire` 节点：
  - 播放：`browser` → `playback_node "browser"`、`browser1` → `browser1`、`browser_card` → `browser-card`（“Tesla Speakers”）
  - 采集：`browser_voice` → `capture_node "browser-voice"`、`browser1_voice`、`browser_card_voice`（“Tesla Microphone”）
  - 另有 `chromium_app` → `chromium-app-fc-in`，`browser_fullscreen` → `browser-fullscreen-fc-in` 等
- audiod（`com.tesla.AudiodService`）有效 stream：**`chromium` → PCM `browser`**（不是 `chromium1`），`chromium-voice` → `browser-voice`；`carplay`、`chromium1` 都是无效 stream。
- 需要路由到喇叭时发：
  ```bash
  dbus-send --system --dest=com.tesla.AudiodService /AudiodService \
    com.tesla.AudiodService.stream \
    string:"audio-manager" string:"enable chromium cabin"
  # 停止：
  dbus-send ... stream string:"audio-manager" string:"disable chromium"
  ```

**修复**：`src/audio/audio_engine.cpp`
- 播放：先按原逻辑试 `media1_out_loop`/`app_out_media1`/`app_out_media`，失败自动回退 `browser` PCM，并记住（`forced_dev`）；
- 路由：`enable/disable chromium1 cabin` 失败自动回退 `enable/disable chromium cabin`。

修复后日志：

```
I/audio enabling AudiodService chromium1/chromium cabin
W/audio AudiodService.stream(audio-manager, enable chromium1 cabin) failed rc=256   ← 无害，自动回退
I/audio opened ALSA device browser (48000Hz 2ch S16_LE, buf=7680 period=1920, media1bridge=0)
I/audio ALSA media1_out_loop unavailable; using PCM browser
```

> ⚠️ 残留：每次启停会先打一条 `chromium1` 失败的 W（功能正常）。`9da4d85` 起已在 `AudioEngine` 里缓存首次失败（`use_chromium1_=false`），只在第一次打一条 W，后续直接使用 `chromium`。
>
> 另：如果外部把 audiod 的 `chromium` 路由关掉（例如 PlaidBox“刷新车机 UI”导致 QtCar 重启，QtCar 启动时发 `audio-manager disable chromium`），而 CarPlay 音频流仍在播放，旧版 `AudioEngine` 的 `route_enabled_` 仍为 true，不会重新 enable → 暂时没声；暂停/播放一次会重新 SETUP 恢复。`1d7f664` 起在 CarPlay 窗口重新可见且音频流 active 时会 `reassert_route()` 重新 enable。

### 3.3 麦克风无声音 / 无法识别（已修）

**原因**：原版 `mic_loop()` 硬编码 `snd_pcm_open("app_in_voice", SND_PCM_STREAM_CAPTURE)`；该 PCM 在 300.12 不存在。这台车对应 `browser_voice`（PipeWire 虚拟源 `Audio/Source/Virtual` 节点 `browser-voice`），但默认没有输入连接——需要 audiod stream `chromium-voice` 把 `voice-card:capture_1` 连到 `browser-voice:input_MONO`。

**修复**：`src/audio/audio_engine.cpp` `mic_loop()`
- 先试 `app_in_voice`；失败则调用
  `run_audiod_stream("audio-manager", "enable chromium-voice cabin")`，
  再打开 `browser_voice`；退出时 `disable chromium-voice`。
- 同时 `start-carplay.sh` 里增加 `export PIPEWIRE_RUNTIME_DIR=/var/run/pipewire`（存在 `/var/run/pipewire/pipewire-0` 时）。
  **没有这个环境变量，ALSA pipewire 插件会 `audio open error: Host is down`。**

修复后日志（Siri/语音识别触发）：

```
I/audio closed on-demand mic browser_voice: 14750 ms, 700800 frames, 730 packets, 0 read errors, peak 93 of 32768
I/main  microphone (speechrecognition) 6 s: level peak -53 dB rms -66 dB, 311 packets, 0 read errors
```

手动验证方法：

```bash
export PIPEWIRE_RUNTIME_DIR=/var/run/pipewire
arecord -D browser_voice -f S16_LE -r 48000 -c 1 -d 1 /tmp/mic.wav
```

手动临时接通麦克风链路（诊断用）：

```bash
pw-link voice-card:capture_1 browser-voice:input_MONO
# 或通过 audiod：
dbus-send --system --dest=com.tesla.AudiodService /AudiodService \
  com.tesla.AudiodService.stream string:"audio-manager" string:"enable chromium-voice cabin"
```

### 3.4 ⚠️ 已确认：本固件（2026.26.300.12）全屏不可用 —— D-Bus 与 manifest 两种方式都会触发 drive rail 断电

**最终结论**：这台车机上**只能用车载右侧卡片模式**；代码已强制 `fullscreen=false`，设置 UI 已移除全屏/有线投屏入口，卡片右下角快捷按钮已禁用。

**方式 A：应用主动 D-Bus `maximizeAppWindow true`（已实测确认）**

- 旧版 `settings.fullscreen=true` 时，`carplayd` 在窗口可见/设置变化时会调用
  `dbus-send ... com.tesla.CenterDisplayDbus.maximizeAppWindow string:CarPlay boolean:<true|false>`（`src/main.cpp` 的 `apply_window_layout`）。
- **控制条件复测（2026-12-30 21:33）**：`VAPI_shiftState=P`、`VAPI_driveRailOn=true`、`VAPI_driverSeatbelt=Latched`、`VAPI_driverPresent=true`、`DOOR_frontDriverDoor=Closed`、卡片窗口可见（1180x1040+740+60）。只发一次 `maximizeAppWindow string:CarPlay boolean:true`，QtCar 立刻输出：

```
21:33:46.907 [CorianderAppView] Fullscreen timer started 15
21:33:46.907 [CorianderAppView] AppView_CarPlay transitioning from: Expanded 4 to: Switching 6
21:33:46.907 [CorianderAppView] Requesting Drive Rail Power Off, App wants to Maximize while vehicle is parked...
21:33:47.075 [DataValueManager] VAPI_driveRailOn now 'false' (was 'true')
21:33:47.102 [CorianderAppView] Drive Rail Powered Off - stopping power off request now that the rails are powered down.
```

  → `VAPI_driveRailOn=false`、`VAPI_shiftState=<invalid>`；约 8 秒后车机自行恢复 `driveRailOn=true`/P（因为我们的新版本不再重发 `true`，所以只断电一次，没有旧版那种循环）。

**方式 B：仅 manifest `appWindowDefaultOpensToMaximized: true`（不发任何 D-Bus，也失败）**

- 修改测试版（`9da4d85`）后设置里选全屏，写入 webapp.json 默认最大化为 true；**代码完全不发 `maximizeAppWindow true`**。手动 `sv restart /service/qtcar` 让 QtCar 重新读取 manifest 后：

```
carplayd: Composite window OPEN 'WebApp.tesla.carplay' 1920x1200 (viewArea=1)
qtcar:    21:49:41.713 [CorianderAppView] AppView_CarPlay transitioning from: Collapsed 0 to: Expanding 6
qtcar:    21:49:41.723 [CorianderAppView] Requesting Drive Rail Power Off, App wants to Maximize while vehicle is parked...
qtcar:    21:49:42.300 [DataValueManager] VAPI_driveRailOn now 'false' (was 'true')
```

  → 回到 P 后窗口再次展开又触发第二次（21:49:58）。说明对 `WebApp.tesla.carplay` 而言，QtCar 自己按 manifest 最大化也会走同一条断电策略。
  （PlaidBox 的 Chromium WebApp `carplay.native` 实测全屏不触发，应该是 QtCar 对 Chromium WebApp 的处理路径不同，不能直接用于我们的原生合成应用。）

**已实现的处理（`9101d38` / `9da4d85` / `1d7f664`）**：
1. 默认卡片（`settings.h` `fullscreen=false`、`webapp.json` `appWindowDefaultOpensToMaximized=false`），并在启动时强制忽略保存的 `fullscreen=true`；
2. 代码永不发 `maximizeAppWindow true`，只保留安全的 `false`（收回卡片）；
3. 设置 UI 移除“全屏/卡片”布局选项与“有线投屏”入口，卡片右下角快捷按钮禁用（防误触进入 P 档 USB 镜像）；
4. 旧版 `fullscreen=true` 配置已清理为 `off`；两份 webapp.json 均为 `false`。

**注意**：不要手改 `settings.properties` 为 `fullscreen=on` 或 webapp.json 为 `true`，否则下次 QtCar 重启/车机重启后 CarPlay 会全屏打开并再次触发断电。

### 3.5 “看不到挡位 / 检测不到钥匙”的真相（不是 CarPlay 主动破坏钥匙）

**现象**：全屏 CarPlay 时看不到挡位条，以为钥匙/挡位坏了。

**实际 DataValues**（`ldvs`）：

```
VAPI_keyfobAuthenticated,false     # 当时钥匙认证未通过
VAPI_keyfobPresent,false
VAPI_driveRailOn,false             # 未上 drive rail，所以无挡位条
GUI_popupViews,KeyAuthPopup        # 车机在弹钥匙认证弹窗（被全屏 CarPlay 盖住）
GUI_ownerHasKey,true
VAPI_shiftState,<invalid>
```

- 车机当时确实在等钥匙认证，KeyAuthPopup 被全屏 CarPlay 遮挡；退出 CarPlay（甚至 `stop-carplay.sh --umount-icon` 重启 QtCar）后，卡片钥匙/手机钥匙认证恢复正常，`VAPI_keyfobAuthenticated` 变 true、`VAPI_driveRailOn` 变 true、`VAPI_shiftState=P`。
- **不是挡位或钥匙硬件坏了，也不是 carplayd 改了钥匙相关配置**（`wireless=0`，未加载蓝牙 overlay；`btd` 正常）。
- 教训：**卡片模式（右侧卡片）不会挡住原厂 UI/挡位条/钥匙弹窗**；全屏时如遇异常先退出 CarPlay 看原厂提示。

---

## 4. 与 PlaidBox 共存的问题（重要踩坑）

### 4.1 能不能共存？

- **磁盘上可以共存**：PlaidBox 在 `/opt/games/usr/appstore`，CarPlay 在 `/home/thirdparty/carplay`；MFi 证书同一套可用。
- **不能同时运行**：两者都会抢占同一个 iPhone 的 USB（USB mux/AirPlay）、音频路由、触摸屏、全屏窗口。上游 `DooperJ` 1.0.1 changelog 也写明：车上装了 PlaidBox CarPlay（`carplay.native`）且未关闭时，CarPlay 等待页会提示关闭它并重启车机。
- 测试 PlaidBox 版 CarPlay 时，应把我们的 carplayd 停掉（`stop-carplay.sh`），避免冲突。
- **2026-12-31 更新**：本车上的 PlaidBox `carplay.native` 已卸载（`/opt/games/usr/appstore/webapps/carplay.native` 已删）；数据目录 `/opt/games/var/Plugin.carplay.native/` 保留（`offline-mfi/` 证书、`lockdown/` 配对记录、prefs 都在，因为卸载时未勾“清除应用数据/插件配置/日志”）。卸载默认不删数据目录；只有 `wipe_data:true` 才会删（见 `appstore-ctl.sh` `cmd_app_remove`）。现在只运行我们的 `carplayd`（卡片模式）。

### 4.2 ❗️ `mount-webapp.sh umount` 会把 PlaidBox 的 web-apps 挂载卸掉

- PlaidBox 采用“零补丁 RAM overlay”：它自己会在 `/usr/tesla/UI/assets/web-apps` 上挂载 **tmpfs**（挂载源是 PlaidBox，不是我们的）。
- 我们的 `deploy/mount-webapp.sh` 用 `is_mounted()`（检查 `/proc/mounts` 中该路径）判断“是否已挂载”：
  - 因为 PlaidBox 的 tmpfs 已经让 `is_mounted` 为真，`start-carplay.sh` 首次挂载时走了 **in-place 分支**，把 `tesla.carplay` 复制进 PlaidBox 的 tmpfs（而不是再叠一层自己的 bind mount）；
  - 之后执行 `mount-webapp.sh umount`（`stop-carplay.sh --umount-icon` 会调用）时，它 `umount /usr/tesla/UI/assets/web-apps` —— **实际卸掉的是 PlaidBox 的 tmpfs overlay**。
- **后果**：应用菜单里 PlaidBox 安装的应用/图标（appstore.hub、tailscale.vpn 等）暂时消失，看起来像“程序没了”。
- **程序文件没有丢**：`/opt/games/usr/appstore` 下都在；完整重启车机清掉运行时挂载后可恢复（PlaidBox 的 RAM overlay 重启后需重新激活）。
- **恢复办法**：
  1. 完整重启车机（P 档同时长按方向盘两个滚轮 5–10 秒），清掉所有运行时挂载/进程；但 PlaidBox 的零补丁 RAM overlay 重启后需要重新激活（插一次 PlaidBox 安装 U 盘或运行激活脚本；`/opt/games/usr/appstore/bin/plaidbox-boot-hook.sh` / `appstore-ctl.sh` 可辅助，需在 root SSH 下处理）。
  2. 或 root SSH 后进入 `/opt/games/usr/appstore/bin/appstore-ctl.sh`（`boot-enable` / `enable` / `reload-ui` 等）重建挂载（需按实际版本确认）。
- **教训**：
  - 装了 PlaidBox 零补丁 overlay 的车机上，**不要直接使用我们 fork 的 `--umount-icon` / `mount-webapp.sh umount`**；
  - 若要测试其他 CarPlay 方案，先只 `stop-carplay.sh` 停掉 carplayd 即可（图标留着一般无害，除非要装 PlaidBox 的 CarPlay）；
  - 修改 `/usr/tesla/UI/assets/web-apps` 相关挂载前先 `mount | grep web-apps` 看清挂载栈。

---

## 5. 常用诊断命令速查

```bash
CAR=root@tesla-car.tailbcfcb9.ts.net

# CarPlay 进程 / 日志 / 启停检查
ssh $CAR 'cat /run/thirdparty/carplay/carplayd.pid; ps | grep -E "carplayd|QtCar" | grep -v grep'
ssh $CAR 'tail -50 /run/thirdparty/carplay/carplayd.log'
ssh $CAR 'grep -E "W/|E/" /run/thirdparty/carplay/carplayd.log | grep -v "AudiodService.stream"'

# QtCar / 车辆状态
ssh $CAR '/bin/bash /opt/games/usr/appstore/bin/appstore-ctl.sh status-json | head -40'
ssh $CAR '/bin/bash /opt/games/usr/appstore/bin/appstore-ctl.sh check-park; echo rc=$?'
ssh $CAR 'timeout 8 ldvs 2>/dev/null | grep -E "^(VAPI_keyfobAuthenticated|VAPI_shiftState|VAPI_driveRailOn|GUI_ownerHasKey|GUI_popupViews)"'
ssh $CAR 'grep -E "VAPI_shiftState|VAPI_driveRailOn|VAPI_keyfobAuthenticated|CorianderAppView" /var/log/qtcar/current | tail -30'

# 输入设备 / 触摸屏
ssh $CAR 'cat /proc/bus/input/devices | grep -E "Name|Handlers|ABS"'
ssh $CAR 'ls /sys/class/input/event*/device/name; for f in /sys/class/input/event*/device/name; do echo "$f: $(cat $f)"; done'

# 音频 / 麦克风
ssh $CAR 'cat /proc/asound/cards; cat /proc/asound/pcm; aplay -L | head -30'
ssh $CAR 'grep -n -E "pcm\.(browser|chromium)|playback_node|capture_node" /var/lib/alsa/asound.conf | head -40'
ssh $CAR 'PIPEWIRE_RUNTIME_DIR=/var/run/pipewire wpctl status | head -80'
ssh $CAR 'timeout 5 dbus-send --system --print-reply --dest=com.tesla.AudiodService /AudiodService org.freedesktop.DBus.Introspectable.Introspect | sed -n "/interface name=\"com.tesla.AudiodService\"/,/<\/interface>/p"'
ssh $CAR 'grep -E "DBUS command|stream_enable" /var/log/audiod/current | tail -20'
```

音频手动测试（P 档，车机喇叭会出声）：

```bash
# 生成 1 秒 440Hz 测试音（Mac 上）
python3 - <<'EOF'
import wave, math, struct
w=wave.open('/tmp/beep.wav','w'); w.setnchannels(2); w.setsampwidth(2); w.setframerate(48000)
frames=b''.join(struct.pack('<hh', int(3000*math.sin(2*math.pi*440*i/48000)), int(3000*math.sin(2*math.pi*440*i/48000))) for i in range(48000))
w.writeframes(frames); w.close()
EOF
scp /tmp/beep.wav $CAR:/tmp/beep.wav
ssh $CAR 'export PIPEWIRE_RUNTIME_DIR=/var/run/pipewire
  dbus-send --system --dest=com.tesla.AudiodService /AudiodService com.tesla.AudiodService.stream string:"audio-manager" string:"enable chromium cabin"
  aplay -D browser /tmp/beep.wav
  dbus-send --system --dest=com.tesla.AudiodService /AudiodService com.tesla.AudiodService.stream string:"audio-manager" string:"disable chromium"'
```

---

## 6. 经验与注意事项总结

1. **固件/平台差异要实测**：`2026.26.300.12` 是 PipeWire 音频 + AMD Ryzen，输入设备和 ALSA PCM 名都与上游验证的 Intel MCU2 / 200.11 不同；动手前先看 `/proc/bus/input/devices`、`aplay -L`、`/var/lib/alsa/asound.conf`、`audiod` 日志。
2. **全屏 vs 驾驶**：这台固件上 WebApp 请求最大化会触发 QtCar 断电 drive rail（强制驻车/下电）。**驾驶场景用卡片模式**；全屏只适合驻车/下电状态，并且要按 `VAPI_driveRailOn` 门控，绝不能在有上电状态反复请求最大化（否则进 P 档循环）。修复前不要启动我们的全屏 CarPlay。
3. **看不见原厂 UI**：全屏 CarPlay 会盖住原厂挡位条、KeyAuthPopup 等；排查钥匙/挡位问题时先停 CarPlay 或改用卡片模式。
4. **PlaidBox 共存**：可同装不可同跑；PlaidBox 的零补丁 overlay 挂载在 `/usr/tesla/UI/assets/web-apps`，不要用我们的 `--umount-icon` 去“卸载图标”，否则会把 PlaidBox 的 tmpfs 挂载卸掉（程序仍在 `/opt/games/usr/appstore`，重启/重新激活可恢复）。
5. **不要在行驶中操作**：安装、重启 QtCar（黑屏约 10 秒）、切换显示模式、改音频路由都需在 P 档静止完成。
6. **改完保留可回滚路径**：CarPlay 的持久数据在 `/home/thirdparty/carplay`（`mfi/`、`state/`、`previous/`），重启车机即回到原厂状态；PlaidBox 的重激活也可恢复。
7. **日志定位很关键**：`carplayd.log`（`/run/thirdparty/carplay/`）、`/var/log/qtcar/current`、`/var/log/audiod/current`、`/var/log/btd/current`、`ldvs` 的 DataValues 基本能覆盖所有问题定位。

---

## 7. 本次改动记录（fork）

- Fork：`timtangdev/MCU2-CarPlay`（main）
  - `391a22a` `fix: Ryzen/2026.26.300 pipewire audio + touch autodetect`
  - `0459477` `fix: touch device path + stop-carplay chromium fallback`
  - `9101d38` `fix: default card layout + gate maximizeAppWindow on driveRailOn`
  - `9da4d85` `feat: fullscreen via webapp manifest only; quieter audiod fallback`（manifest 全屏试验失败；chromium1 回退缓存）
  - `1d7f664` `fix: card-only UI (remove fullscreen/mirror entries) + reassert audio route`（最终清理：移除全屏/有线投屏 UI、禁卡片快捷按钮、音频路由 reassert）
  - 结论：本固件全屏不可用（D-Bus/manifest 均触发 drive rail 断电），固定卡片；待办：最终重启恢复测试、是否提交文档。
- 本机目录：
  - 仓库（fork）：`/Users/tw/Documents/tw_codex/MCU2-CarPlay-fork`
  - 原始上游：`/Users/tw/Documents/tw_codex/MCU2-CarPlay`、`/Users/tw/Documents/tw_codex/MCU2-CarPlay-AfeiFun`
  - 构建产物：`/Users/tw/Documents/tw_codex/MCU2-CarPlay-build/`（首次，787255 B）、`MCU2-CarPlay-build2/`（含音频/触摸修复，788919 B）
  - 证书：`~/Downloads/certificate.p7b`、`~/Downloads/identity.pk8`（MD5 见第 1 节）
