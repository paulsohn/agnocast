"""Pace the recorded telemetry and matched scans independently of downstream demand."""
import array
import json
import os
import sys
import time
from pathlib import Path

import numpy as np
import rclpy
from geometry_msgs.msg import TwistWithCovarianceStamped
from rclpy.qos import qos_profile_sensor_data
from rclpy.serialization import deserialize_message
from sensor_msgs.msg import Imu, PointCloud2, PointField

out = Path(sys.argv[1])
index = json.loads(Path("build/road/index.json").read_text())
groups = index["groups"][133:133+int(sys.argv[2])]
if int(sys.argv[2]) != 152: groups = json.loads(Path("build/road/index.json").read_text())["groups"][165:165+int(sys.argv[2])]
first = groups[0][2][3]
events = [row for row in index["events"] if first <= row[0] <= groups[-1][2][3]]
edge = os.getenv("ROAD_EDGE")
if edge:
    with (out/"plan").open("w") as plan:
        for group in groups:
            print(group[2][3], *(v for row in group for v in row[1:3]), file=plan)
else:
    events.extend((g[2][3], "lidar", g) for g in groups)
rotation = np.array(index["imu_rotation"])
rclpy.init()
node = rclpy.create_node("road_source")
pubs = [] if edge else [node.create_publisher(PointCloud2, "/raw/" + s, qos_profile_sensor_data)
        for s in ("left", "right", "top")]
imu = node.create_publisher(Imu, "/imu", 10)
velocity = node.create_publisher(TwistWithCovarianceStamped, "/vehicle/twist_with_covariance", 10)
fields = [PointField(name=k, offset=i, datatype=t, count=1) for k, i, t in (
    ("x", 0, 7), ("y", 4, 7), ("z", 8, 7), ("intensity", 12, 2),
    ("return_type", 13, 2), ("channel", 14, 4))]
while not all(p.get_subscription_count() for p in [*pubs, imu, velocity]):
    rclpy.spin_once(node, timeout_sec=.05)
probe = os.getenv("ROAD_PUBLISH_TRACE")
if probe:
    import ctypes as ct

    if os.environ["RMW_IMPLEMENTATION"] == "rmw_agnocast":
        assert f"/road/{probe}/librmw_agnocast.so" in Path("/proc/self/maps").read_text()
    # Wrap only this interpreter's PointCloud2 converter, retaining the original capsule.
    clock = ct.CDLL(None)
    clock.road_convert.argtypes = [ct.c_void_p]
    clock.road_convert.restype = ct.c_void_p
    clock.road_times.restype = ct.POINTER(ct.c_uint64)
    marks = clock.road_times()
    capsule = ct.pythonapi.PyCapsule_GetPointer
    capsule.argtypes = [ct.py_object, ct.c_char_p]
    capsule.restype = ct.c_void_p
    wrap = ct.pythonapi.PyCapsule_New
    wrap.argtypes = [ct.c_void_p, ct.c_char_p, ct.c_void_p]
    wrap.restype = ct.py_object
    original = type(PointCloud2)._CONVERT_FROM_PY
    type(PointCloud2)._CONVERT_FROM_PY = wrap(clock.road_convert(capsule(original, None)), None, None)
    samples = []
(out/"ready").touch()
while not (out/"go").exists():
    time.sleep(.02)
shift = time.time_ns()+200_000_000-first
(out/"shift").write_text(str(shift))
timings = []
with open("build/road/clouds.bin", "rb") as f, (out/"sent.csv").open("w") as sent:
    for t, kind, data in sorted(events, key=lambda event: event[0]):
        due = t+shift
        time.sleep(max(0., (due-time.time_ns())/1e9))
        start = time.time_ns()
        if kind == "lidar":
            cpu_start = time.thread_time_ns()
            publish_ns = 0
            for pub, (_, offset, size, _) in zip(pubs, data):
                msg = PointCloud2(height=1, width=size//16, fields=fields, is_dense=True,
                                  point_step=16, row_step=size)
                f.seek(offset)
                buf = array.array("B")
                buf.fromfile(f, size)
                msg.data = buf
                msg.header.frame_id = "base_link"
                msg.header.stamp.sec, msg.header.stamp.nanosec = divmod(due, 10**9)
                before = time.monotonic_ns()
                pub.publish(msg)
                after = time.monotonic_ns()
                publish_ns += after-before
                if probe:
                    samples.append([due, size, before, after, *marks[:12]])
            timings.append((due, time.time_ns()-start, publish_ns, time.thread_time_ns()-cpu_start))
        else:
            if kind == "imu":
                msg = deserialize_message(bytes.fromhex(data), Imu)
                for v in (msg.angular_velocity, msg.linear_acceleration):
                    v.x, v.y, v.z = map(float, rotation @ [v.x, v.y, v.z])
                pub = imu
            else:
                msg = TwistWithCovarianceStamped()
                v = msg.twist.twist
                v.linear.x, v.linear.y, v.angular.z = data
                pub = velocity
            msg.header.frame_id = "base_link"
            msg.header.stamp.sec, msg.header.stamp.nanosec = divmod(due, 10**9)
            pub.publish(msg)
        print(kind, due, start, time.time_ns(), sep=",", file=sent, flush=True)
(out/"source-times.json").write_text(json.dumps(timings))
if probe:
    (out/"publish.json").write_text(json.dumps(samples))
time.sleep(.4)
node.destroy_node()
rclpy.shutdown()
