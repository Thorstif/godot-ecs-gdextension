extends SceneTree
const World = preload("res://addons/sim_ecs/ecs_world.gd")
const Parity = preload("res://parity.gd")
var checks := 0
var failed := 0
var w
var retained
var saved
var ticket: int
var calls := 0
var fail_last := false
var reached := false
var tamper_mode := 0
var tamper_calls := 0
var bulk_mode := 0
var bulk_out: PackedInt64Array
var bulk_old: PackedInt64Array

func check(value: bool, message: String) -> void:
	checks += 1
	if not value:
		printerr("FAIL ", message)
		failed += 1

func _init():
	test_all()
	# The external runner also requires this marker to catch script exceptions.
	print("RESULT %d checks, %d failures" % [checks, failed])
	quit(1 if failed else 0)

func stage(b, _dt):
	calls += 1
	var x: PackedFloat32Array = b.column(&"x")
	for i in x.size():
		x[i] += 1.0
	if calls == 1:
		saved = x
		retained = b
		ticket = w.spawn({"x":5.0})
		w.add(ticket,&"selected")
		w.post({"row":b.ids()[0]})
	if fail_last and calls == 3:
		x.clear()
	return b.submit(&"x",x)

func observe(b,_delta):
	reached = true
	return OK if b.column(&"x")[0] == 1.0 else FAILED

func test_all():
	w = World.new()
	var parity := Parity.run()
	print(parity)
	check(parity.begins_with("PASS"),"parity")
	for k in [World.I32, World.I64, World.F32, World.VEC2_F32, World.VEC3_F32]:
		check(w.define_value(str(k), k) == OK,"define")
	check(w.define_value("marker", World.TAG) == OK, "tag")
	check(w.define_value("marker", World.F32) != OK,"conflict")
	w.freeze()
	var a: int = w.spawn({"1":-3,"2":1<<45,"3":2.5,"4":Vector2(10,3),"5":Vector3(1,2,3)})
	var b: int = w.spawn({"1":-3,"2":1<<45,"3":2.5,"4":Vector2(10,3),"5":Vector3(1,2,3)})
	check(w.entities().size()==2 and w.column("2")[0] == 1<<45,"ID then value")
	check(w.transforms("4")==PackedFloat32Array([1,0,0,10,0,1,0,3,1,0,0,10,0,1,0,3]),"2D transform")
	check(w.add(a,"marker")==OK and w.count([],["marker"])==1,"migration")
	check(w.transforms("5",["marker"])==PackedFloat32Array([1,0,0,1,0,1,0,2,0,0,1,3]),"3D transform")
	check(w.write(b,"1",12)==OK and w.column("1",[],["marker"])[0]==12 and w.entities([],["marker"])[0]==b,"value then ID")
	check(w.count(["nope"])==0 and w.last_error()=="Unknown component: nope" and w.column("1",[],["gone"])==null and w.last_error()=="Unknown component: gone","unknown query name")
	check(w.remove(a,"2")==OK and w.write(a,"2",1)!=OK,"write absent")
	check(w.destroy(b)==OK and not w.alive(b),"erase")
	var c: int = w.spawn({"3":1.0})
	check(c>0 and c!=b and not w.alive(b),"stale ID")
	var other := World.new()
	other.freeze()
	other.spawn({})
	check(not other.alive(a),"world identity")
	other.close()
	w.close()
	w.close()
	check(not w.alive(a),"idempotent close")
	for n in [0,1,511,512,513,1025,10000,1025]:
		fail_last = n == 1025 and not fail_last
		w = World.new()
		w.define_value("x", World.F32)
		w.define_value("selected", World.TAG)
		w.add_batch_system("observe",["x"],[],observe,[],[],["stage"])
		w.add_batch_system("stage",[],["x"],stage)
		check(w.freeze()==OK,"topological sort")
		calls = 0
		reached = false
		w.populate(["x"],n)
		var status: int = w.step(0.1)
		if fail_last:
			check(status != OK and not reached and calls==3,"failed callback")
			check(w.column("x").count(0.0)==1025 and w.count()==1025 and w.take_events().is_empty(),"discard outputs + commands + events")
		else:
			check(status==OK and calls==ceili(n/512.0),"batch count %d %s"%[n,w.last_error()])
			check(w.column("x",[],["selected"]).count(1.0)==n,"committed")
			if n:
				check(w.alive(w.resolve(ticket)) and w.count(["selected"])==1 and w.take_events().size()==1,"ticket and event")
				check(retained.submit("x",saved)!=OK and saved[0]==1.0,"expiry")
		w.close()
	w=World.new()
	w.add_batch_system("a",[],[],stage,[],[],["b"])
	w.add_batch_system("b",[],[],stage,[],[],["a"])
	check(w.freeze()!=OK,"cycle")
	w.close()
	w=World.new()
	w.define_value("x", World.F32)
	w.add_batch_system("s",[],["x"],stage)
	w.freeze()
	w.populate(["x"],5)
	w.scratch_limit = 1
	check(w.step(0.1)!=OK and w.callbacks==0,"scratch bound")
	w.close()
	w = World.new()
	w.define_value("x", World.F32)
	w.define_value("flag", World.TAG)
	w.add_batch_system("set",[],["x"],invalid_commands)
	w.freeze()
	var target: int = w.spawn({"x":2.0})
	check(w.step(0.1)!=OK and w.alive(target) and w.count(["flag"])==0,"preflight before replay")
	w.close()
	w=World.new()
	w.define_value("x", World.F32)
	w.add_batch_system("reentry",[],["x"],reenter)
	w.freeze()
	w.populate(["x"],2)
	check(w.step(0.1)!=OK and w.column("x")[0]==0,"reject reentrant step")
	w.close()
	w=World.new()
	w.define_value("point",World.VEC3_F32)
	w.define_value("velocity",World.VEC3_F32)
	w.define_value("paused",World.TAG)
	w.add_movement("move","point","velocity",[],["paused"])
	w.freeze()
	w.spawn({"point":Vector3.ZERO,"velocity":Vector3.UP})
	w.spawn({"point":Vector3.ZERO,"velocity":Vector3.UP,"paused":true})
	w.step(0.5)
	check(w.column("point",["paused"])[0]==Vector3.ZERO and w.column("point",[],["paused"])[0]==Vector3.UP*0.5,"native filter")
	check(w.set_column("point",PackedVector2Array())!=OK,"bulk type error")
	w.close()
	test_native_kernels()
	test_batch_isolation()
	test_bulk()
	test_transforms()
	test_grid()
	test_resources()
	test_culling()
	test_commands()
	test_review_fixes()
	test_profiling()
	test_schedule()
	test_roll()
	test_gather()
	test_impacts()

