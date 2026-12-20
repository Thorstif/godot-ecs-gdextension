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
		print("%s churn 1024 of 10k, %s: p50 %.0f us  p95 %.0f us" % [churn_world.backend(), "bulk" if bulk else "per-entity", samples[29], samples[56]])
		churn_world.close()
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
		print("%s %s 10k Vector2, step only: p50 %.0f us  p95 %.0f us  callbacks %d" % [w.backend(), "script" if scripted else "native",samples[99],samples[189],w.callbacks])
		w.close()
	if not benchmark_churn():
		quit(1)
		return
	quit()
