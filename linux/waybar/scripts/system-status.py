#!/usr/bin/env python3
"""Waybar custom/system: one CPU · RAM · GPU · Disk button.

Runs as a continuous Waybar script and prints one JSON line every INTERVAL
seconds. nvidia-smi stays open in loop mode, so the driver is not
re-initialised on every update.
"""
import html
import json
import os
import signal
import subprocess
import sys
import threading
import time

INTERVAL = 2
MUTED, DIM, AMBER, RED = "#808080", "#4a4a4a", "#fbbf24", "#f87171"
GPU_QUERY = "temperature.gpu,utilization.gpu,memory.used,memory.total,fan.speed,power.draw,name"


def cpu_times():
    with open("/proc/stat") as f:
        v = [int(x) for x in f.readline().split()[1:9]]
    return sum(v), v[3] + v[4]


def memory():
    info = {}
    with open("/proc/meminfo") as f:
        for line in f:
            key, value = line.split(":", 1)
            info[key] = int(value.split()[0]) * 1024
    return info["MemTotal"] - info["MemAvailable"], info["MemTotal"]


def disk(path="/"):
    st = os.statvfs(path)
    used = (st.f_blocks - st.f_bfree) * st.f_frsize
    free = st.f_bavail * st.f_frsize
    return used, st.f_blocks * st.f_frsize, free, used * 100 / (used + free) if used + free else 0


def cpu_temp_path():
    """Package temperature input of the CPU sensor driver, if any."""
    root = "/sys/class/hwmon"
    for entry in sorted(os.listdir(root)):
        base = os.path.join(root, entry)
        try:
            with open(os.path.join(base, "name")) as f:
                if f.read().strip() not in ("k10temp", "zenpower", "coretemp"):
                    continue
        except OSError:
            continue
        for i in range(1, 17):
            try:
                with open(os.path.join(base, f"temp{i}_label")) as f:
                    if f.read().strip() in ("Tctl", "Tdie", "Package id 0"):
                        return os.path.join(base, f"temp{i}_input")
            except OSError:
                pass
        return os.path.join(base, "temp1_input")
    return None


def read_temp(path):
    try:
        with open(path) as f:
            return int(f.read()) / 1000
    except (OSError, TypeError, ValueError):
        return None


class Gpu(threading.Thread):
    """Keeps the latest nvidia-smi sample; latest is None until one arrives."""

    def __init__(self):
        super().__init__(daemon=True)
        self.latest = None
        self.proc = None

    def run(self):
        cmd = ["nvidia-smi", f"--query-gpu={GPU_QUERY}", "--format=csv,noheader,nounits", "-l", str(INTERVAL)]
        while True:
            try:
                self.proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
            except OSError:
                return
            for line in self.proc.stdout:
                self.latest = self.parse(line)
            self.proc.wait()
            self.latest = None
            time.sleep(10)

    @staticmethod
    def parse(line):
        parts = line.strip().split(", ", 6)
        if len(parts) < 7:
            return None

        def num(s):
            try:
                return float(s)
            except ValueError:
                return None

        temp, util, used, total, fan, power = (num(p) for p in parts[:6])
        if temp is None or util is None:
            return None
        return {"temp": temp, "util": util, "used": used, "total": total, "fan": fan, "power": power,
                "name": parts[6].removeprefix("NVIDIA ")}

    def stop(self):
        if self.proc and self.proc.poll() is None:
            self.proc.kill()


def label(name):
    return f"<span foreground='{MUTED}'>{name}</span>"


def tint(text, color):
    return f"<span foreground='{color}'>{text}</span>" if color else text


def render(cpu, temp, load, mem, dsk, gpu):
    mem_used, mem_total = mem
    disk_used, disk_total, disk_free, disk_pct = dsk
    gib = 1024 ** 3
    cpu_hot = temp is not None and temp >= 90
    gpu_hot = gpu is not None and gpu["temp"] >= 80
    disk_color = RED if disk_pct >= 92 else AMBER if disk_pct >= 85 else None

    parts = [f"{label('CPU')} {tint('%.0f%%' % cpu, AMBER if cpu_hot else None)}",
             f"{label('RAM')} {mem_used / gib:.1f}G"]
    if gpu:
        parts.append(f"{label('GPU')} {tint('%.0f°C' % gpu['temp'], AMBER if gpu_hot else None)}")
    parts.append(f"{label('Disk')} {tint('%.0f%%' % disk_pct, disk_color)}")

    lines = [
        f"CPU {cpu:.0f}%" + (f" · {temp:.0f}°C" if temp is not None else "") + f" · load {load}",
        f"RAM {mem_used / gib:.1f} / {mem_total / gib:.1f} GiB ({mem_used * 100 / mem_total:.0f}%)",
        f"Disk {disk_used / gib:.0f} / {disk_total / gib:.0f} GiB ({disk_pct:.0f}%) · {disk_free / gib:.0f} GiB free",
    ]
    if gpu:
        vram = f" · VRAM {gpu['used'] / 1024:.1f} / {gpu['total'] / 1024:.1f} GiB" if gpu["used"] and gpu["total"] else ""
        lines.append(f"GPU {html.escape(gpu['name'])} · {gpu['temp']:.0f}°C · {gpu['util']:.0f}%{vram}")
    lines.append("Click: system details · Right-click: fan control")
    return {
        "text": f" <span foreground='{DIM}'>·</span> ".join(parts),
        "tooltip": "\n".join(lines),
        "class": "warning" if cpu_hot or gpu_hot or disk_color else "normal",
    }


def main():
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))
    gpu = Gpu()
    gpu.start()
    temp_path = cpu_temp_path()
    prev = cpu_times()
    time.sleep(0.5)  # first CPU delta and nvidia-smi sample
    try:
        while True:
            total, idle = cpu_times()
            dt = total - prev[0]
            cpu = max(0.0, min(100.0, 100 * (1 - (idle - prev[1]) / dt))) if dt > 0 else 0.0
            prev = (total, idle)
            with open("/proc/loadavg") as f:
                load = " ".join(f.read().split()[:3])
            payload = render(cpu, read_temp(temp_path), load, memory(), disk(), gpu.latest)
            print(json.dumps(payload, ensure_ascii=False), flush=True)
            time.sleep(INTERVAL)
    except BrokenPipeError:  # Waybar closed the pipe
        os.dup2(os.open(os.devnull, os.O_WRONLY), sys.stdout.fileno())
    finally:
        gpu.stop()


if __name__ == "__main__":
    main()
