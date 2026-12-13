# piano-kali — `kylin-kernel` 分支

**这个分支只做一件事：给小米平板 8 Pro（`piano`）编译内核，供银河麒麟 V10 GFB ARM64 使用。**

不含用户态、不含桌面、不含刷机脚本。Kali / KDE Plasma 那套内容保留在 `kylin` 分支上，与本分支无关。

---

## 目标系统

| 项 | 值 |
|---|---|
| 设备 | Xiaomi Pad 8 Pro（`piano` / `25091RP04C`） |
| SoC | Qualcomm SM8750P（骁龙 8 至尊版） |
| GPU | Adreno 830（freedreno / Mesa 26） |
| 系统 | 银河麒麟桌面操作系统 V10 GFB ARM64（UKUI 3.1 + KWin） |
| 槽位 | B 槽（`boot_b` / `init_boot_b` / `vendor_boot_b`），A 槽保留 Android |
| 根分区 | `linux_rootfs`（`/dev/block/sda36`），cmdline `root=PARTLABEL=linux_rootfs` |

指纹移植的真机基线为 `Linux 7.4.0-rc4-piano9`（2026-12-13，ARM64）。

---

## 目录

| 路径 | 用途 | 参与构建 |
|---|---|---|
| `kernel/patches/` | 我们的内核补丁（基于 `PIANO_BASE` 之后） | ✅ |
| `kernel/fp-driver/` | 侧边指纹的电源、复位、中断和板级设备树 | ✅ |
| `kernel/smcinvoke-direct/smcinvoke.c` | 通过内核 Qualcomm SCM 接口传输 QTEE 请求 | ✅ |
| `kernel/dtb-inputs/stock-base.dtb` | 原厂 `boot_b` 的 FDT（1.3 MB） | ✅ 参考真值 |
| `kernel/dtb-inputs/piano-stock-overlay.dtb` | 原厂 `dtbo_b` 的完整 FDT（706 KB） | ✅ 参考真值 |
| `kernel/vendor_boot/` | `vendor_boot` 1.0 payload | ✅ |
| `tools/prepare-boot-dtb.py` | 生成打包用 DTB | ✅ |
| `tools/apply-gpu-reclaim-fixes.py` | 应用 GPU reclaim 补丁 | ✅ |
| `scripts/mk-bootimg.sh` | 拼 boot 三件套 | ✅ |
| `.github/workflows/kernel.yml` | **内核构建的全部逻辑**（含内核配置） | ✅ |
| `reference/` | 不参与构建的参考材料 | ❌ |
| `reference/dts/sm8750-piano.dts` | 早期整理的板级 DTS（**与实机 DTS 不同步，别当源码用**） | ❌ |
| `reference/drivers/` | p81 面板驱动参考实现 | ❌ |
| `reference/piano.config.legacy` | 旧的配置草稿（**从未生效，别改它**） | ❌ |

---

## ⚠️ 内核配置在哪（重要）

**内核配置不在任何 `.config` 文件里，它内联在 `.github/workflows/kernel.yml` 第 ~304 行：**

```yaml
          cat > ../kali.config <<'EOF'
          CONFIG_LOCALVERSION="-piano9"
          CONFIG_QRTR=y
          ...
          EOF
```

历史上仓库里有过 `kernel/configs/piano.config`，**那个文件从来没被任何工作流读取**（已归档到 `reference/piano.config.legacy`）。改它不会有任何效果——这是踩过的坑。

真正的流程是：

1. `make LLVM=1 defconfig`
2. 按固定顺序合并内核源码树自带的 `arch/arm64/configs/*.config` 片段：
   `sm8750-netfilter` → `sm8750-peripherals` → `sm8750-waydroid` → `sm8750-snap` → `sm8750-virt` → `piano-diagnostic` → `piano-desktop-diag` → `piano-persistent` → `piano-release`
