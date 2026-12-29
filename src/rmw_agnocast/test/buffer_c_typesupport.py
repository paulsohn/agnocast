# Copyright 2026 Taeseung Sohn
# SPDX-License-Identifier: Apache-2.0
"""Exercise the generated C layout for a Buffer message with string metadata."""
from array import array
import sys
from time import monotonic

import rclpy
from rclpy.serialization import deserialize_message
from rclpy.utilities import get_rmw_implementation_identifier
from sensor_msgs.msg import Image


def roundtrip(topic, iteration):
    node = rclpy.create_node("buffer_codec_probe")
    try:
        msg = Image(height=1, width=257, step=257, encoding="mono8")
        msg.header.frame_id = f"camera_optical_frame_{iteration}"
        msg.data = array("B", range(256))
        msg.data.append(0)
        received = []
        serialized = []
        typed = node.create_subscription(Image, topic + "/out", received.append, 5)
        raw = node.create_subscription(Image, topic + "/out", serialized.append, 5, raw=True)
        publisher = node.create_publisher(Image, topic, 5)
        deadline = monotonic() + 10
        while not (publisher.get_subscription_count() and typed.get_publisher_count()
                   and raw.get_publisher_count()):
            if monotonic() >= deadline:
                raise TimeoutError("C++ image relay discovery")
            rclpy.spin_once(node, timeout_sec=0.05)
        publisher.publish(msg)
        while monotonic() < deadline and not (received and serialized):
            rclpy.spin_once(node, timeout_sec=0.1)
        if not received or received[0] != msg:
            raise AssertionError("typed image mismatch or timeout")
        if not serialized or deserialize_message(serialized[0], Image) != msg:
            raise AssertionError("serialized image mismatch or timeout")
    finally:
        node.destroy_node()


if __name__ == "__main__":
    assert get_rmw_implementation_identifier() == "rmw_agnocast"
    rclpy.init()
    try:
        for i in range(3):
            roundtrip(sys.argv[1], i)
    finally:
        rclpy.shutdown()
