"""Validate the byte stream at each possible split in a short export frame."""
import socket
import struct
import threading
import unittest

from export_sender import ExportSender


class SplitSocket:
    def __init__(self, offset):
        self.offset = offset
        self.stream = bytearray()
        self.finished = threading.Event()

    def sendmsg(self, buffers, ancillary, flags):
        assert flags == socket.MSG_DONTWAIT
        if not self.offset:
            raise BlockingIOError
        data = b"".join(buffers)[:self.offset]
        self.stream.extend(data)
        return len(data)

    def sendall(self, data):
        self.stream.extend(data)
        if data == b"latest":
            self.finished.set()


class ExportSenderTest(unittest.TestCase):
    def test_partial_frame_and_latest_waiter(self):
        header = struct.Struct("!I")
        first = b"one"
        frame = header.pack(len(first)) + first
        for offset in range(len(frame) + 1):
            with self.subTest(offset=offset):
                channel = SplitSocket(offset)
                sender = ExportSender(channel, header)
                sender.submit(first)
                if offset == len(frame):
                    self.assertEqual(channel.stream, frame)
                    self.assertEqual((sender.count, sender.byte_count), (1, len(first)))
                    continue
                sender.submit(b"obsolete")
                sender.submit(b"latest")
                worker = threading.Thread(target=sender.run)
                worker.start()
                try:
                    self.assertTrue(channel.finished.wait(2))
                finally:
                    sender.stop()
                    worker.join(2)
                self.assertFalse(worker.is_alive())
                self.assertEqual(channel.stream, frame + header.pack(6) + b"latest")
                self.assertEqual((sender.count, sender.byte_count, sender.overwritten), (2, 9, 1))


if __name__ == "__main__":
    unittest.main()
