"""Generate a typed visitor from the ROSIDL type description and its dependency closure."""
import json
from pathlib import Path
import sys

from rosidl_pycommon import convert_camel_case_to_lower_case_underscore as snake

output = Path(sys.argv[2])
output.parent.mkdir(parents=True, exist_ok=True)


def skip(reason):
    # An unsupported layout must not prevent building the interface package.
    output.write_text(f'// No visitor generated for {reason}.\n')
    sys.exit(0)


schema = json.loads(Path(sys.argv[1]).read_text())
description = schema['type_description_msg']
root = description['type_description']
name = root['type_name']
package, module, message = name.split('/')
if module != 'msg' or message != Path(sys.argv[1]).stem:
    skip(name)
types = {t['type_name']: t for t in description['referenced_type_descriptions']}
types[name] = root
digest = next(h['hash_string'] for h in schema['type_hashes'] if h['type_name'] == name)
if not digest.startswith('RIHS01_'):
    skip(name)
signature = ', '.join(map(str, bytes.fromhex(digest[7:])))


def emit_fields(type_name, obj, depth):
    lines = []
    for field in types[type_name]['fields']:
        expr = f"{obj}.{field['name']}"
        # REP-2011 field codes for scalars, fixed arrays and unbounded sequences.
        container, scalar = divmod(field['type']['type_id'], 48)
        if container not in (0, 1, 3) or not 1 <= scalar <= 17:
            skip(type_name)
        # Lyrical uses Buffer for uint8[] and vector<bool> has packed storage.
        if container == 3 and scalar in (3, 15):
            skip(type_name)
        if container == 3:
            lines.append(f'op({expr});')
        elem = f'elem{depth}'
        value = elem if container else expr
        if scalar == 1:
            nested = emit_fields(field['type']['nested_type_name'], value, depth + 1)
        elif scalar == 17:
            nested = [f'op({value});']
        else:
            continue
        if container and nested:
            lines.append(f'for (auto & {elem} : {expr}) {{')
            lines.extend('  ' + line for line in nested)
            lines.append('}')
        else:
            lines.extend(nested)
    return lines


body = '\n'.join('  ' + line for line in emit_fields(name, 'msg', 0))
if not body:
    skip(name)

cpp = f'''#include <rosidl_storage_cpp/visitor.hpp>
#include <{package}/msg/detail/{snake(message)}__struct.hpp>

namespace {{
using Message = {name.replace('/', '::')};
using namespace rosidl_storage;

template<class M, class Operation>
void visit(M & msg, Operation & op)
{{
{body}
}}

bool inspect(const void * data, Region region) noexcept
{{
  Inspect op;
  visit(*static_cast<const Message *>(data), op);
  return op.valid(region);
}}

bool relocate(void * data, Region region) noexcept
{{
  try {{
    Relocate op{{region}};
    visit(*static_cast<Message *>(data), op);
    return true;
  }} catch (...) {{
    return false;
  }}
}}
}}

extern "C" __attribute__((visibility("default"))) const rosidl_storage::Ops * rosidl_storage_v3__{message}(
  const rosidl_type_hash_t * hash, size_t size) noexcept
{{
  static constexpr uint8_t expected[] = {{{signature}}};
  static_assert(sizeof(expected) == ROSIDL_TYPE_HASH_SIZE);
  static constexpr rosidl_storage::Ops ops{{inspect, relocate}};
  if (!hash || hash->version != 1 || size != sizeof(Message) ||
      std::memcmp(hash->value, expected, sizeof(expected))) return nullptr;
  return &ops;
}}
'''
output.write_text(cpp)
