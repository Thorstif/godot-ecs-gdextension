extends SceneTree
const World = preload("res://addons/sim_ecs/ecs_world.gd")

func move(b, dt):
	var p: PackedVector2Array = b.column("p")
	var v: PackedVector2Array = b.column("v")
	for i in p.size():
		p[i] += v[i]*dt
	return b.submit("p",p)

var churn_world
var churn_left := 0
var churn_bulk := false

# Replaces up to churn_left entities per step through deferred commands.
func churn(b, _dt):
	var ids: PackedInt64Array = b.ids()
	var n := mini(churn_left, ids.size())
	churn_left -= n
	if n == 0:
		return OK
	if churn_bulk:
		var p := PackedVector2Array()
		p.resize(n)
		var v := PackedVector2Array()
		v.resize(n)
		v.fill(Vector2.RIGHT)
		if churn_world.destroy_many(ids.slice(0, n)) != OK or churn_world.spawn_many({"p": p, "v": v}).size() != n:
			return FAILED
	else:
		for i in n:
			if churn_world.destroy(ids[i]) != OK or churn_world.spawn({"p": Vector2.ZERO, "v": Vector2.RIGHT}) >= 0:
				return FAILED
	return OK

func benchmark_churn() -> bool:
	for bulk in [false, true]:
		churn_bulk = bulk
		churn_world = World.new()
		churn_world.define_value("p",World.VEC2_F32)
		churn_world.define_value("v",World.VEC2_F32)
		churn_world.add_batch_system("churn",[],[],churn,["p","v"])
		churn_world.freeze()
		churn_world.populate(["p","v"],10240)
		var samples := PackedFloat64Array()
		for i in 70:
			churn_left = 1024
			var t := Time.get_ticks_usec()
			var ok: int = churn_world.step(1.0/64)
			var elapsed := Time.get_ticks_usec()-t
			if ok != OK or churn_left != 0 or churn_world.count() != 10240:
				printerr(churn_world.last_error())
				return false
			if i >= 10:
				samples.append(elapsed)
		samples.sort()
		print("churn 1024 of 10k, %s: p50 %.0f us  p95 %.0f us" % ["bulk" if bulk else "per-entity", samples[29], samples[56]])
		churn_world.close()
	return true

# The same churn from native kernels: 1024 ships fire every step and shots
# expire after 9 steps, so 1024 entities spawn and 1024 die per step at 10240.
func benchmark_native_churn() -> bool:
	var w := World.new()
	w.define_value("p", World.VEC2_F32)
	w.define_value("v", World.VEC2_F32)
	w.define_value("cooldown", World.F32)
	w.define_value("life", World.F32)
	w.define_value("ship", World.TAG)
	w.define_value("shot", World.TAG)
	w.define_prefab("shot", {"p": null, "v": null, "life": 9.0 / 64, "shot": null})
	w.add_movement("move", "p", "v", ["shot"])
	w.add_expire("expire", "life", ["shot"], [], ["move"])
	w.add_fire("fire", "cooldown", "p", "v", "shot", 1.0 / 64, 100.0, ["ship"], [], ["expire"])
	w.freeze()
	var v := PackedVector2Array()
	v.resize(1024)
	v.fill(Vector2(1, 0))
	w.spawn_many({"v": v}, ["p", "cooldown", "ship"])
	var samples := PackedFloat64Array()
	for i in 70:
		var t := Time.get_ticks_usec()
		var ok: int = w.step(1.0 / 64)
		var elapsed := Time.get_ticks_usec() - t
		if ok != OK or (i >= 10 and w.count() != 10240):
			printerr(w.last_error(), " ", w.count())
			return false
		if i >= 10:
			samples.append(elapsed)
	samples.sort()
	print("churn 1024 of 10k, native commands: p50 %.0f us  p95 %.0f us" % [samples[29], samples[56]])
	w.close()
	return true

# Uniform 2D swarm at a density of about 8 neighbours per query radius.
func benchmark_grid() -> bool:
	var rng := RandomNumberGenerator.new()
	rng.seed = 5
	for n in [10000, 50000]:
		var side := sqrt(n * PI * 4.0 / 8.0) # Radius 2: pi * r^2 * density = 8.
		for push in [false, true]:
			var w = World.new()
			w.define_value("p",World.VEC2_F32)
			w.define_value("v",World.VEC2_F32)
			w.add_grid("grid","p",2.0)
			if push:
				w.add_native_system("push","separate_vec2",["v","p"],[],[],[],PackedFloat32Array([2.0,0.1]),["grid"])
			w.freeze()
			w.populate(["p","v"],n)
			var p := PackedVector2Array()
			p.resize(n)
			for i in n:
				p[i] = Vector2(rng.randf()*side, rng.randf()*side)
			w.set_column("p",p)
			var samples := PackedFloat64Array()
			for i in 120:
				var t := Time.get_ticks_usec()
				if w.step(1.0/64) != OK:
					printerr(w.last_error())
					return false
				if i >= 20:
					samples.append(Time.get_ticks_usec()-t)
			samples.sort()
			var hits := 0
			for i in 100:
				hits += w.nearby("grid", p[i], 2.0).size() - 1
			print("grid %dk, %s: p50 %.0f us  p95 %.0f us  neighbours %.1f" % [n/1000, "rebuild + separate" if push else "rebuild", samples[49], samples[94], hits/100.0])
			w.close()
	return true

