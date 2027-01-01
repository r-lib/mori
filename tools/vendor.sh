#!/usr/bin/env bash
# Vendors mori's C layer from its two upstreams in one pass — the region
# layer from libmizu, the view layer from mizu — applying the literal
# substitution maps that restore the /mori_ runtime namespace. libmizu is
# the upstream source of truth for the region layer and mizu for the view
# layer; mori tracks both. One script, because the pair is one consistent
# unit: the view layer's region references resolve onto the region header
# assembled here, and the libmizu ref defaults to the one mizu's own
# vendored libmizu records (the pairing mizu was built against).
#
# Generated files (never edit by hand; changes go upstream and are pulled by
# re-running this script — src/VENDOR's hashes are the gate, checked by
# --check and CI):
#   src/mori_region.h  assembled from carved libmizu mizu.h / mizu_ext.h / internal.h / api.c sections
#   src/shm.c          libmizu src/shm.c (public handle API stripped at its mori-vendor
#                        markers: unused — that also orphans err_tls.c, which is not vendored)
#   src/mori.h         mizu src/view.h
#   src/altrep.c       mizu src/view.c
#   src/serialize.c    mizu src/serialize.c
#   src/VENDOR         sha256 manifest over the five files above
#
# The view layer also strips the embedder-only surface mori never calls (see
# the strip block below): the u64 landing class, the attrs interchange
# parse/match island, the hook setters, the remote-leaf directory walk,
# mori_release_now, mori_altrep_fini, the leaf and persistence-check hooks,
# the exported layout wrappers, and the strict mori_is_int64 — dead code
# that would otherwise tax every coverage run. The interleaved foreign/ok/sp
# branches inside live functions cannot be carved; they are excluded from
# coverage instead
# (tools/coverage-exclusions.R).
#
# The carve/strip boundaries are comments in the upstream sources, never
# code lines: libmizu and mizu carry paired /* mori-vendor: carve|strip
# begin <key> */ ... /* mori-vendor: carve|strip end <key> */ markers (see
# their AGENTS.md), which move with the code they bound. Code-line anchors
# rot as upstream refactors — do not reintroduce them.
#
# Substitutions are literal token maps (tools/substitutions-{region,view}.tsv)
# resolved by tools/substitute.awk in a single left-to-right, longest-match
# pass — no ordered sed rules, no repair rules. The namespace gates below
# verify no upstream identifier survives. Upstream comments are then stripped
# with their newlines preserved; generated provenance headers are retained.
#
# Usage: tools/vendor.sh [--region-only|--view-only] [--mizu ref] [--libmizu ref]
#        tools/vendor.sh --check
#   --check         verify src/ against src/VENDOR's hashes (the
#                   no-hand-edits gate; no network) and exit
#   --mizu ref      tag, branch, or full commit SHA for the view layer
#                   (default: the pin)
#   --libmizu ref   the same for the region layer (default: the ref mizu's
#                   vendored libmizu VENDOR file records when the view layer
#                   is vendored, else the pin)
#   MIZU_SRC / LIBMIZU_SRC    use local checkouts instead of cloning — each
#                   is verified to be at the requested ref (a stale checkout
#                   would silently break the mizu/libmizu pairing); a dirty
#                   checkout additionally needs MIZU_ALLOW_DIRTY=1 /
#                   LIBMIZU_ALLOW_DIRTY=1 (the stamp records -dirty)
#   MIZU_REPO / LIBMIZU_REPO  override the upstream clone URLs
#   MORI_DEST       write to a directory other than ./src (testing)
#
# Idempotent. Each layer greps its own output for stray upstream-namespace
# remnants and fails non-zero on any hit. Failure-atomic: outputs are
# assembled under a temp dir and moved into place only after the gates
# pass, so a failed run never leaves a partial generated file.

set -euo pipefail

MIZU_PIN="a6ca2153b7a7e97d8f7be1e0284de8eaad6f63e9"    # mizu: Send and receive torch tensors (#91)
LIBMIZU_PIN="1a2a9be7ee7146882c96ab146aba4c10b05d4fc7" # libmizu: Add MIZT tensor interop (#56)
MIZU_REPO="${MIZU_REPO:-https://github.com/shikokuchuo/mizu}"
LIBMIZU_REPO="${LIBMIZU_REPO:-https://github.com/shikokuchuo/libmizu}"
SCRIPTDIR="$(cd "$(dirname "$0")" && pwd)"
DEST="${MORI_DEST:-$SCRIPTDIR/../src}"
MANIFEST_FILES="altrep.c mori.h mori_region.h serialize.c shm.c"

