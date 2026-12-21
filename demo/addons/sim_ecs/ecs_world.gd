class_name EcsWorld
extends RefCounted
## Public frontend. Main thread only. Call close() on scene teardown.
enum { TAG, I32, I64, F32, VEC2_F32, VEC3_F32 }
enum Op { DEFINE, SPAWN, ERASE, MASK, CHANGE, COUNT, READ, WRITE, PUT, RETIRED_9, RETIRED_10, POPULATE, TRANSFORMS,
	RETIRED_13, REMAINING, KERNEL_FIND, KERNEL_TERMS, KERNEL_TERM, KERNEL_PARAMS, KERNEL_RUN, KERNEL_COUNT, KERNEL_NAME,
	KERNEL_PROBLEM, SPAWN_MANY, PUT_MANY, ERASE_MANY, FIRST_DEAD, TRANSFORMS_EX, KERNEL_GRIDS, GRID_DEFINE,
	GRID_BUILD, GRID_QUERY, GRID_TAKE, RESOURCE_DEFINE, RESOURCE_GET, RESOURCE_SET, KERNEL_RESOURCES, KERNEL_RESOURCE,
	VISIBLE, COMMAND_SLOTS, COMMAND_SLOT, PREFAB_DEFINE, PREFAB_VALUE, CHANNEL_DEFINE, SLOT_BIND, COMMANDS_APPLY,
	COMMANDS_DISCARD, EVENT_ROWS, EVENT_COLUMN, COMMAND_LIMIT, COMMANDS_CHECK, PROFILE_MODE, PROFILE_CALL,
	PROFILE_GRID, TRANSFORMS_ROLL, GATHER, GATHER_VALID, KERNEL_RUN_LOOKUP, KERNEL_LOOKUPS, KERNEL_LOOKUP,
	KERNEL_RECORDS }
# Script commands. Each is [command, id or first ticket, values or ids, mask, count];
# only the bulk ones have a count.
enum Cmd { SPAWN, DESTROY, ADD, REMOVE, SET, SPAWN_MANY, DESTROY_MANY }
enum { SPAWN_SLOT = 1, EVENT_SLOT, TAG_SLOT, FIELD_SLOT }
## Profiling modes for set_profiling(): off, counters only, counters and times.
enum { PROFILE_OFF, PROFILE_COUNTERS, PROFILE_TIMED }
## Target choice for add_impacts(): the nearest center across all classes, or
## the target the projectile is deepest inside relative to its class's radius.
enum { IMPACT_NEAREST, IMPACT_DEEPEST }
const NEARBY_OPTIONS := ["limit", "key", "other_key"]
# Built-in grid kernels and the position kind their grid must index.
const GRID_KERNELS := {"separate_vec2": VEC2_F32, "separate_vec3": VEC3_F32, "hit_vec2": VEC2_F32,
	"hit_vec3": VEC3_F32}
# Kernel name prefixes whose grids must be keyed by a team term, and that term's index.
const TEAM_TERM := {"hit_": 2, "impact": 2, "sweep": 3}
const MAX_BOUND_SLOTS := 65535
const TRANSFORM_OPTIONS := ["previous", "facing", "scale", "roll", "alpha", "cull", "cull_margin"]
const SUFFIX := {F32: "f32", VEC2_F32: "vec2", VEC3_F32: "vec3"}
const GATHER_SUFFIX := {I32: "i32", I64: "i64", F32: "f32", VEC2_F32: "vec2", VEC3_F32: "vec3"}
## Per-system counters in a profile() snapshot, in this order.
const PROFILE_FIELDS := ["ran", "rows", "callbacks", "id_bytes", "gather_bytes", "staged_bytes", "records",
	"queries", "elapsed_us", "native_us", "gather_us", "callback_us", "scatter_us", "query_us"]
enum { P_RAN, P_ROWS, P_CALLBACKS, P_ID_BYTES, P_GATHER_BYTES, P_STAGED_BYTES, P_RECORDS, P_QUERIES,
	P_ELAPSED, P_NATIVE, P_GATHER_US, P_CALLBACK_US, P_SCATTER_US, P_QUERY_US, P_COUNT }
## Per-grid counters in a profile() snapshot, in the order the extension reports them.
const GRID_PROFILE_FIELDS := ["builds", "built", "queries", "script_queries", "linear", "examined", "matches",
	"eligible", "returned", "build_us"]
const WIDTH := [0, 4, 8, 4, 8, 12]
const PACKED := [TYPE_NIL, TYPE_PACKED_INT32_ARRAY, TYPE_PACKED_INT64_ARRAY, TYPE_PACKED_FLOAT32_ARRAY,
	TYPE_PACKED_VECTOR2_ARRAY, TYPE_PACKED_VECTOR3_ARRAY]
const DOOMED := -2 # Preflight: alive now, destroyed by an earlier destroy_many in this log.
const Batch = preload("res://addons/sim_ecs/ecs_batch.gd")
var batch_size := 512
var scratch_limit := 16 * 1024 * 1024
var command_limit := 65536
var event_limit := 65536
## Commands plus event rows native kernels may record per step; set before freeze.
var native_command_limit := 1000000
var tick := 0
var callbacks := 0
var staged_bytes := 0
var _db := SimStorage.new()
var _fields := {}
var _kinds := {}
var _systems := {}
var _grids := {} # Grid label -> native grid index.
var _resources := {} # Resource key -> native resource index.
var _resource_kinds := {}
var _prefabs := {} # Prefab key -> [native index, mask].
var _channels := {} # Event channel key -> [native index, field names, kinds].
var _bound_slots := 0 # Native command slots bound so far.
var _order := []
var _pending := []
var _ones := [] # A reused array of one value per kind, for single writes.
var _queued := 0 # Entity operations in _pending, counted against command_limit.
var _ranges := [] # [first ticket, ids] for each spawn_many replayed this tick.
var _events := []
var _outbox := []
var _resolved := {}
# Shared by all worlds so a ticket never resolves in a world that did not issue it.
static var _next_ticket := -1
var _profiling := PROFILE_OFF
var _prof := PackedInt64Array() # This tick: P_COUNT counters per system slot.
var _prof_grids := PackedInt64Array() # This tick: one row of GRID_PROFILE_FIELDS per grid.
var _last := {} # The last completed tick's counters and totals, or empty.
var _external_bytes := 0 # Payload read out between steps since the last completed step.
var _ran := PackedByteArray() # Whether each system slot ran in the current or last tick.
var _frozen := false
var _busy := false
var _fault := false
var _closing := false
var _error := ""

func _init() -> void:
	for kind in PACKED.size():
		_ones.append(_array(kind, 1))

func last_error() -> String:
	return _error

func _fail(reason: String) -> Error:
	_error = reason
	if _busy:
		_fault = true
	return ERR_INVALID_DATA

func close() -> void:
	if _busy:
		_closing = true
		_fail("Closed while stepping")
		return
	_systems.clear()
	_grids.clear()
	_resources.clear()
	_resource_kinds.clear()
	_prefabs.clear()
	_channels.clear()
	_bound_slots = 0
	_order.clear()
	_events.clear()
	_outbox.clear()
	_clear_pending()
	_resolved.clear()
	_ranges.clear()
	_db = null

func define_value(key: StringName, kind: int) -> Error:
	if _frozen or not _db or key.is_empty() or kind < TAG or kind > VEC3_F32:
		return _fail("Invalid definition or world already frozen")
	if _fields.has(key):
		return OK if _kinds[key] == kind else _fail("Conflicting type")
	var i: int = _db.op(Op.DEFINE, kind)
	if i < 0:
		return _fail("Maximum 60 component types")
	_fields[key] = i
	_kinds[key] = kind
	return OK

func _mask(keys: Array) -> int:
	var mask := 0
	for key in keys:
		if not _fields.has(key):
			return -1
		mask |= 1 << _fields[key]
	return mask

# Records the first undefined name, so a query typo is not mistaken for an empty result.
func _unknown(keys: Array) -> bool:
	for key in keys:
		if not _fields.has(key):
			_fail("Unknown component: %s" % key)
			return true
	return false

func _array(kind: int, n: int) -> Variant:
	var result: Variant
	match kind:
		I32: result = PackedInt32Array()
		I64: result = PackedInt64Array()
		F32: result = PackedFloat32Array()
		VEC2_F32: result = PackedVector2Array()
		VEC3_F32: result = PackedVector3Array()
	if result != null:
		result.resize(n)
	return result

func _valid_value(key: StringName, value: Variant) -> bool:
	return _valid_kind(_kinds.get(key, -1), value)

func _valid_kind(kind: int, value: Variant) -> bool:
	match kind:
		TAG: return value is bool and value
		I32: return value is int and value >= -2147483648 and value <= 2147483647
		I64: return value is int
		F32: return value is float or value is int
		VEC2_F32: return value is Vector2
		VEC3_F32: return value is Vector3
	return false

func _put(id: int, key: StringName, value: Variant) -> bool:
	if _kinds[key] == TAG:
		return true
	var one = _ones[_kinds[key]]
	one[0] = value
	return bool(_db.op(Op.PUT, id, _fields[key], one))

func _clear_pending() -> void:
	_pending.clear()
	_queued = 0

