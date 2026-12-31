# MCU2-CarPlay 实测记录（Tesla Model Y / AMD Ryzen / 2026.26.300.12）

整理时间：2026-12-31

> ⚠️ 个人实测记录，非上游核心开发者仓库。涉及 root、修改车机运行时挂载，风险自负；仅在驻车（P 档）操作。
> 上游：<https://github.com/AfeiFun/MCU2-CarPlay>（fork 自 `DooperJ/MCU2-CarPlay`）；本 fork：<https://github.com/timtangdev/MCU2-CarPlay>。

## 0. 结论摘要（先看这里）

- **实测环境（非常重要）**：Tesla **Model Y**（中国区），**AMD Ryzen Embedded V1807F**，固件 **2026.26.300.12**，glibc 2.41。上游主要验证的是 Intel MCU2（Atom A3950）+ 更旧固件；**其他车型/平台/固件/地区未验证，请先确认自己的车机，不要直接套用。**
- **唯一推荐形态：有线 CarPlay + 右侧卡片模式**。
- **本固件全屏不可用**：
  - 应用主动 D-Bus `maximizeAppWindow string:CarPlay boolean:true` → QtCar `Requesting Drive Rail Power Off, App wants to Maximize while vehicle is parked` → `VAPI_driveRailOn=false`、`VAPI_shiftState=<invalid>`（门关/系安全带/驾驶员在座/P 档复现）。
  - 仅 manifest `appWindowDefaultOpensToMaximized: true`（不发 D-Bus）同样触发（QtCar 重启后全屏打开时实测 2 次）。
  - 已处理：代码强制 `fullscreen=false`，设置 UI 移除“全屏/卡片”和“有线投屏”，卡片右下角快捷按钮禁用。
- **挂 D 回 P 的另一个原因（非 CarPlay）**：驾驶位车门打开或安全带未系 → Tesla 自动驻车（`DI_a166_driverLeft` / `EPBL_a195_parkForDriverIsLeaving`，“自动驻车以防止溜车…”）。关门+系安全带后 P/D/R 正常。
- **已验证可用**：有线 CarPlay 画面（VA-API + EGL 零拷贝 1920×1200）、触摸（`/dev/input/event2` 自动探测）、音频输出（`browser` PCM + audiod `chromium`）、QtCar 重启后的音频路由重连。
- **语音输入：目前不可用**。代码实现了麦克风上行（`browser_voice` + `chromium-voice`，iPhone 请求 `speechrecognition` 时启动并发包），但实测采集峰值仅 201/32768（≈ -44 dBFS），语音识别无反应；车机自带语音键由 Tesla 自己的 UI 接管，本程序不拦截。
- **无线 CarPlay**：仓库支持实验性无线（`PreferWired`、`src/wireless/`、`bsa-dg-overlay.sh`）；本车保持 `WiredOnly`，未启用未验证。

## 1. 车辆与环境

| 项目 | 实测值 |
| --- | --- |
| 车型 | Tesla Model Y（中国区） |
| CPU | AMD Ryzen Embedded V1807F with Radeon Vega Gfx（x86_64） |
| 内核/固件 | Linux 5.4.302-INFOZ / `2026.26.300.12`（Buildroot，glibc 2.41） |
| 显示/GPU | X11 + EGL 1.5（radeonsi，raven，ACO） |
| 音频 | PipeWire 1.2.2 + WirePlumber；ALSA 配置 `/var/lib/alsa/asound.conf` |
| 访问 | Tailscale `tesla-car.tailbcfcb9.ts.net`（`ssh root@...` 免密）；车机 IP 会变，以 `tailscale status` 为准 |
| MFi 证书 | `certificate.p7b` 607 B（MD5 `1c086dbd…`）、`identity.pk8` 67 B（MD5 `8686bc96…`） |

## 2. 实测记录

### 2.1 触摸（已修）

- `event1` 是 Video Bus；真正触摸屏是 `/dev/input/event2`（`NVTCapacitiveTouchScreen`，X 0..1920 / Y 0..1200）
- `deploy/start-carplay.sh` 按 `/sys/class/input/event*/device/name` 自动探测；日志 `passive touch opened /dev/input/event2`、`first touch HID sent` 正常

### 2.2 音频输出（已修）

