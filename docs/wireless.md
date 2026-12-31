# 无线 CarPlay：调研记录和试验准备

整理时间：2026-12-31。**目前只做了调研，还没有在车上试过。** 平时继续用有线，“连接方式”保持“仅有线”。

> **后续（2026-12-31）：** 没有用下面的 PlaidBox 方案，而是改用 [allplay-tesla](https://github.com/timtangdev/allplay-tesla)。它让车机临时改用自带的 BlueZ（即做法 A），无线 CarPlay 已在这台车上连上。以下是当时的调研，仅供参考。

## 结论

- 本程序的无线功能在这台车上用不了：它按博通 BSA 的私有协议直接连车机的 `bsa_server`（本地 socket `/var/run/bsa_server/`）来完成蓝牙握手，而这台 Ryzen 车的前排蓝牙是高通 QCA，由 `btd` + BlueZ 驱动，`bsa_server` 一直关闭、socket 是空的，无线代码没有可连接的对象。
- 车机本身有条件支持无线。[PlaidBox](https://github.com/jiahao2333/PlaidBox-Apps) 的 `carplay.native` 专门为 Ryzen 车机写了一套做法。
- 只有热点不够。手机要先通过蓝牙拿到热点的名称和密码，才会连上来投屏。

## 这台车符合哪些条件

以下是在车上只读查到的：

| 条件 | 结果 |
| --- | --- |
| Wi-Fi 芯片能开热点，并和车机 Wi-Fi 同时使用 | 支持 |
| 5 GHz 频段 | 支持 |
| 蓝牙类型 | `qca`，在 PlaidBox 支持的范围内 |
| 系统自带另一套蓝牙（BlueZ），启动脚本也认得 | 有 |

## 两种做法

**A. 切换车机蓝牙。** 临时让车机改用自带的 BlueZ，不改系统文件，重启后还原。不用买东西，但会影响车机现在的蓝牙。

**B. 插 USB 蓝牙接收器。** 握手交给接收器，车机蓝牙不动。PlaidBox 的提示里写的是 CSR8510 免驱接收器。风险较小，**建议先试这个**。

两种都没在这台车上试过。

## 风险

- 做法 A 可能要重新配对手机，音乐和电话要重测。PlaidBox 的提示里还提到手机钥匙，可能也会受影响。
- 做法 A 可能让蓝牙卡住，只能重启车机。有人反馈过休眠后蓝牙恢复不了（PlaidBox-Apps 的 5 号问题），作者说 1.0.17 已修复，没看到用户确认。
- 无线时，音乐和电话能不能继续走车机蓝牙，还不知道。PlaidBox 有这个选项。

## 试之前要准备

- [ ] 完整测过一次车机重启后的恢复：远程登录、CarPlay、音乐和电话。**没测过就不要试做法 A。**
- [ ] 不赶时间，车停在安全、有网络的地方，挂 P
- [ ] 带上卡片钥匙，防止手机钥匙失灵
- [ ] 能连上车机的电脑
- [ ] iPhone 数据线，随时可以退回有线
- [ ] 当前版本的安装包（build15）
- [ ] 导入 PlaidBox 要用的 MFi 证书和私钥
- [ ] 做法 B：CSR8510 USB 蓝牙接收器，以及能插它的 USB 口或转接头

## 怎么试

1. 记下现在的状态：蓝牙类型（`/usr/bin/bt-type`，现在是 `qca`）、音源、手机配对。
2. 停掉本程序：`sh /home/thirdparty/carplay/scripts/stop-carplay.sh`。两套 CarPlay 不能同时运行。
3. 安装 PlaidBox 的 `carplay.native`，先用有线确认它能投屏。
4. 先试做法 B，不行再考虑做法 A。
5. 开车机的 5 GHz 热点，连接手机，看画面和触摸。
6. 打开“音频走原车蓝牙”，测音乐、电话、方向盘切歌。
7. 锁车休眠后再唤醒，看能不能重新连上，蓝牙是否正常。

## 怎么退回来

1. 在 PlaidBox 里关掉无线模式，停用 `carplay.native`。
2. 确认 `/usr/bin/bt-type` 显示 `qca`。不是的话，重启车机会还原。
3. 运行 `sh /home/thirdparty/carplay/scripts/start-carplay.sh`，插线使用。
4. 确认手机连着车机蓝牙，音源是蓝牙；需要时重新配对。

## 走通以后

如果无线稳定，再考虑移植到本程序。热点部分同样是通过 `wpa_supplicant` 创建的，可能可以沿用；主要工作是把 `src/wireless/bsa_client.cpp` 换成支持 BlueZ 的版本。PlaidBox-Apps 是 AGPL-3.0，借用代码前要先核对许可证。
