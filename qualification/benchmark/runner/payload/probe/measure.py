"""Separate application preparation, publish, transport and callback dispatch."""
import csv
import os
import resource
from pathlib import Path
import subprocess as sp
import sys
import tempfile
import time

label, mode = sys.argv[1:]
arm = "route" if label=="events" else label
if label == "zenoh_shm":
    arm = "zenoh"
if label=="events":
    os.environ["EVENTS"]="1"

native = arm in ("native", "coupled")
external = arm in ("cyclone", "zenoh")
env = dict(os.environ, LD_PRELOAD="/libagnocast_heaphook.so",
           RMW_IMPLEMENTATION="rmw_cyclonedds_cpp" if native else "rmw_agnocast",
           AGNOCAST_NO_DISCOVERY_AGENT="1", AGNOCAST_BRIDGE_MODE="off",
           ROS_DISABLE_LOANED_MESSAGES="1" if native else "0")
if native:
    env["ENABLE_AGNOCAST"] = "1"
elif external:
    del env["LD_PRELOAD"]
    env["RMW_IMPLEMENTATION"] = "rmw_zenoh_cpp" if arm == "zenoh" else "rmw_cyclonedds_cpp"
    env["ROS_DISABLE_LOANED_MESSAGES"] = "1"
else:
    sp.run(["install/rmw_agnocast/lib/rmw_agnocast/check_runtime", "--require-deferred-history"],
           env=env, check=True)
if mode=="smoke":
    env["AUDIT"]="1"
    if arm == "zenoh":
        env["LD_PRELOAD"] = "/probe/libtrace.so"
frames = 12 if mode == "smoke" else 60
if frames == 12:
    env["SHORT"] = "1"