3. 合并 `kernel.yml` 内联的 `kali.config`
4. `make LLVM=1 olddefconfig`
5. 构建后有一组**断言**（`check()`），任何一项不满足整个 job 失败

---

## 构建

### CI（推荐）

Actions → **kernel** → Run workflow

```
kver        v7.4-rc4
piano_ref   1c21cb9895d69c1c5e83ceae68952fedf522644a
fast_only   false
```

产物：`Image`、`config`、`dtb-prepared/piano-boot.dtb`（+ manifest）、`modules/`、`kernel-release`。

> ⚠️ `kernel.yml` 有一道闸：DTB manifest 的 `status` 必须以 `OFFLINE_OVERLAY_VERIFIED` 开头，
> 否则在 “overlay simulation did not verify” 处失败。改 `prepare-boot-dtb.py` 别动这个前缀。

### 在设备上编译

平板本机编译更快（增量 ~20 秒，全量 ~40 分钟）：

```bash
cd /home/kylin/kbuild/linux-sm8750-1c21cb98.../
export PATH=/home/kylin/llvm/clang+llvm-17.0.6/bin:$PATH

# 全量重编（clean 后）
make LLVM=1 ARCH=arm64 -j$(nproc) Image

# 只改 DTS 时
make LLVM=1 ARCH=arm64 qcom/sm8750-xiaomi-piano.dtb
make LLVM=1 ARCH=arm64 Image      # 重新链接

# 产物
arch/arm64/boot/Image             # ≈41 MB（LLVM 17）
arch/arm64/boot/dts/qcom/sm8750-xiaomi-piano.dtb   # ≈145 KB
```

**必须用 LLVM 17。** 系统自带的 `gcc 9.3` 编出的 `Image` 是 51 MB 且无法启动；`clang 10` 版本过低直接报错。

---

## ⚠️ DTB 的真相（血泪教训）

**ARM64 内核不支持内建 DTB。**

`CONFIG_BUILTIN_DTB` 只存在于 riscv / mips / loongson，ARM64 的 `arch/arm64/Kconfig` 根本不定义它，`olddefconfig` 会把它清掉。`drivers/of/Kconfig` 里的 `GENERIC_BUILTIN_DTB` 无 prompt，arm64 不 select。

**这台机器的 DTB 来自 ABL 固件内置：**

| 位置 | `dtb_size` |
|---|---|
| `boot_a`（原厂 Android） | **0** |
| `vendor_boot_b` | **0** |
| `dtbo_b` | 只有 1 个 64 字节的空 entry |

**实测结论（三次都导致开不了机）：**

| 尝试 | 结果 |
|---|---|
| 把 145 KB DTB 塞进 `boot.img` 的 `dtb_size` 字段 | ❌ 白屏（ABL 不读 boot.img 里的 DTB） |
| 把 145 KB 完整 DTB 塞进 `dtbo_b` | ❌ 开不了机（与内置 DTB 冲突） |
| 把 317 字节 overlay 塞进 `dtbo_b` | ❌ 开不了机 |

所以：**改 DTS 编出的 DTB，目前没有可靠途径交给 ABL 使用。** 要改运行时设备树，需要先搞清 ABL 的 dtbo 合并规则（可能需要 base + overlay 分离，或特定 `dtb_id`）。

---

## 侧边指纹的构建与验收

当前构建基线为 `v7.4-rc4`。工作流将 `kernel/fp-driver/mi_fp.c` 复制到
`drivers/misc/`，并在桌面版 DTS 末尾包含 `piano-fingerprint.dtsi`。
补丁 0005 注册 Kconfig 和 Makefile。出厂 DTBO 保持隔离，活动硬件节点
`/soc@0/xiaomi_fingerprint` 直接引用 PM8550 B 的 LDO9、TLMM 73 和 85。
出厂电压为 3.3 V，主线 PLDO 的步进为 8 mV，候选板级配置允许 3.296–3.300 V。

