## Checks the loaded library against its build manifest: the same target and
## exactly the kernels the build host registered. Run after a build, from a
## clean import, so a missing or extra kernel fails before anything ships.
extends SceneTree

func _init() -> void:
	var target: String = {"Windows": "windows", "macOS": "macos", "Web": "web"}.get(OS.get_name(), "linux")
	var path := "res://addons/sim_ecs/bin/manifest-%s.json" % target
	var manifest: Variant = JSON.parse_string(FileAccess.get_file_as_string(path))
	if not manifest is Dictionary:
		printerr("FAIL no readable manifest at ", path)
		quit(1)
		return
	var world := EcsWorld.new()
	var loaded := world.native_systems()
	world.close()
	var expected: Array = manifest.kernels
	var missing := expected.filter(func(n: String) -> bool: return n not in loaded)
	var extra := Array(loaded).filter(func(n: String) -> bool: return n not in expected)
	if manifest.target != target or not missing.is_empty() or not extra.is_empty():
		printerr("FAIL manifest %s: target %s, missing %s, unexpected %s" % [path, manifest.target, missing, extra])
		quit(1)
		return
	print("KERNELS OK %d %s %s" % [loaded.size(), target, String(manifest.binary_sha256).left(10)])
	quit()
