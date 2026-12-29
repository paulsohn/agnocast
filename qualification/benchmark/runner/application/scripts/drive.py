"""Exercise real Autoware nodes under concurrent perception, odometry and recording load."""
import collections
import json
import os
from pathlib import Path
import runpy
import signal
import subprocess
import sys
import time
import zlib

import numpy as np
import rclpy
from autoware_perception_msgs.msg import DetectedObjects, Shape, TrackedObjects
from autoware_planning_msgs.msg import Trajectory, TrajectoryPoint
from geometry_msgs.msg import Point32, TwistWithCovarianceStamped
from nav_msgs.msg import Odometry
from rclpy.qos import qos_profile_sensor_data
from sensor_msgs.msg import PointCloud2, PointField
from tier4_perception_msgs.msg import DetectedObjectsWithFeature

here = Path(__file__).resolve().parent
tracker = runpy.run_path(str(here.parents[1]/"replay-tracks.py"))["tracker_command"]
mode, directory, count, grid = sys.argv[1:]
edge = os.getenv("ROAD_EDGE")
topic_name = "/perception/cloud" if edge else "/output"
scale = {"fine": 4, "coarse": 2}[grid]
out = Path(directory).resolve()
out.mkdir()
procs = {}
stats = collections.Counter()
frames = {}
route = json.loads(Path("build/road/index.json").read_text())["route"]


def start(name, *args):
    env = os.environ.copy()
    if mode == "zenoh-hook" and name in ("source", "cluster"):
        env.update(LD_PRELOAD="/ws/install/agnocastlib/lib/libagnocast_heaphook.so",
                   AGNOCAST_BRIDGE_MODE="OFF", AGNOCAST_NO_DISCOVERY_AGENT="1")
    if name == "source" and os.getenv("ROAD_CLEAN_DIRECT"):
        assert mode == "standalone" and not os.getenv("ROAD_PUBLISH_TRACE")
        env["LD_LIBRARY_PATH"] = "/ws/build/road/clean-direct:" + env["LD_LIBRARY_PATH"]
    if name == "source" and os.getenv("ROAD_PUBLISH_TRACE"):
        env["LD_PRELOAD"] = (env.get("LD_PRELOAD", "") + ":/ws/build/road/publish-clock.so").lstrip(":")
        if mode == "standalone":
            env["LD_LIBRARY_PATH"] = "/ws/build/road/" + env["ROAD_PUBLISH_TRACE"] + ":" + env["LD_LIBRARY_PATH"]
    if os.getenv("ROAD_LOAN_AUDIT") and name in ("source", "cluster"):
        env["LD_PRELOAD"] = "/ws/build/road/loan-count.so:" + env["LD_PRELOAD"]
    if name == "road_lidar" and mode != "native": env["ROS_DISABLE_LOANED_MESSAGES"] = os.getenv("NO_LOAN","0")
    if name in ("road_lidar", "road_handoff"):
        if mode == "native":
            env.update(ENABLE_AGNOCAST="1",
                       LD_PRELOAD="/ws/install/agnocastlib/lib/libagnocast_heaphook.so")
        elif mode == "paired" and os.getenv("BENCH_WIRE") != "cdr" and not os.getenv("CPU_ONLY"):
            env.update(AGNOCAST_RMW_HOST_VIEW="1")
    with (out/(name+".log")).open("w") as log:
        procs[name] = subprocess.Popen(args, env=env, stdout=log, stderr=log, start_new_session=True)


def stop(name):
    p = procs.pop(name)
    if p.poll() is None:
        p.send_signal(signal.SIGINT)
    try:
        return p.wait(10)
    except subprocess.TimeoutExpired:
        os.killpg(p.pid, signal.SIGKILL)
        p.wait()
        raise


def stamp(msg):
    return msg.header.stamp.sec*10**9 + msg.header.stamp.nanosec


def cloud(msg):
    # Timestamp after rclpy has materialized a private message.
    t = time.time_ns()
    key = stamp(msg)
    assert key not in frames and msg.width and len(msg.data) == msg.width*msg.point_step, (key, frames.get(key), msg.width, len(msg.data), msg.point_step)
    frames[key] = [t, msg.width, zlib.crc32(msg.data)]
    xyz = np.ndarray((msg.width, 3), "<f4", msg.data, strides=(msg.point_step, 4))
    points = xyz[(xyz[:, 2] > .35) & (xyz[:, 2] < 3.) & (np.abs(xyz[:, 0]) < 30)]
    cells = np.floor(points*scale).astype(np.int32)
    _, idx = np.unique(cells @ np.array([65536, 256, 1], np.int32), return_index=True)
    projected = PointCloud2(header=msg.header, height=1, width=len(idx), point_step=12,
                            row_step=12*len(idx), is_dense=True)
    projected.fields = [PointField(name=k, offset=4*i, datatype=7, count=1) for i, k in enumerate("xyz")]
    projected.data = points[idx].tobytes()
    cluster.publish(projected)
    stats["cloud"] += 1


