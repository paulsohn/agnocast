"""Run one isolated RMW scenario. Only the probes need the heap hook."""

import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time


def run(probe, case, library_dir, *, kernel_free=False):
    hook = os.environ.get("AGNOCAST_HOOK")
    if not hook:
        print("Set AGNOCAST_HOOK to the absolute path of libagnocast_heaphook.so")
        return 77
    if not Path(hook).is_absolute() or not Path(hook).is_file():
        raise ValueError(f"Invalid AGNOCAST_HOOK: {hook}")
    if kernel_free:
        if Path("/dev/agnocast").exists():
            raise RuntimeError("Kernel-free tests require a container without /dev/agnocast")
    elif not os.access("/dev/agnocast", os.R_OK | os.W_OK):
        raise RuntimeError("Tests require access to /dev/agnocast")

    env = {k: v for k, v in os.environ.items()
           if not k.startswith(("AGNOCAST_RMW_", "RMW_AGNOCAST_", "CHECK_", "FAIL_ALLOC"))}
    env.update(RMW_IMPLEMENTATION="rmw_agnocast", LD_PRELOAD=hook,
               ROS_DISABLE_LOANED_MESSAGES="1",
               LD_LIBRARY_PATH=os.pathsep.join(filter(None, [library_dir, env.get("LD_LIBRARY_PATH")])))
    name = f"/contract_{os.getpid()}"
    children = []

    def start(*args, **overrides):
        child = subprocess.Popen([probe, *args], env={**env, **overrides})
        children.append(child)
        return child

    def check(child):
        status = child.wait(timeout=35)
        if status:
            raise subprocess.CalledProcessError(status, child.args)

    def marker(path):
        deadline = time.monotonic() + 18
        while not Path(path).exists():
            for child in children:
                if child.poll() is not None:
                    raise RuntimeError(f"{child.args} exited {child.returncode} before {path}")
            if time.monotonic() >= deadline:
                raise TimeoutError(path)
            time.sleep(0.01)

    try:
        if case == "shared_layout":
            check(start(ROS_DISABLE_LOANED_MESSAGES="0"))
            return 0
        if case == "buffer_c_typesupport":
            relay = start(name, "relay")
            script = Path(__file__).with_name("buffer_c_typesupport.py")
            subprocess.run([sys.executable, script, name], env=env, check=True, timeout=30)
            Path("received").touch()
            check(relay)
            return 0
        if case in ("buffer_loan_ipc", "buffer_loan_disabled"):
            disabled = case == "buffer_loan_disabled"
            reader = start(name, "copy_reader" if disabled else "reader")
            check(start(name, "writer", ROS_DISABLE_LOANED_MESSAGES="1" if disabled else "0"))
            Path("writer-exited").touch()
            check(reader)
            return 0
        if case == "buffer_pressure":
            reader = start("pressure_reader", name)
            check(start("pressure_writer", name))
            Path("writer-exited").touch()
            check(reader)
            return 0
        if case == "buffer_ipc":
            reader = start("reader", name)
            check(start("writer", name))
            check(reader)
            return 0
        if case.startswith("topic_"):
            if case in ("topic_loan", "topic_handoff"):
                env.update(CHECK_NATIVE_LOAN=case, ROS_DISABLE_LOANED_MESSAGES="0")
            elif case == "topic_batch":
                env["CHECK_BATCH"] = "1"
            if case == "topic_domain":
                other = (int(env.get("ROS_DOMAIN_ID", "0")) + 1) % 101
                isolated = start("isolated", name, ROS_DOMAIN_ID=str(other))
                marker("listening")
            elif case == "topic_long":
                # Both routes exceed the kernel limit and differ only at the last byte.
                prefix = name.ljust(231, "x")
                name = prefix + "a"
                isolated = start("isolated", prefix + "b")
                marker("listening")
            reader = start("reader", name)
            check(start("writer", name))
            check(reader)
            if case in ("topic_domain", "topic_long"):
                check(isolated)
        elif case == "late_reply":
            check(start("late", name))
        elif case == "concurrent_clients":
            server = start("server", name)
            first = start("first", name)
            check(start("second", name))
            check(first)
            server.send_signal(signal.SIGINT)
            check(server)
        elif case == "lease":
            server = start("server")
            client = start("client")
            marker("stop-ready")
            server.send_signal(signal.SIGSTOP)
            marker("expired")
            server.send_signal(signal.SIGCONT)
            marker("kill-ready")
            server.kill()
            if server.wait(timeout=3) != -signal.SIGKILL:
                raise RuntimeError("Server exited before the crash test")
            check(client)
        elif case == "rosout":
            writer = start("writer", os.getcwd())
            marker("published")
            check(start("reader", os.getcwd()))
            check(writer)
        elif case.startswith("queue_"):
            check(start(case, RMW_AGNOCAST_TRANSIENT_HISTORY_LIMIT="2"))
        elif case == "interleaved":
            check(start(case, RMW_AGNOCAST_TRANSIENT_HISTORY_LIMIT="6"))
        elif case == "history":
            env["RMW_AGNOCAST_TRANSIENT_HISTORY_LIMIT"] = "2"
            check(start(case))
        elif case in ("dispatcher", "context_lifecycle"):
            check(start())
        elif case in ("topics", "best_available") or case.startswith("admission_"):
            check(start(case))
        elif case in ("graph_api", "graph_churn", "deadline", "buffer_roundtrip"):
            if case == "buffer_roundtrip":
                env["ROS_DISABLE_LOANED_MESSAGES"] = "0"
                env["RMW_AGNOCAST_TRANSIENT_HISTORY_LIMIT"] = "1"
            check(start(name))
        elif case in ("retirement", "retirement_direct"):
            if case == "retirement_direct":
                env["AGNOCAST_RMW_POLL_TOPIC"] = name
            check(start(name))
        elif case.startswith("poll_"):
            env["AGNOCAST_RMW_POLL_TOPIC"] = name
            check(start("events") if case == "poll_events" else start())
        elif case.startswith(("direct_", "background_")):
            if case.startswith("direct_"):
                env["AGNOCAST_RMW_POLL_TOPIC"] = "/failure"
            if case.startswith("direct_wait_"):
                env["CHECK_WAIT_FIRST"] = "1"
            if case.endswith("_bad_alloc"):
                env["FAIL_ALLOC"] = "1"
            check(start())
        else:
            raise ValueError(case)
    finally:
        for child in children:
            if child.poll() is None:
                child.kill()
            child.wait()
    return 0


if __name__ == "__main__":
    kernel_free = sys.argv[-1] == "--kernel-free"
    if kernel_free:
        sys.argv.pop()
    with tempfile.TemporaryDirectory() as directory:
        os.chdir(directory)
        sys.exit(run(*sys.argv[1:], kernel_free=kernel_free))
