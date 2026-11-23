#!/bin/bash
# 用 device/camera/ 里的上游源码重编 piano-camerad，并覆盖 deb 里的旧二进制。
#
#   scripts/build-piano-camera.sh <rootfs>    镜像构建时用（写进 chroot）
#   scripts/build-piano-camera.sh --local     直接在真机上覆盖安装（要 root）
#
# 为什么需要：镜像里的 piano-camera* deb 是 2026-11-09 的 1.3.1，前后摄切换会出 0 帧、
# 切回来前置灯还亮；上游 HEAD 已修（torch 清理、帧完整性、稳定 AE）。
set -euo pipefail

PROJECT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
SRC="$PROJECT/device/camera"
CC=${CC:-gcc}
OUT="$PROJECT/.work/camera"

TARGET=${1:?usage: build-piano-camera.sh <rootfs>|--local}

step() { echo; echo "===== CAMERA: $* ====="; }

step "build piano-camerad from the vendored upstream source"
mkdir -p "$OUT"
"$CC" -O2 -o "$OUT/piano-camerad" "$SRC/piano-camerad.c" "$SRC/photo-timing.c" -lm
ls -l "$OUT/piano-camerad"

install_into() {
    local root=$1
    install -Dm 0755 "$OUT/piano-camerad" "$root/usr/lib/piano/piano-camerad"
    install -Dm 0755 "$SRC/piano-camera-light-off" "$root/usr/lib/piano/piano-camera-light-off"
    install -Dm 0644 "$SRC/50-piano-camera.conf" \
        "$root/etc/wireplumber/wireplumber.conf.d/50-piano-camera.conf"
    install -Dm 0644 "$SRC/v4l2loopback.conf" \
        "$root/usr/lib/modprobe.d/piano-camera-loopback.conf"
}

if [[ $TARGET == --local ]]; then
    [[ $(id -u) -eq 0 ]] || { echo '--local 需要 root' >&2; exit 1; }
    install_into ""
    systemctl restart piano-camerad
    step "installed locally; piano-camerad restarted"
else
    install_into "$TARGET"
    step "installed into $TARGET"
fi
