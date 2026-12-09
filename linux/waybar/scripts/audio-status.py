#!/usr/bin/env python3
"""Waybar custom/audio (one Vol · Mic button) and the waybar-popup audio feed.

  audio-status.py          continuous Waybar script: a JSON line on start, on
                           every sink/source/server change and every 10 s
  audio-status.py --popup  one snapshot as tab-separated lines for waybar-popup:
                             out|in      <volume%> <muted 0/1> <description>
                             sink|source <pipewire id> <default 0/1> <description>
"""
import ctypes
import html
import json
import os
import re
import select
import signal
import subprocess
import sys
import time

MUTED, DIM, RED = "#808080", "#4a4a4a", "#f87171"
EVENT = re.compile(rb"^Event '\w+' on (?:sink|source|server)(?: #\d+)?$")
PACTL_ENV = {**os.environ, "LC_ALL": "C"}  # pactl translates its event lines; the parser needs the English ones
PARENT_PID = os.getpid()


def die_with_parent():
    """Child setup: if this script dies, even by SIGKILL, the kernel kills pactl with it.

    PDEATHSIG only fires for a parent that dies after it is set, so the parent is re-checked right after; pactl
    never runs if this script already went away (or if the signal could not be armed)."""
    try:
        armed = ctypes.CDLL(None).prctl(1, signal.SIGKILL) == 0  # PR_SET_PDEATHSIG
    except (OSError, AttributeError):
        armed = False
    if not armed:
        os._exit(1)
    if os.getppid() != PARENT_PID:
        os._exit(0)


def pactl_json(*args):
    try:
        out = subprocess.run(["pactl", "-f", "json", *args], capture_output=True, encoding="utf-8", errors="replace",
                             timeout=3, env=PACTL_ENV, preexec_fn=die_with_parent)
        return json.loads(out.stdout) if out.returncode == 0 else None
    except (OSError, subprocess.TimeoutExpired, ValueError):
        return None


def volume(node):
    values = [ch["value"] for ch in node.get("volume", {}).values() if isinstance(ch, dict) and "value" in ch]
    return round(max(values) * 100 / 65536) if values else 0


def clean(text):
    return " ".join(str(text).split())


def snapshot():
    info = pactl_json("info")
    if info is None:
        return None
    sinks = pactl_json("list", "sinks") or []
    sources = pactl_json("list", "sources") or []

    def side(nodes, default_name):
        node = next((n for n in nodes if n.get("name") == default_name), None)
        return None if node is None else {"volume": volume(node), "muted": bool(node.get("mute")),
                                          "desc": clean(node.get("description") or node.get("name", ""))}

    def devices(nodes, default_name):
        return [(n.get("properties", {}).get("object.id", ""), n.get("name") == default_name,
                 clean(n.get("description") or n.get("name", "")))
                for n in nodes if n.get("properties", {}).get("device.class") != "monitor"]

    return {
        "out": side(sinks, info.get("default_sink_name")),
        "in": side(sources, info.get("default_source_name")),
        "sinks": devices(sinks, info.get("default_sink_name")),
        "sources": devices(sources, info.get("default_source_name")),
    }


def popup(snap):
    if snap is None:
        sys.exit(1)
    for tag in ("out", "in"):
        if snap[tag]:
            print(tag, snap[tag]["volume"], int(snap[tag]["muted"]), snap[tag]["desc"], sep="\t")
    for tag, nodes in (("sink", snap["sinks"]), ("source", snap["sources"])):
        for node_id, default, desc in nodes:
            if node_id:
                print(tag, node_id, int(default), desc, sep="\t")


def bar(snap):
    if snap is None:
        return {"text": f"<span foreground='{RED}'>●</span> <span foreground='{MUTED}'>Audio</span> off",
                "tooltip": "PipeWire is not running", "class": "muted"}

    def part(name, side):
        label = f"<span foreground='{MUTED}'>{name}</span>"
        if side is None:
            return f"{label} --"
        if side["muted"]:
            return f"<span foreground='{RED}'>●</span> {label} muted"
        return f"{label} {side['volume']}%"

    def describe(kind, side):
        if side is None:
            return f"{kind}: none"
        return f"{kind}: {html.escape(side['desc'])} · {side['volume']}%" + (" (muted)" if side["muted"] else "")

    return {
        "text": f"{part('Vol', snap['out'])} <span foreground='{DIM}'>·</span> {part('Mic', snap['in'])}",
        "tooltip": "\n".join([describe("Output", snap["out"]), describe("Input", snap["in"]),
                              "Click: audio · Scroll: volume · Right-click: mute"]),
        "class": "muted" if snap["out"] and snap["out"]["muted"] else "normal",
    }


def emit():
    print(json.dumps(bar(snapshot()), ensure_ascii=False), flush=True)


def watch():
    emit()
    while True:
        try:
            proc = subprocess.Popen(["pactl", "subscribe"], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                    env=PACTL_ENV, preexec_fn=die_with_parent)
        except OSError:
            time.sleep(10)
            emit()
            continue
        fd, pending = proc.stdout.fileno(), b""
        try:
            while True:
                if not select.select([fd], [], [], 10)[0]:
                    emit()  # heartbeat; also notices when Waybar has gone away
                    continue
                chunk = os.read(fd, 4096)
                if not chunk:
                    break
                lines = (pending + chunk).split(b"\n")
                pending = lines.pop()
                if any(EVENT.match(line.strip()) for line in lines):
                    while select.select([fd], [], [], 0.05)[0]:  # coalesce a burst into one update
                        more = os.read(fd, 4096)
                        if not more:
                            break
                        pending = (pending + more).split(b"\n")[-1]
                    emit()
        finally:
            proc.kill()
            proc.wait()
        time.sleep(1)
        emit()


def main():
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))  # subprocess.run / the finally below then kill pactl
    if sys.argv[1:] == ["--popup"]:
        popup(snapshot())
        return
    try:
        watch()
    except BrokenPipeError:  # Waybar closed the pipe
        os.dup2(os.open(os.devnull, os.O_WRONLY), sys.stdout.fileno())


if __name__ == "__main__":
    main()