func test_native_kernels():
	w = World.new()
	var kernels: PackedStringArray = w.native_systems()
	check(kernels.has("move_vec2") and kernels.has("orbit_vec3") and kernels.has("damp_f32"),"kernel registry")
	w.define_value("pos", World.VEC2_F32)
	w.define_value("vel", World.VEC2_F32)
	w.define_value("mass", World.F32)
	check(w.add_native_system("bad","missing_kernel",["vel"])!=OK,"unknown kernel")
	check(w.add_native_system("bad","damp_vec2",["vel"])!=OK,"parameter count")
	check(w.add_native_system("bad","damp_vec2",["mass"],[],[],[],PackedFloat32Array([1.0]))!=OK,"kernel kind check")
	check(w.add_native_system("bad","move_vec2",["pos"])!=OK,"kernel arity")
	check(w.add_native_system("bad","move_vec2",["pos","pos"])!=OK,"kernel aliasing")
	# Registered first but ordered after damping.
	check(w.add_native_system("move","move_vec2",["pos","vel"],[],[],["damp"])==OK,"bind movement")
	check(w.add_native_system("damp","damp_vec2",["vel"],[],[],[],PackedFloat32Array([0.5]))==OK,"bind damping")
	check(w.freeze()==OK,"native freeze")
	check(w.add_native_system("late","move_vec2",["pos","vel"])!=OK,"no binding after freeze")
	w.spawn({"pos":Vector2.ZERO,"vel":Vector2(4,-2),"mass":1.0})
	check(w.step(1.0)==OK and w.column("vel")[0]==Vector2(2,-1) and w.column("pos")[0]==Vector2(2,-1),"native order and params")
	w.close()

func invalid_commands(batch,_dt):
	var id = batch.ids()[0]
	w.add(id,"flag")
	w.destroy(id)
	w.write(id,"x",4.0)
	return batch.submit("x",batch.column("x"))

func reenter(batch,_dt):
	w.step(0.5)
	return batch.submit("x",PackedFloat32Array([1,2]))

# Mode 0 clears a submitted array before returning. Mode 1 resizes ids() so two
# batches of two submit one and three rows. Mode 2 spawns from a callback.
func tamper(batch, _dt):
	tamper_calls += 1
	if tamper_mode == 2:
		ticket = w.spawn({"x": 1.0})
		return OK
	var x := PackedFloat32Array([5, 6])
	var y := PackedFloat32Array([7, 8])
	if tamper_mode == 1:
		var ids: PackedInt64Array = batch.ids()
		ids.resize(1 if tamper_calls == 1 else 3)
		x.resize(ids.size())
		y.resize(ids.size())
	if batch.submit("x", x) != OK or batch.submit("y", y) != OK:
		return FAILED
	if tamper_mode == 0:
		y.clear()
	return OK

func tamper_world(mode: int, rows: int) -> Error:
	tamper_mode = mode
	tamper_calls = 0
	w = World.new()
	w.batch_size = 2
	w.define_value("x", World.F32)
	w.define_value("y", World.F32)
	w.add_batch_system("tamper", [], [] if mode == 2 else ["x","y"], tamper)
	w.freeze()
	w.populate(["x","y"], rows)
	return w.step(0.01)

func test_batch_isolation():
	var status := tamper_world(0, 2)
	check(status == OK and w.column("x") == PackedFloat32Array([5,6]) and w.column("y") == PackedFloat32Array([7,8]),"submit copies output")
	w.close()
	status = tamper_world(1, 4)
	check(status != OK and w.column("x").count(0.0) == 4 and w.column("y").count(0.0) == 4,"batch length ignores resized ids")
	w.close()
	check(tamper_world(2, 2) == OK and w.alive(w.resolve(ticket)),"ticket resolves in own world")
	var previous := ticket
	w.close()
	check(tamper_world(2, 2) == OK and w.alive(w.resolve(ticket)) and ticket != previous and w.resolve(previous) == 0,"foreign ticket does not resolve")
	w.close()

func test_bulk():
	w = World.new()
	w.define_value("x", World.F32)
	w.define_value("v", World.VEC2_F32)
	w.define_value("tag", World.TAG)
	w.freeze()
	var ids: PackedInt64Array = w.spawn_many({"x": PackedFloat32Array([1,2,3]), "v": PackedVector2Array([Vector2.ONE,Vector2.ONE,Vector2.ONE])}, ["tag"])
	check(ids.size() == 3 and w.count(["x","v","tag"]) == 3 and w.column("x") == PackedFloat32Array([1,2,3]) and w.alive(ids[2]),"bulk spawn values and tags")
	var plain: PackedInt64Array = w.spawn_many({}, ["x"], 2)
	check(plain.size() == 2 and w.count(["x"],["tag"]) == 2 and w.column("x",[],["tag"]) == PackedFloat32Array([0,0]),"bulk spawn with count")
	check(w.spawn_many({"x": PackedFloat32Array([1]), "v": PackedVector2Array()}).is_empty() and w.last_error().begins_with("Bulk value length") and w.count() == 5,"bulk length mismatch")
	check(w.spawn_many({"x": [1.0]}).is_empty() and w.spawn_many({"tag": PackedFloat32Array([1])}).is_empty() and w.spawn_many({}, ["nope"], 1).is_empty() and w.spawn_many({}).is_empty() and w.count() == 5,"bulk spawn validation")
	check(w.destroy_many(PackedInt64Array([ids[0], plain[1], 0])) != OK and w.last_error().ends_with("index 2") and w.count() == 5,"bulk destroy rejects stale ids")
	check(w.destroy_many(PackedInt64Array([ids[0], plain[1], ids[0]])) == OK and w.count() == 3 and not w.alive(ids[0]),"bulk destroy")
	w.command_limit = 2
	var many: PackedInt64Array = w.spawn_many({}, ["x"], 5)
	check(many.size() == 5 and w.destroy_many(many) == OK and w.count() == 3,"command limit does not cap immediate bulk ops")
	w.close()
	var status := bulk_world(0)
	var tagged: int = w.resolve(bulk_out[1])
	check(status == OK and bulk_out.size() == 2 and bulk_out[0] < 0 and w.alive(w.resolve(bulk_out[0])) and w.alive(tagged) and not w.alive(bulk_old[0]) and w.column("x",[],["tag"]) == PackedFloat32Array([7]) and w.column("x",["tag"]) == PackedFloat32Array([8]),"deferred bulk replace with ticket edit")
	w.close()
	status = bulk_world(1)
	check(status != OK and w.alive(bulk_old[0]) and w.alive(bulk_old[1]) and w.column("x") == PackedFloat32Array([1,2]),"write after bulk destroy fails preflight")
	w.close()
	check(bulk_world(2) == OK and w.count() == 0,"destroy after bulk destroy")
	w.close()
	bulk_out = PackedInt64Array()
	check(bulk_world(3) != OK and bulk_out.size() == 1 and w.count() == 2,"command limit caps bulk ops during a step")
	w.close()

func bulk_world(mode: int) -> Error:
	bulk_mode = mode
	w = World.new()
	w.define_value("x", World.F32)
	w.define_value("tag", World.TAG)
	w.add_batch_system("bulk", [], [], bulk_step, ["x"])
	w.freeze()
	bulk_old = w.spawn_many({"x": PackedFloat32Array([1,2])})
	return w.step(0.1)

