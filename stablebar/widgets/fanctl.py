#!/usr/bin/env python3
"""Safe Apple Silicon SMC fan preset controller.

Reads fan telemetry unprivileged via Stats.app's bundled smc tool.
Privileged writes require a root-owned, non-user-writable helper at
/usr/local/libexec/fanctl-smc (never runs a user-writable .app binary as root).
"""
import os, re, stat, subprocess, sys, time

READ_SMC = "/Applications/Stats.app/Contents/Resources/smc"
PRIV_HELPER = "/usr/local/libexec/fanctl-smc"

def is_root_locked(path):
    """Verify path and every parent directory are root-owned and not group/other-writable."""
    real = os.path.realpath(path)
    try:
        st = os.lstat(real)
    except OSError:
        return False
    if not stat.S_ISREG(st.st_mode) or st.st_uid != 0 or (st.st_mode & 0o022) != 0 or (st.st_mode & 0o111) == 0:
        return False
    cur = os.path.dirname(real)
    while True:
        try:
            dst = os.lstat(cur)
        except OSError:
            return False
        if dst.st_uid != 0 or (dst.st_mode & 0o022) != 0:
            return False
        parent = os.path.dirname(cur)
        if parent == cur:
            break
        cur = parent
    return True

def get_fans():
    out = subprocess.check_output([READ_SMC, "fans"], text=True)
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

def run_priv(args):
    res = subprocess.run(["sudo", "-n", PRIV_HELPER, *args], text=True, capture_output=True)
    combined = (res.stdout + "\n" + res.stderr).lower()
    if res.returncode != 0 or "error" in combined or "fail" in combined:
        return f"{PRIV_HELPER} {' '.join(args)} failed (rc={res.returncode}): {res.stdout.strip()} {res.stderr.strip()}".strip()
    return None

def restore_auto(fan_ids):
    errors = []
    for fid in fan_ids:
        err = run_priv(["fan", str(fid), "-m", "0"])
        if err:
            errors.append(err)
    err = run_priv(["reset"])
    if err:
        errors.append(err)
    time.sleep(0.2)
    try:
        after = {f["id"]: f for f in get_fans()}
    except Exception as exc:
        errors.append(f"Readback failed after auto restore: {exc}")
        return errors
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
    if preset not in ("auto", "quiet", "med", "max"):
        sys.exit(2)

    if not is_root_locked(PRIV_HELPER):
        # Fall back cleanly to Stats.app UI if no root-locked helper is installed
        subprocess.run(["open", "-b", "eu.exelban.Stats"], check=False)
        sys.stderr.write(f"Privileged helper {PRIV_HELPER} not installed/root-locked; opened Stats.app instead.\n")
        sys.exit(1)

    try:
        fans = get_fans()
    except Exception as exc:
        sys.stderr.write(f"Failed to read fans: {exc}\n")
        sys.exit(1)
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
        err = run_priv(["fan", str(fid), "-v", str(targets[fid])])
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
    verify_errs = []
    try:
        after = {f["id"]: f for f in get_fans()}
    except Exception as exc:
        verify_errs.append(f"Readback failed after preset {preset}: {exc}")
        after = {}

    if not verify_errs:
        for fid in fan_ids:
            f = after.get(fid)
            if f is None:
                verify_errs.append(f"Fan {fid} missing from readback after preset {preset}")
            elif f["mode"] != "forced" or f["target"] is None or abs(f["target"] - targets[fid]) > 50:
                verify_errs.append(f"Fan {fid} did not accept target {targets[fid]}: {f}")

    if verify_errs:
        rec_errs = restore_auto(fan_ids)
        if rec_errs:
            verify_errs.append("Automatic recovery also reported errors:")
            verify_errs.extend(rec_errs)
        sys.stderr.write("\n".join(verify_errs) + "\n")
        sys.exit(1)

if __name__ == "__main__":
    main()