# command_limit bounds what accumulates during a step. Outside a step every
# command commits at once, so bulk operations of any size are allowed there.
func _can_queue(cost: int) -> bool:
	if not _db or _fault or not _frozen:
		_fail("World closed, faulted or not frozen")
		return false
	if _busy and _queued + cost > command_limit:
		_fail("Command limit reached (%d entity operations per step)" % command_limit)
		return false
	return true

# Appends a command, committing it at once outside a step.
func _enqueue(cmd: Array, cost: int) -> Error:
	_pending.append(cmd)
	_queued += cost
	if _busy:
		return OK
	var result := _commit()
	_clear_pending()
	return result

# Keeps data, so the caller must not hand over a dictionary that others can change.
func _queue(command: Cmd, id: int, data: Dictionary) -> Error:
	if not _can_queue(1):
		return ERR_INVALID_DATA
	var bits := 0
	for key in data:
		if not _fields.has(key) or (command != Cmd.REMOVE and not _valid_value(key, data[key])):
			return _fail("Invalid value for " + str(key))
		bits |= 1 << _fields[key]
	return _enqueue([command, id, data, bits], 1)

## During callbacks, spawn returns a negative ticket valid for this tick.
func spawn(data: Dictionary) -> int:
	var ticket := _next_ticket
	_next_ticket -= 1
	if _queue(Cmd.SPAWN, ticket, data.duplicate()) != OK:
		return 0
	if _busy:
		return ticket
	var id: int = _resolved.get(ticket, 0)
	_resolved.erase(ticket)
	return id

func resolve(ticket: int) -> int:
	if ticket >= 0:
		return ticket
	if _resolved.has(ticket):
		return _resolved[ticket]
	for r in _ranges:
		var k: int = r[0] - ticket
		if k >= 0 and k < r[1].size():
			return r[1][k]
	return 0

## Spawns many entities in one command. values maps value components to packed
## arrays of equal length: PackedInt32Array for I32, PackedInt64Array for I64,
## PackedFloat32Array for F32, PackedVector2Array for VEC2_F32 and
## PackedVector3Array for VEC3_F32. extra lists further components: tags, or
## values left at zero. count is required only when values is empty.
## Outside a step, returns the new ids. During a step, returns negative tickets
## that resolve() maps to ids after the step, like spawn(). Returns an empty
## array on failure, with last_error() set.
func spawn_many(values: Dictionary, extra: Array = [], count: int = -1) -> PackedInt64Array:
	var n := count
	for key in values:
		if not _fields.has(key) or _kinds[key] == TAG or typeof(values[key]) != PACKED[_kinds[key]]:
			_fail("Invalid bulk values for " + str(key))
			return PackedInt64Array()
		if n < 0:
			n = values[key].size()
		if values[key].size() != n:
			_fail("Bulk value length mismatch: " + str(key))
			return PackedInt64Array()
	if _unknown(extra):
		return PackedInt64Array()
	var bits := _mask(values.keys() + extra)
	if n < 0:
		_fail("Bulk spawn without values needs a count")
		return PackedInt64Array()
	if n == 0 or not _can_queue(n):
		return PackedInt64Array()
	var first := _next_ticket
	_next_ticket -= n
	var data := {}
	for key in values:
		# During a step the caller keeps a live reference until the commit.
		data[key] = values[key].duplicate() if _busy else values[key]
	var before := _ranges.size()
	var status := _enqueue([Cmd.SPAWN_MANY, first, data, bits, n], n)
	if _busy:
		return PackedInt64Array(range(first, first - n, -1)) if status == OK else PackedInt64Array()
	var ids := PackedInt64Array()
	if _ranges.size() > before:
		ids = _ranges.pop_back()[1]
	return ids if status == OK else PackedInt64Array()

## Destroys many live entities in one command. Repeated ids are allowed; tickets
## are not. During a step the destruction is deferred like destroy().
func destroy_many(ids: PackedInt64Array) -> Error:
	if not _can_queue(ids.size()):
		return ERR_INVALID_DATA
	var dead: int = _db.op(Op.FIRST_DEAD, ids)
	if dead >= 0:
		return _fail("Stale entity or ticket in bulk destroy at index %d" % dead)
	if ids.is_empty():
		return OK
	return _enqueue([Cmd.DESTROY_MANY, 0, ids.duplicate() if _busy else ids], ids.size())

func destroy(id: int) -> Error:
	return _queue(Cmd.DESTROY, id, {})

func add(id: int, key: StringName, value: Variant = true) -> Error:
	return _queue(Cmd.ADD, id, {key: value})

func remove(id: int, key: StringName) -> Error:
	return _queue(Cmd.REMOVE, id, {key: true})

func write(id: int, key: StringName, value: Variant) -> Error:
	return _queue(Cmd.SET, id, {key: value})

func alive(id: int) -> bool:
	return _db != null and _db.op(Op.MASK, id) >= 0

func populate(keys: Array, n: int) -> Error:
	if not _db or not _frozen or _fault or _busy or n < 0 or _mask(keys) < 0:
		return _fail("Invalid bulk spawn")
	return OK if _db.op(Op.POPULATE, _mask(keys), n) else _fail("Capacity exceeded")

## MultiMesh buffer for every row with key (VEC2_F32 or VEC3_F32): 8 floats per
## row in 2D, 12 in 3D. Rows lacking an option's column are skipped. Options:
##   previous: column of key's type holding last tick's value. The drawn position
##             is previous + (key - previous) * alpha.
##   alpha:    0 to 1, default 1. Pass Engine.get_physics_interpolation_fraction()
##             from _process to draw between physics ticks.
##   facing:   2D: F32 angle in radians or VEC2_F32 direction (0 faces +X).
##             3D: VEC3_F32 direction that the mesh's -Z axis turns toward.
##   scale:    F32 uniform scale.
##   roll:     3D with facing only: F32 angle in radians that turns the mesh
##             about its own Z axis after facing, the same basis as
##             Basis.looking_at(facing) * Basis(Vector3.BACK, roll).
##             Without it, buffers are exactly those of earlier versions.
##   cull:     keep only rows whose drawn position is inside: a Rect2 (2D), an
##             AABB (3D) or an Array of Planes with outward normals, such as
##             view_planes_2d() or view_planes_3d(). The result then holds only
##             the kept rows.
##   cull_margin: how far outside the region a position may be and still be
##             kept, typically the mesh's radius. Default 0.
func transforms(key: StringName, required: Array = [], excluded: Array = [], options: Dictionary = {}) -> PackedFloat32Array:
	var buffer: Variant = _transforms(key, required, excluded, options)
	if buffer == null:
		return PackedFloat32Array()
	if options.has("cull"):
		buffer.resize(_db.op(Op.VISIBLE) * (8 if _kinds[key] == VEC2_F32 else 12))
	return buffer

## Fills multimesh from transforms() with the same arguments and returns the
## number of instances drawn, or -1 on error. With cull, instance_count stays
## the full row count and visible_instance_count limits drawing to the kept
## rows, so the MultiMesh is not reallocated as the view moves. The MultiMesh
## needs the matching transform format and no colors or custom data.
func draw(multimesh: MultiMesh, key: StringName, required: Array = [], excluded: Array = [],
		options: Dictionary = {}) -> int:
	if not multimesh or not _kinds.has(key):
		_fail("draw needs a MultiMesh and a known position column")
		return -1
	var flat: bool = _kinds[key] == VEC2_F32
	if multimesh.transform_format != (MultiMesh.TRANSFORM_2D if flat else MultiMesh.TRANSFORM_3D) \
			or multimesh.use_colors or multimesh.use_custom_data:
		_fail("MultiMesh needs %s transforms and no colors or custom data" % ("2D" if flat else "3D"))
		return -1
	var buffer: Variant = _transforms(key, required, excluded, options)
	if buffer == null:
		return -1
	var rows: int = buffer.size() / (8 if flat else 12)
	var shown: int = _db.op(Op.VISIBLE) if options.has("cull") else rows
	if multimesh.instance_count != rows:
		multimesh.instance_count = rows
	multimesh.buffer = buffer
	multimesh.visible_instance_count = shown if options.has("cull") else -1
	return shown

## Planes bounding the visible part of the viewport, in item's local space.
## Pass the node that holds the MultiMeshInstance2D, as transforms' cull option.
static func view_planes_2d(item: CanvasItem) -> Array[Plane]:
	var to_local := item.get_global_transform_with_canvas().affine_inverse()
	var rect := item.get_viewport_rect()
	var corners := [rect.position, Vector2(rect.end.x, rect.position.y), rect.end, Vector2(rect.position.x, rect.end.y)]
	var local: Array[Vector2] = []
	var center := Vector2.ZERO
	for corner in corners:
		var p: Vector2 = to_local * corner
		local.append(p)
		center += p / 4.0
	var planes: Array[Plane] = []
	for i in 4:
		var a := local[i]
		var b := local[(i + 1) % 4]
		var normal := Vector2(b.y - a.y, a.x - b.x).normalized()
		if normal.dot(center - a) > 0:
			normal = -normal
		planes.append(Plane(Vector3(normal.x, normal.y, 0), normal.dot(a)))
	return planes

