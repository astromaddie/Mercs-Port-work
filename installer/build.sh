#!/usr/bin/env bash
# Run from an isolated Linux build directory.
set -euo pipefail
repo=$1
game=$2
sdk=$PWD/sdk
src=$PWD/src
if [[ $game == MW2 && -f $repo/BUILD.txt && -f $repo/tools/glview.c ]]; then
    # Standalone source included with the release.
    mkdir src
    cp -r "$repo"/{Makefile,src,tools,scripts,shaders,third_party,THIRD_PARTY.md,LICENSE} src/
elif [[ $game == Mercs ]]; then
    # A clean copy keeps desktop objects and local data out of the ARM64 build.
    mkdir src
    for f in Makefile src tools scripts shaders third_party THIRD_PARTY.md; do
        if [[ -e $repo/$f ]]; then cp -r "$repo/$f" src/; fi
    done
else
    case "$game" in
        MW2) base=6eefc23f190a6d95ce979e7b9121ee51fac51cc2 ;;
        GBL) base=6cb29249501a97ae8a9a42e10324b901bceb76b5 ;;
        *) exit 2 ;;
    esac
    git init -q src
    git -C src fetch -q --depth=1 "https://github.com/BatMahn/$game-Port.git" "$base"
    git -C src checkout -q --detach FETCH_HEAD
    git -C src apply --whitespace=nowarn "$repo/"*.patch
fi

download() {
    curl --fail --location --retry 3 --silent --show-error "$1" -o "$2"
    printf '%s  %s\n' "$3" "$2" | sha256sum -c -
}

# Extract target headers locally. SDL loads libpulse from SteamOS at runtime.
url=https://deb.debian.org/debian/pool/main/p/pulseaudio
download "$url/libpulse0_16.1+dfsg1-2+b1_arm64.deb" runtime.deb \
    26f17e3457c5fce0104a6b2f0efb75a3256b24b32ca7cfda6266373758a930cb
download "$url/libpulse-dev_16.1+dfsg1-2+b1_arm64.deb" dev.deb \
    dac8f94dc214a77654cc62d0f1611cd4dee9cdefdc816e3056dd9fae5aa5d4a8
dpkg-deb -x runtime.deb pulse
dpkg-deb -x dev.deb pulse
pc="$PWD/pulse/usr/lib/aarch64-linux-gnu/pkgconfig"
sed -i "s|=/usr|=$PWD/pulse/usr|g" "$pc/libpulse.pc"

download https://codeload.github.com/KhronosGroup/OpenXR-SDK/tar.gz/f2448a8797c85814aa892efc1ab8707900fbcc78 xr.tgz \
    1681e0f6c9633c73117c2fc376d1fe71cbd6fdd2aeb896ed5854ff022aa82eaa
mkdir xr
tar -xf xr.tgz -C xr --strip-components=1
cmake -S xr -B xr-build -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
    -DCMAKE_C_COMPILER=aarch64-linux-gnu-gcc -DCMAKE_CXX_COMPILER=aarch64-linux-gnu-g++ \
    -DCMAKE_DISABLE_FIND_PACKAGE_JsonCpp=ON -DPRESENTATION_BACKEND=wayland \
    -DBUILD_API_LAYERS=OFF -DBUILD_TESTS=OFF -DCMAKE_INSTALL_PREFIX="$sdk" -DCMAKE_INSTALL_SYSCONFDIR=/etc
cmake --build xr-build --parallel 6
cmake --install xr-build

git init -q SDL
git -C SDL fetch -q --depth=1 https://github.com/libsdl-org/SDL.git 4578269dbafef4b8bad41f42297d8516e5d1b223
git -C SDL checkout -q --detach FETCH_HEAD
PKG_CONFIG_LIBDIR="$pc" bash src/scripts/build_frame_sdl.sh SDL sdl-build "$sdk"
# cmake --install --prefix leaves SDL's pkg-config prefix at /usr/local.
sed -i "s|^prefix=.*|prefix=$sdk|" "$sdk/lib/pkgconfig/sdl3.pc"
cp -r /usr/include/vulkan /usr/include/vk_video "$sdk/include/"
export PKG_CONFIG_PATH="$sdk/lib/pkgconfig"
export C_INCLUDE_PATH="$sdk/include"
target=(glview XR=1)
if [[ $game == MW2 ]]; then target+=(MW2_RELEASE=1); fi
if [[ $game == Mercs ]]; then target=(mercs-vr); fi
make -C src -j6 "${target[@]}" CC=aarch64-linux-gnu-gcc SDL3_DIR="$sdk" \
    OPENXR_DIR="$sdk" SDL_LIBS="-L$sdk/lib -lSDL3" SDL3_LIBS="-L$sdk/lib -lSDL3"
python3 "$repo/installer/package.py" "$game" "$src" "$sdk" "$3"

if [[ ${4:-} == --share ]]; then
    python3 "$repo/installer/share.py" "$3" "$src"
fi
