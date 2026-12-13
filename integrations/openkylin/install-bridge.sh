#!/bin/sh
# Install bridge artifacts and enable the helper without starting an operation.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
prefix=/usr/local/lib/piano-fingerprint
unit=/etc/systemd/system/piano-goodix-helper.service

if [ "$(id -u)" -ne 0 ]; then
    echo "请用 root 安装" >&2
    exit 1
fi
for file in piano-goodix-helper libpiano_goodix_bridge.so; do
    if [ ! -s "${2:-$root}/$file" ]; then
        echo "缺少构建产物: ${2:-$root}/$file" >&2
        exit 1
    fi
done

install -d -m 0700 "$prefix"
install -m 0755 "${2:-$root}/piano-goodix-helper" "$prefix/piano-goodix-helper"
install -m 0755 "${2:-$root}/libpiano_goodix_bridge.so" "$prefix/libpiano_goodix_bridge.so"
install -m 0644 "$root/piano-goodix-helper.service" "$unit"
systemctl daemon-reload
systemctl enable piano-goodix-helper.service
echo "已安装桥接服务。未自动启动，也未改动已有指纹或认证数据。"
