#!/usr/bin/env bash
set -euo pipefail
umask 077

app_dir="$(cd -- "$(dirname -- "$0")" && pwd)"
data_dir="${XDG_DATA_HOME:-$HOME/.local/share}/mercs-frame-vr"
game_dir="${MERCS_GAME_DIR:-$data_dir/game}"

mkdir -p -- "$data_dir"
exec >"$data_dir/launch.log" 2>&1

if [[ $# -gt 1 || ( $# -eq 1 && ! "$1" =~ ^[a-zA-Z0-9_]{1,16}$ ) ]]; then
    printf 'Usage: %s [SCENE]\n' "$0" >&2
    exit 2
fi

export MERCS_CONFIG="$data_dir/mercsport.cfg"
export MERCS_VR=1
export SDL_VIDEODRIVER=offscreen
# Keep the full-size eye passes in sysmem on Turnip.
export TU_DEBUG="${TU_DEBUG-sysmem}"
export SDL_OPENXR_LIBRARY="$app_dir/libopenxr_loader.so.1"
export LD_LIBRARY_PATH="$app_dir${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

# An isolated unattended validation run can request the scripted menu traversal.
if [[ -f "$data_dir/smoke" ]]; then
    IFS= read -r mode < "$data_dir/smoke" || true
    rm -- "$data_dir/smoke"
    if [[ "$mode" == menu ]]; then
        export MERCS_VR_SMOKE=1 MERCS_VR_MENU_SMOKE=1 MERCS_VR_PERF_ONLY=1
    fi
fi

if [[ $# -eq 0 ]]; then
    exec "$app_dir/mercs-vr" "$game_dir" --vr-missions --edition dos
fi
export MERCS_VR_PRACTICE=1
exec "$app_dir/mercs-vr" "$game_dir" --mission "$1" --edition dos
