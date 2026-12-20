# Sim ECS | Godot 4.7.2

A working C++17 GDExtension with a typed GDScript facade, an engine-independent storage API, two MultiMesh examples and repeatable numerical tests. This is a first implementation of the Revision 4 proposal. It targets the standard **single-precision** Godot 4.7.2 editor. Custom double-precision engines are unsupported.

## Run the example

1. Build the library for your host first: `bash build.sh linux`, `./build-windows.ps1` on Windows (see below) or `bash build.sh macos`. The build scripts seed the hidden demo/.godot/extension_list.cfg file. Close the editor before changing binaries.
2. Import **demo/project.godot** through the Godot project manager. Let the initial scan finish before running. Press F5.
3. Use View 3D, Count +, Pause and Run tests. Both views simulate the same three groups with an origin-centered unit spring. Count cycles through 1k, 10k and 50k. The upper timing covers the world step only. The bottom result checks simulation, not rendering.

On a clean scan in this Linux environment, Godot 4.7.2 aborted on exit when the native class and scripts were first discovered together. Seeding .godot/extension_list.cfg loads the extension before scanning. All build scripts seed it. If you delete .godot, run python3 prepare.py demo (python prepare.py demo on Windows) before launching. Close Godot before seeding the list.

To use the addon elsewhere copy the entire demo/addons/sim_ecs folder into your project's addons folder. With the editor closed, run python3 prepare.py /path/to/your/project before the first import. Existing extension entries are retained. Do not rename it without updating the preload and manifest paths. Regenerate build.txt after switching targets.

## Build from source

Either Linux backend needs no downloads beyond a C++17 toolchain and Python 3 for the build ID. The archive includes the Godot 4.7.2 C header generated via godot --headless --dump-gdextension-interface. It retains the Godot MIT license. No SCons or godot-cpp installation is required.

| Target | From the extracted root | Verification here |
|---|---|---|
| Linux x86-64 | bash build.sh linux | Built and tested with GCC 14.2 |
| Windows x64 | ./build-windows.ps1 from any PowerShell | Built and tested with MSVC 14.51 (VS 18), Windows 11 |
| macOS host arch | bash build.sh macos | Build recipe only, signing left to distributor |
| Web from Linux | bash web.sh flecs | Passed desktop Chromium 151, both isolation modes |

**Flecs 4.2.0** is bundled under third_party and is the default. Run bash test.sh dense for the optional dense backend. It compiles the C distribution directly into the extension. Include its upstream license when redistributing binaries.

```bash
bash test.sh flecs
```

The Flecs backend creates a private world, registers numeric fields and tags, caches one token query and filters matching tables by signature. It does not route through the Flecs pipeline. The included dense backend uses one table per signature and swap removal. Both implement World in src/world.hpp and use the same bridge. Do not compare their row orders or persist tokens across runs.

### Windows

Install Visual Studio 2019, 2022 or 18 (or the Build Tools) with the **Desktop development with C++** workload. No Developer PowerShell is needed: if cl.exe is not on PATH, the script finds the newest installation with vswhere and imports its x64 environment. Close the Godot editor first, since it locks the DLL.

```powershell
./build-windows.ps1 -Backend flecs
./test-windows.ps1 -Backend flecs -Godot "C:\path\to\Godot_v4.7.2-stable_win64.exe"
```

test-windows.ps1 is the Windows equivalent of test.sh. It builds the DLL, compiles and runs tests/core.cpp with the same flags, then runs the import, test.gd, the demo smoke run and the benchmark, failing on any Godot error line. It uses -Godot, else $env:GODOT, else godot.exe on PATH. The Windows GUI build of Godot detaches from the console, so run it by hand with the _console.exe build, or rely on the script, which redirects its output. MSVC uses /fp:strict, which disables FMA contraction like -ffp-contract=off, and /Brepro, so build.txt only changes when the code does. The MinGW cross-compile in CI (bash build.sh windows) is a compile check only.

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

