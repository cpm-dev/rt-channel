## Summary

<!-- One or two sentences: what this PR does and why. -->

## Changes

<!-- Bullet the meaningful changes. open_pr.sh pre-fills the commit list below. -->

## Real-time impact

- [ ] No allocation, locking, I/O or blocking syscalls added to the producer hot path
- [ ] Hot path unchanged by this PR

<!-- If the hot path changed, say how and what you measured. -->

## Shared-memory layout

- [ ] `ShmLayout`, `ShmHeader` and `Message` unchanged
- [ ] Layout changed **and** `kShmVersion` bumped

## Failure modes affected

<!-- Which rows of the README failure-mode table does this touch? Delete if none. -->

| Failure | Change |
| --- | --- |
| | |

## Testing

- [ ] Clean build (`rm -rf build`) with GCC on Linux, `-Werror` clean
- [ ] `ctest` passes
- [ ] `ctest` passes under `-DSANITIZE=thread`
- [ ] `scripts/pre_commit.sh check` (formatting) passes
- [ ] New tests cover the change (list them below)

<!-- Tests added or changed: -->

## Results

<!-- Jitter/latency numbers or plots if this affects measurement. Note the machine and kernel. Delete if N/A. -->
