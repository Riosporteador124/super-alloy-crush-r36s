#!/usr/bin/env python3
"""Universal Linux ARM64 clock & thermal profile (all SoCs & CFWs) with clean restore.
- On verified RK3326 boards: DDR 666 MHz -> GPU 400 MHz -> CPU 1248 MHz performance
  (thermal-safe sustained envelope with 82 C backoff to GPU 300 MHz / DDR 528 MHz).
- On all other SoCs (RK3566, RK3588, H700, A133P, Amlogic, Qualcomm, etc.):
  CPU/GPU/DDR devfreq 'performance' governor across all clusters, with 82 C thermal backoff.
- Accepts optional legacy <report> argument on restore for full backward compatibility."""
import argparse
import json
import re
import time
from pathlib import Path

DEVFREQ = Path("/sys/class/devfreq")
CPUFREQ = Path("/sys/devices/system/cpu/cpufreq")
THERMAL = Path("/sys/class/thermal")
COMPAT = Path("/proc/device-tree/compatible")
STATE = Path("/tmp/superalloy-clocks-state.json")

RK3326_GPU_FULL_HZ = 400000000
RK3326_GPU_SAFE_HZ = 300000000
RK3326_DDR_FULL_HZ = 666000000
RK3326_DDR_SAFE_HZ = 528000000
RK3326_CPU_MAX_KHZ = 1248000

THERMAL_GPU_BACKOFF_MC = 82000
THERMAL_DDR_BACKOFF_MC = 84000
THERMAL_RESUME_BELOW_MC = 78000
THERMAL_RESUME_DELAY_S = 45.0

GPU_RE = re.compile(r"(gpu|mali|panfrost|lima|adreno|kgsl|pvr|rogue|v3d|g3d)", re.I)
DDR_RE = re.compile(r"(dmc|ddr|memlat)", re.I)


def _read(path):
    try:
        return Path(path).read_text().strip()
    except OSError:
        return None


def _write(path, val):
    Path(path).write_text(str(val) + "\n")


def _is_rk3326():
    return "rockchip,rk3326" in (_read(COMPAT) or "")


def _freqs(device):
    raw = _read(device / "available_frequencies") or ""
    return sorted({int(x) for x in raw.split() if x.isdigit() and int(x) > 0})


def _choose(device, requested):
    vals = _freqs(device)
    if not vals:
        return None
    low = [v for v in vals if v <= requested]
    return max(low) if low else min(vals)


def _set_bounds(device, lo, hi):
    cur_lo = int(_read(device / "min_freq") or 0)
    cur_hi = int(_read(device / "max_freq") or 0)
    order = (("max_freq", hi), ("min_freq", lo)) if (cur_hi and lo > cur_hi) else (("min_freq", lo), ("max_freq", hi))
    for name, val in order:
        if int(_read(device / name) or -1) != val:
            _write(device / name, val)


def _discover_devfreq(pattern):
    if not DEVFREQ.is_dir():
        return []
    return [d for d in sorted(DEVFREQ.iterdir()) if d.is_dir() and pattern.search(d.name)]


def _discover_cpus():
    if not CPUFREQ.is_dir():
        return []
    return sorted(p for p in CPUFREQ.glob("policy*") if p.is_dir())


def _max_temp_mc():
    peak = 0
    if not THERMAL.is_dir():
        return peak
    for tz in THERMAL.glob("thermal_zone*/temp"):
        raw = _read(tz)
        if raw and raw.lstrip("-").isdigit():
            val = int(raw)
            if 0 < val < 200:
                val *= 1000
            if 10000 <= val <= 140000 and val > peak:
                peak = val
    return peak


def _snapshot():
    saved = {"rk3326": _is_rk3326(), "ddr": {}, "gpu": {}, "cpu": {}}
    for dev in _discover_devfreq(DDR_RE):
        saved["ddr"][str(dev)] = {"governor": _read(dev / "governor"), "min_freq": _read(dev / "min_freq"), "max_freq": _read(dev / "max_freq")}
    for dev in _discover_devfreq(GPU_RE):
        saved["gpu"][str(dev)] = {"governor": _read(dev / "governor"), "min_freq": _read(dev / "min_freq"), "max_freq": _read(dev / "max_freq")}
    for pol in _discover_cpus():
        saved["cpu"][str(pol)] = {"governor": _read(pol / "scaling_governor"), "min_freq": _read(pol / "scaling_min_freq"), "max_freq": _read(pol / "scaling_max_freq")}
    return saved


