# Kali Linux for Xiaomi Pad 8 Pro (`piano`)

在小米平板 8 Pro（`piano` / `25091RP04C`，骁龙 8 至尊版 SM8750）上跑原生 **Kali Linux ARM64 + KDE Plasma Wayland**：内核由本项目在 Actions 里从 upstream 编译，Kali 用户态 1:1 复刻 sheng 那套平板桌面。

## 现在到哪一步了（2026-11-22）

**不是“能编译”，是“在真机上跑着”。** 平板此刻运行的内核是 CI run `44318033` 的产物
（`boot_b` 里读出的 `Image` sha256 = `3d32ec46…`，与产物逐字节一致），已连续运行 47 小时以上：

| 能力 | 状态 | 证据 |
|---|---|---|
| 内核 + DTB 启动 | ✅ 真机 | 运行态 `/sys/firmware/fdt` 里能找到我们 DTB 注入的 191 个隔离节点；见 [boot-dtb-identity.md](docs/boot-dtb-identity.md) |
| 显示 | ✅ 3200×2136 @144Hz，200% 缩放 | KDE 桌面正常 |
| GPU | ✅ Adreno 830 硬件加速 | 去掉了内核把 speedbin 拼进 chip id 的 bug，KWin CPU 600% → 0% |
| 触摸 | ✅ 含合盖/DPMS 恢复 | `piano-thp` + BOE 标定（`invert_y`） |
| 四扬声器 | ✅ 声道正确 | 实测 TDM 槽位 `0=左上 1=左下 2=右上 3=右下`，用 ALSA route + PipeWire adapter 上混 |
| Wi-Fi / 蓝牙 | ✅ | ath12k；BT 地址由序列号派生（出厂 MAC 在 persist 分区，Kali 读不到） |
| 充电 | ✅ PD / PD_PPS / MiPPS | 运行态 `xiaomi-mca-usb` 报 `PD PD_PPS`；dmesg 有 `MiPPS adapter 0000ad62 authenticated`，之后 `PD_PPS: charge current 3200 mA / input limit 1600 mA at 9 V`，实测 16.7 W。厂商 `mca`/`sc8541` 栈，OTG boost 同源 |
| USB OTG 主机 | ✅ 机制验证 | `echo host` 到 `usb_role_switch` 后 xHCI 注册出 usb1/usb2；自动化见 `piano-usbotg` |
| USB-C DP alt-mode | ⚠️ 未实测 | DP 控制器绑 `msm-dp-display`、`dio4485` 绑 `fsa4480` 都正常，缺的是插坞验证 |
| 远程桌面 | ✅ | `krdp-piano.service` 监听 :3389；ToDesk 打过 libdbus 符号补丁后可用（窗口闪烁未解决） |
| 相机 | ❌ | `piano-camerad` 需要 `v4l2loopback`，CI 那段单独编译目前没进产物 |

## 仓库结构：两条独立流水线

| 线 | 目录 / 工作流 | 来源 | 触发 |
|---|---|---|---|
| **内核** | `kernel/`、`.github/workflows/kernel.yml` | upstream `v7.4-rc3` + `linux-sm8750-piano` 补丁集 rebase + 我们自己的补丁 | `workflow_dispatch`（一次约 40–60 分钟） |
| **Kali** | `device/`、`scripts/`、`configs/`、`.github/workflows/build.yml` | 1:1 同步 sheng-kali-linux（`scripts/sync-sheng-base.sh`） | 手动 / 每周同步 |

两条线唯一的接口是 `scripts/build-kali.sh` 的 `PIANO_KERNEL_DIR`：镜像构建时把内核 artifact
拿过去装模块、做 initramfs、拼 boot 三件套。

## 来源原则