func bulk_step(batch, _dt):
	var ids: PackedInt64Array = batch.ids()
	if w.destroy_many(ids) != OK:
		return FAILED
	match bulk_mode:
		0:
			var xs := PackedFloat32Array([7,8])
			bulk_out = w.spawn_many({"x": xs})
			xs.fill(0) # The deferred spawn must keep its own copy.
			w.add(bulk_out[1], "tag")
		1:
			w.write(ids[0], "x", 5.0)
		2:
			w.destroy(ids[0])
		3:
			w.command_limit = 3 # destroy_many already used 2 of these.
			if w.spawn_many({}, ["x"], 2).is_empty() and w.last_error().begins_with("Command limit"):
				bulk_out = PackedInt64Array([1])
	return OK

func test_transforms():
	w = World.new()
	w.define_value("p", World.VEC2_F32)
	w.define_value("q", World.VEC2_F32)
	w.define_value("d", World.VEC2_F32)
	w.define_value("k", World.F32)
	w.add_copy("keep", "q", "p")
	check(w.add_copy("bad", "q", "k") != OK,"copy needs matching columns")
	w.freeze()
	w.spawn({"p": Vector2(2,4), "q": Vector2.ZERO, "d": Vector2(0,3), "k": 2.0})
	check(w.transforms("p",[],[],{"previous":"q","facing":"d","scale":"k","alpha":0.5}) == PackedFloat32Array([0,-2,0,1,2,0,0,2]),"oriented interpolated transform")
	check(w.transforms("p",[],[],{"nope":1}).is_empty() and w.last_error().begins_with("Unknown transform option") and w.transforms("p",[],[],{"previous":"k"}).is_empty() and w.last_error().begins_with("Invalid transform options") and w.transforms("p",[],[],{"previous":"q","alpha":2.0}).is_empty(),"transform option validation")
	check(w.step(0.1) == OK and w.column("q") == PackedVector2Array([Vector2(2,4)]),"copy kernel")
	w.close()

func test_grid():
	w = World.new()
	w.define_value("p", World.VEC2_F32)
	w.define_value("v", World.VEC2_F32)
	w.define_value("team", World.I32)
	w.define_value("q", World.VEC3_F32)
	w.define_value("ghost", World.TAG)
	check(w.add_grid("bad", "team", 1.0) != OK and w.add_grid("bad", "p", 0.0) != OK and w.add_grid("bad", "p", 1.0, [], [], [], "v") != OK,"grid definition validation")
	check(w.add_grid("near", "p", 2.0, [], ["ghost"], [], "team") == OK,"grid")
	check(w.add_grid("space", "q", 2.0) == OK,"3D grid")
	check(w.add_native_system("push", "separate_vec2", ["v", "p"], [], [], [], PackedFloat32Array([2.0, 1.0])) != OK and w.last_error().contains("expects 1 grids"),"grid count checked")
	check(w.add_native_system("push", "separate_vec2", ["v", "p"], [], [], [], PackedFloat32Array([2.0, 1.0]), ["nope"]) != OK and w.last_error().contains("Unknown grid"),"unknown grid")
	# Registered after the grid without naming it in after: the grid binding orders it.
	check(w.add_native_system("push", "separate_vec2", ["v", "p"], [], [], [], PackedFloat32Array([2.0, 1.0]), ["near"]) == OK,"grid kernel")
	w.freeze()
	var a: int = w.spawn({"p": Vector2(0, 0), "v": Vector2.ZERO, "team": 1})
	var b: int = w.spawn({"p": Vector2(1, 0), "v": Vector2.ZERO, "team": 2})
	var c: int = w.spawn({"p": Vector2(0, 3), "v": Vector2.ZERO, "team": 1})
	var hidden: int = w.spawn({"p": Vector2(0.5, 0), "v": Vector2.ZERO, "team": 2, "ghost": true})
	check(w.nearby("near", Vector2.ZERO, 5.0).is_empty() and w.last_error().contains("not built"),"query before build")
	check(w.update_grid("near") == OK,"update grid")
	check(w.nearby("near", Vector2.ZERO, 5.0) == PackedInt64Array([a, b, c]),"nearest first, excluded rows left out")
	check(w.nearby("near", Vector2(0, 2.5), 5.0, {"limit": 1}) == PackedInt64Array([c]),"limit")
	check(w.nearby("near", Vector2.ZERO, 5.0, {"key": 1}) == PackedInt64Array([a, c]) and w.nearby("near", Vector2.ZERO, 5.0, {"other_key": 1}) == PackedInt64Array([b]),"key filters")
	check(w.nearby("near", Vector2.ZERO, 1.0) == PackedInt64Array([a, b]),"radius boundary included")
	check(w.nearby("near", Vector3.ZERO, 5.0).is_empty() and w.nearby("near", Vector2.ZERO, 5.0, {"key": 1, "other_key": 2}).is_empty() and w.nearby("near", Vector2.ZERO, 5.0, {"limit": -1}).is_empty() and w.nearby("near", Vector2.ZERO, 5.0, {"radius": 1}).is_empty() and w.nearby("nope", Vector2.ZERO, 5.0).is_empty(),"query validation")
	w.destroy(c)
	check(w.nearby("near", Vector2.ZERO, 5.0) == PackedInt64Array([a, b]),"destroyed entities dropped from the snapshot")
	check(w.step(1.0) == OK,"grid step")
	var v: PackedVector2Array = w.column("v", [], ["ghost"])
	var ids: PackedInt64Array = w.entities([], ["ghost"])
	var push := {}
	for i in ids.size():
		push[ids[i]] = v[i]
	check(push[a] == Vector2(-0.5, 0) and push[b] == Vector2(0.5, 0) and w.column("v", ["ghost"])[0] == Vector2.ZERO,"separation pushes neighbours apart")
	var d: int = w.spawn({"q": Vector3(1, 2, 3)})
	w.update_grid("space")
	check(w.nearby("space", Vector3(1, 2, 2), 1.0) == PackedInt64Array([d]) and w.nearby("space", Vector2.ZERO, 5.0).is_empty(),"3D grid query")
	check(hidden > 0,"hidden spawned")
	w.close()