def clusters(msg):
    objects = DetectedObjects(header=msg.header)
    for feature in msg.feature_objects:
        obj = feature.object
        obj.shape.type = Shape.POLYGON
        obj.shape.dimensions.x, obj.shape.dimensions.y, obj.shape.dimensions.z = .6, .6, 1.
        obj.shape.footprint.points = [Point32(x=x, y=y) for x, y in
                                      ((-.3, -.3), (.3, -.3), (.3, .3), (-.3, .3))]
        obj.kinematics.pose_with_covariance.pose.orientation.w = 1.
        objects.objects.append(obj)
    frames[stamp(msg)].extend([time.time_ns(), len(objects.objects)])
    detection.publish(objects)
    stats["cluster"] += 1


def tracks(msg):
    frames[stamp(msg)].extend([time.time_ns(), len(msg.objects)])
    stats["tracker"] += 1
    stats["objects"] += len(msg.objects)


def twist(msg):
    odom = Odometry(header=msg.header, child_frame_id="base_link", twist=msg.twist)
    odom.header.frame_id = "map"
    odom.pose.pose.orientation.w = 1.
    odometry.publish(odom)
    stats["gyro"] += 1


def filtered(msg):
    # Planning traffic fixture only. Replay the next GNSS samples as a reference.
    stats["stop"] += 1
    t = stamp(msg)-shift
    idx = min(range(len(route)), key=lambda i: abs(route[i][0]-t))
    path = Trajectory(header=msg.header)
    for _, x, y in route[idx:idx+10]:
        p = TrajectoryPoint()
        p.pose.position.x, p.pose.position.y = x, y
        p.pose.orientation.w = 1.
        p.longitudinal_velocity_mps = msg.twist.twist.linear.x
        path.points.append(p)
    reference.publish(path)


def spin_until(done, timeout):
    end = time.monotonic()+timeout
    while not done():
        for name, proc in procs.items():
            if proc.poll() is not None and (name != "source" or proc.returncode):
                raise RuntimeError(f"{name} exited {proc.returncode}")
        if time.monotonic() > end:
            raise TimeoutError((stats, [p.get_subscription_count() for p in pubs],
                                [s.get_publisher_count() for s in subs]))
        rclpy.spin_once(node, timeout_sec=.02)


def cpu():
    return int(Path("/sys/fs/cgroup/cpu.stat").read_text().split()[1])


if mode in ("zenoh", "zenoh-hook"):
    start("router", "/opt/ros/lyrical/lib/rmw_zenoh_cpp/rmw_zenohd")
    time.sleep(.8)
rclpy.init()
node = rclpy.create_node("road_adapters")
if mode in ("standalone", "paired"):
    maps = Path("/proc/self/maps").read_text()
    if os.getenv("ROAD_C_CLOUD"):
        assert "/c-cloud/install/rmw_agnocast/lib/librmw_agnocast.so" in maps
        assert "/c-cloud/install/agnocastlib/lib/libagnocast.so" in maps
    else:
        assert "/ws/install/rmw_agnocast/lib/librmw_agnocast.so" in maps
cluster = node.create_publisher(PointCloud2, "/input", qos_profile_sensor_data)
detection = node.create_publisher(DetectedObjects, "/tracker/input/detection01/objects", 10)
odometry = node.create_publisher(Odometry, "/input/odom", 10)
reference = node.create_publisher(Trajectory, "/reference", 10)
pubs = [cluster, detection, odometry, reference]
subs = [node.create_subscription(cls, topic, cb, qos) for cls, topic, cb, qos in [
    (PointCloud2, topic_name, cloud, qos_profile_sensor_data),
    (DetectedObjectsWithFeature, "/output_clusters", clusters, 10),
    (TrackedObjects, "/tracker/output/objects", tracks, 10),
    (TwistWithCovarianceStamped, "/twist_with_covariance", twist, 10),
    (Odometry, "/output/odom", filtered, 10)]]