完整构建会检查两个模块、保存 `Module.symvers` 及其 SHA-256，并在合并出厂
配置后执行 `python3 tools/check-piano-fingerprint.py out/dtb-prepared/stock-overlay-simulated.dtb`。
在 `fix/piano-fingerprint` 分支上，构建产物从 Actions 下载。部署时使用同一次
完整构建的内核、设备树和模块，保留上一套可启动产物供回退。

快速流程 `module` 的输入留空时编译 `mi_fp` 和 `smcinvoke`，并附带
`SHA256SUMS`。快速构建缺少设备对应的完整符号表，仅供诊断。更新硬件模块时，
在平板上用出厂库验证打开、上电、复位、固件状态查询、断电和关闭。

同一流程的 `kylin-abi` 检查使用已校验的 openKylin 开发包，在 ARM64 上对照平板
的驱动与应用接口版本、设备结构大小及各回调位置。`hal-check` 用 Android NDK
交叉编译 `piano-goodix-hal-arm64`。在平板上校验产物哈希后，通过现有 Bionic
加载器运行检查。先使用 `--inspect` 确认原厂 HMI 身份和接口版本，再使用
`--open` 检查设备请求与厂商会话的打开、关闭。真机测试需设置超时和进程退出清理。
这两项都只覆盖初始化阶段，录入和匹配另行验收。

验收分三步进行。先确认设备节点和实际电源供应，检查设备的 `irq_count`
能否随按压增长。再由厂商 HAL 确认中断、供电、复位和 TA 交互。最后在
麒麟生物特征管理工具中使用测试手指录入、验证，并核对另一根手指会被拒绝。
2026-12-13 平板临时传输版本已加载 `gfpia` 并关闭句柄。运行时设备树与首版
硬件模块已注册 L9B 和 IRQ。复位后观测到 52 次 IRQ 和 52 条通知。原厂库的
设备打开、上电、复位、断电和关闭成功，固件状态请求返回 ENOTTY。按出厂模块
补充的单字节固件更新标志、时钟提示和芯片信息接口待云端构建和真机验证。
真人按压及麒麟录入、匹配验收仍待完成。

## 真机数据（实测）

| 项 | 值 |
|---|---|
| 屏幕 | 双 DSI，单边 1600×2136 → **3200×2136**，120/144/90 三套时序，DSC + video mode |
| 面板 | `p81_35_02_0b`（备选 `p81_42_02_0a`），亮度 0–0xfff，两颗 `ktz8866` 背光 |
| 触屏 | Novatek NT36532E SPI，实测需 `invert_y` 标定 |
| 音频 | 4× foursemi 功放，单条 **TDM 4 slot**；槽位 `0=左上 1=左下 2=右上 3=右下` |
| 麦克风 | 4× DMIC → Lpass VA Macro（`codec@7660000`），走 `swr2`（`soundwire@7630000`） |
| 键盘 | 磁吸 `nanosic,803` @ I2C 0x4c，纯 HID |
| 存储 | UFS 4.0，MCQ 模式 |
| Wi-Fi/BT | WCN7860（`ath12k` + `hci_uart_qca`），PCIe0 |
| 充电 | PD / PD_PPS / MiPPS；双电芯 `bq27z561-0/-1` + `sc8541` 充电泵 + `xiaomi-mca-usb` |
| USB-C | DRP：`usb_role_switch` + `dio4485`(fsa4480) + `pmic_glink_altmode` |

---

## 已修复的关键问题（改内核时必须保持）