do_region=1
do_view=1
do_check=0
mizu_ref=""
libmizu_ref=""
while [ $# -gt 0 ]; do
  case "$1" in
    --check)       do_check=1 ;;
    --region-only) do_view=0 ;;
    --view-only)   do_region=0 ;;
    --mizu)        mizu_ref="$2"; shift ;;
    --libmizu)     libmizu_ref="$2"; shift ;;
    *) echo "usage: tools/vendor.sh [--region-only|--view-only] [--mizu ref] [--libmizu ref]" >&2; exit 2 ;;
  esac
  shift
done

sha256() {
  if command -v sha256sum >/dev/null 2>&1; then sha256sum --text "$@"; else shasum -a 256 "$@"; fi
}

# --check: the no-hand-edits gate — recompute the manifest hashes and
# compare. No network, no upstreams involved.
check_manifest() {
  local manifest="$DEST/VENDOR" n rc=0 hash file actual
  [ -f "$manifest" ] || { echo "vendor: no manifest at $manifest — run tools/vendor.sh first" >&2; exit 1; }
  n="$(grep -cE '^[0-9a-f]{64}  [A-Za-z0-9_.-]+$' "$manifest" || true)"
  [ "$n" = "5" ] || { echo "vendor: $manifest lists $n files, expected 5" >&2; exit 1; }
  while read -r hash file; do
    case "$file" in
      altrep.c|mori.h|mori_region.h|serialize.c|shm.c) ;;
      *) echo "vendor: unexpected manifest entry '$file'" >&2; rc=1; continue ;;
    esac
    if [ ! -f "$DEST/$file" ]; then
      echo "vendor: src/$file is missing" >&2; rc=1; continue
    fi
    actual="$(cd "$DEST" && sha256 "$file" | awk '{print $1}')"
    if [ "$actual" != "$hash" ]; then
      echo "vendor: src/$file differs from the manifest (hand edit? re-vendor with tools/vendor.sh)" >&2
      rc=1
    fi
  done < <(grep -E '^[0-9a-f]{64}  ' "$manifest")
  [ "$rc" -eq 0 ] && echo "vendor: src/ matches src/VENDOR"
  return "$rc"
}

if [ "$do_check" -eq 1 ]; then
  if [ -n "$mizu_ref$libmizu_ref" ] || [ "$do_region" -eq 0 ] || [ "$do_view" -eq 0 ]; then
    echo "vendor: --check takes no other flags" >&2; exit 2
  fi
  check_manifest
  exit
fi

[ -n "$mizu_ref" ] || mizu_ref="$MIZU_PIN"

workdir="$(mktemp -d)"
stage="$workdir/stage"
mkdir -p "$stage" "$DEST"
cleanup() { rm -rf "$workdir"; }
trap cleanup EXIT

# fetch <repo> <ref> <dirname> [local-src] [allow-dirty-var] -> prints the
# source root: the local checkout unchanged, else a fresh shallow fetch
# under workdir. A commit SHA is not a ref: fetch it directly (GitHub
# serves reachable SHAs) — clone --branch only takes branch/tag names.
# NOTE: functions called via $() run with set -e disabled (no
# inherit_errexit on bash 3.2), so every fallible step exits explicitly.
fetch() {
  local repo="$1" ref="$2" dir="$3" local_src="${4:-}" allow_dirty_var="${5:-}"
  if [ -n "$local_src" ]; then
    local requested head
    requested="$(git -C "$local_src" rev-parse --verify "${ref}^{commit}" 2>/dev/null)" ||
      { echo "vendor: ref '$ref' not found in $local_src" >&2; exit 1; }
    head="$(git -C "$local_src" rev-parse HEAD)" ||
      { echo "vendor: cannot resolve HEAD in $local_src" >&2; exit 1; }
    if [ "$head" != "$requested" ]; then
      echo "vendor: $local_src HEAD $head is not at the requested ref $ref ($requested)" >&2
      exit 1
    fi
    if [ -n "$allow_dirty_var" ] && [ "${!allow_dirty_var:-0}" != "1" ] &&
       [ -n "$(git -C "$local_src" status --porcelain)" ]; then
      echo "vendor: $local_src has uncommitted changes; set $allow_dirty_var=1 to opt in (stamped -dirty)" >&2
      exit 1
    fi
    printf '%s' "$local_src"; return
  fi
  if printf '%s' "$ref" | grep -qE '^[0-9a-f]{40}$'; then
    git init -q "$workdir/$dir" || exit 1
    git -C "$workdir/$dir" remote add origin "$repo" || exit 1
    git -C "$workdir/$dir" fetch -q --depth 1 origin "$ref" || exit 1
    git -C "$workdir/$dir" -c advice.detachedHead=false checkout -q FETCH_HEAD || exit 1
  else
    git clone -q --depth 1 --branch "$ref" "$repo" "$workdir/$dir" || exit 1
  fi
  printf '%s' "$workdir/$dir"
}