| 层 | 来源 | 说明 |
|---|---|---|
| 内核 | upstream `v7.4-rc3` 为基线；`linux-sm8750-piano@1c21cb98` 的补丁集 rebase 上去；其余补丁由本项目维护 | 见 `kernel/patches/`，`PIANO_BASE` 之后算“我们的改动” |
| 设备树 | 以 `sm8750.dtsi` 为 SoC 层，`sm8750-piano.dts` 只写板级；**数值**取自原厂 DTBO，**结构/binding** 按上游重写 | `tools/prepare-boot-dtb.py` 产出打包 DTB |
| Kali 用户态 | 1:1 复刻 [sheng-kali-linux](https://github.com/LuKeyC-NetSEC/sheng-kali-linux)，按 piano 换设备值 | `scripts/build-kali.sh` + `device/` + `docs/` |
| 固件 / 设备包 | 固定 release 资产，哈希锁在 `configs/piano.json` | `scripts/fetch-assets.sh` 校验后使用 |
| 参考（**不作代码来源**） | [xiaomipad-8pro-mainline](https://github.com/yzddmr6/xiaomipad-8pro-mainline) | 只用来对照行为，不 clone、不 cherry-pick、不复制 DTS/驱动 |

判断依据一律是**设备真值**：原厂 `boot_b` / `vendor_boot_b` / `dtbo_b` 与运行态 DTB，逐项记录在
[KERNEL-TRUTH.md](docs/KERNEL-TRUTH.md)、[boot-dtb-identity.md](docs/boot-dtb-identity.md)。

## 这台机器的真值（摘要）

| 项 | 值 |
|---|---|
| 屏幕 | 双 DSI，单边 1600×2136 → **3200×2136**，120/144/90 三套时序，DSC + video mode |
| 面板 | `p81_35_02_0b`（备选 `p81_42_02_0a`），亮度 0–0xfff，两颗 `ktz8866` 背光 |
| 触屏 | Novatek SPI，实测需 `invert_y` |
| 音频 | 4× foursemi 功放，单条 **TDM 4 slot**；实测槽位顺序与 UCM 假设不同，见 [device-fixes.md](docs/device-fixes.md) |
| 键盘 | 磁吸 `nanosic,803` @ I2C 0x4c，纯 HID |
| 存储 | UFS 4.0，跑在 MCQ 模式 |
| Wi-Fi/BT | WCN7850（`cnss-peach`）走 PCIe0 |
| GPU | Adreno 830；内核补丁去掉 speedbin 拼接后 Mesa 才能识别 |
| USB-C | DRP：`usb_role_switch` + `dio4485`(fsa4480) + `pmic_glink_altmode` |
| 槽位 | `_b`（`boot_b`/`init_boot_b`/`vendor_boot_b`），`verifiedbootstate=orange` |
| 根分区 | `userdata` 改名 `linux_rootfs`，cmdline `root=PARTLABEL=linux_rootfs` |

## 构建

### 1. 内核

**Actions → kernel → Run workflow**（只手动触发）。默认参数：

```
kver        v7.4-rc3
piano_ref   1c21cb9895d69c1c5e83ceae68952fedf522644a
fast_only   false
```

产物：`Image`、`config`、`dtb-prepared/piano-boot.dtb`（+ manifest）、`modules/`、`kernel-release`。

### 内核里的两项 GPU 修复（PR #1，已合并）

`kernel/patches/0001-msm-signal-completed-hw-fences.patch`、`0002-msm-block-active-reclaim-only-in-kswapd.patch`：

- 已完成 hw_fence 在中断里直接 signal，不再等 `retire_submits()` 逐个回收——
  对应 dmesg 里 `adreno_gmu … delay in fenced register write` 那条长延迟。
- 只有 kswapd 才允许为活动 BO 阻塞；直接回收（常发生在合成器任务里）不再等满 10 jiffies。

完整编译已通过（run `45000509469`，产物 37 MB，ABI `-piano9`），但**设备还没换成这个内核**：
真机仍跑 `7.4.0-rc3-piano8+`。方法与回退见 [GPU-RECLAIM.md](docs/GPU-RECLAIM.md)。

> ⚠️ `kernel.yml` 里有一道闸：DTB manifest 的 `status` 必须以 `OFFLINE_OVERLAY_VERIFIED` 开头，
> 否则构建会在 “overlay simulation did not verify” 处失败。改 `prepare-boot-dtb.py` 时别动前缀。

### 2. Kali 根文件系统

**Actions → Build Kali for Xiaomi Pad 8 Pro (piano) → Run workflow**（或本地跑 `scripts/build-kali.sh`）。

debootstrap 造 Kali ARM64 根文件系统（`kali-rolling` 实时镜像源，不锁快照）、装 KDE 与工具、
按 `device/` 落设备侧修复、可选打 `KALI_PASSWORD` / 触摸标定 secret。

产物：

```
root.sparse.img.zst      Kali 根文件系统（ext4，20 GiB 起始，首启扩到整个 linux_rootfs）
boot.img / init_boot.img / vendor_boot.img
flash-piano.sh           刷写脚本
INSTALL.md / SHA256SUMS
```

## 安装

主机需要 `adb`、`fastboot`、`zstd`。

```bash
fastboot devices
bash flash-piano.sh --serial <SERIAL> --dir . --yes
```

顺序：`boot` → `init_boot` → `vendor_boot` → `erase linux_rootfs` → `flash linux_rootfs`。
**不要**写 `_b` 以外的槽、不要手改 GPT、不要刷 `vbmeta`/`dtbo`。

> ⚠️ 只适用于已解锁 Bootloader 的 `piano`，首次安装会清空 Android 用户数据（本方案是 Kali-only）。
> `ipados`、`vbmeta`、`dtbo`、`persist`、基带/标定分区一律不碰。

## 刷完才有的东西（曾经只存在于真机 rootfs 里）

| 分类 | 文件 | 装到哪 |
|---|---|---|
| 四扬声器 | `device/99-piano-stereo.conf`、`99-piano-upmix.conf` | `/etc/alsa/conf.d/`、`/etc/pipewire/pipewire.conf.d/` |
| 蓝牙地址 | `scripts/piano-bluetooth-address.py` | `/usr/libexec/`，已有合法 MAC 则不覆盖 |
| 合盖/触屏 | `piano-lid-watch`、`piano-lid.service`、`piano-thp` 覆盖、`piano-touch-reset` | `/usr/local/bin/`、用户级 systemd |
| 并发热点 | `piano-hotspot{,-ctl,-toggle}` | wlan1 做 AP，hostapd 只起一次 |
| USB / OTG | `piano-usbotg`、`90-piano-altmode.conf` | 角色桥接 + alt-mode 模块开机加载 |
| 远程桌面 | `krdp-piano.service` | 用户级，:3389，缺证书自动生成 |
| ToDesk | `todesk-launch`、`todesk-dbus-fix.py`、`pulseaudio` 空壳 | 修静态 libdbus 符号冲突导致的 SIGSEGV |
| 桌面 | `configs/panel-colorizer/*`、`vendor/panel-colorizer/` | Panel Colorizer 预设与本尊 |
| 监控 | `piano-gpu` | devfreq 频率分布 → GPU 占用估算（msm 不导出 busy%） |

细节和踩坑记录在 [docs/device-fixes.md](docs/device-fixes.md)。

## 电源管理（我们自己的方案）

piano 是移动 SoC，**没有 `platform_profile`**——`power-profiles-daemon` 装上也只会跑
`placeholder` 驱动（只有 balanced / power-saver 两个空档位）。X Elite 那类笔记本能
用 PPD，是因为 EC 提供了档位接口，手机上没有。

所以真正干活的是 `device/power-management/piano-power-policy`（用户级服务）：

| 场景 | 变暗 | 熄屏 | 挂起 |
|---|---|---|---|
| 交流供电 | 300 s | 900 s | 1800 s |
| 电池 | 120 s | 300 s | 900 s |

熄屏即锁屏（kscreenlocker `Timeout` 与熄屏对齐），低电 15% 提醒、5% 挂起（充电时不动作，
双电芯取较低的一只）。原值快照在 `~/.local/state/piano-power-policy/original.json`。

电池保养（可选）：`device/power-management/90-piano-charge-limit.rules` 是一份默认全注释
的 udev 规则，取消注释并把 `/etc/udev/rules.d/` 装上，就能把充电上限钉在 80%
（写 `bq27z561-*` 的 `charge_control_end_threshold`）。

## 已知限制

- **ToDesk 窗口闪烁未解决**：已排除 XWayland、软件渲染、ARGB/SHM、合成器；逐帧抓取显示空闲时像素完全不变，只在真实远程会话中出现。
- **USB-C 视频输出未验证**：DP 控制器与 mux 都绑上了驱动，缺的是插扩展坞实测；如果 UCSI 不上报 DP SVID，则要改内核。
- **相机不可用**：需要 `v4l2loopback`，CI 的单独模块编译尚未产出。
- **USB adb 不可用**：内核 `CONFIG_USB_CONFIGFS_F_FS` 没开，Kali 也没有 `android-tools-adbd`；进 Kali 走 Wi-Fi SSH（`kali/kali`）。
- 手写笔、指纹（TEE 侧）、NFC、无线充：不在范围内。
- 构建成功 ≠ 真机可用：换内核/换 DTB 之后，上面那张能力表要重新过一遍。

## 许可

- 内核：GPL-2.0-only（upstream + 本项目补丁 + 移到本仓库的 piano 补丁，原作者署名保留在补丁头部）。
- Kali 用户态脚本思路来自 [sheng-kali-linux](https://github.com/LuKeyC-NetSEC/sheng-kali-linux)（GPL-2.0-only）。
- Panel Colorizer 8.1.0：GPL-3.0，原样 vendored 于 `vendor/panel-colorizer/`。
- `vendor/extract-thp-calibration.py`：来自上游 `tools/`，MIT。

不是小米、Kali 或任何上游项目的官方支持版本。
