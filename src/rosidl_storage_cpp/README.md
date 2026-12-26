# C++ storage visitors for Lyrical

This ROSIDL extension builds a companion library named
`lib<package>__rosidl_storage_cpp.so` with a message package. It has no
Agnocast dependency. A client supplies a synchronous region predicate.
The region must be one contiguous mapping. The visitor may check the
enclosing range of all fields in one call.

## Building

When the generator is installed in a sourced underlay, packages using
`rosidl_default_generators` discover it through the ament index.
Build the message package as usual. If the generator and message package
are first built together, declare the build order in the message package.

```xml
<buildtool_depend>rosidl_storage_cpp</buildtool_depend>
```

The [clean workspace test](../../qualification/v3/nested/storage/smoke)
generates a library during the same colcon build. There is no type list
to maintain or second generation command. A package already installed
without visitors continues to work through its consumer's fallback.
Generating visitors for that package requires building its interfaces
from source. Reconfigure existing CMake build trees after adding the generator.

## Contract

The extension consumes the same description JSON and generated headers as
the C++ message. It emits a versioned resolver per supported dynamic message.
A consumer checks the type hash and C++ size, keeps the library loaded, and
passes a valid object of the matching generated type. Build clients and
visitors with the same C++ ABI, headers and default allocator. A matching
hash and size alone cannot establish ABI compatibility.

- `inspect` takes a const message. It checks string storage and sequence
  capacity, including unused slots. A zero-capacity sequence needs no storage.
- `relocate` requires exclusive ownership and the destination allocator
  already active. It replaces private allocations, recursively visiting
  children after the parent. Existing references into the object can be
  invalidated. A failure leaves an equivalent value, possibly with some
  replacements already made. Inspect again before sharing the result.
- The consumer decides how to handle a failed check. A client can use
  inspection alone.

The current generator covers nested messages, fixed arrays, ordinary
strings and unbounded vectors. It omits visitors for unsupported layouts
including bounded sequences, wide strings, packed boolean vectors and
Lyrical byte Buffers. Services and actions are outside its scope.