def run(kind, size, hz, extra=""):
    name = f"{kind}{extra}-{size}-{hz}"
    planning = kind in ("path", "lane", "trajectory")
    child_env = env.copy()
    loopback = Path("/sys/class/net/lo/statistics/tx_bytes")
    start_bytes = int(loopback.read_text())
    before = resource.getrusage(resource.RUSAGE_CHILDREN)
    if extra == "Fault":
        child_env["ADVERSARIAL"]="1"
    if extra == "View":
        child_env["PAYLOAD_VIEW"] = "1"
    if extra == "Short":
        child_env["SHORT_LABELS"] = "1"
    exe = "/ws/install/v3_payload/bin/" + ("native_" if native else "ros_") + kind
    with tempfile.TemporaryDirectory() as tmp, open("/logs/"+name+".log", "x") as log:
        children = []
        try:
            for stage in (1, 0):
                args = [exe, str(stage), "1", str(size), str(hz), env["RMW_IMPLEMENTATION"]]
                children.append(sp.Popen(args, env=child_env, cwd=tmp, stdout=log, stderr=log))
            deadline = time.monotonic()+30
            if mode=="smoke":
                time.sleep(.16)
                for j,p in enumerate(children):
                    libs=sorted({x.split()[-1] for x in Path(f"/proc/{p.pid}/maps").read_text().splitlines() if ".so" in x and "/" in x})
                    Path(f"/logs/{name}.{j}.libs").write_text("\n".join(libs)+"\n")
                    assert "/ws/install/rclcpp/lib/librclcpp.so" in libs
                    assert "/ws/install/rcl/lib/librcl.so" in libs
                    if arm=="route":
                        assert "/ws/install/rmw_agnocast/lib/librmw_agnocast.so" in libs
                        if j == 1 and kind in ('path', 'trajectory'):
                            pkg = 'nav_msgs' if kind == 'path' else 'autoware_planning_msgs'
                            assert any(f'lib{pkg}__rosidl_storage_cpp.so' in lib for lib in libs), (kind,libs)
                    if native:
                        assert "/ws/install/agnocastlib/lib/libagnocast"+("_client" if arm=="native" else "")+".so" in libs

            for p in children:
                if p.wait(max(0, deadline-time.monotonic())):
                    raise RuntimeError(name)
        finally:
            for p in children:
                if p.poll() is None:
                    p.kill()
                p.wait()
        data = [[list(map(int, line.split())) for line in (Path(tmp)/f"bench_{j}").read_text().splitlines()]
                for j in (0, 1)]
        if any(len(rows) != frames for rows in data):
            raise ValueError(name)
        after = resource.getrusage(resource.RUSAGE_CHILDREN)
        if arm == "zenoh":
            sent_bytes = int(loopback.read_text()) - start_bytes
            with open("/logs/loopback.csv", "a") as f:
                csv.writer(f).writerow([name, sent_bytes])
            text = Path(log.name).read_text()
            assert "Error creating" not in text, name
            if mode == "smoke":
                received = [line.split() for line in text.splitlines()
                            if line.startswith("PROOF receive ") and "/payload_0/" in line]
                assert len(received) == frames, name
                lengths = {int(row[2]) for row in received}
                assert len(lengths) == 1
                length = lengths.pop()
                flags = "".join(row[3] for row in received)
                expected = label == "zenoh_shm" and length >= 512
                assert (flags.endswith("111111") if expected else "1" not in flags), (name, flags)
                assert all(int(row[4]) == int(row[3]) * length for row in received)
                with open("/logs/received.csv", "a") as f:
                    csv.writer(f).writerow([name, length, flags])
            else:
                assert "PROOF " not in text
                with open("/baseline/received.csv") as f:
                    length = {case: int(n) for case,n,_ in csv.reader(f)}[name]
                if length >= 512:
                    fraction = sent_bytes / (frames * length)
                    assert (fraction < .30 if label == "zenoh_shm" else fraction >= 1), (name, fraction)
        with open("/logs/cpu.csv", "a") as f:
            csv.writer(f).writerow([name, after.ru_utime-before.ru_utime, after.ru_stime-before.ru_stime])
        if mode=="smoke" and planning:
            addresses = [[list(map(int,line.split())) for line in (Path(tmp)/f"bench_{j}.ids").read_text().splitlines()] for j in (0,1)]
            assert all(len(rows)==frames for rows in addresses)
            with open(f"/logs/{name}.identity","x") as evidence:
                for i,(src,dst) in enumerate(zip(*addresses)):
                    assert len(src)==len(dst) and len(src)>=3
                    expected = native or arm=="route"

                    shared = sum(a==b for a,b in zip(src,dst))
                    print(i,int(src[0]==dst[0]),shared,len(src),int(expected),file=evidence,flush=True)
                    assert (src[0]==dst[0])==expected, (arm,name,i,src[:4],dst[:4])
                    if expected and extra=="Fault":
                        # The root and inline header survive repair. Private
                        # vectors and labels move. Shared siblings stay put.
                        changed = [j for j,(a,b) in enumerate(zip(src,dst)) if a!=b]
                        expected_changes = {1:list(range(2,len(src))), 2:[len(src)-1],
                                            3:[2], 4:list(range(2,len(src)))}.get(i%8, [])
                        assert changed==expected_changes, (i, changed, expected_changes)
                    elif expected: assert src==dst
                    elif extra!="Fault" or i%8 not in (3,6): assert shared==0,(arm,name,i,shared)
        with open(f"/logs/{name}.csv", "x") as f:
            writer = csv.writer(f)
            writer.writerow(["prepare","publish","admission","dispatch","delivery","total","same"])
            for i,(tx,rx) in enumerate(zip(*data)):
                start, pub = tx[1:3]
                sent, admitted = (pub,pub) if native or external or not planning else rx[9:11]
                end = rx[0]
                same = int(tx[6] == rx[5])
                if not start <= pub <= sent <= admitted <= end or ((native or (extra=="View" and i)) and not same):
                    raise ValueError((name,i,tx,rx))
                if planning and extra != "Fault" and not external and same != (native or arm == "route"):
                    raise ValueError((arm, name, i, "storage mismatch"))
                writer.writerow([pub-start,sent-pub,admitted-sent,end-admitted,end-pub,end-start,same])
        print(name, frames, "verified", flush=True)



if mode=="smoke" and arm in ("base", "route"):
    run("path",64,50,"Fault")
run("path",512,50)
run("path",512,10)
run("path",512,50,"Short")
for kind in ("trajectory","lane"):
    for size in (128,512):
        run(kind,size,50)
for rate in (10,50):
    run("scalar", 8, rate)
    run("imu", 0, rate)
    run("image",4194304,rate)
    if arm=="route":
        run("image",4194304,rate,"View")
run("image",65536,50)
