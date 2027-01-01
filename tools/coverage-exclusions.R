# Compute covr `line_exclusions` for mori's vendored C layer.
#
# The view layer (src/mori.h, src/altrep.c — vendored from mizu) and the
# region layer (src/mori_region.h, src/shm.c — from libmizu) carry code mori
# can never execute but tools/vendor.sh cannot carve without editing live
# functions:
#
#   * the cross-language staging mode (foreign = 1) and its NA bitmap
#     machinery — mori_create hard-wires foreign = 0;
#   * the embedder veto walk (ok != NULL, sp != NULL) — mori sizes with
#     ok = NULL and no pre-measured sums;
#   * ALTREP methods R never calls while Dataptr_or_null returns the SHM
#     pointer (the Get_region set) or the vector is a list
#     (Dataptr_or_null on VECSXP);
#   * the release-hook fire branch — the hook setters are not vendored, so
#     no hook is ever armed;
#   * the write-unwind cleanup's failure arm (a write that raises into a
#     fresh region);
#   * geometry overflow guards — they fire only past SIZE_MAX / INT64_MAX
#     arithmetic or multi-GB attribute blobs, beyond what a test can
#     allocate;
#   * the two-pass write invariant's disagreement errors (a count/write pair
#     cannot diverge on well-formed input);
#   * defensive arms reachable only from broken internal state (NULL chain
#     links, mismatched tags, unsupported types behind dispatch guards);
#   * embedder surface with no caller in mori (mori_keeper, the CPLX/RAW
#     GET_REGION arms — no complex or raw ALTREP with a NULL data pointer
#     exists for mori to share — the attrs write hook arm);
#   * the MIZL directory reader arms that even crafted regions cannot reach:
#     mori_unwrap_element's own validation pre-empts the tag default and the
#     remote-leaf entry checks, the walk pre-empts the n32 guard, and the
#     string length bound needs an infeasible region;
#   * platform error arms no test can raise deterministically (shm.c: the
#     OTHER errno class, fcntl and fstat/mmap failures, the thread-race
#     loser, reap-walk OOM, the confstr fallback, the pre-fork and exit
#     guards).
#
# Ranges are located by text anchors, not line numbers, so they track
# re-vendoring. Every anchor must match exactly as many times as declared:
# drift is an error in the coverage workflow, never a silent wrong range.