| # | 问题 | 根因 | 修复位置 |
|---|---|---|---|
| 1 | 开机 ~31 秒黑屏 | `CONFIG_QRTR=m` 且无 `qrtr.ko` → `qmi_handle_init()` 失败 → `q6v5_pas` 永久 `-EPROBE_DEFER` → ADSP 起不来 → `pmic_glink` 绑不上 → `pen-boost` 缺失 → 面板 regulator 被关 | `kernel.yml` 内联 config：`QRTR`/`QRTR_SMD`/`QCOM_Q6V5_PAS`/`QCOM_SYSMON`/`RPMSG_QCOM_GLINK_SMEM` 等全部 `=y` |
| 2 | 蓝牙 `hciconfig up` 报 95 | ① `BT_HCIUART_QCA` 是 bool，依赖 tristate 的 `BT_HCIUART(=m)` → 被强制 `n`；② `auto.conf` 未同步导致 `hci_qca.o` 不编译；③ `hci_ldisc.o` 旧产物；④ `btqca.c` 设 `HCI_QUIRK_USE_BDADDR_PROPERTY` 但 DTS 无 `local-bd-address` → 设备判 `HCI_UNCONFIGURED` | Kconfig 改为依赖 `BT_HCIUART_SERDEV`；删 `btqca.c` 里两行 `hci_set_quirk()`；`make syncconfig` + 全量重编 |
| 3 | GPU 合成 CPU 600% | 内核把 speedbin 拼进 chip id，Mesa 认不出 Adreno 830 | `kernel/patches/` |

> `CONFIG_BT_HCIUART_SERDEV` 是 **bool**，写成 `=m` 会让整个 QCA 配置失效；`CONFIG_BT_HCIUART_QCA` 同样是 bool。

---

## 未解决的问题

| 问题 | 现状 | 下一步 |
|---|---|---|
| **麦克风 EIO** | `swr2` 默认 `status = "disabled"`；`va_macro` 报 `supply vdd-micb not found, using dummy regulator`；ADSP 枚举不到 DMIC → capture graph 建不起来 → `arecord` 返回 EIO。`amixer` 层面的 `VA DEC0 MUX` / `VA DMIC MUX0` 设对了也没用（缺的是底层通路） | 补 `vdd-micb-supply`（参考上游 `glymur-crd.dtsi`：`= <&vreg_l1b_e0_1p8>`）+ 补 `pinctrl-0`（4 组 DMIC data）+ 确认 `qcom,dmic-sample-rate`。`swr2` 是否必须启用待验证（Piano 无外挂 wcd939x codec） |
| **DTB 无法生效** | 见上节 | 研究 ABL dtbo 合并规则 |
| **CPU 显示 Unknown** | `ukui-control-center::getCpuInfo()` 只认 `model name`（x86）和 `Hardware`（老 ARM32），ARM64 两者都没有 | DTS 无关，需在 `arch/arm64/kernel/cpuinfo.c::c_show()` 加 `seq_printf(m, "Hardware\t: %s\n", ...)` |

---

## 刷机与回滚

```bash
# 备份（每次刷之前）
adb shell "su -c 'dd if=/dev/block/by-name/boot_b of=/data/local/tmp/boot_b.bak bs=1M'"

# 刷入
adb shell "su -c 'dd if=/data/local/tmp/boot-new.img of=/dev/block/by-name/boot_b bs=1M'"
adb shell "su -c 'sync && md5sum /dev/block/by-name/boot_b'"

# 校验一致后重启
adb shell "su -c 'reboot'"
```

**已知能启动的备份**（rc2，无 DTB）：

```
boot_b-predtb.img   md5 de194ec59ff509a253ef81b2772c1a02
原厂 dtbo_b.bak     md5 824ba689552b256a2e490e595a5803ab
```

`boot.img` 必须是 **header v4 + AVB footer**（`--partition_size 100663296`）。手工拼装时注意：
kernel 从 **offset 4096** 开始，末尾 512 字节是 `vbmeta`（`algo=0`），最末 64 字节是 `AVBf` footer。

**绝对不要写**：`boot_a` / `init_boot_a` / `vendor_boot_a` / `userdata` / `vbmeta` / `persist` / `ipados` / GPT。

---

## 许可

- 内核：GPL-2.0-only（upstream + 本项目补丁，原作者署名保留在补丁头部）
- `reference/drivers/` 的面板驱动源自上游，署名见文件头