## The camera's view frustum, in space's local space (world space without one).
## Pass the node that holds the MultiMeshInstance3D, as transforms' cull option.
static func view_planes_3d(camera: Camera3D, space: Node3D = null) -> Array[Plane]:
	var to_local := space.global_transform.affine_inverse() if space else Transform3D.IDENTITY
	var planes: Array[Plane] = []
	for plane in camera.get_frustum():
		planes.append(to_local * plane)
	return planes

# Culling region as 4 floats per plane (normal x, y, z, d), or null if invalid.
func _cull_planes(region: Variant, flat: bool) -> Variant:
	var planes := []
	if region is Rect2 and flat:
		planes = [Plane(Vector3.LEFT, -region.position.x), Plane(Vector3.RIGHT, region.end.x),
			Plane(Vector3.DOWN, -region.position.y), Plane(Vector3.UP, region.end.y)]
	elif region is AABB and not flat:
		planes = [Plane(Vector3.LEFT, -region.position.x), Plane(Vector3.RIGHT, region.end.x),
			Plane(Vector3.DOWN, -region.position.y), Plane(Vector3.UP, region.end.y),
			Plane(Vector3.FORWARD, -region.position.z), Plane(Vector3.BACK, region.end.z)]
	elif region is Array:
		planes = region
	else:
		return null
	var out := PackedFloat32Array()
	for plane in planes:
		if not plane is Plane:
			return null
		out.append(plane.normal.x)
		out.append(plane.normal.y)
		out.append(plane.normal.z)
		out.append(plane.d)
	return out

# Full-size buffer with kept rows first, or null after recording the error.
func _transforms(key: StringName, required: Array, excluded: Array, options: Dictionary) -> Variant:
	for name in options:
		if name not in TRANSFORM_OPTIONS:
			_fail("Unknown transform option: %s" % name)
			return null
	var extra := []
	for name in ["previous", "facing", "scale", "roll"]:
		if options.has(name):
			extra.append(options[name])
	if not _db or _unknown(required + excluded + [key] + extra) or _kinds[key] not in [VEC2_F32, VEC3_F32]:
		_fail("transforms needs known columns and a VEC2_F32 or VEC3_F32 position")
		return null
	var m := _mask(required + [key] + extra)
	var ex := _mask(excluded)
	var flat: bool = _kinds[key] == VEC2_F32
	var lanes := 8 if flat else 12
	var fields := []
	for name in ["previous", "facing", "scale"]:
		fields.append(_fields[options[name]] if options.has(name) else -1)
	var alpha: Variant = options.get("alpha", 1.0)
	var margin: Variant = options.get("cull_margin", 0.0)
	if not (alpha is float or alpha is int) or not (margin is float or margin is int):
		_fail("Transform alpha and cull_margin must be numbers")
		return null
	var planes: Variant = PackedFloat32Array()
	if options.has("cull"):
		planes = _cull_planes(options.cull, flat)
		if planes == null:
			_fail("cull must be a %s or an Array of Planes" % ("Rect2" if flat else "AABB"))
			return null
	var result: Variant
	if options.has("roll"):
		result = _db.op(Op.TRANSFORMS_ROLL, m, ex, _fields[key], fields[0], fields[1], fields[2],
			_fields[options.roll], float(alpha), float(margin), planes, _array(F32, lanes * _db.op(Op.COUNT, m, ex)))
	else:
		result = _db.op(Op.TRANSFORMS_EX, m, ex, _fields[key], fields[0], fields[1], fields[2], float(alpha),
			float(margin), planes, _array(F32, lanes * _db.op(Op.COUNT, m, ex)))
	if not result is PackedFloat32Array:
		_fail("Invalid transform options: previous must match %s, facing and scale need suitable types, " % key
			+ "roll needs 3D, facing and an F32 column, alpha 0 to 1")
		return null
	_external(result.size() * 4)
	return result

# id's mask as earlier commands in this log leave it, for ids not yet in shadow.
func _origin(id: int, born: Array, doomed: Array) -> int:
	if id < 0:
		for cmd in born:
			if id <= cmd[1] and id > cmd[1] - cmd[4]:
				return cmd[3]
		return -1
	var m: int = _db.op(Op.MASK, id)
	if m >= 0:
		for sorted in doomed:
			if _has(sorted, id):
				return DOOMED
	return m

func _has(sorted: PackedInt64Array, id: int) -> bool:
	var i := sorted.bsearch(id)
	return i < sorted.size() and sorted[i] == id

# Validates the whole script log against a shadow of entity masks before
# replaying any of it. With native, the kernels' log is checked too (limit, and
# spawn capacity for both logs), so a failure leaves both unapplied.
func _commit(native := false) -> Error:
	var shadow := {}
	var spawns := 0
	var born := [] # SPAWN_MANY commands seen so far.
	var doomed := [] # Sorted ids of DESTROY_MANY commands seen so far.
	var singles := false # Bulk destroys only need lookups when per-entity commands exist.
	for cmd in _pending:
		if cmd[0] < Cmd.SPAWN_MANY:
			singles = true
			break
	for cmd in _pending:
		var id: int = cmd[1]
		match cmd[0]:
			Cmd.SPAWN_MANY:
				spawns += cmd[4]
				born.append(cmd)
				continue
			Cmd.DESTROY_MANY:
				if singles:
					var sorted: PackedInt64Array = cmd[2].duplicate()
					sorted.sort()
					doomed.append(sorted)
					for key in shadow.keys():
						if key > 0 and _has(sorted, key):
							shadow[key] = -1
				continue
			Cmd.SPAWN:
				spawns += 1
				shadow[id] = cmd[3]
				continue
		var m: int = shadow[id] if shadow.has(id) else _origin(id, born, doomed)
		if m < 0:
			if cmd[0] == Cmd.DESTROY and (shadow.has(id) or m == DOOMED):
				continue
			return _fail("Stale entity or unresolved ticket")
		match cmd[0]:
			Cmd.DESTROY: shadow[id] = -1
			Cmd.ADD: shadow[id] = m | cmd[3]
			Cmd.REMOVE: shadow[id] = m & ~cmd[3]
			Cmd.SET:
				if (m & cmd[3]) != cmd[3]:
					return _fail("Write to absent component")
	if native:
		match _db.op(Op.COMMANDS_CHECK, spawns):
			0: return _fail("Native command limit reached (%d commands and events per step)" % native_command_limit)
			-1: return _fail("Insufficient spawn capacity for this step's commands")
	elif spawns > _db.op(Op.REMAINING):
		return _fail("Insufficient spawn capacity")
	for cmd in _pending:
		var id: int = cmd[1]
		match cmd[0]:
			Cmd.SPAWN_MANY:
				var ids: Variant = _db.op(Op.SPAWN_MANY, cmd[3], cmd[4], _array(I64, cmd[4]))
				if not ids is PackedInt64Array:
					return _fail("Entity capacity exhausted")
				_ranges.append([id, ids])
				for key in cmd[2]:
					if not _db.op(Op.PUT_MANY, _fields[key], ids, cmd[2][key]):
						return _fail("Component write failed")
				continue
			Cmd.DESTROY_MANY:
				_db.op(Op.ERASE_MANY, cmd[2])
				continue
			Cmd.SPAWN:
				id = _db.op(Op.SPAWN, cmd[3])
				if id <= 0:
					return _fail("Entity capacity exhausted")
				_resolved[cmd[1]] = id
			_:
				if id < 0:
					id = resolve(id)
				match cmd[0]:
					Cmd.DESTROY:
						_db.op(Op.ERASE, id) # Does nothing if already destroyed.
						continue
					Cmd.ADD: _db.op(Op.CHANGE, id, _db.op(Op.MASK, id) | cmd[3])
					Cmd.REMOVE:
						_db.op(Op.CHANGE, id, _db.op(Op.MASK, id) & ~cmd[3])
						continue
		for key in cmd[2]:
			if not _put(id, key, cmd[2][key]):
				return _fail("Component write failed")
	return OK

func count(required: Array = [], excluded: Array = []) -> int:
	if not _db or _unknown(required + excluded):
		return 0
	return _db.op(Op.COUNT, _mask(required), _mask(excluded))

func _read(m: int, ex: int, field: int, kind: int) -> Variant:
	return _db.op(Op.READ, m, ex, field, _array(kind, _db.op(Op.COUNT, m, ex)))

func entities(required: Array = [], excluded: Array = []) -> PackedInt64Array:
	var m := _mask(required)
	var ex := _mask(excluded)
	if not _db or _unknown(required + excluded):
		return PackedInt64Array()
	var ids: PackedInt64Array = _read(m, ex, -1, I64)
	_external(ids.size() * 8)
	return ids

func column(key: StringName, required: Array = [], excluded: Array = []) -> Variant:
	var m := _mask(required + [key])
	var ex := _mask(excluded)
	if not _db or _unknown(required + excluded + [key]) or _kinds[key] == TAG:
		return null
	var values: Variant = _read(m, ex, _fields[key], _kinds[key])
	if values != null:
		_external(values.size() * WIDTH[_kinds[key]])
	return values

# Counts payload read out between steps while profiling.
func _external(bytes: int) -> void:
	if not _busy and _profiling != PROFILE_OFF:
		_external_bytes += bytes