func test_resources():
	w = World.new()
	w.define_value("p", World.VEC2_F32)
	w.define_value("v", World.VEC2_F32)
	check(w.define_resource("low", World.VEC2_F32, Vector2(0, 0)) == OK and w.define_resource("high", World.VEC2_F32, Vector2(10, 5)) == OK,"define resources")
	check(w.define_resource("score", World.I32) == OK and w.get_resource("score") == 0,"resources start at zero")
	check(w.define_resource("score", World.F32) != OK and w.define_resource("bad", World.TAG) != OK,"resource definition validation")
	check(w.set_resource("score", 2.5) != OK and w.set_resource("score", 1 << 40) != OK and w.set_resource("nope", 1) != OK and w.get_resource("nope") == null,"resource value validation")
	check(w.add_bounce("walls", "p", "v", "high", "low") == OK,"bounce binds resources by kind")
	w.close()
	w = World.new()
	w.define_value("p", World.VEC2_F32)
	w.define_value("v", World.VEC2_F32)
	w.define_value("x", World.F32)
	w.define_resource("low", World.VEC2_F32, Vector2(0, 0))
	w.define_resource("high", World.VEC2_F32, Vector2(10, 5))
	w.define_resource("ratio", World.F32)
	check(w.add_native_system("bad", "bounce_vec2", ["p", "v"]) != OK and w.last_error().contains("expects 2 resources"),"resource count checked")
	check(w.add_native_system("bad", "bounce_vec2", ["p", "v"], [], [], [], PackedFloat32Array(), [], ["low", "ratio"]) != OK and w.add_native_system("bad", "bounce_vec2", ["p", "v"], [], [], [], PackedFloat32Array(), [], ["low", "low"]) != OK,"resource kinds and distinctness checked")
	w.add_movement("move", "p", "v")
	check(w.add_bounce("walls", "p", "v", "low", "high", [], [], ["move"]) == OK,"bounce")
	w.freeze()
	check(w.define_resource("late", World.I32) != OK,"resources before freeze")
	var a: int = w.spawn({"p": Vector2(9, 4), "v": Vector2(4, 0)})
	check(w.step(1.0) == OK and w.column("p")[0] == Vector2(7, 4) and w.column("v")[0] == Vector2(-4, 0),"bounce reflects off the high wall")
	check(w.set_resource("high", Vector2(5, 5)) == OK and w.get_resource("high") == Vector2(5, 5) and w.set_resource("ratio", 3) == OK and w.get_resource("ratio") == 3.0,"set and get resources")
	check(w.step(1.0) == OK and w.column("p")[0] == Vector2(3, 4),"kernels read the new resource value")
	check(a > 0,"spawned")
	w.close()

func test_culling():
	w = World.new()
	w.define_value("p", World.VEC2_F32)
	w.define_value("q", World.VEC3_F32)
	w.freeze()
	for x in [0.0, 5.0, -5.0, 2.0]:
		w.spawn({"p": Vector2(x, 0)})
	var kept: PackedFloat32Array = w.transforms("p", [], [], {"cull": Rect2(-1, -1, 4, 2)})
	check(kept.size() == 16 and kept[3] == 0.0 and kept[11] == 2.0,"Rect2 cull keeps rows inside")
	check(w.transforms("p", [], [], {"cull": Rect2(-1, -1, 4, 2), "cull_margin": 3.0}).size() == 24,"cull margin")
	check(w.transforms("p", [], [], {"cull": AABB()}).is_empty() and w.last_error().begins_with("cull must be") and w.transforms("p", [], [], {"cull": [1]}).is_empty() and w.transforms("p", [], [], {"cull_margin": "x"}).is_empty(),"cull validation")
	check(w.transforms("p", [], [], {"cull": [Plane(Vector3.RIGHT, 1.0)]}).size() == 16,"plane cull")
	var mm := MultiMesh.new()
	mm.transform_format = MultiMesh.TRANSFORM_2D
	check(w.draw(mm, "p", [], [], {"cull": Rect2(-1, -1, 4, 2)}) == 2 and mm.instance_count == 4 and mm.visible_instance_count == 2,"draw culls with visible_instance_count")
	check(w.draw(mm, "p") == 4 and mm.visible_instance_count == -1,"draw without culling")
	var wrong := MultiMesh.new()
	wrong.transform_format = MultiMesh.TRANSFORM_3D
	check(w.draw(wrong, "p") == -1 and w.draw(null, "p") == -1,"draw validates the MultiMesh")
	for z in [-2.0, 0.0, 2.0]:
		w.spawn({"q": Vector3(0, 0, z)})
	check(w.transforms("q", [], [], {"cull": AABB(Vector3(-1, -1, -1), Vector3(2, 2, 2))}).size() == 12,"AABB cull")
	w.close()

func battle_world(limit: int = 1000000) -> void:
	w = World.new()
	w.define_value("p", World.VEC2_F32)
	w.define_value("v", World.VEC2_F32)
	for key in ["cooldown", "life", "damage", "health"]:
		w.define_value(key, World.F32)
	w.define_value("team", World.I32)
	w.define_value("ship", World.TAG)
	w.define_value("shot", World.TAG)
	w.native_command_limit = limit
	w.define_prefab("bullet", {"p": null, "v": null, "life": 1.0, "damage": 10.0, "team": 0, "shot": null})
	w.define_event("hits", {"at": World.VEC2_F32})
	w.define_event("deaths", {"at": World.VEC2_F32})

func test_commands():
	battle_world()
	check(w.define_prefab("bullet", {"p": null}) != OK and w.define_prefab("bad", {"nope": 1}) != OK and w.define_prefab("bad", {"life": "x"}) != OK and w.define_prefab("bad", {"shot": 1}) != OK and w.define_prefab("bad", {}) != OK,"prefab validation")
	check(w.define_event("bad", {}) != OK and w.define_event("bad", {"x": World.TAG}) != OK and w.define_event("hits", {"x": World.I32}) != OK,"event validation")
	var fire := PackedFloat32Array([0.5, 20.0])
	check(w.add_native_system("bad", "fire_vec2", ["cooldown", "p", "v"], [], [], [], fire) != OK and w.last_error().contains("expects 1 command slots"),"command slot count checked")
	check(w.add_native_system("bad", "fire_vec2", ["cooldown", "p", "v"], [], [], [], fire, [], [], [["bullet", "p"]]) != OK and w.add_native_system("bad", "fire_vec2", ["cooldown", "p", "v"], [], [], [], fire, [], [], [["nope", "p", "v"]]) != OK,"spawn slot binding checked")
	check(w.add_native_system("bad", "fire_vec2", ["cooldown", "p", "v"], [], [], [], fire, [], [], [["bullet", "p", "p"]]) != OK and w.add_native_system("bad", "die_vec2", ["health", "p"], [], [], [], PackedFloat32Array(), [], [], ["health"]) != OK,"spawn columns distinct, event slot needs a channel")
	check(w.add_hits("bad", "p", "damage", "team", "nogrid", "health", "hits", 1.0) != OK and w.add_deaths("bad", "health", "p", "nope") != OK,"battle helpers validate")
	w.add_movement("move", "p", "v")
	check(w.add_grid("targets", "p", 2.0, ["health"], [], ["move"], "team") == OK,"target grid")
	check(w.add_fire("fire", "cooldown", "p", "v", "bullet", 0.5, 20.0, ["ship"], [], ["move"]) == OK,"fire")
	check(w.add_hits("hit", "p", "damage", "team", "targets", "health", "hits", 1.0, ["shot"], [], ["move"]) == OK,"hits")
	check(w.add_deaths("die", "health", "p", "deaths", ["ship"]) == OK and w.add_expire("expire", "life", ["shot"]) == OK,"deaths and expiry")
	check(w.freeze() == OK,"battle freezes")
	check(w.define_prefab("late", {"p": null}) != OK and w.define_event("late", {"x": World.I32}) != OK,"prefabs and events before freeze")
	var blue: int = w.spawn({"p": Vector2(0, 0), "v": Vector2(1, 0), "cooldown": 0.0, "health": 15.0, "team": 0, "ship": true})
	var red: int = w.spawn({"p": Vector2(3, 0), "v": Vector2(0, 0), "cooldown": 0.0, "health": 15.0, "team": 1, "ship": true})
	check(w.step(0.1) == OK and w.count(["shot"]) == 1 and w.event_count("hits") == 0,"a shot spawns at the end of the step")
	check(w.column("v", ["shot"])[0] == Vector2(20, 0) and w.column("life", ["shot"])[0] == 1.0,"shot takes prefab values and kernel columns")
	check(w.step(0.1) == OK and w.count(["shot"]) == 0 and w.event_count("hits") == 1,"the shot hits and is destroyed")
	var hit: Dictionary = w.events("hits")
	check(hit.keys() == ["at"] and hit.at is PackedVector2Array and hit.at.size() == 1 and is_equal_approx(hit.at[0].x, 2.1),"events by field name")
	check(w.column("health", ["ship"])[1] == 5.0 and w.column("health", ["ship"])[0] == 15.0,"damage applied to the enemy only")
	var hits := 1
	var deaths := 0
	var shots := 0
	var failures := 0
	for i in 18:
		failures += int(w.step(0.1) != OK)
		hits += w.event_count("hits")
		deaths += w.event_count("deaths")
		shots = maxi(shots, w.count(["shot"]))
	check(failures == 0 and hits == 2 and deaths == 1 and not w.alive(red) and w.alive(blue),"second hit kills, death emits once")
	check(shots <= 2 and w.events("deaths").at.size() == 0,"shots expire; events last one step")
	check(w.events("nope").is_empty() and w.last_error().contains("Unknown event channel"),"unknown channel")
	w.close()
	# The per-step limit fails the step and discards the commands.
	battle_world(1)
	w.add_fire("fire", "cooldown", "p", "v", "bullet", 0.5, 20.0, ["ship"])
	w.freeze()
	for i in 2:
		w.spawn({"p": Vector2(i, 0), "v": Vector2(1, 0), "cooldown": 0.0, "ship": true})
	check(w.step(0.1) != OK and w.last_error().contains("Native command limit") and w.count(["shot"]) == 0,"native command limit")
	w.close()

