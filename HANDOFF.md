# Handoff：MCU2-CarPlay（timtangdev fork）— Tesla Model Y / AMD Ryzen / 2026.26.300.12

更新时间：2026-12-31
详细实测记录见：`docs/ryzen-300.12-experience.md`。

## 0. 结论先看

- **个人 fork**：不是上游核心开发者仓库，仅为个人车辆实测/自用。只在 **Tesla Model Y（中国区）/ AMD Ryzen Embedded V1807F / 2026.26.300.12** 上实测；其他车型、芯片平台（Intel MCU2 / AMD Ryzen）、固件、地区未知，风险自负。
- **唯一可用形态：有线 CarPlay + 右侧卡片模式**。
- **全屏不可用（已实测，两种方式均触发断电）**：
  1. 应用发 D-Bus `maximizeAppWindow string:CarPlay boolean:true` → QtCar `Requesting Drive Rail Power Off, App wants to Maximize while vehicle is parked` → `VAPI_driveRailOn=false`、`VAPI_shiftState=<invalid>`（门关/系安全带/驾驶员在座/P 档也复现）。
  2. 只靠 webapp.json `appWindowDefaultOpensToMaximized: true`（不发 D-Bus）→ QtCar 重启后全屏打开时同样触发断电。
  - 已处理：代码强制 `fullscreen=false`；设置 UI 移除“全屏/卡片”和“有线投屏”；卡片右下角快捷按钮禁用。
- **挂 D 自动回 P 的另一个原因（与 CarPlay 无关）**：驾驶位车门打开或安全带未系 → Tesla 自动驻车（`DI_a166_driverLeft` / `EPBL_a195_parkForDriverIsLeaving`）。关门+系安全带后 P/D/R 正常。
- **已验证**：有线 CarPlay 画面（VA-API + EGL 零拷贝）、触摸（自动探测 `/dev/input/event2`）、音频输出（`browser` PCM + audiod `chromium`）、QtCar 重启后音频路由 reassert。
- **语音输入：已放弃（实测不可用）**。车内麦克风路由和电平正常（`browser_voice`，加 +18 dB 后仍不行），48 kHz 改成 10 ms 小包（避免 IPv6 分片）后高德仍识别不到，原因未定位。车机自带语音键归 Tesla。
- **无线 CarPlay**：仓库有实验性实现（设置 `PreferWired`、`bsa-dg-overlay.sh`、`src/wireless/`），本车 `WiredOnly` 未启用未验证。
- 当前 fork main 提交：
  - `cae823d` 忽略 QtCar 的 `SetPlaybackState source='XimalayaWeb' state='stop'` 回显（旧版误当作用户暂停，发 media key 2 → 音乐播放几秒就被暂停）
  - **上一条的结论已更正**：暂停键发的也是 `stop`；QtCar 自己发的 `stop` 只在“移动网络且无高级车载娱乐服务”（`GUI_assistantBlockedReason=OnCellWithNoPremiumConnectivity`）时出现。现在仅在该状态下忽略 `stop`。该状态下方向盘/媒体卡片切歌也会被 QtCar 拒绝并弹窗（`next(): error because playback requires wifi`），需在 CarPlay 画面里操作，或让车机连 Wi-Fi。
  - `1d7f664` card-only UI（移除全屏/投屏入口、禁快捷按钮）+ `AudioEngine::reassert_route`
  - `9da4d85` fullscreen via manifest only（试验失败，已弃用）+ chromium1 回退缓存
  - `9101d38` default card + maximizeAppWindow driveRail 门控
  - `391a22a` / `0459477` PipeWire 音频/触摸修复

## 1. 仓库 / 构建 / 部署

- 工作仓库：`/Users/tw/Documents/tw_codex/MCU2-CarPlay-fork`（GitHub `timtangdev/MCU2-CarPlay` main；上游 `AfeiFun/MCU2-CarPlay`，源于 `DooperJ/MCU2-CarPlay`）
- 构建（push main 触发 `.github/workflows/build.yml`）：
  ```bash
  cd /Users/tw/Documents/tw_codex/MCU2-CarPlay-fork && git push origin HEAD:main
  gh run list -R timtangdev/MCU2-CarPlay -L 3
  gh run download <RUN_ID> -R timtangdev/MCU2-CarPlay -n package -D /Users/tw/Documents/tw_codex/MCU2-CarPlay-buildN
  ```
- 已部署最新产物：`MCU2-CarPlay-build6/MCU2-CarPlay-0.9.4-rc.1.tar.gz`（`cae823d`，车上 `carplayd` MD5 `dd73bd00…` 已核对，暂停问题实车验证通过）
- 车机部署：`/home/thirdparty/carplay`（持久，含 `mfi/`、`state/`、`previous/`）；运行期 tmpfs `/run/thirdparty/carplay`（`/home`、`/var` 为 noexec）
- 启停：
  ```bash
  sh /home/thirdparty/carplay/scripts/start-carplay.sh              # 启动；冷重启后需重跑
  sh /home/thirdparty/carplay/scripts/start-carplay.sh --refresh-icon
  sh /home/thirdparty/carplay/scripts/stop-carplay.sh               # 停 carplayd，保留图标
  # ⚠️ 不要用 stop-carplay.sh --umount-icon / mount-webapp.sh umount（会卸掉 web-apps 挂载，图标消失）
  ```
- 证书：`/home/thirdparty/carplay/mfi/certificate.p7b`、`identity.pk8`（Mac 备份 `~/Downloads/`）

## 2. 常用诊断

普通 `ssh` 若卡在 banner / 被断开（Mac 上 Clash fake-IP 会把域名解析到 198.19.x.x），改走 Tailscale 自带通道：`ssh -o ProxyCommand="tailscale nc tesla-car 22" root@tesla-car`。

```bash
CAR=root@tesla-car.tailbcfcb9.ts.net
ssh $CAR 'ps | grep -E "carplayd|QtCar" | grep -v grep'
ssh $CAR 'tail -50 /run/thirdparty/carplay/carplayd.log'
ssh $CAR 'timeout 8 ldvs 2>/dev/null | grep -E "^(VAPI_driveRailOn|VAPI_shiftState|VAPI_driverSeatbelt|DOOR_frontDriverDoor)"'
ssh $CAR 'grep -a -E "CorianderAppView|Drive Rail|driveRailOn now" /var/log/qtcar/current | tail -20'
ssh $CAR 'tail -30 /var/log/audiod/current | cut -c1-180'
```

## 3. 已知限制 / 下一步（可选）

1. **全屏永久放弃**：不要再启用 `fullscreen=on` / `appWindowDefaultOpensToMaximized=true`。
2. **语音输入已放弃**；电话通话的麦克风效果未测。
3. **冷重启恢复未最终实测**：重启会清 `/run`，需手动重跑 `start-carplay.sh`；脚本的挂载/启动路径此前已跑通，但未在真实冷重启后验证。
4. **无线 CarPlay 未验证**（Ryzen 300.12）。
5. 文档此前记录提及过另一套 CarPlay 方案，本仓库不记录其情况；`--umount-icon` 仍避免使用。
