#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
backend=${1:-flecs}
./build.sh linux "$backend"
extra=()
if [[ $backend == flecs ]]; then
 extra=(-DSIM_FLECS -Ithird_party/flecs/distr build/flecs-linux.o)
fi
shopt -s nullglob
kernels=(src/builtin_systems.cpp systems/*.cpp)
"${CXX:-g++}" -std=c++17 -O2 -Wall -Wextra -fno-fast-math -ffp-contract=off -Isrc tests/core.cpp "${kernels[@]}" "${extra[@]}" -o build/core
./build/core
run(){
 local name=$1; shift
 timeout 90 "${GODOT:-godot}" --headless --path demo "$@" 2>&1 | tee "build/$name.log"
 if grep -Eq 'SCRIPT ERROR|^ERROR:|^FAIL ' "build/$name.log"; then exit 1; fi
}
run import --import
run suite --script test.gd
grep -q "^Storage: $backend" build/suite.log
grep -q '^RESULT .* checks, 0 failures' build/suite.log
run demo -- --smoke
grep -q '^DEMO OK' build/demo.log
run perf --script benchmark.gd
grep -q 'script 10k' build/perf.log
