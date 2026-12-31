# AGENTS.md

Guidance for AI coding agents working on mori. mori shares R objects
between local processes through POSIX shared memory or Win32 file
mappings and ALTREP. It requires R \>= 4.3 and has no runtime
dependencies. The public API is
[`share()`](https://mori.r-lib.org/dev/reference/share.md),
[`map_shared()`](https://mori.r-lib.org/dev/reference/map_shared.md),
[`shared_name()`](https://mori.r-lib.org/dev/reference/shared_name.md),
[`is_shared()`](https://mori.r-lib.org/dev/reference/is_shared.md), and
[`prune_shared()`](https://mori.r-lib.org/dev/reference/prune_shared.md);
the R functions are thin `.Call` wrappers around C.

## Commands

``` r

devtools::test()                                    # full testthat suite
testthat::test_file("tests/testthat/test-nested.R") # one test file
devtools::document()                                # roxygen2 -> man/, NAMESPACE
rmarkdown::render("README.Rmd")                     # rebuild README.md
```

``` bash
R CMD build .
R CMD check --no-manual --compact-vignettes=gs+qpdf mori_*.tar.gz
bash tools/vendor.sh                    # re-vendor both C layers
bash tools/vendor.sh --region-only      # or --view-only
bash tools/vendor.sh --check            # verify generated-file hashes; no network
```

Use `--mizu ref` and `--libmizu ref` to override vendored refs. Run the
relevant tests after C changes and `tools/vendor.sh --check` after
re-vendoring. R’s in-source build ignores header dependencies: run
`rm src/*.o src/*.so` after re-vendoring and before reinstalling.
`compile_commands.json` is generated on installation for clangd.

## Generated files and vendoring

Never edit these files directly in mori:

| Files                                           | Source of truth          |
|-------------------------------------------------|--------------------------|
| `src/shm.c`, `src/mori_region.h`                | libmizu                  |
| `src/mori.h`, `src/altrep.c`, `src/serialize.c` | mizu                     |
| `src/VENDOR`                                    | `tools/vendor.sh`        |
| `R/import-standalone-defer.R`                   | withr standalone `defer` |
| `NAMESPACE`, `man/`                             | roxygen2                 |
| `README.md`                                     | `README.Rmd`             |

For vendored C, make changes upstream and re-run `tools/vendor.sh`;
`src/VENDOR` and CI reject hand edits. mizu owns the canonical view and
wire layouts, libmizu the region primitives. Unless explicitly
overridden, the libmizu ref comes from the selected mizu’s vendored
libmizu manifest—preserve that pairing.

Carve and strip boundaries are paired `/* mori-vendor: ... */` comment
markers in upstream sources, never function definitions or other
code-line anchors. Move the markers upstream when boundaries change.
Substitutions are single-pass, longest-match token maps in
`tools/substitutions-{region,view}.tsv`; do not replace them with
ordered sed or repair rules. Local `MIZU_SRC`/`LIBMIZU_SRC` checkouts
must match the requested ref; dirty trees require the corresponding
`*_ALLOW_DIRTY=1` opt-in.

## Code map

- `R/share.R`: public wrappers; `src/init.c`: `.Call` registration.
- `src/altrep.c`:
  [`share()`](https://mori.r-lib.org/dev/reference/share.md) dispatch,
  ALTREP classes, layout size/write pairs, region open/wrap,
  identifiers, serialization, and keeper-chain lifetime.
- `src/serialize.c`: exact-size serialization streams, fallback elements
  and attributes, and persistent-reference tables.
- `src/shm.c`: platform mappings, finalizers, error classification, and
  orphan reaping.
- `src/mori_region.h` and `src/mori.h`: wire constants, layout helpers,
  shared types, and internal declarations.

The vendored hook typedefs/statics and foreign/veto branches remain
because they are interleaved with live code, but mori never arms the
hooks and calls the host path with `foreign = 0`, `ok = NULL`, and
`sp = NULL`.

## Core invariants

### Sharing and concurrency

- Sharing is **write-once on the host, read-many on consumers, COW on
  mutation**. Every new share allocates a fresh region; never mutate or
  lock an existing region. Publish a name only after the complete region
  is written.
- Atomic vectors become MORH, strings MORS, and lists/pairlists/data
  frames MORL; pairlists are coerced to VECSXP at every level.
  Unsupported top-level values, including NULL, environments, and
  closures, pass through without creating shared memory.
- Re-sharing an unchanged mori view returns it unchanged. This is
  required for sub-list identity and
  [`shared_name()`](https://mori.r-lib.org/dev/reference/shared_name.md).
  A diverged view is written to a new region; unchanged shared children
  become remote leaves rather than being copied.
- Names contain creator PID and a per-process counter. Creation is
  exclusive; a collision is an error, never an opportunity to reuse an
  orphan.
  [`prune_shared()`](https://mori.r-lib.org/dev/reference/prune_shared.md)
  reaps dead-PID regions only and cannot reap a live process’s own
  names.
- Host unlink finalizers run only when the recorded creator PID equals
  `getpid()`. Preserve this fork guard so
  [`parallel::mclapply()`](https://rdrr.io/r/parallel/mclapply.html)
  children cannot unlink parent regions.

### Layouts and two-pass writes

- Every count/size function must agree with its write counterpart to the
  byte on the host path (`foreign = 0`). Mirror changes in both sides of
  `mori_serialize_count`/`mori_serialize_into`,
  `mori_attrs_size`/`mori_attrs_write`,
  `mori_nested_size`/`mori_nested_write`, `morh_size`/`morh_write`, and
  `mors_size`/`mors_write`. Foreign staging is the sole exception: its
  size pass may reserve validity bytes that a clean write does not
  spend.
- A failed write longjmps through cleanup that closes and unlinks the
  fresh region. Return the created ALTREP through the write context, not
  the `R_UnwindProtect` return channel, so it leaves with NAMED 0 and
  its first in-place write COWs in place.
- Headers are 64 bytes; element `data_offset` values are 64-byte
  aligned. Zero reserved header bytes on every write, reject unknown
  format-flag bits, and refuse upstream tensor layouts. The C layouts
  and `tests/testthat/test-corruption.R` are the detailed format
  references.
- Attributes trail their data as serialized R objects. Class-only
  integer64 uses its wire tag to carry the class and has no attribute
  blob. Nested MORL regions are inline. Remote leaves reference an
  already-shared, attribute-free view and cross-check its metadata when
  read.
- String blocks contain a validity bitmap, int64 offsets, encoding
  bytes, and packed data. The bitmap is the string NA test. MORH/MORL
  validity sections belong to foreign staging; the mori host path leaves
  them absent and uses R’s NA sentinels.
- Distinct environments, external pointers, and weak references receive
  stable 1-based indices across the size/write passes and are serialized
  once into a hook-free table on the root MORL. Protect the table
  objects across both passes, append and publish the table only after
  every other section is complete, and let nested MORLs inherit it.
  MORH, MORS, and foreign writes do not emit tables.

### ALTREP, COW, and serialization

- Any ALTREP method that mutates or returns a writable pointer must
  check `R_altrep_data2(x)` first. Non-NULL `data2` means the value is
  materialized and the SHM pointer is no longer authoritative.
- A view with no other references may be written in place and remain a
  view. `mori_shm_name()` returns NULL once its value diverges; sharing
  it then creates a new region. A detached list always diverges. For
  vectors and strings, writable-pointer requests mark divergence
  unknown, not certain: the next name request compares the materialized
  value with the region and caches the verdict. Restoring the original
  value restores the name. In-place attribute edits are not tracked.
- `mori_format_chain` is the canonical identifier formatter and
  keeper-chain walker. Paths are 1-based on the wire and 0-based
  internally. `MORI_PREFIX_LITERAL` is the single prefix definition
  shared by region naming and parsing; do not duplicate it.
- Preserve the validation split:
  [`map_shared()`](https://mori.r-lib.org/dev/reference/map_shared.md)
  returns `NULL` for malformed identifiers; well-formed identifiers with
  missing, corrupt, or inconsistent regions produce errors. A failed
  identifier probe during unserialization must not silently become
  materialized data. Validate every header, flag, table, directory span,
  alignment, and string span before access—corrupt input must never
  cause an out-of-bounds read.
- Serialization falls back to materialized data when `mori_written` is
  true (vector/string `data2` set or list detached) or nesting exceeds
  `MORI_MAX_PATH`. Bare STRSXP string states mean identifiers, while
  materialized string states are wrapped in a length-1 VECSXP to keep
  the wire forms unambiguous.

### Lifetime and platform rules

- Keeper chains are ownership, not bookkeeping: `mori_shm_tag` owns a
  mapping, `mori_host_tag` its host unlink/handle, `mori_owned_tag` an
  allocated view, and `mori_root_tag` a root reference-table context.
  Preserve each extptr’s `prot` chain so leaves pin their parent views,
  mapping, and host name across GC.
- Every owned struct starts with `mori_owned`, allowing the common
  finalizer to recover it. Release hooks fire exactly once, at COW
  materialization or finalization; ALTLIST views release only at
  finalization because extracted elements still use the region.
- Consumer opens share a process-global, name-keyed LRU mapping cache
  (`MORI_CACHE_MAX`). Eviction drops only the cache reference, never a
  live view’s mapping. Consequently, an unlinked name may continue
  resolving until eviction; do not strengthen
  [`prune_shared()`](https://mori.r-lib.org/dev/reference/prune_shared.md)
  semantics without addressing this cache.
- A view emitted into another share by reference must have its keeper
  retained by the new host (`mori_emit`). A view merely opened by name
  does not own that name.
- Classify native SHM errors before any close or unlink can overwrite
  errno/`GetLastError`.
- Linux uses file-backed `/dev/shm` directly. macOS cannot enumerate
  kernel SHM names, so reaping uses a single-writer, append-only per-PID
  log under `TMPDIR`; each record is a 4-byte name counter. Logging is
  best-effort and fork-guarded, and the live-region count controls
  log/directory cleanup. Windows host mappings must keep their handle
  alive until consumers open them.

## Testing and package conventions

- Tests use testthat edition 3 and are grouped by topic under
  `tests/testthat/`. Do not add `skip_on_cran()` or environment-variable
  gates.
- `test-corruption.R` constructs malformed regions byte-by-byte. Update
  its helpers with every layout change, use native binary serialization
  (`serialize(..., xdr = FALSE)`), and preserve 64-byte alignment. These
  tests run only on Linux because they require file-backed `/dev/shm`;
  Ubuntu CI exercises them when macOS skips them.
- Coverage exclusions in `tools/coverage-exclusions.R` locate
  unreachable vendored/dead branches by text anchors, not line numbers.
  Re-vendoring must keep every anchor matching; update the exclusions or
  upstream carve deliberately when affected code changes.
- Use roxygen2 markdown and keep the development version suffix `.9000`.
