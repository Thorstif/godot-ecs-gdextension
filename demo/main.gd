extends Node
## One native simulation system and one instance buffer per population.
const World = preload("res://addons/sim_ecs/ecs_world.gd")
const Parity = preload("res://parity.gd")
const Seek = preload("res://project_kernel/seek.gd")
const COUNTS := [1000, 10000, 50000]
const PALETTE := [Color("63e3d0"),Color("89a2ff"),Color("ffb379")]
var world
var spatial := false
var paused := false
var count_index := 1
var display_root: Node
var layers := []
var title: Label
var status: Label
var results: Label
var buttons: HBoxContainer
var plane: Node2D
var projection: Node3D
var camera: Camera3D
var runtime := 0.0
var us := 0.0
var drawn := 0 # Instances inside the view after culling.
var ui: CanvasLayer

func _ready() -> void:
	ui = CanvasLayer.new()
	add_child(ui)
	title = _label(23,Color("e6f4ff"))
	status = _label(15,Color("93afcd"))
	results = _label(14,Color("63e3d0"))
	buttons = HBoxContainer.new()
	buttons.add_theme_constant_override("separation",8)
	ui.add_child(buttons)
	for i in 4:
		var button := Button.new()
		button.add_theme_font_size_override("font_size",16)
		button.custom_minimum_size = Vector2(108,46)
		button.focus_mode = Control.FOCUS_NONE
		button.pressed.connect(_action.bind(i))
		buttons.add_child(button)
	get_viewport().size_changed.connect(_layout)
	_rebuild()
	_action(3)
	if "--smoke" in OS.get_cmdline_user_args():
		_smoke()

func _label(font_size: int, color: Color) -> Label:
	var label := Label.new()
	label.add_theme_color_override("font_color",color)
	label.add_theme_font_size_override("font_size",font_size)
	ui.add_child(label)
	return label

func _layout() -> void:
	var size := get_viewport().get_visible_rect().size
	title.position = Vector2(24,16)
	status.position = Vector2(24,51)
	results.position = Vector2(24,size.y-34)
	buttons.position = Vector2(size.x-buttons.get_combined_minimum_size().x-24,18)
	if size.x < 870:
		buttons.position = Vector2(24,84)
	if not spatial and plane:
		plane.position = size*0.5+Vector2(0,18)
		plane.scale = Vector2.ONE * minf(size.x/740.0,(size.y-120)/475.0)

func _action(i: int) -> void:
	match i:
		0:
			spatial = not spatial
			_rebuild()
		1:
			count_index = (count_index + 1) % COUNTS.size()
			_rebuild()
		2:
			paused = not paused
		3:
			var parity := Parity.run()
			var isolation := "n/a"
			if OS.has_feature("web"):
				isolation = str(JavaScriptBridge.eval("String(globalThis.crossOriginIsolated)"))
			var target_file := "web-build.txt" if OS.has_feature("web") else "build.txt"
			var info := FileAccess.get_file_as_string("res://addons/sim_ecs/" + target_file).strip_edges()
			# A build with the example project kernel says whether it matches its reference.
			var project := Seek.parity()
			results.text = "%s    %s    coi=%s%s" % [parity,info,isolation,"" if project == "none" else "    project kernel " + project]
			print(results.text)
	_labels()

func _labels() -> void:
	title.text = "ORBIT   /   %s" % ("3D" if spatial else "2D")
	status.text = "%s entities    ·    %d drawn    ·    %d FPS    ·    %d µs / step" % [COUNTS[count_index],drawn,Engine.get_frames_per_second(),roundi(us)]
	var labels := ["View 2D" if spatial else "View 3D","Count +","Resume" if paused else "Pause","Run tests"]
	for i in 4:
		buttons.get_child(i).text = labels[i]
	buttons.size = buttons.get_combined_minimum_size()
	_layout()

