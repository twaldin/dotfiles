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
        return f"smc {' '.join(args)} failed (rc={res.returncode}): {res.stdout.strip()} {res.stderr.strip()}".strip()
    return None

def restore_auto(fan_ids):
    errors = []
    for fid in fan_ids:
        err = run_smc(["fan", str(fid), "-m", "0"])
        if err:
            errors.append(err)
    err = run_smc(["reset"])
    if err:
        errors.append(err)
    time.sleep(0.2)
    after = {f["id"]: f for f in get_fans()}
    for fid in fan_ids:
        f = after.get(fid)
        if f is None:
            errors.append(f"Fan {fid} missing from readback after auto restore")
        elif f["mode"] not in ("automatic", "auto3"):
            errors.append(f"Fan {fid} not automatic after restore (mode={f['mode']!r})")
    return errors

def main():
    if len(sys.argv) != 2:
        sys.exit(2)
    preset = sys.argv[1].strip().lower()
    fans = get_fans()
    if not fans:
        sys.stderr.write("No fans detected via smc\n")
        sys.exit(1)
    fan_ids = [f["id"] for f in fans]

    if preset == "auto":
        errs = restore_auto(fan_ids)
        if errs:
            sys.stderr.write("\n".join(errs) + "\n")
            sys.exit(1)
        return

    fracs = {"quiet": 0.25, "med": 0.55, "max": 1.0}
    if preset not in fracs:
        sys.exit(2)
    frac = fracs[preset]

    # Validate ALL fan limits before writing ANY fan
    targets = {}
    for f in fans:
        if f["min"] is None or f["max"] is None or f["min"] <= 0 or f["max"] <= f["min"]:
            sys.stderr.write(f"Invalid fan RPM limits for fan {f['id']}: min={f['min']} max={f['max']}\n")
            sys.exit(1)
        target = int(round(f["min"] + (f["max"] - f["min"]) * frac))
        targets[f["id"]] = max(int(f["min"]), min(int(f["max"]), target))

    # Write all fans; on any failure, attempt automatic recovery across every fan
    write_err = None
    for fid in fan_ids:
        err = run_smc(["fan", str(fid), "-v", str(targets[fid])])
        if err:
            write_err = err
            break

    if write_err:
        rec_errs = restore_auto(fan_ids)
        msg = [write_err]
        if rec_errs:
            msg.append("Automatic recovery also reported errors:")
            msg.extend(rec_errs)
        sys.stderr.write("\n".join(msg) + "\n")
        sys.exit(1)

    time.sleep(0.2)
    after = {f["id"]: f for f in get_fans()}
    verify_errs = []
    for fid in fan_ids:
        f = after.get(fid)
        if f is None:
            verify_errs.append(f"Fan {fid} missing from readback after preset {preset}")
        elif f["mode"] != "forced" or f["target"] is None or abs(f["target"] - targets[fid]) > 50:
            verify_errs.append(f"Fan {fid} did not accept target {targets[fid]}: {f}")
    if verify_errs:
        rec_errs = restore_auto(fan_ids)
        verify_errs.extend(rec_errs)
        sys.stderr.write("\n".join(verify_errs) + "\n")
        sys.exit(1)

if __name__ == "__main__":
    main()
