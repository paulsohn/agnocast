"""Verify the discovery wire contract without running a ROS graph."""

import os
import unittest
from unittest.mock import Mock, patch

from rclpy.serialization import deserialize_message, serialize_message
from rmw_agnocast_discovery_msgs.msg import DiscoveryEndpoint, IslandSnapshot

import gateway_discovery as discovery


class DiscoveryTest(unittest.TestCase):
    def test_withdraw_and_resume_in_same_generation(self):
        node = Mock()
        channel = Mock()
        endpoint = DiscoveryEndpoint(topic_name="/example")
        # The boot ID has fixed width. Set the limit to exactly one endpoint.
        limit = len(serialize_message(IslandSnapshot(host_uuid="0" * 36, endpoints=[endpoint])))
        inventories = [[endpoint], [endpoint] * 2, [endpoint] * 2, [endpoint]]
        with patch.object(discovery, "MAX_PACKET", limit), \
                patch.object(discovery, "snapshot", side_effect=inventories), \
                patch("rclpy.spin"), open(os.devnull, "wb") as ready:
            discovery.native_loop(node, channel, {}, ready.fileno())
            scan = node.create_timer.call_args.args[1]
            for _ in inventories:
                scan()

        packets = [call.args[0] for call in channel.send.call_args_list]
        self.assertTrue(all(len(packet) <= limit for packet in packets))
        messages = [deserialize_message(packet, IslandSnapshot) for packet in packets]
        self.assertEqual([len(msg.endpoints) for msg in messages], [1, 0, 0, 1])
        self.assertEqual(len({(m.host_uuid, m.ipc_ns_inode, m.generation) for m in messages}), 1)


if __name__ == "__main__":
    unittest.main()
