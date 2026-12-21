## Binding, reference implementation and parity check for the example project
## kernel in examples/project_kernel/seek.cpp. Copy it next to your own kernel
## and adapt the names.
extends RefCounted

const KERNEL := "example_seek_vec2"

## Whether this library was built with the kernel.
static func available(world: EcsWorld) -> bool:
	return KERNEL in world.native_systems()

## Steers velocity toward goal by gain per second for rows with all three columns.
static func add(world: EcsWorld, label: StringName, velocity: StringName, position: StringName, goal: StringName,
		gain: float, required: Array = [], excluded: Array = [], after: Array = []) -> Error:
	return world.add_native_system(label, KERNEL, [velocity, position, goal], required, excluded, after,
		PackedFloat32Array([gain]))

## The same arithmetic in GDScript. GDScript computes in double precision and
## the kernel in single, so results agree to float32 rounding, not bit for bit.
static func expected(v: Vector2, p: Vector2, goal: Vector2, gain: float, dt: float) -> Vector2:
	var k := gain * dt
	return v + (goal - p) * k

## "ok" when the kernel matches the reference over a few steps, "none" when the
## library lacks it, otherwise a description of the first mismatch.
static func parity() -> String:
	var world := EcsWorld.new()
	if not available(world):
		world.close()
		return "none"
	world.define_value(&"v", EcsWorld.VEC2_F32)
	world.define_value(&"p", EcsWorld.VEC2_F32)
	world.define_value(&"goal", EcsWorld.VEC2_F32)
	if add(world, &"seek", &"v", &"p", &"goal", 1.5) != OK or world.freeze() != OK:
		var reason := world.last_error()
		world.close()
		return "binding failed: " + reason
	var want: Array[Vector2] = []
	var points := [Vector2(1, 2), Vector2(-3.5, 0.25), Vector2(100, -40), Vector2.ZERO]
	for i in points.size():
		world.spawn({&"v": Vector2(0.5, -0.5) * i, &"p": points[i], &"goal": Vector2(10, 10)})
		want.append(Vector2(0.5, -0.5) * i)
	for s in 4:
		var dt := 1.0 / 60.0 * (s + 1)
		if world.step(dt) != OK:
			world.close()
			return "step failed"
		for i in points.size():
			want[i] = expected(want[i], points[i], Vector2(10, 10), 1.5, dt)
	var got: PackedVector2Array = world.column(&"v")
	world.close()
	for i in got.size():
		if not got[i].is_equal_approx(want[i]) and got[i].distance_to(want[i]) > 1e-4 * maxf(1.0, want[i].length()):
			return "row %d: kernel %s, reference %s" % [i, got[i], want[i]]
	return "ok"
