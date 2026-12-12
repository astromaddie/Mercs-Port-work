#!/usr/bin/env bash
set -euo pipefail
game=Mercs
repo="$(cd -- "$(dirname -- "$0")" && pwd)"
out="$repo/Install-$game-Frame.pyz"
if [[ ${1:-} == --help ]]; then
    echo "Usage: bash install.sh --build-only | --share | [DATA [SSH_HOST]] [--check | --files-only]"
    exit 0
fi
for tool in python3 git curl tar cmake ninja make dpkg-deb pkg-config aarch64-linux-gnu-gcc aarch64-linux-gnu-g++; do
    command -v "$tool" >/dev/null || { echo "Missing $tool. See README.md for build dependencies." >&2; exit 1; }
done
if [[ ! -f /usr/include/vulkan/vulkan.h ]] || ! pkg-config --exists wayland-client; then
    echo 'Install libvulkan-dev and libwayland-dev before building.' >&2
    exit 1
fi
scratch=$(mktemp -d /tmp/mech-frame.XXXXXXXX)
trap 'rm -rf -- "$scratch"' EXIT
(cd "$scratch" && bash "$repo/installer/build.sh" "$repo" "$game" "$out" "${1:-}")
if [[ ${1:-} != --build-only && ${1:-} != --share ]]; then
    python3 "$out" "$@"
fi
