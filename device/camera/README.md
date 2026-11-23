# 相机：camerad 源码（覆盖发行版 deb 里的旧版）

镜像里 `piano-camera*` 的 deb 是上游 2026-11-09 的 1.3.1，比当前 HEAD 旧；旧版在
**前后摄切换** 和 **关流** 上有两个实测问题：

```
前 → 后 切换： rear: stopped after 0 frames     （切回来就不出帧）
切换后：       前置补光灯常亮（torch 状态没清）
```

上游 HEAD 已经修了（见 `source.json` 的 modifications）：

- “Client disconnect, stream stop and capture timeout **turn the light off**”
- “Frame integrity: requeue incomplete frames, **publish only complete loopback frames**”
- “Stable auto exposure … checked focus moves”

所以这里直接收上游源码，构建时重新编译覆盖 deb 里的二进制。

## 内容

| 文件 | 作用 |
|---|---|
| `piano-camerad.c` + `photo.h` / `photo-timing.c` / `manual-controls.h` / `nv12-bgrx.h` | camerad 本体（MIT） |
| `piano-camera-light-off` | 停流后清 LED 亮度，systemd 的 `ExecStopPost` 调它 |
| `50-piano-camera.conf` | WirePlumber：关掉 libcamera 监控、屏蔽 CAMSS 节点，让应用只看到 loopback |
| `v4l2loopback.conf` | 模块参数：`video_nr=40,41`、`exclusive_caps=1`、`card_label="Rear Camera,Front Camera"` |
| `source.json` | 上游出处、提交、各文件 sha256（含修改说明） |

来源：`yzddmr6/xiaomipad-8pro-mainline@HEAD:device/camera/`，camerad 上游仓库
`blu-sharky/debian-piano@a75f8c5d5fa099d65c171ac839c2e3bb6c63ec45`，MIT。

## 构建

```bash
scripts/build-piano-camera.sh <rootfs>   # 镜像构建时用
scripts/build-piano-camera.sh --local    # 直接在真机上覆盖安装
```

编译命令（aarch64 上 NEON 默认启用）：

```bash
gcc -O2 -o piano-camerad piano-camerad.c photo-timing.c -lm
```

装好之后 `systemctl restart piano-camerad`，`/dev/video40` 是后置、`/dev/video41` 是前置。
