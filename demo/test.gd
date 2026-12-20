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
	print("Storage: ",w.backend())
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