# Oriented, interpolated 2D transforms for 50k entities, whole buffer versus a
# view holding about a quarter of them.
func benchmark_transforms() -> bool:
	var w = World.new()
	w.define_value("p",World.VEC2_F32)
	w.define_value("last",World.VEC2_F32)
	w.define_value("v",World.VEC2_F32)
	w.freeze()
	w.populate(["p","last","v"],50000)
	var rng := RandomNumberGenerator.new()
	rng.seed = 9
	var p := PackedVector2Array()
	p.resize(50000)
	for i in 50000:
		p[i] = Vector2(rng.randf()*1000, rng.randf()*1000)
	w.set_column("p",p)
	w.set_column("last",p)
	w.set_column("v",PackedVector2Array(p))
	for culled in [false, true]:
		var options := {"previous": "last", "facing": "v", "alpha": 0.5}
		if culled:
			options["cull"] = Rect2(250, 250, 500, 500)
		var samples := PackedFloat64Array()
		var size := 0
		for i in 60:
			var t := Time.get_ticks_usec()
			size = w.transforms("p",[],[],options).size()
			if i >= 10:
				samples.append(Time.get_ticks_usec()-t)
		samples.sort()
		print("transforms 50k, %s: p50 %.0f us  p95 %.0f us  rows %d" % ["culled to view" if culled else "all", samples[24], samples[47], size/8])
	w.close()
	return true

static func percentiles(samples: PackedFloat64Array) -> String:
	samples.sort()
	var n := samples.size()
	return "p50 %.0f us  p95 %.0f us  max %.0f us" % [samples[n / 2], samples[n * 95 / 100], samples[n - 1]]

# Script queries with and without a limit (E2): 10k entities, radius 8 holds
# about 128 eligible entries, so a limit of 8 keeps 1 in 16. 1000 queries per sample.
func benchmark_queries() -> bool:
	var rng := RandomNumberGenerator.new()
	rng.seed = 3
	var w = World.new()
	w.define_value("p", World.VEC2_F32)
	w.add_grid("grid", "p", 4.0)
	w.freeze()
	w.populate(["p"], 10000)
	var side := sqrt(10000 * PI * 64.0 / 128.0)
	var p := PackedVector2Array()
	p.resize(10000)
	for i in 10000:
		p[i] = Vector2(rng.randf() * side, rng.randf() * side)
	w.set_column("p", p)
	w.update_grid("grid")
	for limit in [0, 8, 1]:
		var samples := PackedFloat64Array()
		var found := 0
		for s in 40:
			var t := Time.get_ticks_usec()
			for i in 1000:
				found += w.nearby("grid", p[i], 8.0, {"limit": limit} if limit else {}).size()
			samples.append(Time.get_ticks_usec() - t)
		print("query 1000 x r8 of 10k, limit %d: %s  returned %.1f" % [limit, percentiles(samples), found / 40000.0])
	w.close()
	return true

# The same world stepped with profiling off, counting and timing (E1).
func benchmark_profiling() -> bool:
	var rng := RandomNumberGenerator.new()
	rng.seed = 4
	for mode in [World.PROFILE_OFF, World.PROFILE_COUNTERS, World.PROFILE_TIMED]:
		var w = World.new()
		w.define_value("p", World.VEC2_F32)
		w.define_value("v", World.VEC2_F32)
		w.add_grid("grid", "p", 2.0)
		w.add_native_system("push", "separate_vec2", ["v", "p"], [], [], [], PackedFloat32Array([2.0, 0.1]), ["grid"])
		w.add_batch_system("move", ["v"], ["p"], move, [], [], ["push"])
		w.freeze()
		w.set_profiling(mode)
		w.populate(["p", "v"], 10000)
		var side := sqrt(10000 * PI * 4.0 / 8.0)
		var p := PackedVector2Array()
		p.resize(10000)
		for i in 10000:
			p[i] = Vector2(rng.randf() * side, rng.randf() * side)
		w.set_column("p", p)
		var samples := PackedFloat64Array()
		for i in 120:
			var t := Time.get_ticks_usec()
			if w.step(1.0 / 64) != OK:
				printerr(w.last_error())
				return false
			if i >= 20:
				samples.append(Time.get_ticks_usec() - t)
		print("profiling %s, grid + separate + script 10k: %s" % [["off", "counters", "timed"][mode], percentiles(samples)])
		w.close()
	return true

var heavy_rows := 0

# Stands in for an expensive decision rule: a few hundred operations per row.
func heavy(b, _dt):
	var v: PackedVector2Array = b.column("v")
	for i in v.size():
		var a := v[i]
		for k in 20:
			a = a.rotated(0.01)
		v[i] = a
	heavy_rows += v.size()
	return b.submit("v", v)

