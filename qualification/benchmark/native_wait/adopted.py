"""Matched PointCloud2 components with reusable verification storage."""
from pathlib import Path
import shutil
from cloud import HERE, c, main

BUILD = HERE.parents[2] / 'build'
ARMS = ('adaptive', 'aremote', 'native', 'loan', 'nremote', 'remote', 'ipc', 'record')


def setup(graph):
    build = BUILD / 'component-wait'
    library = build / 'build/agnocastlib/libagnocast.so'
    assert c.digest(library) == (build / 'native.sha256').read_text().split()[0]
    assert c.digest(HERE / 'component.patch') == (build / 'patch.sha256').read_text().strip()
    for header in ('reserve.hpp', 'agnocast_buffer.hpp'):
        rel = Path('include/agnocast_buffer') / header
        assert c.digest(BUILD / 'reserved-cloud/src' / rel) == c.digest(BUILD.parent / 'src/agnocast_buffer' / rel)
    bench = graph / 'bench'
    (bench / 'adaptive').mkdir()
    shutil.copy2(library, bench / 'adaptive')
    work = bench / 'work'
    work.write_text(work.read_text().replace('  args=()', '''  args=()
  export REUSE_COPY=1
  case "$CLOUD_ARM" in
    adaptive) export CLOUD_ARM=native BENCH_RECEIVER_WAIT=adaptive;;
    aremote) export CLOUD_ARM=nremote BENCH_RECEIVER_WAIT=adaptive;;
  esac'''))
    path = bench / 'compose.py'
    s = path.read_text().replace('zip(source[1:], rows[1:])', 'zip(source, rows)').replace(' after warmup', '')
    assert s.count('get_next_timeout_ms:=1') == 1
    s = s.replace('        if key not in children:', '''        if key not in children:
            adaptive = env.get("BENCH_RECEIVER_WAIT") == "adaptive"
            if adaptive and not env["LD_LIBRARY_PATH"].startswith("/bench/adaptive:"):
                env["LD_LIBRARY_PATH"] = "/bench/adaptive:" + env["LD_LIBRARY_PATH"]
            # A single executor hosting the ROS publication timer must poll it.
            timer = args.executor == "single" and key in ("source", "shared")
            timeout = 50 if adaptive and not timer else 1''')
    s = s.replace("'get_next_timeout_ms:=1'", "f'get_next_timeout_ms:={timeout}'")
    compile(s, str(path), 'exec')
    path.write_text(s)
    return {'adaptive': c.digest(library), 'adopted.py': c.digest(HERE / 'adopted.py'),
            'native': c.digest(graph / 'coupled/ws/install/agnocastlib/lib/libagnocast.so')}


if __name__ == '__main__':
    main(setup=setup, arms=ARMS, probe=BUILD / 'reserved-cloud', native_extra=('adaptive', 'aremote'))