try:
    start("tf", "/opt/ros/lyrical/lib/tf2_ros/static_transform_publisher", "--frame-id", "map",
          "--child-frame-id", "base_link")
    start("graph", "ros2", "launch", here/"road.launch.py")
    start("cluster", "build/perception-replay/install/universe_detection_replay/lib/universe_detection_replay/replay_cluster",
          "--ros-args", "-r", "output:=/output_clusters", "--params-file",
          "src/universe/autoware_universe/perception/autoware_euclidean_cluster/config/euclidean_cluster.param.yaml")
    start("tracker", *tracker("tracker"))
    for pkg, prefix in [("gyro_odometer", "build/road/install"), ("stop_filter", "install")]:
        name = "autoware_"+pkg
        start(pkg, f"{prefix}/{name}/lib/{name}/{name}_node", "--ros-args", "--params-file",
              f"src/core/autoware_core/localization/{name}/config/{pkg}.param.yaml")
    start("bag", "ros2", "bag", "record", "--topics", topic_name, "/reference", "--max-cache-size",
          os.getenv("P6_CACHE","0"), "--disable-keyboard-controls", "-o", out/"bag")
    if edge:
        for name in ("road_lidar", "road_handoff"):
            start(name, "/edge/bin/source" if name == "road_lidar" else "/edge/bin/edge", name, out)
    start("source", sys.executable, here/"source.py", out, count)
    spin_until(lambda: (out/"ready").exists() and all(p.get_subscription_count() for p in pubs)
               and (not edge or ((out/"edge-ready").exists() and (out/"handoff-ready").exists()))
               and all(s.get_publisher_count() for s in subs) and node.count_subscribers(topic_name) >= 2, 30)
    time.sleep(2.0)
    cluster_proc = Path(f"/proc/{procs['cluster'].pid}")
    checked = ["source", "cluster"]
    if edge:
        checked.extend(["road_lidar", "road_handoff"])
    for name in checked:
        maps = Path(f"/proc/{procs[name].pid}/maps").read_text()
        if os.getenv("ROAD_C_CLOUD"):
            assert "/c-cloud/install/rmw_agnocast/lib/librmw_agnocast.so" in maps
            assert "/c-cloud/install/agnocastlib/lib/libagnocast.so" in maps
        elif mode in ("standalone", "paired") and not os.getenv("ROAD_CLEAN_DIRECT") and not os.getenv("ROAD_PUBLISH_TRACE"):
            assert "/ws/install/rmw_agnocast/lib/librmw_agnocast.so" in maps
        if mode == "cyclone":
            assert "librmw_cyclonedds_cpp.so" in maps
        if name == "source" and os.getenv("ROAD_CLEAN_DIRECT"):
            assert "/road/clean-direct/librmw_agnocast.so" in maps
            assert "publish-clock.so" not in maps
        hook = "libagnocast_heaphook.so" in maps
        if name in ("road_lidar", "road_handoff"):
            assert hook == (mode in ("paired","native"))
            if mode == "native":
                assert "libagnocast.so" in maps and "librmw_agnocast.so" not in maps
                assert ("libagnocast_client.so" in maps) == (os.environ["BENCH_ARM"] == "native")
        print(name, "hook", hook)
        if os.getenv("ROAD_LOAN_AUDIT"):
            assert "loan-count.so" in maps and hook
            pools = [line.split()[0] for line in maps.splitlines()
                     if "/dev/shm/agnocast@" in line and "rw-s" in line]
            (out/(name+".pools")).write_text("\n".join(pools))
        if mode.startswith("zenoh"):
            assert hook == (mode == "zenoh-hook") and "librmw_zenoh_cpp.so" in maps

    def cluster_cpu():
        fields = (cluster_proc/"stat").read_text().rsplit(")", 1)[1].split()
        return (int(fields[11])+int(fields[12])) / os.sysconf("SC_CLK_TCK")

    import re
    nodes = re.findall(r"\[([^ ]+)-\d+\]: process started with pid \[(\d+)\]",(out/"graph.log").read_text())
    def snapshot():
        res = {}
        for role,pid in nodes:
            stat=Path(f"/proc/{pid}/stat").read_text().rsplit(")",1)[1].split()
            res[role] = [int(stat[i-3]) for i in (10,12,14,15)]
        return res
    before = snapshot()
    cluster_start = cluster_cpu()
    initial = cpu()
    if os.getenv("STARTUP") == "idle":
        until=time.monotonic()+5
        spin_until(lambda: time.monotonic() >= until, 7)
    def read_bytes():
        lines = Path(f"/proc/{procs['road_lidar'].pid}/io").read_text().splitlines()
        return int(next(x.split()[1] for x in lines if x.startswith("read_bytes:")))
    initial_bytes = read_bytes()
    (out/"go").touch()
    spin_until(lambda: (out/"shift").exists() and (out/"shift").stat().st_size, 2)
    shift = int((out/"shift").read_text())
    spin_until(lambda: procs["source"].poll() == 0, 45)
    used = cpu()-initial
    for name, vals in snapshot().items():
        print('node_stats',name,*(x-y for x,y in zip(vals,before[name])))
    print("cluster CPU seconds", cluster_cpu()-cluster_start)
    end = time.monotonic()+1
    spin_until(lambda: time.monotonic() > end, 2)
    (out/"physical_bytes").write_text(str(read_bytes()-initial_bytes))
    print(stats, "CPU us", used)
    peak = int(Path("/sys/fs/cgroup/memory.peak").read_text())
    (out/"result.json").write_text(json.dumps(dict(
        grid=grid, stats=stats, frames=frames, cpu_us=used, peak_bytes=peak,
        mode=mode, edge=edge, candidate=bool(os.getenv("ROAD_C_CLOUD")))))
    assert stop("bag") == 0
finally:
    for name in list(reversed(procs)):
        stop(name)
    node.destroy_node()
    rclpy.shutdown()
