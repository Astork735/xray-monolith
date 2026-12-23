"""Summarize an explicit vr_perf_capture dump from an existing engine log."""
import argparse
import csv
import json
import math
from pathlib import Path
import statistics
import sys


# Current (version 6) stage order. Each capture's own header decides its
# stages, so version 1 logs (one "mirror" stage), version 2 logs (no
# post/light parts), version 3 logs (no volumetric/indirect), version 4
# logs (no volumetric blur, wetness map, post-process or occlusion raster)
# and version 5 logs (no geometry/sun parts or per-view columns) still parse.
STAGES = (
    "wait_frame", "begin_frame", "tracking", "input", "ui_wait", "simulation",
    "frame_work", "visibility", "geometry", "query_wait", "sun", "local_lights",
    "post", "left_eye", "right_eye", "scope", "eye_wait", "depth_copy", "eye_mirror",
    "ui_mirror", "end_frame", "present", "tail",
    # Consecutive parts of post (phase_combine) and of local_lights.
    "post_ao", "post_sky", "post_combine", "post_water", "post_forward", "post_bloom",
    "post_scatter", "post_blur", "post_grade", "post_aa", "post_final",
    "light_shadow", "light_accum", "light_volumetric", "light_indirect",
    # Version 5: SSFX volumetric blur/combine, the rain wetness map, the
    # post-process pass (out of post_final), and the CPU cost of the
    # occlusion raster in a culling capture.
    "volumetric_blur", "rain_wet", "post_pp", "hom_dry_run",
    # Version 6: parts of geometry (HUD, level, LODs, grass), wall marks,
    # SSFX screen-space shadows, emissive, and the sun's caster search (CPU),
    # shadow-map draws and grass in them.
    "geo_hud", "geo_level", "geo_lods", "geo_grass", "wallmarks", "ssfx_sss", "emissive",
    "sun_cull", "sun_shadow", "sun_grass",
    # Version 7: parts of simulation (events, object updates, scheduler,
    # level scripts, Lua GC) and frame_callback, which only labels slow items.
    "sim_events", "sim_objects", "sim_scheduler", "sim_scripts", "sim_lua_gc", "frame_callback",
    # Version 8: the sun's lighting per cascade (near with the stencil mask,
    # far with the sun shafts) and the shafts alone.
    "sun_light_near", "sun_light_middle", "sun_light_far", "sun_shafts",
)
# Version 6: these stages are also recorded for the right eye and the scope
# alone ("right_cpu_geometry_ms", "scope_gpu_post_ms", ...; -1 when not run).
# The left eye's share is the stage total minus both.
VIEW_STAGES = ("visibility", "geometry", "sun", "local_lights", "post")
VIEWS = ("right", "scope")
# Stages the CPU spends waiting on the runtime or the GPU, not working:
# work_ms = active_ms minus these (wait_frame is already out of active_ms).
WAIT_STAGES = ("ui_wait", "eye_wait")
# A frame that took more than this many display periods is a hitch (at the
# 45 fps target a frame takes 2; 3 is a clean drop).
HITCH_PERIODS = 3
# Version 5 per-frame counts, both eyes together. The culling ones are only
# filled in a "vr_perf_capture start cull" capture.
COUNTERS = (
    "lights_point", "lights_spot", "lights_shadowed", "lights_volumetric",
    "hom_tested", "hom_hidden", "light_issued", "light_tested", "light_hidden", "shadowed_hidden",
)
# Shares of the culling counts: what the desktop's occlusion tests would
# hide in the eyes (numerator, denominator).
SHARES = {
    "hom_hidden_share": ("hom_hidden", "hom_tested"),
    "light_hidden_share": ("light_hidden", "light_tested"),
    "shadowed_hidden_share": ("shadowed_hidden", "light_tested"),
    "light_tested_share": ("light_tested", "light_issued"),
}
# Stages never nested in another; with wait_frame left out they partition a
# frame's active time. Needs the version 2 mirror split.
TOP_LEVEL = (
    "begin_frame", "tracking", "input", "ui_wait", "simulation", "frame_work",
    "left_eye", "right_eye", "scope", "eye_wait", "ui_mirror", "end_frame", "present", "tail",
)
CORE_STAGES = {"wait_frame", "simulation", "left_eye", "right_eye", "scope"}
VERSIONS = (1, 2, 3, 4, 5, 6, 7, 8)
GPU_STATES = ("unavailable", "pending", "ready", "busy", "disjoint", "error", "overflow", "device_lost")
GPU_USABLE = (2, 6)  # ready, overflow (partial: the events recorded before it are valid)
PREFIX = "[VR perf] "


