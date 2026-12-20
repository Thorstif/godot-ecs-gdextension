# Project kernels

Every `.cpp` file in this folder is compiled into the Sim ECS library together with `src/`. Put your game's native systems here, then rebuild (`./build-windows.ps1`, `bash build.sh linux`, `bash web.sh flecs`). The bridge and the GDScript facade do not change.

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
- No Godot calls, no allocation per row and no retained pointers. Structural changes (spawn, destroy, add, remove) are not available in kernels.
- Kernel names are global to the library and at most 127 UTF-8 bytes. If two kernels share a name (including one rejected for another reason), every definition with that name is disabled, since which one registers first depends on link order. The extension prints an error naming the kernel when it loads, and add_native_system reports it. `EcsWorld.native_systems()` lists the kernels that are available.
- Keep the arithmetic simple and explicit if results must match across platforms. Builds use `-ffp-contract=off` or `/fp:strict`. Avoid `std::fma`, `-ffast-math` and transcendental functions in kernels that feed parity checks.
- In a template kernel, write `rows.template col<0>()`. See `src/builtin_systems.cpp`.
