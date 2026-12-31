# Handoff：MCU2-CarPlay（timtangdev fork）— Tesla Model Y / AMD Ryzen / 2026.26.300.12

更新时间：2026-12-31
详细实测日志与命令见同目录经验文档：`/Users/tw/Documents/tw_codex/MCU2-CarPlay-fork/docs/ryzen-300.12-experience.md`。

## 0. 结论先看（TL;DR）

- **实测环境**：Tesla Model Y（中国区），AMD Ryzen Embedded V1807F（x86_64），固件 **2026.26.300.12**，车机内 glibc 2.41。**不是**上游官方验证的 Intel MCU2 / 200.11 环境；其他车型、固件、地区未知，操作前请先确认自己的车型和固件，风险自负。
- **这台 Ryzen 车机上唯一推荐形态：有线 CarPlay + 右侧卡片模式。**
- **全屏在本固件不可用（已实测两种方式都会触发 drive rail 断电）**：
  1. 应用主动发 D-Bus `maximizeAppWindow string:CarPlay boolean:true` → QtCar 日志 `Requesting Drive Rail Power Off, App wants to Maximize while vehicle is parked` → `VAPI_driveRailOn` 变 `false`、`VAPI_shiftState` 变 `<invalid>`。即使**车门全关、安全带系好、驾驶员在座、P 档**也复现。
  2. 不发任何 D-Bus，仅靠 webapp.json 的 `appWindowDefaultOpensToMaximized: true`：QtCar 重启后 CarPlay 以 1920×1200 全屏打开时，QtCar 同样报 `Requesting Drive Rail Power Off...` 并断电（实测连续两次）。
  - 因此当前代码**强制 `fullscreen=false`**；设置面板已**移除“全屏/卡片”布局选项和“有线投屏”入口**；卡片右下角隐藏快捷按钮已禁用（之前误触会进 P 档有线投屏）。
- **另一个“回 P”原因与 CarPlay 无关**：驾驶位车门打开或安全带未系 → Tesla 自动驻车（`DI_a166_driverLeft` / `EPBL_a195_parkForDriverIsLeaving`，提示“自动驻车以防止溜车｜系紧安全带并关闭车门…”）。关门+系安全带后 P/D/R 挂挡正常。
- **PlaidBox `carplay.native` 已从车机卸载**（程序目录 `/opt/games/usr/appstore/webapps/carplay.native` 已删），数据目录 `/opt/games/var/Plugin.carplay.native/` 仍保留（证书、lockdown 配对记录、prefs 在；卸载时未勾“清除数据”）。不要同时运行两套 CarPlay；现在只跑我们的 `carplayd`。
- **当前 fork main 提交**：
  - `1d7f664` — `fix: card-only UI (remove fullscreen/mirror entries) + reassert audio route`（最新）
  - `9da4d85` — `feat: fullscreen via webapp manifest only; quieter audiod fallback`（全屏试验，结论失败；缓存 chromium1 回退）
  - `9101d38` — `fix: default card layout + gate maximizeAppWindow on driveRailOn`
  - 早先：`391a22a`（PipeWire 音频 + 触摸自动探测）、`0459477`（触摸路径 + stop 脚本 chromium 回退）

---

## 1. 仓库 / 构建

- 上游 fork：`/Users/tw/Documents/tw_codex/MCU2-CarPlay-AfeiFun`（`AfeiFun/MCU2-CarPlay`，基于 DooperJ 0.9.4-rc.1）
- 原始 DooperJ：`/Users/tw/Documents/tw_codex/MCU2-CarPlay`
- **我们的 fork（工作仓库）**：`/Users/tw/Documents/tw_codex/MCU2-CarPlay-fork`（GitHub `timtangdev/MCU2-CarPlay`，main）
- 构建：push fork main 触发 `.github/workflows/build.yml`（ubuntu-24.04），artifact 名 `package` → `MCU2-CarPlay-0.9.4-rc.1.tar.gz`
  ```bash
  cd /Users/tw/Documents/tw_codex/MCU2-CarPlay-fork && git push origin HEAD:main
  gh run list -R timtangdev/MCU2-CarPlay -L 3
  gh run download <RUN_ID> -R timtangdev/MCU2-CarPlay -n package -D /Users/tw/Documents/tw_codex/MCU2-CarPlay-buildN
  ```
- 历史构建产物：
  - `MCU2-CarPlay-build/`（首次）
  - `MCU2-CarPlay-build2/`（音频/触摸第一次修复；产物里 start 脚本触摸路径曾误写 `/dev/event2`，源码 `0459477` 已修）
  - `MCU2-CarPlay-build3/`（`9101d38`，默认卡片 + driveRailOn 门控）
  - `MCU2-CarPlay-build4/`（`9da4d85`，manifest 全屏试验 + chromium1 缓存）
  - `MCU2-CarPlay-build5/`（`1d7f664`，card-only UI 清理 + 音频路由 reassert）