def start():
    if not STATE.exists():
        try:
            STATE.write_text(json.dumps(_snapshot()))
        except OSError:
            pass
    rk3326 = _is_rk3326()

    for dev in _discover_devfreq(DDR_RE):
        try:
            if rk3326:
                t = _choose(dev, RK3326_DDR_FULL_HZ)
                if t:
                    _set_bounds(dev, t, t)
                    print(f"[superalloy/clocks] DDR {dev.name} pinned {t // 1000000} MHz", flush=True)
            elif "performance" in (_read(dev / "available_governors") or "").split():
                _write(dev / "governor", "performance")
                print(f"[superalloy/clocks] DDR {dev.name} governor=performance", flush=True)
        except OSError as e:
            print(f"[superalloy/clocks] DDR {dev.name} optional skip: {e}", flush=True)

    for dev in _discover_devfreq(GPU_RE):
        try:
            govs = (_read(dev / "available_governors") or "").split()
            if rk3326:
                t = _choose(dev, RK3326_GPU_FULL_HZ)
                if "performance" in govs:
                    _write(dev / "governor", "performance")
                if t:
                    _set_bounds(dev, t, t)
                    print(f"[superalloy/clocks] GPU {dev.name} pinned {t // 1000000} MHz", flush=True)
            else:
                if "performance" in govs:
                    _write(dev / "governor", "performance")
                    print(f"[superalloy/clocks] GPU {dev.name} governor=performance", flush=True)
                else:
                    vals = _freqs(dev)
                    cur_hi = int(_read(dev / "max_freq") or 0)
                    hi = max([v for v in vals if not cur_hi or v <= cur_hi], default=0)
                    if hi:
                        _set_bounds(dev, hi, hi)
                        print(f"[superalloy/clocks] GPU {dev.name} pinned {hi // 1000000} MHz", flush=True)
        except OSError as e:
            print(f"[superalloy/clocks] GPU {dev.name} optional skip: {e}", flush=True)

    for pol in _discover_cpus():
        try:
            if rk3326:
                raw_f = _read(pol / "scaling_available_frequencies") or ""
                cvals = sorted({int(x) for x in raw_f.split() if x.isdigit() and int(x) > 0})
                if cvals:
                    low_c = [v for v in cvals if v <= RK3326_CPU_MAX_KHZ]
                    top_khz = max(low_c) if low_c else min(cvals)
                    cur_max = int(_read(pol / "scaling_max_freq") or 0)
                    if top_khz != cur_max:
                        _write(pol / "scaling_max_freq", top_khz)
                        print(f"[superalloy/clocks] CPU {pol.name} max_freq {cur_max // 1000} -> {top_khz // 1000} MHz", flush=True)
            if "performance" in (_read(pol / "scaling_available_governors") or "").split():
                _write(pol / "scaling_governor", "performance")
                print(f"[superalloy/clocks] CPU {pol.name} governor=performance", flush=True)
        except OSError as e:
            print(f"[superalloy/clocks] CPU {pol.name} optional skip: {e}", flush=True)