- 原版硬编码旧 PCM `media1_out_loop` / stream `chromium1` 在 300.12 不存在；实际为 `browser` PCM + audiod `chromium`（`enable chromium cabin` / `disable chromium`）
- 修复：`src/audio/audio_engine.cpp` 失败自动回退并记住：PCM → `browser`；stream → `chromium`
- `9da4d85` 起缓存 `chromium1` 失败（只第一次打一条 W，后续直接 `chromium`）
- 启动脚本 export `PIPEWIRE_RUNTIME_DIR=/var/run/pipewire`（否则 ALSA pipewire 报 `Host is down`）
- **外部 disable**：QtCar 重启时会向 audiod 发 `disable chromium`，正在播放的音频会暂时没声；`1d7f664` 起 CarPlay 窗口重新可见且音频流 active 时 `AudioEngine::reassert_route()` 重新 enable
- **播放几秒就断（媒体卡片回显）**：300.12 的 QtCar 会周期性向 ChromiumAdapter 发 `SetPlaybackState source='XimalayaWeb' state='stop'`（我们接管的媒体源）；旧版 `media_card.cpp` 把 `stop` 当作用户暂停并返回 `HidMediaKey::Pause`（key 2），导致 CarPlay 音乐播几秒就被暂停（日志 `car -> CarPlay media key 2` → `TEARDOWN`）。`cae823d` 起只把 `play` / `pause` 当用户动作，忽略 `stop` 回显

### 2.3 麦克风 / 语音输入（链路有，实测不可用）

- 触发：iPhone 发 `SETUP Audio type=100 (speechrecognition) ... mic=1`
- 主机：`app_in_voice` 不存在 → 回退 `browser_voice` → `enable chromium-voice cabin`（audiod: `voice-card:capture_1 -> browser-voice:input_MONO linked`）
- 日志样本（2026-12-30 21:58:59）：
  ```
  opening on-demand mic app_in_voice for speechrecognition (LPCM 24000Hz, 20 ms packets)
  snd_pcm_open(app_in_voice) failed; trying browser_voice
  first sound from the microphone after 176 ms
  closed on-demand mic browser_voice: 2150 ms, 95040 frames, 99 packets, 0 read errors, peak 201 of 32768
  ```
- 结论：能打开设备、能读包、能发送，但峰值极低（≈ -44 dBFS，几乎只有底噪），Gemini/Siri 无反应；端到端语音识别未通过。车机方向盘/屏幕语音键仍归 Tesla 语音 UI，本程序未接管。之后若调试可查 `browser_voice` 路由/增益/格式（`arecord -D browser_voice ...`）。

- **更正（重看全部日志）**：上面的峰值 201 只是一段约 2 秒的会话。其他会话说话时峰值 -21～-26 dBFS（最高 3084/32768）、RMS 约 -41～-49 dBFS，说明路由正常、只是电平偏小；另外旧代码 48k→24k 直接抽样、没有低通滤波。
- 处理：`browser_voice` 加 +18 dB 增益（软限幅），LPCM 降采样前先低通（`src/audio/mic_conditioner.h`、`tests/test_mic.cpp`）。**尚未上车验证**，日志电平为增益前数值。

### 2.4 挂挡与全屏（关键结论）

- 卡片模式：门关+系安全带时 P→D→R→P 正常，`VAPI_driveRailOn` 始终 true；R 挡 QtCar 自动收卡片、回 P 自动展开
- 门开/未系安全带 → Tesla 自动驻车回 P（`DI_a166_driverLeft` / `EPBL_a195_parkForDriverIsLeaving`）
- **全屏方式 A（D-Bus）**：控制条件（P、driveRailOn=true、车门全关、安全带 Latched、driverPresent=true）下只发一次 `maximizeAppWindow string:CarPlay boolean:true`：
  ```
  [CorianderAppView] Requesting Drive Rail Power Off, App wants to Maximize while vehicle is parked...
  [DataValueManager] VAPI_driveRailOn now 'false' (was 'true')
  VAPI_shiftState -> <invalid>
  ```
