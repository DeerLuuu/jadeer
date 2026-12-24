extends SceneTree

# Cross-language benchmark workloads: GDScript / Godot 4.
# Run:
#   godot --headless --path benchmark/gdscript --script res://bench.gd -- <workload> --n N --live LIVE
#
# GDScript/Godot memory is managed by Godot's object/reference-count system;
# it does not expose a tracing-GC collection count or STW pause API. This
# script reports Godot's static memory counters and the runner measures
# process wall time / CPU / peak working set externally.

class Box:
	var v: int = 0

var _gc_workload: String = ""

func _init() -> void:
	var args := OS.get_cmdline_user_args()
	if args.is_empty():
		args = OS.get_cmdline_args()
	if args.is_empty():
		printerr("usage: bench.gd <workload> --n N --live LIVE")
		quit(2)
		return
	var workload: String = args[0]
	var n: int = 500000
	var live: int = 30000
	var i := 1
	while i < args.size():
		var a := args[i]
		if a == "--n" and i + 1 < args.size():
			i += 1
			n = int(args[i])
		elif a == "--live" and i + 1 < args.size():
			i += 1
			live = int(args[i])
		else:
			printerr("unknown argument: ", a)
			quit(2)
			return
		i += 1
	if n <= 0 or live <= 0:
		printerr("--n and --live must be positive")
		quit(2)
		return

	var start_us: int = Time.get_ticks_usec()
	var checksum: String = ""
	match workload:
		"closure_churn":
			checksum = _closure_churn(n)
		"container_churn":
			checksum = _container_churn(n)
		"string_churn":
			checksum = _string_churn(n)
		"retained_churn":
			checksum = _retained_churn(n)
		"live_set_churn":
			checksum = _live_set_churn(n, live)
		"cpu_loop":
			checksum = _cpu_loop(n)
		_:
			printerr("unknown workload: ", workload)
			quit(2)
			return
	var elapsed_us: int = Time.get_ticks_usec() - start_us

	var vi: Dictionary = Engine.get_version_info()
	var result: Dictionary = {
		"language": "gdscript",
		"runtime": "Godot %s" % str(vi.get("string", "")),
		"arch": str(OS.get_processor_name()),
		"workload": workload,
		"n": n,
		"live": live,
		"checksum": checksum,
		"work_ms": float(elapsed_us) / 1000.0,
		"static_memory_used_bytes": OS.get_static_memory_usage(),
		"static_memory_peak_bytes": OS.get_static_memory_peak_usage(),
		"object_count": int(Performance.get_monitor(Performance.OBJECT_COUNT)),
	}
	print(JSON.stringify(result))
	quit(0)

func _closure_churn(n: int) -> String:
	var acc: int = 0
	var i: int = 0
	while i < n:
		var x: int = i
		var f: Callable = func(y: int) -> int: return x + y
		acc += int(f.call(1))
		i += 1
	return str(acc)

func _container_churn(n: int) -> String:
	var acc: int = 0
	var i: int = 0
	while i < n:
		var a: Array = [i, i + 1, i + 2]
		var d: Dictionary = {"k": i}
		acc += int(a[1]) + int(d["k"])
		i += 1
	return str(acc)

func _string_churn(n: int) -> String:
	var base: String = "abcdefghij"
	var acc: int = 0
	var i: int = 0
	while i < n:
		var s: String = base + base
		var t: String = s + base
		acc += t.length()
		i += 1
	return str(acc)

func _retained_churn(n: int) -> String:
	var keep: Array = []
	var acc: int = 0
	var i: int = 0
	while i < n:
		var x: int = i
		var f: Callable = func(y: int) -> int: return x + y
		acc += int(f.call(1))
		if i % 64 == 0:
			keep.append(f)
		i += 1
	return "%d %d" % [acc, keep.size()]

func _live_set_churn(n: int, live_count: int) -> String:
	var live: Array = []
	var i: int = 0
	while i < live_count:
		var b := Box.new()
		b.v = i
		live.append(b)
		i += 1
	var acc: int = 0
	i = 0
	while i < n:
		var t: Array = [i, i + 1]
		var b2: Box = live[i % live_count]
		acc += int(t[0]) + b2.v
		i += 1
	return str(acc)

func _cpu_loop(n: int) -> String:
	var acc: int = 0
	var i: int = 0
	while i < n:
		acc += (i * 7 + 3) % 1000003
		i += 1
	return str(acc)