## Values of key for each entity token in refs, in the same order: a Dictionary
## with "values" (the packed array type of key's kind) and "valid" (a
## PackedInt32Array, 1 where the token is a live entity of this world with key,
## else 0 with a zero value). Reads the world as it is now: during a step, as
## earlier systems left it. Returns an empty Dictionary on error.
func gather(refs: PackedInt64Array, key: StringName) -> Dictionary:
	if not _db or not _fields.has(key) or _kinds[key] == TAG:
		_fail("gather needs a known value column")
		return {}
	var values: Variant = _db.op(Op.GATHER, _fields[key], refs, _array(_kinds[key], refs.size()))
	if typeof(values) != PACKED[_kinds[key]]:
		_fail("Unexpected gather failure")
		return {}
	var valid: Variant = _db.op(Op.GATHER_VALID, _array(I32, refs.size()))
	return {"values": values, "valid": valid}

func set_column(key: StringName, data: Variant, required: Array = [], excluded: Array = []) -> Error:
	var m := _mask(required + [key])
	var ex := _mask(excluded)
	if not _db or _busy or _fault or m < 0 or ex < 0 or _kinds[key] == TAG:
		return _fail("Invalid bulk write")
	return OK if _db.op(Op.WRITE, m, ex, _fields[key], data) else _fail("Wrong column type or length")

func add_batch_system(label: StringName, reads: Array, writes: Array, callback: Callable,
		required: Array = [], excluded: Array = [], after: Array = []) -> Error:
	if not callback.is_valid():
		return _fail("Invalid callback")
	return _register(label, reads, writes, callback, required, excluded, after, false)

## Names of the native kernels compiled into the library.
func native_systems() -> PackedStringArray:
	var names := PackedStringArray()
	if _db:
		for i in _db.op(Op.KERNEL_COUNT):
			var name: Variant = _db.op(Op.KERNEL_NAME, i)
			if name is String: # Disabled kernels report -1.
				names.append(name)
	return names

## Binds a registered C++ kernel to columns, one per kernel term and in term order.
## Kinds and the parameter count must match the kernel's signature. Write terms are
## the system's writes for ordering purposes. See src/native.hpp.
## Kernels that query spatial grids take one grid label per declared grid, in
## order; the system then runs after those grids rebuild. Kernels with a Res
## argument take one resource key per resource term, in order. Kernels with a
## Lookup argument take one value column per lookup term, in order: columns of
## other entities they read by token. A kernel cannot look up a column it writes.
func add_native_system(label: StringName, kernel: StringName, columns: Array,
		required: Array = [], excluded: Array = [], after: Array = [],
		params := PackedFloat32Array(), grids: Array = [], resources: Array = [], commands: Array = [],
		lookups: Array = []) -> Error:
	if not _db or _frozen:
		return _fail("Invalid system definition")
	var id: int = _db.op(Op.KERNEL_FIND, String(kernel))
	if id < 0:
		match _db.op(Op.KERNEL_PROBLEM, String(kernel)):
			1: return _fail("Native kernel %s is registered more than once and disabled" % kernel)
			2: return _fail("Native kernel %s declares too many parameters" % kernel)
			3: return _fail("Native kernel %s did not fit in the registry" % kernel)
			5: return _fail("Native kernel name %s is longer than 127 bytes" % kernel)
			6: return _fail("Native kernel %s declares an invalid grid count" % kernel)
		return _fail("Unknown native kernel: " + String(kernel))
	var terms: int = _db.op(Op.KERNEL_TERMS, id)
	if columns.size() != terms:
		return _fail("%s expects %d columns, got %d" % [kernel, terms, columns.size()])
	if params.size() != _db.op(Op.KERNEL_PARAMS, id):
		return _fail("%s expects %d parameters, got %d" % [kernel, _db.op(Op.KERNEL_PARAMS, id), params.size()])
	if grids.size() != _db.op(Op.KERNEL_GRIDS, id):
		return _fail("%s expects %d grids, got %d" % [kernel, _db.op(Op.KERNEL_GRIDS, id), grids.size()])
	var grid_code := grids.size() << 32
	var order := after.duplicate()
	for j in grids.size():
		if not _grids.has(grids[j]):
			return _fail("Unknown grid: %s" % grids[j])
		var want: int = GRID_KERNELS.get(String(kernel), -1)
		if String(kernel).begins_with("impact") or String(kernel).begins_with("sweep"):
			want = VEC2_F32 if String(kernel).ends_with("_vec2") else VEC3_F32
		if want >= 0 and _kinds[_systems[grids[j]].cols[0]] != want:
			return _fail("%s needs a grid over a %s column" % [kernel, SUFFIX[want]])
		# Hit kernels tell teams apart by the grid key, so it must be their team column.
		var grid_cols: Array = _systems[grids[j]].cols
		for prefix in TEAM_TERM:
			var team_term: int = TEAM_TERM[prefix]
			if String(kernel).begins_with(prefix) and team_term < columns.size() \
					and (grid_cols.size() != 2 or grid_cols[1] != columns[team_term]):
				return _fail("%s needs a grid keyed by %s" % [kernel, columns[team_term]])
		grid_code |= _grids[grids[j]] << (8 * j)
		if grids[j] not in order:
			order.append(grids[j])
	var terms_r: int = _db.op(Op.KERNEL_RESOURCES, id)
	if resources.size() != terms_r:
		return _fail("%s expects %d resources, got %d" % [kernel, terms_r, resources.size()])
	var resource_code := terms_r << 48
	for j in terms_r:
		var term: int = _db.op(Op.KERNEL_RESOURCE, id, j)
		var key = resources[j]
		if not _resources.has(key) or _resource_kinds[key] != (term & 255) or resources.count(key) != 1:
			return _fail("%s resource %d needs a distinct %s resource" % [kernel, j, SUFFIX.get(term & 255, str(term & 255))])
		resource_code |= _resources[key] << (6 * j)
	var reads := []
	var writes := []
	var code := terms << 48
	for j in terms:
		var key = columns[j]
		var term: int = _db.op(Op.KERNEL_TERM, id, j)
		if not _fields.has(key) or _kinds[key] != (term & 255):
			return _fail("%s term %d needs a %s column" % [kernel, j, SUFFIX.get(term & 255, str(term & 255))])
		if (term & 256) != 0:
			writes.append(key)
		else:
			reads.append(key)
		code |= _fields[key] << (6 * j)
	var terms_l: int = _db.op(Op.KERNEL_LOOKUPS, id)
	if lookups.size() != terms_l:
		return _fail("%s expects %d lookup columns, got %d" % [kernel, terms_l, lookups.size()])
	var lookup_code := terms_l << 48
	for j in terms_l:
		var want: int = _db.op(Op.KERNEL_LOOKUP, id, j)
		var key = lookups[j]
		if _kinds.get(key, -1) != want:
			return _fail("%s lookup %d needs a %s column" % [kernel, j, GATHER_SUFFIX.get(want, str(want))])
		if key in writes:
			return _fail("%s cannot look up %s, which it writes; look up a copy such as a previous value" % [kernel, key])
		lookup_code |= _fields[key] << (6 * j)
	# Command slots are the only native state a system allocates, so bind them last.
	if not _can_register(label, reads, writes, required, excluded):
		return ERR_INVALID_DATA
	var command_code := _bind_commands(id, kernel, commands)
	if command_code < 0:
		return ERR_INVALID_DATA
	var status := _register(label, reads, writes, Callable(), required, excluded, order, true)
	if status == OK:
		_systems[label].merge({"kernel": id, "fields": code, "grids": grid_code, "resources": resource_code,
			"commands": command_code, "params": params.duplicate(), "lookups": lookup_code if terms_l else -1,
			"grid_labels": grids.duplicate(), "records": _db.op(Op.KERNEL_RECORDS, id) == 1})
	return status