func _rebuild() -> void:
	if world:
		world.close()
		display_root.queue_free()
	layers.clear()
	world = World.new()
	var kind := World.VEC3_F32 if spatial else World.VEC2_F32
	world.define_value("point",kind)
	world.define_value("speed",kind)
	world.define_value("last",kind) # Previous tick's point, for interpolated drawing.
	for i in 3:
		world.define_value("group%d"%i,World.TAG)
	world.add_copy("remember","last","point")
	world.add_orbit("orbit","point","speed",[],[],["remember"])
	world.freeze()
	display_root = Node.new()
	add_child(display_root)
	if spatial:
		projection = Node3D.new()
		display_root.add_child(projection)
		camera = Camera3D.new()
		display_root.add_child(camera)
		camera.position = Vector3(0,1.8,11)
		camera.look_at(Vector3.ZERO)
		camera.fov = 45
		camera.make_current()
	else:
		plane = Node2D.new()
		display_root.add_child(plane)
	var rng := RandomNumberGenerator.new()
	rng.seed = 77
	for group in 3:
		var tag := "group%d"%group
		var n := int(COUNTS[count_index]/3.0)
		if group == 0:
			n += COUNTS[count_index]%3
		world.populate(["point","speed","last",tag],n)
		var points = PackedVector3Array() if spatial else PackedVector2Array()
		var speeds = PackedVector3Array() if spatial else PackedVector2Array()
		for i in n:
			var t := rng.randf()*TAU
			var radius := 135.0 + group * 48 + rng.randfn(0,8)
			var axis := (group-1)*0.52 + rng.randfn(0,0.035)
			var p := Vector2(cos(t)*radius,sin(t)*radius*0.47).rotated(axis)
			var v := Vector2(-sin(t)*radius,cos(t)*radius*0.47).rotated(axis)
			if spatial:
				points.append(Vector3(p.x,p.y,sin(t)*radius*0.8)/75.0)
				speeds.append(Vector3(v.x,v.y,cos(t)*radius*0.8)/75.0)
			else:
				points.append(p)
				speeds.append(v)
		world.set_column("point",points,[tag])
		world.set_column("last",points,[tag])
		world.set_column("speed",speeds,[tag])
		var instances := MultiMesh.new()
		if spatial:
			var mesh := BoxMesh.new()
			mesh.size = Vector3(0.026,0.026,0.07) # Long axis follows the velocity.
			var mat := StandardMaterial3D.new()
			mat.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
			mat.albedo_color = PALETTE[group]
			mesh.material = mat
			instances.mesh = mesh
			instances.transform_format = MultiMesh.TRANSFORM_3D
			var view := MultiMeshInstance3D.new()
			view.multimesh = instances
			projection.add_child(view)
		else:
			var quad := QuadMesh.new()
			quad.size = Vector2(3.6,1.5) # Long axis follows the velocity.
			instances.mesh = quad
			instances.transform_format = MultiMesh.TRANSFORM_2D
			var view := MultiMeshInstance2D.new()
			view.modulate = PALETTE[group]
			view.multimesh = instances
			plane.add_child(view)
		layers.append(instances)
	_labels()
	_present()

# alpha blends from last tick's position to the current one, so motion stays
# smooth when the display runs faster than the physics tick. Entities outside
# the view, plus a margin for the marker's size, are not drawn.
func _present(alpha := 1.0) -> void:
	var view: Array[Plane] = World.view_planes_3d(camera,projection) if spatial else World.view_planes_2d(plane)
	var options := {"previous": "last", "facing": "speed", "alpha": alpha, "cull": view,
		"cull_margin": 0.05 if spatial else 2.0}
	drawn = 0
	for group in 3:
		drawn += world.draw(layers[group],"point",["group%d"%group],[],options)

func _physics_process(delta: float) -> void:
	if paused:
		return
	var start := Time.get_ticks_usec()
	if world.step(delta) != OK:
		push_error(world.last_error())
		paused = true
	us = lerpf(us, float(Time.get_ticks_usec()-start),0.1)
	runtime += delta
	if Engine.get_physics_frames()%15 == 0:
		_labels()

func _process(_delta: float) -> void:
	if not paused:
		if spatial:
			projection.rotation.y = runtime * 0.22
		else:
			plane.rotation = runtime*0.07
		_present(Engine.get_physics_interpolation_fraction())

func _smoke() -> void:
	for mode in 2:
		for i in 4:
			await get_tree().process_frame
		# View culling must keep what the camera sees: the orbits fill the view.
		if drawn < COUNTS[count_index] / 2:
			push_error("View culling drew %d of %d in %s" % [drawn, COUNTS[count_index], "3D" if spatial else "2D"])
		if "--capture" in OS.get_cmdline_user_args():
			await RenderingServer.frame_post_draw
			get_viewport().get_texture().get_image().save_png("user://orbit%d.png"%mode)
		_action(0)
	_action(1)
	_action(2)
	_action(2)
	await get_tree().process_frame
	print("DEMO OK")
	get_tree().quit()

func _exit_tree() -> void:
	if world:
		world.close()