def stages_of(row):
    """A capture's stages in mask-bit order, from its cpu_*_ms columns."""
    return [key[4:-3] for key in row if key.startswith("cpu_") and key.endswith("_ms")]


def check_columns(columns, number):
    required = {"sequence", "elapsed_ms", "interval_ms", "period_ms", "predicted_time", "cpu_mask",
                "gpu_mask", "gpu_state", "gpu_total_ms", "aborted", "should_render", "scene_rendered",
                "wait_result", "begin_result", "end_result", "desktop_active", "draws_scope"}
    cpu = [c[4:-3] for c in columns if c.startswith("cpu_") and c.endswith("_ms")]
    gpu = [c[4:-3] for c in columns if c.startswith("gpu_") and c.endswith("_ms") and c != "gpu_total_ms"]
    if (len(columns) != len(set(columns)) or not required.issubset(columns) or cpu != gpu
            or not CORE_STAGES.issubset(cpu) or len(cpu) > 64):
        raise ValueError(f"line {number}: unsupported or incomplete performance columns")


def read_captures(lines):
    captures = []
    columns = None
    checked = False  # the header is complete once the first frame row follows it
    version = None
    for number, line in enumerate(lines, 1):
        if PREFIX not in line:
            continue
        payload = line.split(PREFIX, 1)[1].strip()
        if payload.startswith("capture,"):
            values = payload.split(",")
            try:
                version = int(values[values.index("version") + 1])
            except (ValueError, IndexError) as error:
                raise ValueError(f"line {number}: capture line has no version") from error
            if version not in VERSIONS:
                raise ValueError(f"line {number}: unsupported capture version {version}")
            continue
        if payload.startswith("slow,"):
            # Version 7: a named slow item of a frame (by its sequence), after
            # the frames: "slow,<sequence>,<stage>,<ms>,<name>".
            parts = payload.split(",", 4)
            if len(parts) != 5 or not captures:
                raise ValueError(f"line {number}: malformed slow item")
            try:
                item = {"sequence": int(parts[1]), "stage": parts[2], "ms": float(parts[3]), "name": parts[4]}
            except ValueError as error:
                raise ValueError(f"line {number}: malformed slow item") from error
            for row in reversed(captures[-1]):
                if row["sequence"] == item["sequence"]:
                    row.setdefault("slow", []).append(item)
                    break
            continue
        if not payload.startswith(("columns,", "columns+,", "frame,")):
            continue
        values = next(csv.reader([payload]))
        if values[0] == "columns":
            columns = values[1:]
            checked = False
            captures.append([])
            continue
        if values[0] == "columns+":
            # Version 6: the header goes on in "columns+" lines.
            if columns is None or checked:
                raise ValueError(f"line {number}: header continuation without a header")
            columns += values[1:]
            continue
        if columns is None:
            raise ValueError(f"line {number}: performance row has no matching header")
        if not checked:
            check_columns(columns, number)
            checked = True
        if len(values) - 1 != len(columns):
            raise ValueError(f"line {number}: performance row is truncated or does not match its header")
        row = dict(zip(columns, values[1:]))
        try:
            # Integer timestamps/masks must retain their precision.
            for key, value in row.items():
                row[key] = float(value) if key.endswith("_ms") else int(value)
                if isinstance(row[key], float) and not math.isfinite(row[key]):
                    raise ValueError("non-finite duration")
            if not 0 <= row["gpu_state"] < len(GPU_STATES):
                raise ValueError("unknown GPU state")
            if captures[-1] and row["sequence"] <= captures[-1][-1]["sequence"]:
                raise ValueError("non-increasing sequence")
        except ValueError as error:
            raise ValueError(f"line {number}: invalid performance sample ({error})") from error
        captures[-1].append(row)
    if not captures:
        raise ValueError("no capture dump found; run vr_perf_capture stop, then use the resulting log")
    return captures