# Binds one entry of commands per command slot the kernel declares, in order:
# Spawn: [prefab, column...] (or the prefab alone when it takes no values);
# Event: an event channel; Tag: a TAG column; Field: a value column.
# Returns base | count << 32, or -1 after _fail.
func _bind_commands(id: int, kernel: StringName, commands: Array) -> int:
	var slots: int = _db.op(Op.COMMAND_SLOTS, id)
	if commands.size() != slots:
		_fail("%s expects %d command slots, got %d" % [kernel, slots, commands.size()])
		return -1
	var bindings := []
	for j in slots:
		var code: int = _db.op(Op.COMMAND_SLOT, id, j)
		var kind := code & 15
		var n := (code >> 4) & 15
		var item = commands[j]
		var target := -1
		var fields := 0
		var ok := false
		match kind:
			SPAWN_SLOT:
				var parts: Array = item if item is Array else [item]
				ok = not parts.is_empty() and _prefabs.has(parts[0]) and parts.size() == n + 1
				if ok:
					target = _prefabs[parts[0]][0]
					fields = n << 48
					for t in n:
						var key = parts[t + 1]
						var want := (code >> (8 + 3 * t)) & 7
						if _kinds.get(key, -1) != want or parts.slice(1).count(key) != 1 or (_prefabs[parts[0]][1] & (1 << _fields[key])) == 0:
							ok = false
							break
						fields |= _fields[key] << (6 * t)
				if not ok:
					_fail("%s command %d needs a prefab and %d of its value columns, typed %s" % [kernel, j, n,
						", ".join(range(n).map(func(t): return SUFFIX.get((code >> (8 + 3 * t)) & 7, "int")))])
			EVENT_SLOT:
				ok = _channels.has(item) and _channels[item][2].size() == n
				for t in n:
					ok = ok and _channels[item][2][t] == (code >> (8 + 3 * t)) & 7
				if ok:
					target = _channels[item][0]
				else:
					_fail("%s command %d needs an event channel with %d matching fields" % [kernel, j, n])
			TAG_SLOT:
				ok = _kinds.get(item, -1) == TAG
				if ok:
					target = _fields[item]
				else:
					_fail("%s command %d needs a TAG column" % [kernel, j])
			FIELD_SLOT:
				ok = _kinds.get(item, -1) == (code >> 8) & 7
				if ok:
					target = _fields[item]
				else:
					_fail("%s command %d needs a %s column" % [kernel, j, SUFFIX.get((code >> 8) & 7, "int")])
		if not ok:
			return -1
		bindings.append([kind, target, fields])
	if _bound_slots + slots > MAX_BOUND_SLOTS:
		_fail("Too many command slots")
		return -1
	var base := 0
	for j in slots:
		var slot: int = _db.op(Op.SLOT_BIND, bindings[j][0], bindings[j][1], bindings[j][2])
		if slot < 0:
			_fail("Unexpected command slot failure")
			return -1
		if j == 0:
			base = slot
	_bound_slots += slots
	return base | (slots << 32)

## Defines a prefab that native kernels can spawn: data maps each component to
## its starting value, or to null for a tag or a zero value. A kernel's Spawn
## slot then sets the columns it binds. Up to 1024 prefabs, before freeze.
func define_prefab(key: StringName, data: Dictionary) -> Error:
	if _frozen or not _db or key.is_empty() or _prefabs.has(key) or data.is_empty() or _unknown(data.keys()):
		return _fail("Invalid prefab definition or world already frozen")
	for field in data:
		if data[field] != null and (_kinds[field] == TAG or not _valid_value(field, data[field])):
			return _fail("Invalid prefab value for " + str(field))
	var bits := _mask(data.keys())
	var index: int = _db.op(Op.PREFAB_DEFINE, bits)
	if index < 0:
		return _fail("Invalid prefab or too many prefabs")
	for field in data:
		if data[field] != null:
			var value := _array(_kinds[field], 1)
			value[0] = data[field]
			if not _db.op(Op.PREFAB_VALUE, index, _fields[field], value):
				return _fail("Invalid prefab value for " + str(field))
	_prefabs[key] = [index, bits]
	return OK

## Defines an event channel that native kernels emit rows to: fields maps names
## to kinds (I32, I64, F32, VEC2_F32 or VEC3_F32), 1 to 8 of them, in the order
## the kernel's Event<...> lists them. Up to 256 channels, before freeze.
func define_event(key: StringName, fields: Dictionary) -> Error:
	if _frozen or not _db or key.is_empty() or _channels.has(key) or fields.is_empty() or fields.size() > 8:
		return _fail("Invalid event definition or world already frozen")
	var kinds := []
	var code := fields.size() << 48
	for name in fields:
		var kind = fields[name]
		if not kind is int or kind < I32 or kind > VEC3_F32:
			return _fail("Invalid event field kind for " + str(name))
		code |= kind << (6 * kinds.size())
		kinds.append(kind)
	var index: int = _db.op(Op.CHANNEL_DEFINE, code)
	if index < 0:
		return _fail("Too many event channels")
	_channels[key] = [index, fields.keys(), kinds]
	return OK

## Rows native kernels emitted to the channel during the last completed step,
## as a Dictionary of field name -> packed array, in emission order. They stay
## readable until the next step completes, including from script systems.
func events(key: StringName) -> Dictionary:
	if not _db or not _channels.has(key):
		_fail("Unknown event channel: %s" % key)
		return {}
	var channel: Array = _channels[key]
	var rows: int = _db.op(Op.EVENT_ROWS, channel[0])
	var result := {}
	for j in channel[1].size():
		result[channel[1][j]] = _db.op(Op.EVENT_COLUMN, channel[0], j, _array(channel[2][j], rows))
		_external(rows * WIDTH[channel[2][j]])
	return result

## Number of rows the channel holds from the last completed step.
func event_count(key: StringName) -> int:
	if not _db or not _channels.has(key):
		return 0
	return _db.op(Op.EVENT_ROWS, _channels[key][0])

## Defines a world resource: one value of kind I32, I64, F32, VEC2_F32 or VEC3_F32
## shared by the whole world, such as arena bounds or a team's score. It starts
## at zero, or at value. Native kernels bind resources by key; scripts use
## get_resource and set_resource at any time. Up to 64 per world, before freeze.
func define_resource(key: StringName, kind: int, value: Variant = null) -> Error:
	if _frozen or not _db or key.is_empty() or kind < I32 or kind > VEC3_F32:
		return _fail("Invalid resource definition or world already frozen")
	if value != null and not _valid_kind(kind, value):
		return _fail("Resource %s needs a %s value" % [key, ["", "I32", "I64", "F32", "Vector2", "Vector3"][kind]])
	if _resources.has(key):
		if _resource_kinds[key] != kind:
			return _fail("Conflicting resource type: %s" % key)
	else:
		var i: int = _db.op(Op.RESOURCE_DEFINE, kind)
		if i < 0:
			return _fail("Maximum 64 resources")
		_resources[key] = i
		_resource_kinds[key] = kind
	return OK if value == null else set_resource(key, value)

## The resource's current value, or null for an unknown key.
func get_resource(key: StringName) -> Variant:
	if not _db or not _resources.has(key):
		_fail("Unknown resource: %s" % key)
		return null
	var one: Variant = _db.op(Op.RESOURCE_GET, _resources[key], _array(_resource_kinds[key], 1))
	return one[0]

## Sets a resource immediately. Systems that run later in the same step see it.
func set_resource(key: StringName, value: Variant) -> Error:
	if not _db or not _resources.has(key):
		return _fail("Unknown resource: %s" % key)
	var kind: int = _resource_kinds[key]
	if not _valid_kind(kind, value):
		return _fail("Resource %s needs a %s value" % [key, ["", "I32", "I64", "F32", "Vector2", "Vector3"][kind]])
	var one: Variant = _array(kind, 1)
	one[0] = value
	return OK if _db.op(Op.RESOURCE_SET, _resources[key], one) else _fail("Unexpected resource write failure")

## Keeps pos inside [low, high] (VEC2_F32 or VEC3_F32 resources of pos's type)
## by reflecting position and velocity at the walls, natively.
func add_bounce(label: StringName, pos: StringName, velocity: StringName, low: StringName, high: StringName,
		required: Array = [], excluded: Array = [], after: Array = []) -> Error:
	if _kinds.get(pos, -1) not in [VEC2_F32, VEC3_F32] or _kinds.get(pos) != _kinds.get(velocity):
		return _fail("Bounce requires matching VEC2_F32 or VEC3_F32 columns")
	return add_native_system(label, "bounce_" + SUFFIX[_kinds[pos]], [pos, velocity], required, excluded, after,
		PackedFloat32Array(), [], [low, high])

## Counts an F32 lifetime column down in seconds and destroys each entity at
## the end of the step in which it reaches zero.
func add_expire(label: StringName, life: StringName, required: Array = [], excluded: Array = [],
		after: Array = []) -> Error:
	return add_native_system(label, "expire", [life], required, excluded, after)

## Fires a prefab along each entity's velocity every interval seconds, at speed.
## cooldown is an F32 column; the prefab must have pos and velocity, which the
## shot sets. Entities at rest hold fire.
func add_fire(label: StringName, cooldown: StringName, pos: StringName, velocity: StringName,
		prefab: StringName, interval: float, speed: float, required: Array = [], excluded: Array = [],
		after: Array = []) -> Error:
	if _kinds.get(pos, -1) not in [VEC2_F32, VEC3_F32] or _kinds.get(pos) != _kinds.get(velocity):
		return _fail("Fire requires matching VEC2_F32 or VEC3_F32 columns")
	return add_native_system(label, "fire_" + SUFFIX[_kinds[pos]], [cooldown, pos, velocity], required, excluded,
		after, PackedFloat32Array([interval, speed]), [], [], [[prefab, pos, velocity]])

## Projectiles hit the nearest entity of another team in grid within radius:
## they subtract damage (F32) from its health (F32), emit their position on the
## event channel (one VEC2_F32 or VEC3_F32 field) and are destroyed at the end
## of the step. team is the projectiles' I32 column; grid must be keyed by team.
func add_hits(label: StringName, pos: StringName, damage: StringName, team: StringName, grid: StringName,
		health: StringName, event: StringName, radius: float, required: Array = [], excluded: Array = [],
		after: Array = []) -> Error:
	if _kinds.get(pos, -1) not in [VEC2_F32, VEC3_F32]:
		return _fail("Hits require a VEC2_F32 or VEC3_F32 position")
	var targets: Dictionary = _systems.get(grid, {})
	if not targets.has("grid") or targets.cols.size() != 2 or targets.cols[1] != team \
			or _kinds[targets.cols[0]] != _kinds[pos]:
		return _fail("Hits need a grid over a %s column keyed by %s" % [SUFFIX[_kinds[pos]], team])
	return add_native_system(label, "hit_" + SUFFIX[_kinds[pos]], [pos, damage, team], required, excluded,
		after, PackedFloat32Array([radius]), [grid], [], [health, event])

