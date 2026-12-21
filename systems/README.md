# Project kernels

Every `.cpp` file in this folder is compiled into the Sim ECS library together with `src/`. Put your game's native systems here, then rebuild (`./build-windows.ps1`, `bash build.sh linux`, `bash web.sh`). The bridge and the GDScript facade do not change.

To keep a game's kernels in the game's own repository instead, pass their folder to the build: `./build-windows.ps1 -Systems C:\game\native`, or `SIM_ECS_SYSTEMS=/game/native bash build.sh linux` and `SIM_ECS_SYSTEMS=/game/native bash web.sh`. [examples/project_kernel](../examples/project_kernel/README.md) has a complete example and the release recipe. Every build writes `bin/manifest-<target>.json` with the kernels it registered, and stops if a registration fails.

Limits per kernel: 1 to 8 terms, up to 64 parameters, up to 4 grids, up to 8 resource terms, 8 lookup terms and 8 command slots, and a name of at most 127 UTF-8 bytes. A library holds up to 256 kernels.

A kernel is a captureless function over the rows of one matching table. Register it with a static `sim::Registrar`:

```cpp
// systems/wind.cpp
#include "native.hpp"

namespace {
using namespace sim;

// Terms: velocity (written), mass (read). Params: [wind x, wind y].
const Registrar wind{"wind_vec2",
    [](Rows<Write<Vec2>, Read<float>> rows, float dt, Params p) {
        auto v = rows.col<0>();
        auto mass = rows.col<1>();
        for (size_t i = 0; i < rows.size(); ++i) {
            v[i].x = v[i].x + p[0] / mass[i] * dt;
            v[i].y = v[i].y + p[1] / mass[i] * dt;
        }
    }, 2};
}
```

Bind it from GDScript before `freeze()`. Pass one column per term, in term order, and exactly as many parameters as the kernel declares:

```gdscript
world.add_native_system(&"wind", &"wind_vec2", [&"velocity", &"mass"],
    [], [], [&"move"], PackedFloat32Array([3.0, 0.0]))
```

Rules:

- Terms are `Read<T>` or `Write<T>` with `T` one of `int32_t`, `int64_t`, `float`, `sim::Vec2` or `sim::Vec3`, matching `I32`, `I64`, `F32`, `VEC2_F32` and `VEC3_F32`. A kernel takes 1 to 8 terms and up to 64 parameters.
- `col<I>()` returns `T*` for write terms and `const T*` for read terms, valid only during the call. `rows.ids()` gives the entity tokens of the same rows.
- The kernel runs once per nonempty matching table. Optional `required` and `excluded` filters narrow the match, like any system.
- No Godot calls, no allocation per row and no retained pointers. Structural changes (spawn, destroy, add, remove) go through a `Commands<...>` argument, described below, and apply at the end of the step.
- Kernel names are global to the library and at most 127 UTF-8 bytes. If two kernels share a name (including one rejected for another reason), every definition with that name is disabled, since which one registers first depends on link order. The extension prints an error naming the kernel when it loads, and add_native_system reports it. `EcsWorld.native_systems()` lists the kernels that are available.
- Keep the arithmetic simple and explicit if results must match across platforms. Builds use `-ffp-contract=off` or `/fp:strict`. Avoid `std::fma`, `-ffast-math` and transcendental functions in kernels that feed parity checks.
- In a template kernel, write `rows.template col<0>()`. See `src/builtin_systems.cpp`.

## Kernels that query spatial grids

Add a fourth `sim::Grids` argument and pass the number of grids the kernel uses (1 to 4) after the parameter count. The script binds grid labels in the same order:

```cpp
// Terms: count (written), position (read). Params: [radius]. Grids: one.
const Registrar count_near{"count_near_vec2",
    [](Rows<Write<int32_t>, Read<Vec2>> rows, float, Params p, Grids g) {
        auto n = rows.col<0>();
        auto pos = rows.col<1>();
        for (size_t i = 0; i < rows.size(); ++i) {
            n[i] = 0;
            g[0].near(pos[i], p[0], [&](const Neighbor &hit) {
                if (hit.id != rows.ids()[i]) ++n[i];
            });
        }
    }, 1, 1};
```

```gdscript
world.add_grid(&"grid", &"position", 10.0)
world.add_native_system(&"crowding", &"count_near_vec2", [&"crowd", &"position"],
    [], [], [], PackedFloat32Array([10.0]), [&"grid"])
```

- `near(point, radius, fn)` takes a `Vec2` or `Vec3` and calls `fn(const sim::Neighbor &)` for every grid entry within the radius, the boundary included. A `Neighbor` holds the entity token `id`, its position `p` (a `Vec3`; z is 0 in a 2D grid), the grid's `key` column (0 without one) and the squared distance `d2`. The entity itself is among the hits when it is in the grid.
- The order of hits is fixed for a given world history, so sums over neighbours are deterministic. It is not sorted by distance.
- Hits come from the grid's last rebuild. A bound grid rebuilds before the kernel runs in every step.
- `run_native` refuses a binding with the wrong number of grids or a grid that has never been built. It does not know which dimension or key a kernel expects: a `Vec2` query of a 3D grid searches the plane z = 0, and an unkeyed grid reports key 0. The facade checks the grid's dimension for the built-in separate and hit kernels, and the hit kernels also require a grid keyed by their team column; a custom kernel can check `dim()` itself.

## Kernels that use world resources

