"""Exercise the installed runtime diagnostic without touching the host driver."""

import json
import os
from pathlib import Path
import subprocess
import sys


def verify(binary, expected):
    env = dict(os.environ, RMW_IMPLEMENTATION="rmw_agnocast")
    env.pop("LD_PRELOAD", None)

    def check(code, status, *flags):
        result = subprocess.run([binary, "--json", *flags], env=env, capture_output=True,
                                text=True, timeout=10)
        if result.returncode != code:
            raise RuntimeError(result)
        info = json.loads(result.stdout)
        if info["status"] != status:
            raise RuntimeError(info)
        return info

    bare = check(1, "error")
    if bare["hook_registered"]:
        raise RuntimeError(bare)
    if expected == "missing":
        if bare["device"] or bare["deferred_history"] is not None or not bare["errno"]:
            raise RuntimeError(bare)
        return

    hook = env.get("AGNOCAST_HOOK")
    if not hook:
        sys.exit(77)
    if not Path(hook).is_absolute() or not Path(hook).is_file():
        raise ValueError(hook)
    env["LD_PRELOAD"] = hook
    active = check(0, expected)
    strict = check(0 if expected == "ready" else 1, expected, "--require-deferred-history")
    if active != strict or active["deferred_history"] != (expected == "ready"):
        raise RuntimeError((active, strict))
    if not active["device"] or not active["hook_registered"] or not active["rmw_selected"]:
        raise RuntimeError(active)
    env.pop("RMW_IMPLEMENTATION")
    if check(1, "error")["rmw_selected"]:
        raise RuntimeError("unexpected middleware selection")


if __name__ == "__main__":
    verify(sys.argv[1], sys.argv[2])
