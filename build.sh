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
 *) echo 'Usage: bash build.sh linux|web|macos|windows'; exit 1;;
esac
# The bridge, built-in kernels and any project kernels under systems/.
shopt -s nullglob
sources=(src/*.cpp systems/*.cpp)
"$cxx" -std=c++17 -Wall -Wextra -fno-exceptions "${flags[@]}" "${link[@]}" "${sources[@]}" -o "$dest.$ext"
python3 prepare.py demo
echo "Built $mode"
hash=$(python3 -c 'import hashlib,pathlib,sys;print(hashlib.sha256(pathlib.Path(sys.argv[1]).read_bytes()).hexdigest()[:10])' "$dest.$ext")
variant=$mode
if [[ $mode == web ]]; then variant=web_dlink_nothreads_release; fi
if [[ $mode == web ]]; then tag=web-build; else tag=build; fi
printf '%s/%s\n' "$hash" "$variant" >"demo/addons/sim_ecs/$tag.txt"
