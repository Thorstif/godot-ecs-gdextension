# Project kernels: build and ship a game's own native systems

A game can keep its native kernels in its own repository and build Sim ECS with
them, without changing the bridge or the GDScript facade. This folder is a
complete, minimal example:

| File | What it is |
|---|---|
| `seek.cpp` | A typed kernel and its registration (`example_seek_vec2`) |
| [demo/project_kernel/seek.gd](../../demo/project_kernel/seek.gd) | The GDScript binding, a reference implementation and a parity check |
| [demo/project_kernel_test.gd](../../demo/project_kernel_test.gd) | The parity test the test scripts run |

## Recipe

1. **Keep the kernels in the game**, for example in `native/` next to
   `project.godot` (outside `res://`, or add a `.gdignore`). Each `.cpp` file
   includes `native.hpp` and registers kernels with `sim::Registrar`, as
   `seek.cpp` does. See [systems/README.md](../../systems/README.md) for the
   kernel API and its limits (8 terms, 64 parameters, 4 grids).
2. **Pin Sim ECS.** Clone it next to the game and check out the commit you
   test against, with no local changes:

   ```bash
   git clone https://github.com/Thorstif/godot-ecs-gdextension sim_ecs
   git -C sim_ecs checkout <commit>
   ```

3. **Build every target from the same inputs**, passing the kernel folder:

   ```powershell
   ./sim_ecs/build-windows.ps1 -Systems ..\game\native         # Windows, MSVC
   ```

   ```bash
   SIM_ECS_SYSTEMS=$PWD/game/native bash sim_ecs/build.sh linux # Linux
   SIM_ECS_SYSTEMS=$PWD/game/native bash sim_ecs/web.sh         # Web (Emscripten 4.0.20)
   ```

   Staging works too: copy the game's `.cpp` files into `sim_ecs/systems/`
   and build without the option.

4. **Check the manifests.** Each build writes
   `demo/addons/sim_ecs/bin/manifest-<target>.json`: the Sim ECS commit (with
   `-dirty` for local changes), the game kernel folder's commit and a digest
   of its sources, the compiler, single precision, the target, the binary's
   SHA-256 and the kernel names it registered. All targets should show the same
   extension commit and kernel digest. A registration that fails (a duplicate
   name, too many parameters and so on) stops the build and names the kernel.
5. **Test.** `./test-windows.ps1 -Systems ..\game\native` or
   `SIM_ECS_SYSTEMS=... bash test.sh` also runs `kernels_check.gd`, which
   imports the demo and compares `EcsWorld.native_systems()` with the
   manifest. Add your own parity tests next to `project_kernel_test.gd`.
6. **Vendor** `demo/addons/sim_ecs/` into the game as `addons/sim_ecs/`,
   with all three binaries and their manifests from the same commit.

CI does all of this with this example: see `.github/workflows/build.yml`,
including a browser run that fails unless the exported web build reports
`project kernel ok`.

A kernel that proves useful across games can move into `src/builtin_systems.cpp`
once its inputs and semantics are settled.