def distribution(values):
    values = sorted(values)
    if not values:
        return None

    def percentile(p):
        position = (len(values) - 1) * p
        lower = math.floor(position)
        upper = math.ceil(position)
        return values[lower] + (values[upper] - values[lower]) * (position - lower)

    return {"samples": len(values), "p50_ms": percentile(.5), "p95_ms": percentile(.95),
            "p99_ms": percentile(.99), "max_ms": values[-1]}


def xr_ok(row):
    # Qualified-success XR results are non-negative. INT_MIN means not called.
    return all(row[name] >= 0 for name in ("wait_result", "begin_result", "end_result"))


def derive(rows):
    """Adds active_ms, work_ms, unattributed_ms and display_periods to copies of rows."""
    stages = stages_of(rows[0]) if rows else []
    split = all(name in stages for name in TOP_LEVEL)
    derived = []
    previous = None
    for source in rows:
        row = dict(source)
        mask = row["cpu_mask"]

        def cpu(name):
            index = stages.index(name)
            return row[f"cpu_{name}_ms"] if mask & (1 << index) else 0.

        # The runtime's own throttle is not the application's work.
        row["active_ms"] = row["elapsed_ms"] - cpu("wait_frame")
        # Nor is waiting for the GPU or a swapchain image.
        row["work_ms"] = row["active_ms"] - sum(cpu(name) for name in WAIT_STAGES if name in stages)
        row["unattributed_ms"] = row["active_ms"] - sum(cpu(name) for name in TOP_LEVEL) if split else None
        # Display periods this frame advanced the runtime's prediction by:
        # 1 at the display rate, 3 at a third of it; more than the usual
        # cadence is a frame the runtime had to cover. Adjacent valid frames only.
        row["display_periods"] = None
        if (previous is not None and row["sequence"] == previous["sequence"] + 1 and xr_ok(row) and xr_ok(previous)
                and row["predicted_time"] > 0 and previous["predicted_time"] > 0 and row["period_ms"] > 0):
            row["display_periods"] = (row["predicted_time"] - previous["predicted_time"]) / (row["period_ms"] * 1e6)
        previous = source
        derived.append(row)
    return derived


def summarize(rows):
    def valid_scene(row):
        return not row["aborted"] and row["should_render"] and row["scene_rendered"] and xr_ok(row)

    rows = derive(rows)
    stages = stages_of(rows[0]) if rows else list(STAGES)
    scope_bit = 1 << stages.index("scope")
    valid = [row for row in rows if valid_scene(row)]
    groups = {"all_rendered": valid,
              "scope_frame": [r for r in valid if r["cpu_mask"] & scope_bit],
              "no_scope_frame": [r for r in valid if not r["cpu_mask"] & scope_bit],
              "desktop_inactive": [r for r in valid if not r["desktop_active"]]}
    # Version 5: the same session with the VR render optimizations on and off
    # (vr_perf_capture legacy 0/1).
    if rows and "legacy" in rows[0]:
        groups["optimized"] = [r for r in valid if not r["legacy"]]
        groups["legacy"] = [r for r in valid if r["legacy"]]
    result = {"captured_frames": len(rows), "rendered_frames": len(valid),
              "excluded_frames": len(rows) - len(valid),
              "gpu_states": {name: sum(r["gpu_state"] == i for r in rows)
                             for i, name in enumerate(GPU_STATES)}, "groups": {}}
    for name, samples in groups.items():
        metrics = {}
        for field in ("elapsed_ms", "active_ms", "work_ms", "interval_ms", "period_ms", "gpu_total_ms"):
            values = [r[field] for r in samples if r[field] >= 0
                      and (field != "gpu_total_ms" or r["gpu_state"] in GPU_USABLE)]
            metrics[field] = distribution(values)
        # May be slightly negative from timer granularity; kept as measured.
        unattributed = [r["unattributed_ms"] for r in samples if r["unattributed_ms"] is not None]
        metrics["unattributed_ms"] = distribution(unattributed)
        for kind in ("cpu", "gpu"):
            for index, stage in enumerate(stages):
                field = f"{kind}_{stage}_ms"
                values = [r[field] for r in samples if r[f"{kind}_mask"] & (1 << index)
                          and r[field] >= 0 and (kind != "gpu" or r["gpu_state"] in GPU_USABLE)]
                if values:
                    metrics[field] = distribution(values)
        # Version 6: the right eye's and the scope's own part of a stage.
        for view in VIEWS:
            for kind in ("cpu", "gpu"):
                for stage in VIEW_STAGES:
                    field = f"{view}_{kind}_{stage}_ms"
                    values = [r[field] for r in samples if r.get(field, -1) >= 0
                              and (kind != "gpu" or r["gpu_state"] in GPU_USABLE)]
                    if values:
                        metrics[field] = distribution(values)
        counts = {}
        for counter in COUNTERS:
            values = [r[counter] for r in samples if counter in r]
            if values and any(values):
                counts[counter] = distribution(values)
        culled = [r for r in samples if r.get("cull")]
        for share, (part, whole) in SHARES.items():
            # Summed over the capture: a share of all tests, not of frames.
            total = sum(r[whole] for r in culled if whole in r)
            if total:
                counts[share] = sum(r[part] for r in culled) / total
        periods = [r["display_periods"] for r in samples if r["display_periods"] is not None]
        cadence = statistics.median_low([round(p) for p in periods]) if periods else None
        whole = [round(p) for p in periods]
        result["groups"][name] = {
            "frames": len(samples), "metrics": metrics, "counts": counts,
            "display_periods": distribution(periods), "cadence_periods": cadence,
            "late_frames": sum(p > cadence for p in whole) if periods else 0,
            # The 45 fps target: every frame shown for exactly 2 periods.
            "share_at_2_periods": sum(p == 2 for p in whole) / len(whole) if whole else None,
            "period_histogram": {str(k): sum(p == k for p in whole) for k in range(1, HITCH_PERIODS + 1)}
            | {f">{HITCH_PERIODS}": sum(p > HITCH_PERIODS for p in whole)},
            "hitches": hitches(samples, stages) if name == "all_rendered" else [],
            "slow_items": slow_items(samples) if name == "all_rendered" else []}
    return result