mori_coverage_exclusions <- function(pkg = ".") {
  read_src <- function(name) {
    lines <- readLines(file.path(pkg, "src", name), warn = FALSE)
    attr(lines, "name") <- name
    lines
  }

  # Positions of all matches; fails unless exactly `n`.
  at <- function(lines, pattern, n = 1L) {
    m <- grep(pattern, lines, perl = TRUE)
    if (length(m) != n) {
      stop(
        "coverage-exclusions: anchor '",
        pattern,
        "' matched ",
        length(m),
        " times (expected ",
        n,
        ") in ",
        attr(lines, "name")
      )
    }
    m
  }

  # Whole-function span: the signature line to the next '}' at column 0.
  fn_span <- function(lines, sig) {
    s <- at(lines, sig)
    close <- grep("^}", lines, perl = TRUE)
    close <- close[close > s][1L]
    if (is.na(close)) {
      stop(
        "coverage-exclusions: no closing brace after '",
        sig,
        "' in ",
        attr(lines, "name")
      )
    }
    seq.int(s, close)
  }

  # Offsets relative to each of the n anchor matches.
  rel <- function(lines, pattern, lo, hi, n = 1L) {
    unlist(lapply(at(lines, pattern, n), function(m) seq.int(m + lo, m + hi)))
  }

  # From the line after the anchor to the first '}' at two-space indent
  # (an `if (foreign ...) { ... }` block; the condition line itself is
  # executed and stays in coverage).
  block_close <- function(lines, pattern) {
    s <- at(lines, pattern)
    close <- grep("^  }$", lines, perl = TRUE)
    close <- close[close > s][1L]
    if (is.na(close)) {
      stop(
        "coverage-exclusions: no closing brace after '",
        pattern,
        "' in ",
        attr(lines, "name")
      )
    }
    seq.int(s + 1L, close)
  }

  altrep <- read_src("altrep.c")
  altrep_ex <- c(
    # Get_region: unreachable while Dataptr_or_null returns the SHM pointer
    # (every region-iterating consumer takes the pointer fast path).
    fn_span(altrep, "^static R_xlen_t mori_vec_region\\("),
    fn_span(altrep, "^static R_xlen_t mori_real_Get_region\\("),
    fn_span(altrep, "^static R_xlen_t mori_integer_Get_region\\("),
    fn_span(altrep, "^static R_xlen_t mori_logical_Get_region\\("),
    fn_span(altrep, "^static R_xlen_t mori_raw_Get_region\\("),
    fn_span(altrep, "^static R_xlen_t mori_complex_Get_region\\("),
    # DATAPTR_OR_NULL on a VECSXP: no base R code path requests one.
    fn_span(altrep, "^static const void \\*mori_list_Dataptr_or_null\\("),
    # foreign = 1 staging: the validity-section writes.
    block_close(altrep, "^  if \\(foreign\\) \\{$"),
    block_close(altrep, "^  if \\(foreign && type != RAWSXP\\) \\{$"),
    block_close(altrep, "^  if \\(foreign && TYPEOF\\(x\\) != RAWSXP\\) \\{$"),
    rel(
      altrep,
      "if \\(foreign && type != STRSXP && type != RAWSXP\\) \\{$",
      1L,
      9L
    ),
    rel(
      altrep,
      "if \\(foreign && \\(any_na_atomic \\|\\| any_remote\\)\\) \\{$",
      1L,
      10L
    ),
    # The embedder veto walk (mori_create passes ok = NULL, sp = NULL).
    rel(altrep, "if \\(ok != NULL && !foreign\\) \\{$", 1L, 4L, n = 2L),
    rel(
      altrep,
      "if \\(ok != NULL\\) \\{ \\*ok = 0; UNPROTECT\\(1\\); return 0; \\}$",
      0L,
      0L
    ),
    rel(altrep, "if \\(sp != NULL\\) \\{$", 1L, 4L),
    # The unwind cleanup's failure arm (both branches of the jump path).
    rel(altrep, "^static void mori_write_cleanup\\(", 2L, 11L),
    # The hook branches: the setters are not vendored, so no hook is ever
    # armed — the release fire and the attrs blob hook dispatch are dead.
    rel(altrep, "^static inline void mori_release_once\\(", 2L, 4L),
    rel(altrep, "^  if \\(mori_attrs_size_hook != NULL\\) \\{$", 1L, 3L),
    rel(altrep, "expected = mori_attrs_size_hook != NULL \\?$", 0L, 3L),
    rel(altrep, "mori_attrs_read_hook != NULL\\)$", 0L, 1L),
    rel(altrep, "mori_attrs_write_hook\\(dst, capacity, x\\)", 0L, 0L),

    # Embedder surface with no caller in mori: mori_keeper, and the CPLX/RAW
    # GET_REGION arms — they fire only for an ALTREP with a NULL data
    # pointer, and no complex or raw ALTREP source exists for mori to share
    # (mori's own views always answer a pointer; compact sequences are
    # int/real only).
    fn_span(altrep, "^SEXP mori_keeper\\(SEXP x\\) \\{"),
    rel(altrep, "COMPLEX_GET_REGION\\(", 0L, 1L, n = 2L),
    rel(altrep, "RAW_GET_REGION\\(", 0L, 1L, n = 2L),

    # Geometry overflow guards: they fire only past SIZE_MAX / INT64_MAX
    # arithmetic or multi-GB attribute blobs — beyond what a test can
    # allocate.
    rel(altrep, "^static void mori_need\\(", 2L, 2L),
    rel(
      altrep,
      "Rf_error\\(\"mori: layout geometry overflow\"\\)",
      0L,
      0L,
      n = 2L
    ),
    rel(altrep, "layout plan is too large", 0L, 0L, n = 2L),
    rel(altrep, "if \\(ok != NULL\\) \\*ok = 0;$", 0L, 1L, n = 9L),
    rel(altrep, "!mori_size_add\\(str_bytes", 1L, 1L),
    rel(
      altrep,
      "!mori_size_add\\(MORI_HEADER_SIZE, data_size, &total\\)\\)$",
      1L,
      1L
    ),
    rel(
      altrep,
      "!mori_size_add\\(total, mori_attrs_size\\(x, attrs, NULL, NULL, plan\\), &total\\)\\) \\{$",
      1L,
      2L
    ),
    rel(
      altrep,
      "!mori_size_add\\(total, attrs_size, &total\\) \\|\\| total > INT64_MAX\\)$",
      1L,
      1L,
      n = 2L
    ),
    rel(altrep, "atomic layout geometry overflow", 0L, 0L, n = 4L),
    rel(altrep, "string layout geometry overflow", 0L, 0L, n = 3L),
    rel(altrep, "list layout geometry overflow", 0L, 0L),
    rel(altrep, "list leaf geometry overflow", 0L, 0L),
    rel(altrep, "serialized leaf is too large", 0L, 0L),
    rel(altrep, "attribute blob is too large", 0L, 0L, n = 2L),

    # The two-pass write invariant: a count/write pair never disagrees on
    # well-formed input.
    rel(altrep, "layout write disagrees with its size pass", 0L, 0L, n = 6L),
    rel(altrep, "attribute blob write disagrees", 0L, 0L),

    # Defensive arms: broken internal state only (NULL chain links,
    # mismatched tags, unsupported types behind dispatch guards).
    rel(altrep, "name_len \\+ 2 \\+ 11 \\* \\(size_t\\) len >= buflen", 1L, 1L),
    rel(altrep, "if \\(TYPEOF\\(hop\\) != EXTPTRSXP \\|\\|", 1L, 1L),
    rel(altrep, "default: break;", 0L, 0L),
    rel(altrep, "default:       return \\(void \\*\\) DATAPTR_RO", 0L, 0L),
    rel(altrep, "value has no shared-memory layout", 0L, 0L),
    rel(altrep, "a view's identifier no longer resolves", -1L, 0L),
    rel(altrep, "^mori_shm \\*mori_chain_shm\\(SEXP x\\) \\{$", 5L, 5L),
    rel(altrep, "TYPEOF\\(hop\\) != EXTPTRSXP\\) return NULL", 0L, 0L),
    rel(
      altrep,
      "^static SEXP mori_list_Serialized_state\\(SEXP x\\) \\{$",
      3L,
      3L
    ),
    rel(altrep, "internal: invalid view cache anchor", 0L, 0L)
  )

  view <- read_src("mori.h")
  view_ex <- c(
    fn_span(view, "^static inline int mori_altrep_readable\\("),
    # Callers pass only shm-eligible types.
    rel(view, "default:       return 0;", 0L, 0L)
  )

  region <- read_src("mori_region.h")
  region_ex <- c(
    # The foreign staging mode's NA bitmap helpers.
    fn_span(region, "^MORI_EXT_INLINE int mori_ext_na_real_bits\\("),
    fn_span(region, "^MORI_EXT_INLINE int mori_ext_na_at\\("),
    fn_span(region, "^MORI_EXT_INLINE void mori_morh_validity_set\\("),
    fn_span(region, "^MORI_EXT_INLINE uint64_t mori_ext_na_build_impl\\("),
    fn_span(region, "^MORI_EXT_INLINE uint64_t mori_na_build\\("),

    # The MIZL directory reader arms that even crafted regions cannot reach:
    # mori_unwrap_element's own ladder rejects an unknown or tensor tag before
    # the reader sees it (so the tag default and tensor arm are pre-empted), the walk's own
    # bounds checks pre-empt the n32 guard, the string length bound fires
    # only past 2^50 strings — an infeasible region — and a malformed
    # remote-leaf entry errors in mori_unwrap_remote's canonical reader.
    rel(region, "case MORI_MORL_TAG_REMOTE:", 4L, 4L),
    rel(region, "if \\(tag == MORI_MORL_TAG_REMOTE\\) \\{", 1L, 3L),
    rel(region, "if \\(tag == MORI_TYPE_TENSOR\\) \\{$", 1L, 4L),
    rel(region, "MORI_MORS_DATA_OFF\\(e->length\\) > body", 1L, 1L),
    rel(region, "MORI_HEADER_SIZE\\) / MORI_MORL_ENTRY_SIZE\\)$", 1L, 1L)
  )

  ser <- read_src("serialize.c")
  ser_ex <- c(
    # Stream-size overflow and the two-pass capacity guard (the
    # corrupt-payload error is exercised by test-corruption.R on Linux).
    rel(ser, "serialized stream is too large", 0L, 0L),
    rel(ser, "serialized stream exceeds destination capacity", 0L, 0L)
  )

  shm <- read_src("shm.c")
  shm_ex <- c(
    # Platform-defensive arms no test can raise deterministically: the
    # macOS fcntl failure, the thread-race loser, reap-walk OOM, and
    # fstat/mmap failure on a consumer open.
    rel(
      shm,
      "if \\(fd >= 0 && fcntl\\(fd, F_SETFD, FD_CLOEXEC\\) != 0\\) \\{",
      1L,
      4L
    ),
    rel(shm, "close\\(nfd\\);", 0L, 1L),
    rel(
      shm,
      "if \\(mori_reap_unlink\\(name, list, cap, count\\) != 0\\) \\{",
      1L,
      2L
    ),
    rel(shm, "mori_reap_log\\(path", 1L, 1L),
    rel(shm, "if \\(fstat\\(fd, &st\\) != 0\\) \\{$", 1L, 2L),
    rel(shm, "if \\(addr == MAP_FAILED\\) \\{$", 1L, 2L),
    # The OTHER errno class: no test can drive a create into it. RLIMIT_FSIZE
    # kills R itself at startup via SIGXFSZ, R's startup fd floor refuses
    # limits low enough for EMFILE (and the 128-connection table caps
    # self-exhaustion below any workable limit), and EACCES needs root.
    # (The second match is the Windows classify, not compiled on POSIX.)
    rel(shm, "return MORI_ERRCAT_OTHER", 0L, 0L, n = 2L),
    rel(shm, "an unexpected error occurred", 0L, 1L),
    # ftruncate failure at create: tmpfs and Darwin apply the size
    # virtually — Linux's statvfs guard and the mmap report the failure.
    rel(shm, "ftruncate\\(fd, \\(off_t\\) size\\)", 1L, 1L),
    # The confstr fallback to /tmp: confstr does not fail on macOS.
    rel(shm, "\"%s\", \"/tmp\"", 0L, 2L),
    # The unlink helper: its only unlink = 1 caller is the write-cleanup
    # failure arm, itself unreachable.
    rel(
      shm,
      "if \\(mori_shm_is_creator\\(shm\\)\\) mori_log_release\\(\\);",
      -5L,
      2L
    ),
    # The mapping count never exceeds 1: mizu_shm_retain is not vendored.
    rel(shm, "atomic_fetch_sub_explicit\\(&shm->refs", 1L, 1L),
    # The pre-fork guard and the exit-time live guard: create/teardown
    # counts are balanced per process, and finalizers run before library
    # unload, so neither fires.
    rel(shm, "^static void mori_log_release\\(", 5L, 5L),
    rel(shm, "__attribute__\\(\\(destructor\\)\\)", 2L, 2L)
  )

  list(
    "src/altrep.c" = sort(unique(altrep_ex)),
    "src/mori.h" = sort(unique(view_ex)),
    "src/mori_region.h" = sort(unique(region_ex)),
    "src/serialize.c" = sort(unique(ser_ex)),
    "src/shm.c" = sort(unique(shm_ex))
  )
}
