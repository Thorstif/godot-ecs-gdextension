# Change plan E1 to E8: what shipped

Base: 39af5af. Every item is opt-in or keeps its old behaviour by default, so the
showcase and other games keep working until they adopt a feature. Measurements
are Windows x64 (MSVC 19.51, Godot 4.7.2 headless), from `demo/benchmark.gd`.

| Item | Shipped | Compatibility check |
|---|---|---|
| E1 profiling | `set_profiling`, `profile()`; native per-call, per-grid counters and timers | Profiled and unprofiled worlds end in identical state; toggling between steps too; a failed step keeps the last snapshot (`test_profiling`) |
| E2 bounded nearest | `keep_nearest` with `partial_sort`, one `nearer` order shared by queries and `hit` | Differential test against the full sort: 2D and 3D, ties, negative coordinates, boundaries, empty, destroyed ids, key modes, limits 1, 10, M and above M, unrestricted, clusters, linear fallback (`nearest()` in tests/core.cpp) |
| E3 project kernels | `-Systems` / `SIM_ECS_SYSTEMS`, `manifest-<target>.json`, kernel lister, `examples/project_kernel`, `kernels_check.gd`, CI jobs | Builds without the option are unchanged; the full suite passes with and without the example |
| E4 exclusive impacts | `impact1..4_vec2/vec3`, `add_impacts`, `die_full_*`, `add_deaths(..., velocity)` | `add_hits` and `die` untouched; `test_impacts` shows the old double hit next to the new single one |
| E5 roll | `roll` option for 3D `transforms()` and `draw()`, op 54 | Without roll the old op and code path run, so buffers are bit-identical |
| E6 scheduling | `schedule`, `set_enabled`, `is_enabled`, `ran` | Default period 1 and enabled: the same delta reaches every system as before |
| E7 cross-entity reads | `Lookup<...>` kernel argument, `gather_*` kernels, `add_gather`, `EcsWorld.gather` | New argument; existing kernel signatures unchanged |
| E8 swept hits | `sweep1..4_vec2/vec3`, `add_sweeps` | Separate kernels; nothing switches to them implicitly |

## Measurements

| Benchmark | Before | After |
|---|---|---|
| 1000 script queries, radius 8 of 10k (~123 matches), no limit | 6.8 ms | 6.8 ms |
| ... limit 8 | 6.9 ms | 4.9 ms |
| ... limit 1 | 6.9 ms | 4.2 ms |
| `nth_element` + prefix sort instead of `partial_sort`, limit 8 / 1 | | 5.2 / 5.2 ms (not kept) |
| 10k grid + separate + script step, profiling off / counters / timed | | 2.28 / 2.34 / 2.33 ms p50 |
| grid 10k and 50k rebuild + separate, profiling off | 1653 / 10232 us | 1653 / 10261 us |
| 3000-row script rule: every step / period 6 / 6 cohorts | | p95 2.9 / 2.9 / 0.5 ms; period 6 p50 6 us |
| gather 10k: native random / native clustered / `EcsWorld.gather` / script snapshot + id map | | 58 / 51 / 59 / 1659 us |

Notes:

- E2: the query keeps its scratch vector between calls, so the remaining cost is
  the traversal and the bridge, not allocation. A bounded heap was not needed.
  The comparator is passed as a lambda: passing the function itself stopped
  MSVC inlining it and made unlimited queries 18% slower.
- E1: grid counting is a compile-time branch, so with profiling off the query
  loop is the old one. Counters cost an extra bridge call per system per step.
- E6: period 6 lowers the mean but not the peak; cohorts lower both.

## Behaviour and semantics worth knowing

- E4 policy: within a class the winner is the lowest squared center distance,
  then the lower token, as before. Across classes `IMPACT_NEAREST` compares
  center distances directly; `IMPACT_DEEPEST` compares distance relative to each
  class's radius. Equal scores go to the lower token, then the earlier class.
- E5 sign: roll turns the basis about its own Z axis after facing, the same as
  `Basis.looking_at(facing) * Basis(Vector3.BACK, roll)`; positive roll turns
  local +X toward local +Y. A zero roll may turn a -0.0 into 0.0; leave roll out
  for the bit-identical path.
- E6 first run: the time since freeze. Pauses (delta 0) and variable deltas are
  summed. Grids and command producers refuse a period above 1.
- E7 read phase: reads see the world as the systems before the reader left it.
  A kernel cannot look up a column it writes.
- E8: contact is solved per target against relative motion over [0, dt];
  initial overlap is time 0; tangency counts; zero relative velocity only hits
  on overlap. The broad phase queries the path's midpoint with radius + half
  the path + max_target_speed * dt.

## Release checklist status

- Done here: native core tests and the Godot suite, demo smoke and benchmark on
  Windows, with and without the example project kernel; a duplicate kernel name
  stops the build.
- Not run here: `test.sh`, `build.sh linux`, `web.sh` and the browser test.
  This machine has no Linux toolchain or Emscripten. CI runs them on push,
  including the example kernel in Chromium, and uploads `linux-plain`,
  `windows-msvc` and `web-plain` artifacts for vendoring.
- Vendoring: rebuild all three targets from one commit and copy
  `demo/addons/sim_ecs/` with its three manifests before a game depends on
  any of this.