- **全屏方式 B（manifest，`9da4d85` 测试版，不发 D-Bus）**：`sv restart /service/qtcar` 后 CarPlay 以 1920×1200 打开（`Composite window OPEN ... 1920x1200 (viewArea=1)`），QtCar 同样报 `Requesting Drive Rail Power Off...` 并断电，回 P 后再次展开又触发一次
- 处理：`9101d38` 默认卡片+门控 → `9da4d85` manifest 试验 → `1d7f664` 强制 `fullscreen=false` 并移除全屏/投屏 UI

### 2.5 无线 CarPlay

- 仓库实现：`src/wireless/`（`bluetooth_service`、`bsa_client`、`iap2_wireless`、`hotspot`、`wifi_ap`、`mini_dhcp_mdns`、`lost_key`），设置 `connection=auto`（优先有线），首次使用需 `bsa-dg-overlay.sh` 放宽蓝牙 seccomp 并重启蓝牙
- 本车设置 `connection=wired`，**未启用未验证**；需要车机 Wi-Fi 打开、手机不能同时与车机原厂蓝牙配对

## 3. 部署与常用命令

```bash
# 构建（push main 触发 Actions）
cd /Users/tw/Documents/tw_codex/MCU2-CarPlay-fork && git push origin HEAD:main
gh run list -R timtangdev/MCU2-CarPlay -L 3
gh run download <RUN_ID> -R timtangdev/MCU2-CarPlay -n package -D /Users/tw/Documents/tw_codex/MCU2-CarPlay-buildN

# 安装（不传证书时保留 /home/thirdparty/carplay/mfi）
ssh root@<car> 'rm -rf /tmp/carplay && mkdir -p /tmp/carplay && chmod 700 /tmp/carplay'
scp MCU2-CarPlay-0.9.4-rc.1.tar.gz root@<car>:/tmp/carplay/
ssh root@<car> 'cd /tmp/carplay && tar -xzf MCU2-CarPlay-0.9.4-rc.1.tar.gz && sh MCU2-CarPlay/install.sh && rm -rf /tmp/carplay && sh /home/thirdparty/carplay/scripts/start-carplay.sh'

# 诊断
CAR=root@tesla-car.tailbcfcb9.ts.net
ssh $CAR 'ps | grep -E "carplayd|QtCar" | grep -v grep'
ssh $CAR 'tail -50 /run/thirdparty/carplay/carplayd.log'
ssh $CAR 'timeout 8 ldvs 2>/dev/null | grep -E "^(VAPI_driveRailOn|VAPI_shiftState|VAPI_driverSeatbelt|DOOR_frontDriverDoor)"'
ssh $CAR 'grep -a -E "CorianderAppView|Drive Rail|driveRailOn now" /var/log/qtcar/current | tail -20'
ssh $CAR 'tail -30 /var/log/audiod/current | cut -c1-180'
```

- 持久目录：`/home/thirdparty/carplay`（`bin/`、`scripts/`、`mfi/`、`state/`、`previous/`、`webapp/`）
- 运行期：`/run/thirdparty/carplay`（tmpfs，重启清空，需重跑 `start-carplay.sh`）
- 状态文件：`state/settings.properties`（当前 `connection=wired`、`fullscreen=off`）
- 不要用 `stop-carplay.sh --umount-icon` / `mount-webapp.sh umount`（可能卸掉 web-apps 挂载导致图标消失）

## 4. 本次改动记录（fork main）

- `391a22a` `fix: Ryzen/2026.26.300 pipewire audio + touch autodetect`
- `0459477` `fix: touch device path + stop-carplay chromium fallback`
- `9101d38` `fix: default card layout + gate maximizeAppWindow on driveRailOn`
- `9da4d85` `feat: fullscreen via webapp manifest only; quieter audiod fallback`
- `1d7f664` `fix: card-only UI (remove fullscreen/mirror entries) + reassert audio route`
- `cae823d` `fix: ignore QtCar SetPlaybackState stop echo (paused CarPlay every few seconds)`
- `68266fa` / `d19b120` / `5253a8f` docs 更新（结论前置、个人 fork 说明、Model Y 2022 改款 Ryzen 案例）

## 5. 未验证 / 后续可选

- 车机冷重启后的恢复（`/run` 清空 → 重跑 `start-carplay.sh`）未最终实测
- 语音输入未调通（电平/路由/格式待查）
- 无线 CarPlay 未在 Ryzen 300.12 验证
- 长期稳定性（长导航/多次插拔/休眠唤醒）
