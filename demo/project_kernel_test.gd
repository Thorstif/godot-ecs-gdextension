## Runs the example project kernel's parity test when the library includes it.
## Build with the example to run it: SIM_ECS_SYSTEMS=examples/project_kernel
## bash test.sh, or ./test-windows.ps1 -Systems examples/project_kernel.
extends SceneTree
const Seek = preload("res://project_kernel/seek.gd")

func _init() -> void:
	var result := Seek.parity()
	match result:
		"ok": print("PROJECT KERNEL OK")
		"none": print("PROJECT KERNEL SKIPPED: not compiled in")
		_: printerr("FAIL project kernel parity: ", result)
	quit(0 if result in ["ok", "none"] else 1)