def slow_items(rows):
    """Named slow items (version 7) by stage and name: count, worst, total."""
    table = {}
    for row in rows:
        for item in row.get("slow", []):
            key = (item["stage"], item["name"])
            entry = table.setdefault(key, {"stage": item["stage"], "name": item["name"], "count": 0,
                                           "max_ms": 0., "total_ms": 0.})
            entry["count"] += 1
            entry["max_ms"] = max(entry["max_ms"], item["ms"])
            entry["total_ms"] += item["ms"]
    return sorted(table.values(), key=lambda entry: -entry["total_ms"])


def hitches(rows, stages):
    """Frames over HITCH_PERIODS display periods, and what took the time.

    A frame's display periods are how far its predicted display time moved
    past the previous frame's. A frame that runs long delays the next
    frame's xrWaitFrame, so the jump shows on the next frame: the time is
    blamed on the frame before the jump (adjacent rows only)."""
    found = []
    previous = None
    for current in rows:
        periods = current["display_periods"]
        source, previous = previous, current
        if periods is None or round(periods) <= HITCH_PERIODS:
            continue
        row = source if source is not None and source["sequence"] == current["sequence"] - 1 else current
        mask = row["cpu_mask"]
        top = {name: row[f"cpu_{name}_ms"] for name in TOP_LEVEL if name in stages
               and name not in WAIT_STAGES and mask & (1 << stages.index(name))}
        cpu_stage = max(top, key=top.get) if top else None
        gpu = row["gpu_total_ms"] if row["gpu_state"] in GPU_USABLE else None
        # The GPU is to blame when its frame took longer than the CPU's work.
        blame = "gpu" if gpu is not None and gpu > row["work_ms"] else f"cpu:{cpu_stage}"
        slow = sorted(row.get("slow", []), key=lambda item: -item["ms"])
        found.append({"slow": slow, "sequence": row["sequence"], "engine_frame": row.get("engine_frame"),
                      "periods": periods, "elapsed_ms": row["elapsed_ms"], "work_ms": row["work_ms"],
                      "gpu_total_ms": gpu,
                      "cpu_stage": cpu_stage, "cpu_stage_ms": top.get(cpu_stage), "blame": blame})
    return found


