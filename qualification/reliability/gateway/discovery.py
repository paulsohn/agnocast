"""Exercise the optional gateway on loopback in the isolated qualification guest."""

import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time

import rclpy
from rclpy.executors import ExternalShutdownException
from rclpy.utilities import get_rmw_implementation_identifier
from std_msgs.msg import String


REQUEST = '/pilot5/request'
RESPONSE = '/pilot5/response'


def local_echo(ready):
    """Start an ordinary local application with no gateway configuration."""
    with rclpy.init(args=[]):
        if get_rmw_implementation_identifier() != 'rmw_agnocast':
            raise RuntimeError('wrong local middleware')
        node = rclpy.create_node('pilot5_echo')
        sender = node.create_publisher(String, RESPONSE, 10)
        node.create_subscription(String, REQUEST, sender.publish, 10)
        libraries = Path('/proc/self/maps').read_text()
        if any(name in libraries for name in ('libddsc.so', 'librmw_cyclonedds', 'librmw_zenoh')):
            raise RuntimeError('network middleware loaded locally')
        # Prove local delivery before the supervisor or network node exists.
        seen = set()
        probe = node.create_subscription(String, RESPONSE, lambda msg: seen.add(msg.data), 10)
        sender.publish(String(data='offline'))
        until = time.monotonic() + 10
        while 'offline' not in seen:
            if time.monotonic() > until:
                raise TimeoutError('offline local delivery')
            rclpy.spin_once(node, timeout_sec=0.1)
        node.destroy_subscription(probe)
        print('Local delivery passed without network middleware', flush=True)
        ready.touch()
        try:
            rclpy.spin(node)
        except (KeyboardInterrupt, ExternalShutdownException):
            pass
        finally:
            node.destroy_node()


def exercise(config):
    """Require a fresh round trip before and after removing the network reader."""
    env = dict(os.environ, LD_PRELOAD=os.environ['AGNOCAST_HOOK'],
               RMW_IMPLEMENTATION='rmw_agnocast')
    gateway = Path('install/rmw_agnocast_gateway/lib/rmw_agnocast_gateway/topic_gateway')
    ready = config.with_suffix('.ready')
    children = [subprocess.Popen([sys.executable, __file__, 'echo', ready], env=env)]
    try:
        until = time.monotonic() + 20
        while not ready.exists():
            if children[0].poll() is not None or time.monotonic() > until:
                raise RuntimeError('offline echo failed')
            time.sleep(0.05)
        with rclpy.init(args=[]):
            node = rclpy.create_node('pilot5_network')
            sender = node.create_publisher(String, REQUEST, 10)
            seen = set()

            def wait_for(condition, label):
                until = time.monotonic() + 30
                while not condition():
                    if any(child.poll() is not None for child in children):
                        raise RuntimeError(f'child exited during {label}')
                    if time.monotonic() > until:
                        raise TimeoutError(label)
                    rclpy.spin_once(node, timeout_sec=0.1)

            reader = node.create_subscription(String, RESPONSE, lambda msg: seen.add(msg.data), 10)
            children.append(subprocess.Popen([gateway, '--config', config]))
            for token in ('first', 'second'):
                if token == 'second':
                    node.destroy_subscription(reader)
                    wait_for(lambda: node.count_publishers(RESPONSE) == 0, 'export removal')
                    reader = node.create_subscription(
                        String, RESPONSE, lambda msg: seen.add(msg.data), 10)
                timer = node.create_timer(0.1, lambda: sender.publish(String(data=token)))
                wait_for(lambda: token in seen, token)
                node.destroy_timer(timer)
            node.destroy_node()
    finally:
        statuses = []
        for child in reversed(children):
            child.send_signal(signal.SIGINT)
            try:
                statuses.append(child.wait(timeout=15))
            except subprocess.TimeoutExpired:
                child.kill()
                statuses.append(child.wait())
    if any(statuses):
        raise RuntimeError(f'unclean teardown {statuses}')
    print('Discovered import, export, removal and rediscovery passed')


if __name__ == '__main__':
    if os.environ.get('RMW_AGNOCAST_GATEWAY_CONFIG'):
        sys.exit('unset automatic gateway configuration')
    if sys.argv[1:2] == ['echo']:
        local_echo(Path(sys.argv[2]))
    else:
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'routes.json'
            path.write_text(json.dumps({
                'dynamic_discovery': True,
                'discovery_namespace': '/pilot5',
                'network_rmw': 'rmw_cyclonedds_cpp',
                'heaphook': os.environ['AGNOCAST_HOOK'],
            }))
            exercise(path)