func test_review_fixes():
	# A failed step applies neither command log: the script's spawn stays queued
	# and unresolved when the kernels' destroys exceed the limit.
	var tickets := []
	w = World.new()
	w.native_command_limit = 1
	w.define_value("life", World.F32)
	w.define_value("marker", World.TAG)
	w.add_batch_system("queue", [], [], func(_batch, _dt):
		tickets.append(w.spawn({"marker": true}))
		return OK, ["life"])
	w.add_expire("expire", "life")
	w.freeze()
	w.populate(["life"], 2)
	check(w.step(1.0) != OK and w.last_error().contains("Native command limit") and w.tick == 0 and w.count(["marker"]) == 0 and w.count(["life"]) == 2 and not w.alive(w.resolve(tickets[0])),"failed step applies neither command log")
	w.close()
	# Events from the last good step survive a failed one.
	w = World.new()
	w.native_command_limit = 2
	w.define_value("p", World.VEC2_F32)
	w.define_value("health", World.F32)
	w.define_event("deaths", {"at": World.VEC2_F32})
	w.add_deaths("die", "health", "p", "deaths")
	w.freeze()
	w.spawn({"p": Vector2(1, 0), "health": 0.0})
	check(w.step(0.1) == OK and w.event_count("deaths") == 1,"death within the limit")
	for i in 2:
		w.spawn({"p": Vector2(i, 1), "health": 0.0})
	check(w.step(0.1) != OK and w.events("deaths").at == PackedVector2Array([Vector2(1, 0)]) and w.count(["health"]) == 2,"failed step keeps the last events")
	w.close()
	# Hit grids must share the position kind and be keyed by the team column.
	battle_world()
	w.define_value("q", World.VEC3_F32)
	w.define_value("side", World.I32)
	w.add_grid("plain", "p", 2.0, ["health"])
	w.add_grid("sided", "p", 2.0, ["health"], [], [], "side")
	w.add_grid("deep", "q", 2.0, ["health"], [], [], "team")
	check(w.add_hits("bad", "p", "damage", "team", "plain", "health", "hits", 1.0) != OK and w.last_error().contains("keyed by team"),"hits refuse an unkeyed grid")
	check(w.add_hits("bad", "p", "damage", "team", "sided", "health", "hits", 1.0) != OK and w.add_hits("bad", "p", "damage", "team", "deep", "health", "hits", 1.0) != OK,"hits refuse another key or dimension")
	check(w.add_native_system("bad", "separate_vec2", ["v", "p"], [], [], [], PackedFloat32Array([1, 1]), ["deep"]) != OK and w.last_error().contains("vec2 column"),"separate refuses a 3D grid")
	check(w.add_native_system("sep", "separate_vec2", ["v", "p"], [], [], [], PackedFloat32Array([1, 1]), ["plain"]) == OK,"separate accepts an unkeyed grid")
	check(w.add_native_system("bad", "hit_vec2", ["p", "damage", "team"], ["shot"], [], [], PackedFloat32Array([1]), ["plain"], [], ["health", "hits"]) != OK and w.last_error().contains("keyed by team") and w.add_native_system("bad", "hit_vec2", ["p", "damage", "team"], ["shot"], [], [], PackedFloat32Array([1]), ["sided"], [], ["health", "hits"]) != OK,"direct hit binding needs a team-keyed grid")
	w.add_grid("targets", "p", 2.0, ["health"], [], [], "team")
	check(w.add_hits("hit", "p", "damage", "team", "targets", "health", "hits", 1.0, ["shot"]) == OK,"hits accept a team-keyed grid")
	w.freeze()
	w.spawn({"p": Vector2.ZERO, "health": 10.0, "team": 1})
	w.spawn({"p": Vector2.ZERO, "damage": 3.0, "team": 1, "shot": true})
	check(w.step(0.1) == OK and w.column("health") == PackedFloat32Array([10.0]) and w.event_count("hits") == 0,"no friendly fire on team 1")
	w.close()
	# Failed definitions leave no trace and use no capacity.
	w = World.new()
	w.define_value("p", World.VEC2_F32)
	w.define_value("v", World.VEC2_F32)
	w.define_value("cooldown", World.F32)
	check(w.define_resource("score", World.I32, "invalid") != OK and w.get_resource("score") == null,"invalid resource value defines nothing")
	check(w.define_resource("score", World.I32, 3) == OK and w.get_resource("score") == 3,"resource retry")
	var refused := 0
	for i in 16:
		refused += int(w.add_grid("", "p", 1.0) != OK)
	check(refused == 16 and w.add_grid("valid", "p", 1.0) == OK,"refused grids use no capacity")
	# A prefab may share a name with a column it sets; columns stay distinct.
	check(w.define_prefab("p", {"p": null, "v": null}) == OK and w.add_fire("fire", "cooldown", "p", "v", "p", 1.0, 1.0) == OK,"prefab named like its column")
	check(w.add_native_system("again", "fire_vec2", ["cooldown", "p", "v"], [], [], [], PackedFloat32Array([1, 1]), [], [], [["p", "p", "p"]]) != OK,"spawn columns still distinct")
	var slots: int = w._bound_slots
	check(w.add_fire("fire", "cooldown", "p", "v", "p", 1.0, 1.0) != OK and w._bound_slots == slots,"refused system binds no command slots")
	w.close()
	# A batch kept after its step does not pin the system's outputs.
	var kept := []
	w = World.new()
	w.define_value("x", World.F32)
	w.add_batch_system("keep", [], ["x"], func(batch, _dt):
		kept.append(batch)
		return batch.submit("x", batch.column("x")))
	w.freeze()
	w.populate(["x"], 1000)
	check(w.step(0.1) == OK and kept.size() == 2 and kept[0]._staged.is_empty() and w.count(["x"]) == 1000,"expired batches release staged outputs")
	w.close()