## One resolver for a projectile family over 1 to 4 target classes. Each
## projectile hits at most one target in all of them together, so a shot near
## two classes no longer damages both. targets lists [grid, health, radius] per
## class: a grid over pos's kind keyed by team, the F32 column that class loses
## damage from, and its hit radius. policy picks the winner: IMPACT_NEAREST, the
## lowest center distance (as add_hits does within one class), or
## IMPACT_DEEPEST, the lowest distance relative to that class's radius. Ties go
## to the lower entity token, then the earlier class. The projectile emits its
## position on event (one field of pos's kind) and is destroyed at the end of
## the step. Separate shots at one target add up.
func add_impacts(label: StringName, pos: StringName, damage: StringName, team: StringName, targets: Array,
		event: StringName, required: Array = [], excluded: Array = [], after: Array = [],
		policy: int = IMPACT_NEAREST) -> Error:
	if policy != IMPACT_NEAREST and policy != IMPACT_DEEPEST:
		return _fail("Impact policy must be IMPACT_NEAREST or IMPACT_DEEPEST")
	var params := PackedFloat32Array([float(policy)])
	var bound := _target_classes(pos, team, targets, event, params)
	if bound.is_empty():
		return ERR_INVALID_DATA
	return add_native_system(label, "impact%d_%s" % [targets.size(), SUFFIX[_kinds[pos]]], [pos, damage, team],
		required, excluded, after, params, bound[0], [], bound[1])

## Continuous version of add_impacts: over each step a projectile moves
## pos + velocity * t and each target its own velocity (from the same column;
## a target without it counts as at rest), and the projectile hits the target
## it reaches first, even if it would pass through it between steps. Starting
## inside counts as time 0; ties go to the lower token, then the earlier class.
## The event reports the contact position. Grids must be rebuilt before
## movement, and max_target_speed must bound every target's speed. Changes hit
## rates compared with add_impacts, by design.
func add_sweeps(label: StringName, pos: StringName, velocity: StringName, damage: StringName, team: StringName,
		targets: Array, event: StringName, max_target_speed: float, required: Array = [], excluded: Array = [],
		after: Array = []) -> Error:
	if _kinds.get(velocity, -1) != _kinds.get(pos, -2):
		return _fail("Sweeps need a velocity column of the position's kind")
	if not is_finite(max_target_speed) or max_target_speed < 0:
		return _fail("max_target_speed must be finite and not negative")
	var params := PackedFloat32Array([max_target_speed])
	var bound := _target_classes(pos, team, targets, event, params)
	if bound.is_empty():
		return ERR_INVALID_DATA
	return add_native_system(label, "sweep%d_%s" % [targets.size(), SUFFIX[_kinds[pos]]],
		[pos, velocity, damage, team], required, excluded, after, params, bound[0], [], bound[1], [velocity])

# Validates [grid, health, radius] per target class and appends the radii to
# params. Returns [grid labels, command bindings], or [] after _fail.
func _target_classes(pos: StringName, team: StringName, targets: Array, event: StringName,
		params: PackedFloat32Array) -> Array:
	if _kinds.get(pos, -1) not in [VEC2_F32, VEC3_F32] or _kinds.get(team, -1) != I32:
		_fail("Impacts need a VEC2_F32 or VEC3_F32 position and an I32 team")
		return []
	if targets.is_empty() or targets.size() > 4:
		_fail("Impacts take 1 to 4 target classes")
		return []
	var grids := []
	var commands := []
	for target in targets:
		if not target is Array or target.size() != 3:
			_fail("Each target class is [grid, health, radius]")
			return []
		var grid = target[0]
		var radius = target[2]
		var info: Dictionary = _systems.get(grid, {})
		if not info.has("grid") or info.cols.size() != 2 or info.cols[1] != team or _kinds[info.cols[0]] != _kinds[pos]:
			_fail("Target grid %s must index %s positions keyed by %s" % [grid, SUFFIX[_kinds[pos]], team])
			return []
		if _kinds.get(target[1], -1) != F32:
			_fail("Target health %s must be an F32 column" % target[1])
			return []
		if not (radius is float or radius is int) or not is_finite(radius) or radius <= 0:
			_fail("Target radius for %s must be finite and positive" % grid)
			return []
		grids.append(grid)
		commands.append(target[1])
		params.append(float(radius))
	if not _channels.has(event) or _channels[event][2] != [_kinds[pos]]:
		_fail("Impact event %s needs exactly one %s field" % [event, SUFFIX[_kinds[pos]]])
		return []
	commands.append(event)
	return [grids, commands]

## Copies source (any value column) of the entity each row's I64 ref names into
## out, of the same kind, and sets the I32 valid column to 1, or to 0 with a
## zero value when the token is stale or the entity lacks source. Reads source
## as earlier systems in this step left it, so it cannot write source itself.
func add_gather(label: StringName, ref: StringName, source: StringName, out: StringName, valid: StringName,
		required: Array = [], excluded: Array = [], after: Array = []) -> Error:
	if _kinds.get(ref, -1) != I64 or _kinds.get(valid, -1) != I32 or not GATHER_SUFFIX.has(_kinds.get(source, -1)) \
			or _kinds.get(out, -1) != _kinds.get(source, -1) or out == source:
		return _fail("Gather needs an I64 reference, an output column of the source's kind and an I32 validity column")
	return add_native_system(label, "gather_" + GATHER_SUFFIX[_kinds[source]], [ref, out, valid], required,
		excluded, after, PackedFloat32Array(), [], [], [], [source])

## Destroys each entity whose F32 health is at or below zero at the end of the
## step, emitting its position on the event channel. With velocity, the event
## channel has three fields instead, an I64 token, the position and the
## velocity, all captured before destruction: the token is stale once read.
func add_deaths(label: StringName, health: StringName, pos: StringName, event: StringName,
		required: Array = [], excluded: Array = [], after: Array = [], velocity: StringName = &"") -> Error:
	if _kinds.get(pos, -1) not in [VEC2_F32, VEC3_F32]:
		return _fail("Deaths require a VEC2_F32 or VEC3_F32 position")
	if not velocity.is_empty():
		if _kinds.get(velocity, -1) != _kinds[pos]:
			return _fail("Death velocity must match the position's kind")
		return add_native_system(label, "die_full_" + SUFFIX[_kinds[pos]], [health, pos, velocity], required,
			excluded, after, PackedFloat32Array(), [], [], [event])
	return add_native_system(label, "die_" + SUFFIX[_kinds[pos]], [health, pos], required, excluded, after,
		PackedFloat32Array(), [], [], [event])

## Spatial grid over a VEC2_F32 or VEC3_F32 column, rebuilt natively as a system
## of its own each step. Rows need pos (and key, when given) plus required and
## none of excluded. cell is the cell edge length; about the usual query radius
## works well. key names an optional I32 column, such as a team, that queries can
## filter on. The grid is a snapshot: positions are those of its last rebuild.
func add_grid(label: StringName, pos: StringName, cell: float, required: Array = [],
		excluded: Array = [], after: Array = [], key: StringName = &"") -> Error:
	if not _db or _frozen or _systems.has(label) or _grids.size() >= 16:
		return _fail("Invalid grid definition")
	if _kinds.get(pos, -1) not in [VEC2_F32, VEC3_F32]:
		return _fail("Grid position must be a VEC2_F32 or VEC3_F32 column")
	if not key.is_empty() and _kinds.get(key, -1) != I32:
		return _fail("Grid key must be an I32 column")
	if not is_finite(cell) or cell <= 0:
		return _fail("Grid cell size must be positive")
	var keys := [pos] if key.is_empty() else [pos, key]
	if _unknown(required + excluded) or not _can_register(label, keys, [], required, excluded):
		return _fail("Invalid grid definition")
	var index: int = _db.op(Op.GRID_DEFINE, _fields[pos], _fields[key] if not key.is_empty() else -1,
		_mask(required + keys), _mask(excluded), cell)
	if index < 0:
		return _fail("Invalid grid definition")
	var status := _register(label, keys, [], Callable(), required, excluded, after, true)
	if status == OK:
		_grids[label] = index
		_systems[label]["grid"] = index
	return status

## Rebuilds a grid now, for queries outside a step, such as right after spawning.
func update_grid(label: StringName) -> Error:
	if not _db or not _grids.has(label):
		return _fail("Unknown grid: %s" % label)
	return OK if _db.op(Op.GRID_BUILD, _grids[label]) >= 0 else _fail("Grid rebuild failed")

