#!/usr/bin/env bash
# Fetch the Steamworks SDK into third_party/steamworks/ (git-ignored).
#
# Usage:
#   scripts/fetch_steamworks_sdk.sh              # clone the public mirror (sparse)
#   scripts/fetch_steamworks_sdk.sh /path/to/sdk # copy an official SDK you downloaded
#                                                # from https://partner.steamgames.com
#
# The official SDK download requires a (free) Steamworks partner account;
# the mirror below carries the same public headers + redistributable libs.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEST="$ROOT/third_party/steamworks"

if [ -n "${1:-}" ]; then
    if [ ! -d "$1" ]; then
        echo "error: '$1' is not a directory" >&2
        exit 1
    fi
    echo "Copying Steamworks SDK from '$1' -> $DEST"
    rm -rf "$DEST"
    mkdir -p "$DEST"
    cp -R "$1"/. "$DEST"/
else
    if [ -d "$DEST" ]; then
        echo "error: $DEST already exists (remove it first to re-fetch)" >&2
        exit 1
    fi
    echo "Cloning Steamworks SDK mirror (sparse: headers + redistributable libs)..."
    git clone --depth 1 --filter=blob:none --sparse \
        https://github.com/rlabrecque/SteamworksSDK.git "$DEST"
    (cd "$DEST" && git sparse-checkout set public redistributable_bin)
fi

# Verify the layout CMake expects.
if [ -f "$DEST/public/steam/steam_api.h" ]; then
    INC="$DEST/public"
elif [ -f "$DEST/include/steam/steam_api.h" ]; then
    INC="$DEST/include"
else
    echo "error: steam_api.h not found under $DEST (expected public/ or include/)" >&2
    exit 1
fi
echo "Steamworks SDK ready:"
echo "  headers: $INC/steam/steam_api.h"
ls "$DEST/redistributable_bin" 2>/dev/null | sed 's/^/  redistributable_bin\//'
echo
echo "Now build with Steam enabled:"
echo "  ./build.sh        # or: cmake -S . -B build && cmake --build build"
echo "The development AppID 480 (Spacewar) is set in steam_appid.txt."