# E1 fixture: one scripted query, one native consumer, one empty system and one
# deferred spawn. Returns the world, stepped `steps` times with mode.
func profiled_world(mode: int, steps: int, fail_at: int = -1) -> Variant:
	var pw = World.new()
	pw.define_value("p", World.VEC2_F32)
	pw.define_value("v", World.VEC2_F32)
	pw.define_value("team", World.I32)
	pw.define_value("seen", World.I32)
	pw.define_value("never", World.TAG)
	pw.add_grid("g", "p", 2.0, [], [], [], "team")
	pw.add_native_system("push", "separate_vec2", ["v", "p"], [], [], [], PackedFloat32Array([2.0, 1.0]), ["g"])
	pw.add_batch_system("look", ["p"], ["seen"], func(batch, _dt):
		var seen := PackedInt32Array()
		var points: PackedVector2Array = batch.column("p")
		for i in points.size():
			seen.append(pw.nearby("g", points[i], 1.5, {"limit": 2, "other_key": 0}).size() if i == 0 else 0)
		return batch.submit("seen", seen), [], [], ["push"])
	pw.add_batch_system("empty", ["p"], [], func(_batch, _dt): return OK, ["never"], [], ["look"])
	pw.add_batch_system("spawner", ["p"], [], func(batch, _dt):
		if pw.tick == fail_at:
			return FAILED
		if batch.ids().size() > 0 and pw.tick % 2 == 0:
			pw.spawn({"p": Vector2(9, 9), "v": Vector2.ZERO, "team": 1, "seen": 0})
		return OK, [], [], ["empty"])
	pw.add_movement("move", "p", "v", [], [], ["spawner"])
	pw.freeze()
	pw.set_profiling(mode)
	for i in 8:
		pw.spawn({"p": Vector2(i % 4, i / 4), "v": Vector2.ZERO, "team": i % 2, "seen": 0})
	for i in steps:
		if pw.step(0.1) != OK:
			break
	return pw

func test_profiling():
	var plain = profiled_world(World.PROFILE_OFF, 5)
	var timed = profiled_world(World.PROFILE_TIMED, 5)
	var counted = profiled_world(World.PROFILE_COUNTERS, 5)
	check(plain.profile().is_empty() and plain.profiling() == World.PROFILE_OFF,"no snapshot without profiling")
	for key in ["p", "v", "seen"]:
		check(plain.column(key) == timed.column(key) and plain.column(key) == counted.column(key),"profiling leaves %s unchanged" % key)
	check(plain.count() == timed.count() and plain.count() == counted.count() and plain.tick == timed.tick,"profiling leaves entities unchanged")
	var snap: Dictionary = counted.profile()
	check(snap.tick == 4 and snap.mode == World.PROFILE_COUNTERS and snap.step_us == 0,"counters-only snapshot of the last tick")
	var by := {}
	for entry in snap.systems:
		by[entry.label] = entry
	check(by.g.kind == "grid" and by.g.ran and by.g.rows == 10 and by.push.kind == "native" and by.push.rows == 10,"grid and native rows")
	check(by.look.kind == "script" and by.look.rows == 10 and by.look.callbacks == 1 and by.look.queries == 1 and by.look.id_bytes == 80 and by.look.gather_bytes == 120 and by.look.staged_bytes == 40 and by.look.elapsed_us == 0,"script counters")
	check(by.empty.ran and by.empty.rows == 0 and by.empty.callbacks == 0 and by.empty.gather_bytes == 0,"empty system counted as run with no rows")
	check(by.spawner.rows == 10 and snap.script_commands == 1 and by.move.records == 0,"deferred spawn counted")
	var grid: Dictionary = snap.grids.g
	check(grid.builds == 1 and grid.built == 10 and grid.script_queries == 1 and grid.queries == 11 and grid.returned <= 2 and grid.eligible >= grid.returned and grid.examined >= grid.matches,"grid counters: 10 native queries and 1 script query")
	var t: Dictionary = timed.profile()
	var elapsed := 0
	for entry in t.systems:
		elapsed += entry.elapsed_us
	check(t.step_us >= elapsed and t.step_us > 0,"timed mode measures")
	# A failed tick never replaces the snapshot.
	var broken = profiled_world(World.PROFILE_COUNTERS, 5, 3)
	check(broken.tick == 3 and broken.profile().tick == 2,"failed tick keeps the last good snapshot")
	check(broken.set_profiling(7) != OK,"profiling mode validated")
	# Turning profiling off and on between steps keeps results identical.
	var toggled = profiled_world(World.PROFILE_OFF, 0)
	for i in 5:
		toggled.set_profiling(World.PROFILE_TIMED if i % 2 else World.PROFILE_OFF)
		toggled.step(0.1)
	check(toggled.column("p") == plain.column("p") and toggled.column("seen") == plain.column("seen"),"toggling profiling between steps")
	# External payload: reads between steps.
	toggled.set_profiling(World.PROFILE_COUNTERS)
	toggled.column("p")
	toggled.step(0.1)
	check(toggled.profile().external_bytes == plain.count() * 8,"external snapshot payload counted separately")
	for x in [plain, timed, counted, broken, toggled]:
		x.close()

