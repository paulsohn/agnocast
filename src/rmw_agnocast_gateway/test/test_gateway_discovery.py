"""Verify the discovery wire contract without running a ROS graph."""

import os
import unittest
import weakref
from unittest.mock import Mock, patch

from rclpy.serialization import deserialize_message, serialize_message
from rmw_agnocast_discovery_msgs.msg import DiscoveryEndpoint, IslandSnapshot

import gateway_discovery as discovery


class DiscoveryTest(unittest.TestCase):
    def test_match_direction_and_writer_reliability(self):
        identity = ("/a", "std_msgs/msg/String", (1, bytes(32)))
        writer = (*identity, "pub", "reliable")
        reader = (*identity, "sub", "best_effort")
        for local, remote, direction in ((writer, reader, "export"), (reader, writer, "import")):
            with self.subTest(direction=direction):
                self.assertEqual(discovery.wanted_routes([local], [remote], []),
                                 {"/a": (direction, identity[1], "reliable")})
                self.assertEqual(discovery.wanted_routes([local], [remote], ["/a"]), {})

    def test_skip_incompatible_or_ambiguous_matches(self):
        writer = ("/a", "std_msgs/msg/String", "hash", "pub", "best_effort")
        reader = (*writer[:3], "sub", "best_effort")
        cases = {
            "reliability": ([writer], [(*reader[:4], "reliable")]),
            "hash": ([writer], [(*reader[:2], "other", *reader[3:])]),
            "type": ([writer], [reader, ("/a", "other", *reader[2:])]),
            "direction": ([writer, reader], [reader, writer]),
        }
        for reason, (local, remote) in cases.items():
            with self.subTest(reason=reason):
                self.assertEqual(discovery.wanted_routes(local, remote, []), {})

    def test_retired_route_retry(self):
        # Observe key lifetime without inspecting the reconciler's private dictionaries.
        class Topic(str):
            pass

        node, channel, worker = Mock(), Mock(), Mock()
        channel.recv.side_effect = BlockingIOError
        worker.poll.return_value = None
        wanted = {}
        spec = ("export", "std_msgs/msg/String", "reliable")
        config = dict(fixed=[], network_rmw="rmw_cyclonedds_cpp", heaphook="/hook")

        def run(node):
            tick = node.create_timer.call_args.args[1]
            clock.monotonic.return_value = 10
            retired = Topic("/retry")
            reference = weakref.ref(retired)
            wanted[retired] = spec
            tick()
            launch.assert_called_once()
            launch.reset_mock()
            wanted.clear()
            del retired
            tick()
            worker.terminate.assert_called_once()
            wanted["/retry"] = spec
            clock.monotonic.return_value = 10.5
            tick()
            launch.assert_not_called()
            self.assertIsNotNone(reference())
            clock.monotonic.return_value = 11
            tick()
            launch.assert_called_once()
            self.assertIsNone(reference())

        with patch.object(discovery, "time") as clock, \
                patch.object(discovery, "snapshot", return_value=[]), \
                patch.object(discovery, "wanted_routes", return_value=wanted), \
                patch.object(discovery.subprocess, "Popen", return_value=worker) as launch, \
                patch("rclpy.spin", run), open(os.devnull, "wb") as ready:
            discovery.network_loop(node, channel, config, "gateway", ready.fileno())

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
