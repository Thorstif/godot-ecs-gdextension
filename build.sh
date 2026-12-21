#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
mode=${1:-linux}
mkdir -p build demo/addons/sim_ecs/bin
dest=demo/addons/sim_ecs/bin/sim_ecs
flags=(-O3 -fno-fast-math -ffp-contract=off -fPIC -fvisibility=hidden -Isrc)
cc=${CC:-gcc}
cxx=${CXX:-g++}
link=(-shared)
case "$mode" in
 linux) ext=so;;
 macos) ext=dylib; cc=clang; cxx=clang++; link=(-dynamiclib);;
 windows) ext=dll; link+=(-static -static-libstdc++ -static-libgcc);;
 web) ext=wasm; cc=emcc; cxx=em++; flags+=(-sSIDE_MODULE=2); link=(-sSIDE_MODULE=2 '-sEXPORTED_FUNCTIONS=["_sim_ecs_init"]');;
 *) echo 'Usage: [SIM_ECS_SYSTEMS=dir] bash build.sh linux|web|macos|windows'; exit 1;;
esac
# The bridge, built-in kernels, kernels under systems/ and, with SIM_ECS_SYSTEMS,
# a game's own kernel folder (see examples/project_kernel/README.md).
shopt -s nullglob
project=${SIM_ECS_SYSTEMS:-}
if [[ -n $project && ! -d $project ]]; then echo "SIM_ECS_SYSTEMS is not a folder: $project"; exit 1; fi
kernels=(src/builtin_systems.cpp systems/*.cpp)
if [[ -n $project ]]; then kernels+=("$project"/*.cpp); fi
sources=(src/*.cpp systems/*.cpp)
if [[ -n $project ]]; then sources+=("$project"/*.cpp); fi
"$cxx" -std=c++17 -Wall -Wextra -fno-exceptions "${flags[@]}" "${link[@]}" "${sources[@]}" -o "$dest.$ext"
python3 prepare.py demo
echo "Built $mode"
hash=$(python3 -c 'import hashlib,pathlib,sys;print(hashlib.sha256(pathlib.Path(sys.argv[1]).read_bytes()).hexdigest()[:10])' "$dest.$ext")
variant=$mode
if [[ $mode == web ]]; then variant=web_dlink_nothreads_release; fi
if [[ $mode == web ]]; then tag=web-build; else tag=build; fi
printf '%s/%s\n' "$hash" "$variant" >"demo/addons/sim_ecs/$tag.txt"
# List the registered kernels with the host compiler (the target may not run
# here) and record them, with the inputs, in this target's manifest. A failed
# registration stops the build.
host=${HOST_CXX:-g++}
if [[ $mode == macos ]]; then host=clang++; fi
"$host" -std=c++17 -O1 -Isrc tests/list_kernels.cpp "${kernels[@]}" -o build/list_kernels
./build/list_kernels >"build/kernels-$mode.txt"
python3 manifest.py "$mode" "$dest.$ext" "build/kernels-$mode.txt" "$("$cxx" --version | head -n 1)" "$project"
