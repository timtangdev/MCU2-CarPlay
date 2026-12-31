# 交接说明

更新时间：2026-12-31。给接手这个项目的人看：现在能用到什么程度、怎么装、出问题看哪里。
每个问题是怎么查出来的，见[实测记录](docs/ryzen-300.12-experience.md)。

## 现在的状态

只在一台车上测过：Tesla Model Y 2022 改款（中国区，AMD Ryzen），固件 `2026.26.300.12`。换车型、芯片或固件，结果都可能不同。

| 功能 | 状态 |
| --- | --- |
| 有线 CarPlay：画面、触摸、声音 | 正常 |
| 车机屏幕和方向盘的暂停、播放、切歌 | 连着 Wi-Fi 时正常 |
| 同上，但车机没连 Wi-Fi，也没买高级车载娱乐服务 | 车机会拒绝播放和切歌并弹窗，只能在 CarPlay 画面里操作 |
| 高德等 App 的语音输入 | 不能用，已放弃 |
| 打电话 | 能接通和对话。手机同时连着车机蓝牙时，通话由车机蓝牙处理，不经过 CarPlay 程序 |
| 只用 CarPlay 通话（手机不连车机蓝牙） | 没测 |
| 全屏 | 不能用，会让车辆断开驱动电源，不要再试 |
| 无线 CarPlay | 没测 |
| 车机重启后恢复 | 要手动运行启动脚本；完整流程没测过 |

车上装的是 build10（提交 `8b520fc`），代码已合并到 `main`。

## 接下来

1. **购买高级车载娱乐服务后复测。** 先看车机的套餐状态 `VAPI_connectivityPackage` 是否不再是 `Base`，再关掉 Wi-Fi，重试暂停、播放和切歌。预计弹窗会消失，车机暂停键也会恢复，不用改程序，但还没验证。
2. **手机热点可以代替套餐。** 车机连着 Pixel 热点时，暂停、播放和切歌都正常（P 挡实测）。还要确认挂 D 挡后热点不会断开，以及 iPhone 热点能否自动连上。
3. 如果以后不连车机蓝牙、只用 CarPlay 通话，要先测对方听得清不清楚。麦克风加过 18 dB 增益，可能需要调整。
4. 测一次车机重启后的恢复，再考虑开机自动启动。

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
