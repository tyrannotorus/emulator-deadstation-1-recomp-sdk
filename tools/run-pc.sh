#!/bin/sh
# Run the module in the current folder's PC build (tools/build-pc.sh) headless, in the network sandbox (tools/sbx), with
# PSXRecomp's debug server on the sandbox's 127.0.0.1:4370: reach it with sdk/tools/dbg, or anything with sdk/tools/ns.
#   sdk/tools/run-pc.sh [runtime arguments...]        PRESENT=1: with a window
set -e
SDK=$(cd "$(dirname "$0")/.." && pwd)
MODULE=$PWD
H="$MODULE/build-brick/host/module"
[ -f "$H/psxrecomp_exe_name-psx-runtime.txt" ] || { echo "run-pc: no PC build (sdk/tools/build-pc.sh)"; exit 2; }
EXE=$(cat "$H/psxrecomp_exe_name-psx-runtime.txt")
CUE=$(sed -n 's/^disc = "\(.*\)"$/\1/p' game.toml)
cd "$H"
if [ -n "$PRESENT" ]; then SHOW=; else SHOW=--headless; fi
exec "$SDK/tools/sbx" "./$EXE" $SHOW --no-launcher --renderer software --debug-port 4370 --game "$MODULE/game.toml" \
    --disc "$MODULE/$CUE" "$@"
