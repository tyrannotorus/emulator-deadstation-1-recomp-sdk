#!/bin/sh
# A recomp module's PC build, for developing it (tools/run-pc.sh runs it headless with PSXRecomp's debug server): the
# module in the current folder, after tools/build-module.sh has made its disc/ and generated/, into build-brick/host/module.
# The port layer's PC side (pc/port.cpp): the runtime's software renderer shows the PlayStation's picture.
#   sdk/tools/build-pc.sh [--hash] [ninja arguments]       --hash: configure and the codegen hash only (the overlay bake's)
# Every step runs without network (tools/sbx).
set -e
SDK=$(cd "$(dirname "$0")/.." && pwd)
[ -f module.cfg ] && [ -f game.toml ] || { echo "build-pc: no module.cfg and game.toml in this folder"; exit 2; }
H="$PWD/build-brick/host/module"
mkdir -p build-brick
if [ ! -f "$H/build.ninja" ]; then
    "$SDK/tools/sbx" cmake -S . -B "$H" -G Ninja -DCMAKE_BUILD_TYPE=Release -DPSX_DEBUG_TOOLS=ON -DPSX_RECOMP_UI=OFF \
        -DPSX_NETPLAY=OFF -DPSX_REWIND=OFF -DPSX_ENABLE_VULKAN=OFF -DPSX_SDL3_FETCH=OFF -DPSX_ZLIB_FETCH=OFF \
        -DPSXRECOMP_BIOS_STEMS=OpenBIOS > build-brick/host-module-configure.log
fi
if [ "$1" = "--hash" ]; then
    "$SDK/tools/sbx" cmake --build "$H" --target psxrecomp_codegen_hash > /dev/null
    exit 0
fi
"$SDK/tools/sbx" cmake --build "$H" --target psx-runtime -j"$(nproc)" "$@" > build-brick/host-module-build.log || {
    tail -30 build-brick/host-module-build.log; exit 1; }
echo "build-pc: $H/$(cat "$H/psxrecomp_exe_name-psx-runtime.txt")"
