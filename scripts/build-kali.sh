#!/bin/bash
# Build a Kali Linux ARM64 (KDE Plasma) root filesystem for the Xiaomi Pad 8 Pro
# (piano, SM8750P), using the kernel, firmware and device packages released by
# the xiaomipad-8pro-mainline project.
#
# The device port is not modified here: this script only installs its released
# binaries into a Kali userland and rewrites the boot image command line so the
# root filesystem lives on the existing `userdata` partition (Kali-only device,
# Android is intentionally discarded, the `ipados` partition used by UniXNU is
# never touched).
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive
export LC_ALL=C.UTF-8 LANG=C.UTF-8

PROJECT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
CONFIG="$PROJECT/configs/piano.json"
BUILD_DIR=${BUILD_DIR:-"$PROJECT/.work/build"}
ASSET_DIR=${ASSET_DIR:-"$PROJECT/.work/assets"}
OUT_DIR=${OUT_DIR:-"$PROJECT/out"}
IMAGE_SIZE=${IMAGE_SIZE:-20G}
KALI_MIRROR=${KALI_MIRROR:-https://kali.download/kali}
KALI_PASSWORD=${KALI_PASSWORD:-kali}
ROOTFS="$BUILD_DIR/rootfs"
ROOT_IMG="$BUILD_DIR/root.img"

cfg() { python3 -c "import json;d=json.load(open('$CONFIG'));print($1)"; }
DEVICE_KERNEL=$(cfg "d['upstream']['kernel_release']")
RELEASE=$(cfg "d['upstream']['release']")
HOSTNAME=$(cfg "d['kali']['hostname']")

step() { echo; echo "===== $* ====="; }

if (( EUID != 0 )); then
    echo 'Run this script as root on Linux.' >&2
    exit 1
fi
for tool in debootstrap img2simg mkfs.ext4 e2fsck python3 curl unzip; do
    command -v "$tool" >/dev/null || { echo "Missing build dependency: $tool" >&2; exit 1; }
done
NATIVE=0
[[ "$(uname -m)" == aarch64 ]] && NATIVE=1
QEMU=''
if (( ! NATIVE )); then
    QEMU=$(command -v qemu-aarch64-static || command -v qemu-aarch64)
    [[ -n "$QEMU" ]] || { echo 'qemu-aarch64-static is required on non-ARM64 builders' >&2; exit 1; }
fi

mkdir -p "$BUILD_DIR" "$ROOTFS" "$ASSET_DIR" "$OUT_DIR"
cleanup() {
    for target in dev/pts dev proc sys ''; do
        if mountpoint -q "$ROOTFS${target:+/$target}"; then
            umount "$ROOTFS${target:+/$target}" || true
        fi
    done
}
trap cleanup EXIT

step "fetch pinned piano release assets"
ASSET_DIR="$ASSET_DIR" bash "$PROJECT/scripts/fetch-assets.sh"

step "create Kali root filesystem image ($IMAGE_SIZE)"
KEYRING=/usr/share/keyrings/kali-archive-keyring.gpg
if [[ ! -s "$KEYRING" ]]; then
    KEYRING="$ASSET_DIR/kali-archive-keyring.gpg"
    curl --fail --location --retry 3 https://archive.kali.org/archive-keyring.gpg -o "$KEYRING"
fi
[[ -e "$ROOT_IMG" ]] && { echo "$ROOT_IMG exists; remove $BUILD_DIR first" >&2; exit 1; }
truncate -s "$IMAGE_SIZE" "$ROOT_IMG"
mkfs.ext4 -F -L kali-piano -O '^metadata_csum_seed,^orphan_file' "$ROOT_IMG"
mount -o loop "$ROOT_IMG" "$ROOTFS"
[[ -f /usr/share/debootstrap/scripts/kali-rolling ]] || ln -s sid /usr/share/debootstrap/scripts/kali-rolling
if (( NATIVE )); then
    debootstrap --arch=arm64 --keyring="$KEYRING" \
        --components=main,contrib,non-free,non-free-firmware \
        kali-rolling "$ROOTFS" "$KALI_MIRROR"
else
    debootstrap --foreign --arch=arm64 --keyring="$KEYRING" \
        --components=main,contrib,non-free,non-free-firmware \
        kali-rolling "$ROOTFS" "$KALI_MIRROR"
    install -m 0755 "$QEMU" "$ROOTFS/usr/bin/qemu-aarch64-static"
    chroot "$ROOTFS" /debootstrap/debootstrap --second-stage
fi

mount --bind /dev "$ROOTFS/dev"
mount -t devpts devpts "$ROOTFS/dev/pts"
mount -t proc proc "$ROOTFS/proc"
mount -t sysfs sysfs "$ROOTFS/sys"
rm -f "$ROOTFS/etc/resolv.conf"
cp -L /etc/resolv.conf "$ROOTFS/etc/resolv.conf"
install -Dm 0644 "$KEYRING" "$ROOTFS/usr/share/keyrings/kali-archive-keyring.gpg"
printf 'deb [signed-by=/usr/share/keyrings/kali-archive-keyring.gpg] %s kali-rolling main contrib non-free non-free-firmware\n' \
    "$KALI_MIRROR" > "$ROOTFS/etc/apt/sources.list"
printf '#!/bin/sh\nexit 101\n' > "$ROOTFS/usr/sbin/policy-rc.d"
chmod 0755 "$ROOTFS/usr/sbin/policy-rc.d"

step "install Kali desktop and tools"
chroot "$ROOTFS" apt-get update
chroot "$ROOTFS" apt-get install -y --no-install-recommends \
    kali-archive-keyring kali-defaults kali-desktop-kde kali-tools-top10 \
    systemd-sysv sudo locales tzdata ca-certificates openssh-server \
    network-manager plasma-nm bluedevil wpasupplicant wireless-regdb iw rfkill \
    sddm systemsettings plasma-keyboard qt6-virtualkeyboard-plugin konsole dolphin \
    kscreen kinfocenter kde-config-gtk-style kwin-addons breeze-gtk-theme \
    plasma-workspace-wallpapers filelight kclock krdp \
    pipewire-audio pulseaudio-utils playerctl brightnessctl brightness-udev wl-clipboard \
    libgl1-mesa-dri mesa-vulkan-drivers xserver-xorg-input-libinput \
    fonts-noto-cjk fonts-noto-color-emoji firefox-esr \
    dbus-user-session python3-dbus python3-gi python3-pyudev polkitd pkexec usbutils pciutils dnsmasq-base \
    e2fsprogs kmod qrtr-tools rmtfs tqftpserv bluez libkscreen-bin \
    systemd-timesyncd util-linux-extra zstd systemd-zram-generator \
    alsa-utils alsa-ucm-conf rtkit powerdevil plasma-pa hostapd kdialog \
    gvfs-backends \
    fcitx5 fcitx5-frontend-qt6 fcitx5-chinese-addons fcitx5-config-qt \
    xdg-desktop-portal xdg-desktop-portal-kde dbus-x11 \
    device-tree-compiler dracut libpam-modules openssl

step "extract piano packages"
mkdir -p "$BUILD_DIR/debs"
unzip -o -j "$ASSET_DIR/piano-ubuntu-$RELEASE-packages.zip" 'debs/*' -d "$BUILD_DIR/debs" >/dev/null
ls "$BUILD_DIR/debs" | sed -n '1,20p'
DEB="$BUILD_DIR/debs"

step "install piano kernel, firmware and device packages"
install -m 0755 "$PROJECT/device/install-piano-debs.sh" "$ROOTFS/tmp/install-piano-debs.sh"
mkdir -p "$ROOTFS/tmp/piano-debs"
cp "$DEB"/*.deb "$ROOTFS/tmp/piano-debs/"
set +e
chroot "$ROOTFS" /bin/sh /tmp/install-piano-debs.sh > "$OUT_DIR/piano-debs.log" 2>&1
DEB_STATUS=$?
set -e
tail -n 25 "$OUT_DIR/piano-debs.log"
echo "package installer exit=$DEB_STATUS"
chroot "$ROOTFS" dpkg --configure -a >/dev/null 2>&1 || true
chroot "$ROOTFS" apt-get -f install -y --no-install-recommends >/dev/null 2>&1 || true

step "configure Kali for piano"
ln -sf /usr/share/zoneinfo/Asia/Shanghai "$ROOTFS/etc/localtime"
printf 'Asia/Shanghai\n' > "$ROOTFS/etc/timezone"
printf 'en_US.UTF-8 UTF-8\nzh_CN.UTF-8 UTF-8\n' > "$ROOTFS/etc/locale.gen"
chroot "$ROOTFS" locale-gen
printf 'LANG=zh_CN.UTF-8\n' > "$ROOTFS/etc/default/locale"
printf '%s\n' "$HOSTNAME" > "$ROOTFS/etc/hostname"
printf '127.0.0.1 localhost\n127.0.1.1 %s\n::1 localhost ip6-localhost ip6-loopback\n' "$HOSTNAME" > "$ROOTFS/etc/hosts"
install -m 0644 "$PROJECT/device/fstab" "$ROOTFS/etc/fstab"
install -Dm 0755 "$PROJECT/device/piano-grow" "$ROOTFS/usr/libexec/piano/piano-grow"
install -Dm 0644 "$PROJECT/device/piano-grow.service" "$ROOTFS/etc/systemd/system/piano-grow.service"
install -Dm 0755 "$PROJECT/device/piano-thp-calibrate" "$ROOTFS/usr/libexec/piano/piano-thp-calibrate"
install -Dm 0644 "$PROJECT/device/piano-thp-calibrate.service" "$ROOTFS/etc/systemd/system/piano-thp-calibrate.service"
install -d "$ROOTFS/usr/share/alsa/ucm2"
cp -a "$PROJECT/vendor/audio/ucm2/." "$ROOTFS/usr/share/alsa/ucm2/"
chmod -R a+rX "$ROOTFS/usr/share/alsa/ucm2"
# 四只扬声器的声道映射：UCM 假设 ch0=TL/ch1=TR/ch2=BL/ch3=BR，piano 实测是
# TL/BL/TR/BR，直接用 UCM 会让右声道从左下出。这里用一个 ALSA route PCM 把
# 立体声上混成 4 声道，再让 PipeWire 把它注册成默认输出（配置文件必须 644，
# 否则 PipeWire 以普通用户读不到，sink 会退回 auto_null）。
install -d "$ROOTFS/etc/alsa/conf.d" "$ROOTFS/etc/pipewire/pipewire.conf.d"
install -Dm 0644 "$PROJECT/device/99-piano-stereo.conf" \
    "$ROOTFS/etc/alsa/conf.d/99-piano-stereo.conf"
install -Dm 0644 "$PROJECT/device/99-piano-upmix.conf" \
    "$ROOTFS/etc/pipewire/pipewire.conf.d/99-piano-upmix.conf"
install -d "$ROOTFS/etc/systemd/logind.conf.d"
printf '[Login]\nHandleLidSwitch=lock\nHandleLidSwitchExternalPower=lock\nHandleLidSwitchDocked=ignore\nHandlePowerKey=ignore\nHandlePowerKeyLongPress=ignore\n' \
    > "$ROOTFS/etc/systemd/logind.conf.d/99-kali-tablet.conf"
install -Dm 0755 "$PROJECT/device/piano-swap" "$ROOTFS/usr/libexec/piano/piano-swap"
install -Dm 0644 /dev/stdin "$ROOTFS/etc/systemd/system/piano-swap.service" <<'EOF'
[Unit]
Description=Create the UFS swapfile
After=local-fs.target
ConditionPathExists=!/swapfile

[Service]
Type=oneshot
ExecStart=/usr/libexec/piano/piano-swap
RemainAfterExit=yes

[Install]
WantedBy=multi-user.target
EOF
install -Dm 0755 "$PROJECT/device/piano-volkeys" "$ROOTFS/home/kali/.local/bin/piano-volkeys"
install -Dm 0644 "$PROJECT/device/70-piano-input-uaccess.rules" "$ROOTFS/etc/udev/rules.d/70-piano-input-uaccess.rules"
install -Dm 0644 /dev/stdin "$ROOTFS/home/kali/.config/systemd/user/piano-volkeys.service" <<'EOF'
[Unit]
Description=Piano hardware volume keys
[Service]
ExecStart=/home/kali/.local/bin/piano-volkeys
Restart=always
[Install]
WantedBy=default.target
EOF
install -d "$ROOTFS/home/kali/.config/systemd/user/default.target.wants"
ln -sf /home/kali/.config/systemd/user/piano-volkeys.service \
    "$ROOTFS/home/kali/.config/systemd/user/default.target.wants/piano-volkeys.service"
chroot "$ROOTFS" chown -R kali:kali /home/kali/.local || true
install -Dm 0755 "$PROJECT/device/piano-privacy" "$ROOTFS/usr/libexec/piano-privacy"
# sheng-tablet-controls 从 1.0-6 起自带 /usr/bin/sheng-privacy（python 前端，走
# sheng-privacy@.service）。已经有包提供的版本时不要再拿我们的三行 shim 覆盖它，
# 否则控制中心的隐私开关会指向旧的 /usr/libexec/piano-privacy 入口。
if [[ ! -e "$ROOTFS/usr/bin/sheng-privacy" ]]; then
    install -Dm 0755 "$PROJECT/device/sheng-privacy" "$ROOTFS/usr/bin/sheng-privacy"
fi
install -Dm 0440 "$PROJECT/device/50-piano-privacy.sudoers" "$ROOTFS/etc/sudoers.d/50-piano-privacy"
printf '#!/bin/sh\nexit 0\n' > "$ROOTFS/usr/libexec/sheng-privacy-bpf"
chmod 0755 "$ROOTFS/usr/libexec/sheng-privacy-bpf"
install -Dm 0755 "$PROJECT/device/piano-ipados" "$ROOTFS/usr/sbin/piano-ipados"
install -Dm 0644 "$PROJECT/device/90-piano-ipados.rules" "$ROOTFS/etc/udev/rules.d/90-piano-ipados.rules"

# ---- 设备侧修复：触屏 / 合盖 / 热点 / 蓝牙地址 / 远端桌面 ----
# 这些是刷完镜像后在真机上一点点调出来的东西，缺了任何一项都会明显退化：
#   - 60-piano-input-video.rules  : /dev/input/event* 归到 video 组，合盖监听才读得到
#   - piano-lidwatch              : SW_LID 不发事件，靠 nanosic_hinge + DPMS 双通道补
#   - piano-thp-override.conf     : 触屏流在会话切换后会短暂不可用，改成 Restart=always
#   - piano-hotspot*              : wlan1 并发热点（反复启停 hostapd 会打挂 ath12k）
#   - piano-bluetooth-address     : 出厂 BT MAC 在 persist 分区，Kali 读不到
#   - todesk-launch / dbus 修补   : ToDesk 静态链的旧 libdbus 会撞系统符号而 SIGSEGV
install -Dm 0644 "$PROJECT/device/60-piano-input-video.rules" \
    "$ROOTFS/etc/udev/rules.d/60-piano-input-video.rules"
install -Dm 0755 "$PROJECT/device/piano-lid-watch" "$ROOTFS/usr/local/bin/piano-lidwatch"
install -Dm 0755 "$PROJECT/device/piano-touch-reset" "$ROOTFS/usr/local/bin/piano-touch-reset"
install -Dm 0755 "$PROJECT/device/piano-gpu" "$ROOTFS/usr/local/bin/piano-gpu"
install -Dm 0755 "$PROJECT/device/piano-restart-touch" "$ROOTFS/usr/local/bin/piano-restart-touch"
install -Dm 0644 "$PROJECT/device/piano-thp-override.conf" \
    "$ROOTFS/etc/systemd/system/piano-thp.service.d/override.conf"
# 我们自己的电源策略（上游那套 PowerDevil 补丁只认 sheng 6S Pro，piano 被门控跳过）
# 相机：镜像里的 piano-camera* deb 是旧版（前后摄切换 0 帧、灯不灭），
# 用 device/camera/ 里的上游源码重编 camerad 和应用，覆盖 deb 里的旧二进制。
# 平板真机上调出来、由 CI 一并打进镜像的增量（见 vendor/addons/）
step "install the on-device addons (desktop debs, Mesa 26.3.1)"
if [[ -f "$PROJECT/vendor/addons/piano-addons-debs.tar.xz" ]]; then
    rm -rf "$BUILD_DIR/addons" && mkdir -p "$BUILD_DIR/addons"
    tar xf "$PROJECT/vendor/addons/piano-addons-debs.tar.xz" -C "$BUILD_DIR/addons"
    # 直接用 dpkg-deb -x 覆盖展开，不走 apt/dpkg 的依赖求解：
    # 这些包是 Debian 源码在我们平板上重编的，依赖的都是镜像里已有的 KDE 包；
    # 之前用 apt-get install 在 2h19m 处把构建拖死了，而且日志都没留下。
    for deb in "$BUILD_DIR"/addons/*.deb; do
        dpkg-deb -x "$deb" "$ROOTFS"
    done
    chroot "$ROOTFS" ldconfig || true
    chroot "$ROOTFS" sh -c 'command -v kbuildsycoca6 >/dev/null && kbuildsycoca6 --noincremental' || true
fi
if [[ -f "$PROJECT/vendor/addons/piano-mesa-26.3.1.tar.xz" ]]; then
    install -d "$ROOTFS/opt/piano"
    tar xf "$PROJECT/vendor/addons/piano-mesa-26.3.1.tar.xz" -C "$ROOTFS/opt/piano"
    printf '/opt/piano/mesa-26.3.1/lib/aarch64-linux-gnu\n' > "$ROOTFS/etc/ld.so.conf.d/99-piano-mesa-2631.conf"
    install -Dm 0644 /dev/stdin "$ROOTFS/etc/environment.d/90-piano-mesa.conf" <<'MESAENV'
LIBGL_DRIVERS_PATH=/opt/piano/mesa-26.3.1/lib/aarch64-linux-gnu/dri
VK_ICD_FILENAMES=/opt/piano/mesa-26.3.1/share/vulkan/icd.d/freedreno_icd.aarch64.json
MESAENV
    chroot "$ROOTFS" ldconfig || true
fi

bash "$PROJECT/scripts/build-piano-camera.sh" "$ROOTFS" || \
    echo "WARN: piano-camera rebuild failed; image keeps the packaged binaries"
install -Dm 0755 "$PROJECT/device/camera/piano-camera.py" "$ROOTFS/usr/bin/piano-camera"
install -Dm 0644 "$PROJECT/device/camera/io.github.yzddmr6.PianoCamera.desktop" \
    "$ROOTFS/usr/share/applications/io.github.yzddmr6.PianoCamera.desktop"

install -Dm 0755 "$PROJECT/device/power-management/piano-power-policy" "$ROOTFS/usr/local/bin/piano-power-policy"
install -Dm 0755 "$PROJECT/device/power-management/piano-charge-limit" "$ROOTFS/usr/local/bin/piano-charge-limit"
install -Dm 0440 "$PROJECT/device/power-management/50-piano-charge-limit.sudoers" \
    "$ROOTFS/etc/sudoers.d/50-piano-charge-limit"
install -Dm 0644 "$PROJECT/device/power-management/piano-charge-limit.desktop" \
    "$ROOTFS/usr/share/applications/piano-charge-limit.desktop"
install -Dm 0755 "$PROJECT/device/power-management/piano-charge-limit.desktop" \
    "$ROOTFS/home/kali/Desktop/piano-charge-limit.desktop"
install -Dm 0644 "$PROJECT/device/power-management/piano-power-policy.service" \
    "$ROOTFS/home/kali/.config/systemd/user/piano-power-policy.service"
install -d "$ROOTFS/home/kali/.config/systemd/user/plasma-workspace.target.wants"
ln -sf /home/kali/.config/systemd/user/piano-power-policy.service \
    "$ROOTFS/home/kali/.config/systemd/user/plasma-workspace.target.wants/piano-power-policy.service"
install -Dm 0644 "$PROJECT/device/piano-lid.service" "$ROOTFS/home/kali/.config/systemd/user/piano-lid.service"
install -d "$ROOTFS/home/kali/.config/systemd/user/plasma-workspace.target.wants"
ln -sf /home/kali/.config/systemd/user/piano-lid.service \
    "$ROOTFS/home/kali/.config/systemd/user/plasma-workspace.target.wants/piano-lid.service"
install -Dm 0755 "$PROJECT/device/piano-hotspot" "$ROOTFS/usr/local/bin/piano-hotspot"
install -Dm 0755 "$PROJECT/device/piano-hotspot-ctl" "$ROOTFS/usr/local/bin/piano-hotspot-ctl"
install -Dm 0755 "$PROJECT/device/piano-hotspot-toggle" "$ROOTFS/usr/local/bin/piano-hotspot-toggle"
install -Dm 0644 "$PROJECT/device/piano-hotspot.service" "$ROOTFS/etc/systemd/system/piano-hotspot.service"
install -Dm 0755 "$PROJECT/scripts/piano-bluetooth-address.py" "$ROOTFS/usr/libexec/piano-bluetooth-address"
install -Dm 0755 "$PROJECT/device/todesk-launch" "$ROOTFS/usr/local/bin/todesk-launch"
install -Dm 0755 "$PROJECT/device/todesk-dbus-fix.py" "$ROOTFS/usr/local/bin/todesk-dbus-fix.py"
# ToDesk 会 exec pulseaudio 探测音频；本机走 PipeWire，一个返回 0 的空壳就够
install -Dm 0755 "$PROJECT/device/piano-pulseaudio" "$ROOTFS/usr/local/bin/pulseaudio"
install -Dm 0644 "$PROJECT/device/todesk-autostart.desktop" \
    "$ROOTFS/home/kali/.config/autostart/todesk.desktop"
for preset in Piano-Dock Piano-Top; do
    install -Dm 0644 "$PROJECT/configs/panel-colorizer/$preset/settings.json" \
        "$ROOTFS/home/kali/.config/panel-colorizer/presets/$preset/settings.json"
done

# Panel Colorizer 本体（KDE Store luisbocanegra.panel.colorizer 8.1.0，GPL-3.0）
# 只推预设是不够的：plasmoid 本身不装，预设没有宿主。
install -d "$ROOTFS/home/kali/.local/share/plasma/plasmoids"
rm -rf "$ROOTFS/home/kali/.local/share/plasma/plasmoids/luisbocanegra.panel.colorizer"
cp -a "$PROJECT/vendor/panel-colorizer" \
    "$ROOTFS/home/kali/.local/share/plasma/plasmoids/luisbocanegra.panel.colorizer"

# 电源策略：默认 5 分钟变暗 / AC 1 小时熄屏 / 电池 30 分钟熄屏并挂起，
# 电源键短按 = 锁屏(16)、长按 = 关机(8)。平板上这组值实测不闪屏不误睡。
install -Dm 0644 "$PROJECT/device/powerdevilrc" "$ROOTFS/home/kali/.config/powerdevilrc"

# KDE 自带 RDP 服务（krdp 6.7.4-1），:3389，开机随 plasma-workspace 起来
# OTG：mainline 没有 Android 里那套「充电器检测 -> 拨 USB 角色」的胶水，
# 用 userspace 桥接（mca 的 otg_plugin -> usb_role_switch）。见 docs/device-fixes.md。
install -Dm 0755 "$PROJECT/device/piano-usbotg" "$ROOTFS/usr/local/bin/piano-usbotg"
# DP alt-mode：pmic_glink_altmode 不按 modalias 自动加载，必须点名，否则扩展坞的
# HDMI 永远协商不出 DP（UCSI 收不到 SVID 0xff01）。
install -Dm 0644 "$PROJECT/device/90-piano-altmode.conf" "$ROOTFS/etc/modules-load.d/90-piano-altmode.conf"
install -Dm 0644 "$PROJECT/device/90-piano-video.conf" "$ROOTFS/etc/modules-load.d/90-piano-video.conf"

install -Dm 0644 "$PROJECT/device/piano-usbotg.service" "$ROOTFS/etc/systemd/system/piano-usbotg.service"
install -d "$ROOTFS/etc/systemd/system/multi-user.target.wants"
ln -sf /etc/systemd/system/piano-usbotg.service \
    "$ROOTFS/etc/systemd/system/multi-user.target.wants/piano-usbotg.service"

install -Dm 0644 "$PROJECT/device/krdp-piano.service" "$ROOTFS/home/kali/.config/systemd/user/krdp-piano.service"
ln -sf /home/kali/.config/systemd/user/krdp-piano.service \
    "$ROOTFS/home/kali/.config/systemd/user/plasma-workspace.target.wants/krdp-piano.service"

install -Dm 0755 "$PROJECT/vendor/extract-thp-calibration.py" "$ROOTFS/usr/lib/piano/extract-thp-calibration.py"
install -d "$ROOTFS/etc/piano"
printf 'THP calibration is unit specific. piano-thp-calibrate extracts it from the stock odm partition\non first boot; if that fails, copy the JSON from the Android side to /etc/piano/thp-calibration.json.\n' \
    > "$ROOTFS/etc/piano/README"

if [[ -f "$ROOTFS/usr/share/wayland-sessions/plasma.desktop" ]]; then
    SESSION=plasma.desktop
elif [[ -f "$ROOTFS/usr/share/wayland-sessions/plasmawayland.desktop" ]]; then
    SESSION=plasmawayland.desktop
else
    echo 'Plasma Wayland session was not installed.' >&2
    exit 1
fi
install -d "$ROOTFS/etc/sddm.conf.d"
printf '[Autologin]\nUser=kali\nSession=%s\nRelogin=false\n\n[General]\nDisplayServer=wayland\n' "$SESSION" \
    > "$ROOTFS/etc/sddm.conf.d/10-kali-piano.conf"
install -d "$ROOTFS/home/kali/.config"
cat > "$ROOTFS/home/kali/.config/kwinrc" <<'EOF'
[Wayland]
InputMethod=/usr/share/applications/org.kde.plasma.keyboard.desktop
VirtualKeyboardEnabled=true
[Xwayland]
Scale=2
EOF
if ! chroot "$ROOTFS" id kali >/dev/null 2>&1; then
    chroot "$ROOTFS" useradd -m -s /bin/bash -G sudo,adm,audio,video,plugdev,netdev,dialout,render kali
fi
printf 'kali:%s\n' "$KALI_PASSWORD" | chroot "$ROOTFS" chpasswd
chroot "$ROOTFS" passwd -l root
chroot "$ROOTFS" chown -R kali:kali /home/kali
install -d "$ROOTFS/etc/ssh/sshd_config.d"
printf 'PermitRootLogin no\n' > "$ROOTFS/etc/ssh/sshd_config.d/10-kali-piano.conf"
rm -f "$ROOTFS"/etc/ssh/ssh_host_*
cat > "$ROOTFS/etc/systemd/system/kali-ssh-keys.service" <<'EOF'
[Unit]
Description=Generate unique SSH host keys
Before=ssh.service
[Service]
Type=oneshot
ExecStart=/usr/bin/ssh-keygen -A
[Install]
WantedBy=multi-user.target
EOF
printf 'vm.swappiness=100\n' > "$ROOTFS/etc/sysctl.d/80-piano-zram.conf"
printf '[zram0]\nzram-size = min(ram / 2, 6144)\ncompression-algorithm = zstd\n' > "$ROOTFS/etc/systemd/zram-generator.conf"
chroot "$ROOTFS" systemctl enable NetworkManager ssh sddm systemd-timesyncd bluetooth kali-ssh-keys piano-grow piano-thp-calibrate piano-swap
install -d "$ROOTFS/home/kali/.config"
cat > "$ROOTFS/home/kali/.config/powerdevilrc" <<'EOF'
[AC][SuspendAndShutdown]
PowerButtonAction=32
PowerDownAction=8

[AC][Display]
TurnOffDisplayWhenIdle=true
TurnOffDisplayIdleTimeoutWhenLockedSec=0
LockBeforeTurnOffDisplay=true

[BATT][SuspendAndShutdown]
PowerButtonAction=32
PowerDownAction=8

[BATT][Display]
TurnOffDisplayWhenIdle=true
TurnOffDisplayIdleTimeoutWhenLockedSec=0
LockBeforeTurnOffDisplay=true
EOF
cat > "$ROOTFS/home/kali/.config/kscreenlockerrc" <<'EOF'
[Daemon]
Autolock=true
Timeout=60
LockGrace=0
EOF
chroot "$ROOTFS" chown -R kali:kali /home/kali/.config
install -Dm 0755 "$PROJECT/device/piano-powerkey" "$ROOTFS/usr/local/bin/piano-powerkey"
install -Dm 0644 /dev/stdin "$ROOTFS/etc/systemd/system/piano-powerkey.service" <<'EOF'
[Unit]
Description=Piano power key policy
[Service]
ExecStart=/usr/local/bin/piano-powerkey
Restart=always
[Install]
WantedBy=multi-user.target
EOF
install -d "$ROOTFS/home/kali/.config/systemd/user/default.target.wants"
ln -sf /usr/lib/systemd/user/plasma-ksystemstats.service \
    "$ROOTFS/home/kali/.config/systemd/user/default.target.wants/plasma-ksystemstats.service"
chroot "$ROOTFS" chown -R kali:kali /home/kali/.config/systemd
chroot "$ROOTFS" systemctl set-default graphical.target

step "validate image contents"
chroot "$ROOTFS" /bin/bash -ec '
    test "$(dpkg --print-architecture)" = arm64
    . /etc/os-release
    test "$ID" = kali
    test -d /lib/modules/'"$DEVICE_KERNEL"'
    test -e /usr/share/wayland-sessions/plasma.desktop -o -e /usr/share/wayland-sessions/plasmawayland.desktop
    test -d /lib/firmware/qcom
    test -x /usr/libexec/piano/piano-thp-live
    dpkg-query -W linux-image-'"$DEVICE_KERNEL"' piano-device-support piano-local-firmware
' | tee "$OUT_DIR/validation.txt"
chroot "$ROOTFS" dpkg-query -W -f='${binary:Package}\t${Version}\t${Architecture}\n' > "$OUT_DIR/packages.tsv"

step "check piano binaries against the Kali userland"
{
  echo "== dpkg --audit"
  chroot "$ROOTFS" dpkg --audit || true
  echo "== missing shared libraries"
  chroot "$ROOTFS" /bin/bash -ec '
    for f in /usr/libexec/piano/piano-thp-live /usr/libexec/piano/bluetooth-address \
             /usr/bin/piano-camerad /usr/sbin/piano-devmode /usr/sbin/piano-boot-update \
             /usr/sbin/piano-ipados; do
        [ -x "$f" ] || continue
        missing=$(ldd "$f" 2>/dev/null | grep "not found" || true)
        [ -n "$missing" ] && printf "%s\n%s\n" "$f" "$missing"
    done
  ' || true
} 2>&1 | tee "$OUT_DIR/kali-compat.txt"

step "inject private touch calibration"
mkdir -p "$ROOTFS/usr/share/piano"
for panel in csot boe; do
    upper=$(echo "$panel" | tr '[:lower:]' '[:upper:]')
    var="THP_${upper}_B64"
    value=${!var:-}
    if [[ -n "$value" ]]; then
        printf '%s' "$value" | base64 -d > "$ROOTFS/usr/share/piano/thp-$panel.json"
        chmod 600 "$ROOTFS/usr/share/piano/thp-$panel.json"
        echo "installed private $panel touch calibration"
    fi
done

step "on-screen keyboard (optional)"
if [[ "${WITH_OSK:-1}" == 1 ]]; then
    if ! WITH_OSK_WORK="$PROJECT/.work/osk" bash "$PROJECT/scripts/build-osk.sh" "$ROOTFS" > "$OUT_DIR/osk.log" 2>&1; then
        echo "WARN: OSK stage failed; image keeps plasma-keyboard (see osk.log)"
    else
        echo "OSK installed"
    fi
    tail -n 5 "$OUT_DIR/osk.log" || true
fi

step "patched Mesa (optional)"
if [[ "${WITH_PIANO_MESA:-1}" == 1 ]]; then
    if [[ -f "$PROJECT/vendor/addons/piano-mesa-26.3.1.tar.xz" ]]; then
        echo "skipping the legacy Mesa 26.2.6 build; vendor/addons ships Mesa 26.3.1"
    elif ! WORK="$PROJECT/.work/mesa" bash "$PROJECT/scripts/build-mesa.sh" "$ROOTFS" > "$OUT_DIR/mesa.log" 2>&1; then
        echo "WARN: Mesa stage failed; image keeps Kali Mesa (see mesa.log)"
    else
        echo "patched Mesa installed"
    fi
    tail -n 5 "$OUT_DIR/mesa.log" || true
fi

step "finalise root filesystem"
chroot "$ROOTFS" apt-get clean
rm -f "$ROOTFS/etc/resolv.conf" "$ROOTFS/usr/sbin/policy-rc.d"
[[ -e "$ROOTFS/usr/bin/qemu-aarch64-static" ]] && rm -f "$ROOTFS/usr/bin/qemu-aarch64-static" || true
rm -rf "$ROOTFS/tmp/piano-debs" "$ROOTFS/tmp/install-piano-debs.sh"
ln -sf /run/NetworkManager/resolv.conf "$ROOTFS/etc/resolv.conf"
truncate -s 0 "$ROOTFS/etc/machine-id"
rm -f "$ROOTFS/var/lib/dbus/machine-id"
ln -s /etc/machine-id "$ROOTFS/var/lib/dbus/machine-id"
cleanup
e2fsck -f -n "$ROOT_IMG"
img2simg "$ROOT_IMG" "$OUT_DIR/root.sparse.img"

step "build the boot image set"
# 优先用 vendor/addons 里现成的 piano9 启动集（已在真机上验证过）。
BOOTSET="$PROJECT/vendor/addons/piano9-boot-set.tar.xz"
MODULES_TXZ="$PROJECT/vendor/addons/piano9-modules.tar.xz"
if [[ -f "$BOOTSET" ]]; then
    step "install the piano9 boot set and modules"
    rm -rf "$BUILD_DIR/bootset" && mkdir -p "$BUILD_DIR/bootset"
    tar xf "$BOOTSET" -C "$BUILD_DIR/bootset"
    cp "$BUILD_DIR/bootset/boot.img" "$BUILD_DIR/bootset/vendor_boot.img" "$OUT_DIR/" 2>/dev/null || true
    cp "$BUILD_DIR/bootset/boot.img" "$OUT_DIR/boot.img"
    cp "$BUILD_DIR/bootset/vendor_boot.img" "$OUT_DIR/vendor_boot.img"
    if [[ -f "$MODULES_TXZ" ]]; then
        install -d "$ROOTFS/lib/modules"
        tar xf "$MODULES_TXZ" -C "$ROOTFS/lib/modules"
        chroot "$ROOTFS" depmod -a 7.4.0-rc3-piano9 || true
    fi
    PIANO_KERNEL_DIR=""
fi

if [[ -n "${PIANO_KERNEL_DIR:-}" ]]; then
    # Our own kernel (docs/KERNEL-GAP.md §7): Image + sm8750-piano.dtb + modules
    # come from .github/workflows/kernel.yml. Modules live in the rootfs, so the
    # boot ramdisk is an ordinary Kali initramfs built inside the chroot.
    echo "using piano kernel artifacts from $PIANO_KERNEL_DIR"
    KREL=$(tr -d '[:space:]' < "$PIANO_KERNEL_DIR/kernel-release")
    [[ -n "$KREL" ]] || { echo 'kernel-release is empty' >&2; exit 1; }
    install -d "$ROOTFS/lib/modules/$KREL"
    cp -a "$PIANO_KERNEL_DIR/modules/lib/modules/$KREL/." "$ROOTFS/lib/modules/$KREL/"
    chroot "$ROOTFS" apt-get install -y --no-install-recommends initramfs-tools
    chroot "$ROOTFS" depmod -a "$KREL"
    chroot "$ROOTFS" mkinitramfs -o "/boot/initrd.img-$KREL" "$KREL"
    INITRD="$ROOTFS/boot/initrd.img-$KREL" \
        bash "$PROJECT/scripts/mk-bootimg.sh" "$PIANO_KERNEL_DIR" "$OUT_DIR"
    rm -f "$ROOTFS/boot/initrd.img-$KREL"
    echo "boot image set built from our kernel $KREL"
else
    step "build the boot image set (third-party fallback; set PIANO_KERNEL_DIR to drop this)"
    mkdir -p "$BUILD_DIR/bootset"
    set +e
    unzip -o -q "$ASSET_DIR/piano-ubuntu-$RELEASE-boot.zip" 'boot/*.img' -d "$BUILD_DIR/bootset"
    set -e
    BOOT_SRC=$(find "$BUILD_DIR/bootset" -name boot.img -type f | head -n 1)
    INIT_SRC=$(find "$BUILD_DIR/bootset" -name init_boot.img -type f | head -n 1)
    VENDOR_SRC=$(find "$BUILD_DIR/bootset" -name vendor_boot.img -type f | head -n 1)
    # The upstream boot.img is AVB-signed. On this tablet a modified boot image
    # fails the bootloader verification screen, so ship it byte-identical and
    # rename the root partition to what its command line already expects
    # (root=PARTLABEL=linux_rootfs). See docs/INSTALL.md step 3a.
    cp "$BOOT_SRC" "$OUT_DIR/boot.img"
    python3 - "$OUT_DIR/boot.img" <<'PY2'
import sys
d = open(sys.argv[1], 'rb').read()
cmd = d[0x2c:0x2c+1536].split(b'\0')[0].decode()
print('boot.img cmdline:', cmd)
assert 'root=PARTLABEL=linux_rootfs' in cmd, 'unexpected cmdline in upstream boot.img'
PY2
    cp "$INIT_SRC" "$OUT_DIR/init_boot.img"
    cp "$VENDOR_SRC" "$OUT_DIR/vendor_boot.img"
    MAINT_SRC=$(find "$BUILD_DIR/bootset" -name boot-ram-maintenance.img -type f | head -n 1)
    [[ -n "$MAINT_SRC" ]] && cp "$MAINT_SRC" "$OUT_DIR/boot-ram-maintenance.img"
fi

step "package the release files"
cp "$PROJECT/scripts/flash-piano.sh" "$OUT_DIR/flash-piano.sh"
[[ -f "$PROJECT/docs/INSTALL.md" ]] && cp "$PROJECT/docs/INSTALL.md" "$OUT_DIR/INSTALL.md" || true
if command -v zstd >/dev/null 2>&1; then
    zstd -T0 -3 -f "$OUT_DIR/root.sparse.img" -o "$OUT_DIR/root.sparse.img.zst"
    rm -f "$OUT_DIR/root.sparse.img"
    # GitHub Release 单文件上限 2 GiB，镜像压完 4.7 GiB -> 自动分卷 1900 MiB
    if [ "$(stat -c%s "$OUT_DIR/root.sparse.img.zst")" -gt $((1900*1024*1024)) ]; then
        split -b 1900M -d -a 2 "$OUT_DIR/root.sparse.img.zst" "$OUT_DIR/root.sparse.img.zst.part-"
        rm -f "$OUT_DIR/root.sparse.img.zst"
        echo "split into: $(ls "$OUT_DIR"/root.sparse.img.zst.part-* | wc -l) parts"
    fi
else
    echo "WARN: zstd 不在，root.sparse.img 不压缩"
fi
( cd "$OUT_DIR" && sha256sum *.img *.zst* flash-piano.sh > SHA256SUMS 2>/dev/null || true )
# 本脚本全程跑在 sudo 下，产物都是 root 所有；release 步骤以 runner 用户读文件，
# 600 权限的 boot.img/vendor_boot.img 会 EACCES。统一放开读位。
chmod a+r "$OUT_DIR"/* 2>/dev/null || true
ls -lh "$OUT_DIR"

step "write manifest"
python3 - "$CONFIG" "$OUT_DIR" <<'PY'
import hashlib, json, os, sys
cfg = json.load(open(sys.argv[1]))
out = sys.argv[2]
def sha(p):
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()
files = {}
for name in sorted(os.listdir(out)):
    p = os.path.join(out, name)
    if os.path.isfile(p) and name.endswith(('.img', '.json', '.txt', '.tsv', '.log')):
        files[name] = {'bytes': os.path.getsize(p), 'sha256': sha(p)}
manifest = {
    'name': 'kali-piano',
    'device': cfg['device'],
    'upstream': cfg['upstream'],
    'kali': cfg['kali'],
    'kernel_release': cfg['upstream']['kernel_release'],
    'root_partition': 'userdata',
    'images': files,
    'scope': 'Root filesystem and boot image set only; not booted on hardware by the builder',
}
json.dump(manifest, open(os.path.join(out, 'manifest.json'), 'w'), indent=2)
print(json.dumps(manifest['images'], indent=2))
PY

echo BUILD_COMPLETE
