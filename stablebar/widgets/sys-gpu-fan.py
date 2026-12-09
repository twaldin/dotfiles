#!/usr/bin/env python3
"""Unified Void Ink StableBar telemetry: CPU, RAM, Apple Silicon GPU, Temps & Fans."""
import ctypes, json, os, re, struct, subprocess

SMC_BIN = "/Applications/Stats.app/Contents/Resources/smc"
FANCTL = os.path.expanduser("~/.config/stablebar/widgets/fanctl.py")

def get_cpu_mem_load():
    # Fast top/vm_stat/sysctl without spawning heavy tools
    load = os.getloadavg()
    load_str = f"{load[0]:.2f} {load[1]:.2f} {load[2]:.2f}"
    # CPU % via ps sum / ncpu (fast, <15ms)
    ncpu = os.cpu_count() or 1
    try:
        ps_out = subprocess.check_output(["ps", "-A", "-o", "%cpu"], text=True)
        cpu_sum = sum(float(x) for x in ps_out.splitlines()[1:] if x.strip())
        cpu_pct = min(100, int(round(cpu_sum / ncpu)))
    except Exception:
        cpu_pct = 0
    # RAM via sysctl + vm_stat
    try:
        total_b = int(subprocess.check_output(["sysctl", "-n", "hw.memsize"], text=True).strip())
        vm = subprocess.check_output(["vm_stat"], text=True)
        ps_m = re.search(r"page size of (\d+) bytes", vm)
        page_sz = int(ps_m.group(1)) if ps_m else 16384
        def pages(label):
            m = re.search(rf"{re.escape(label)}:\s+(\d+)\.", vm)
            return int(m.group(1)) if m else 0
        # Activity Monitor "Memory Used" ~ active + wired + compressed
        used_pages = pages("Pages active") + pages("Pages wired down") + pages("Pages occupied by compressor")
        used_b = used_pages * page_sz
        mem_pct = min(100, int(round(used_b * 100.0 / total_b)))
        mem_used_gb = used_b / (1024 ** 3)
        mem_total_gb = total_b / (1024 ** 3)
    except Exception:
        mem_pct, mem_used_gb, mem_total_gb = 0, 0.0, 0.0
    try:
        chip = subprocess.check_output(["sysctl", "-n", "machdep.cpu.brand_string"], text=True).strip()
    except Exception:
        chip = "Apple Silicon"
    return cpu_pct, mem_pct, mem_used_gb, mem_total_gb, load_str, chip

def get_gpu():
    try:
        out = subprocess.check_output(["ioreg", "-r", "-d", "1", "-c", "IOAccelerator"], text=True)
        def grab(k):
            m = re.search(rf'"{re.escape(k)}"=(\d+)', out)
            return int(m.group(1)) if m else 0
        util = grab("Device Utilization %")
        rend = grab("Renderer Utilization %")
        tile = grab("Tiler Utilization %")
        in_use_gb = grab("In use system memory") / (1024 ** 3)
        return util, rend, tile, in_use_gb
    except Exception:
        return 0, 0, 0, 0.0