## Entities within radius of point (Vector2 for a 2D grid, Vector3 for 3D) in the
## grid's last rebuild, nearest first, ties by id. Destroyed entities are left
## out. Options: limit (keep the nearest n), key (only that key value) or
## other_key (only other key values), for grids with a key column.
func nearby(label: StringName, point: Variant, radius: float, options: Dictionary = {}) -> PackedInt64Array:
	if not _db or not _grids.has(label):
		_fail("Unknown grid: %s" % label)
		return PackedInt64Array()
	for name in options:
		if name not in NEARBY_OPTIONS or not options[name] is int:
			_fail("Invalid nearby option: %s" % name)
			return PackedInt64Array()
	if options.has("key") and options.has("other_key"):
		_fail("Use key or other_key, not both")
		return PackedInt64Array()
	var flat: bool = _kinds[_systems[label].cols[0]] == VEC2_F32
	if not (point is Vector2 if flat else point is Vector3):
		_fail("Grid %s needs a %s point" % [label, "Vector2" if flat else "Vector3"])
		return PackedInt64Array()
	var at := Vector3(point.x, point.y, 0) if flat else point as Vector3
	var mode := 1 if options.has("key") else (2 if options.has("other_key") else 0)
	var n: int = _db.op(Op.GRID_QUERY, _grids[label], mode, options.get("key", options.get("other_key", 0)),
		options.get("limit", 0), at, radius)
	if n < 0:
		_fail("Grid %s query failed: not built yet, or an invalid limit, key or radius" % label)
		return PackedInt64Array()
	return _db.op(Op.GRID_TAKE, _array(I64, n))

## Linear movement, p += v * dt, for matching F32, VEC2_F32 or VEC3_F32 columns.
func add_movement(label: StringName, pos: StringName, velocity: StringName,
		required: Array = [], excluded: Array = [], after: Array = []) -> Error:
	if _kinds.get(pos, -1) < F32 or _kinds.get(pos) != _kinds.get(velocity):
		return _fail("Movement requires matching floating-point columns")
	return add_native_system(label, "move_" + SUFFIX[_kinds[pos]], [pos, velocity], required, excluded, after)

## Copies source into target each step, for example to keep last tick's position
## for transforms(..., {"previous": target}). Register it before systems that
## change source, or order them after it.
func add_copy(label: StringName, target: StringName, source: StringName,
		required: Array = [], excluded: Array = [], after: Array = []) -> Error:
	if _kinds.get(target, -1) < F32 or _kinds.get(target) != _kinds.get(source):
		return _fail("Copy requires matching floating-point columns")
	return add_native_system(label, "copy_" + SUFFIX[_kinds[target]], [target, source], required, excluded, after)

## Symplectic Euler, unit spring about the origin. Writes both columns.
func add_orbit(label: StringName, pos: StringName, velocity: StringName,
		required: Array = [], excluded: Array = [], after: Array = []) -> Error:
	if _kinds.get(pos, -1) < F32 or _kinds.get(pos) != _kinds.get(velocity):
		return _fail("Orbit requires matching floating-point columns")
	return add_native_system(label, "orbit_" + SUFFIX[_kinds[pos]], [pos, velocity], required, excluded, after)

# Whether _register would accept this system, without registering it.
func _can_register(label: StringName, reads: Array, writes: Array, required: Array, excluded: Array) -> bool:
	var columns := reads + writes
	var m := _mask(columns + required)
	var ex := _mask(excluded)
	if not _db or _frozen or label.is_empty() or _systems.has(label) or m < 0 or ex < 0 or (m & ex):
		_fail("Invalid system definition")
		return false
	for key in columns:
		if columns.count(key) != 1 or _kinds[key] == TAG:
			_fail("Columns must be distinct values")
			return false
	return true

func _register(label: StringName, reads: Array, writes: Array, callback: Callable,
		required: Array, excluded: Array, after: Array, native: bool) -> Error:
	if not _can_register(label, reads, writes, required, excluded):
		return ERR_INVALID_DATA
	var columns := reads + writes
	var m := _mask(columns + required)
	var ex := _mask(excluded)
	_systems[label] = {"label": label, "cols": columns, "writes": writes.duplicate(),
		"callback": callback, "mask": m, "ex": ex, "after": after.duplicate(), "native": native,
		"period": 1, "phase": 0, "accumulate": true, "enabled": true, "elapsed": 0.0, "slot": -1}
	return OK

## Runs a system only on ticks where tick % period == phase (tick counts
## completed steps from 0), before freeze. The dependency order stays the same;
## a skipped system gathers nothing and leaves the columns it writes as they
## were. With accumulate, it receives the simulation time elapsed since it last
## ran (or since freeze or being enabled again), summed over the skipped steps,
## including slower or faster ones; without, only the current step's delta.
## Grids and native systems that record commands or events (spawns, destroys,
## field changes, hits, deaths) always run every step. Spread a heavy rule over
## ticks with several systems on fixed cohort tags and phases 0 to period - 1,
## rather than retagging entities every step.
func schedule(label: StringName, period: int, phase: int = 0, accumulate: bool = true) -> Error:
	if _frozen or not _systems.has(label):
		return _fail("Schedule a known system before freeze")
	var sys: Dictionary = _systems[label]
	if period < 1 or phase < 0 or phase >= period:
		return _fail("Schedule needs period >= 1 and 0 <= phase < period")
	if period > 1 and (sys.has("grid") or sys.get("records", false)):
		return _fail("%s rebuilds a grid or records commands, so it runs every step" % label)
	sys.period = period
	sys.phase = phase
	sys.accumulate = accumulate
	return OK

## Turns a system on or off between steps, before or after freeze. A disabled
## system is skipped like an unscheduled tick; enabling it again starts a fresh
## interval, without catching up. A grid that an enabled native system queries
## cannot be disabled, nor such a system enabled while its grid is off.
## Script systems that call nearby() on a disabled grid see its last rebuild.
func set_enabled(label: StringName, enabled: bool) -> Error:
	if not _db or _busy or not _systems.has(label):
		return _fail("set_enabled needs a known system, outside a step")
	var sys: Dictionary = _systems[label]
	if sys.enabled == enabled:
		return OK
	if sys.has("grid") and not enabled:
		for other in _systems.values():
			if other.enabled and label in other.get("grid_labels", []):
				return _fail("Grid %s is queried by enabled system %s" % [label, other.label])
	if enabled:
		for grid in sys.get("grid_labels", []):
			if not _systems[grid].enabled:
				return _fail("%s queries disabled grid %s" % [label, grid])
	sys.enabled = enabled
	sys.elapsed = 0.0
	return OK

func is_enabled(label: StringName) -> bool:
	return _systems.has(label) and _systems[label].enabled

## Whether the system ran in the step in progress (so far) or, between steps,
## in the last completed one. Useful for a consumer of a scheduled producer.
func ran(label: StringName) -> bool:
	if not _systems.has(label) or _systems[label].slot < 0:
		return false
	return _ran[_systems[label].slot] == 1

## Profiling between steps: PROFILE_OFF, PROFILE_COUNTERS (rows, bytes, queries,
## commands) or PROFILE_TIMED (also microseconds). It never changes results.
func set_profiling(mode: int) -> Error:
	if not _db or _busy or mode < PROFILE_OFF or mode > PROFILE_TIMED:
		return _fail("Profiling mode must be PROFILE_OFF, PROFILE_COUNTERS or PROFILE_TIMED, outside a step")
	if not _db.op(Op.PROFILE_MODE, mode):
		return _fail("Unexpected profiling failure")
	if mode == PROFILE_OFF:
		_external_bytes = 0
	_profiling = mode
	return OK

func profiling() -> int:
	return _profiling

## Counters of the last step that completed while profiling was on, or an empty
## Dictionary. A failed step never replaces it. Keys:
##   tick, mode, step_us, commit_us (script and native command replay),
##   script_commands, native_records (commands and event rows applied),
##   external_bytes (payload read by column, entities, transforms, draw and
##   events between the previous step and this one, allocation overhead excluded),
##   systems: one Dictionary per system in run order with label, kind ("grid",
##     "native" or "script") and PROFILE_FIELDS. elapsed_us is measured around
##     the whole system; native_us is the time inside the extension for native
##     kernels and grid rebuilds; script systems split elapsed_us into gather_us,
##     callback_us and scatter_us. query_us and queries count nearby() calls the
##     callbacks made: that time is already inside callback_us, never added twice.
##     Times are 0 in PROFILE_COUNTERS mode.
##   grids: label -> GRID_PROFILE_FIELDS. queries includes native kernel queries
##     and script_queries; eligible and returned count script results after key
##     and liveness filtering and after limit; a retry at a wider radius counts
##     as another query.
func profile() -> Dictionary:
	if _last.is_empty():
		return {}
	var counters: PackedInt64Array = _last.systems
	var systems := []
	for sys in _order:
		var entry := {"label": sys.label,
			"kind": "grid" if sys.has("grid") else ("native" if sys.native else "script")}
		for f in P_COUNT:
			entry[PROFILE_FIELDS[f]] = counters[sys.slot * P_COUNT + f]
		entry.ran = entry.ran == 1
		systems.append(entry)
	var grids := {}
	for label in _grids:
		var row := {}
		for f in GRID_PROFILE_FIELDS.size():
			row[GRID_PROFILE_FIELDS[f]] = _last.grids[_grids[label] * GRID_PROFILE_FIELDS.size() + f]
		grids[label] = row
	return {"tick": _last.tick, "mode": _last.mode, "step_us": _last.step_us, "commit_us": _last.commit_us,
		"script_commands": _last.script_commands, "native_records": _last.native_records,
		"external_bytes": _last.external_bytes, "systems": systems, "grids": grids}

