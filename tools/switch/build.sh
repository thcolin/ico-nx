#!/bin/bash
# build.sh: compiles generated/ and the runtime for the Switch, into switch_sd/switch/ico/ico.nro.
# JOBS: how many compilers at once, one per core by default.
set -euo pipefail
cd "$(dirname "$0")/../.."
[ -d generated/ee ] || { echo "run tools/switch/translate.sh first"; exit 1; }
cmake -G Ninja -S . -B build/switch -DCMAKE_TOOLCHAIN_FILE=/opt/devkitpro/cmake/Switch.cmake \
  -DCMAKE_BUILD_TYPE=Release -DICORECOMP_WINDOW=OFF -DICORECOMP_PARALLEL_GS=OFF -DICORECOMP_NATIVE_GS=OFF \
  -DICORECOMP_UI=OFF -DICORECOMP_HW_GS=ON
ninja -C build/switch -j"${JOBS:-$(nproc)}" icorecomp-runtime icorecomp-runtime_nro
mkdir -p switch_sd/switch/ico
cp build/switch/icorecomp-runtime.nro switch_sd/switch/ico/ico.nro
ls -l switch_sd/switch/ico/ico.nro
