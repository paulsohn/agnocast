"""Functional checks only. The launcher uses the host driver and constrains CPU time."""
import argparse
import csv
import hashlib
import json
import os
from pathlib import Path
import signal
import subprocess
import time

from ament_index_python.packages import get_package_prefix
from composition_interfaces.srv import LoadNode
import rclpy
from rclpy.parameter import Parameter
from rclpy.serialization import deserialize_message
import rosbag2_py
from sensor_msgs.msg import PointCloud2


def require(ok, reason):
    if not ok:
        raise RuntimeError(reason)


def executable(package, name):
    return Path(get_package_prefix(package)) / 'lib' / package / name


def verify_bag(directory, frames):
    bag = directory / 'bag'
    require(list(bag.glob('*.mcap')), 'missing MCAP')
    reader = rosbag2_py.SequentialReader()
    reader.open(rosbag2_py.StorageOptions(uri=str(bag), storage_id='mcap'),
                rosbag2_py.ConverterOptions('', ''))
    for seq in range(1, frames + 1):
        topic, raw, *_ = reader.read_next_ext()
        msg = deserialize_message(raw, PointCloud2)
        expected = bytes((i + seq) % 256 for i in range(256)) * 4096
        require(topic == '/composition/cloud' and msg.header.stamp.sec == seq and
                msg.header.frame_id == 'lidar' and bytes(msg.data) == expected,
                f'invalid MCAP record {seq}')
    require(not reader.has_next(), 'extra MCAP record')


def verify(directory, stack, case, readers, frames, view, loan):
    def read(node):
        with (directory / f'{node}.csv').open() as stream:
            rows = list(csv.DictReader(stream))
        require([int(row['seq']) for row in rows] == list(range(1, frames + 1)), node)
        return rows

    source = read('source')
    ipc = stack != 'native' and case in ('ipc', 'mixed', 'fanout')
    count = len(readers) - int('recorder' in readers) if ipc else 0
    if stack != 'native':
        require(all(int(s['ipc']) == count for s in source), 'wrong intra-process count')
    for name in readers:
        rows = read(name)
        local = case != 'separate' and name != 'recorder'
        shared = {}
        for field in ('object', 'payload'):
            shared[field] = sum(a[field] == b[field] for a, b in zip(source, rows))
        for s, r in zip(source, rows):
            require((s['pid'] == r['pid']) == local, 'wrong topology')
            require(int(s['begin_ns']) <= int(s['ready_ns']) <= int(r['begin_ns']) <=
                    int(r['ready_ns']) <= int(r['copy_ns']), 'timestamp order')
            if stack != 'native':
                require(int(r['from_ipc']) == int(local and ipc), 'wrong ROS delivery path')
            require(int(r['ipc']) == int(local and ipc), 'wrong subscription IPC flag')
        if stack == 'agnocast' and name != 'recorder' and not ipc and view:
            require(all(r['backend'] == 'agnocast' for r in rows), 'missing shared view')
        if loan and view:
            require(all(a['payload'] == b['payload'] for a, b in zip(source[1:], rows[1:])),
                    'fixed-size loan lost payload identity after warmup')
        if (local and ipc) or stack == 'native':
            require(shared == dict(object=frames, payload=frames), f'identity {shared}')
        print(stack, case, name, sorted({r['backend'] for r in rows}), shared, flush=True)
    if 'recorder' in readers:
        verify_bag(directory, frames)


def capture(child, target):
    paths = set()
    for line in Path(f'/proc/{child.pid}/maps').read_text().splitlines():
        path = line.split()[-1]
        if path.startswith('/') and Path(path).name.startswith(
                ('libagnocast', 'librcl', 'librmw', 'libprobe', 'libddsc', 'libzenoh')):
            paths.add(path)
    hashes = {path: hashlib.sha256(Path(path).read_bytes()).hexdigest() for path in sorted(paths)}
    target.write_text(json.dumps(hashes, indent=2))
    return hashes


def stop(children):
    failed = []
    for child in reversed(children):
        if child.poll() is None:
            child.send_signal(signal.SIGINT)
        else:
            failed.append((child.pid, 'premature exit'))
        try:
            status = child.wait(timeout=8)
        except subprocess.TimeoutExpired:
            child.kill()
            status = child.wait()
        if status:
            failed.append((child.pid, status))
    require(not failed, f'unclean shutdown {failed}')


