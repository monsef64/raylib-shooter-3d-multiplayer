#!/usr/bin/env bash
# Configure + build BLOCKYARD 3D (raylib is fetched automatically by CMake).
set -euo pipefail
cd "$(dirname "$0")"

cmake -S . -B build -DCMAKE_BUILD_TYPE="${BUILD_TYPE:-Release}" "$@"
cmake --build build -j

echo
echo "Built: ./build/blockyard3d"
echo "Run:   ./build/blockyard3d            # menus (host / find servers / offline+bots)"
echo "       ./build/blockyard3d --offline  # straight into a bot match"
echo "Tests: ctest --test-dir build"
if [ ! -d third_party/steamworks ]; then
    echo "note: Steamworks SDK not present -> LAN transport only."
    echo "      run scripts/fetch_steamworks_sdk.sh to enable Steam lobbies."
fi