func test_schedule():
	var runs := []
	var make := func() -> Variant:
		var sw = World.new()
		sw.define_value("x", World.F32)
		sw.define_value("acc", World.F32)
		sw.define_value("v", World.F32)
		sw.add_batch_system("every", [], ["x"], func(batch, dt):
			var x: PackedFloat32Array = batch.column("x")
			for i in x.size():
				x[i] += dt
			return batch.submit("x", x))
		sw.add_batch_system("sixth", [], ["acc"], func(batch, dt):
			runs.append([sw.tick, dt])
			var a: PackedFloat32Array = batch.column("acc")
			for i in a.size():
				a[i] += dt
			return batch.submit("acc", a), [], [], ["every"])
		sw.add_movement("move", "x", "v", [], [], ["sixth"])
		return sw
	var sw = make.call()
	check(sw.schedule("sixth", 6, 6) != OK and sw.schedule("sixth", 0) != OK and sw.schedule("nope", 2) != OK,"schedule validation")
	check(sw.schedule("sixth", 6, 2) == OK,"period 6, phase 2")
	check(sw.freeze() == OK and sw.schedule("sixth", 2) != OK,"no schedule after freeze")
	sw.set_profiling(World.PROFILE_COUNTERS)
	sw.spawn({"x": 0.0, "acc": 0.0, "v": 0.0})
	var deltas := [0.1, 0.2, 0.0, 0.05, 0.1, 0.1, 0.3, 0.1, 0.1, 0.1, 0.1, 0.1, 0.2]
	for d in deltas:
		sw.step(d)
		if sw.tick == 4:
			check(not sw.ran("sixth") and sw.ran("every"),"ran() reports skipped ticks")
			var snap: Dictionary = sw.profile()
			check(snap.systems[1].label == "sixth" and not snap.systems[1].ran and snap.systems[1].gather_bytes == 0 and snap.systems[1].rows == 0,"skipped script gathers nothing")
	# Runs on ticks 2 and 8 with the time elapsed since freeze, then since its last run.
	check(runs.size() == 2 and runs[0][0] == 2 and runs[1][0] == 8,"period 6 runs on its phase")
	check(is_equal_approx(runs[0][1], 0.3) and is_equal_approx(runs[1][1], 0.05 + 0.1 + 0.1 + 0.3 + 0.1 + 0.1),"accumulated elapsed time, pauses and mixed deltas included")
	var total := 0.0
	for d in deltas:
		total += d
	check(is_equal_approx(sw.column("x")[0], total),"period 1 unchanged")
	# Disabling and re-enabling starts a fresh interval without catching up.
	check(sw.set_enabled("sixth", false) == OK and not sw.is_enabled("sixth"),"disable")
	for i in 6:
		sw.step(1.0)
	check(runs.size() == 2,"disabled system does not run")
	check(sw.set_enabled("sixth", true) == OK,"enable")
	while runs.size() == 2:
		sw.step(0.25)
	check(runs[2][1] <= 6 * 0.25 + 0.001,"re-enabled system starts a fresh interval")
	sw.close()
	# Same inputs, same results: a restart reproduces the run.
	var first_runs := runs.duplicate()
	runs.clear()
	var again = make.call()
	again.schedule("sixth", 6, 2)
	again.freeze()
	again.spawn({"x": 0.0, "acc": 0.0, "v": 0.0})
	for d in deltas:
		again.step(d)
	check(runs == first_runs.slice(0, 2),"restart reproduces the schedule")
	again.close()
	# Grids and command-recording systems run every step; grids queried by enabled kernels stay on.
	var gw = World.new()
	gw.define_value("p", World.VEC2_F32)
	gw.define_value("v", World.VEC2_F32)
	gw.define_value("life", World.F32)
	gw.add_grid("g", "p", 1.0)
	gw.add_native_system("push", "separate_vec2", ["v", "p"], [], [], [], PackedFloat32Array([1.0, 1.0]), ["g"])
	gw.add_expire("expire", "life")
	check(gw.schedule("g", 2) != OK and gw.schedule("expire", 2) != OK and gw.schedule("push", 3, 1) == OK,"schedule refuses grids and command producers")
	check(gw.set_enabled("g", false) != OK and gw.set_enabled("push", false) == OK and gw.set_enabled("g", false) == OK and gw.set_enabled("push", true) != OK,"grid toggles guarded by consumers")
	gw.close()

func test_roll():
	w = World.new()
	w.define_value("p", World.VEC3_F32)
	w.define_value("d", World.VEC3_F32)
	w.define_value("r", World.F32)
	w.define_value("flat", World.VEC2_F32)
	w.define_value("a", World.F32)
	w.freeze()
	var dirs := [Vector3(0, 0, -1), Vector3(1, 2, -3).normalized(), Vector3(0.3, 0.1, 0.9).normalized(), Vector3(-1, 0, 0)]
	var rolls := [0.0, PI / 2, -0.7, 2.5]
	for i in dirs.size():
		w.spawn({"p": Vector3(i, 0, 0), "d": dirs[i], "r": rolls[i]})
	var buffer: PackedFloat32Array = w.transforms("p", [], [], {"facing": "d", "roll": "r"})
	var ok := buffer.size() == 48
	for i in dirs.size():
		var want := Basis.looking_at(dirs[i]) * Basis(Vector3.BACK, rolls[i])
		var got := Basis(Vector3(buffer[12 * i], buffer[12 * i + 4], buffer[12 * i + 8]),
			Vector3(buffer[12 * i + 1], buffer[12 * i + 5], buffer[12 * i + 9]),
			Vector3(buffer[12 * i + 2], buffer[12 * i + 6], buffer[12 * i + 10]))
		ok = ok and got.x.is_equal_approx(want.x) and got.y.is_equal_approx(want.y) and got.z.is_equal_approx(want.z)
	check(ok,"roll matches Basis.looking_at(facing) * Basis(BACK, roll)")
	var plain: PackedFloat32Array = w.transforms("p", [], [], {"facing": "d"})
	var mm := MultiMesh.new()
	mm.transform_format = MultiMesh.TRANSFORM_3D
	check(w.draw(mm, "p", [], [], {"facing": "d", "roll": "r"}) == 4 and mm.buffer == buffer and plain.size() == 48,"draw with roll")
	check(w.transforms("p", [], [], {"roll": "r"}).is_empty() and w.last_error().contains("roll"),"roll needs facing")
	check(w.transforms("p", [], [], {"facing": "d", "roll": "p"}).is_empty() and w.transforms("flat", [], [], {"facing": "a", "roll": "r"}).is_empty(),"roll needs an F32 column and 3D")
	check(w.transforms("p", [], [], {"facing": "d", "roll": "r", "cull": AABB(Vector3(100, 100, 100), Vector3.ONE)}).is_empty() and w.draw(mm, "p", [], [], {"facing": "d", "roll": "r", "cull": AABB(Vector3(100, 100, 100), Vector3.ONE)}) == 0 and mm.visible_instance_count == 0,"roll with nothing visible")
	w.close()