- 车机部署目录：`/home/thirdparty/carplay`（持久，含 `mfi/`、`state/`、`previous/`）；运行期 tmpfs `/run/thirdparty/carplay`（`/home`、`/var` 是 noexec）
- 启动/停止：
  ```bash
  ssh root@<car> 'sh /home/thirdparty/carplay/scripts/start-carplay.sh'          # 首次/重启后恢复图标+进程
  ssh root@<car> 'sh /home/thirdparty/carplay/scripts/start-carplay.sh --refresh-icon'
  ssh root@<car> 'sh /home/thirdparty/carplay/scripts/stop-carplay.sh'          # 停 carplayd，保留图标
  # ⚠️ 装过 PlaidBox 的车机上不要用 --umount-icon / mount-webapp.sh umount（会卸掉 PlaidBox 的 merged-webapps bind，图标全消失）
  ```

---

## 2. 已验证可用的功能（实测）

在 **Tesla Model Y / AMD Ryzen V1807F / 2026.26.300.12 / 中国区** 上实测：

- 有线 CarPlay：iP2 认证、AirPlay LIVE、H.264 VA-API 硬解 + EGL 零拷贝 1920×1200 画面
- **触摸**：`event1` 是 Video Bus，真正触摸屏是 `event2` `NVTCapacitiveTouchScreen`（X 0..1920 / Y 0..1200）；启动脚本自动探测；日志 `first touch HID sent` 通过
- **音频播放**：`browser` PCM + audiod stream `chromium`（`enable chromium cabin` / `disable chromium`），实测出声
- **麦克风/Siri**：`browser_voice` PCM + audiod `chromium-voice`（`enable chromium-voice cabin`），实测通过
- **卡片模式挂挡**：门关+系安全带时 P→D→R→P 保持 `VAPI_driveRailOn=true`；R 挡 Tesla 原厂自动收卡片、回 P 自动展开（`AppView_CarPlay Expanded/Collapsed`）
- 关键环境变量：启动脚本 export `PIPEWIRE_RUNTIME_DIR=/var/run/pipewire`
- 证书：`~/Downloads/certificate.p7b` / `identity.pk8`（MD5 `1c086dbd…` / `8686bc96…`），车机 `/home/thirdparty/carplay/mfi/` 已安装

---

## 3. 已知限制 / 注意

1. **不要全屏**：见 §0；代码已强制卡片、UI 已移除全屏/投屏入口。不要手改 `settings.properties` 的 `fullscreen=on` 或 webapp.json 的 `appWindowDefaultOpensToMaximized=true`（代码启动时会强制 false，但别制造歧义）。
2. **刷新车机 UI / QtCar 重启会临时中断音频路由**：PlaidBox 刷新 UI 会重启 QtCar，QtCar 启动时向 audiod 发 `disable chromium`，正在播放的音频会暂时无声；`1d7f664` 起在 CarPlay 窗口重新可见且音频流仍 active 时会 `reassert_route()` 重新 enable。若仍遇到，暂停/播放一次即可触发新的音频 SETUP。
3. **音频回退日志**：`9da4d85` 起首次 `chromium1` 失败后会记住（`use_chromium1_=false`），后续直接 `chromium`，不再每次打 W。
4. **PlaidBox 残留**：`carplay.native` 程序已卸载，但 `/opt/games/var/Plugin.carplay.native` 数据目录保留（想彻底清可在 PlaidBox 商店里清理数据，或手动删；证书在 `/home/thirdparty/carplay/mfi` 与 Mac Downloads 有独立副本）。PlaidBox 的 `merged-webapps` bind 仍存在，`/usr/tesla/UI/assets/web-apps` 是它的 tmpfs。
5. **重启恢复未最终验证**：车机冷重启会清空 `/run`，需要重跑 `start-carplay.sh`；目前在卸载 `carplay.native` 后还没做完整重启测试（下一步）。
6. **无线 CarPlay 未在 Ryzen 300.12 验证**：设置默认 `WiredOnly`；`start-carplay.sh` 会自动带 `--bt-overlay bsa-dg-overlay.sh`，但 wireless=0。
7. **麦克风/Siri**、音频/触摸代码自 `391a22a` 后未改动（仅 `9da4d85`/`1d7f664` 加缓存与 reassert）。

---

## 4. ⚠️ 与 PlaidBox 共存踩坑（历史，重要）

