# Changelog

## mori (development version)

- [`share()`](https://mori.r-lib.org/dev/reference/share.md) now
  preserves the identity of shared reference objects in nested lists
  while keeping them zero-copy.
- [`shared_name()`](https://mori.r-lib.org/dev/reference/shared_name.md)
  now returns `NULL` for a shared object modified in place, and
  [`share()`](https://mori.r-lib.org/dev/reference/share.md) shares its
  new value. Previously the name still gave the old value.
- Fixed a “region not found” error when reading a
  [`share()`](https://mori.r-lib.org/dev/reference/share.md) result
  after garbage collection of a shared object it references.
- Assigning to an element of a shared character vector or list no longer
  errors.

## mori 0.3.0

CRAN release: 2026-12-15

### Breaking changes

- Region layout change: regions are incompatible with those created by
  mori 0.2.x — processes sharing regions on one machine must run the
  same mori minor version.
- The C layer is now vendored from mizu (ALTREP view layer) and libmizu
  (shared-memory region layer) via `tools/vendor.sh`; the string region
  layout is now Arrow large_utf8-shaped.

### New features

- [`share()`](https://mori.r-lib.org/dev/reference/share.md) of a list
  or data frame holding an already-shared element now stores a reference
  to the existing region instead of copying the data — composing shared
  objects no longer duplicates memory, and the element keeps its
  original
  [`shared_name()`](https://mori.r-lib.org/dev/reference/shared_name.md).
- [`share()`](https://mori.r-lib.org/dev/reference/share.md) now
  supports S4 objects built on vectors or lists (previously the S4
  object bit was silently dropped).

### Improvements

- `[` on shared atomic vectors is now as fast as on plain vectors
  ([\#60](https://github.com/r-lib/mori/issues/60),
  [@michaelmayer2](https://github.com/michaelmayer2)).
- [`share()`](https://mori.r-lib.org/dev/reference/share.md) of
  attribute-heavy objects and nested lists is faster: the write pass no
  longer re-serializes each element just to measure its size.
- [`map_shared()`](https://mori.r-lib.org/dev/reference/map_shared.md)
  now reuses a cached read-only mapping for recently opened regions, so
  repeated opens of one region are cheaper. A pruned region’s name may
  remain resolvable from this cache until its entry is evicted.

### Fixes

- Fixed `[` subsetting of a shared vector materializing a full private
  copy ([\#59](https://github.com/r-lib/mori/issues/59),
  [@michaelmayer2](https://github.com/michaelmayer2)).
- [`prune_shared()`](https://mori.r-lib.org/dev/reference/prune_shared.md)
  on macOS now returns only the regions it actually removed (previously
  it could also report a region that was already gone).
- Fixed type confusion on unserialize when a shared string’s content
  resembled a shared memory identifier (e.g. a stored
  [`shared_name()`](https://mori.r-lib.org/dev/reference/shared_name.md)
  value).
- Fixed a forked child process
  (e.g. [`parallel::mclapply`](https://rdrr.io/r/parallel/mclapply.html))
  unlinking the parent’s live region when garbage-collecting an
  inherited shared object.
- Fixed [`share()`](https://mori.r-lib.org/dev/reference/share.md)
  leaking its shared memory region when the write failed partway
  (e.g. on allocation error).
- [`map_shared()`](https://mori.r-lib.org/dev/reference/map_shared.md)
  and element access now fully validate a region’s structure, raising a
  clear R error if it is malformed.

## mori 0.2.2

CRAN release: 2026-07-21

- Region name counters now start at a per-process random value, so a
  process reusing a crashed process’s PID no longer collides with its
  orphaned regions ([\#50](https://github.com/r-lib/mori/issues/50)).

## mori 0.2.1

CRAN release: 2026-06-09

- New
  [`prune_shared()`](https://mori.r-lib.org/dev/reference/prune_shared.md)
  removes shared memory regions orphaned by a process that was killed
  before it could clean up
  ([\#25](https://github.com/r-lib/mori/issues/25)).
- When [`share()`](https://mori.r-lib.org/dev/reference/share.md) fails
  to create a shared memory region it now reports the requested size
  and, where applicable, an actionable hint (e.g. raising a container’s
  `/dev/shm` limit) instead of a generic message
  ([\#29](https://github.com/r-lib/mori/issues/29)).

## mori 0.2.0

CRAN release: 2026-05-09

- Wire-format change (breaking): The serialization format and the shared
  memory region naming scheme have both changed.
- [`shared_name()`](https://mori.r-lib.org/dev/reference/shared_name.md)
  and
  [`map_shared()`](https://mori.r-lib.org/dev/reference/map_shared.md)
  now round-trip for sub-lists and extracted elements, not just whole
  shared objects. Sub-object identifiers carry a bracketed index path
  (e.g. `/mori_abc_1[2,3]`).
- [`shared_name()`](https://mori.r-lib.org/dev/reference/shared_name.md)
  now returns `NULL` for non-shared inputs (previously the empty string
  `""`); `shared_name(x) %||% ""` retains the previous behaviour.
- [`share()`](https://mori.r-lib.org/dev/reference/share.md) on Linux
  fails with a clean R error when `/dev/shm` is too small (typical in
  containers, where the limit can be raised at start) instead of
  SIGBUS-ing mid-serialize
  ([\#14](https://github.com/r-lib/mori/issues/14)).
- [`map_shared()`](https://mori.r-lib.org/dev/reference/map_shared.md)
  on Linux no longer prefaults the whole region, restoring lazy
  first-touch access to match macOS.

## mori 0.1.0

CRAN release: 2026-04-21

- Initial CRAN release.
