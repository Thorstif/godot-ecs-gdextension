// A minimal project kernel: copy this folder into your game (for example as
// native/) and build Sim ECS with it, as examples/project_kernel/README.md
// describes. The GDScript binding, a reference implementation and a parity
// test are in demo/project_kernel/.
#include "native.hpp"

namespace {
using namespace sim;

// Terms: velocity (written), position, goal (read). Params: [gain].
// Steers each entity toward its goal: v += (goal - p) * gain * dt.
// One subtraction, two multiplications and one addition per axis, with no
// contraction into FMA (the build flags forbid it), so the GDScript reference
// can reproduce it.
const Registrar seek{"example_seek_vec2",
    [](Rows<Write<Vec2>, Read<Vec2>, Read<Vec2>> rows, float dt, Params p) {
        auto v = rows.col<0>();
        auto pos = rows.col<1>();
        auto goal = rows.col<2>();
        const float k = p[0] * dt;
        for (size_t i = 0; i < rows.size(); ++i) {
            v[i].x = v[i].x + (goal[i].x - pos[i].x) * k;
            v[i].y = v[i].y + (goal[i].y - pos[i].y) * k;
        }
    }, 1};
}