def get_smc_temps_and_fans():
    cpu_temp = None
    gpu_temp = None
    try:
        iokit = ctypes.cdll.LoadLibrary("/System/Library/Frameworks/IOKit.framework/IOKit")
        iokit.IOServiceMatching.argtypes = [ctypes.c_char_p]; iokit.IOServiceMatching.restype = ctypes.c_void_p
        iokit.IOServiceGetMatchingService.argtypes = [ctypes.c_uint, ctypes.c_void_p]; iokit.IOServiceGetMatchingService.restype = ctypes.c_uint
        iokit.IOServiceOpen.argtypes = [ctypes.c_uint, ctypes.c_uint, ctypes.c_uint, ctypes.POINTER(ctypes.c_uint)]; iokit.IOServiceOpen.restype = ctypes.c_int
        iokit.IOConnectCallStructMethod.argtypes = [ctypes.c_uint, ctypes.c_uint, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.POINTER(ctypes.c_size_t)]; iokit.IOConnectCallStructMethod.restype = ctypes.c_int
        libc = ctypes.cdll.LoadLibrary("/usr/lib/libSystem.B.dylib"); libc.mach_task_self.restype = ctypes.c_uint
        svc = iokit.IOServiceGetMatchingService(0, iokit.IOServiceMatching(b"AppleSMC"))
        conn = ctypes.c_uint(0)
        if iokit.IOServiceOpen(svc, libc.mach_task_self(), 0, ctypes.byref(conn)) == 0:
            def rflt(k):
                key = struct.unpack(">I", k.encode("ascii"))[0]
                inp = bytearray(80); outb = bytearray(80); struct.pack_into("<I", inp, 0, key); inp[42] = 9
                osz = ctypes.c_size_t(80)
                if iokit.IOConnectCallStructMethod(conn.value, 2, bytes(inp), 80, (ctypes.c_char * 80).from_buffer(outb), ctypes.byref(osz)) != 0: return None
                dsz = struct.unpack_from("<I", outb, 28)[0]
                if dsz != 4: return None
                inp2 = bytearray(80); outb2 = bytearray(80); struct.pack_into("<I", inp2, 0, key); struct.pack_into("<I", inp2, 28, dsz); inp2[42] = 5
                osz2 = ctypes.c_size_t(80)
                if iokit.IOConnectCallStructMethod(conn.value, 2, bytes(inp2), 80, (ctypes.c_char * 80).from_buffer(outb2), ctypes.byref(osz2)) != 0: return None
                v = struct.unpack("<f", bytes(outb2[48:52]))[0]
                return v if 15.0 < v < 115.0 else None
            c_vals = [v for k in ("Tp01", "Tp05", "Tp09", "Tp0D", "Tp0b", "Tp0f", "Te05", "Te0S", "Te09", "Te0H", "Te0L", "Te0P", "TCMb") if (v := rflt(k)) is not None]
            g_vals = [v for k in ("Tg05", "Tg0D", "Tg0f", "Tg0j", "Tg1b") if (v := rflt(k)) is not None]
            if c_vals: cpu_temp = int(round(max(c_vals)))
            if g_vals: gpu_temp = int(round(max(g_vals)))
    except Exception:
        pass

    fans = []
    try:
        out = subprocess.check_output([SMC_BIN, "fans"], text=True)
        cur = None
        for line in out.splitlines():
            m = re.match(r"^(\d+):\s+Fan", line)
            if m:
                cur = {"id": int(m.group(1)), "actual": 0.0, "min": 2317.0, "max": 7000.0, "target": 0.0, "mode": "auto"}
                fans.append(cur)
            elif cur is not None:
                if line.startswith("Actual speed:"):
                    v = float(line.split(":")[1].strip())
                    cur["actual"] = max(0.0, v)
                elif line.startswith("Minimal speed:"):
                    cur["min"] = float(line.split(":")[1].strip())
                elif line.startswith("Maximum speed:"):
                    cur["max"] = float(line.split(":")[1].strip())
                elif line.startswith("Target speed:"):
                    v = float(line.split(":")[1].strip())
                    cur["target"] = max(0.0, v)
                elif line.startswith("Mode:"):
                    cur["mode"] = line.split(":")[1].strip()
    except Exception:
        pass
    return cpu_temp, gpu_temp, fans

def main():
    cpu_pct, mem_pct, mem_used, mem_total, load_str, chip = get_cpu_mem_load()
    gpu_util, gpu_rend, gpu_tile, gpu_mem = get_gpu()
    cpu_temp, gpu_temp, fans = get_smc_temps_and_fans()

    max_rpm = int(round(max((f["actual"] for f in fans), default=0)))
    max_cap = max((f["max"] for f in fans), default=7000.0)
    fan_pct = min(100, int(round((max_rpm / max_cap) * 100))) if max_rpm > 0 else 0
    is_manual = any(f["mode"] == "forced" for f in fans)
    fan_mode = "MANUAL" if is_manual else "AUTO"
    if len(fans) >= 2:
        r0, r1 = int(round(fans[0]["actual"])), int(round(fans[1]["actual"]))
        fan_rpm_str = f"{r0} / {r1} RPM" if (r0 > 0 or r1 > 0) else "0 RPM (silent)"
    elif len(fans) == 1:
        r0 = int(round(fans[0]["actual"]))
        fan_rpm_str = f"{r0} RPM" if r0 > 0 else "0 RPM (silent)"
    else:
        fan_rpm_str = "N/A"

    # Compact fan badge in bar only when fans are active or forced
    if is_manual:
        fan_bar = f"{max_rpm // 1000}.{(max_rpm % 1000) // 100}k" if max_rpm >= 1000 else "MAN"
    elif max_rpm >= 1000:
        fan_bar = f"{max_rpm // 1000}.{(max_rpm % 1000) // 100}k"
    else:
        fan_bar = ""

    out = {
        "chip": chip,
        "cpu": str(cpu_pct),
        "cpuValue": round(cpu_pct / 100.0, 3),
        "cpuTemp": f"{cpu_temp}°C" if cpu_temp is not None else "--",
        "load": load_str,
        "mem": str(mem_pct),
        "memValue": round(mem_pct / 100.0, 3),
        "memDetail": f"{mem_used:.1f} / {mem_total:.0f} GiB",
        "gpu": str(gpu_util),
        "gpuValue": round(gpu_util / 100.0, 3),
        "gpuTemp": f"{gpu_temp}°C" if gpu_temp is not None else "--",
        "gpuMem": f"{gpu_mem:.1f} GiB",
        "gpuDetail": f"Rend {gpu_rend}% · Tile {gpu_tile}% · {gpu_mem:.1f} GiB",
        "fanMode": fan_mode,
        "fanRpm": fan_rpm_str,
        "fanBar": fan_bar,
        "fanValue": round(fan_pct / 100.0, 3),
        "cmdAuto": f"/usr/bin/python3 {FANCTL} auto",
        "cmdQuiet": f"/usr/bin/python3 {FANCTL} quiet",
        "cmdMed": f"/usr/bin/python3 {FANCTL} med",
        "cmdMax": f"/usr/bin/python3 {FANCTL} max",
        "cmdStats": "open -b eu.exelban.Stats"
    }
    print(json.dumps(out))

if __name__ == "__main__":
    main()
