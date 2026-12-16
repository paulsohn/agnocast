"""Separate processes used by the pilot endurance runner."""
from pathlib import Path
import sys
import time

TOPIC = "/pilot/stream"


def payload(seq):
    return f"{seq}|" + chr(65 + seq % 26) * (4096 + seq % 997)


def verify(text, previous):
    seq = int(text.partition("|")[0])
    if text != payload(seq) or (previous is not None and seq != previous + 1):
        raise ValueError(f"Invalid payload or sequence {seq} after {previous}")
    return seq


def save(name, value):
    tmp = Path(name + ".new")
    tmp.write_text(str(value))
    tmp.replace(name)


def read_bag(path, lower, upper):
    import rosbag2_py
    from rclpy.serialization import deserialize_message
    from std_msgs.msg import String

    reader = rosbag2_py.SequentialReader()
    reader.open(rosbag2_py.StorageOptions(uri=path, storage_id="mcap"),
                rosbag2_py.ConverterOptions("", ""))
    first = last = None
    while reader.has_next():
        topic, data, _ = reader.read_next()
        if topic != TOPIC:
            raise ValueError(topic)
        last = verify(deserialize_message(data, String).data, last)
        if first is None:
            first = last
    if first is None or first > lower or last < upper or upper <= lower:
        raise ValueError(f"Recorded {first}..{last}, expected coverage {lower}..{upper}")
    save("recorded", last - first + 1)


def live(role):
    import rclpy
    from rclpy.callback_groups import MutuallyExclusiveCallbackGroup
    from std_msgs.msg import String

    rclpy.init()
    node = rclpy.create_node("pilot_" + role, enable_rosout=False)
    try:
        if role == "writer":
            pub = node.create_publisher(String, TOPIC, 64)
            while pub.get_subscription_count() == 0:
                rclpy.spin_once(node, timeout_sec=0.05)
            seq = 0
            while not Path("finish").exists():
                pub.publish(String(data=payload(seq)))
                save("sent", seq)
                seq += 1
                time.sleep(0.05)
            Path("finished-writing").touch()
            # Keep the last history alive until consumption is confirmed.
            while not Path("drained").exists():
                time.sleep(0.05)
        elif role == "reader":
            last = -1

            def receive(msg):
                nonlocal last
                last = verify(msg.data, last)
                save("received", last)

            node.create_subscription(String, TOPIC, receive, 64)
            while True:
                rclpy.spin_once(node, timeout_sec=0.1)
                if Path("finished-writing").exists() and last == int(Path("sent").read_text()):
                    Path("drained").touch()
                    return
        elif role == "churn":
            count = 0
            while not Path("finish").exists():
                # A long-lived rclpy group retains expired weak references.
                # Scope it to the endpoints so we can measure middleware growth.
                group = MutuallyExclusiveCallbackGroup()
                sub = node.create_subscription(
                    String, "/pilot/churn", lambda msg: None, 1, callback_group=group)
                pub = node.create_publisher(String, "/pilot/churn", 1, callback_group=group)
                pub.publish(String(data=payload(count)))
                if not node.destroy_publisher(pub) or not node.destroy_subscription(sub):
                    raise RuntimeError("endpoint removal failed")
                del pub, sub, group
                count += 1
                save("churned", count)
                time.sleep(0.1)
        else:
            raise ValueError(role)
    finally:
        node.destroy_node()
        rclpy.shutdown()


if __name__ == "__main__":
    if sys.argv[1] == "bag":
        read_bag(sys.argv[2], int(sys.argv[3]), int(sys.argv[4]))
    else:
        live(sys.argv[1])
