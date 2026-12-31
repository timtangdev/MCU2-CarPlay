# 交接说明

更新时间：2026-12-31。给接手这个项目的人看：现在能用到什么程度、怎么装、出问题看哪里。
每个问题是怎么查出来的，见[实测记录](docs/ryzen-300.12-experience.md)。

> **已停止调试（2026-12-31）：** 改用 [allplay-tesla](https://github.com/timtangdev/allplay-tesla)，它更完善，并且支持无线。下面是停止时的状态，“接下来”里的事项不再继续。
>
> 车上的旧程序已经卸载，证书、配对和设置备份在车上的 `/home/thirdparty/carplay-backup-20261231`。allplay-tesla 会切换车机蓝牙，两套也不能同时运行，所以想换回有线，要先重启车机还原，插 PlaidBox 的 U 盘恢复远程登录，再按下面的步骤重新安装，并把备份放回去（这个流程还没测过）。

## 现在的状态

只在一台车上测过：Tesla Model Y 2022 改款（中国区，AMD Ryzen），固件 `2026.26.300.12`。换车型、芯片或固件，结果都可能不同。

| 功能 | 状态 |
| --- | --- |
| 有线 CarPlay：画面、触摸 | 正常 |
| 音乐 | 正常，走车机蓝牙，车机音源要选蓝牙 |
| 打电话 | 正常，走车机蓝牙；挂断后音乐会自己恢复 |
| 方向盘切歌和暂停 | 正常，没有 Wi-Fi、没买高级车载娱乐服务也能用 |
| 高德导航播报 | 改用蓝牙后还没测 |
| App 的语音输入 | 走车机蓝牙后可以用，ChatGPT 语音对话正常；高德能听到，但常回答“不支持此功能” |
| 倒车后恢复 CarPlay | 正常，回到 D 挡约 1.5 秒后自动打开；中途挂过 P 就要自己点图标 |
| 全屏 | 不能用，会让车辆断开驱动电源，不要再试 |
| 无线 CarPlay | 不能用：程序依赖 Intel 车机的蓝牙服务，这台 Ryzen 车机没有运行它。保持“仅有线”；其他做法见[无线调研](docs/wireless.md) |
| 车机重启后恢复 | 要手动运行启动脚本；完整流程没测过 |

车上装的是 build15，和 `main` 的代码相同。

## 声音怎么走

**改声音相关的代码之前，先看[音频总结](docs/audio.md)。**

**CarPlay 只管画面，音乐和电话都走车机蓝牙。** 所以手机要同时插线、连着车机蓝牙，车机音源要选蓝牙。

这样做是因为声音走 CarPlay 时，iPhone 会把电话也交给 CarPlay，车机通话时却不放 CarPlay 的声音，结果听不到对方。

想改回声音走 CarPlay（音质更好，有歌词卡片，但打电话听不到），这样启动：

```bash
CARPLAY_AUDIO=1 sh /home/thirdparty/carplay/scripts/start-carplay.sh
```

## 接下来

1. 开一段高德导航，确认播报能听到。
2. 测一次车机重启后的恢复，确认音源还是蓝牙，再考虑开机自动启动。
3. 有时间、东西备齐后再试无线，照[无线调研](docs/wireless.md)里的清单做。第 2 步要先完成。

## 编译和安装

推送到 GitHub 后会自动编译和测试，大约 1 分 40 秒：

```bash
git push
gh run list -R timtangdev/MCU2-CarPlay -L 3
gh run download <编号> -R timtangdev/MCU2-CarPlay -n package -D ../MCU2-CarPlay-buildN
```

把安装包传到车上，解压后运行 `install.sh`，再运行启动脚本。请在 P 挡操作，CarPlay 会中断几秒。已装好的证书、配对和设置会保留，上一版会备份到 `previous/`。

```bash
sh /home/thirdparty/carplay/scripts/start-carplay.sh    # 启动，车机重启后也要运行
sh /home/thirdparty/carplay/scripts/stop-carplay.sh     # 停止，保留图标
```

不要用 `stop-carplay.sh --umount-icon` 或 `mount-webapp.sh umount`，会让菜单里的图标消失。

程序装在 `/home/thirdparty/carplay`。运行时文件和日志在 `/run/thirdparty/carplay`，车机重启就会清空，需要的日志要提前保存。

## 连接车机

车机的名称和 IP 用 `tailscale status` 查，不要写进仓库，因为仓库是公开的。

如果 `ssh` 卡住或马上断开，改走 Tailscale 自带的通道。我们遇到过 Mac 上的 Clash 把车机域名解析到错误的地址：

```bash
ssh -o ProxyCommand="tailscale nc <车机名称> 22" root@<车机名称>
```

## 出问题时看哪里

以下命令在车机上运行：

```bash
tail -50 /run/thirdparty/carplay/carplayd.log           # CarPlay 程序日志
tail -30 /var/log/audiod/current                        # 声音通道
grep -a XimalayaWeb /var/log/qtcar/current | tail -30   # 车机如何处理媒体按键
lv VAPI_shiftState                                      # 当前挡位
lv GUI_assistantBlockedReason                           # 是否因为没有 Wi-Fi 和套餐而受限
```

QtCar 的旧日志在 `/var/log/qtcar/*.s`，是 gzip 压缩的，用 `gzip -dc` 查看。

`carplayd.log` 启动后会有两条警告：`enable chromium1 cabin failed` 和 `media1_out_loop failed`。这是程序先试旧固件的声音通道，再换到新通道，不影响使用。
