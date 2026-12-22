"""Run in a disposable guest with no other gateway and a preloaded RMW process."""

import json
import os
from pathlib import Path
import secrets
import signal
import subprocess
import sys
import tempfile
import time

import rclpy
from std_msgs.msg import String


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


def receive(topic, token):
    """Exit successfully only after the network reader sees this generation."""
    with rclpy.init(args=[]):
        node = rclpy.create_node('pilot5_network_reader')
        received = set()
        node.create_subscription(String, topic, lambda msg: received.add(msg.data), 10)
        while token not in received:
            rclpy.spin_once(node, timeout_sec=0.2)
        node.destroy_node()


def verify_delivery(sender):
    """Require a new payload on the Cyclone side of the active export."""
    token = secrets.token_hex(8)
    env = dict(os.environ, RMW_IMPLEMENTATION='rmw_cyclonedds_cpp')
    env.pop('LD_PRELOAD', None)
    env.pop('RMW_AGNOCAST_GATEWAY_CONFIG', None)
    with subprocess.Popen([sys.executable, __file__, TOPIC, token], env=env) as child:
        try:
            until = time.monotonic() + 20
            while child.poll() is None:
                if time.monotonic() > until:
                    raise TimeoutError('No network delivery')
                sender.publish(String(data=token))
                time.sleep(0.1)
            if child.returncode:
                raise RuntimeError(f'Network reader exited with {child.returncode}')
        finally:
            if child.poll() is None:
                child.kill()


def exercise():
    if owners():
        raise RuntimeError('Run in a fresh guest')
    with rclpy.init(args=[]):
        first, = owners()
        node = rclpy.create_node('pilot5_local_writer')
        sender = node.create_publisher(String, TOPIC, 10)
        verify_delivery(sender)
        # Only stop the supervisor created by this isolated guest test.
        os.kill(first, signal.SIGTERM)
        wait_for(lambda: len(owners() - {first}) == 1)
        replacement, = owners() - {first}
        # Wait for the replacement to accept a second lease. Releasing it
        # must leave the original context connected.
        with rclpy.init(args=[], context=rclpy.context.Context()):
            if owners() != {replacement}:
                raise RuntimeError('Two contexts did not share a supervisor')
        verify_delivery(sender)
        node.destroy_node()
        if owners() != {replacement}:
            raise RuntimeError('Lost recovered lease')


if __name__ == '__main__':
    if len(sys.argv) == 3:
        receive(*sys.argv[1:])
        sys.exit(0)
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
        # The node and publisher must leave scope before checking finalization.
        wait_for(lambda: not owners())
        print('Gateway recovered, delivered new data and exited after finalization')