def exercise(node, args, case, index, root):
    directory = root / case
    directory.mkdir()
    readers = ['reader']
    if case == 'mixed':
        readers.append('recorder')
    if case == 'fanout':
        readers.append('second')
    env = dict(os.environ, OUTPUT=str(directory), READERS=str(len(readers)), FRAMES=str(args.frames))
    if args.stack == 'native':
        env['LD_PRELOAD'] = env['AGNOCAST_HOOK']
        program = executable('agnocast_components', 'agnocast_component_container' +
                             ('_cie' if args.executor == 'cie' else ''))
    elif args.executor == 'cie':
        program = executable('callback_isolated_executor', 'component_container_callback_isolated')
    else:
        program = executable('rclcpp_components', 'component_container')
    if args.loan:
        env['LOAN'] = '1'
    if args.view:
        env['VIEW'] = '1'
    children = {}
    clients = {}

    def healthy():
        for name, child in children.items():
            require(child.poll() is None, f'{name} died, see {directory}')

    def load(name):
        key = name if case == 'separate' or name == 'recorder' else 'shared'
        if key not in children:
            manager = f'manager_{index}_{key}'
            with (directory / f'{key}.log').open('w') as stream:
                children[key] = subprocess.Popen(
                    [program, '--ros-args', *(['-p', 'get_next_timeout_ms:=1'] if args.stack=='native' and args.executor=='single' and int(env['PERIOD'])==20 else []), '-r', '__node:=' + manager],
                    stdout=stream, stderr=subprocess.STDOUT, env=env)
            client = node.create_client(LoadNode, f'/{manager}/_container/load_node')
            clients[key] = client
            deadline = time.monotonic() + 12
            while not client.wait_for_service(timeout_sec=0.1):
                healthy()
                require(time.monotonic() < deadline, f'missing load service {manager}')
        ipc = key == 'shared' and case != 'off' and args.stack != 'native'
        request = LoadNode.Request(
            package_name='composition_probe', plugin_name='Source' if name == 'source' else 'Reader',
            node_name=name, extra_arguments=[
                Parameter('use_intra_process_comms', value=ipc).to_parameter_msg(),
                Parameter('forward_global_arguments', value=False).to_parameter_msg()])
        future = clients[key].call_async(request)
        rclpy.spin_until_future_complete(node, future, timeout_sec=10)
        healthy()
        require(future.done(), f'load timeout {name}')
        response = future.result()
        require(response.success and response.full_node_name == '/' + name, str(response))

    try:
        for name in readers + ['source']:
            load(name)
        deadline = time.monotonic() + 10 + args.frames / 10
        while True:
            healthy()
            if all(len((directory / f'{n}.csv').read_text().splitlines()) >= args.frames + 1
                   for n in readers + ['source']):
                break
            require(time.monotonic() < deadline, f'incomplete delivery {directory}')
            time.sleep(0.05)
        maps = [capture(child, directory / f'{key}.json') for key, child in children.items()]
        required = ['libprobe.so', 'librcl.so', 'librclcpp.so',
                    'lib' + os.environ['RMW_IMPLEMENTATION'] + '.so']
        if args.stack in ('native', 'agnocast'):
            required.extend(env['EXPECTED'].split(':'))
        for expected in required:
            matches = [{p: h for p, h in m.items() if Path(p).name.startswith(expected)}
                       for m in maps]
            require(len(matches[0]) == 1 and all(m == matches[0] for m in matches),
                    f'missing or inconsistent {expected}')
        if args.stack == 'agnocast':
            require(not any('libddsc' in p or 'librmw_cyclone' in p for m in maps for p in m),
                    'unexpected DDS runtime')
    finally:
        for client in clients.values():
            node.destroy_client(client)
        stop(list(children.values()))
    verify(directory, args.stack, case, readers, args.frames, args.view, args.loan)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('stack', choices=['native', 'agnocast', 'zenoh', 'cyclone'])
    parser.add_argument('--executor', choices=['cie', 'single'], default='cie')
    parser.add_argument('--view', action='store_true')
    parser.add_argument('--loan', action='store_true')
    parser.add_argument('--frames', type=int, default=5)
    parser.add_argument('--cases', nargs='+', default=['separate', 'off', 'ipc', 'fanout', 'mixed'],
                        choices=['separate', 'off', 'ipc', 'fanout', 'mixed'])
    args = parser.parse_args()
    require(args.frames > 0 and (not args.view or args.stack == 'agnocast'), 'bad options')
    if args.loan:
        require(args.stack == 'agnocast' and set(args.cases) <= {'off', 'separate'},
                'publisher loans require rmw_agnocast with ROS intra-process disabled')
    if args.stack == 'native':
        args.cases = [case for case in args.cases if case != 'off']
    require(args.cases, 'native has no ROS IPC toggle')
    root=Path(os.environ['RESULT'])
    root.mkdir(parents=True)
    print(root, vars(args))
    driver = Path('/sys/module/agnocast')
    (root / 'config.json').write_text(json.dumps(dict(
        vars(args), driver=(driver / 'version').read_text().strip(),
        srcversion=(driver / 'srcversion').read_text().strip()), indent=2))
    if args.stack == "agnocast":
        runtime = subprocess.check_output([executable("rmw_agnocast", "check_runtime"), "--json"])
        (root / "runtime.json").write_bytes(runtime)
        print(runtime.decode().strip())
    router = []
    try:
        if args.stack == 'zenoh':
            with (root / 'router.log').open('w') as log:
                router.append(subprocess.Popen([executable('rmw_zenoh_cpp', 'rmw_zenohd')],
                                               stdout=log, stderr=subprocess.STDOUT))
            time.sleep(1)
        with rclpy.init(args=[]):
            node = rclpy.create_node('probe_loader')
            try:
                for index, case in enumerate(args.cases):
                    exercise(node, args, case, index, root)
            finally:
                node.destroy_node()
    finally:
        stop(router)
    (root / "passed").touch()


if __name__ == '__main__':
    main()
