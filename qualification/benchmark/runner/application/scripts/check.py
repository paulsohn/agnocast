"""Independently check crop cardinality, stage stamps and default storage readback."""
import csv, os
import itertools
import json
from pathlib import Path
import sys
import zlib

import numpy as np
import rosbag2_py
from autoware_planning_msgs.msg import Trajectory
from rclpy.serialization import deserialize_message
from sensor_msgs.msg import PointCloud2

out = Path(sys.argv[1])
result = json.loads((out/"result.json").read_text())
frames = {int(k): v for k, v in result["frames"].items()}
groups = json.loads(Path("build/road/index.json").read_text())["groups"][133:133+int(sys.argv[2])]
if int(sys.argv[2]) != 152: groups = json.loads(Path("build/road/index.json").read_text())["groups"][165:165+int(sys.argv[2])]
shift = int((out/"shift").read_text())
expected = {g[2][3]+shift: g for g in groups}
with (out/"sent.csv").open() as src:
    sent = {int(t): int(start) for kind, t, start, _ in csv.reader(src) if kind == "lidar"}
edge = (out/"edge-sent.csv").exists()
if edge:
    def times(name):
        with (out/name).open() as stream:
            rows = list(csv.reader(stream))
        result = {int(row[0]): tuple(map(int, row[1:])) for row in rows}
        assert len(rows) == len(result) and result.keys() == expected.keys(), name
        return result

    published = times("edge-sent.csv")
    received = times("edge-received.csv")
    sent = {t: row[0] for t, row in published.items()}
    for t, (view, copy, _) in received.items():
        assert sent[t] <= published[t][1] < view < copy
        if t in frames:
            assert copy < frames[t][0]
    for label, column in [("view", 0), ("copy", 1)]:
        dt = [(received[t][column]-published[t][1])/1e6 for t in published]
        print(label, "ms median/p95/max", np.percentile(dt, [50, 95, 100]))
assert len(expected) == int(sys.argv[2]) and sent.keys() == expected.keys() and frames.keys() <= expected.keys()
with open("build/road/clouds.bin", "rb") as f:
    for t, group in expected.items():
        if t not in frames:
            continue
        parts = []
        for _, offset, size, _ in group:
            f.seek(offset)
            buf = f.read(size)
            x, y, z = np.ndarray((size//16, 3), "<f4", buf, strides=(16, 4)).T
            keep = (x > -40) & (x < 65) & (abs(y) < 30) & (z > -2) & (z < 5)
            selected = np.frombuffer(buf, "V16")[keep]
            if os.getenv("APP_MOTION"):
                xyz = np.ndarray((len(selected),3), "<f4", selected, strides=(16,4))
                xyz[:,0] += np.float32(.25)
                xyz[:,1] -= np.float32(.5)
                xyz[:,0] += np.float32(.125 * len(parts))
            parts.append(selected.tobytes())
        width = sum(map(len, parts))//16
        # Equal timestamps allow the synchronizer to concatenate sensors in arrival-dependent order.
        assert any(zlib.crc32(b"".join(order)) == frames[t][2]
                   for order in itertools.permutations(reversed(parts))), (t, "unexpected point payload")
        assert frames[t][1] == width, (t, width, frames[t])

reader = rosbag2_py.SequentialReader()
reader.open(rosbag2_py.StorageOptions(uri=str(out/"bag"), storage_id="mcap"),
            rosbag2_py.ConverterOptions("", ""))
seen = set()
paths = 0
while reader.has_next():
    topic, payload, *_ = reader.read_next_ext()
    if topic == "/reference":
        trajectory = deserialize_message(payload, Trajectory)
        assert trajectory.points and trajectory.header.frame_id == "map"
        paths += 1
    else:
        assert topic == ("/perception/cloud" if edge else "/output")
        cloud = deserialize_message(payload, PointCloud2)
        key = cloud.header.stamp.sec*10**9+cloud.header.stamp.nanosec
        assert key in expected and key not in seen
        if key in frames:
            assert frames[key][1:3] == [cloud.width, zlib.crc32(cloud.data)]
        seen.add(key)
stats = result["stats"]
print("MCAP", len(seen), paths, "graph", stats)
missing = {name: [i for i, t in enumerate(expected) if t not in stamps]
           for name, stamps in [("live", frames), ("MCAP", seen)]}
assert not any(missing.values()), missing
assert stats["objects"] > 0
assert paths == stats["stop"] == stats["gyro"] > 0
assert all(len(row) == 7 for row in frames.values()), "incomplete cluster/tracker coverage"
for stage, column in [("cloud", 0), ("cluster", 3), ("tracker", 5)]:
    assert stats[stage] == len(groups)
    dt = [(row[column] - sent[t])/1e6 for t, row in frames.items()]
    print(stage, "ms median/p95/max", np.percentile(dt, [50, 95, 100]))
print("CPU seconds", result["cpu_us"]/1e6)
