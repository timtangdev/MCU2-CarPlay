# MCU2-CarPlay

[简体中文](README.md) | [English](README.en.md)

在 Tesla Intel MCU2 车机上原生运行的 CarPlay 接收端。iPhone 通过车内 USB 直接连接，不需要外接 CarPlay 盒子，也不经过浏览器投屏；可选实验性无线 CarPlay，并支持驻车时通过同一根 USB 线进行有线屏幕镜像。

> **来源说明**
>
> 本项目最初 fork 自 [DooperJ/MCU2-CarPlay](https://github.com/DooperJ/MCU2-CarPlay)，现由 [AfeiFun](https://github.com/AfeiFun) 独立维护。原项目与本仓库均以 GPL-3.0 发布，来源与第三方致谢见 [NOTICE.md](NOTICE.md)。
>
> 本仓库在上游基础上增加了全屏布局切换、P 挡 USB 有线屏幕镜像、车机昼夜模式同步、镜像音视频稳定性与断线恢复等功能。上游项目不对这些改动负责。

> [!IMPORTANT]
> **AI 操作提醒**：建议使用 **DeepSeek** 完成本仓库相关操作；其他模型可能触发安全审核或误拦截。
>
> **保修期免责声明**：本项目为个人实验项目，**不建议在仍处于保修期内的车辆上操作**；Root 和修改车机可能影响或导致车辆保修失效。请只在驻车、自有车辆上使用，风险自负。

> [!WARNING]
> 这是个人实验项目，与 Apple、Tesla 均无从属或认证关系。程序以 root 身份运行在车机上，可能影响中控、蓝牙、Wi-Fi 与音频，也可能影响保修。请只在驻车时安装和调试，风险自负。

> [!CAUTION]
> **实测环境与车型/固件限制（先看这里）**
> - 本 fork 的额外实测环境：**Tesla Model Y（中国区），AMD Ryzen Embedded V1807F，车机固件 2026.26.300.12**。这不是上游官方验证的 Intel MCU2 环境；**其他车型、芯片平台（Intel MCU2 / AMD Ryzen）、固件版本和地区未验证，请先确认自己的车机和固件再操作，风险自负。**
> - **在该 2026.26.300.12 固件上请勿使用全屏**：无论是应用主动调用 `maximizeAppWindow`，还是 webapp.json 的 `appWindowDefaultOpensToMaximized: true`，QtCar 都会输出 `Requesting Drive Rail Power Off, App wants to Maximize while vehicle is parked` 并断电 drive rail（退回 P/下电，实测多次）。
> - 因此本 fork 在 Ryzen 300.12 分支上**固定使用右侧卡片模式**：代码强制 `fullscreen=false`，设置面板已移除“全屏/卡片”和“有线投屏”入口，卡片右下角快捷按钮已禁用。
> - 挂 D 回 P 的另一个常见原因：**驾驶位车门未关 / 安全带未系**会触发 Tesla 自动驻车（`DI_a166_driverLeft` / `EPBL_a195_parkForDriverIsLeaving`），与 CarPlay 无关。
> - 详细实测日志与命令见 [docs/ryzen-300.12-experience.md](docs/ryzen-300.12-experience.md)。

## 当前状态

- 源码版本号：`0.9.4-rc.1`，并包含本仓库独立维护的全屏、有线镜像与昼夜同步改动。
- 当前仓库**不附带预编译安装包**，需要从源码构建。
- 上游版本变化记录见 [CHANGELOG.md](CHANGELOG.md)；本仓库独立新增功能以本 README 为准。
- 已在以下环境完成主要实车验证，其他车型、固件和地区未知：

| 项目 | 已验证环境 |
|---|---|
| 车型 | Tesla Model 3 Performance，Intel MCU2（Atom A3950，`x86_64`） |
| 固件 | 中国区 `2026.26.200.11` |
| 运行库 | glibc 2.41、FFmpeg 6（`libavcodec.so.60`）、OpenSSL 3 |
| 手机 | iPhone 有线 CarPlay、无线 CarPlay 与 USB 有线镜像 |

`webapp/tesla.carplay/webapp.json` 默认只在中国区显示菜单图标。其他地区需要自行调整 `regions`，且未经验证。

## 功能概览

### CarPlay

- **有线 CarPlay（默认）**：插入前排 USB 数据口即可使用；不依赖 TUN、外接盒子或无线网络。
- **无线 CarPlay（实验性）**：支持“仅有线”和“优先有线”两种模式；未插线时自动走无线。
- H.264 / H.265 硬件解码，30 / 60 帧可选；默认推荐 H.264、60 帧。
- H.264 VA-API 解码 + EGL 直合成，尽量降低 CPU 与内存占用。
- 触控、音乐、通话、Siri 麦克风；麦克风静音或电话误走车机原厂蓝牙时会给出提示。
- 左侧原厂媒体卡片可显示歌名和封面，方向盘可切歌；可在设置中关闭接管，与车机原厂媒体共存。
- 车机应用菜单中的原生 CarPlay 图标，以及支持简体中文 / English 切换的设置面板。

### 全屏布局与快捷操作

- 画布固定为 1920×1200（16:10），支持：
  - **全屏**：最大化显示，画面在 Tesla 顶部状态栏与底部栏下方铺满；
  - **卡片**：右侧 1180×1040 卡片。
- 设置中的“显示模式”会保存到 `settings.properties`，并同步写入 `webapp.json` 的 `appWindowDefaultOpensToMaximized`，下次启动直接进入对应模式。
- 全屏时点击右下角原位置会唤出自动隐藏的“卡片”快捷按钮，再点一次切回卡片。
- 卡片模式右下角保留隐藏的“投屏”入口，点右下角唤出后再点即可进入有线屏幕镜像。

### P 挡 USB 有线屏幕镜像

- 基于 Apple USB QuickTime（Valeria）协议，通过同一根 USB 线镜像 iPhone 画面与声音。
- 复用有线 CarPlay 的 Lockdown 配对记录；进入和退出镜像不需要拔插数据线。
- 支持 60 帧 H.264 画面、48 kHz 小端 LPCM 音频；有独立 `qt-mirror-probe` 命令行验流工具。
- 竖屏始终完整显示；横屏默认“视频”模式，可在画面上点出快捷条后切换“视频 / 完整 / 铺满”。
- 退出镜像、离开 P 挡（能读到挡位时）或拔线超过 3 秒时自动回到 CarPlay。
- 拔线后会立即清除残留画面和声音；3 秒内重新接上则继续投屏。

> **挡位限制不是绝对保证**：代码只在明确读到非 P 挡时阻止进入，并在读到离开 P 挡时自动退出；如果车辆未上电或读不到挡位，会按旧逻辑放行。**开车前请手动退出投屏，不要依赖自动联锁。**

### 车机昼夜与媒体集成

- 只读监听车机 `VAPI_isNighttime`，读不到时回退 `LOC_solarAngleDayMode` / `GUI_displayMode`，通过 AirPlay `setNightMode` 自动同步 CarPlay 深色模式。
- 默认接管原厂媒体卡片与方向盘媒体键；可在“高级设置”中改成“同时播放”，让方向盘继续控制车机原厂媒体。
- 不修改车机路由和 DNS，不向只读系统分区写入文件。

## 运行要求

缺少以下任一项都无法使用：

1. **Intel MCU2 车机**，并且已经取得 root 权限与 SSH 登录能力。本仓库不提供获取 root 的方法。
2. **MFi 证书与私钥**：自行准备 `certificate.p7b` 和 `identity.pk8`，仓库不分发这些文件。
3. **构建环境**：Ubuntu 24.04 x86_64（或同版本库的 Docker 容器）。macOS / Windows 可用来传文件和控制车机，但直接在非匹配环境中编译的程序无法在车上运行。

程序会访问 USB、触控、音频、蓝牙、Wi-Fi 和 X11/EGL；安装前请确保车辆处于驻车状态。

## 从源码构建

车机运行库版本较固定，必须使用 **Ubuntu 24.04 x86_64**。在 Apple Silicon Mac 上可使用 `docker run --platform linux/amd64 ubuntu:24.04`，或在 Linux / WSL 中执行相同命令。

安装依赖：

```bash
sudo apt-get update
sudo apt-get install -y --no-install-recommends \
  build-essential cmake pkg-config rsync openssh-client \
  libssl-dev libasound2-dev libopus-dev \
  libavcodec-dev libavutil-dev libswresample-dev \
  libva-dev libx11-dev libxext-dev libegl-dev libgles-dev \
  libfreetype-dev fonts-noto-cjk
```

配置、编译并运行离线测试：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
```

生成的程序位于 `build/`：

| 文件 | 用途 |
|---|---|
| `carplayd` | 主程序：CarPlay、投屏设置、USB 镜像、昼夜同步 |
| `carplay-shell` | 原生 X11 占位壳，替代约 182 MB 的 Chromium 空白窗口 |
| `qt-mirror-probe` | USB QuickTime 镜像验流工具，不打包进安装包 |

`deploy/package.sh` 会检查 `libavcodec.so.60`、OpenSSL 3、`GLIBC_2.41` 与 `GLIBCXX_3.4.33`，版本不匹配会直接报错。

仓库保留了 `.github/workflows/build.yml`：启用 GitHub Actions 后，每次 push 会构建、运行测试并上传 artifact；推送匹配的 `v<version>` 标签才会创建 Release。当前以本地编译为准。

## 安装到车机

### 方式 A：直接从开发机部署

把 MFi 凭证放到不会被 Git 提交的目录：

```text
identity/offline-mfi/certificate.p7b
identity/offline-mfi/identity.pk8
```

完成构建后执行：

```bash
./deploy/install-to-car.sh root@<车机地址>
```

该脚本通过 SSH/rsync 上传二进制、脚本和 WebApp 配置，校验 SHA-256 后安装到 `/home/thirdparty/carplay/`，不会自动启动程序。支持以下环境变量：

```bash
BWLIMIT=40 ./deploy/install-to-car.sh root@<车机地址>    # 限制上传速度为 40 KB/s
WAIT_ONLINE=900 ./deploy/install-to-car.sh root@<车机地址> # 等车机上线最多 900 秒
```

然后登录车机启动：

```sh
ssh root@<车机地址> 'sh /home/thirdparty/carplay/scripts/start-carplay.sh'
```

### 方式 B：生成安装包后上传

```bash
./deploy/package.sh
# 输出：dist/MCU2-CarPlay-0.9.4-rc.1.tar.gz
```

将安装包、`certificate.p7b` 和 `identity.pk8` 一起放到车机 `/tmp/carplay/`：

```sh
ssh root@<车机地址> 'mkdir -p /tmp/carplay && chmod 700 /tmp/carplay'
scp dist/MCU2-CarPlay-0.9.4-rc.1.tar.gz certificate.p7b identity.pk8 \
  root@<车机地址>:/tmp/carplay/
```

如果 `scp` 报 `subsystem request failed`，在 `scp` 后加 `-O` 重试。登录车机后安装并启动：

```sh
cd /tmp/carplay
tar -xzf MCU2-CarPlay-0.9.4-rc.1.tar.gz
sh MCU2-CarPlay/install.sh
sh /home/thirdparty/carplay/scripts/start-carplay.sh
```

安装完成后立即清理临时文件，避免私钥留在 `/tmp`：

```sh
rm -rf /tmp/carplay
```

### 首次启动与冷重启

- 首次启动会把 CarPlay 图标注册到车机应用菜单，**中控屏会黑屏约 10 秒**，请勿在行驶中操作。
- 程序会把可执行文件从 `/home/thirdparty/carplay` 复制到 `/run/thirdparty/carplay` 后运行；`/home` 与 `/var` 是 `noexec`，不要把二进制直接改为从持久目录执行。
- 车机冷重启后需要再次执行 `start-carplay.sh` 以恢复图标与运行进程。配对记录、设置和 MFi 凭证保留在 `/home/thirdparty/carplay/state` 与 `/home/thirdparty/carplay/mfi`。
- 如果图标或 `webapp.json` 有改动，使用：

```sh
sh /home/thirdparty/carplay/scripts/start-carplay.sh --refresh-icon
```

### 升级与回退

- 使用新版安装包或 `install-to-car.sh` 重复安装即可；未传 MFi 凭证时会保留原凭证。
- 安装脚本会把上一版 `bin/` 与 `scripts/` 保存到 `/home/thirdparty/carplay/previous/`。
- 回退时把 `previous/bin` 和 `previous/scripts` 复制回 `/home/thirdparty/carplay/`，然后重新运行 `start-carplay.sh`。
- 如果升级涉及 `webapp.json` 或菜单配置，运行一次 `start-carplay.sh --refresh-icon`。

## MFi 证书

iPhone 只接受能出示有效 MFi 配件证书并用对应私钥完成签名的设备：

| 文件 | 内容 |
|---|---|
| `certificate.p7b` | MFi 配件证书（DER） |
| `identity.pk8` | 对应的 EC P-256 私钥（PKCS#8） |

**本仓库和构建产物都不包含任何证书或私钥。** 文件名与格式和 [DashPlay](https://github.com/yizhixiaoheigou/DashPlay) 相同；如果本机已有合法凭证，可自行放在本地 `identity/offline-mfi/`，该目录已被 `.gitignore` 排除。

缺少或格式错误的凭证会导致安装脚本或 `carplayd` 报 `No usable MFi credentials` 并退出。不要把 `certificate.p7b`、`identity.pk8` 或任何配对密钥提交到 Git。

## 使用说明

### 有线 CarPlay

1. 在车机应用菜单打开 **CarPlay**。
2. 用支持数据传输的 USB 线把 iPhone 接到前排 USB 口。
3. 解锁 iPhone，在弹窗里点“信任”并输入锁屏密码。
4. 首次连接完成后会保存手机配对，之后直接插线即可。

### 投屏设置

点击界面右上角“设置”打开设置抽屉，可切换简体中文 / English 界面；修改后点击“保存并应用”生效。主要选项：

| 设置项 | 选项与说明 |
|---|---|
| 界面语言 | 简体中文 / English，默认简体中文；保存后立即切换界面 |
| 连接方式 | **仅有线**（默认） / **优先有线**（没插线时自动无线） |
| 显示大小 | 最大、较大、适中（默认）、较小、最小；改变后手机会重新协商画面尺寸 |
| 显示模式 | **全屏**（默认，最大化窗口） / **卡片**（右侧卡片）；自动同步为 WebApp 默认打开模式 |
| 有线屏幕镜像 | 开启或退出 P 挡 USB 有线镜像 |
| 画面帧率 | 60 帧（默认） / 30 帧 |
| 视频编码 | H.264（默认推荐） / H.265（实验） |
| 已配对手机 | 查看有线和无线配对，可分别或全部忘记 |
| 高级设置 | “收起后的画面”暂停刷新/保持刷新；“手机音乐播放时”接管车机媒体或同时播放 |
| 连接状态 | 当前状态、手机、连接方式、分辨率、帧率、编码与软件版本 |

更改显示大小、帧率或编码会重新连接手机；全屏/卡片切换不会断开连接。连接方式与媒体面板选项也可能即时生效。

### 全屏、卡片和快捷按钮

- **全屏 CarPlay**：右下角显示“卡片”胶囊约 4 秒；隐藏后点击右下角原位置会重新显示，再点一次切回卡片并保存偏好。
- **卡片 CarPlay**：右下角“投屏”入口默认隐藏；点右下角即可唤出，再点进入 P 挡有线屏幕镜像。
- **投屏中**：点击画面显示“退出投屏”和（横屏时的）显示模式按钮，约 4 秒后自动隐藏；再次点击画面可切换显示。
- 快捷按钮位置已避开 Tesla 底部栏，横向位置与 CarPlay dock 行对齐。

### P 挡 USB 有线屏幕镜像

入口有三种：

1. 等待页顶部“有线投屏”；
2. “投屏设置 → 有线屏幕镜像 → 开启”；
3. 卡片模式下点击右下角唤出“投屏”入口。

开始前请确认：

- 车辆处于 **P 挡**；
- iPhone 已用同一根线连接并解锁；
- 手机已信任车机；镜像使用与有线 CarPlay 相同的配对记录；
- 当前没有在通话或进行重要操作。

进入镜像后，程序会暂停 USB CarPlay 和无线流程，读取 Apple USB QuickTime 音视频流，并在 1920×1200 窗口内渲染。画面支持：

- **竖屏**：完整等比显示，左右留黑边；
- **横屏 · 视频（默认）**：按中间 16:9 视频区域放大，裁掉手机界面两侧黑边；
- **横屏 · 完整**：保留整个手机横屏画面；
- **横屏 · 铺满**：填满 1920×1200，会裁掉左右部分内容。

横屏时“视频 / 完整 / 铺满”按钮在“退出投屏”左侧，按此顺序循环；退出镜像或重启程序后回到默认“视频”。

退出方式：

- 点击画面，再点右下角“退出投屏”；
- 打开设置点击“退出”；
- 离开 P 挡（只有成功读取到非 P 挡时）；
- 拔出手机超过 3 秒。

退出和断线处理：

- 正常退出后自动恢复原全屏/卡片布局和无线连接状态，不需要拔线；
- 拔掉手机会立刻清除残留视频与音频，约 3 秒后提示“手机已拔出，自动退回 CarPlay”；
- 若只是线松动，3 秒内重新接上会继续镜像；
- 残留镜像状态会在退出或重连时通过 USB 端口复位清理。

已验证单台 iPhone 的镜像、横竖屏切换、暂停恢复音频和拔线退回流；**iPad 镜像尚未验证**，音频时钟在极端卡顿下仍可能漂移，遇到异常请用 `qt-mirror-probe` 抓取数据排查。

### 昼夜模式同步

`carplayd` 启动后每约 1.5 秒读取一次只读车机 DataValue：

1. `VAPI_isNighttime`；
2. 不可用时回退 `LOC_solarAngleDayMode`；
3. 仍不可用时回退 `GUI_displayMode`。

状态变化时通过 AirPlay `setNightMode` 通知当前 CarPlay 会话；新会话建立时也会补发当前状态。该功能不修改车机主题，也不写入车机配置。

### 无线 CarPlay（实验性）

1. 停车，在“投屏设置 → 连接方式”选择“优先有线”并保存。
2. 在设置页“添加无线手机”点“添加/开始”。
3. 在 iPhone 蓝牙列表中选择车名并核对配对码。
4. 以后未插线时自动无线连接，插线时优先使用有线。

使用条件与注意事项：

- 车机 **Wi‑Fi 开关必须打开**，但不要求连接外部 Wi‑Fi；关闭时等待页会提供“打开 Wi‑Fi”。
- 手机不能同时与车机原厂蓝牙配对；同一个蓝牙地址会互相覆盖密钥。程序检测到冲突会要求先在车机和手机两边忘记配对。
- 车机可同时连接外部 5G/2.4G Wi‑Fi；CarPlay 热点会自动跟随信道。5G 下通常流畅，2.4G 下可能掉帧；在 5G 与 2.4G 间切换会中断约 10–20 秒再恢复。
- 首次使用蓝牙前，程序会通过 `bsa-dg-overlay.sh` 临时放宽车机蓝牙服务的 seccomp 沙箱，并重启一次蓝牙服务。该补丁无自动回滚，切回“仅有线”也不会撤销；可执行 `bsa-dg-overlay.sh revert` 或重启车机恢复。
- 0.9.4-rc.1 修复了后台扫描 Wi‑Fi 时音乐丢包/断续的问题；**无线通话和更多组合场景仍未充分实车验证**。
- 手机接通后会建立一个保留下来的热点并添加临时防火墙规则；停止程序或切回仅有线会关闭热点。

## 停止、卸载与恢复原厂

以下命令均在车机上以 root 运行：

```sh
cd /home/thirdparty/carplay/scripts

sh stop-carplay.sh                  # 停止程序，保留菜单图标
sh stop-carplay.sh --umount-icon    # 停止并移除图标（中控会黑屏约 10 秒）
sh bsa-dg-overlay.sh revert         # 撤销蓝牙沙箱补丁（只在用过无线后需要）
```

完全卸载时，先执行以上命令，再删除：

```sh
rm -rf /home/thirdparty/carplay
```

该目录包含 MFi 凭证、配对记录、设置与上一版备份。程序不写入只读系统分区；菜单图标和蓝牙补丁都是运行时临时覆盖，重启车机后自动失效。

## 日志与排障

### 日志位置

- 主日志：`/run/thirdparty/carplay/carplayd.log`（轮转保留最近几次运行）
- 启动日志：`/tmp/start-carplay.out`
- 实时查看：`tail -f /run/thirdparty/carplay/carplayd.log`
- 调试启动：

```sh
sh /home/thirdparty/carplay/scripts/start-carplay.sh --debug
```

收集诊断包（默认最近 6 小时，重启车机后内存日志会丢失，请先收集）：

```sh
sh /home/thirdparty/carplay/scripts/collect-logs.sh
```

脚本会把 CarPlay、Wi‑Fi、蓝牙、网络与音频相关日志打包到 `/run/thirdparty/carplay/carplay-logs-*.tar.gz`，会尽量隐藏密钥、密码、热点名和大部分地址，但可能保留设备名称，公开前请先检查。

### USB 镜像验流工具

`qt-mirror-probe` 不随安装包分发，可在构建机上单独上传到车机的 `/run` 运行：

```sh
scp build/qt-mirror-probe root@<车机地址>:/run/qt-mirror-probe
ssh root@<车机地址> '/run/qt-mirror-probe --seconds 10 --debug \
  --dump /run/qt.dump --pcm /run/qt.pcm'
```

可用参数：

```text
--seconds N        采集秒数（0 表示持续到 Ctrl-C）
--pairings DIR     Lockdown 配对目录，默认 /home/thirdparty/carplay/state/pairings
--dump FILE        AVCC 与视频访问单元转储
--pcm FILE         手机原始 LPCM 音频转储
--debug            详细日志
```

### 常见问题

**应用菜单里没有 CarPlay**

运行 `sh /home/thirdparty/carplay/scripts/start-carplay.sh --refresh-icon`。非中国区还要先调整 `webapp.json` 的 `regions`。

**报错 `No usable MFi credentials`**

`certificate.p7b` 与 `identity.pk8` 缺失、未配对或格式错误。

**插线后没有反应**

确认数据线支持数据传输，手机已解锁并点过“信任”；重新插拔一次。

**提示“请先移除车机蓝牙配对”**

手机同时连着车机原厂蓝牙，可能导致 CarPlay 或无线连接异常。在车机蓝牙和 iPhone 蓝牙中分别忘记对方后重试。

**提示“需要重新配对”**

手机已丢失蓝牙密钥；在 iPhone 蓝牙列表忽略该车（如果还在），再点“重新配对”。

**提示“手机没有允许 CarPlay”**

在 iPhone 的“设置 → 通用 → CarPlay 车载”里允许本车；列表中没有时重新配对一次。

**车机搜不到 Wi‑Fi**

0.9.1 及更早版本的无线实现可能导致此问题；升级后重启一次车机。当前版本遇到异常可先 `sh bsa-dg-overlay.sh revert` 再重启。

**无法进入或退出有线投屏**

确认车辆处于 P 挡、手机已解锁并连接数据线；点击画面让“退出投屏”重新出现。若仍无法操作，可重启 `carplayd`（不会丢失设置和配对）。

**想回到上一版**

把 `/home/thirdparty/carplay/previous/bin` 和 `previous/scripts` 复制回 `/home/thirdparty/carplay/`，再运行 `start-carplay.sh`。

## 已知限制

- 仅在 Model 3 Intel MCU2 中国区 `2026.26.200.11` 上验证；其他地区和固件可能不兼容。
- 挂入 R 挡时，Tesla QtCar 可能销毁 CarPlay 的 WebApp 窗口；回到 P/D 后需要手动重新点 CarPlay 图标。
- 无线 CarPlay 的通话、Siri、休眠唤醒和复杂网络切换尚未充分验证。
- P 挡联锁依赖 `/usr/local/bin/lv` 读取 `VAPI_shiftState` / `VAPI_gear`；车辆未上电或读取失败时可能返回未知并按允许处理，不能代替驾驶员判断。
- iPad USB 镜像未验证。
- 有线镜像使用私有 USB QuickTime 协议，未来 iOS 或车机固件更新可能破坏兼容。
- 镜像音频针对暂停恢复、时钟漂移和缓冲溢出做了处理，但未覆盖所有异常网络/音频场景。

## 安全说明

- `carplayd` 以 root 运行，会访问 USB、触控、音频、蓝牙、Wi‑Fi 与图形栈。
- AirPlay 配对码固定为 `3939`；Lockdown TLS 连接当前不校验对端证书，只应在可信车内环境使用。
- MFi 私钥、配对密钥和蓝牙密钥保存在 `/home/thirdparty/carplay`；私钥与配对文件仅 root 可读，但**不要公开整个目录**。
- **不要**改动程序去探测 Delphi USB 设备（`2996:*`）：越界描述符请求会让车内 USB Hub 复位。也不要反复复位 USB 口，否则车机会显示 USB 设备故障。
- 不要将本程序暴露到公网，也不要把它用于非本人车辆或未经授权的设备。

## 目录

```text
src/          主程序：USB、网络、iAP2/Lockdown、AirPlay、QuickTime 镜像、视频、音频、输入、UI、Tesla 集成
deploy/       构建检查、打包、安装、启停、图标注册与蓝牙补丁脚本
webapp/       车机应用菜单图标、配置与本地化文案
assets/       图标、占位封面与截图
tests/        协议、UI、媒体、无线、链路与 QuickTime 镜像离线测试
third_party/  lwIP 2.2.0（仅保留编译所需文件）
```

## 许可证与致谢

本仓库以 [GPL-3.0](LICENSE) 发布。第三方代码和许可证说明见 [NOTICE.md](NOTICE.md)。

再次说明：本项目最初 fork 自 [DooperJ/MCU2-CarPlay](https://github.com/DooperJ/MCU2-CarPlay)，当前由 [AfeiFun](https://github.com/AfeiFun) 独立维护。CarPlay、iPhone、AirPlay、MFi 是 Apple Inc. 的商标，Tesla 是 Tesla, Inc. 的商标。

## 相关项目

- [AfeiFun/TslaRoot](https://github.com/AfeiFun/TslaRoot)：Tesla Intel MCU2 的 U 盘 Root、RootSSH、Tailscale 远程入口与 OTA 拦截工具集。
- [AfeiFun/MCU2-Hongguo](https://github.com/AfeiFun/MCU2-Hongguo)：Tesla Intel MCU2 原生红果短剧客户端。

## English

See [README.en.md](README.en.md) for the full English documentation.
