extends SceneTree
const World = preload("res://addons/sim_ecs/ecs_world.gd")

func move(b, dt):
	var p: PackedVector2Array = b.column("p")
	var v: PackedVector2Array = b.column("v")
	for i in p.size():
		p[i] += v[i]*dt
	return b.submit("p",p)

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
	quit()