# One heavy rule every step, every 6th step, or in 6 cohorts with phases 0-5 (E6).
func benchmark_schedule() -> bool:
	for plan in ["every step", "period 6", "6 cohorts"]:
		var w = World.new()
		w.define_value("p", World.VEC2_F32)
		w.define_value("v", World.VEC2_F32)
		var tags := []
		for c in 6:
			tags.append(StringName("c%d" % c))
			w.define_value(tags[c], World.TAG)
		if plan == "6 cohorts":
			for c in 6:
				w.add_batch_system(StringName("heavy%d" % c), [], ["v"], heavy, [tags[c]])
				w.schedule(StringName("heavy%d" % c), 6, c)
		else:
			w.add_batch_system("heavy", [], ["v"], heavy)
			if plan == "period 6":
				w.schedule("heavy", 6, 0)
		w.add_movement("move", "p", "v")
		w.freeze()
		for c in 6:
			w.populate(["p", "v", tags[c]], 500)
		heavy_rows = 0
		var samples := PackedFloat64Array()
		for i in 132:
			var t := Time.get_ticks_usec()
			if w.step(1.0 / 64) != OK:
				printerr(w.last_error())
				return false
			if i >= 12:
				samples.append(Time.get_ticks_usec() - t)
		print("heavy rule 3000 rows, %s: %s  rows per step %.0f" % [plan, percentiles(samples), heavy_rows / 132.0])
		w.close()
	return true

# Reading another entity's position by token (E7): the native gather kernel with
# random or clustered references, against a script snapshot plus an id map.
func benchmark_gather() -> bool:
	var rng := RandomNumberGenerator.new()
	rng.seed = 6
	for layout in ["random", "clustered"]:
		var w = World.new()
		w.define_value("p", World.VEC2_F32)
		w.define_value("target", World.I64)
		w.define_value("aim", World.VEC2_F32)
		w.define_value("ok", World.I32)
		w.add_gather("aim", "target", "p", "aim", "ok")
		w.freeze()
		w.populate(["p"], 10000)
		var ids: PackedInt64Array = w.entities(["p"])
		var refs := PackedInt64Array()
		refs.resize(10000)
		for i in 10000:
			refs[i] = ids[rng.randi() % 10000] if layout == "random" else ids[i]
		w.spawn_many({"target": refs}, ["aim", "ok"])
		var samples := PackedFloat64Array()
		for i in 60:
			var t := Time.get_ticks_usec()
			w.step(1.0 / 64)
			if i >= 10:
				samples.append(Time.get_ticks_usec() - t)
		print("gather 10k, native %s: %s" % [layout, percentiles(samples)])
		if layout == "random":
			samples.clear()
			for i in 20:
				var t := Time.get_ticks_usec()
				var snapshot: PackedVector2Array = w.column("p")
				var tokens: PackedInt64Array = w.entities(["p"])
				var index := {}
				for k in tokens.size():
					index[tokens[k]] = k
				var out := PackedVector2Array()
				out.resize(refs.size())
				for k in refs.size():
					out[k] = snapshot[index[refs[k]]]
				samples.append(Time.get_ticks_usec() - t)
			print("gather 10k, script snapshot + id map: %s" % percentiles(samples))
			samples.clear()
			for i in 20:
				var t := Time.get_ticks_usec()
				w.gather(refs, "p")
				samples.append(Time.get_ticks_usec() - t)
			print("gather 10k, EcsWorld.gather: %s" % percentiles(samples))
		w.close()
	return true

func _init():
	for scripted in [false,true]:
		var w = World.new()
		w.define_value("p",World.VEC2_F32)
		w.define_value("v",World.VEC2_F32)
		if scripted:
			w.add_batch_system("move",["v"],["p"],move)
		else:
			w.add_movement("move","p","v")
		w.freeze()
		w.populate(["p","v"],10000)
		var v := PackedVector2Array()
		v.resize(10000)
		v.fill(Vector2.RIGHT)
		w.set_column("v",v)
		var samples := PackedFloat64Array()
		for i in 220:
			var t := Time.get_ticks_usec()
			var ok: int = w.step(1.0/64)
			var elapsed := Time.get_ticks_usec()-t
			if ok!=OK:
				printerr(w.last_error())
				quit(1)
				return
			if i>=20:
				samples.append(elapsed)
		samples.sort()
		if w.column("p").count(Vector2(220.0/64,0)) != 10000:
			quit(1)
			return
		print("%s 10k Vector2, step only: p50 %.0f us  p95 %.0f us  callbacks %d" % ["script" if scripted else "native",samples[99],samples[189],w.callbacks])
		w.close()
	if not benchmark_churn():
		quit(1)
		return
	if not benchmark_native_churn():
		quit(1)
		return
	if not benchmark_grid():
		quit(1)
		return
	if not benchmark_transforms():
		quit(1)
		return
	for bench in [benchmark_queries, benchmark_profiling, benchmark_schedule, benchmark_gather]:
		if not bench.call():
			quit(1)
			return
	quit()