def guard(pid):
    proc = Path("/proc") / str(pid)
    rk3326 = _is_rk3326()
    saved = {}
    if STATE.is_file():
        try:
            saved = json.loads(STATE.read_text())
        except (OSError, ValueError):
            saved = {}
    gpus = _discover_devfreq(GPU_RE)
    ddrs = _discover_devfreq(DDR_RE)
    gpu_backed = False
    ddr_backed = False
    cool_since = None

    while proc.exists():
        temp = _max_temp_mc()
        now = time.monotonic()
        if temp >= THERMAL_GPU_BACKOFF_MC:
            cool_since = None
            if not gpu_backed and gpus:
                for dev in gpus:
                    try:
                        if rk3326:
                            safe = _choose(dev, RK3326_GPU_SAFE_HZ)
                            if safe:
                                _set_bounds(dev, safe, safe)
                        else:
                            orig = (saved.get("gpu") or {}).get(str(dev), {})
                            if orig.get("governor"):
                                _write(dev / "governor", orig["governor"])
                            if orig.get("min_freq") and orig.get("max_freq"):
                                _set_bounds(dev, int(orig["min_freq"]), int(orig["max_freq"]))
                    except (OSError, ValueError):
                        pass
                gpu_backed = True
                if rk3326:
                    for pol in _discover_cpus():
                        try:
                            raw_f = _read(pol / "scaling_available_frequencies") or ""
                            cvals = sorted({int(x) for x in raw_f.split() if x.isdigit() and int(x) > 0})
                            safe_c = max([v for v in cvals if v <= 1008000], default=0)
                            if safe_c:
                                _write(pol / "scaling_max_freq", safe_c)
                        except OSError:
                            pass
                print(f"[superalloy/clocks] thermal {temp / 1000:.1f}C -> GPU/CPU safe backoff", flush=True)
            if temp >= THERMAL_DDR_BACKOFF_MC and not ddr_backed and ddrs:
                for dev in ddrs:
                    try:
                        if rk3326:
                            safe = _choose(dev, RK3326_DDR_SAFE_HZ)
                            if safe:
                                _set_bounds(dev, safe, safe)
                        else:
                            orig = (saved.get("ddr") or {}).get(str(dev), {})
                            if orig.get("governor"):
                                _write(dev / "governor", orig["governor"])
                    except (OSError, ValueError):
                        pass
                ddr_backed = True
                print(f"[superalloy/clocks] thermal {temp / 1000:.1f}C -> DDR safe backoff", flush=True)
        elif (gpu_backed or ddr_backed) and 0 < temp <= THERMAL_RESUME_BELOW_MC:
            if cool_since is None:
                cool_since = now
            elif now - cool_since >= THERMAL_RESUME_DELAY_S:
                if ddr_backed:
                    for dev in ddrs:
                        try:
                            if rk3326:
                                full = _choose(dev, RK3326_DDR_FULL_HZ)
                                if full:
                                    _set_bounds(dev, full, full)
                            elif "performance" in (_read(dev / "available_governors") or "").split():
                                _write(dev / "governor", "performance")
                        except OSError:
                            pass
                    ddr_backed = False
                if gpu_backed:
                    for dev in gpus:
                        try:
                            if rk3326:
                                full = _choose(dev, RK3326_GPU_FULL_HZ)
                                if full:
                                    _set_bounds(dev, full, full)
                            elif "performance" in (_read(dev / "available_governors") or "").split():
                                _write(dev / "governor", "performance")
                        except OSError:
                            pass
                    if rk3326:
                        for pol in _discover_cpus():
                            try:
                                raw_f = _read(pol / "scaling_available_frequencies") or ""
                                cvals = sorted({int(x) for x in raw_f.split() if x.isdigit() and int(x) > 0})
                                full_c = max([v for v in cvals if v <= RK3326_CPU_MAX_KHZ], default=0)
                                if full_c:
                                    _write(pol / "scaling_max_freq", full_c)
                            except OSError:
                                pass
                    gpu_backed = False
                    print(f"[superalloy/clocks] thermal {temp / 1000:.1f}C -> performance resumed", flush=True)
                cool_since = None
        else:
            cool_since = None
        time.sleep(3.0)


def restore():
    if not STATE.is_file():
        return
    try:
        saved = json.loads(STATE.read_text())
    except (OSError, ValueError):
        return
    for path_s, info in (saved.get("cpu") or {}).items():
        pol = Path(path_s)
        if not pol.is_dir():
            continue
        if info.get("governor"):
            try:
                _write(pol / "scaling_governor", info["governor"])
            except OSError:
                pass
        if info.get("max_freq"):
            try:
                _write(pol / "scaling_max_freq", info["max_freq"])
            except OSError:
                pass
    for key in ("gpu", "ddr"):
        for path_s, info in (saved.get(key) or {}).items():
            dev = Path(path_s)
            if not dev.is_dir():
                continue
            if info.get("governor"):
                try:
                    _write(dev / "governor", info["governor"])
                except OSError:
                    pass
            if info.get("min_freq") and info.get("max_freq"):
                try:
                    _set_bounds(dev, int(info["min_freq"]), int(info["max_freq"]))
                except (OSError, ValueError):
                    pass
    try:
        STATE.unlink()
    except OSError:
        pass
    print("[superalloy/clocks] clocks restored", flush=True)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("action", choices=("start", "guard", "restore"))
    ap.add_argument("arg", nargs="?")
    args = ap.parse_args()
    if args.action == "start":
        start()
    elif args.action == "guard" and args.arg and args.arg.isdigit():
        guard(int(args.arg))
    else:
        restore()
