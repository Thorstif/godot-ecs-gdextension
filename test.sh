#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
./build.sh linux
shopt -s nullglob
kernels=(src/builtin_systems.cpp systems/*.cpp)
if [[ -n ${SIM_ECS_SYSTEMS:-} ]]; then kernels+=("$SIM_ECS_SYSTEMS"/*.cpp); fi
"${CXX:-g++}" -std=c++17 -O2 -Wall -Wextra -fno-fast-math -ffp-contract=off -Isrc tests/core.cpp "${kernels[@]}" -o build/core
./build/core
run(){
 local name=$1; shift
 timeout 180 "${GODOT:-godot}" --headless --path demo "$@" 2>&1 | tee "build/$name.log"
 if grep -Eq 'SCRIPT ERROR|^ERROR:|^FAIL ' "build/$name.log"; then exit 1; fi
}
run import --import
run kernels --script kernels_check.gd
grep -q '^KERNELS OK' build/kernels.log
run project --script project_kernel_test.gd
if [[ -n ${SIM_ECS_SYSTEMS:-} ]]; then grep -q '^PROJECT KERNEL OK' build/project.log; fi
run suite --script test.gd
grep -q '^RESULT .* checks, 0 failures' build/suite.log
run demo -- --smoke
grep -q '^DEMO OK' build/demo.log
run perf --script benchmark.gd
grep -q 'script 10k' build/perf.log
