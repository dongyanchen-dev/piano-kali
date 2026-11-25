# 第三方来源与许可

保留上游 [sheng-pmos-builds](https://github.com/alghiffaryfa19/sheng-pmos-builds) Git 历史和根 [GPL-3.0 许可证](LICENSE)。不同组件按各自文件头/上游许可证处理；以下列出源码和资产来源，不把单一许可证套用所有外部产物。本项目的适配修改记录于 Git 提交与 patch。

| 组件 | 固定来源/入口 | 许可与分发说明 |
| --- | --- | --- |
| Piano MSM GPU 回收补丁 | [yzddmr6/linux-sm8750-piano](https://github.com/yzddmr6/linux-sm8750-piano)，`e11a25e13387eee5df54ce8f610ba1d50fff7b01`、`da4b783e34bd05d7451a6f904fbf567af1215f99`；原作者 yzddmr6，保留原 Co-Authored-By；哈希见 [manifest](kernel/patches/gpu-reclaim-fixes.json) | GPL-2.0-only；完整补丁保留提交说明与作者，不附加代签 DCO；测试中的 C 上下文来自 GPL-2.0-only 的 Linux v7.4-rc3 |
| v4l2loopback | [umlaeute/v4l2loopback](https://github.com/umlaeute/v4l2loopback)，`v0.15.4` / `0f9ee86760b7f2bea174b7e3e7a1d38845da0ab4` | GPL-2.0-only；构建时克隆并校验提交号，不随仓库提交二进制 |
| Linux sheng | [ianchb/sm8550-mainline](https://github.com/ianchb/sm8550-mainline)，commit `87ac0f2347eb433933841e6854950dd90e96e6b2` | 驱动补丁遵循 GPL-2.0-only；不随仓库提交内核二进制 |
| Mesa Freedreno/Turnip | [Mesa 26.3.1](https://docs.mesa3d.org/relnotes/26.3.1.html) / Kali-Debian 打包26.1.6-1；固定归档见 [GPU provenance](device/gpu-driver/provenance.json) | 上游各文件多为 MIT、亦含其他许可；保留 Mesa 与 Debian copyright、许可证及发行版补丁，打包规则保留 Thierry Reding 版权；仓库只提供构建适配，不提交 ELF |
| 固件/触屏/硬件库 | [sources.json](configs/sources.json) 内固定提交、下载和哈希 | 各上游许可；构建时获取，不把缓存打包入源仓库 |
| Debian sheng 音频适配 | [alghiffaryfa19/debian-sheng](https://github.com/alghiffaryfa19/debian-sheng) | 固定来源见 sources.json，保留上游声明 |
| PIN 认证 | [ianchb/sheng_devauth](https://github.com/ianchb/sheng_devauth)，`bac03b5bcfefa1467ebad490edd910a6cef8a207` | patch与上游依赖分开；静态依赖含各自 libs/LICENSE，重新分发前核查 |
| MiPPS 适配 | [ianchb/xiaomi-mipps-auth](https://github.com/ianchb/xiaomi-mipps-auth)，`9176efbdf276b874fc0a97912a914449a88155fb`；优先对照 [MiCode 官方 sheng-u-oss](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/tree/29db5d592c5b577aa9d9611da988a5e071d100dd) | GPL-2.0-only；固定来源/SHA见charging/provenance；仅提交补丁/准备器/模拟测试和去敏结果，不复制认证常量或运行材料；已在本机增量部署 |
| Plasma NM | [KDE/plasma-nm](https://github.com/KDE/plasma-nm)，`b6c03fe24b30d2a963a41dd83784e36086d7257e` | applet与库按原文件 SPDX；打包保留 GPL/LGPL 文本 |
| 控制中心 | [Kontrol Center](https://github.com/ItsNotMeBro87/plasma6-kontrol-center)，`137ba6c3b441c69dd3e59052ac9e8124367f40b4` | GPL-3.0-or-later；构建器保留 LICENSE、图标说明和新增 NOTICE |
| 自定义任务效果/手势 | [device/recents/LICENSE](device/recents/LICENSE) | MIT，保留文件头与许可证 |
| Linexin 抽屉与 Dock | [Petexy/Linexin-Launcher](https://github.com/Petexy/Linexin-Launcher)，`43da5eab6e367f96f8e1aca9a90867a4289a9557` | GPL-3.0-or-later；固定归档哈希见 drawer-provenance，构建保留 LICENSE/NOTICE，Dock 提取文件保留 Petexy 版权 |
| 原生桌面触控集成 | [device/desktop-touch-guard](device/desktop-touch-guard/README.md) | GPL-3.0-or-later，链接匹配的 KWin 开发库 |
| 原生 Alt+Tab 布局 | 系统安装的 KWin thumbnail_grid | 复制时保留作者/许可，仅改导航边界 |
| Panel Colorizer | [luisbocanegra/plasma-panel-colorizer](https://github.com/luisbocanegra/plasma-panel-colorizer)，`a8f8b1cee7bbc670cf2a5f5d194c24c314073b82` | 外部安装；插件需匹配 Qt/Plasma |
| Colloid | [vinceliuice/Colloid-icon-theme](https://github.com/vinceliuice/Colloid-icon-theme)，`ceac6608ecd0e40025cbc2ebbd32bf0e0f4ebc6a` | 外部主题，保留其许可 |
| Redmi Clock / Lagtrain | KDE Store 2175475 / 2124802 | 仓库仅提供天气/布局修改，不包含原包 |
| 水杉输入法 | [metasequoiaime/msime](https://github.com/metasequoiaime/msime/releases/tag/linux-v0.16.1) | 官方 ARM64 包外部安装；不分发运行数据/账户/模型缓存 |
| Fcitx5 OSK | [fortime/fcitx5-osk](https://github.com/fortime/fcitx5-osk)，tag `0.2.1` → commit `76a33b65b1c72519788c09cfb9f94c1df0f61949` | MIT；UI 补丁/衍生键集保持 MIT 声明，集成辅助脚本各自保留 SPDX |
| FUTO 原生输入适配 | [futo-org/android-keyboard](https://github.com/futo-org/android-keyboard)，`7d61ab4132cfcbb7aa713190d934f0125dc38b03`；布局子模块固定于 [provenance](device/futo-keyboard/provenance.json) | 上游 FUTO Source First License 1.1-kb，修改与分发有非商业限制；保留逐文件版权；布局 Apache-2.0，新 Linux 适配器 MIT。非完整 Android 应用，不混同 GPL/MIT 再许可；构建后安装上游 LICENSE/NOTICE |
| Burp Suite | [PortSwigger 官方下载](https://portswigger.net/burp/releases) | 商业软件，仅提供性能参数；不分发安装包/许可证/激活工具 |
| Miku 壁纸 | [桌面来源](device/theme/wallpaper.json)、[锁屏来源](device/theme/lockscreen-wallpaper.json) | 仅来源、作者与哈希；图片不随仓库分发，下载/使用自行核查原作者条件 |
| KDE Wayland 锁屏键盘 | `KDE/plasma-workspace@v6.7.4` 的 `lookandfeel/components/VirtualKeyboard_wayland.qml` | [锁屏专用适配](device/theme/lockscreen/ShengVirtualKeyboard.qml)，保留原作者与 LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL 声明；未修改 PAM 验证 |
| 小米PIN连接状态参考 | `MiCode/Xiaomi_Kernel_OpenSource@29db5d592c5b577aa9d9611da988a5e071d100dd` 的 `drivers/power/supply/pogoChg/extSOC/nanosic_platform.c` | Nanosic / GPL-2.0；[热插拔适配](device/keyboard-driver/0002-fix-hotplug-input-restore.patch)参考其连接状态解析，继续保留原主线HID作者与许可证 |
| PowerDevil原生电源适配 | KDE 6.7.4 `7c97bbcd0e90ccb43eca1debd36191fc97f9f987` / Debian 4:6.7.4-2 | 保留原版权、许可证及Debian补丁；本地C++适配GPL-2.0-or-later，[固定归档与补丁](device/power-management/provenance.json) |
| PowerDevil亮度恢复回移 | KDE Plasma/6.7官方修复 [`76dc5ace88031d03a86acd93767730e389e2b8ab`](https://github.com/KDE/powerdevil/commit/76dc5ace88031d03a86acd93767730e389e2b8ab) | 原样保留Jakob Petsovits/Petru Mare提交署名、原源码许可证及补丁内容；SHA-256固定于power-management/provenance，本地回归测试GPL-2.0-or-later |

根目录三张 JPEG 和 `parted` 为继承自上游的历史文件，不是本次桌面资产或新部署必要工具。新流程使用发行版工具，不执行旧 `parted`。历史 postmarketOS 文档/工作流仅供参考。

本仓库不授予小米、Kali、澎湃、Miku 等名称/角色的商标或图像权利。发行可安装二进制前应随包附对应许可证与可获取源码，并检查第三方依赖的再分发条件。