func freeze() -> Error:
	if not _db or _busy or _fault:
		return _fail("Cannot freeze")
	if _frozen:
		return OK
	var done := {}
	_order.clear()
	while done.size() < _systems.size():
		var previous := done.size()
		for label in _systems:
			var sys: Dictionary = _systems[label]
			if not done.has(label) and done.has_all(sys.after):
				_order.append(sys)
				done[label] = true
				break
		if previous == done.size():
			return _fail("Dependency cycle or unknown predecessor")
	# Fixed profiling and ran() slots, in run order.
	for i in _order.size():
		_order[i].slot = i
	_ran.resize(_order.size())
	_ran.fill(0)
	_prof.resize(_order.size() * P_COUNT)
	_prof_grids.resize(_grids.size() * GRID_PROFILE_FIELDS.size())
	_db.op(Op.COMMAND_LIMIT, maxi(native_command_limit, 1))
	_frozen = true
	return OK

func post(event: Dictionary) -> Error:
	if not _busy or _outbox.size() >= event_limit:
		return _fail("Events require an active system and space")
	_outbox.append(event.duplicate(true))
	return OK

func take_events() -> Array:
	if _busy:
		_fail("Cannot consume during a step")
		return []
	var result := _events
	_events = []
	return result

func _script(sys: Dictionary, dt: float) -> Error:
	var n: int = _db.op(Op.COUNT, sys.mask, sys.ex)
	if batch_size < 1:
		return _fail("Invalid batch size")
	if n == 0:
		return OK
	var bytes := 8
	for key in sys.cols:
		bytes += WIDTH[_kinds[key]]
	for key in sys.writes:
		bytes += WIDTH[_kinds[key]]
	if n * bytes > scratch_limit:
		return _fail("System scratch limit exceeded")
	var timed := _profiling == PROFILE_TIMED
	var t0 := Time.get_ticks_usec() if timed else 0
	var ids: PackedInt64Array = _read(sys.mask, sys.ex, -1, I64)
	var columns := {}
	var staged := {}
	for key in sys.cols:
		columns[key] = _read(sys.mask, sys.ex, _fields[key], _kinds[key])
	for key in sys.writes:
		staged[key] = _array(_kinds[key], 0)
		staged_bytes += n * WIDTH[_kinds[key]]
	var base: int = sys.slot * P_COUNT
	var before := callbacks
	if _profiling != PROFILE_OFF:
		_prof[base + P_ROWS] = n
		_prof[base + P_ID_BYTES] = n * 8
		for key in sys.cols:
			_prof[base + P_GATHER_BYTES] += n * WIDTH[_kinds[key]]
		for key in sys.writes:
			_prof[base + P_STAGED_BYTES] += n * WIDTH[_kinds[key]]
	var t1 := Time.get_ticks_usec() if timed else 0
	var stride := batch_size
	for start in range(0, n, stride):
		var stop := mini(start + stride, n)
		var inputs := {}
		for key in sys.cols:
			inputs[key] = columns[key].slice(start, stop)
		var batch := Batch.new(inputs, sys.writes, ids.slice(start, stop), staged)
		callbacks += 1
		var status: Variant = sys.callback.call(batch, dt) if sys.callback.is_valid() else null
		var reason := batch._finish()
		if _fault or not reason.is_empty() or not status is int or status != OK:
			return _fail("Rows %d..%d: %s" % [start,stop,_error if _fault else (reason if reason else "Callback failed")])
	var t2 := Time.get_ticks_usec() if timed else 0
	# Check every column before writing any, so a failure leaves the world untouched.
	for key in sys.writes:
		if staged[key].size() != n:
			return _fail("Staged output length mismatch: " + String(key))
	for key in sys.writes:
		if not _db.op(Op.WRITE, sys.mask, sys.ex, _fields[key], staged[key]):
			return _fail("Unexpected scatter failure")
	if _profiling != PROFILE_OFF:
		_prof[base + P_CALLBACKS] = callbacks - before
		if timed:
			_prof[base + P_GATHER_US] = t1 - t0
			_prof[base + P_CALLBACK_US] = t2 - t1
			_prof[base + P_SCATTER_US] = Time.get_ticks_usec() - t2
	return OK

# Whether sys runs in the step in progress, and the delta it receives.
func _due(sys: Dictionary, dt: float) -> Variant:
	if not sys.enabled:
		return null
	if sys.period == 1:
		return dt
	sys.elapsed += dt
	if tick % sys.period != sys.phase:
		return null
	var given: float = sys.elapsed if sys.accumulate else dt
	sys.elapsed = 0.0
	return given

func step(dt: float) -> Error:
	if not _db or not _frozen or _busy or _fault or not is_finite(dt) or dt < 0 or batch_size < 1:
		return _fail("World not ready, invalid delta or reentrant step")
	_busy = true
	_error = ""
	_resolved.clear()
	_ranges.clear()
	callbacks = 0
	staged_bytes = 0
	var counting := _profiling != PROFILE_OFF
	var timed := _profiling == PROFILE_TIMED
	var t_step := Time.get_ticks_usec() if timed else 0
	var native_records := 0
	if counting:
		_prof.fill(0)
		# Drop anything counted between steps, such as queries from _process.
		_db.op(Op.PROFILE_CALL, _array(I64, 5))
		for g in _grids.size():
			_db.op(Op.PROFILE_GRID, g, _array(I64, GRID_PROFILE_FIELDS.size()))
	_ran.fill(0)
	for sys in _order:
		var given: Variant = _due(sys, dt)
		if given == null:
			continue
		_ran[sys.slot] = 1
		var t0 := Time.get_ticks_usec() if timed else 0
		if sys.has("grid"):
			var built: int = _db.op(Op.GRID_BUILD, sys.grid)
			if built < 0:
				_fail("Grid rebuild failed")
			elif counting:
				_prof[sys.slot * P_COUNT + P_ROWS] = built
		elif sys.native:
			var ok: bool
			if sys.lookups < 0:
				ok = bool(_db.op(Op.KERNEL_RUN, sys.kernel, sys.mask, sys.ex, sys.fields, sys.grids, sys.resources,
					sys.commands, given, sys.params))
			else:
				ok = bool(_db.op(Op.KERNEL_RUN_LOOKUP, sys.kernel, sys.mask, sys.ex, sys.fields, sys.grids, sys.resources,
					sys.commands, sys.lookups, given, sys.params))
			if not ok:
				_fail("Native kernel rejected its binding")
		else:
			_script(sys, given)
		if counting:
			var base: int = sys.slot * P_COUNT
			_prof[base + P_RAN] = 1
			if timed:
				_prof[base + P_ELAPSED] = Time.get_ticks_usec() - t0
			if not sys.has("grid"):
				var call: PackedInt64Array = _db.op(Op.PROFILE_CALL, _array(I64, 5))
				if sys.native:
					_prof[base + P_ROWS] = call[0]
					_prof[base + P_NATIVE] = call[1] / 1000
					_prof[base + P_RECORDS] = call[2]
					native_records += call[2]
				else:
					_prof[base + P_QUERIES] = call[3]
					_prof[base + P_QUERY_US] = call[4] / 1000
		if _fault:
			_error = String(sys.label) + ": " + _error
			break
	var t_commit := Time.get_ticks_usec() if timed else 0
	var script_commands := _queued
	if not _fault:
		_commit(true)
	# Native commands apply after the script log, in the order kernels recorded them.
	if not _fault:
		match _db.op(Op.COMMANDS_APPLY):
			0: _fail("Native command limit reached (%d commands and events per step)" % native_command_limit)
			-1: _fail("Insufficient spawn capacity for native commands")
	else:
		_db.op(Op.COMMANDS_DISCARD)
	if not _fault:
		tick += 1
		_events = _outbox
		if counting:
			_publish_profile(tick - 1, Time.get_ticks_usec() - t_step if timed else 0,
				Time.get_ticks_usec() - t_commit if timed else 0, script_commands, native_records)
	_outbox = []
	_clear_pending()
	_busy = false
	if _closing:
		close()
	return ERR_INVALID_DATA if _fault else OK

# Keeps this step's counters as the snapshot profile() reports.
func _publish_profile(completed: int, step_us: int, commit_us: int, script_commands: int, native_records: int) -> void:
	var fields := GRID_PROFILE_FIELDS.size()
	for g in _grids.size():
		var row: PackedInt64Array = _db.op(Op.PROFILE_GRID, g, _array(I64, fields))
		row[fields - 1] /= 1000 # build ns -> us
		for f in fields:
			_prof_grids[g * fields + f] = row[f]
	for label in _grids:
		var sys: Dictionary = _systems[label]
		if _ran[sys.slot] == 1:
			_prof[sys.slot * P_COUNT + P_NATIVE] = _prof_grids[_grids[label] * fields + fields - 1]
	_last = {"tick": completed, "mode": _profiling, "step_us": step_us, "commit_us": commit_us,
		"script_commands": script_commands, "native_records": native_records, "external_bytes": _external_bytes,
		"systems": _prof.duplicate(), "grids": _prof_grids.duplicate()}
	_external_bytes = 0
