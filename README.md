# MCU2-CarPlay

[简体中文](README.md) | [English](README.en.md)

上游 Tesla MCU2 原生 CarPlay 接收端的**个人 fork**（上游 `DooperJ/MCU2-CarPlay` → `AfeiFun/MCU2-CarPlay`，GPL-3.0，见 [NOTICE.md](NOTICE.md)）。

## 结论（2026-12-31）

**这台车不适合用它，已停止维护。** 在我的 Model Y 2022 改款（AMD Ryzen，中国区，固件 2026.26.300.12）上，有线 CarPlay 能用，但这个项目最大的卖点——**无线 CarPlay——用不了，根本原因在蓝牙**。我已改用 [allplay-tesla](https://github.com/XiaoMiku01/allplay-tesla)（[我的 fork](https://github.com/timtangdev/allplay-tesla)），它在同一台车上用上了无线。本仓库不再维护、不再调试，代码和实测记录保留，供参考或换回有线时使用。

### 为什么不适合这台车（重点：蓝牙）

1. **无线握手依赖博通 BSA 蓝牙栈，这台车没用它。** 无线 CarPlay 要先用蓝牙把热点的名称和密码发给手机，手机才会连上来投屏。这个项目是为 Intel MCU2 写的，直接按博通 `bsa_server` 的私有协议（本地 socket `/var/run/bsa_server/`）去完成这个握手。而这台 Ryzen 车机的前排蓝牙是**高通 QCA 射频**，由 `btd` + BlueZ（`bluetoothd`）驱动；`bsa_server` 虽然装在系统里，却一直是关闭的、socket 是空的。于是无线代码没有可连接的对象，直接失败。有线 CarPlay 走 USB，不经过这套蓝牙握手，所以能用。

2. **连声音也得绕开 CarPlay、改走车机蓝牙。** 这台车如果让声音走 CarPlay，iPhone 会把电话也交给 CarPlay，而车机通话时不放 CarPlay 的声音，结果打电话双方都听不到。只能把音乐和电话都改走车机自带的蓝牙：手机要同时插线又连蓝牙、车机音源选蓝牙，语音输入也有小毛病（高德常回“不支持此功能”）。能用，但始终是绕过去的方案。

一句话：这个项目的蓝牙是按 Intel 车机设计的，和这台 Ryzen 车的高通蓝牙栈不对口。allplay-tesla 反过来——让前排临时切到车机自带的 BlueZ 再握手，所以在这台车上能把无线跑通。

> [!IMPORTANT]
> **不是上游核心开发者仓库**：本项目只是个人 fork，用于适配并记录一台新车型的实测结果，仅供个人自用；不代表上游，不保证适配其他车型/固件/地区，使用风险自负。root/刷机可能影响保修；请仅在驻车、自有车辆上调试。

> [!NOTE]
> **实测车型**：Tesla **Model Y 2022 改款（AMD Ryzen V1807F，中国区）**，固件 **2026.26.300.12**。上游验证的是 Model 3 Intel MCU2（`2026.26.200.11`），两套平台不通用。
>
> **这个 fork 修好了什么**：
> - 触摸没反应：自动找到真正的触摸屏
> - 没有声音：适配新固件的声音系统
> - 音乐自己暂停、暂停键没反应、播放键一直转圈
> - 打电话没声音、挂断后音乐没声音：声音改走车机蓝牙，CarPlay 只管画面
> - 全屏会让车辆断开驱动电源，所以固定使用右侧卡片，并移除了全屏和有线投屏入口
>
> 声音怎么走、为什么这样做，见[音频总结](docs/audio.md)；完整实测记录见 [docs/ryzen-300.12-experience.md](docs/ryzen-300.12-experience.md)。

## 当前状态

- 源码版本：`0.9.4-rc.1`；本 fork 针对 Model Y Ryzen `2026.26.300.12` 的修复见上及 `docs/ryzen-300.12-experience.md`。
- **不附带预编译安装包**，需要从源码构建（push fork 到 GitHub 触发 Actions 也可以）。
- **可以正常使用**：有线 CarPlay 的画面和触摸，卡片模式下换挡，音乐和电话。
- **声音走车机蓝牙**：手机要同时插线并连着车机蓝牙，车机音源选蓝牙。用 `CARPLAY_AUDIO=1` 启动可以改回声音走 CarPlay，但那样打电话听不到。
- **语音输入**：走车机蓝牙，ChatGPT 语音对话正常；高德能听到，但常回答“不支持此功能”。
- **倒车后自动恢复**：挂 R 时车机会关掉 CarPlay，回到 D 挡后自动打开；可以在“高级设置”里关闭。
- **不能用**：全屏；无线 CarPlay（依赖博通 `bsa_server` 蓝牙栈，这台 Ryzen 车的前排蓝牙是高通 QCA + BlueZ，`bsa_server` 没在运行，原因见上方“结论”）。
- **不需要 Wi-Fi 或高级车载娱乐服务**：声音走蓝牙时，方向盘切歌和暂停不受限制。
- **还没测**：高德播报、车机重启后的恢复。

`webapp/tesla.carplay/webapp.json` 默认只在中国区显示菜单图标；其他地区需自行调整 `regions`（未验证）。

## 功能概览

### CarPlay

- **有线 CarPlay（默认）**：插入前排 USB 数据口即可使用；不依赖 TUN、外接盒子或无线网络。
- **无线 CarPlay（实验性）**：支持“仅有线”和“优先有线”两种模式；未插线时自动走无线。**本车（Ryzen 300.12）不可用，见下节。**
- H.264 / H.265 硬件解码，30 / 60 帧可选；默认推荐 H.264、60 帧。
- H.264 VA-API 解码 + EGL 直合成，尽量降低 CPU 与内存占用。
- 触控、音乐、通话；语音输入走车机蓝牙（见“已知限制”）。
- 声音走 CarPlay 时，左侧原厂媒体卡片可显示歌名和封面，方向盘可切歌；可在设置中关闭接管，与车机原厂媒体共存。
- 车机应用菜单中的原生 CarPlay 图标，以及支持简体中文 / English 切换的设置面板。

### 显示布局（本 fork 已改为固定卡片）

- 上游支持全屏/卡片切换；**本 fork 在 Model Y Ryzen 300.12 上固定为右侧卡片**（1180×1040），代码强制 `fullscreen=false`，设置中已移除“全屏/卡片”布局项和右下角快捷按钮。
- 原因：该固件上全屏（无论 D-Bus 还是 manifest 默认最大化）会触发 QtCar drive rail 断电。详见实测记录。

### P 挡 USB 有线屏幕镜像（上游功能，本 fork 未启用）

- 上游功能；本 fork 在 Model Y Ryzen 300.12 上已移除 UI 入口（未启用），下面保留上游文档说明。
- 基于 Apple USB QuickTime（Valeria）协议，通过同一根 USB 线镜像 iPhone 画面与声音。
- 复用有线 CarPlay 的 Lockdown 配对记录；进入和退出镜像不需要拔插数据线。
- 支持 60 帧 H.264 画面、48 kHz 小端 LPCM 音频；有独立 `qt-mirror-probe` 命令行验流工具。
- 竖屏始终完整显示；横屏默认“视频”模式，可在画面上点出快捷条后切换“视频 / 完整 / 铺满”。
- 退出镜像、离开 P 挡（能读到挡位时）或拔线超过 3 秒时自动回到 CarPlay。
- 拔线后会立即清除残留画面和声音；3 秒内重新接上则继续投屏。

> **挡位限制不是绝对保证**：代码只在明确读到非 P 挡时阻止进入，并在读到离开 P 挡时自动退出；如果车辆未上电或读不到挡位，会按旧逻辑放行。**开车前请手动退出投屏，不要依赖自动联锁。**

### 车机昼夜与媒体集成

- 只读监听车机 `VAPI_isNighttime`，读不到时回退 `LOC_solarAngleDayMode` / `GUI_displayMode`，通过 AirPlay `setNightMode` 自动同步 CarPlay 深色模式。
- 声音走 CarPlay（`CARPLAY_AUDIO=1`）时，默认接管原厂媒体卡片与方向盘媒体键；可在“高级设置”中改成“同时播放”，让方向盘继续控制车机原厂媒体。
- 不修改车机路由和 DNS，不向只读系统分区写入文件。

## 运行要求

缺少以下任一项都无法使用：

1. **Tesla 车机且已取得 root 权限与 SSH 登录能力**（本 fork 实测 Model Y 2022 改款 AMD Ryzen / 2026.26.300.12；上游为 Intel MCU2）。本仓库不提供获取 root 的方法。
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
| 显示模式 | 本 fork 固定 **卡片**（全屏项已移除，全屏在该固件不可用） |
| 有线屏幕镜像 | 本 fork 已移除入口（上游功能，未启用） |
| 画面帧率 | 60 帧（默认） / 30 帧 |
| 视频编码 | H.264（默认推荐） / H.265（实验） |
| 已配对手机 | 查看有线和无线配对，可分别或全部忘记 |
| 高级设置 | “收起后的画面”暂停刷新/保持刷新；“手机音乐播放时”接管车机媒体或同时播放 |
| 连接状态 | 当前状态、手机、连接方式、分辨率、帧率、编码与软件版本 |

更改显示大小、帧率或编码会重新连接手机；连接方式与媒体面板选项也可能即时生效。

### 快捷按钮（本 fork 已禁用）

- 上游的全屏“卡片”快捷按钮、卡片右下角“投屏”入口在本 fork 中已全部禁用/移除（本固件固定卡片模式，且避免误触进入有线投屏）。

### P 挡 USB 有线屏幕镜像（上游说明，本 fork 不可用）

上游入口有三种（**本 fork 已全部移除，以下仅保留上游文档**）：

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

> **本车（Model Y Ryzen `2026.26.300.12`）用不了，以下是上游说明。**
> 程序只会连 Intel 车机的蓝牙服务 `bsa_server`，这台 Ryzen 车机用的是 `btd`——`bsa_server` 虽然装着但没运行，配对的第一步就走不通，所以保持“仅有线”。
> 车机硬件本身有条件支持无线（Wi‑Fi 芯片能开 5 GHz 热点、蓝牙类型也在支持范围内），只是本程序的蓝牙那部分要重写。另一套做法（PlaidBox，或插 USB 蓝牙接收器）和试验前的准备清单见[无线调研](docs/wireless.md)——还没上车试过。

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

- **仅在 Tesla Model Y 2022 改款（AMD Ryzen V1807F，中国区）固件 `2026.26.300.12` 上验证**；其他车型/平台（Intel MCU2 等）/地区/固件可能不兼容。
- **本固件全屏不可用**：D-Bus `maximizeAppWindow` 与 manifest 自动最大化都会触发 QtCar `Requesting Drive Rail Power Off` 断电；本 fork 固定卡片模式，且已移除全屏/有线投屏 UI 入口。
- **语音输入只能走车机蓝牙**：声音走 CarPlay（`CARPLAY_AUDIO=1`）时，高德听不到说话，原因没有找到。App 录音时车机会弹出通话悬浮窗，属于正常现象。车机自带的语音键由 Tesla 处理，本程序不接管。
- **声音走 CarPlay 时，没有 Wi-Fi 和高级车载娱乐服务，车机上的媒体按键会受限**：播放和切歌会被车机拒绝并弹窗，暂停键不起作用，音乐本身不会停。请在 CarPlay 画面里操作，或让车机连上 Wi-Fi。
- 无线 CarPlay 在本车不能用（保持 `WiredOnly`）：程序只支持 `bsa_server`，本车运行的是 `btd`。在 Intel 车机上，上游标注其通话/Siri/休眠唤醒等未充分验证。
- 冷重启后 `/run` 清空，需要手动重跑 `start-carplay.sh`（恢复图标/进程/连接），该冷重启场景未最终实测。
- 挂入 R 挡时，Tesla QtCar 可能销毁 CarPlay 的 WebApp 窗口；回到 P/D 后需要手动重新点 CarPlay 图标。
- P 挡联锁依赖 `/usr/local/bin/lv` 读取 `VAPI_shiftState` / `VAPI_gear`；车辆未上电或读取失败时可能返回未知并按允许处理，不能代替驾驶员判断。
- 有线屏幕镜像使用私有 USB QuickTime 协议（本 fork 未启用），未来 iOS 或车机固件更新可能破坏兼容。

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
