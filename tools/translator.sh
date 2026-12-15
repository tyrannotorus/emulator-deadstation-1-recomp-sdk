#!/bin/sh
# PSXRecomp at its audited pin and patches (tools/prepare-psxrecomp.sh), and its translator (with libchdr) built for this
# machine into build-brick/host/recompiler of the module in the current folder: what tools/new-module.sh and
# tools/build-module.sh run on a disc. Without network (tools/sbx).
set -e
SDK=$(cd "$(dirname "$0")/.." && pwd)
"$SDK/tools/prepare-psxrecomp.sh" > /dev/null
R="$PWD/build-brick/host/recompiler"
mkdir -p build-brick
if [ ! -x "$R/psxrecomp-game" ]; then
    "$SDK/tools/sbx" cmake -S "$SDK/psxrecomp/recompiler" -B "$R" -G Ninja -DCMAKE_BUILD_TYPE=Release -DPSXRECOMP_ENABLE_CHD=ON \
        > build-brick/host-configure.log
fi
"$SDK/tools/sbx" cmake --build "$R" -j"$(nproc)" > build-brick/host-build.log