- PlaidBox 自己在 `/usr/tesla/UI/assets/web-apps` 上挂载 merged-webapps（`/run/appstore/merged-webapps`）。
- 我们的 `mount-webapp.sh` 的 `is_mounted()` 会误判为“我们的挂载已存在”，走 in-place 分支把 `tesla.carplay` 写进 PlaidBox 的挂载；之后 `stop-carplay.sh --umount-icon` 里的 `mount-webapp.sh umount` 会 `umount /usr/tesla/UI/assets/web-apps` → **把 PlaidBox 的 overlay 卸掉**，桌面图标/应用消失（程序文件还在 `/opt/games/usr/appstore`，完整重启/重新激活可恢复）。2026-12-30 晚误触发过一次。
- PlaidBox 的 `sync_webapps` 会删掉 `/run/appstore/merged-webapps` 中“非原厂、非已安装 PlaidBox 应用”的目录（包括我们的 `tesla.carplay`）；如果刷新 UI 后发现图标消失，重跑 `start-carplay.sh --refresh-icon` 即可重新拷入。
- 两个 CarPlay 不能同时运行：都抢同一个 iPhone USB（`05ac/12xx`、config 6 usbfs claim）。PlaidBox `carplay.native` 已停用并卸载，只保留我们的 `carplayd`。
- PlaidBox 卸载默认**不会**删 `/opt/games/var/Plugin.carplay.native`；只有勾选“卸载时同时清除应用数据、插件配置与日志”（`wipe_data:true`）才会删（含它的证书/配对记录）。我们的 MCU2 证书独立保存在 `/home/thirdparty/carplay/mfi`，不受影响。

---

## 5. 常用诊断命令速查

```bash
CAR=root@tesla-car.tailbcfcb9.ts.net

# 进程 / 日志
ssh $CAR 'ps | grep -E "carplayd|carplay-d|QtCar" | grep -v grep'
ssh $CAR 'tail -50 /run/thirdparty/carplay/carplayd.log'
ssh $CAR 'grep -E "W/|E/" /run/thirdparty/carplay/carplayd.log'

# 车辆状态
ssh $CAR 'timeout 8 ldvs 2>/dev/null | grep -E "^(VAPI_driveRailOn|VAPI_shiftState|VAPI_driverSeatbelt|DOOR_frontDriverDoor|VAPI_keyfobAuthenticated)"'
ssh $CAR 'grep -a -E "CorianderAppView|Drive Rail|driveRailOn now|VAPI_shiftState now" /var/log/qtcar/current | tail -30'

# 触摸屏
ssh $CAR 'for f in /sys/class/input/event*/device/name; do echo "$f: $(cat $f)"; done'

# 音频 / PipeWire
ssh $CAR 'tail -30 /var/log/audiod/current | cut -c1-180'
ssh $CAR 'PIPEWIRE_RUNTIME_DIR=/var/run/pipewire pw-link -l | grep -A3 -i browser | head -30'

# 全屏 / 布局相关确认
ssh $CAR 'grep -n "appWindowDefaultOpensToMaximized" /usr/tesla/UI/assets/web-apps/tesla.carplay/webapp.json /home/thirdparty/carplay/webapp/tesla.carplay/webapp.json'
ssh $CAR 'cat /home/thirdparty/carplay/state/settings.properties 2>/dev/null || echo "(missing → 默认 wired/card)"'

# PlaidBox 状态
ssh $CAR 'curl -sS --max-time 2 http://127.0.0.1:49530/api/status; echo rc=$?'
ssh $CAR '/bin/bash /opt/games/usr/appstore/bin/appstore-ctl.sh switches-json | head -c 800'
```

---

## 6. 下一步（新会话从这里接）

1. **做最终重启恢复测试（测试 C）**：
   - 当前 `1d7f664` 已部署后，车机冷重启（或至少重启后确认 `/run/thirdparty/carplay` 被清空）
   - 执行 `sh /home/thirdparty/carplay/scripts/start-carplay.sh`
   - 确认：`/usr/tesla/UI/assets/web-apps/tesla.carplay` 挂载/图标出现（PlaidBox 的 merged-webapps 分支）、`QtCar healthy`、`carplayd` 启动、iPhone 自动重连（旧配对记录）
2. 验证清理后的 UI：设置面板不再有“全屏/有线投屏”，卡片右下角不再弹“投屏”按钮；音频 reassert 在刷新 UI 后自动恢复。
3. 可选：更新 `docs/ryzen-300.12-experience.md` 与本文件并提交到 fork（目前文档仍是本地未提交/工作区改动，提交前检查 `git status`）。
4. 可选长期稳定性：长时间导航/播放、多次插拔、休眠唤醒、无线 CarPlay（未验证）。
5. 文档文件目前状态：`HANDOFF.md`、`docs/ryzen-300.12-experience.md` 在 fork 工作区（部分未提交）；README 已加 Ryzen 限制警告（见本次提交/工作区）。
