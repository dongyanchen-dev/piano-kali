#!/usr/bin/env bash
# Build kylin-next from piano-kylin, the kernel-only repo and the fingerprint branch.
set -euo pipefail

git config user.name "github-actions[bot]"
git config user.email "41898282+github-actions[bot]@users.noreply.github.com"

git fetch --no-tags origin \
  fix/kylin-fingerprint:refs/remotes/origin/fix/kylin-fingerprint \
  kylin:refs/heads/import-kylin-old \
  kylin-kernel:refs/heads/import-kylin-kernel-old \
  fix/piano-fingerprint:refs/heads/import-fix-piano-old
git fetch --no-tags --force \
  https://github.com/dongyanchen-dev/piano-kylin.git \
  main:refs/heads/import-piano-kylin-main
git fetch --no-tags --force \
  https://github.com/dongyanchen-dev/android_kernel_xiaomi_sm8750.git \
  main:refs/heads/import-android-kernel-main

git push --force origin \
  refs/heads/import-kylin-old:refs/heads/archive/kylin-before-merge \
  refs/heads/import-kylin-kernel-old:refs/heads/archive/kylin-kernel-before-merge \
  refs/heads/import-fix-piano-old:refs/heads/archive/fix-piano-fingerprint-before-merge

archive_tag="repo-archive-b${GITHUB_RUN_NUMBER}"
bundles="$RUNNER_TEMP/repo-bundles"
rm -rf "$bundles"
mkdir -p "$bundles"
git clone --mirror -q \
  https://github.com/dongyanchen-dev/piano-kylin.git \
  "$bundles/piano-kylin.git"
git clone --mirror -q \
  https://github.com/dongyanchen-dev/android_kernel_xiaomi_sm8750.git \
  "$bundles/android-kernel.git"
git -C "$bundles/piano-kylin.git" bundle create \
  "$bundles/piano-kylin.bundle" --all
git -C "$bundles/android-kernel.git" bundle create \
  "$bundles/android-kernel.bundle" --all
sha256sum "$bundles"/*.bundle > "$bundles/SHA256SUMS"
if gh release view "$archive_tag" --repo "$GITHUB_REPOSITORY" >/dev/null 2>&1; then
  gh release upload "$archive_tag" \
    "$bundles/piano-kylin.bundle" \
    "$bundles/android-kernel.bundle" \
    "$bundles/SHA256SUMS" --repo "$GITHUB_REPOSITORY" --clobber
else
  gh release create "$archive_tag" \
    --repo "$GITHUB_REPOSITORY" \
    --target "$GITHUB_SHA" \
    --title "Repository archive ${GITHUB_RUN_NUMBER}" \
    --notes "Complete Git bundles for piano-kylin and android_kernel_xiaomi_sm8750 before consolidation." \
    "$bundles/piano-kylin.bundle" \
    "$bundles/android-kernel.bundle" \
    "$bundles/SHA256SUMS"
fi

tmp="$RUNNER_TEMP/consolidate"
rm -rf "$tmp"
mkdir -p "$tmp"
git worktree add --detach "$tmp/kylin" refs/heads/import-piano-kylin-main
git worktree add --detach "$tmp/fp" refs/remotes/origin/fix/kylin-fingerprint
git worktree add --detach "$tmp/android" refs/heads/import-android-kernel-main

next="$tmp/kylin"
fp="$tmp/fp"
android="$tmp/android"

rm -rf "$next/kernel"
cp -a "$android/kernel" "$next/kernel"
cp -a "$fp/kernel/." "$next/kernel/"
cp -a "$android/patches/." "$next/kernel/patches/"

mkdir -p "$next/.github/workflows" "$next/tools" "$next/tests" \
  "$next/integrations" "$next/docs/android-kernel" \
  "$next/scripts/android-kernel"
for workflow in kernel.yml module.yml openkylin-fingerprint.yml openkylin-bridge.yml; do
  if [ -f "$fp/.github/workflows/$workflow" ]; then
    cp -a "$fp/.github/workflows/$workflow" "$next/.github/workflows/"
  fi
done
cp -a "$fp/tools/." "$next/tools/"
cp -a "$fp/tests/." "$next/tests/"
cp -a "$fp/integrations/openkylin" "$next/integrations/"
cp -a "$fp/docs/fingerprint-integration.md" "$next/docs/"

rm -rf "$next/usr"
cp -a "$android/usr" "$next/usr"
cp -a "$android/docs/." "$next/docs/android-kernel/"
cp -a "$android/README.md" "$next/docs/android-kernel/README.md"
cp -a "$android/scripts/build-on-device.sh" "$next/scripts/android-kernel/"
cp -a "$android/scripts/build-volume-applet.sh" "$next/scripts/android-kernel/"
cp -a "$android/scripts/patch-vendor-boot-dtb.sh" "$next/scripts/android-kernel/"
cp -a "$android/reference" "$next/docs/android-kernel/reference"

# GITHUB_TOKEN can write contents but not workflow files. Keep the exact
# workflow sources in ci/workflows so a workflow-scoped GitHub connection can
# restore them after this branch exists.
rm -rf "$next/ci/workflows"
mkdir -p "$next/ci/workflows"
cp -a "$next/.github/workflows/." "$next/ci/workflows/"
rm -rf "$next/.github/workflows"
cat > "$next/scripts/install-workflows.sh" <<'EOF'
#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
mkdir -p "$root/.github/workflows"
cp -a "$root/ci/workflows/." "$root/.github/workflows/"
EOF
chmod +x "$next/scripts/install-workflows.sh"

python3 - "$next/configs/piano.json" <<'PY'
import json, sys
path = sys.argv[1]
data = json.load(open(path, encoding='utf-8'))
data.setdefault('kernel', {})['origin'] = 'dongyanchen-dev/piano-kali kylin-next'
with open(path, 'w', encoding='utf-8') as stream:
    json.dump(data, stream, indent=2, ensure_ascii=False)
    stream.write('\n')
PY

cat > "$next/docs/REPO-CONSOLIDATION.md" <<EOF
# Single-repository consolidation

Canonical repository: \`dongyanchen-dev/piano-kali\`.

| Ref | Role |
| --- | --- |
| \`main\` | Kali userland |
| \`kylin\` | current Kylin branch, kept until \`kylin-next\` is validated |
| \`kylin-next\` | merged Kylin userland + canonical kernel + fingerprint work |
| \`archive/kylin-before-merge\` | previous \`kylin\` branch |
| \`archive/kylin-kernel-before-merge\` | previous \`kylin-kernel\` branch |
| \`archive/fix-piano-fingerprint-before-merge\` | earlier fingerprint branch |
| Release \`$archive_tag\` | complete Git bundles of both external repositories |

Workflow sources are staged under \`ci/workflows/\` because the workflow token
cannot create workflow files. Restore them with \`scripts/install-workflows.sh\`
through a connection holding the GitHub workflow permission.

Source merge order:

1. \`piano-kylin/main\` supplies the Kylin ISO/rootfs build.
2. \`android_kernel_xiaomi_sm8750/main\` supplies kernel patches, later
   camera/audio/Bluetooth userspace work in \`usr/\`, and documentation.
3. \`fix/kylin-fingerprint\` supplies the latest QTEE, side sensor and
   openKylin biometric integration.
EOF

git -C "$next" add -A
git -C "$next" commit -m "merge: build unified Kylin branch from three repositories"
git -C "$next" push --force origin HEAD:refs/heads/kylin-next
