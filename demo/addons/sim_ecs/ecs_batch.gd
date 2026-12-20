class_name EcsBatch
extends RefCounted

var _inputs: Dictionary
var _outputs: Dictionary = {}
var _writes: Array
var _ids: PackedInt64Array
var _open := true
var _error := ""

func _init(inputs: Dictionary, writes: Array, ids: PackedInt64Array) -> void:
	_inputs = inputs
	_writes = writes
	_ids = ids

func column(key: StringName) -> Variant:
	if not _open or not _inputs.has(key):
		_error = "Expired or undeclared column: " + String(key)
		return null
	return _inputs[key]

func ids() -> PackedInt64Array:
	return _ids if _open else PackedInt64Array()

func submit(key: StringName, values: Variant) -> Error:
	if not _open or key not in _writes or _outputs.has(key):
		_error = "Expired, duplicate or read-only submit: " + String(key)
		return ERR_INVALID_PARAMETER
	if typeof(values) != typeof(_inputs[key]) or values.size() != _ids.size():
		_error = "Wrong type or length: " + String(key)
		return ERR_INVALID_DATA
	_outputs[key] = values
	return OK

func _finish() -> String:
	_open = false
	if _error.is_empty() and _outputs.size() != _writes.size():
		_error = "Missing output"
	_inputs.clear()
	_ids = PackedInt64Array()
	return _error
