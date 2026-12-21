# Sim ECS | Godot 4.7.2

A working C++17 GDExtension with a typed GDScript facade, an engine-independent storage API, two MultiMesh examples and repeatable numerical tests. This is a first implementation of the Revision 4 proposal. It targets the standard **single-precision** Godot 4.7.2 editor. Custom double-precision engines are unsupported.

## Run the example

1. Build the library for your host first: `bash build.sh linux`, `./build-windows.ps1` on Windows (see below) or `bash build.sh macos`. The build scripts seed the hidden demo/.godot/extension_list.cfg file. Close the editor before changing binaries.
2. Import **demo/project.godot** through the Godot project manager. Let the initial scan finish before running. Press F5.
3. Use View 3D, Count +, Pause and Run tests. Both views simulate the same three groups with an origin-centered unit spring. Count cycles through 1k, 10k and 50k. The upper timing covers the world step only. The bottom result checks simulation, not rendering.

On a clean scan in this Linux environment, Godot 4.7.2 aborted on exit when the native class and scripts were first discovered together. Seeding .godot/extension_list.cfg loads the extension before scanning. All build scripts seed it. If you delete .godot, run python3 prepare.py demo (python prepare.py demo on Windows) before launching. Close Godot before seeding the list.

To use the extension in another project, see [Use Sim ECS in your own project](#use-sim-ecs-in-your-own-project).

## Build from source

The build needs no downloads beyond a C++17 toolchain and Python 3 for the build ID. The archive includes the Godot 4.7.2 C header generated via godot --headless --dump-gdextension-interface. It retains the Godot MIT license. No SCons or godot-cpp installation is required.

| Target | From the extracted root | Verification here |
|---|---|---|
| Linux x86-64 | bash build.sh linux | Built and tested with GCC 14.2 |
| Windows x64 | ./build-windows.ps1 from any PowerShell | Built and tested with MSVC 14.51 (VS 18), Windows 11 |
| macOS host arch | bash build.sh macos | Build recipe only, signing left to distributor |
| Web from Linux | bash web.sh | Passed desktop Chromium in CI, both isolation modes |

```bash
bash test.sh
```

Storage is a small archetype store in src/world.hpp: one table per component signature, one contiguous array per component, and swap removal. Entity handles pack a world serial, a slot generation and a slot index, so stale handles never resolve. Do not rely on row order or persist tokens across runs. Earlier versions also offered a Flecs 4.2.0 backend. It was removed because the code used none of Flecs' query, relationship or tooling features, while it made the binary several times larger (the Windows DLL went from about 980 KB to 206 KB without it) and was slower in every benchmark. It remains in git history.

### Windows

Install Visual Studio 2019, 2022 or 18 (or the Build Tools) with the **Desktop development with C++** workload. No Developer PowerShell is needed: if cl.exe is not on PATH, the script finds the newest installation with vswhere and imports its x64 environment. Close the Godot editor first, since it locks the DLL.

```powershell
./build-windows.ps1
./test-windows.ps1 -Godot "C:\path\to\Godot_v4.7.2-stable_win64.exe"
```

test-windows.ps1 is the Windows equivalent of test.sh. It builds the DLL, compiles and runs tests/core.cpp with the same flags, then runs the import, test.gd, the demo smoke run and the benchmark, failing on any Godot error line. It uses -Godot, else $env:GODOT, else godot.exe on PATH. The Windows GUI build of Godot detaches from the console, so run it by hand with the _console.exe build, or rely on the script, which redirects its output. MSVC uses /fp:strict, which disables FMA contraction like -ffp-contract=off, and /Brepro, so build.txt only changes when the code does. The MinGW cross-compile in CI (bash build.sh windows) is a compile check only.

## Use Sim ECS in your own project

The addon is a GDExtension plus two GDScript classes. It needs the standard single-precision Godot 4.7.2 and a library built for every platform you run or export on.

1. **Build the libraries.** bin/ is not tracked in git, so a fresh clone has none. Build for your editor's host and each export target, as described in [Build from source](#build-from-source). On Windows run ./build-windows.ps1, which writes demo/addons/sim_ecs/bin/sim_ecs.dll. Web exports need bash web.sh on Linux for sim_ecs.wasm.
2. **Copy the folder.** Copy the whole demo/addons/sim_ecs folder to addons/sim_ecs in your project, and keep that exact path: sim_ecs.gdextension and the preload in ecs_world.gd both refer to res://addons/sim_ecs/. From bin/ you only need the libraries for your platforms (.dll for Windows, .so for Linux, .dylib for macOS, .wasm for web). build.txt and web-build.txt are build labels used by the demo and are optional. Keep LICENSE.txt.
3. **Register the extension before the first import.** With the Godot editor closed, run prepare.py against your project folder (the one containing project.godot):

   ```bash
   python3 prepare.py /path/to/your/project      # Linux and macOS
   python prepare.py C:\path\to\your\project      # Windows
   ```

   It adds res://addons/sim_ecs/sim_ecs.gdextension to .godot/extension_list.cfg and keeps any entries already there. Run it again if you delete the .godot folder.
4. **Open the project.** Let the first scan finish. EcsWorld and EcsBatch are then global classes. There is nothing to enable under Project Settings > Plugins, because this is a GDExtension, not an editor plugin.
5. **Drive a world from a scene.** Create a world per simulation, set it up before freeze(), step it from _physics_process and close it on teardown:

   ```gdscript
   extends Node
   var world := EcsWorld.new()

   func _ready() -> void:
       world.define_value(&"p", EcsWorld.VEC2_F32)
       world.define_value(&"v", EcsWorld.VEC2_F32)
       world.add_movement(&"move", &"p", &"v")
       if world.freeze() != OK:
           push_error(world.last_error())
       world.spawn({&"p": Vector2.ZERO, &"v": Vector2.RIGHT})

   func _physics_process(dt: float) -> void:
       if world.step(dt) != OK:
           set_physics_process(false)
           push_error(world.last_error())

   func _exit_tree() -> void:
       world.close()
   ```

   For rendering, pass world.transforms(&"p") to a MultiMesh buffer. demo/main.gd shows the 2D and 3D versions.

**Updating the library.** Close the editor and any running game before replacing a binary. Godot keeps it loaded, and on Windows the file is locked. Copy the new library into addons/sim_ecs/bin/ and reopen the project.

**Web exports.** Use the Compatibility renderer. In the Web export preset set variant/extensions_support=true and variant/thread_support=false. Enable textures/vram_compression/import_etc2_astc in Project Settings, otherwise the editor can reject the preset without naming the missing setting. Install the matching 4.7.2 export templates and serve the export over HTTPS with application/wasm. demo/export_presets.cfg and demo/project.godot are working references, and [Browser build and release checks](#browser-build-and-release-checks) covers testing.

## A minimal native movement example

```gdscript
extends Node
var w := EcsWorld.new()

func _ready() -> void:
    w.define_value(&"p", EcsWorld.VEC2_F32)
    w.define_value(&"v", EcsWorld.VEC2_F32)
    w.add_movement(&"move", &"p", &"v")
    w.freeze()
    w.spawn({&"p": Vector2.ZERO, &"v": Vector2.RIGHT})
    if w.step(0.5) == OK:
        print(w.column(&"p")) # [(0.5, 0.0)]

func _exit_tree() -> void:
    w.close()
```

Check Error results during setup too. To create or remove many entities at once, use spawn_many and destroy_many (see [Bulk spawn and destroy](#bulk-spawn-and-destroy)). To fill a fresh world, populate(["p","v"], 10000) followed by set_column with a complete matching packed array is the cheapest option. See demo/main.gd. add_movement and add_orbit are shortcuts for built-in native kernels; see [Native systems](#native-systems) for writing your own. The low-level SimStorage.op method is private implementation detail.

## Bulk spawn and destroy

Per-entity spawn and destroy cost several dictionary and bridge operations each. For bullets, particles and other high-churn entities, spawn and destroy in bulk:

```gdscript
# Values are packed arrays of one length; extra lists tags (or values left at zero).
var ids := w.spawn_many({&"p": positions, &"v": velocities}, [&"bullet"])
w.destroy_many(expired) # PackedInt64Array of live ids
w.spawn_many({}, [&"p", &"v"], 100) # No values: pass a count.
```

- The packed type must match the component: PackedInt32Array for I32, PackedInt64Array for I64, PackedFloat32Array for F32, PackedVector2Array for VEC2_F32 and PackedVector3Array for VEC3_F32. Tags cannot carry values.
- Outside a step both apply immediately and spawn_many returns the new ids. During a callback they queue like other commands, and spawn_many returns one negative ticket per entity. Use the tickets in later commands of the same tick (for example add or destroy), and resolve them after the step.
- destroy_many accepts repeated ids but not tickets or dead ids. It checks every id when called and fails without queuing anything if one is not alive.
- During a step, each bulk command counts its rows against command_limit; outside a step there is no limit, since commands commit at once. Preflight treats bulk commands like the per-entity ones: a write, add or remove to an entity that an earlier destroy_many in the same tick destroys fails the whole tick, and nothing is applied.
- Replacing 1,024 of 10,240 entities in one step took about 0.15 ms on Windows x64, against about 13 ms with per-entity commands. benchmark.gd reports both.

## Native systems

Hot loops belong in C++ kernels. A kernel is a captureless function over the rows of one matching table, with a typed signature of `Read<T>` and `Write<T>` terms, registered by name with a static `sim::Registrar` (src/native.hpp). Registration needs no change to the bridge or the GDScript facade: put the file in systems/ (or src/) and rebuild. All build scripts compile every .cpp in both folders, plus a game's own kernel folder passed as -Systems or SIM_ECS_SYSTEMS; [examples/project_kernel](examples/project_kernel/README.md) shows how to build and ship one, with per-target manifests.

```cpp
// systems/drag.cpp
#include "native.hpp"
namespace {
using namespace sim;
// Terms: velocity (written). Params: [drag per second].
const Registrar drag{"drag_vec2",
    [](Rows<Write<Vec2>> rows, float dt, Params p) {
        auto v = rows.col<0>();
        const float keep = 1.0f - p[0] * dt;
        for (size_t i = 0; i < rows.size(); ++i) { v[i].x = v[i].x * keep; v[i].y = v[i].y * keep; }
    }, 1};
}
```

```gdscript
# Before freeze(): one column per term, in term order, then the parameters.
w.add_native_system(&"drag", &"drag_vec2", [&"v"], [], [], [&"move"], PackedFloat32Array([0.5]))
```

- Term types are `int32_t`, `int64_t`, `float`, `sim::Vec2` and `sim::Vec3`, matching I32, I64, F32, VEC2_F32 and VEC3_F32. A kernel takes 1 to 8 terms and up to 64 float parameters. `col<I>()` is `T*` for write terms and `const T*` for read terms, valid for that call only. `rows.ids()` gives the rows' entity tokens.
- add_native_system checks the kernel name, column count and kinds, distinct columns and the parameter count at registration, and the native side checks them again on every run. Write terms count as the system's writes. The optional required, excluded and after arguments work as for script systems.
- A step crosses the bridge once per native system, then the kernel runs once per nonempty matching table. Kernels make no Godot calls and no per-row allocations, keep no pointers and cannot change structure. Use script systems and commands for spawns and component changes.
- Built-in kernels: move_f32/vec2/vec3 (position, velocity), orbit_f32/vec2/vec3 (position, velocity, unit spring), damp_f32/vec2/vec3 (velocity, one parameter: rate per second), copy_f32/vec2/vec3 (target, source), separate_vec2/vec3 (velocity, position; parameters radius and strength; one grid, see [Spatial grids](#spatial-grids)), bounce_vec2/vec3 (position, velocity; resources low and high corner, see [World resources](#world-resources)), and the command kernels expire, fire_vec2/vec3, hit_vec2/vec3 and die_vec2/vec3 (see [Native commands and events](#native-commands-and-events)). EcsWorld.native_systems() lists every available name. If two kernels share a name, all of them are disabled and the extension prints an error at load. If no kernels registered at all, it prints that too.
- Kernels that feed parity checks should use plain multiply and add. The builds forbid FMA contraction, but std::fma, fast-math and transcendental functions can still differ across platforms.

See systems/README.md for the full rules and a multi-term example.

## Spatial grids

A grid answers "which entities are near this point?" without checking every pair. It is rebuilt natively as a system of its own each step, so the systems after it see this step's positions.

```gdscript
# Before freeze(). Cell size about the usual query radius works well.
world.add_grid(&"ships", &"position", 50.0, [], [], [&"move"], &"team")
# A native kernel that queries it: one grid label per grid the kernel declares.
world.add_native_system(&"spread", &"separate_vec2", [&"velocity", &"position"],
    [], [], [], PackedFloat32Array([40.0, 5.0]), [&"ships"])

# From script, at any time: nearest first, ties broken by id. A limit selects the
# nearest few without sorting the rest: about 28% faster at 8 of 128 matches.
var enemies := world.nearby(&"ships", Vector2(100, 0), 300.0, {"other_key": 1, "limit": 5})
```

- add_grid(label, pos, cell, required, excluded, after, key) indexes every row with pos (a VEC2_F32 or VEC3_F32 column) plus required and none of excluded. key optionally names an I32 column, such as a team, that queries can filter on. The label is also the system's label, so other systems can order themselves after it. Up to 16 grids per world.
- A native system that binds a grid always runs after that grid's rebuild. Define the grid first.
- nearby(label, point, radius, options) takes a Vector2 for a 2D grid or a Vector3 for 3D. The boundary is included. Options: limit (keep the nearest n), key (only that key value) and other_key (only other values). update_grid(label) rebuilds immediately, for example right after spawning outside a step; querying a grid that was never built is an error.
- The grid is a snapshot. Between rebuilds it keeps the positions, keys and ids it was built with; nearby() leaves out entities destroyed since. Entities with a non-finite coordinate are left out.
- In C++, a kernel takes a fourth Grids argument and declares how many grids it uses: grids[0].near(position, radius, [&](const sim::Neighbor &n) { ... }) visits every hit with its id, position, key and squared distance, in a fixed order for a given world history. See systems/README.md and separate() in src/builtin_systems.cpp.
- Cost on Windows x64 (MSVC), with about 8 neighbours per query: a rebuild takes about 0.15 ms at 10k entities and 0.8 ms at 50k. Rebuild plus separation takes about 1.7 ms at 10k and 10 ms at 50k. benchmark.gd reports both.

## World resources

A resource is one value that belongs to the world rather than to an entity: arena bounds, a team's score, a timer.

```gdscript
# Before freeze(). Kinds: I32, I64, F32, VEC2_F32, VEC3_F32. Values start at zero.
world.define_resource(&"arena_low", EcsWorld.VEC2_F32, Vector2(-500, -500))
world.define_resource(&"arena_high", EcsWorld.VEC2_F32, Vector2(500, 500))
world.define_resource(&"kills_blue", EcsWorld.I32)
# Built-in native kernel that reflects entities off the arena walls.
world.add_bounce(&"walls", &"position", &"velocity", &"arena_low", &"arena_high", [], [], [&"move"])

# Any time, including inside script systems.
world.set_resource(&"arena_high", Vector2(400, 400))
var kills: int = world.get_resource(&"kills_blue")
```

- Up to 64 resources per world. set_resource takes effect immediately, so systems later in the same step see the new value; get_resource returns the current value.
- A native kernel binds resources with a last Res<...> argument, typed like its column terms: Res<Read<float>, Write<int32_t>> and so on. res.get<0>() is a reference that stays valid for the call. add_native_system takes one resource key per term, in order, after the grid labels. Values persist across the kernel's calls for each table and across steps, so a kernel can accumulate into one. See systems/README.md.
- Resources do not order systems. When one system writes a resource that another reads, order them with after.

## Native commands and events

Native kernels can spawn, destroy, tag and write to other entities, and emit typed events, without leaving C++. They record commands during the step. The commands apply at the end of the step, after the script command log, in the order the kernels recorded them. Event rows are readable after the step.

```gdscript
# Before freeze(). A prefab is what a kernel spawns; null means a tag or a zero value.
world.define_prefab(&"bullet", {&"position": null, &"velocity": null, &"life": 2.0, &"damage": 10.0, &"team": 0, &"shot": null})
# An event channel: named fields, each I32, I64, F32, VEC2_F32 or VEC3_F32.
world.define_event(&"hits", {&"at": EcsWorld.VEC2_F32})
world.define_event(&"deaths", {&"at": EcsWorld.VEC2_F32})

# Built-in battle kernels.
world.add_grid(&"targets", &"position", 20.0, [&"health"], [], [&"move"], &"team")
world.add_fire(&"fire", &"cooldown", &"position", &"velocity", &"bullet", 0.25, 400.0, [&"ship"], [], [&"move"])
world.add_hits(&"hit", &"position", &"damage", &"team", &"targets", &"health", &"hits", 6.0, [&"shot"], [], [&"move"])
world.add_deaths(&"die", &"health", &"position", &"deaths", [&"ship"])
world.add_expire(&"expire", &"life", [&"shot"])

# After each step: one packed array per field, in emission order.
var hits: Dictionary = world.events(&"hits")
for at in hits.at:
    spawn_spark(at)
```

- fire shoots the prefab along each entity's velocity every interval seconds. The shot's position and velocity come from the shooter; the prefab supplies the rest.
- hit makes each projectile strike the nearest entity of another team within the radius, using a grid over the same position kind keyed by the projectiles' team column (add_hits checks both). It subtracts damage from the target's health, emits the projectile's position and destroys the projectile. Hits from one step all land before die checks health, in the next step.
- die destroys entities with health at or below zero and emits their position. expire counts a lifetime down and destroys at zero.
- A command on an entity that has died, or that lacks the field, by the time it applies is skipped. Two shots may hit the same ship, and both may kill it.
- Commands apply only after the step's systems, so systems in the same step still see the old world.
- Events stay readable until the next step completes, including from script systems in that step. event_count(key) returns just the row count.
- native_command_limit (default 1,000,000, set before freeze) bounds the commands and event rows per step. At the end of a step, both the script command log and the native one are checked before either applies: going over the limit, or lacking capacity for both logs' spawns, fails the step with nothing applied, no tickets resolved and the previous step's events kept. The capacity check does not count slots that the same step's destroys free.
- Your own kernels take a last Commands<...> argument; see systems/README.md. Pass one entry per command slot to add_native_system: a prefab and its columns for a Spawn slot, a channel for an Event, a tag column for a Tag and a value column for a Field.
- 1024 spawns and 1024 destroys per step from native kernels, at 10,240 entities, take about 80 us per step on Windows x64, including movement. The same churn from script takes about 145 us with spawn_many and destroy_many, and about 13 ms with one command per entity.

### One impact per projectile, swept hits and richer deaths

add_hits resolves one target class per system, and destroys commit only at the end of the step, so a shot within reach of a fighter and a destroyer bound to two add_hits systems damages both. add_impacts resolves a projectile family against up to four classes at once and lands at most one hit:

```gdscript
w.add_impacts(&"bolts", &"p", &"damage", &"team",
    [[&"fighters", &"hp", 4.0], [&"destroyers", &"armor", 6.0], [&"carriers", &"armor", 10.0]],
    &"hits", [&"bolt"], [], [], EcsWorld.IMPACT_NEAREST)
```

- Each class is [grid, health column, radius]. The grid must index the position kind and be keyed by the team column; radii must be finite and positive; the event channel has one field of the position's kind. Different health columns per class route damage, for example to armor.
- IMPACT_NEAREST picks the lowest center distance across all classes, the rule add_hits uses within one. IMPACT_DEEPEST divides by each class's squared radius, favouring the target the shot is deepest inside. Ties go to the lower entity token, then the earlier class; an entity in two grids resolves once. Separate shots at one target add up.
- add_sweeps is the continuous version for fast projectiles: over the step, the shot moves p + v t and each target its own velocity (looked up by token; none counts as at rest), and the shot hits whatever it reaches first, even between samples. The event reports the contact point. Rebuild the grids before movement and pass a max_target_speed that bounds every target. It deliberately changes hit rates compared with add_impacts.
- add_deaths(..., velocity) emits an I64 token, the position and the velocity of each dying entity, captured before destruction. The token is stale by the time anyone reads the event; use it as a key, not a handle.

## Reading other entities

```gdscript
# Script: one value per token, in order, with validity.
var aim := w.gather(target_ids, &"p")      # {"values": PackedVector2Array, "valid": PackedInt32Array}
# Native, every step: copy each row's target position into aim, with a flag.
w.add_gather(&"aim", &"target", &"p", &"aim", &"aim_ok", [&"ship"], [], [&"steer"])
```

A stale token, a token of another world or an entity without the column gives valid 0 and a zero value. Reads see the world as the systems before them in the step left it. Kernels can do the same with a Lookup argument (systems/README.md), and cannot look up a column they write. At 10k references gather takes about 60 us natively, against about 1.7 ms for a script snapshot and an id map.

## Scheduling and toggles

```gdscript
w.schedule(&"retarget", 6, 0)          # Before freeze: ticks where tick % 6 == 0.
w.set_enabled(&"retarget", false)      # Between steps, before or after freeze.
if w.ran(&"retarget"): pass            # Did it run in the step in progress or the last one?
```

- A skipped system gathers nothing and leaves its outputs as they were. The dependency order never changes.
- With accumulate (the default) a scheduled system receives the simulation time since it last ran, summed over the skipped steps whatever their deltas; the first run receives the time since freeze. Re-enabling starts a fresh interval: no catch-up burst.
- Grids and native systems that record commands or events run every step. A grid that an enabled native system queries cannot be disabled. Script systems that query a disabled grid see its last rebuild.
- A period of 6 makes every sixth step heavy. To spread the cost, split the rule into six systems on fixed cohort tags with phases 0 to 5: in benchmark.gd a 3000-row script rule costs 2.9 ms every step, 2.9 ms every sixth step with period 6, and 0.5 ms every step as six cohorts.

## Profiling

```gdscript
w.set_profiling(EcsWorld.PROFILE_TIMED)  # Or PROFILE_COUNTERS, or PROFILE_OFF (default).
w.step(dt)
var p := w.profile()                     # The last completed step's counters.
```

- Counters per system: rows, script callbacks, id, gathered and staged bytes, native commands and events recorded, and script grid queries. Times: the whole system, the time inside the extension for kernels and grid rebuilds, and the gather, callback and scatter phases of script systems. Script queries' time is nested inside callback time and never added twice.
- Per grid: rebuilds and entries, queries (native and script), linear fallbacks, entries examined, radius matches, and for script queries the eligible results after filtering and the results returned. A retry at a wider radius counts as a second query.
- Totals: step and commit time, script commands, native records, and external payload read by column, entities, transforms, draw and events between steps. Payload sizes leave out allocation overhead.
- Profiling never changes results. A failed step never replaces the last snapshot. Overhead in benchmark.gd: under 3% for a 10k grid, separation and script step with counters or times.

## Script systems

Register before freeze. The callback receives matching rows in packed batches. Every write column is also readable. Declare it once, in writes. This example uses a separate drag system after movement.

```gdscript
func drag(batch: EcsBatch, dt: float) -> Error:
    var v: PackedVector2Array = batch.column(&"v")
    var factor := exp(-dt)
    for i in v.size():
        v[i] *= factor
    return batch.submit(&"v", v)

# In _ready before freeze, after registering move
# w.add_batch_system(&"drag", [], [&"v"], drag, [], [], [&"move"])
```

- define_value accepts TAG, I32, I64, F32, VEC2_F32 or VEC3_F32. Tags use true for membership. Maximum 60 names per world. Names are case sensitive.
- Registration order breaks ties. The final three optional system arguments are required tags/values, exclusions and predecessor system names. Cycles and missing predecessors fail at freeze.
- entities(required, excluded), count(required, excluded), column(key, required, excluded) and transforms(key, required, excluded) return snapshots. Use identical filters for corresponding IDs and values. Writes can move rows. Never treat row numbers as handles.
- set_column checks packed type and full length. transforms returns a flat 8- or 12-float buffer per row for MultiMesh with no custom/color lanes. Samples use fixed groups, not a spatial partition.
- transforms(key, required, excluded, options) also orients, scales and interpolates. options can hold facing (2D: an F32 angle in radians or a VEC2_F32 direction, 0 faces +X; 3D: a VEC3_F32 direction that the mesh's -Z axis turns toward), scale (an F32 column), roll (3D with facing: an F32 angle in radians about the mesh's own Z axis, the basis of Basis.looking_at(facing) * Basis(Vector3.BACK, roll); without it, buffers are unchanged) and previous plus alpha. With previous, the drawn position is previous + (key - previous) * alpha. Keep previous up to date with add_copy(label, previous, key), registered before the systems that move key, and pass Engine.get_physics_interpolation_fraction() as alpha from _process so motion stays smooth when the display runs faster than physics. Set previous equal to key when spawning, or new entities streak in from the origin for one tick. Rows without an option's column are skipped. The rotation maths uses sqrt, sin and cos, so buffers are for drawing only and may differ in the last bits between platforms. demo/main.gd uses all of this.
- Culling: the cull option keeps only rows whose drawn position is inside a Rect2 (2D), an AABB (3D) or an Array of Planes with outward normals; cull_margin lets markers that straddle the edge stay, typically the mesh's radius. EcsWorld.view_planes_2d(node) and EcsWorld.view_planes_3d(camera, node) return the planes of what the viewport shows, in the local space of the node holding the MultiMesh. transforms() then returns only the kept rows. draw(multimesh, key, required, excluded, options) fills a MultiMesh in one call: it keeps instance_count at the full row count and sets visible_instance_count to the kept rows, so the MultiMesh is not reallocated as the view moves. Culling saves the transform work for off-screen rows and their GPU cost. At 50k rows with oriented, interpolated 2D transforms, a full buffer takes about 0.9 ms on Windows x64 and a view holding a quarter of the rows about 0.8 ms, since allocating the full buffer dominates; the gap grows with heavier transforms and smaller views.
- spawn, spawn_many, add, remove, write, destroy and destroy_many apply immediately outside step. During callbacks they queue until the end of the tick. A negative spawn ticket can be used by subsequent queued commands. Resolve it after success and before the next step. Positive IDs include world, slot generation and index. Never serialize them as save IDs.
- Batches are synchronous. Do not await, recurse or modify private fields. Submit every writable column once. A retained packed snapshot is safe, a retained batch cannot submit. Script callbacks must return an explicit Error. Engine script errors that do not propagate through the return value are outside this contract.
- The script bridge gathers a full query including IDs, slices batches, stages outputs and scatters only after validation. The 16 MiB scratch check bounds estimated column payload, not total peak memory. Slices, Godot copy-on-write and allocator overhead cost extra. Tune batch_size, scratch_limit, command_limit and event_limit before stepping.
- post(dictionary) queues a value event during a callback. Consume take_events() after each successful tick. Unread events are replaced on the next successful tick. Keep payloads value-only.
- Invalid script output discards that system's staged values. A failed tick discards pending commands and events and faults the world. Prior systems' writes and external effects are not rolled back. Close and recreate the world after a fault. Call close explicitly to release callback references.

## Validation

```bash
GODOT=godot bash test.sh
# Individual checks after importing the project
godot --headless --path demo --script test.gd
godot --headless --path demo -- --smoke
godot --headless --path demo --script benchmark.gd
```

On Windows run ./test-windows.ps1 instead of test.sh. Either runner requires the final success marker as well as a clean error log. tests/core.cpp covers 30,000 seeded structural operations, the numerical controls and the native kernel registry, binding checks and a project-style kernel, without Godot. demo/parity.gd runs both fixtures through the extension using 10,000 movers and 600 explicit steps per fixture. Expect 93,750 and 9fc5bab7. The native forced-FMA control should give 772edead. The test is deliberately independent of wall-clock FPS. The benchmark reports 200 timed steps after 20 warm-ups. It compares script and native movement, per-entity, bulk and native-command churn, grids and transforms.

## Browser build and release checks

Install the matching Godot 4.7.2 export templates and activate Emscripten 4.0.20 in a Linux shell. Run bash web.sh. The script builds a matching editor-host extension, the wasm side library, then exports the Web preset into build/web. Run python3 tests/browser.py with Playwright and Chromium installed. It serves loopback locally in two separate contexts and looks for both checksums, the build ID and the isolation result, failing on uncaught page errors. CI runs these steps on every push.

Publish the complete web output over HTTPS with application/wasm. Use the Compatibility renderer, extension support on, threads off. Test a physical iPhone and Android device, both directly and embedded. Collect the browser console, template name, actual isolation status, cold/warm starts, background resume, rotation and sustained frame timings. The printed hash identifies the extension binary, not the entire export. The template label is the intended preset. Verify the installed template independently.

### Phone testing via GitHub Pages

Every push to main that passes CI publishes the web export to GitHub Pages at https://thorstif.github.io/godot-ecs-gdextension/. Enable it once under Settings > Pages > Source: GitHub Actions. Open the URL on each phone. The demo runs both numerical fixtures on start and shows the result on the bottom line, and Run tests repeats them. A pass reads PASS  93,750  /  9fc5bab7, followed by the build ID and coi=false. Record the device, OS, browser version, that line, cold and warm start, resume from background and rotation. GitHub Pages cannot send COOP/COEP headers, so it only covers the ordinary HTTPS case. The isolated case needs a host that can set headers.

## Scope and release status

The current build passed all 166 Godot checks on Windows x64 (MSVC), and CI runs the full suite on Linux x86-64 and both numerical fixtures in desktop Chromium with isolation enabled and disabled. On a physical iPhone over ordinary HTTPS (GitHub Pages), the earlier Flecs web build ran in Safari and Brave at 60 fps with about 600 us per step at 50k entities; the dense-only web build has not been rechecked on a phone. Android has not been tested, for lack of a device. macOS, isolated HTTPS on phones and hosted embeds also still need verification. The code does not include a debug inspector, general runtime struct schemas, native C++ component registration (kernels bind to script-defined values), physics, networking, parallel scheduling or a static engine fallback. The system scheduler and command log run in GDScript. Native hot loops do not allocate per entity. Keep high-churn operations in bulk where possible.

See VALIDATION.txt for recorded local results.

## License

Sim ECS is released under the [MIT License](LICENSE). A copy ships inside the addon as addons/sim_ecs/LICENSE.txt, so it travels with copied or exported builds. The included Godot header (gdextension_interface.h) carries Godot's own MIT license.
