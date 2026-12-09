#!/usr/bin/env python3
"""Safe Apple Silicon SMC fan preset controller using Stats.app's bundled smc tool."""
import re, subprocess, sys, time

SMC = "/Applications/Stats.app/Contents/Resources/smc"

def get_fans():
    out = subprocess.check_output([SMC, "fans"], text=True)
    fans = []
    cur = None
    for line in out.splitlines():
        m = re.match(r"^(\d+):\s+\S", line)
        if m:
            cur = {"id": int(m.group(1)), "min": None, "max": None, "mode": "", "target": None}
            fans.append(cur)
        elif cur is not None:
            if line.startswith("Minimal speed:"):
                cur["min"] = float(line.split(":", 1)[1].strip())
            elif line.startswith("Maximum speed:"):
                cur["max"] = float(line.split(":", 1)[1].strip())
            elif line.startswith("Target speed:"):
                cur["target"] = float(line.split(":", 1)[1].strip())
            elif line.startswith("Mode:"):
                cur["mode"] = line.split(":", 1)[1].strip().lower()
    return fans

def run_smc(args):
    res = subprocess.run(["sudo", "-n", SMC, *args], text=True, capture_output=True)
    combined = (res.stdout + "\n" + res.stderr).lower()
    if res.returncode != 0 or "error" in combined or "fail" in combined:
        sys.stderr.write(f"smc {' '.join(args)} failed (rc={res.returncode}): {res.stdout.strip()} {res.stderr.strip()}\n")
        sys.exit(1)

def main():
    if len(sys.argv) != 2:
        sys.exit(2)
    preset = sys.argv[1].strip().lower()
    fans = get_fans()
    if not fans:
        sys.stderr.write("No fans detected via smc\n")
        sys.exit(1)

    if preset == "auto":
        for f in fans:
            run_smc(["fan", str(f["id"]), "-m", "0"])
        run_smc(["reset"])
        time.sleep(0.2)
        after = get_fans()
        if any(f["mode"] == "forced" for f in after):
            sys.stderr.write(f"Failed to restore automatic fan mode: {after}\n")
            sys.exit(1)
        return

    fracs = {"quiet": 0.25, "med": 0.55, "max": 1.0}
    if preset not in fracs:
        sys.exit(2)
    frac = fracs[preset]

    targets = {}
    for f in fans:
        if f["min"] is None or f["max"] is None or f["min"] <= 0 or f["max"] <= f["min"]:
            sys.stderr.write(f"Invalid fan RPM limits for fan {f['id']}: min={f['min']} max={f['max']}\n")
            sys.exit(1)
        target = int(round(f["min"] + (f["max"] - f["min"]) * frac))
        target = max(int(f["min"]), min(int(f["max"]), target))
        targets[f["id"]] = target
        run_smc(["fan", str(f["id"]), "-v", str(target)])

    time.sleep(0.2)
    after = get_fans()
    for f in after:
        exp = targets.get(f["id"])
        if exp is None:
            continue
        if f["mode"] != "forced" or f["target"] is None or abs(f["target"] - exp) > 50:
            sys.stderr.write(f"Fan {f['id']} did not accept manual target {exp}: {f}\n")
            sys.exit(1)

if __name__ == "__main__":
    main()
