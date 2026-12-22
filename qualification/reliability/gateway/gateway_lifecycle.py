"""Run in a disposable guest with no other gateway and a preloaded RMW process."""

import json
import os
from pathlib import Path
import secrets
import signal
import tempfile
import time

import rclpy


TOPIC = '/pilot5_' + secrets.token_hex(8)


def owners():
    found = set()
    for path in Path('/proc').glob('[0-9]*/cmdline'):
        try:
            args = path.read_bytes().split(b'\x00')
        except (FileNotFoundError, ProcessLookupError):
            continue
        if (b'--automatic-group' in args and any(a.endswith(b'/topic_gateway') for a in args)
                and any(TOPIC.encode() in a for a in args)):
            found.add(int(path.parent.name))
    return found


def wait_for(predicate):
    end = time.monotonic() + 15
    while time.monotonic() < end:
        if predicate():
            return
        time.sleep(0.05)
    raise RuntimeError(f'Unexpected gateway owners {owners()}')


def exercise():
    if owners():
        raise RuntimeError('Run in a fresh guest')
    with rclpy.init(args=[]):
        first, = owners()
        # Only stop the supervisor created by this isolated guest test.
        os.kill(first, signal.SIGTERM)
        wait_for(lambda: len(owners() - {first}) == 1)
        replacement, = owners() - {first}
        # Wait for the replacement to accept a second lease. Releasing it
        # must leave the original context connected.
        with rclpy.init(args=[], context=rclpy.context.Context()):
            if owners() != {replacement}:
                raise RuntimeError('Two contexts did not share a supervisor')
        time.sleep(1)
        if owners() != {replacement}:
            raise RuntimeError('Lost recovered lease')
    wait_for(lambda: not owners())
    print('Gateway recovered, shared a lease owner and exited after finalization')


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as directory:
        config = Path(directory) / 'gateway.json'
        config.write_text(json.dumps({
            'dynamic_discovery': False,
            'network_rmw': 'rmw_cyclonedds_cpp',
            'heaphook': os.environ['AGNOCAST_HOOK'],
            'exports': [{'topic': TOPIC, 'type': 'std_msgs/msg/String'}],
        }))
        os.environ['RMW_AGNOCAST_GATEWAY_CONFIG'] = str(config)
        exercise()
