class_name EcsBatch
extends RefCounted

var _inputs: Dictionary
var _outputs: Dictionary = {} # Submitted keys.
var _staged: Dictionary # System-wide output columns, owned by the world.
var _writes: Array
var _ids: PackedInt64Array
var _expected: int # Row count fixed at creation; callers may resize ids().
var _open := true
var _error := ""

func _init(inputs: Dictionary, writes: Array, ids: PackedInt64Array, staged: Dictionary) -> void:
	_inputs = inputs
	_writes = writes
	_ids = ids
	_expected = ids.size()
	_staged = staged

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
	if typeof(values) != typeof(_staged[key]) or values.size() != _expected:
		_error = "Wrong type or length: " + String(key)
		return ERR_INVALID_DATA
	# Copy now: the caller keeps a live reference and may change it after submit.
	_staged[key].append_array(values)
	_outputs[key] = true
	return OK

func _finish() -> String:
	_open = false
	if _error.is_empty() and _outputs.size() != _writes.size():
		_error = "Missing output"
	_inputs.clear()
	_ids = PackedInt64Array()
	# Drop references to the system's shared outputs without clearing them: the
	# world still needs them, but a batch kept by user code should not pin them.
	_staged = {}
	_writes = []
	return _error