Check Error results during setup too. For mass creation, use populate(["p","v"], 10000) then set_column with a complete matching packed array. See demo/main.gd. A native step calls the bridge once per registered native system. The two supplied kernels are add_movement and add_orbit, both for matching F32, VEC2_F32 or VEC3_F32 columns. Orbit updates velocity and then position. To add another kernel, implement it using World::visit, add its opcode and validated argument handling to src/extension.cpp and expose it in ecs_world.gd. Rebuild the library. The low-level SimStorage.op method is private implementation detail.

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
- spawn, add, remove, write and destroy apply immediately outside step. During callbacks they queue until the end of the tick. A negative spawn ticket can be used by subsequent queued commands. Resolve it after success and before the next step. Positive IDs include world, slot generation and index. Never serialize them as save IDs.
- Batches are synchronous. Do not await, recurse or modify private fields. Submit every writable column once. A retained packed snapshot is safe, a retained batch cannot submit. Script callbacks must return an explicit Error. Engine script errors that do not propagate through the return value are outside this contract.
- The script bridge gathers a full query including IDs, slices batches, stages outputs and scatters only after validation. The 16 MiB scratch check bounds estimated column payload, not total peak memory. Slices, Godot copy-on-write and allocator overhead cost extra. Tune batch_size, scratch_limit, command_limit and event_limit before stepping.
- post(dictionary) queues a value event during a callback. Consume take_events() after each successful tick. Unread events are replaced on the next successful tick. Keep payloads value-only.
- Invalid script output discards that system's staged values. A failed tick discards pending commands and events and faults the world. Prior systems' writes and external effects are not rolled back. Close and recreate the world after a fault. Call close explicitly to release callback references.

## Validation

```bash
GODOT=godot bash test.sh flecs
# Individual checks after importing the project
godot --headless --path demo --script test.gd
godot --headless --path demo -- --smoke
godot --headless --path demo --script benchmark.gd
```

On Windows run ./test-windows.ps1 -Backend flecs (or dense) instead of test.sh. Either runner requires the final success marker as well as a clean error log. tests/core.cpp covers 30,000 seeded structural operations and the numerical controls. demo/parity.gd runs both fixtures through the extension using 10,000 movers and 600 explicit steps per fixture. Expect 93,750 and 9fc5bab7. The native forced-FMA control should give 772edead. The test is deliberately independent of wall-clock FPS. The benchmark reports 200 timed steps after 20 warm-ups. It compares script and native paths only. It does not qualify the raw Flecs performance gate.

## Browser build and release checks

Install the matching Godot 4.7.2 export templates and activate Emscripten 4.0.20 in a Linux shell. Run bash web.sh dense or bash web.sh flecs. The script builds a matching editor-host extension, the wasm side library, then exports the Web preset into build/web. Use a clean output folder between variants. Run python3 tests/browser.py with Playwright and Chromium installed. It serves loopback locally in two separate contexts and looks for both checksums and the isolation result. The workflow under .github/workflows automates these steps when placed at a repository root. It has not run in this environment.

Publish the complete web output over HTTPS with application/wasm. Use the Compatibility renderer, extension support on, threads off. Test a physical iPhone and Android device, both directly and embedded. Collect the browser console, template name, actual isolation status, cold/warm starts, background resume, rotation and sustained frame timings. The printed hash identifies the extension binary, not the entire export. The template label is the intended preset. Verify the installed template independently.

## Scope and release status

Both backends passed 58 checks each on Linux x86-64 and on Windows x64 (MSVC). The Flecs web release passed both numerical fixtures on loopback in desktop Chromium with isolation enabled and disabled. Physical phones, macOS and hosted embeds still need verification. The code does not include a read-only Explorer endpoint, general runtime struct schemas, a native package registry, spatial culling, interpolation, physics, networking, parallel scheduling or a static engine fallback. The system scheduler and command log run in GDScript. Native hot loops do not allocate per entity. Keep high-churn operations in bulk where possible.

See VALIDATION.txt for recorded local results. The included header carries its own license. External dependencies retain their upstream licenses.
