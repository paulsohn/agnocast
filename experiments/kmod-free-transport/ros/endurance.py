"""Focused Linux endurance run for the device-free adapter, in a private container."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
QUAL = HERE.parents[2] / "qualification"
sys.path.insert(0, str(QUAL / "endurance"))
from traffic import payload, save


def rejoin():
    import rclpy
    from rclpy.callback_groups import MutuallyExclusiveCallbackGroup
    from rclpy.qos import QoSProfile, DurabilityPolicy, HistoryPolicy
    from std_msgs.msg import String

    rclpy.init()
    node = rclpy.create_node("replay_churn", enable_rosout=False)
    topic = "/pilot/retained"
    qos = QoSProfile(history=HistoryPolicy.KEEP_ALL, durability=DurabilityPolicy.TRANSIENT_LOCAL)
    writers = [node.create_publisher(String, topic, qos) for _ in range(3)]
    expected = [payload(i) for i in range(6)]
    for index, text in zip((1, 0, 0, 2, 1, 2), expected):
        writers[index].publish(String(data=text))
    count = 0
    own = Path("/proc/self/fd")
    while not Path("finish").exists():
        values = []
        group = MutuallyExclusiveCallbackGroup()
        sub = node.create_subscription(String, topic, lambda msg: values.append(msg.data),
                                       qos, callback_group=group)
        if sub.get_publisher_count() != 3:
            raise RuntimeError("late subscription did not match all writers")
        active = len(list(own.iterdir()))
        limit = time.monotonic() + 3
        take = 1 if count % 2 else 6
        while len(values) < take and time.monotonic() < limit:
            rclpy.spin_once(node, timeout_sec=0.1)
        if values != expected[:take] or not node.destroy_subscription(sub):
            raise RuntimeError(f"durable replay failed at join {count}, got {len(values)}")
        del sub, group
        count += 1
        save("joins", count)
        time.sleep(0.08)
        idle = resources(os.getpid())
        if count == 1:
            baseline = idle
        elif over_budget(idle, baseline):
            raise RuntimeError(f"rejoin idle growth at {count}: {idle} vs {baseline}")
        if count % 100 == 1:
            print(json.dumps(dict(join=count, active_fds=active, idle=idle)), flush=True)
        time.sleep(0.02)
    node.destroy_node()
    rclpy.shutdown()


def stress(args):
    sys.path.insert(0, str(QUAL / "reliability/recovery"))
    import crash

    crash.probe = str(args.probe)
    for case in ("owner", "reader"):
        crash.pair(case)
    subprocess.run(["ctest", "--test-dir", args.tests, "-R",
                    "^(history|interleaved|buffer_loan_ipc|buffer_pressure|poll_events)$",
                    "--no-tests=error", "--output-on-failure"], check=True)
    subprocess.run([sys.executable, HERE / "mesh.py", args.mesh, "--concurrent"], check=True)


def resources(pid):
    root = Path("/proc") / str(pid)
    status = dict(line.split(":", 1) for line in (root / "status").read_text().splitlines())
    pool = 0
    shared = False
    for line in (root / "smaps").read_text().splitlines():
        if "-" in line.split()[0]:
            shared = "/memfd:agnocast-iox" in line
        elif shared and line.startswith("Rss:"):
            pool += int(line.split()[1])
    return [int(status["VmRSS"].split()[0]), int(status["Threads"]),
            len(list((root / "fd").iterdir())), pool]


def over_budget(values, baseline):
    return any(x > b + budget for x, b, budget in zip(values, baseline, (65536, 4, 16)))


def run(args, root, children):
    def start(role, *cmd, **env):
        children[role] = subprocess.Popen(cmd, cwd=root, env={**os.environ, **env})

    def counts():
        return [int((root / key).read_text()) if (root / key).exists() else -1
                for key in ("sent", "received", "churned", "joins")]

    def check():
        for role, child in children.items():
            if child.poll() is not None:
                raise RuntimeError(f"{role} exited {child.returncode}")

    hook = os.environ["AGNOCAST_HOOK"]
    for role in ("reader", "writer", "churn"):
        start(role, sys.executable, QUAL / "endurance/traffic.py", role, LD_PRELOAD=hook)
    start("rejoin", sys.executable, HERE / "endurance.py", "rejoin",
          LD_PRELOAD=hook, RMW_AGNOCAST_TRANSIENT_HISTORY_LIMIT="6")
    roles = list(children)
    limit = time.monotonic() + 15
    while min(counts()) < 3:
        check()
        if time.monotonic() >= limit:
            raise TimeoutError("stream or replay startup")
        time.sleep(0.1)
    start_time = time.monotonic()
    boot = time.clock_gettime(time.CLOCK_BOOTTIME)
    baseline = None
    rounds = 0
    sample = 5
    while True:
        elapsed = time.monotonic() - start_time
        if abs(time.clock_gettime(time.CLOCK_BOOTTIME) - boot - elapsed) > 0.5:
            raise RuntimeError("suspended")
        if "stress" in children and children["stress"].poll() is not None:
            rc = children.pop("stress").wait()
            if rc:
                raise RuntimeError(f"stress exited {rc}")
        check()
        if elapsed >= sample:
            current = counts()
            stats = {k: resources(children[k].pid) for k in roles}
            print(json.dumps(dict(seconds=round(elapsed, 2), counts=current, resources=stats,
                                  names=len(list(Path("/dev/shm").glob("iox2_*_experiment_*"))))),
                  flush=True)
            if baseline:
                if any(x <= y for x, y in zip(current, previous)):
                    raise RuntimeError("progress stalled")
                for k in roles:
                    # The rejoin worker checks its own idle resources after
                    # every teardown. Here we also record transient peaks.
                    if k != "rejoin" and over_budget(stats[k], baseline[k]):
                        raise RuntimeError(f"growth limit exceeded by {k}")
            else:
                baseline = stats
            previous = current
            sample = elapsed + 10
        if elapsed >= args.seconds:
            if "stress" not in children:
                break
        elif elapsed >= 60 * rounds and "stress" not in children:
            start("stress", sys.executable, *sys.argv, "--stress")
            rounds += 1
        time.sleep(0.1)
    (root / "finish").touch()
    for role in roles:
        if children[role].wait(timeout=15):
            raise RuntimeError(f"drain failed for {role}")
    stale = list(Path("/dev/shm").glob("iox2_*_experiment_*"))
    if stale:
        raise RuntimeError(f"leftover connection names: {stale[:5]} ({len(stale)} total)")
    sent, received, churn, joins = counts()
    if sent != received or not (root / "drained").exists():
        raise RuntimeError("incomplete drain")
    print(json.dumps(dict(passed=True, seconds=round(time.monotonic()-start_time, 2),
                          rounds=rounds, delivered=sent+1, churn=churn, joins=joins)), flush=True)


if __name__ == "__main__":
    if Path("/dev/agnocast").exists() or os.environ.get("RMW_IMPLEMENTATION") != "rmw_agnocast":
        raise RuntimeError("expected private kernel-free container")
    if sys.argv[1:] == ["rejoin"]:
        rejoin()
        sys.exit()
    parser = argparse.ArgumentParser()
    for key in ("tests", "mesh", "probe"):
        parser.add_argument("--" + key, type=Path, required=True)
    parser.add_argument("--seconds", type=int, default=900)
    parser.add_argument("--stress", action="store_true")
    args = parser.parse_args()
    if args.stress:
        stress(args)
    else:
        with tempfile.TemporaryDirectory() as tmp:
            children = {}
            try:
                run(args, Path(tmp), children)
            finally:
                for child in children.values():
                    if child.poll() is None:
                        child.kill()
                    child.wait()
