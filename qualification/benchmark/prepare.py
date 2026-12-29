"""Offline load fixture for the sample-rosbag. Approximate a firing by its block azimuth."""
import json
import sqlite3
import struct
import subprocess
import xml.etree.ElementTree as ET
from pathlib import Path

import numpy as np
import yaml

root = Path.home() / "autoware_data"
out = Path("build/road")
bag = root / "recordings/bags/sample-rosbag/sample-rosbag_0.db3"
db = sqlite3.connect(f"file:{bag}?mode=ro", uri=True)
kit = Path("src/core/autoware_core/description/autoware_sample_sensor_kit_description/config")
cal = Path("src/sensor_component/external/nebula/src/nebula_velodyne/nebula_velodyne_decoders/calibration")
sensors = ["left", "right", "top"]


def transform(p):
    a, b, c = [p[k] for k in ("roll", "pitch", "yaw")]
    x, y, z = np.cos([a, b, c])
    u, v, w = np.sin([a, b, c])
    m = np.eye(4)
    m[:3, :3] = [[z*y, z*v*u-w*x, z*v*x+w*u],
                 [w*y, w*v*u+z*x, w*v*x-z*u], [-v, y*u, y*x]]
    m[:3, 3] = [p[k] for k in "xyz"]
    return m


base = transform(yaml.safe_load((kit/"sensors_calibration.yaml").read_text())["base_link"]["sensor_kit_base_link"])
links = yaml.safe_load((kit/"sensor_kit_calibration.yaml").read_text())["sensor_kit_base_link"]
models = {}
for sensor in sensors:
    model = "VLS128" if sensor == "top" else "VLP16"
    params = yaml.safe_load((cal/(model+".yaml")).read_text())
    lasers = sorted(params["lasers"], key=lambda l: l["laser_id"])
    models[sensor] = (params["distance_resolution"], np.array(
        [[l["vert_correction"], l["rot_correction"]] for l in lasers]),
        base @ transform(links[f"velodyne_{sensor}_base_link"]))


def decode(raw, sensor):
    scale, table, pose = models[sensor]
    count, = struct.unpack_from("<I", raw, 32)
    assert len(raw) == count*1216 + 34
    packets = np.ndarray((count, 1206), "u1", raw, 44, (1216, 1))
    assert np.all(packets[:, -2] == 0x37)
    assert np.all(packets[:, -1] == (0xa1 if sensor == "top" else 0x22))
    blocks = packets[:, :1200].reshape(-1, 100)
    bank = 238 - blocks[:, 1].astype(int)
    assert np.all(blocks[:, 0] == 255) and np.isin(bank, [0, 17, 34, 51]).all()
    channel = (bank[:, None]//17*32 + np.arange(32)) % len(table)
    az = (blocks[:, 2]+256*blocks[:, 3].astype(int))*np.pi/18000
    rays = blocks[:, 4:].reshape(-1, 32, 3)
    dist = (rays[:, :, 0]+256*rays[:, :, 1].astype(int))*scale
    keep = (dist > 0.2) & (dist < 100)
    vert, rot = table[channel].transpose(2, 0, 1)
    angle = az[:, None]-rot
    r = dist*np.cos(vert)
    xyz = np.stack([r*np.cos(angle), -r*np.sin(angle), dist*np.sin(vert)], axis=-1)[keep]
    cloud = np.empty(len(xyz), dtype="3f4,u1,u1,u2")
    cloud["f0"] = xyz @ pose[:3, :3].T + pose[:3, 3]
    cloud["f1"], cloud["f2"], cloud["f3"] = rays[:, :, 2][keep], 1, channel[keep]
    return cloud


scans = {s: [] for s in sensors}
events, fixes = [], []
with (out/"clouds.bin").open("wb") as f:
    for t, name, raw in db.execute("SELECT timestamp,name,data FROM messages JOIN topics ON topics.id=topic_id ORDER BY timestamp"):
        if name.endswith("/velodyne_packets"):
            s = name.split("/")[-2]
            cloud = decode(raw, s)
            sec, ns = struct.unpack_from("<II", raw, 4)
            scans[s].append([sec*10**9+ns, f.tell(), cloud.nbytes, t])
            cloud.tofile(f)
        elif name.endswith("/imu_raw"):
            events.append([t, "imu", raw.hex()])
        elif name.endswith("/velocity_status"):
            events.append([t, "velocity", struct.unpack_from("<fff", raw, 28)])
        elif name.endswith("/nav_sat_fix"):
            fixes.append([t, *struct.unpack_from("<dd", raw, 36)])

# Compare GNSS to the local map before using it as a replay reference.
coords = subprocess.check_output(["proj", "+proj=utm", "+zone=54", "+datum=WGS84"],
    input="".join(f"{lon} {lat}\n" for _, lat, lon in fixes), text=True)
xy = np.array(coords.split(), float).reshape(-1, 2) % 100000
nodes = []
for item in ET.parse(root/"maps/sample-map-rosbag/lanelet2_map.osm").iter("node"):
    tags = {t.get("k"): t.get("v") for t in item}
    if "local_x" in tags and "local_y" in tags:
        nodes.append([float(tags["local_x"]), float(tags["local_y"])])
gap = max(np.linalg.norm(nodes-p, axis=1).min() for p in xy)
print("GNSS maximum nearest map vertex distance", gap, "m")
assert gap < 100
groups = []
for top in scans["top"]:
    group = [min(scans[s], key=lambda r: abs(r[0]-top[0])) for s in sensors]
    if max(abs(row[0]-top[0]) for row in group) <= 50000000 and all(
            not groups or row[0] > groups[-1][i][0] for i, row in enumerate(group)):
        groups.append(group)
print("input scans", [len(scans[s]) for s in sensors], "matched", len(groups))
(out/"index.json").write_text(json.dumps(dict(groups=groups, events=events,
    route=[[f[0], *p] for f, p in zip(fixes, xy)],
    imu_rotation=(base @ transform(links["tamagawa/imu_link"]))[:3, :3].tolist())))
