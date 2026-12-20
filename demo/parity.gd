extends RefCounted
const World = preload("res://addons/sim_ecs/ecs_world.gd")

static func run() -> String:
	for exact in [true, false]:
		var w := World.new()
		var failure := _check(w, exact)
		w.close()
		if failure:
			return failure
	return "PASS  93,750  /  9fc5bab7"

# Returns an error message, or an empty string when this pass matches.
static func _check(w: World, exact: bool) -> String:
	w.define_value(&"x", World.F32)
	w.define_value(&"v", World.F32)
	w.add_movement(&"advance", &"x", &"v")
	w.freeze()
	if w.populate(["x","v"], 10000) != OK:
		return w.last_error()
	var velocity := PackedFloat32Array()
	velocity.resize(10000)
	velocity.fill(1.0 if exact else 1.1)
	if w.set_column(&"v",velocity) != OK:
		return w.last_error()
	var trace := 2166136261
	var x: PackedFloat32Array
	for tick in 600:
		if w.step(1.0 / 64.0 if exact else 1.0 / 60.0) != OK:
			return w.last_error()
		if exact and tick != 599:
			continue
		x = w.column(&"x")
		if x.size() != 10000 or x.count(x[0]) != 10000:
			return "Row mismatch at tick %d" % (tick+1)
		var bits := x.slice(0, 1).to_byte_array().decode_u32(0)
		if not exact and tick == 4 and bits != 0x3dbbbbbc:
			return "Tick 5 drift: %08x" % bits
		trace = ((trace ^ bits) * 16777619) & 0xffffffff
	if exact and x[0] * x.size() != 93750.0:
		return "Exact checksum mismatch"
	if not exact and trace != 0x9fc5bab7:
		return "Trace mismatch: %08x" % trace
	return ""
