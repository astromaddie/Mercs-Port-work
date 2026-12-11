#!/usr/bin/env bash
set -euo pipefail
if [[ $# != 3 ]]; then
    printf 'Usage: %s SDL_CHECKOUT BUILD_DIR INSTALL_PREFIX\n' "$0" >&2
    exit 2
fi
sdl=$(realpath -e -- "$1")
build=$(realpath -m -- "$2")
prefix=$(realpath -m -- "$3")
script_dir=$(cd -- "$(dirname -- "$0")" && pwd)
patch="$script_dir/steam_frame_sdl.patch"
revision=4578269dbafef4b8bad41f42297d8516e5d1b223
if [[ "$(git -C "$sdl" rev-parse HEAD)" != "$revision" ]]; then
    printf 'Use SDL commit %s\n' "$revision" >&2
    exit 2
fi
if ! git -C "$sdl" apply --reverse --check "$patch" 2>/dev/null; then
    git -C "$sdl" apply "$patch"
fi

cmake -S "$sdl" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
    -DCMAKE_C_COMPILER=aarch64-linux-gnu-gcc -DCMAKE_CXX_COMPILER=aarch64-linux-gnu-g++ \
    -DSDL_TEST_LIBRARY=OFF -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF -DSDL_STATIC=OFF \
    -DSDL_UNIX_CONSOLE_BUILD=ON -DSDL_X11=OFF -DSDL_WAYLAND=OFF -DSDL_KMSDRM=OFF \
    -DSDL_OPENGL=OFF -DSDL_OPENGLES=OFF \
    -DSDL_ALSA=OFF -DSDL_PIPEWIRE=OFF -DSDL_PULSEAUDIO=ON -DSDL_PULSEAUDIO_SHARED=ON -DSDL_JACK=OFF -DSDL_SNDIO=OFF \
    -DSDL_LIBUDEV=OFF -DSDL_DBUS=OFF -DSDL_IBUS=OFF -DSDL_GPU_OPENXR=ON
if ! grep -q '^#define SDL_AUDIO_DRIVER_PULSEAUDIO_DYNAMIC "libpulse.so.0"' "$build/include-config-release/build_config/SDL_build_config.h"; then
    printf 'An ARM64 libpulse development prefix is required in PKG_CONFIG_PATH.\n' >&2
    exit 1
fi
cmake --build "$build" --parallel 8
cmake --install "$build" --prefix "$prefix"