func test_gather():
	w = World.new()
	w.define_value("p", World.VEC2_F32)
	w.define_value("target", World.I64)
	w.define_value("aim", World.VEC2_F32)
	w.define_value("valid", World.I32)
	w.define_value("hp", World.F32)
	check(w.add_gather("bad", "p", "p", "aim", "valid") != OK and w.add_gather("bad", "target", "p", "p", "valid") != OK and w.add_gather("bad", "target", "p", "hp", "valid") != OK,"gather validation")
	check(w.add_gather("aim", "target", "p", "aim", "valid") == OK,"gather kernel")
	check(w.add_native_system("self", "gather_vec2", ["target", "aim", "valid"], [], [], [], PackedFloat32Array(), [], [], [], ["aim"]) != OK and w.last_error().contains("writes"),"no lookup of a written column")
	check(w.add_native_system("short", "gather_vec2", ["target", "aim", "valid"]) != OK and w.last_error().contains("lookup"),"lookup count checked")
	w.freeze()
	var a: int = w.spawn({"p": Vector2(1, 2)})
	var b: int = w.spawn({"p": Vector2(3, 4), "hp": 5.0})
	var gone: int = w.spawn({"p": Vector2(5, 6)})
	w.destroy(gone)
	var got: Dictionary = w.gather(PackedInt64Array([b, gone, a, 0, b]), "p")
	check(got.values == PackedVector2Array([Vector2(3, 4), Vector2.ZERO, Vector2(1, 2), Vector2.ZERO, Vector2(3, 4)]) and got.valid == PackedInt32Array([1, 0, 1, 0, 1]),"gather in requester order")
	check(w.gather(PackedInt64Array([a, b]), "hp").valid == PackedInt32Array([0, 1]),"missing component is invalid")
	check(w.gather(PackedInt64Array(), "p").values.is_empty() and w.gather(PackedInt64Array([a]), "nope").is_empty(),"gather edge cases")
	var s1: int = w.spawn({"target": b, "aim": Vector2.ZERO, "valid": 0})
	var s2: int = w.spawn({"target": gone, "aim": Vector2.ONE, "valid": 1})
	check(w.step(0.1) == OK,"gather step")
	var aims: Dictionary = w.gather(PackedInt64Array([s1, s2]), "aim")
	var flags: Dictionary = w.gather(PackedInt64Array([s1, s2]), "valid")
	check(aims.values == PackedVector2Array([Vector2(3, 4), Vector2.ZERO]) and flags.values == PackedInt32Array([1, 0]),"native gather by reference")
	w.close()

func test_impacts():
	# A bolt within reach of two classes: add_hits damages both, add_impacts one.
	for exclusive in [false, true]:
		w = World.new()
		w.define_value("p", World.VEC3_F32)
		w.define_value("v", World.VEC3_F32)
		w.define_value("damage", World.F32)
		w.define_value("team", World.I32)
		w.define_value("hp", World.F32)
		w.define_value("armor", World.F32)
		w.define_value("fighter", World.TAG)
		w.define_value("destroyer", World.TAG)
		w.define_value("bolt", World.TAG)
		w.define_event("hits", {"at": World.VEC3_F32})
		w.define_event("deaths", {"id": World.I64, "at": World.VEC3_F32, "v": World.VEC3_F32})
		w.add_grid("fighters", "p", 4.0, ["fighter"], [], [], "team")
		w.add_grid("destroyers", "p", 8.0, ["destroyer"], [], [], "team")
		if exclusive:
			check(w.add_impacts("bad", "p", "damage", "team", [], "hits") != OK and w.add_impacts("bad", "p", "damage", "team", [["fighters", "hp", -1.0]], "hits") != OK and w.add_impacts("bad", "p", "damage", "team", [["fighters", "team", 2.0]], "hits") != OK and w.add_impacts("bad", "p", "damage", "team", [["fighters", "hp", 2.0]], "deaths") != OK and w.add_impacts("bad", "p", "damage", "team", [["fighters", "hp", 2.0]], "hits", [], [], [], 5) != OK,"impact validation")
			check(w.add_impacts("impact", "p", "damage", "team", [["fighters", "hp", 4.0], ["destroyers", "armor", 6.0]], "hits", ["bolt"]) == OK,"impacts")
		else:
			w.add_hits("hit_f", "p", "damage", "team", "fighters", "hp", "hits", 4.0, ["bolt"])
			w.add_hits("hit_d", "p", "damage", "team", "destroyers", "armor", "hits", 6.0, ["bolt"])
		check(w.add_deaths("die", "hp", "p", "deaths", ["fighter"], [], [], "v") == OK and w.add_deaths("bad", "hp", "p", "deaths", [], [], [], "damage") != OK,"deaths with velocity")
		w.freeze()
		var f: int = w.spawn({"p": Vector3(2, 0, 0), "v": Vector3(1, 0, 0), "team": 1, "hp": 10.0, "armor": 50.0, "fighter": true})
		var d: int = w.spawn({"p": Vector3(0, 3, 0), "v": Vector3.ZERO, "team": 1, "hp": 100.0, "armor": 50.0, "destroyer": true})
		w.spawn({"p": Vector3.ZERO, "damage": 10.0, "team": 0, "bolt": true})
		check(w.step(0.1) == OK and w.event_count("hits") == (1 if exclusive else 2),"one impact per projectile" if exclusive else "add_hits damages each class")
		var armor: float = w.gather(PackedInt64Array([d]), "armor").values[0]
		check(armor == (50.0 if exclusive else 40.0) and w.gather(PackedInt64Array([f]), "hp").valid[0] == 1,"nearest class takes the hit")
		check(w.step(0.1) == OK and not w.alive(f),"fighter dies")
		var deaths: Dictionary = w.events("deaths")
		check(deaths.id == PackedInt64Array([f]) and deaths.at == PackedVector3Array([Vector3(2, 0, 0)]) and deaths.v == PackedVector3Array([Vector3(1, 0, 0)]),"death event carries id, position and velocity")
		w.close()
	# Sweeps: a fast bolt crosses a ship between samples.
	w = World.new()
	w.define_value("p", World.VEC3_F32)
	w.define_value("v", World.VEC3_F32)
	w.define_value("damage", World.F32)
	w.define_value("team", World.I32)
	w.define_value("hp", World.F32)
	w.define_value("ship", World.TAG)
	w.define_event("hits", {"at": World.VEC3_F32})
	w.add_grid("ships", "p", 8.0, ["ship"], [], [], "team")
	check(w.add_sweeps("bad", "p", "damage", "damage", "team", [["ships", "hp", 6.0]], "hits", 0.0) != OK and w.add_sweeps("bad", "p", "v", "damage", "team", [["ships", "hp", 6.0]], "hits", -1.0) != OK,"sweep validation")
	check(w.add_sweeps("sweep", "p", "v", "damage", "team", [["ships", "hp", 6.0]], "hits", 0.0, [], ["ship"]) == OK,"sweeps")
	w.add_movement("move", "p", "v", [], [], ["sweep"])
	w.freeze()
	var ship: int = w.spawn({"p": Vector3.ZERO, "v": Vector3.ZERO, "team": 1, "hp": 100.0, "ship": true})
	w.spawn({"p": Vector3(-7.5, 0, 0), "v": Vector3(150, 0, 0), "damage": 10.0, "team": 0})
	check(w.step(0.1) == OK and w.event_count("hits") == 1 and is_equal_approx(w.events("hits").at[0].x, -6.0),"swept hit at the contact point")
	check(w.gather(PackedInt64Array([ship]), "hp").values[0] == 90.0 and w.count() == 1,"sweep damage and destruction")
	w.close()