Add a last `sim::Res<...>` argument with `Read<T>` or `Write<T>` terms, after `Grids` if the kernel has one. `get<I>()` returns `T&` for write terms and `const T&` for read terms:

```cpp
// Terms: health (read). Resources: total health (written).
const Registrar sum_health{"sum_health",
    [](Rows<Read<float>> rows, float, Params, Res<Write<float>> total) {
        auto hp = rows.col<0>();
        for (size_t i = 0; i < rows.size(); ++i) total.get<0>() += hp[i];
    }};
```

```gdscript
world.define_resource(&"fleet_health", EcsWorld.F32)
world.add_native_system(&"tally", &"sum_health", [&"health"], [], [], [],
    PackedFloat32Array(), [], [&"fleet_health"])

# Each physics tick: reset, step, read.
world.set_resource(&"fleet_health", 0.0)
world.step(delta)
var health: float = world.get_resource(&"fleet_health")
```

- The kernel runs once per matching table and the resource keeps its value between those calls and between steps. Reset it yourself when you want a per-step total.
- Pass one resource key per `Res` term, in order. Kinds must match and keys must be distinct.
- In a template kernel, write `res.template get<0>()`.

## Kernels that read other entities

Add a `sim::Lookup<...>` argument, after `Grids` and `Res` and before `Commands`, with `Read<T>` terms. The script binds one value column per term, in order, as the last argument of `add_native_system`. `get<I>(id, out)` copies that column of any live entity of the world into `out` and returns true; it returns false, leaving `out` alone, for a stale token, a token of another world or an entity without the column:

```cpp
// Terms: target token (read), aim (written). Lookup: position.
const Registrar aim{"aim_vec2",
    [](Rows<Read<int64_t>, Write<Vec2>> rows, float, Params, Lookup<Read<Vec2>> pos) {
        auto target = rows.col<0>();
        auto out = rows.col<1>();
        for (size_t i = 0; i < rows.size(); ++i)
            if (!pos.get<0>(target[i], out[i])) out[i] = Vec2{0, 0};
    }};
```

```gdscript
world.add_native_system(&"aim", &"aim_vec2", [&"target", &"aim"], [], [], [&"steer"],
    PackedFloat32Array(), [], [], [], [&"position"])
```

- Reads see the world as the systems before this one in the step left it, the same for every row, so results do not depend on table order.
- A kernel cannot look up a column it writes: the facade and `run_native` refuse the binding. To read targets' positions while moving everything, look up a copy, such as last tick's position kept by `add_copy`.
- The built-in `gather_i32`, `gather_i64`, `gather_f32`, `gather_vec2` and `gather_vec3` kernels (`EcsWorld.add_gather`) copy one column by reference into a column of the requester, with a validity flag. Scripts can do the same with `EcsWorld.gather(refs, column)`.
- In a template kernel, write `lookup.template get<0>(id, out)`.

## Sums and counts

A writable resource is a reduction: the kernel runs once per matching table and the resource keeps its value across those calls, so `+=` accumulates over every table. Reset it before stepping (`set_resource(&"total", 0.0)`) when you want a per-step value. Tables are visited in a fixed order, so a float sum is deterministic for a given world history, though not equal to a sum in another order. There are no grouped reductions (sum per team and so on); a kernel can keep a few resources, one per group, until more is needed.

## Kernels that spawn, destroy and emit events

Add a last `sim::Commands<...>` argument, after `Grids` and `Res` if the kernel has them. Its slot types say what the kernel may do; the script binds each slot in order:

| Slot | Kernel calls | Script binds |
|---|---|---|
| `Spawn<T...>` | `cmd.spawn<I>(values...)` | `[prefab, column...]`: one prefab column per value |
| `Event<T...>` | `cmd.emit<I>(values...)` | an event channel whose fields have these kinds |
| `Tag` | `cmd.tag<I>(id)`, `cmd.untag<I>(id)` | a TAG column |
| `Field<T>` | `cmd.set<I>(id, v)`, `cmd.add<I>(id, delta)` | a value column of kind T |

`cmd.destroy(id)` needs no slot.

```cpp
// Terms: health, position (read). Spawns wreckage and reports kills.
const Registrar wreck{"wreck",
    [](Rows<Read<float>, Read<Vec2>> rows, float, Params,
       Commands<Spawn<Vec2>, Event<Vec2, int64_t>> cmd) {
        auto hp = rows.col<0>();
        auto pos = rows.col<1>();
        for (size_t i = 0; i < rows.size(); ++i)
            if (hp[i] <= 0) {
                cmd.spawn<0>(pos[i]);
                cmd.emit<1>(pos[i], rows.ids()[i]);
                cmd.destroy(rows.ids()[i]);
            }
    }};
```

```gdscript
world.define_prefab(&"wreck", {&"position": null, &"life": 5.0, &"debris": null})
world.define_event(&"kills", {&"at": EcsWorld.VEC2_F32, &"who": EcsWorld.I64})
world.add_native_system(&"wreck", &"wreck", [&"health", &"position"], [&"ship"], [], [],
    PackedFloat32Array(), [], [], [[&"wreck", &"position"], &"kills"])
```

- Nothing changes until the end of the step. Commands then replay in the order they were recorded: kernels in system order, tables in a fixed order, rows in table order. The result is deterministic.
- A command on an entity that is no longer alive, or that lacks the field, is skipped. `add` on I32 and I64 wraps.
- Event rows from one step are readable through `EcsWorld.events()` until the next step completes.
- In a template kernel, write `cmd.template spawn<0>(...)`.
