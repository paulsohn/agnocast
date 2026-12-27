# Endurance test

Prepare the [full guest environment](../README.md), including native
examples. Start from the checkout root. Keep the kernel, hook, build and
input paths fixed. Reserve the machine against suspend or reboot.

```bash
SOAK_SECONDS=60 bash qualification/environment/vm/vm build/rehearsal soak
cat build/rehearsal/status
export REHEARSAL="$PWD/build/rehearsal"
SOAK_SECONDS=28800 bash qualification/environment/vm/vm build/overnight soak
cat build/overnight/status
tail -1 build/overnight/logs/result/events.jsonl
```

The long mode compares the input manifest with the passed one-minute
rehearsal, excluding duration. The guest runs continuous delivery,
endpoint churn, peer replacement, gateway exports and intermittent bag
readback alongside native examples. To request an early stop, create
`build/overnight/logs/STOP` from another terminal. A short run cannot
qualify eight hours.

The [archived run](soak-32fea6e.json) predates the directory reorganization.
Compare the continuous sent and received counts separately from the samples
recorded during selected windows. Its fingerprints describe the original
guest and scripts. See the [evaluation](../../EVALUATION.md) for scope.
