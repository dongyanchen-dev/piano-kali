#!/usr/bin/env python3
"""Bootstrap the v4l2loopback 0.15.4 build fix into the pinned kernel workflow."""
from pathlib import Path
import sys

WF = Path('.github/workflows/kernel.yml')
TP = Path('THIRD_PARTY.md')


def sub(s, old, new, label):
    n = s.count(old)
    if n != 1:
        raise SystemExit(f'{label}: expected 1 occurrence, got {n}')
    return s.replace(old, new)


def main():
    s = WF.read_text()
    changed = False

    if 'fix/kernel-camera-build' not in s:
        s = sub(s, '    branches: [fix/gpu-reclaim-stalls]\n',
                '    branches: [fix/gpu-reclaim-stalls, fix/kernel-camera-build]\n',
                'branches')
        changed = True

    if 'tee ../out/kernel-build.log' not in s:
        s = sub(s, """        run: |
          cd linux
          M="make CC='ccache clang' LLVM=1 -j$(nproc)"
          if [ "${{ github.event.inputs.fast_only }}" = "true" ]; then
            sh -c "$M Image dtbs"
          else
            sh -c "$M Image dtbs modules"
          fi
          mkdir -p ../out/modules
""", """        run: |
          set -o pipefail
          cd linux
          mkdir -p ../out
          M="make CC='ccache clang' LLVM=1 -j$(nproc)"
          if [ "${{ github.event.inputs.fast_only }}" = "true" ]; then
            sh -c "$M Image dtbs" 2>&1 | tee ../out/kernel-build.log
          else
            sh -c "$M Image dtbs modules" 2>&1 | tee ../out/kernel-build.log
          fi
          mkdir -p ../out/modules
""", 'build log')
        changed = True

    if 'V4L2LOOPBACK_COMMIT=ccc829' not in s:
        s = sub(s, """          KREL=$(cat ../out/kernel-release)
          make -s LLVM=1 modules_prepare
          rm -rf ../v4l2loopback
          git clone -q --depth 1 --branch v0.13.2 \\
            https://github.com/umlaeute/v4l2loopback ../v4l2loopback
""", """          KREL=$(cat ../out/kernel-release)
          make -s LLVM=1 modules_prepare
          # v0.13.2 早于 7.4 内核；固定到 v0.15.4 对应提交，避免 V4L2 API 漂移。
          # 仍校验提交号，标签被移动时不会静默换源。
          V4L2LOOPBACK_COMMIT=ccc8292177064595885c47a998db18dc1c8ece4a
          rm -rf ../v4l2loopback
          git clone -q --depth 1 --branch v0.15.4 \\
            https://github.com/umlaeute/v4l2loopback ../v4l2loopback
          test "$(git -C ../v4l2loopback rev-parse HEAD)" = "$V4L2LOOPBACK_COMMIT"
""", 'v4l2loopback')
        changed = True

    if 'Publish build failure tail' not in s:
        s = sub(s, '      - name: Record kernel inputs and artifact hashes\n',
                """      - name: Publish build failure tail
        if: failure()
        run: |
          {
            echo '### Kernel build failed'
            for f in out/kernel-build.log out/v4l2loopback-build.log; do
              [ -f "$f" ] || continue
              echo "#### $f"
              echo '```'
              tail -n 120 "$f"
              echo '```'
            done
          } >> "$GITHUB_STEP_SUMMARY"

      - name: Record kernel inputs and artifact hashes
""", 'summary')
        changed = True

    if changed:
        WF.write_text(s)

    t = TP.read_text()
    if 'v4l2loopback' not in t:
        row = ('| v4l2loopback | [umlaeute/v4l2loopback](https://github.com/umlaeute/v4l2loopback)，'
               '`v0.15.4` / `ccc8292177064595885c47a998db18dc1c8ece4a` | GPL-2.0-only；'
               '构建时克隆并校验提交号，不随仓库提交二进制 |\n')
        anchor = '| Linux sheng | [ianchb/sm8550-mainline]'
        if anchor not in t:
            raise SystemExit('THIRD_PARTY anchor missing')
        TP.write_text(t.replace(anchor, row + anchor, 1))
        changed = True

    print('patched' if changed else 'already patched')
    return 0


if __name__ == '__main__':
    sys.exit(main())