class Symbols:
    """Names for "module+0xoffset" code addresses (version 7 slow jobs), from
    the build's PDB through Windows' DbgHelp. The executable must be the one
    that ran (its PDB beside it)."""
    BASE = 0x10000000

    def __init__(self, executable):
        import ctypes
        from ctypes import wintypes
        self.ctypes = ctypes
        self.dbghelp = ctypes.WinDLL("dbghelp")
        self.process = wintypes.HANDLE(0x1234)  # any unique value: no live process
        self.dbghelp.SymSetOptions(0x2 | 0x4)  # SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS
        folder = str(Path(executable).resolve().parent)
        if not self.dbghelp.SymInitializeW(self.process, folder, False):
            raise OSError("SymInitialize failed")
        self.dbghelp.SymLoadModuleExW.restype = ctypes.c_uint64
        self.dbghelp.SymLoadModuleExW.argtypes = [wintypes.HANDLE, wintypes.HANDLE, wintypes.LPCWSTR,
                                                   wintypes.LPCWSTR, ctypes.c_uint64, wintypes.DWORD,
                                                   ctypes.c_void_p, wintypes.DWORD]
        self.base = self.dbghelp.SymLoadModuleExW(self.process, None, str(Path(executable).resolve()), None,
                                                  self.BASE, 0, None, 0)
        if not self.base:
            raise OSError(f"cannot load symbols for {executable}")
        self.module = Path(executable).name.lower()

        class SymbolInfo(ctypes.Structure):
            _fields_ = [("SizeOfStruct", wintypes.ULONG), ("TypeIndex", wintypes.ULONG),
                        ("Reserved", ctypes.c_uint64 * 2), ("Index", wintypes.ULONG), ("Size", wintypes.ULONG),
                        ("ModBase", ctypes.c_uint64), ("Flags", wintypes.ULONG), ("Value", ctypes.c_uint64),
                        ("Address", ctypes.c_uint64), ("Register", wintypes.ULONG), ("Scope", wintypes.ULONG),
                        ("Tag", wintypes.ULONG), ("NameLen", wintypes.ULONG), ("MaxNameLen", wintypes.ULONG),
                        ("Name", ctypes.c_char * 512)]
        self.SymbolInfo = SymbolInfo

    def _info(self):
        info = self.SymbolInfo()
        info.SizeOfStruct = 88  # sizeof(SYMBOL_INFO) on x64, Name[1] included
        info.MaxNameLen = 511
        return info

    def name_at(self, offset):
        info = self._info()
        displacement = self.ctypes.c_uint64(0)
        if not self.dbghelp.SymFromAddr(self.process, self.ctypes.c_uint64(self.base + offset),
                                        self.ctypes.byref(displacement), self.ctypes.byref(info)):
            return None
        name = info.Name.decode("ascii", "replace")
        return name if not displacement.value else f"{name}+0x{displacement.value:x}"

    def offset_of(self, name):
        info = self._info()
        if not self.dbghelp.SymFromName(self.process, name.encode(), self.ctypes.byref(info)):
            return None
        return info.Address - self.base

    def resolve(self, text):
        """Replaces "<module>+0x<hex>" of this executable in text with its function name."""
        import re

        def replace(match):
            if match.group(1).lower() != self.module:
                return match.group(0)
            name = self.name_at(int(match.group(2), 16))
            return name if name else match.group(0)
        return re.sub(r"([\w.]+\.(?:exe|dll))\+0x([0-9a-fA-F]+)", replace, text)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--capture", type=int, default=-1, help="1-based capture number; default is the last")
    parser.add_argument("--json", action="store_true", help="emit machine-readable statistics")
    parser.add_argument("--symbols", type=Path, help="the executable that ran (PDB beside it): names slow jobs")
    args = parser.parse_args(argv)
    try:
        with args.log.open(encoding="utf-8-sig", errors="replace") as stream:
            captures = read_captures(stream)
        index = len(captures) - 1 if args.capture == -1 else args.capture - 1
        if not 0 <= index < len(captures):
            raise ValueError("capture number is outside the log's capture range")
        if args.symbols:
            symbols = Symbols(args.symbols)
            for row in captures[index]:
                for item in row.get("slow", []):
                    item["name"] = symbols.resolve(item["name"])
        report = summarize(captures[index])
        report["capture"] = index + 1
        report["captures_in_log"] = len(captures)
    except (OSError, ValueError) as error:
        parser.exit(2, f"vr_perf_report: {error}\n")
    if args.json:
        print(json.dumps(report, indent=2))
        return 0
    print(f"Capture {index + 1}/{len(captures)}: {report['rendered_frames']} rendered / "
          f"{report['captured_frames']} captured; {report['excluded_frames']} excluded")
    print("GPU samples: " + ", ".join(f"{key}={value}" for key, value in report["gpu_states"].items() if value))
    for name, group in report["groups"].items():
        if not group["frames"]:
            continue
        print(f"\n{name}: {group['frames']} frames")
        periods = group["display_periods"]
        if periods:
            print(f"display periods per frame: usual {group['cadence_periods']}, p50 {periods['p50_ms']:.2f}, "
                  f"p99 {periods['p99_ms']:.2f}, max {periods['max_ms']:.2f}; "
                  f"{group['late_frames']} of {periods['samples']} frames above the usual cadence")
            print(f"share at 2 periods (45 fps target): {100 * group['share_at_2_periods']:.1f} %; periods "
                  + ", ".join(f"{k}: {v}" for k, v in group["period_histogram"].items()))
        if group["hitches"]:
            print(f"hitches (over {HITCH_PERIODS} periods): {len(group['hitches'])}")
            for hitch in group["hitches"][:20]:
                gpu = f"{hitch['gpu_total_ms']:.1f}" if hitch["gpu_total_ms"] is not None else "-"
                stage = (f"{hitch['cpu_stage']} {hitch['cpu_stage_ms']:.1f} ms" if hitch["cpu_stage"] else "-")
                print(f"  #{hitch['sequence']} frame {hitch['engine_frame']}: {hitch['periods']:.1f} periods, "
                      f"took {hitch['elapsed_ms']:.1f} ms (work {hitch['work_ms']:.1f}), gpu {gpu} ms, "
                      f"largest {stage}; {hitch['blame']}")
                for item in hitch["slow"][:3]:
                    print(f"      {item['stage']} {item['ms']:.1f} ms: {item['name']}")
            if len(group["hitches"]) > 20:
                print(f"  ... {len(group['hitches']) - 20} more (--json lists all)")
        if group.get("slow_items"):
            print(f"slow items (one piece of work over 4 ms), by total time:")
            print(f"  {'stage':16} {'count':>6} {'worst':>8} {'total':>9}  name")
            for entry in group["slow_items"][:25]:
                print(f"  {entry['stage']:16} {entry['count']:6} {entry['max_ms']:8.1f} {entry['total_ms']:9.1f}  "
                      f"{entry['name']}")
        print(f"{'inclusive duration':28} {'count':>6} {'p50':>9} {'p95':>9} {'p99':>9} {'max':>9} ms")
        for metric, stats in group["metrics"].items():
            if stats is not None:
                print(f"{metric:28} {stats['samples']:6} {stats['p50_ms']:9.3f} {stats['p95_ms']:9.3f} "
                      f"{stats['p99_ms']:9.3f} {stats['max_ms']:9.3f}")
        if group["counts"]:
            print(f"{'per frame, both eyes':28} {'count':>6} {'p50':>9} {'p95':>9} {'p99':>9} {'max':>9}")
            for name, value in group["counts"].items():
                if isinstance(value, dict):
                    print(f"{name:28} {value['samples']:6} {value['p50_ms']:9.1f} {value['p95_ms']:9.1f} "
                          f"{value['p99_ms']:9.1f} {value['max_ms']:9.1f}")
            for name, value in group["counts"].items():
                if not isinstance(value, dict):
                    print(f"{name:28} {100 * value:6.1f} % of all tests in the capture")
    print("\nCPU stages are inclusive; GPU intervals include queue idle gaps. Do not sum nested spans.")
    print("Culling counts only say what the desktop's occlusion tests would hide; nothing was culled.")
    print("active = elapsed - wait_frame; work = active - ui_wait - eye_wait;")
    print("unattributed = active - top-level stages (untimed engine work).")
    print("right_*/scope_* are that view's own part of a stage; the left eye's is the total minus both.")
    print("Display periods come from the runtime's predicted display times: a proxy, not its missed-frame count,")
    print("and not motion-to-photon latency.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
