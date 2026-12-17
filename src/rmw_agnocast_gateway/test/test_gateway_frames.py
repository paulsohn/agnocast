"""Send the same framed bytes to both destination workers over a local socket."""

import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import unittest

from rclpy.serialization import serialize_message
from std_msgs.msg import String


LIMIT = 64 * 1024 * 1024
HEADER = struct.Struct("!I")
CPP_WORKER = Path(os.environ["GATEWAY_CPP_WORKER"])
GATEWAY = Path(__file__).resolve().parents[1] / "gateway.py"


class GatewayFrameTest(unittest.TestCase):
    def check_receiver(self, command, payload, invalid_length):
        # Terminate with an invalid header. An exact-limit payload must have
        # reached publish() before the receiver reports the following error.
        writer, reader = socket.socketpair()
        with writer, reader, open(os.devnull, "wb") as ready:
            writer.settimeout(10)
            env = dict(os.environ, RMW_AGNOCAST_ENDPOINT_READY_FD=str(ready.fileno()))
            with subprocess.Popen(command, stdin=reader, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT, text=True, env=env,
                                  pass_fds=(ready.fileno(),)) as child:
                reader.close()
                try:
                    if payload:
                        writer.sendall(HEADER.pack(len(payload)))
                        writer.sendall(payload)
                    writer.sendall(HEADER.pack(invalid_length))
                    output, _ = child.communicate(timeout=10)
                finally:
                    if child.poll() is None:
                        child.kill()
        self.assertEqual(child.returncode, 1, output)
        self.assertIn("invalid gateway frame length", output)
        self.assertIn(f"samples={int(bool(payload))} bytes={len(payload)} ", output)

    def test_destination_limits(self):
        topic = f"/gateway_frame_test_{os.getpid()}"
        # Use the serializer's own overhead for an empty string.
        overhead = len(serialize_message(String()))
        payload = serialize_message(String(data="x" * (LIMIT - overhead)))
        self.assertEqual(len(payload), LIMIT)
        commands = {
            "cpp": [CPP_WORKER, "std_msgs/msg/String", topic, "1", "best_effort", "always"],
            "python": [sys.executable, GATEWAY, "import", "std_msgs/msg/String", "/source", topic,
                       "--network-rmw", "rmw_cyclonedds_cpp", "--heaphook", os.devnull,
                       "--endpoint", "destination", "--parent-pid", str(os.getpid())],
        }
        for name, command in commands.items():
            with self.subTest(receiver=name, invalid_length=0):
                self.check_receiver(command, payload, 0)
            with self.subTest(receiver=name, invalid_length=LIMIT + 1):
                self.check_receiver(command, b"", LIMIT + 1)


if __name__ == "__main__":
    unittest.main()
