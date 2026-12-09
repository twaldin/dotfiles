#!/usr/bin/env python3
"""Safe Apple Silicon SMC fan preset controller using Stats.app's bundled smc tool."""
import re, subprocess, sys

SMC = "/Applications/Stats.app/Contents/Resources/smc"

def get_fans():
    out = subprocess.check_output([SMC, "fans"], text=True)
    fans = []
    cur = None
    for line in out.splitlines():
        m = re.match(r"^(\d+):\s+Fan", line)
        if m:
            cur = {"id": int(m.group(1)), "min": 2317.0, "max": 6800.0}
            fans.append(cur)
        elif cur is not None:
            if line.startswith("Minimal speed:"):
                cur["min"] = float(line.split(":")[1].strip())
            elif line.startswith("Maximum speed:"):
                cur["max"] = float(line.split(":")[1].strip())
    return fans

def main():
    if len(sys.argv) != 2:
        sys.exit(2)
    preset = sys.argv[1].strip().lower()
    fans = get_fans()
    if not fans:
        sys.exit(1)
    if preset == "auto":
        for f in fans:
            subprocess.run(["sudo", "-n", SMC, "fan", str(f["id"]), "-m", "0"], check=False, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        subprocess.run(["sudo", "-n", SMC, "reset"], check=False, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        return
    fracs = {"quiet": 0.25, "med": 0.55, "max": 1.0}
    if preset not in fracs:
        sys.exit(2)
    frac = fracs[preset]
    for f in fans:
        target = int(round(f["min"] + (f["max"] - f["min"]) * frac))
        target = max(int(f["min"]), min(int(f["max"]), target))
        subprocess.run(["sudo", "-n", SMC, "fan", str(f["id"]), "-v", str(target)], check=False, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

if __name__ == "__main__":
    main()