# stamp <src_root> <paths...> -> prints "<head-sha> <iso-date> <-dirty?>" for
# the generated-file headers; -dirty marks a local checkout with uncommitted
# changes under the given paths. The stamp is validated: a failed fetch used
# to let rev-parse print the literal string "HEAD" into generated headers.
stamp() {
  local root="$1"; shift
  local commit date
  commit="$(git -C "$root" rev-parse HEAD)" || exit 1
  date="$(git -C "$root" log -1 --format=%cI HEAD)" || exit 1
  printf '%s' "$commit" | grep -qE '^[0-9a-f]{40}$' ||
    { echo "vendor: bad commit stamp '$commit' from $root" >&2; exit 1; }
  [ -n "$date" ] || { echo "vendor: empty commit date from $root" >&2; exit 1; }
  if [ -n "$(git -C "$root" status --porcelain -- "$@")" ]; then
    commit="$commit-dirty"
  fi
  printf '%s %s' "$commit" "$date"
}

# Carve a section between banner anchors: print from the start anchor's line
# to just before the first end-anchor match after it. The start anchor must
# match exactly one line in the file (an ambiguous start silently carves the
# wrong span); the end anchor's first match after the start decides, so
# repeated end banners (e.g. __cplusplus guards) are fine.
carve() {
  S="$2" E="$3" awk '
    $0 ~ ENVIRON["S"] {
      if (seen) { print "carve: start boundary not unique in " FILENAME ": " ENVIRON["S"] > "/dev/stderr"; exit 1 }
      seen = 1; start = NR
    }
    seen && !done && NR > start && $0 ~ ENVIRON["E"] { done = 1 }
    seen && !done { print }
    END {
      if (!seen) { print "carve: start boundary missing in " FILENAME ": " ENVIRON["S"] > "/dev/stderr"; exit 1 }
      if (!done) { print "carve: end boundary missing after start in " FILENAME ": " ENVIRON["E"] > "/dev/stderr"; exit 1 }
    }
  ' "$1"
}

