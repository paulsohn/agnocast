"""Transfer serialized export frames without blocking the subscription callback."""

import socket
import threading


class ExportSender:
    def __init__(self, channel, header):
        self.channel = channel
        self.header = header
        self.changed = threading.Condition()
        self.active = None
        self.pending = None
        self.stopping = False
        self.count = self.byte_count = self.overwritten = 0

    def submit(self, data):
        """Try one write; only the worker may finish a partially written frame."""
        with self.changed:
            if self.active is not None:
                self.overwritten += self.pending is not None
                self.pending = data
                return
            header = self.header.pack(len(data))
            try:
                sent = self.channel.sendmsg([header, data], [], socket.MSG_DONTWAIT)
            except BlockingIOError:
                sent = 0
            if sent == len(header) + len(data):
                self.count += 1
                self.byte_count += len(data)
                return
            self.active = (data, sent)
            self.changed.notify()

    def run(self):
        """Finish the current frame before sending the newest waiting payload."""
        while True:
            with self.changed:
                self.changed.wait_for(lambda: self.stopping or self.active is not None)
                if self.stopping:
                    return
                data, offset = self.active
            header = self.header.pack(len(data))
            if offset < len(header):
                self.channel.sendall(header[offset:])
            self.channel.sendall(memoryview(data)[max(0, offset - len(header)):])
            with self.changed:
                self.count += 1
                self.byte_count += len(data)
                self.active = None if self.pending is None else (self.pending, 0)
                self.pending = None
            del data

    def stop(self):
        """Wake an idle worker before the endpoint shuts down the socket."""
        with self.changed:
            self.stopping = True
            self.changed.notify()
