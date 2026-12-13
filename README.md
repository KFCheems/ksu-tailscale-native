# ksu-tailscale-native

在 Root 后的 Android 设备（**KernelSU / APatch / Magisk**）上永久运行**原生 Linux ARM64 `tailscaled`** 的轻量模块：

- **不占用 Android VPN 槽位**：直接通过内核 `/dev/net/tun` 创建 `tailscale0`，可与 Clash / Sing-box / v2ray 等代理 VPN App 完美共存。
- **纯 C 静态单进程守护（`ts-keeper`，~600 KB RSS，0 Fork）**：用单个纯 C 二进制替代传统 shell 监控脚本与 `ip monitor`，零外部依赖。
- **开机自启 + 免疫杀后台**：`ts-keeper` 与 `tailscaled` 双 `oom_score_adj = -1000`，崩溃指数退避自愈，日志超 1 MB 自动轮转。
- **可选整机网络与内存栈调优**：自动启用 `fq` + `bbr`（内核支持时）、MGLRU 热页保护、均衡 VM 水位及开机安全切换 `zram0` 为 `zstd`。

---

## 为什么原生 `tailscaled` 在 Android 上直接跑会失败？

在 Android 上直接运行官方静态编译的 Linux `tailscaled`，会遇到三个经典底层坑，本模块由纯 C `ts-keeper` 一次性彻底解决：

1. **Android 策略路由死锁（`5250: fwmark 0x80000 unreachable`）**
   - `tailscaled` 在 Linux 上默认会插入 `5210 (lookup main)`、`5230 (lookup default)`、`5250 (unreachable)`。但 Android 的 `main` 表里没有默认路由（默认路由由 `netd` 动态写在 `wlan0` / `rmnet_data*` 表的 `31000` 规则中），导致 `tailscaled` 自己打上 `0x80000` 标记的控制面/DERP 流量直接被 `5250` 截断并报错 `connect: network is unreachable`。
   - **解法**：`ts-keeper` 直接监听内核 `AF_NETLINK` (`RTNLGRP_IPV4_RULE` + `RTNLGRP_IPV6_RULE`)，平时阻塞在 `poll()` 占 **0% CPU**；一旦捕获 `5250 unreachable` 规则被添加，直接发送 `RTM_DELRULE` Netlink 报文**零 Fork 微秒级删除**，让 `tailscaled` 自动无缝跟随 Wi-Fi / 5G 切换。
2. **缺少 `/etc/resolv.conf`**
   - 静态 Go 二进制默认读取 `/etc/resolv.conf`。本模块既通过模块 `system/etc/resolv.conf` 挂载，也在 `/etc/resolv.conf` 缺失时由 `ts-keeper` 在私有 mount namespace（`unshare(CLONE_NEWNS)` + `overlay`）中无感叠加，不污染全局系统目录。
3. **CA 根证书路径与日志唤醒**
   - 自动注入 `SSL_CERT_DIR=/apex/com.android.conscrypt/cacerts`（兼容 Android 14–16，自动回退 `/system/etc/security/cacerts`）。
   - 启动参数内置 `--no-logs-no-support` + `GOMEMLIMIT=18MiB` + `GOGC=20` + `GODEBUG=madvdontneed=1` + `GOMAXPROCS=2`，关闭后台遥测日志上传并将 `tailscaled` 独占匿名脏页（`Private_Dirty`）压至约 **11 MB**。

---

## 实测表现（真我 GT 7 Pro / 一加平板 Pro, Android 16 + KernelSU）

| 指标 | 传统 Shell 守护方案 | 本模块（纯 C `ts-keeper`） |
| :--- | :--- | :--- |
| 常驻总进程数 | 5（3×`sh` + `ip monitor` + `tailscaled`） | **2**（`ts-keeper` + `tailscaled`） |
| 守护层内存 (`VmRSS`) | ~8–12 MB | **~512–636 kB**（单线程） |
| `tailscaled` 独占脏页 (`Private_Dirty`) | ~15–25 MB | **~10.9 MB**（`SwapPss = 0`） |
| 路由冲突修复方式 | Fork `sh` + `ip rule del` | **Netlink 直发 `RTM_DELRULE`（0 Fork）** |
| ZRAM `zstd` 实测压缩比（开机自动切换） | `lz4` ~2.86x | **`zstd` ~4.16x** |

---

## 安装与使用

### 1. 刷入模块
从 [Releases](../../releases) 下载最新 `ksu-tailscale-native-v*-arm64.zip`，在 **KernelSU / APatch / Magisk** 管理器中选择本地刷入后重启手机。

> 升级模块时会自动保留 `/data/adb/tailscale/state/tailscaled.state`，无需重新登录。

### 2. 首次授权登录（仅需一次）
重启后在 Root Shell（ADB 或 Termux `su`）中执行：
```sh
tailscale up --hostname=my-android --accept-dns=false
```
打开终端输出的 `https://login.tailscale.com/a/...` 链接完成授权即可。建议在 Tailscale 网页后台为该设备开启 **Disable key expiry**，并停用或卸载官方 Tailscale App。

### 3. 日常管理命令
模块已在 `/data/adb/ksu/bin/`（或 `system/bin/`）安装封装命令（已自动绑定 socket，无需手写 `--socket`）：
```sh
tailscale status                 # 查看节点与连接状态
tailscale ping <peer-ip>         # 测试 P2P 延迟
tailscale-ctl status             # 查看 ts-keeper 与 tailscaled 运行状态
tailscale-ctl restart            # 重启守护进程
tailscale-ctl log 50             # 查看最近 50 行日志
```
在 KernelSU 管理器中点击模块的 **「操作 (Action)」** 按钮也可直接查看当前状态。

### 4. 关闭可选的内核/ZRAM 调优
如果你只需要纯 Tailscale 守护进程、不想修改系统 `sysctl` 或 `zram0` 算法，创建空标记文件并重启即可：
```sh
su -c "touch /data/adb/tailscale/disable_tuning"
```

---

## 本地自行构建

```bash
# 1. 静态交叉编译 ARM64 ts-keeper（或在 ARM64 Linux 上直接 make）
make CC=aarch64-linux-gnu-gcc

# 2. 自动拉取最新官方 Tailscale ARM64 并打包可刷入 ZIP
./scripts/build-zip.sh v1.0.0
```

## License

[MIT](LICENSE)
