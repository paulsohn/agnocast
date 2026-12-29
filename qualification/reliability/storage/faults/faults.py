"""Create test-only companion translation units without changing the normal visitors."""
from pathlib import Path
import sys

source = Path(sys.argv[1]).read_text()
dest = Path(sys.argv[2])
if 'DetectedObjects' in dest.name:
    # Throw after the header has been swapped but before the private outer
    # vector has been relocated. Exercise the generated exception handler.
    old = '    [](auto & msg, auto & op) { visit(msg, op); });'
    new = '''    [](auto & msg, auto & op) {
      if constexpr (std::is_same_v<std::decay_t<decltype(op)>, ReusableStorage>) {
        op.found = true;  // Force the selective path for the all-private fixture.
      } else if (!op.contains(msg.header.frame_id.data(), msg.header.frame_id.capacity() + 1)) {
        op(msg.header.frame_id);
        std::fputs("interrupted after header replacement\\n", stderr);
        throw std::bad_alloc();
      } else {
        // Simulate a visitor reporting success with a private footprint.
        // The writer must reject that result on reinspection.
        std::fputs("incomplete repair\\n", stderr);
      }
    });'''
    source = '#include <cstdio>\n' + source
elif 'TrackedObjects' in dest.name:
    old, new = 'hash->version != 1', 'hash->version != 2'
else:
    old, new = 'size != sizeof(Message)', 'size != sizeof(Message) + 1'
assert source.count(old) == 1
dest.write_text(source.replace(old, new))
