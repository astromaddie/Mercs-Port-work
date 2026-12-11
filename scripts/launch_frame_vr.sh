#!/usr/bin/env bash
set -euo pipefail
umask 077

app_dir="$(cd -- "$(dirname -- "$0")" && pwd)"
data_dir="${XDG_DATA_HOME:-$HOME/.local/share}/mercs-frame-vr"
game_dir="${MERCS_GAME_DIR:-$data_dir/game}"
mission="${1:-MCC4SCN1}"

mkdir -p -- "$data_dir"
exec >"$data_dir/launch.log" 2>&1

if [[ $# -gt 1 || ! "$mission" =~ ^[a-zA-Z0-9_]{1,16}$ ]]; then
    printf 'Usage: %s [SCENE]\n' "$0" >&2
    exit 2
fi

export MERCS_CONFIG="$data_dir/mercsport.cfg"
export MERCS_VR=1
export SDL_VIDEODRIVER=offscreen
export SDL_OPENXR_LIBRARY="$app_dir/libopenxr_loader.so.1"
export LD_LIBRARY_PATH="$app_dir${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

exec "$app_dir/mercs-vr" "$game_dir" --mission "$mission" --edition dos
