import hashlib, json, os, resource, subprocess, sys, time
from pathlib import Path

arm, case, frames = sys.argv[1:]
loopback = Path('/sys/class/net/lo/statistics/tx_bytes')
start_bytes = int(loopback.read_text())
def udp():
    lines = Path('/proc/net/snmp').read_text().splitlines()
    keys, values = [line.split()[1:] for line in lines if line.startswith('Udp:')]
    counters = dict(zip(keys, map(int, values)))
    return [counters[k] for k in ('RcvbufErrors','SndbufErrors','InErrors','InDatagrams')]
initial_udp = udp()
process = subprocess.Popen(['timeout', '-k', '10', '110', 'bash', '/bench/work', arm, case, frames])
seen = {}
peak = {}
while process.poll() is None:
    for path in Path('/proc').glob('[0-9]*/maps'):
        try:
            if any(p.endswith("/libuniverse_sync.so") for p in seen.get(path.parent.name, [])):
                for line in (path.parent / "status").read_text().splitlines():
                    if line.startswith(("VmHWM:", "RssShmem:", "RssAnon:")):
                        name, n, _ = line.split()
                        peak[name[:-1]] = max(peak.get(name[:-1], 0), int(n))
            if path.parent.name in seen:
                continue
            maps = path.read_text()
            # The ROS executable can load its RMW before its synchronizer plugin.
            # Sample it again until both are present in the same snapshot.
            if case.startswith("cloud-") and "/libprobe.so" not in maps:
                continue
            if ("/component_container" in maps or "/native_crop_container" in maps) and "/libuniverse_crop.so" not in maps and "/libprobe.so" not in maps:
                continue
            if ('/universe_sync_benchmark/lib/universe_sync_benchmark/' in maps
                    and '/libuniverse_sync.so' not in maps):
                continue
            if os.getenv("APP_IPC") and "/component_container" in maps and "/libuniverse_sync.so" not in maps:
                continue
            libs = {line.split()[-1] for line in maps.splitlines()
                    if '/' in line and any(k in line for k in ('__rosidl_storage_cpp.so', '/libagnocast', '/librmw_', '/librcl.', '/librclcpp.', '/libprobe.', '/libuniverse_'))}
            if any('/librmw_'+x in lib for x in ['agnocast.', 'cyclonedds_cpp.', 'zenoh_cpp.'] for lib in libs):
                seen[path.parent.name] = sorted(libs)
        except (FileNotFoundError, PermissionError, ProcessLookupError):
            pass
    time.sleep(.15)
Path('/logs/udp.json').write_text(json.dumps([x-y for x,y in zip(udp(),initial_udp)]))
usage = resource.getrusage(resource.RUSAGE_CHILDREN)
libs = {p for group in seen.values() for p in group if Path(p).is_file()}
hashes = {p: hashlib.sha256(Path(p).read_bytes()).hexdigest() for p in libs}
Path('/logs/usage.json').write_text(json.dumps(dict(cpu_s=usage.ru_utime+usage.ru_stime,
    loopback_bytes=int(loopback.read_text()) - start_bytes, peak_child_kib=usage.ru_maxrss, sync_kib=peak, processes=seen, hashes=hashes), indent=2))
sys.exit(process.returncode)
