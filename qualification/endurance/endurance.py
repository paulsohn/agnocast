"""Run against a built standalone workspace in a dedicated domain. No latency grading."""
import argparse
import json
import os
import re
from pathlib import Path
import shutil
import signal
import subprocess as sp
import sys
import time

from traffic import TOPIC

HERE = Path(__file__).resolve().parent
WORKER = HERE / "traffic.py"
LOCAL = "rmw_agnocast"
NETWORK = "rmw_cyclonedds_cpp"


def pool_rss_kib(smaps):
    total = 0
    pool = False
    for line in smaps.splitlines():
        if re.match(r"^[0-9a-f]+-[0-9a-f]+ ", line):
            path = line.split(maxsplit=5)[5:]
            name = path[0].removesuffix(" (deleted)") if path else ""
            pool = name == "/memfd:agnocast_shm" or bool(re.fullmatch(r"/dev/shm/agnocast@[0-9]+", name))
        elif pool and line.startswith("Rss:"):
            total += int(line.split()[1])
    return total


class Interrupted(Exception):
    pass


class Run:
    def __init__(self, workspace, output):
        self.ws = workspace
        self.output = output
        self.children = {}
        self.stopping = False
        self.start = time.monotonic()
        self.next_sample = 0
        self.rounds = 0
        self.recorded = 0
        self.crashes = 0
        self.routes = 0
        self.baseline = {}
        self.local = dict(os.environ, RMW_IMPLEMENTATION=LOCAL, LD_PRELOAD=os.environ["AGNOCAST_HOOK"])
        self.network = dict(os.environ, RMW_IMPLEMENTATION=NETWORK)

    def emit(self, event, **values):
        line = json.dumps(dict(event=event, seconds=round(time.monotonic()-self.start, 2), **values))
        print(line, flush=True)
        with (self.output / "events.jsonl").open("a") as f:
            print(line, file=f)

    def number(self, name):
        p = self.output / name
        return int(p.read_text()) if p.exists() else -1

    def launch(self, name, *args, env=None):
        if name in self.children:
            raise RuntimeError(name)
        with (self.output / (name + ".log")).open("ab") as log:
            child = sp.Popen(args, cwd=self.output, env=env or self.local, stdout=log,
                             stderr=log, start_new_session=True)
        self.children[name] = child
        return child

    def retire(self, name, sig=None):
        child = self.children[name]
        if sig is not None:
            if child.poll() is not None:
                raise RuntimeError(f"{name} already exited {child.returncode}")
            child.send_signal(sig)
        try:
            code = child.wait(12)
        except sp.TimeoutExpired:
            os.killpg(child.pid, signal.SIGKILL)
            child.wait()
            raise
        finally:
            del self.children[name]
        expected = -signal.SIGKILL if sig == signal.SIGKILL else 0
        if code != expected:
            raise RuntimeError(f"{name} exited {code}, expected {expected}")

    def sample(self):
        stats = {}
        pools = {}
        anon = {}
        for name in ("writer", "reader", "churn"):
            proc = Path("/proc") / str(self.children[name].pid)
            fields = dict(line.split(":", 1) for line in (proc/"status").read_text().splitlines())
            anon[name] = int(fields["RssAnon"].split()[0])
            # Resident shared pages can be reusable even after their objects are free.
            # Include both the original named pools and earlier memfd pilots.
            # Track only the matching VMA's Rss line, independent of smaps field order.
            pools[name] = pool_rss_kib((proc/"smaps").read_text())
            stats[name] = [int(fields["VmRSS"].split()[0]), int(fields["Threads"]),
                           len(list((proc/"fd").iterdir()))]
        shm = shutil.disk_usage("/dev/shm").used
        counts = [self.number(k) for k in ("sent", "received", "churned")]
        self.emit("sample", resources=stats, shm_bytes=shm, counts=counts, pool_kib=pools,
                  anon_kib=anon, module_refs=int(Path("/sys/module/agnocast/refcnt").read_text()))
        if self.baseline:
            for name, values in stats.items():
                if any(v > b + budget for v, b, budget in
                       zip(values, self.baseline[name], (65536, 4, 16))):
                    raise RuntimeError(f"{name} exceeded resource budget")
            if shm > self.shm_base + 128 * 2**20:
                raise RuntimeError("shared memory growth exceeded budget")
            if any(a <= b for a, b in zip(counts, self.previous)):
                raise RuntimeError("traffic or churn stalled")
        else:
            self.baseline = stats
            self.shm_base = shm
        self.previous = counts
        self.next_sample = time.monotonic() + 10

    def until(self, predicate, timeout, label):
        end = time.monotonic() + timeout
        while True:
            if self.stopping or (self.output/"STOP").exists():
                raise Interrupted
            if predicate():
                return
            for name, child in self.children.items():
                if child.poll() is not None:
                    raise RuntimeError(f"{name} exited {child.returncode} during {label}")
            if time.monotonic() >= end:
                raise TimeoutError(label)
            if time.monotonic() >= self.next_sample:
                self.sample()
            time.sleep(0.1)

    def task(self, name, *args, timeout=60):
        child = self.launch(name, *args, env=self.network)
        self.until(lambda: child.poll() is not None, timeout, name)
        self.retire(name)

    def route(self):
        gateway = self.ws/"install/rmw_agnocast_gateway/lib/rmw_agnocast_gateway/topic_gateway"
        sub = self.ws/"install/examples_rclcpp_minimal_subscriber/lib/examples_rclcpp_minimal_subscriber/subscriber_member_function"
        log = self.output/"network.log"
        before = log.stat().st_size if log.exists() else 0
        self.launch("network", sub, "--ros-args", "-r", "/topic:=/pilot/forwarded", env=self.network)
        self.launch("gateway", gateway, "export", "std_msgs/msg/String", TOPIC, "/pilot/forwarded",
                    "--network-rmw", NETWORK, "--heaphook", os.environ["AGNOCAST_HOOK"], env=self.network)

        def delivered():
            with log.open("rb") as f:
                f.seek(before)
                return b"I heard:" in f.read()

        self.until(delivered, 20, "gateway delivery")
        self.retire("gateway", signal.SIGINT)
        self.retire("network", signal.SIGINT)
        self.routes += 1

    def replace(self):
        examples = self.ws/"install"
        for role in ("subscriber", "publisher"):
            self.launch(role, examples/f"examples_rclcpp_minimal_{role}/lib/examples_rclcpp_minimal_{role}/{role}_member_function")
        log = self.output/"subscriber.log"
        for role in ("publisher", "subscriber", None):
            offset = log.stat().st_size
            def delivered():
                with log.open("rb") as f:
                    f.seek(offset)
                    return b"I heard:" in f.read()
            self.until(delivered, 12, "peer recovery")
            if role:
                args = self.children[role].args
                self.retire(role, signal.SIGKILL)
                self.crashes += 1
                self.launch(role, *args)
        for role in ("publisher", "subscriber"):
            self.retire(role, signal.SIGINT)

    def cycle(self):
        bag = self.output / f"bag-{self.rounds}"
        self.launch("recorder", "ros2", "bag", "record", "-o", bag,
                    "--topics", TOPIC, "--disable-keyboard-controls")
        sent = self.number("sent")
        self.until(lambda: self.number("sent") >= sent + 60, 15, "recorder startup")
        lower = self.number("sent") + 5
        self.route()
        self.replace()
        tests = self.ws/"build/rmw_agnocast"
        for case in ("buffer_loan_ipc", "buffer_pressure", "poll_events"):
            self.task(case, "ctest", "--test-dir", tests, "-R", "^"+case+"$",
                      "--no-tests=error", "--output-on-failure")
            if b"Skipped" in (self.output/(case+".log")).read_bytes():
                raise RuntimeError(f"{case} was skipped")
        upper = self.number("received") - 5
        self.retire("recorder", signal.SIGINT)
        (self.output/"recorded").unlink(missing_ok=True)
        self.task("readback", sys.executable, WORKER, "bag", bag, str(lower), str(upper))
        count = self.number("recorded")
        self.recorded += count
        self.rounds += 1
        self.emit("round", number=self.rounds, recorded=count, crashes=self.crashes, routes=self.routes)
        shutil.rmtree(bag)

    def run(self, duration):
        probe = self.ws/"install/rmw_agnocast/lib/rmw_agnocast/check_runtime"
        runtime = json.loads(sp.check_output([probe, "--json", "--require-deferred-history"], env=self.local))
        if runtime["status"] != "ready" or runtime["deferred_history"] is not True:
            raise RuntimeError(runtime)
        self.emit("runtime", **runtime)
        self.next_sample = time.monotonic()+5
        for role in ("reader", "writer", "churn"):
            self.launch(role, sys.executable, WORKER, role)
        self.until(lambda: self.number("received") >= 5, 15, "initial delivery")
        deadline = time.monotonic()+duration
        while time.monotonic() < deadline:
            next_round = min(deadline, time.monotonic()+60)
            self.cycle()
            self.until(lambda: time.monotonic() >= next_round, 70, "continuous traffic")

    def close(self):
        failed = []
        for name in list(reversed(self.children)):
            if name in ("writer", "reader", "churn"):
                continue
            try:
                self.retire(name, signal.SIGINT)
            except Exception as exc:
                failed.append(str(exc))
        (self.output/"finish").touch()
        for name in ("churn", "reader", "writer"):
            if name in self.children:
                try:
                    self.retire(name)
                except Exception as exc:
                    failed.append(str(exc))
        return failed


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--workspace", type=Path, default=HERE.parents[1])
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--seconds", type=int, default=900)
    args = parser.parse_args()
    if os.getenv("LD_PRELOAD") or not Path(os.environ["AGNOCAST_HOOK"]).is_file():
        parser.error("unset LD_PRELOAD and provide AGNOCAST_HOOK")
    if os.environ.get("RMW_AGNOCAST_GATEWAY_CONFIG"):
        parser.error("unset RMW_AGNOCAST_GATEWAY_CONFIG for the manual gateway test")
    if args.seconds < 1:
        parser.error("duration must be positive")
    args.output.mkdir(parents=True)
    runner = Run(args.workspace.resolve(), args.output.resolve())
    for sig in (signal.SIGINT, signal.SIGTERM):
        signal.signal(sig, lambda *_: setattr(runner, "stopping", True))
    status = "failed"
    try:
        runner.run(args.seconds)
        status = "passed"
    except Interrupted:
        status = "interrupted"
    finally:
        errors = runner.close()
        sent, got = runner.number("sent")+1, runner.number("received")+1
        if status == "passed" and (errors or sent != got or not runner.rounds):
            status = "failed"
        runner.emit("summary", status=status, errors=errors, sent=sent, received=got,
                    churn=runner.number("churned"), recorded=runner.recorded,
                    rounds=runner.rounds, crashes=runner.crashes, routes=runner.routes)
    return {"passed": 0, "interrupted": 130, "failed": 1}[status]


if __name__ == "__main__":
    sys.exit(main())