# Drop declarations of functions the region layer does not vendor (the
# transport side: shm_rw.c / spill.c / handle errors), each with its
# preceding comment block. $1: space-separated names. Fails safe: a name
# that disappears upstream simply matches nothing.
filter_decls() {
  awk -v names="$1" '
    BEGIN {
      n = split(names, nm, " ")
      for (i = 1; i <= n; i++) pat = pat (i > 1 ? "|" : "") nm[i]
      re = "(" pat ")\\("
    }
    indecl                { if (/;/) indecl = 0; next }
    incom                 { cbuf = cbuf $0 "\n"; if ($0 ~ /\*\//) incom = 0; next }
    /^[[:space:]]*\/\*/   { cbuf = cbuf $0 "\n"; if ($0 !~ /\*\//) incom = 1; next }
    /^[[:space:]]*$/      { printf "%s", cbuf; cbuf = ""; print; next }
    $0 ~ re               { cbuf = ""; if ($0 !~ /;/ && $0 !~ /^[[:space:]]*#/) indecl = 1; next }
                          { printf "%s", cbuf; cbuf = ""; print }
    END                   { printf "%s", cbuf }
  '
}

# carve_key <file> <key>: print the lines between the key's paired
# /* mori-vendor: carve begin <key> */ ... /* mori-vendor: carve end <key> */
# markers, markers excluded. Both markers must be present and paired
# (fail-safe, same contract as carve()).
carve_key() {
  grep -qF "mori-vendor: carve begin $2 */" "$1" || { echo "carve: begin marker '$2' missing in $1" >&2; exit 1; }
  grep -qF "mori-vendor: carve end $2 */" "$1" || { echo "carve: end marker '$2' missing in $1" >&2; exit 1; }
  awk -v key="$2" '
    function die(msg) { print "carve: " msg " for " key " in " FILENAME > "/dev/stderr"; bad = 1; exit 1 }
    $0 ~ "^[[:space:]]*/\\* mori-vendor: carve begin " key " \\*/[[:space:]]*$" { if (inb || seen) die("misordered begin marker"); inb = 1; next }
    $0 ~ "^[[:space:]]*/\\* mori-vendor: carve end " key " \\*/[[:space:]]*$" { if (!inb) die("end marker without begin"); inb = 0; seen = 1; next }
    inb { print }
    END { if (bad) exit 1; if (!seen) die("unpaired markers") }
  ' "$1"
}

# strip_marked <file>: delete every paired
# /* mori-vendor: strip begin <key> */ ... /* mori-vendor: strip end <key> */
# block, markers included. At least one pair must be present; nesting,
# mismatched keys and unpaired markers fail loudly.
strip_marked() {
  awk '
    function die(msg) { print "strip_marked: " msg " in " FILENAME " line " NR > "/dev/stderr"; bad = 1; exit 1 }
    /^[[:space:]]*\/\* mori-vendor: strip begin [a-z0-9-]+ \*\/[[:space:]]*$/ {
      if (key != "") die("nested begin marker")
      key = $0; gsub(/^[[:space:]]+/, "", key)
      sub(/^\/\* mori-vendor: strip begin /, "", key); sub(/ \*\/[[:space:]]*$/, "", key)
      inb = 1; n++
      next
    }
    /^[[:space:]]*\/\* mori-vendor: strip end [a-z0-9-]+ \*\/[[:space:]]*$/ {
      if (!inb) die("end marker without begin")
      ekey = $0; gsub(/^[[:space:]]+/, "", ekey)
      sub(/^\/\* mori-vendor: strip end /, "", ekey); sub(/ \*\/[[:space:]]*$/, "", ekey)
      if (ekey != key) die("key mismatch: " key " / " ekey)
      inb = 0; key = ""
      next
    }
    !inb { print }
    END {
      if (bad) exit 1
      if (key != "") { print "strip_marked: unclosed marker " key " in " FILENAME > "/dev/stderr"; exit 1 }
      if (n == 0) { print "strip_marked: no markers found in " FILENAME > "/dev/stderr"; exit 1 }
      print "strip_marked: stripped " n " zones from " FILENAME > "/dev/stderr"
    }
  ' "$1" > "$1.carve" || { rm -f "$1.carve"; exit 1; }
  mv "$1.carve" "$1"
}

# apply_map <map.tsv> <file...>: apply one of the substitution maps in place.
apply_map() {
  local map="$1" f
  shift
  for f in "$@"; do
    awk -v mapfile="$SCRIPTDIR/$map" -f "$SCRIPTDIR/substitute.awk" "$f" > "$f.map" || { rm -f "$f.map"; exit 1; }
    mv "$f.map" "$f"
  done
}

# Every generated file carries its own provenance (upstream, ref, commit,
# date) in a header comment, so the VENDOR manifest only needs hashes.
prepend_region_header() {
  {
    printf '/* Generated from libmizu by tools/vendor.sh — do not edit.\n'
    printf '   Upstream: %s\n' "$LIBMIZU_REPO"
    printf '   Ref: %s (commit %s, %s)\n' "$libmizu_ref" "$libmizu_commit" "$libmizu_date"
    printf '   Source: %s */\n\n' "$1"
    cat "$2"
  } > "$2.hdr" && mv "$2.hdr" "$2"
}

prepend_view_header() {
  {
    printf '/* Generated from mizu by tools/vendor.sh — do not edit.\n'
    printf '   Upstream: %s\n' "$MIZU_REPO"
    printf '   Ref: %s (commit %s, %s)\n' "$mizu_ref" "$mizu_commit" "$mizu_date"
    printf '   Source: %s */\n\n' "$1"
    cat "$2"
  } > "$2.hdr" && mv "$2.hdr" "$2"
}

# The manifest is hashes only: provenance rides each file's header.
write_manifest() {
  local f
  for f in $MANIFEST_FILES; do
    [ -f "$DEST/$f" ] || { echo "vendor: cannot write the manifest — $f missing from $DEST" >&2; exit 1; }
  done
  {
    echo "Vendored C layer — generated by tools/vendor.sh; do not edit."
    echo "Provenance (upstream, ref, commit, date) rides each file's header."
    echo "form: upstream comments stripped, newlines preserved"
    echo "Verify with: tools/vendor.sh --check"
    echo
    (cd "$DEST" && sha256 $MANIFEST_FILES)
  } > "$stage/VENDOR"
  mv "$stage/VENDOR" "$DEST/VENDOR"
}

# --- The view layer's upstream is resolved first: the region layer's default
# ref is read from the libmizu copy mizu vendors (src/vendor/libmizu/VENDOR).

if [ "$do_view" -eq 1 ]; then
  mizu_root="$(fetch "$MIZU_REPO" "$mizu_ref" mizu "${MIZU_SRC:-}" MIZU_ALLOW_DIRTY)"
  mizu_stamp="$(stamp "$mizu_root" src)"
  read mizu_commit mizu_date <<< "$mizu_stamp"
  if [ -z "$libmizu_ref" ] && [ "$do_region" -eq 1 ]; then
    derived="$(sed -n 's/^ref: //p' "$mizu_root/src/vendor/libmizu/VENDOR" 2>/dev/null || true)"
    if [ -n "$derived" ]; then
      libmizu_ref="$derived"
      echo "region layer ref $libmizu_ref derived from mizu's vendored libmizu"
    fi
  fi
fi

# --- Region layer (libmizu) ---------------------------------------------------

if [ "$do_region" -eq 1 ]; then
  [ -n "$libmizu_ref" ] || libmizu_ref="$LIBMIZU_PIN"
  libmizu_root="$(fetch "$LIBMIZU_REPO" "$libmizu_ref" libmizu "${LIBMIZU_SRC:-}" LIBMIZU_ALLOW_DIRTY)"
  libmizu_stamp="$(stamp "$libmizu_root" src include)"
  read libmizu_commit libmizu_date <<< "$libmizu_stamp"

  {
    cat <<EOF
/* Generated from libmizu by tools/vendor.sh — do not edit.
   Upstream: $LIBMIZU_REPO
   Ref: $libmizu_ref (commit $libmizu_commit, $libmizu_date)

   The shared-memory region layer of mori, vendored from libmizu: region
   create/map/unlink over POSIX shm / Win32 file mappings, plus the region
   wire-format constants and the layout helpers (geometry, validity, NA
   bitmaps, MORL directory entries) the vendored view layer resolves onto.
   This header and shm.c are host-language independent. */

#ifndef MORI_REGION_H
#define MORI_REGION_H

#include <stddef.h>
#include <stdint.h>
#include <stdatomic.h>
#include <string.h>

/* mode_t: mori_shm_os_open (the internal.h carve's POSIX-only decl; the
   include lives above the carve boundary upstream). */
#ifndef _WIN32
#  include <sys/types.h>
#endif

/* MADV_POPULATE_WRITE / MADV_COLLAPSE: fixed kernel ABI, but the names
   postdate some shipping libc headers (glibc 2.35 and 2.37; a
   manylinux_2_28 build host has neither). Upstream fallback-defines them
   in the internal header, above the carve boundary, after <sys/mman.h>;
   re-established here so every TU compiles the same paths. Support is a
   kernel property, probed at run time — an older kernel EINVALs into the
   create's fallbacks. */
#if defined(__linux__)
#  include <sys/mman.h>
#  ifndef MADV_POPULATE_WRITE
#    define MADV_POPULATE_WRITE 23   /* kernel >= 5.14 */
#  endif
#  ifndef MADV_COLLAPSE
#    define MADV_COLLAPSE 25         /* kernel >= 6.1 */
#  endif
#endif

/* Vendored static build: no export decoration. */
#define MORI_API

/* Some carved static inlines go unused in some TUs; keep them quiet.
   (Upstream defines this annotation above the carve boundary.) */
#if defined(__GNUC__) || defined(__clang__)
#  define MORI_MAYBE_UNUSED __attribute__((unused))
#else
#  define MORI_MAYBE_UNUSED
#endif

/* Cold annotation for shm.c's failure paths (mori_err_describe and the
   error recorders it no longer vendors). Upstream defines this in the
   internal header, above the carve boundary. */
#if defined(_MSC_VER)
#  define MORI_COLD
#else
#  define MORI_COLD __attribute__((cold))
#endif

/* Static-assert spelling and the [24-31] embedder-band offsets: upstream
   defines both above the carve boundary (the band is its zc refcount
   protocol; mori only reserves it, writing zero). Re-established here so
   the carved layout asserts keep the two packages' header word maps
   pinned to the same geometry. */
#ifdef __cplusplus
#  define MORI_STATIC_ASSERT static_assert
#else
#  define MORI_STATIC_ASSERT _Static_assert
#endif
/* The mapping count in mori_shm: upstream defines the spelling above the
   carve boundary. */
#define MORI_ATOMIC(T) _Atomic T
#define MORI_ZC_REFCOUNT_OFF ((size_t) 24)
#define MORI_ZC_FLAGS_OFF    ((size_t) 28)

/* Debug assertion (upstream defines it in the internal header, above the
   carve boundary; live under MIZU_DEBUG only). mori builds are always
   release — the carved call sites compile out. */
#define MORI_ASSERT(cond) ((void) 0)

typedef struct mori_shm_s mori_shm;

EOF
    # The TLS error accessors go with err_tls.c (not vendored — see the
    # internal.h carve note below).
    carve "$libmizu_root/include/mizu.h" '^// Status and errors' '^// Opaque handles' |
      filter_decls "mizu_last_error_category mizu_last_error_message"
    echo
    # The wire type tags and NA sentinels precede the layout constants whose
    # static assertions reference them. The mizu_type_elt_size declaration is
    # dropped: the vendored static build carves api.c's inline below instead.
    carve "$libmizu_root/include/mizu.h" '^/\*\* Wire type tags' '^/\*\* Zero-copy view protocol' |
      filter_decls "mizu_type_elt_size"
    echo
    carve "$libmizu_root/include/mizu.h" '^// Wire format: MIZH' '^// Wire format: pool region'
    echo
    # MORI_EXT_INLINE must precede the binding-tier constants' inline users.
    carve "$libmizu_root/include/mizu_ext.h" '^/\*\* Some static inlines below' '^/\*\* The dual-form inlines touch atomics'
    echo
    carve "$libmizu_root/include/mizu_ext.h" '^// Binding-tier constants' '^// Handle views'
    echo
    carve "$libmizu_root/include/mizu_ext.h" '^// The region handle struct' '^// Dense tensors'
    echo
    carve "$libmizu_root/include/mizu_ext.h" '^// Utilities' '^#ifdef __cplusplus' |
      filter_decls "mizu_now mizu_self_pid mizu_rng_jump mizu_tune"
    echo
    # The layout helpers the view layer delegates to (mizu's view.h sees the
    # whole ext tier through internal.h; mori carves just these). Emission
    # order is C declaration order: each helper precedes its callers.
    carve "$libmizu_root/include/mizu_ext.h" '^// Wire-format helpers' '^/\*\* The tensor home a REF slot'
    echo
    carve "$libmizu_root/include/mizu_ext.h" '^/\*\* The MIZS string block.s four section offsets' '^/\*\* One MIZL directory entry'
    echo
    carve "$libmizu_root/include/mizu_ext.h" '^/\*\* One MIZL directory entry plus its validity-table pair' '^/\*\* The string block.s section offsets for n strings' |
      filter_decls "mizu_mizl_tensor"
    echo
    carve "$libmizu_root/include/mizu_ext.h" '^/\*\* The string block.s section offsets for n strings' '^/\*\* The \[32-35\] format flags word'
    echo
    # The element-size switch: libmizu exports it from api.c (MIZU_API); the
    # vendored static build wants the inline, so the definition is carved
    # with the MORI_EXT_INLINE prefix (the mizu.h declaration is filtered
    # out above — a static definition may not follow the extern one).
    printf 'MORI_EXT_INLINE '
    carve_key "$libmizu_root/src/api.c" elt-size
    echo
    # The MIZL directory-entry reader chain the view layer's path walk
    # resolves onto: the flags/validity/tag helpers, the per-entry checks,
    # and the bounds-checked accessor (the entry struct is emitted above).
    carve "$libmizu_root/include/mizu_ext.h" '^/\*\* The \[32-35\] format flags word' '^/\*\* The three-state validity pair'
    echo
    carve "$libmizu_root/include/mizu_ext.h" '^/\*\* The three-state validity pair' '^/\*\* A directory entry.s sexptype'
    echo
    carve "$libmizu_root/include/mizu_ext.h" '^/\*\* A directory entry.s sexptype' '^/\*\* One per-element NA test'
    echo
    carve "$libmizu_root/include/mizu_ext.h" '^/\*\* One per-element NA test' '^/\*\* Write the wire type.s missing sentinel'
    echo
    carve_key "$libmizu_root/include/mizu_ext.h" mizh-validity-set-impl
    echo
    carve "$libmizu_root/include/mizu_ext.h" '^/\*\* Stamp the validity pair' '^/\*\* Validate the MIZS header'
    echo
    carve "$libmizu_root/include/mizu_ext.h" '^/\*\* One MIZL directory entry.s checks' '^/\*\* The bodies behind the larger dual-form'
    echo
    carve_key "$libmizu_root/include/mizu_ext.h" mizl-elem-impl
    echo
    carve_key "$libmizu_root/include/mizu_ext.h" mizl-table-impl
    echo
    carve_key "$libmizu_root/include/mizu_ext.h" na-build-impl
    echo
    carve "$libmizu_root/include/mizu_ext.h" '^/\*\* The sentinels-to-bitmap scan' '^/\*\* The bitmap-to-sentinels copy'
    echo
    carve_key "$libmizu_root/include/mizu_ext.h" mizl-table
    echo
    carve "$libmizu_root/include/mizu_ext.h" '^/\*\* One bounds-checked MIZL directory entry' '^/\*\* The sentinels-to-bitmap scan'
    echo
    # Ends at the error-recorder block: the TLS error slot is embedder
    # surface mori never reads (region failures are reported via
    # mori_err_describe), so err_tls.c's declarations are excluded and
    # err_tls.c itself is not vendored. MIZU_COLD, used by shm.c's cold
    # paths, is re-established in the preamble above.
    carve_key "$libmizu_root/src/internal.h" region-internals |
      filter_decls "mizu_region_unlink mizu_shm_open_rw_stack mizu_shm_open_rw_heap mizu_shm_create_populate mizu_shm_open_ro_heap MIZU_ALIGN64"
    echo
    # Only the reaper: the public handle verbs (create/open/close/
    # addr/size/name, open_rw/open_view*) go unused — the view layer
    # drives the stack/heap ext tier and reads the struct fields
    # directly. Their shm.c definitions are stripped below.
    carve "$libmizu_root/include/mizu.h" '^/\*\* Reap /mizu_ orphans' '^/\*\* The consumer side of the zc'
    echo
    echo "#endif /* MORI_REGION_H */"
  } > "$stage/mori_region.h"

  # Strip the wire-name validator (mori_parse_id gates every consumer open)
  # and the public handle API (its mori-vendor strip pair to EOF): unused by
  # the view layer, and its TLS error record was the sole caller of
  # err_tls.c's recorder — with both gone the read accessors have no readers.
  cp "$libmizu_root/src/shm.c" "$stage/shm.c"
  strip_marked "$stage/shm.c"

  # The literal token map — former sed repair rules (MORI_PYMORI) and ordering
  # constraints are entries the longest-match pass resolves by length.
  apply_map substitutions-region.tsv "$stage/mori_region.h" "$stage/shm.c"

  python3 "$SCRIPTDIR/strip_c_comments.py" "$stage/mori_region.h" "$stage/shm.c"
  prepend_region_header "libmizu region declarations and layout helpers (assembled)." "$stage/mori_region.h"
  prepend_region_header "libmizu src/shm.c — the shared-memory region layer of mori." "$stage/shm.c"

  # The gate: no stray mizu/MIZU remnants may survive substitution.
  # MORI_PYMIZU_* carries the intentional MIZU_ infix (see the map's direct
  # entry).
  if grep -nE 'PYMORI|mizu_|MIZU_|0x4D495A|MIZH|MIZS|MIZL|MIZT|mizt_|mizh_|mizs_|mizl_|mizu\.h|mizu_ext\.h|internal\.h' \
      "$stage/mori_region.h" "$stage/shm.c" | grep -v 'MORI_PYMIZU_'; then
    echo "vendor: FAIL — stray mizu remnants above (region layer)" >&2
    exit 1
  fi

  mv "$stage/mori_region.h" "$stage/shm.c" "$DEST/"

  echo "vendored libmizu @ $libmizu_ref ($libmizu_commit, $libmizu_date) into $DEST"
fi

# --- View layer (mizu) --------------------------------------------------------

if [ "$do_view" -eq 1 ]; then
  cp "$mizu_root/src/view.h" "$stage/mori.h"
  cp "$mizu_root/src/view.c" "$stage/altrep.c"
  cp "$mizu_root/src/serialize.c" "$stage/serialize.c"

  # The literal token map — the only transformation performed. The map
  # rewires the region-layer references onto mori's vendored region layer
  # (mori_region.h, assembled above) and restores the historical mori names
  # the mizu cutover de-stuttered; boundary-flagged entries keep the bare
  # struct names exact so an unenumerated upstream identifier trips the
  # namespace gate below instead of being silently renamed.
  apply_map substitutions-view.tsv "$stage/mori.h" "$stage/altrep.c" "$stage/serialize.c"

  # Strip the embedder-only surface mori never calls (dead code — see the
  # header note): the hook setters (wire/open/attrs triple/attrs parse),
  # the strict integer64 gate (the _any half serves the layouts), the u64
  # landing class (section, class handle, registration), the exported
  # layout wrappers (mori_create drives mori_layout_size_impl /
  # mori_layout_write_plan directly), the attrs interchange parse/match
  # island, mori_release_now, the remote-leaf directory walk,
  # mori_altrep_fini, the leaf and persistence-check hooks. The zones ride
  # mizu's sources as paired mori-vendor strip markers. Kept: the hook typedefs and variables (live code reads
  # them — they are simply never set), MORI_CACHE_MAX, the plan typedefs,
  # and the layout contract comment.
  strip_marked "$stage/altrep.c"
  strip_marked "$stage/mori.h"
  # A mizu ref older than the persistence check has no zones in this file.
  if grep -q 'mori-vendor: strip' "$stage/serialize.c"; then
    strip_marked "$stage/serialize.c"
  fi

  python3 "$SCRIPTDIR/strip_c_comments.py" "$stage/mori.h" "$stage/altrep.c" "$stage/serialize.c"

  # Provenance headers.
  prepend_view_header "the mizu view layer's header." "$stage/mori.h"
  prepend_view_header "mizu src/view.c — the ALTREP view layer of mori." "$stage/altrep.c"
  prepend_view_header "mizu src/serialize.c — the exact-size serialize streams." "$stage/serialize.c"

  # The carve gate: no stripped symbol may remain anywhere in the layer.
  if grep -nE 'mori_u64|mori_attrs_match|mori_aparse|mori_attrs_as_list|mori_attrs_list_has|mori_attrs_add_int64_class|mori_attrs_resolve_form|mori_attrs_parse_hook|mori_attrs_parse_fn|mori_set_wire_hooks|mori_set_open_hook|mori_set_attrs_hooks|mori_morl_remote_walk|mori_remote_fn|mori_release_now|mori_altrep_fini|mori_layout_size_sums|mori_layout_size_plan|mori_layout_size\(|mori_layout_write\(|mori_is_int64\(|mori_leaf|mori_set_leaf_hooks|mori_persist_|mori_set_persist_check' \
      "$stage/mori.h" "$stage/altrep.c" "$stage/serialize.c"; then
    echo "vendor: FAIL — embedder-surface remnants above (view layer)" >&2
    exit 1
  fi

  # The gate: no mizu-namespace reference may remain (a missed identifier
  # fails loud at link time; a missed string forks the namespace silently).
  if grep -nE 'mizu_view_|MIZU_|mizu_shm|mizu_mizs|mizu_mizh|mizu_mizl|mizu_ext_|mizu_na_build|mizu_type_e|mizu_ext\.h|libmizu|view\.h|MIZH|MIZS|MIZL|mizh_|mizs_|mizl_|"mizu_list"|"mizu_real"|"mizu_integer"|"mizu_logical"|"mizu_raw"|"mizu_complex"|"mizu_string"|"mizu: |, "mizu", dll\)' \
      "$stage/mori.h" "$stage/altrep.c" "$stage/serialize.c"; then
    echo "vendor: FAIL — mizu-namespace remnants above (view layer)" >&2
    exit 1
  fi

  mv "$stage/mori.h" "$stage/altrep.c" "$stage/serialize.c" "$DEST/"

  echo "vendored mizu @ $mizu_ref ($mizu_commit, $mizu_date) into $DEST"
fi

write_manifest
