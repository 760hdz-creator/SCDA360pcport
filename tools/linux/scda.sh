#!/bin/sh
# Starts Splinter Cell: Double Agent (Recomp). First run: ./scda-setup <your disc.iso>
dir=$(cd "$(dirname "$0")" && pwd)
if [ ! -f "$dir/game/SC4_Offline.img" ]; then
    echo "No game files yet. Run: $dir/scda-setup <your Splinter Cell Double Agent Xbox 360 disc.iso>"
    exit 1
fi
DXVK_LOG_PATH="${DXVK_LOG_PATH:-$dir}" LD_LIBRARY_PATH="$dir/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" exec "$dir/scda" "$@"
