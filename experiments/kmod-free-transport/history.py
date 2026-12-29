"""Reference calculation for one active publisher, not a driver execution.

Each entry represents one equally costly message. The writer must be able
to construct a new message before publish returns older addresses to free.
"""
from pathlib import Path
import re


def replay(depth, readers, held, pending, batch, release_limit):
    # Each reader acquires a different run of messages and stops with all
    # of them pinned. A final suffix is newer than every acquired message.
    retained = readers * (held + pending + batch)
    entries = []
    pinned = set()
    peak = 0
    for seq in range(retained + depth + 64):
        entries.append(seq)
        peak = max(peak, len(entries))
        obsolete = [i for i in entries[:-depth] if i not in pinned]
        for old in obsolete[:release_limit]:
            entries.remove(old)
        if seq < retained:
            pinned.add(seq)
    assert len(entries) == retained + depth
    assert peak == retained + depth + 1
    return peak


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("enable Python assertions")
    abi = (Path(__file__).resolve().parents[2] / "agnocast_kmod/agnocast_ioctl_abi.h").read_text()
    release = int(re.search(r"#define MAX_RELEASE_NUM\s+(\d+)", abi)[1])
    receive = int(re.search(r"#define MAX_RECEIVE_NUM\s+(\d+)", abi)[1])
    print("stalled depth history_only held_only pending_and_held plus_receive_batch")
    for stalled in (1, 2, 3, 7):
        for depth in (1, 2, 4, 8):
            print(stalled, depth, *(replay(depth, stalled, h, q, b, release)
                  for h, q, b in ((0, 0, 0), (2, 0, 0), (2, depth, 0),
                                  (2, depth, min(receive, depth)))))
