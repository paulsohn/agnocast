"""Check a completed endurance run without ROS or a running driver."""
import argparse
import json
from pathlib import Path


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def review(events, seconds):
    require(seconds > 0, "expected duration must be positive")
    require(len(events) >= 3, "incomplete event stream")
    runtime, *body, summary = events
    require(runtime["event"] == "runtime" and runtime["status"] == "ready"
            and runtime["deferred_history"] is True and runtime["hook_registered"]
            and runtime["device"] and runtime["rmw_selected"], "invalid runtime")
    require(summary["event"] == "summary" and summary["status"] == "passed"
            and not summary["errors"], "missing or unsuccessful summary")
    require(summary["seconds"] >= seconds, "short run")
    require(summary["sent"] == summary["received"] > 0, "stream did not drain")
    require(summary["churn"] > 0, "no endpoint churn")
    rounds = 0
    recorded = 0
    samples = []
    last_time = runtime["seconds"]
    for row in body:
        require(last_time <= row["seconds"] <= summary["seconds"], "invalid event time")
        last_time = row["seconds"]
        if row["event"] == "round":
            rounds += 1
            require(row["number"] == row["routes"] == rounds and row["crashes"] == 2 * rounds,
                    "missing round, gateway or recovery")
            require(row["recorded"] > 0, "empty recording")
            recorded += row["recorded"]
        else:
            require(row["event"] == "sample", "unexpected event")
            if samples:
                require(all(a > b for a, b in zip(row["counts"], samples[-1]["counts"])),
                        "traffic stalled")
            samples.append(row)
    require(rounds == (seconds + 59) // 60, "unexpected cycle count")
    require(rounds == summary["routes"] == summary["rounds"]
            and 2 * rounds == summary["crashes"] and recorded == summary["recorded"],
            "round totals disagree")
    require(samples and samples[-1]["seconds"] >= seconds - 20, "missing final samples")
    return samples


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("events", type=Path)
    parser.add_argument("--seconds", required=True, type=int)
    args = parser.parse_args()
    events = [json.loads(line) for line in args.events.read_text().splitlines()]
    samples = review(events, args.seconds)
    print(events[0])
    print(events[-1])
    print(f"{len(samples)} resource samples. First / last / peak in KiB")
    for role in ("writer", "reader", "churn"):
        stats = [s["resources"][role] for s in samples]
        print(role, "peak threads", max(s[1] for s in stats), "peak fds", max(s[2] for s in stats))
        for label, values in (
            ("RSS", [s[0] for s in stats]),
            ("anonymous", [s["anon_kib"][role] for s in samples]),
            ("pool", [s["pool_kib"][role] for s in samples]),
        ):
            print(" ", label, values[0], values[-1], max(values))
    print("Peak /dev/shm use (bytes)", max(s["shm_bytes"] for s in samples))


if __name__ == "__main__":
    main()
