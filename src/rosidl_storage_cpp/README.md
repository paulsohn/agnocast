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

The [clean workspace test](../../qualification/reliability/storage/smoke)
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
  already active. Call it only after a failed inspection. Repair can
  invalidate references into the object. A failure leaves an equivalent
  value, possibly with some allocations already replaced. Inspect again
  before sharing the result, even if repair succeeds.
- The consumer decides how to handle a failed check. A client can use
  inspection alone.

The current generator covers nested messages, fixed arrays, ordinary
strings and unbounded vectors. It omits visitors for unsupported layouts
including bounded sequences, wide strings, packed boolean vectors and
Lyrical byte Buffers. Services and actions are outside its scope.

## Choosing a repair

The initial inspection checks one enclosing address range. If that fails,
the range alone cannot tell whether an allocation inside it is reusable.
Private allocations on opposite sides of the pool can enclose the pool
without using it. A separate pass on failed inspection keeps per-field
pool lookups off the successful path.

If the object has any reusable storage, the visitor moves private vectors
into the target region before visiting their children. Moving the elements
preserves independently allocated shared strings and nested sequences.
An inline string travels with its parent and cannot be reused separately.

If nothing can be reused and move assignment is nonthrowing, the visitor
copy-constructs the complete value and moves it into the original root.
The temporary root lives on the heap to bound stack usage for messages
with large fixed arrays. Budget for the temporary root as well as the new
dynamic fields. Construction can fail without changing the original.
Types without nonthrowing move assignment always use selective repair.
