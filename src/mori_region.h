/* Generated from libmizu by tools/vendor.sh — do not edit.
   Upstream: https://github.com/shikokuchuo/libmizu
   Ref: 1a2a9be7ee7146882c96ab146aba4c10b05d4fc7 (commit 1a2a9be7ee7146882c96ab146aba4c10b05d4fc7, 2026-12-31T13:51:18Z)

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

/* mode_t: mori_shm_os_open (the the internal header carve's POSIX-only decl; the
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
   carve boundary; live under MORI_DEBUG only). mori builds are always
   release — the carved call sites compile out. */
#define MORI_ASSERT(cond) ((void) 0)

typedef struct mori_shm_s mori_shm;

// Status and errors ------------------------------------------------------------

/** The verb result. MORI_FULL: ring/slot capacity exhausted (try-send).
   MORI_TIMEOUT: deadline passed. MORI_CLOSED: orderly close. MORI_PEER_GONE:
   the peer's liveness lock is released (the death verdict; listeners are wake
   triggers only). MORI_ERR: a real error, with a category and a message. */
typedef enum mori_status_e {
  MORI_OK = 0,
  MORI_FULL,
  MORI_TIMEOUT,
  MORI_CLOSED,
  MORI_PEER_GONE,
  MORI_ERR
} mori_status;

/** Portable failure categories for MORI_ERR (the platform layer classifies
   errno / GetLastError). */
typedef enum mori_errcat_e {
  MORI_ERRCAT_NONE = 0,
  MORI_ERRCAT_NOSPACE,      /**< ENOSPC / ERROR_DISK_FULL */
  MORI_ERRCAT_NOMEMORY,     /**< ENOMEM / commit limit exceeded */
  MORI_ERRCAT_EXISTS,       /**< region name already in use (orphan) */
  MORI_ERRCAT_EXHAUSTED,    /**< pool result slots exhausted (submit) */
  MORI_ERRCAT_STOPPED,      /**< pool stopped, or its owner died (submit) */
  MORI_ERRCAT_STAGE,        /**< the binding's stage_fn returned nonzero */
  MORI_ERRCAT_INTERRUPTED,  /**< the binding's check hook returned nonzero */
  MORI_ERRCAT_OTHER,
  MORI_ERRCAT_NOT_PORTABLE  /**< no portable language-value representation */
} mori_errcat;



/** Wire type tags, fixed by the wire format (RAWVEC aux, MIZU* layout headers).
   Bindings map their own element types onto these. The numbers are
   libmizu-owned and frozen from the first release: they descend from R's
   SEXPTYPE space by history, not by dependency, and a future SEXPTYPE joins the
   wire only by an explicit allocation here, as INT64 = 32 already did. */
typedef enum mori_type_e {
  MORI_TYPE_LGL = 10,         /**< int32 logical; INT_MIN is the missing sentinel */
  MORI_TYPE_INT = 13,         /**< int32; INT_MIN is the missing sentinel */
  MORI_TYPE_REAL = 14,        /**< float64; a specific NaN payload is the sentinel */
  MORI_TYPE_CPLX = 15,        /**< interleaved float64 re/im */
  MORI_TYPE_STR = 16,         /**< string vector (MORS layout) */
  MORI_TYPE_VEC = 19,         /**< list tree (MORL layout) */
  MORI_TYPE_RAW = 24,         /**< bytes */
  MORI_TYPE_INT64 = 32,       /**< int64; INT64_MIN is the missing sentinel */
  MORI_TYPE_TENSOR = 34       /**< dense tensor (MORT layout); 33 is the MORL
                                   directory's remote leaf, never a wire type */
} mori_type;

MORI_STATIC_ASSERT(MORI_TYPE_STR == 16 && MORI_TYPE_VEC == 19 &&
                   MORI_TYPE_RAW == 24 && MORI_TYPE_INT64 == 32 &&
                   MORI_TYPE_TENSOR == 34,
                   "wire type tags keep their allocated values");

/** The missing-value sentinels of the atomic wire types (the R ABI fixes
   the bit patterns; a binding of any language writes them without R
   headers). Little-endian throughout, as the whole wire format is. */
#define MORI_NA_INT32      INT32_MIN             /**< NA_integer_ / NA logical */
#define MORI_NA_INT64      INT64_MIN             /**< NA_integer64_ sentinel */
#define MORI_NA_REAL_R_BITS 0x7FF00000000007A2ULL /**< R's verbatim NA_real_ */
#define MORI_NA_REAL_BITS  0x7FF80000000007A2ULL /**< the quiet-bit-set twin */

MORI_STATIC_ASSERT(MORI_NA_INT32 == INT32_MIN && MORI_NA_INT64 == INT64_MIN &&
                   MORI_NA_REAL_R_BITS == 0x7FF00000000007A2ULL &&
                   MORI_NA_REAL_BITS == 0x7FF80000000007A2ULL,
                   "missing-value sentinels keep their wire bit patterns");
MORI_STATIC_ASSERT(MORI_NA_REAL_BITS ==
                     (MORI_NA_REAL_R_BITS ^ (UINT64_C(1) << 51)),
                   "the NA_real_ twins differ only in the quiet bit");
MORI_STATIC_ASSERT(
  ((MORI_NA_REAL_R_BITS >> 52) & 0x7FF) == 0x7FF &&
    (uint32_t) MORI_NA_REAL_R_BITS == 0x7A2u &&
  ((MORI_NA_REAL_BITS >> 52) & 0x7FF) == 0x7FF &&
    (uint32_t) MORI_NA_REAL_BITS == 0x7A2u &&
  ((UINT64_C(0x7FF8000000000001) >> 52) & 0x7FF) == 0x7FF &&
    (uint32_t) UINT64_C(0x7FF8000000000001) != 0x7A2u,
  "the independent NA predicate accepts both twins and rejects another NaN");



// Wire format: MORH / MORS / MORL / MORT region layouts ---------------------------

/** Region magics (first 4 bytes): atomic vector, string vector, list tree,
   dense tensor. Every layout opens with a 64-byte header and the zc protocol
   owns [24-31]. MORH / MORS / MORL share the format flags, validity words and
   root MORL table locator below; MORT assigns its own header fields after the
   zc word.

   Header bytes [32-35] are the format flags word. Bit 0 is the S4 object bit,
   which the layouts otherwise cannot carry. Bit 1 marks a shared-reference
   table on an outermost MORL root; MORH, MORS and nested MORL reject it.
   Every other bit is reserved zero. This is a format word, not a negotiation
   word: a reader rejects a set bit it does not know as a corrupt or newer
   region (the identity word's reserved bits are the opposite: ignored). */
#define MORI_HDR_FLAGS_OFF      ((size_t) 32)
#define MORI_HDR_FLAG_S4        1u
#define MORI_HDR_FLAG_MORL_TABLE 2u
#define MORI_HDR_FLAGS_ALL \
  (MORI_HDR_FLAG_S4 | MORI_HDR_FLAG_MORL_TABLE)

/** Header bytes [40-47] and [48-55] are the optional validity-bitmap section of
   every MORH and MORL header (nested MORL included; MORS carries its bitmap in
   the string block instead): an i64 offset and an i64 null count, three states.
   {0, 0}: absent (a pre-section region, the core's flat reserve, or a
   same-language write), the reader's lazy fallback. {0, -1}: known-NA-free (no
   section materialized). Else the offset of a 64-byte-aligned section: for MORH
   a ceil(n / 8)-byte LSB-first bitmap (1 = present, the MORS string block's
   convention); for MORL a table of n {i64 offset, i64 null count} leaf entries,
   one per directory entry; a VECSXP or STRSXP entry's pair is {0, 0} (the
   nested header / the string block carries its own), and [48-55] is the total
   null count across that header's remaining leaves. Reserved-zero means absent,
   so a pre-dating reader never looks; the section needs no capability bit. When
   the pair is not {0, 0} the section is the authoritative null record: the
   in-band sentinels are the null-slot fill, and a writer emitting a section
   writes the wire type's sentinel at every clear bit (DESIGN.md's
   validity-as-data rules are normative). */
#define MORI_HDR_VALID_OFF   ((size_t) 40)
#define MORI_HDR_VALID_COUNT ((size_t) 48)
#define MORI_VALID_ABSENT    0
#define MORI_VALID_NA_FREE   (-1)

/** Header bytes [56-63] are the outermost MORL root's shared-reference table
   locator. Zero with the table flag clear means absent. A present table has a
   nonzero, 64-byte-aligned record offset at or past the directory end; a
   writer places it after every other layout section. The record is
   { i64 stream_size, byte stream[stream_size] }, with a positive stream size.
   The stream is opaque to the core. MORH, MORS and nested MORL require both
   the flag and locator to be zero. */
#define MORI_MORL_TABLE_OFF         ((size_t) 56)
#define MORI_MORL_TABLE_PREFIX_SIZE ((size_t) 8)

/** MORH (atomic vector): [4-7] i32 wire type, [8-15] i64 element count, [16-23]
   i64 attrs blob size; bare element bytes at 64, the attrs blob trailing. MORS
   (string vector): [4-7] i32 attrs blob size, [8-15] i64 string count, [16-23]
   i64 string-block byte size; the string block at 64, the attrs blob trailing
   it. The string block (also the form of an MORL STRSXP leaf): a ceil(n /
   8)-byte validity bitmap, (n + 1) i64 offsets, n encoding bytes (MORI_CE_*),
   and the packed string bytes, each section 64-byte aligned from the block
   start. The first, second and fourth are Arrow large_utf8's three buffers
   verbatim; the encoding section is R's per-CHARSXP mark. MORL (list tree):
   [4-7] i32 element count n, [8-15] i64 attrs blob offset, [16-23] i64 attrs
   blob size; then n 32-byte directory entries, each { i64 data_offset (64-byte
   aligned), i64 data_size, i32 sexptype, i32 attrs_size, i64 length }. The
   entry's data is the bare element bytes (an atomic leaf), a string block
   (STRSXP), a nested MORL (VECSXP) or a serialized stream (sexptype 0); the
   leaf's attrs blob is the last attrs_size bytes of data_size. Bit 30 of the
   entry's sexptype is the leaf's S4 bit; the remainder is a listed tag: 0
   (serialized), the atomic tags, STR, VEC, 32 (MORI_TYPE_INT64 is legal on
   MORL leaves) and 34 (MORI_TYPE_TENSOR). A tensor leaf's data is one complete
   MORT layout: data_size is its exact total, attrs_size is 0, length is its
   element count, the S4 bit is never set, the validity pair is {0,0}, and the
   layout's own [24-31] bytes are zero (the region's count is the root's).
   Directory tag 33 is a remote leaf: the column lives in another region and
   crosses by reference. data_offset / data_size hold the identifier span (the
   region name, optionally name[i,j,...] with 1-based decimal indices, 1-255
   bytes); length and attrs_size describe the referenced column as resolved, the
   S4 bit is never set, and the validity pair is a {0,0} / {0,-1} claim alone
   (DESIGN.md's remote-leaf rules are normative). */
#define MORI_MORL_S4        0x40000000
#define MORI_MORL_TAG_REMOTE 33
#define MORI_REF_ID_MAX      255

MORI_STATIC_ASSERT(MORI_MORL_TAG_REMOTE == 33 &&
                   MORI_MORL_TAG_REMOTE != MORI_TYPE_LGL &&
                   MORI_MORL_TAG_REMOTE != MORI_TYPE_INT &&
                   MORI_MORL_TAG_REMOTE != MORI_TYPE_REAL &&
                   MORI_MORL_TAG_REMOTE != MORI_TYPE_CPLX &&
                   MORI_MORL_TAG_REMOTE != MORI_TYPE_STR &&
                   MORI_MORL_TAG_REMOTE != MORI_TYPE_VEC &&
                   MORI_MORL_TAG_REMOTE != MORI_TYPE_RAW &&
                   MORI_MORL_TAG_REMOTE != MORI_TYPE_INT64 &&
                   MORI_MORL_TAG_REMOTE != MORI_TYPE_TENSOR,
                   "the remote-leaf tag collides with no mori_type");
MORI_STATIC_ASSERT(MORI_REF_ID_MAX == 255 && MORI_REF_ID_MAX <= UINT8_MAX,
                   "a reference identifier length fits its u8 wire field");

#define MORI_MAGIC_VEC    0x4D4F5248u  /**< "MORH" */
#define MORI_MAGIC_STR    0x4D4F5253u  /**< "MORS" */
#define MORI_MAGIC_LIST   0x4D4F524Cu  /**< "MORL" */
/** MORT (dense CPU tensor): [4] DLPack dtype code u8, [5] dtype bits u8,
   [6-7] lanes u16 (1), [8-11] device type i32 (CPU), [12-15] device id i32 (0),
   [16-19] ndim u32 (at most 64), [20-23] flags u32 (0), [32-39] strided data
   span i64, [40] producer home u8 (0 unspecified, 1 torch, 2 numpy), [41-63]
   reserved zero. Shape and stride i64 arrays follow at 64 and 64 + 8 * ndim;
   data begins at align64(64 + 16 * ndim). Strides are element units and
   nonnegative. The layout stands at a region's base, or as an MORL tensor
   leaf's data (DESIGN.md is normative). */
#define MORI_MAGIC_TENSOR 0x4D4F5254u
#define MORI_HEADER_SIZE  64

MORI_STATIC_ASSERT(MORI_ZC_REFCOUNT_OFF == 24 && MORI_ZC_FLAGS_OFF == 28 &&
                   MORI_HDR_FLAGS_OFF == 32 && MORI_HDR_VALID_OFF == 40 &&
                   MORI_HDR_VALID_COUNT == 48 && MORI_MORL_TABLE_OFF == 56 &&
                   MORI_MORL_TABLE_PREFIX_SIZE == 8 &&
                   MORI_HDR_FLAGS_ALL == 3u && MORI_VALID_ABSENT == 0 &&
                   MORI_VALID_NA_FREE == -1,
                   "the common layout header word map is fixed");
MORI_STATIC_ASSERT(MORI_ZC_REFCOUNT_OFF + 4 == MORI_ZC_FLAGS_OFF &&
                   MORI_ZC_FLAGS_OFF + 4 == MORI_HDR_FLAGS_OFF &&
                   MORI_HDR_FLAGS_OFF + 4 <= MORI_HDR_VALID_OFF &&
                   MORI_HDR_VALID_OFF + 8 == MORI_HDR_VALID_COUNT &&
                   MORI_HDR_VALID_COUNT + 8 == MORI_MORL_TABLE_OFF &&
                   MORI_MORL_TABLE_OFF + MORI_MORL_TABLE_PREFIX_SIZE ==
                     MORI_HEADER_SIZE,
                   "the common header words fit the reserved band");

#define MORI_NAME_MAX 30  /**< fits Windows worst case + NUL; Darwin PSHMNAMLEN */

MORI_STATIC_ASSERT(MORI_NAME_MAX <= UINT8_MAX,
                   "the region name length fits its wire-sized byte field");


/** Some static inlines below go unused in some TUs; the amalgamation
   folds this header into the single mizu.c TU, where they would trip
   -Wunused-function (header inlines are exempt only in a real header). */
#if defined(__GNUC__) || defined(__clang__)
#  define MORI_EXT_INLINE static inline __attribute__((unused))
#else
#  define MORI_EXT_INLINE static inline
#endif


// Binding-tier constants ---------------------------------------------------------

#ifdef _WIN32
#  define MORI_PREFIX_LITERAL "Local\\mori_"
#else
#  define MORI_PREFIX_LITERAL "/mori_"
#endif

#define MORI_REGION_ALIGN64(x) (((x) + 63) & ~(size_t) 63)

MORI_STATIC_ASSERT(MORI_REGION_ALIGN64(1) == 64 && MORI_REGION_ALIGN64(64) == 64 &&
                   MORI_REGION_ALIGN64(65) == 128,
                   "the 64-byte section round-up keeps its boundary geometry");

/** Staging-policy floors for a binding's stage_fn (the core applies them
   in mori_stage_raw): SHM_VEC escalates only past max(inline budget,
   MORI_ZC_FLOOR); the channel's raw floor is higher (the arena copy has
   no region machinery to amortize) and lifts entirely under the churn
   signal. Bindings pick their own. */
#define MORI_ZC_FLOOR     ((size_t) 32768)
#define MORI_ZC_FLOOR_RAW ((size_t) (256 << 10))

MORI_STATIC_ASSERT(MORI_ZC_FLOOR < MORI_ZC_FLOOR_RAW,
                   "the channel raw floor exceeds the general zc floor");

/** The core's consumer SHM_RAW mapping cache size; a binding sizes its
   own view cache to match. */
#define MORI_OPEN_CACHE_MAX  16

MORI_STATIC_ASSERT(MORI_OPEN_CACHE_MAX == 16,
                   "binding view caches share the core cache bound");

/** Minimum pool entry / result-slot size. */
#define MORI_POOL_SLOT_MIN 128u

/** The self-describing stream dispatch byte: payload byte 0 of an INLINE
   frame, where an R native stream carries 'B'/'X'/'A'. The core is
   codec-agnostic; DESIGN.md's codec registry owns every allocation.
   'R' here and MORI_DROP_R share the letter: both denote an R-binding
   payload, in disjoint contexts. */
#define MORI_CODEC_MAGIC 0x52u   /**< 'R' */
#define MORI_PYMIZU_CODEC_MAGIC 0x50u   /**< 'P' */
#define MORI_PYMIZU_BUNDLE_MAGIC 0x51u  /**< 'Q': pymizu self-contained
   protocol-5 pickle bundle (form 0 only) */
#define MORI_PYMIZU_PICKLE_MAGIC 0x80u  /**< pickle PROTO opcode;
   the next byte is the protocol version (>= 2) */
#define MORI_INTEROP_MAGIC 0x49u   /**< 'I': the interchange stream (DESIGN.md's
   Interchange codec section) */
#define MORI_RSER_MAGIC_B 0x42u  /**< R native binary serialization: 'B' */
#define MORI_RSER_MAGIC_X 0x58u  /**< R XDR serialization: 'X' */
#define MORI_RSER_MAGIC_A 0x41u  /**< R ASCII serialization: 'A' */

MORI_STATIC_ASSERT(MORI_CODEC_MAGIC == 0x52u &&
                   MORI_PYMIZU_CODEC_MAGIC == 0x50u &&
                   MORI_PYMIZU_BUNDLE_MAGIC == 0x51u &&
                   MORI_PYMIZU_PICKLE_MAGIC == 0x80u &&
                   MORI_INTEROP_MAGIC == 0x49u &&
                   MORI_RSER_MAGIC_B == 0x42u && MORI_RSER_MAGIC_X == 0x58u &&
                   MORI_RSER_MAGIC_A == 0x41u,
                   "the first-byte codec registry keeps its allocated magics");

/** Whether a payload's first byte identifies R's native serialization rather
   than one of the registered mizu interchange or compact-codec streams. */
MORI_EXT_INLINE int mori_stream_is_r_private(uint8_t b) {
  return b == MORI_RSER_MAGIC_B || b == MORI_RSER_MAGIC_X ||
         b == MORI_RSER_MAGIC_A;
}

// Language and capability registries ----------------------------------------------

/** The language registry: the identity word's byte 0, the pool's worker
   identity word, and each binding's handle-level peer_lang. Append-only:
   a value, once shipped, is never reassigned (the byte is
   equality-compared, so a reassignment fails behaviorally, as false join
   rejections across mixed builds). 0 is "none" (no peer attached yet, a
   pool no worker has joined) and never a stored binding identity: a
   binding whose identity word has a zero language byte is rejected at
   create, attach and join. */
#define MORI_LANG_NONE   0u
#define MORI_LANG_BYTES  1u   /**< the core's bytes binding and test bindings */
#define MORI_LANG_R      2u
#define MORI_LANG_PYTHON 3u

MORI_STATIC_ASSERT(MORI_LANG_NONE == 0 && MORI_LANG_BYTES == 1 &&
                   MORI_LANG_R == 2 && MORI_LANG_PYTHON == 3,
                   "language identifiers keep their registry values");

/** Reader capabilities: a 32-bit mask, one bit per layout or format
   extension a reader implements beyond the baseline (MORH atomic and
   INT64 views, 'I' format 0x01 as specified in DESIGN.md's Interchange
   codec section). Readers ignore bits they do not know rather than
   rejecting them; absent means unsupported, and a writer stages a layout
   or tag only for a peer that sets its bit. A bit names a byte layout, not a
   feature: an incompatible change to a gated layout, tag or shape
   allocates a new bit and retires the old, which is never reassigned.
   Features that always land together in every binding share a bit. */
#define MORI_CAP_MORS  (1u << 0)   /**< reads MORS string layouts */
#define MORI_CAP_ATTRS (1u << 1)   /**< reads an 'I' attribute blob on a
   layout root or MORL leaf */
#define MORI_CAP_MORL  (1u << 2)   /**< wraps a generic MORL tree as views */
#define MORI_CAP_TASKREF (1u << 3) /**< reads 0x13 ref leaves: task
   arguments by reference (task streams and the map descriptor, which
   shares the value grammar) */
#define MORI_CAP_MORL_REF (1u << 4) /**< reads MORL remote leaves —
   directory tag 33 */
#define MORI_CAP_MORL_TSN (1u << 5) /**< reads MORL INT64 leaves carrying
   a tscale attribute — verbatim nanosecond timestamps and durations */
#define MORI_CAP_MORL_U64V (1u << 6) /**< reads MORL INT64 leaves carrying
   a u64 attribute — verbatim uint64 frame columns */
#define MORI_CAP_LABELED (1u << 7)  /**< reads the labeled attribute
   shapes: a 1-D names vector, a dim + dimnames array (the table class
   included), and the extended frame dict (a class vector ending
   "data.frame" plus extra attributes) */
#define MORI_CAP_ORDERED (1u << 8)  /**< reads ordered factors: the
   factor attr shape whose class is the two-element strv
   c("ordered", "factor") — on the 'I' inline form, the layout attribute
   blob, and an Arrow frame's dictionary column */
#define MORI_CAP_LABELED_STR (1u << 9) /**< reads labeled string attr
   shapes: a strv with names, dim, or dim + dimnames — on the 'I' inline
   form and a layout attribute blob */
#define MORI_CAP_LABELED_FACTOR (1u << 10) /**< reads named factors: the
   factor attr shape with an added names strv of the value's length — on
   the 'I' inline form and a layout attribute blob */
#define MORI_CAP_MORT (1u << 11) /**< reads MORT tensor regions, 0x14
   tensor leaves and MORL tensor leaves (directory tag 34) */

/** The identity word: the language in bits 0-7, the 32-bit capability mask
   in bits 32-63, bits 8-31 reserved: written zero and ignored by readers
   (a negotiation word, so a later field needs no reader taught to skip
   it). The pool word's exact-match join compares the whole word. */
#define MORI_IDENT(lang, caps) \
  ((uint64_t) (uint8_t) (lang) | ((uint64_t) (uint32_t) (caps) << 32))
#define MORI_IDENT_LANG(w) ((uint8_t) (w))
#define MORI_IDENT_CAPS(w) ((uint32_t) ((uint64_t) (w) >> 32))

MORI_STATIC_ASSERT(MORI_CAP_MORS == 1u && MORI_CAP_ATTRS == 2u &&
                   MORI_CAP_MORL == 4u,
                   "the original capability bits keep their wire values");
MORI_STATIC_ASSERT(MORI_IDENT(2, 5) == (UINT64_C(2) | (UINT64_C(5) << 32)) &&
                   MORI_IDENT_LANG(MORI_IDENT(2, 5)) == 2 &&
                   MORI_IDENT_CAPS(MORI_IDENT(2, 5)) == 5,
                   "the identity word packs language low and capabilities high");


// The region handle struct ---------------------------------------------------------

/** The public opaque type in mori_region.h; defined here for bindings (the
   core's control-region mappings embed one in the handle structs).
   Layout-pinned per minor release like the rest of this tier: any field
   addition or reorder forces a binding rebuild. addr/size/name are
   borrowed reads, valid until close. */
struct mori_shm_s {
  void *addr;
  size_t size;
  char name[MORI_NAME_MAX];
  uint8_t name_len;
  unsigned int pid;            /**< creator PID: fork guard (POSIX only) */
  uint8_t collapsed;           /**< Linux: whole 2 MiB extents of addr are
                                    huge (set by a successful MADV_COLLAPSE;
                                    one-way latch — a shared mapping's folios
                                    are never split by mizu) */
  uint8_t view_rw;             /**< view-opened mapping's tail is writable;
                                    sticky across cached region reuse */
  MORI_ATOMIC(uint32_t) refs;  /**< holders of this process's mapping; heap
                                    handles only (mori_shm_retain) */
#ifdef _WIN32
  void *handle;
#endif
};


// Utilities ----------------------------------------------------------------------


/** Category + remediation text for an MORI_ERRCAT (what the handle /
   thread-local error slot records). */
MORI_API void mori_err_describe(mori_errcat, const char **summary,
                              const char **hint);



// Wire-format helpers --------------------------------------------------------------

/** Binding-author names for mori_region.h's layout fields and directory geometry.
   Additive source macros only: they change no wire byte and export no symbol. */
#define MORI_MORH_TYPE_OFF       ((size_t) 4)
#define MORI_MORH_COUNT_OFF      ((size_t) 8)
#define MORI_MORH_ATTRS_OFF      ((size_t) 16)
#define MORI_MORS_ATTRS_OFF      ((size_t) 4)
#define MORI_MORS_COUNT_OFF      ((size_t) 8)
#define MORI_MORS_STR_SIZE_OFF   ((size_t) 16)
#define MORI_MORL_COUNT_OFF      ((size_t) 4)
#define MORI_MORL_ATTRS_OFF      ((size_t) 8)
#define MORI_MORL_ATTRS_SIZE_OFF ((size_t) 16)

#define MORI_MORL_ENTRY_SIZE ((size_t) 32)
#define MORI_MORL_DATA_OFFSET_OFF ((size_t) 0)
#define MORI_MORL_DATA_SIZE_OFF   ((size_t) 8)
#define MORI_MORL_SEXPTYPE_OFF    ((size_t) 16)
#define MORI_MORL_ENTRY_ATTRS_SIZE_OFF ((size_t) 20)
#define MORI_MORL_LENGTH_OFF      ((size_t) 24)
#define MORI_MORL_ENTRY_OFF(i) \
  (MORI_HEADER_SIZE + MORI_MORL_ENTRY_SIZE * (size_t) (i))

#define MORI_MORS_OFFSETS_OFF(n) \
  ((int64_t) MORI_REGION_ALIGN64(((uint64_t) (n) + 7) / 8))
#define MORI_MORS_ENCODING_OFF(n) \
  (MORI_MORS_OFFSETS_OFF(n) + \
   (int64_t) MORI_REGION_ALIGN64(8 * ((uint64_t) (n) + 1)))
#define MORI_MORS_DATA_OFF(n) \
  (MORI_MORS_ENCODING_OFF(n) + (int64_t) MORI_REGION_ALIGN64((uint64_t) (n)))

MORI_STATIC_ASSERT(MORI_MORH_TYPE_OFF == 4 && MORI_MORH_COUNT_OFF == 8 &&
                   MORI_MORH_ATTRS_OFF == 16,
                   "MORH header fields keep their wire offsets");
MORI_STATIC_ASSERT(MORI_MORS_ATTRS_OFF == 4 && MORI_MORS_COUNT_OFF == 8 &&
                   MORI_MORS_STR_SIZE_OFF == 16,
                   "MORS header fields keep their wire offsets");
MORI_STATIC_ASSERT(MORI_MORL_COUNT_OFF == 4 && MORI_MORL_ATTRS_OFF == 8 &&
                   MORI_MORL_ATTRS_SIZE_OFF == 16,
                   "MORL header fields keep their wire offsets");
MORI_STATIC_ASSERT(MORI_MORL_ENTRY_SIZE == 32 &&
                   MORI_MORL_DATA_OFFSET_OFF == 0 && MORI_MORL_DATA_SIZE_OFF == 8 &&
                   MORI_MORL_SEXPTYPE_OFF == 16 &&
                   MORI_MORL_ENTRY_ATTRS_SIZE_OFF == 20 &&
                   MORI_MORL_LENGTH_OFF == 24 && MORI_MORL_ENTRY_OFF(0) == 64 &&
                   MORI_MORL_ENTRY_OFF(1) == 96,
                   "MORL directory entries keep their wire geometry");
MORI_STATIC_ASSERT(MORI_MORS_OFFSETS_OFF(0) == 0 &&
                   MORI_MORS_ENCODING_OFF(0) == 64 && MORI_MORS_DATA_OFF(0) == 64 &&
                   MORI_MORS_OFFSETS_OFF(1) == 64 &&
                   MORI_MORS_ENCODING_OFF(1) == 128 && MORI_MORS_DATA_OFF(1) == 192 &&
                   MORI_MORS_OFFSETS_OFF(2) == 64 &&
                   MORI_MORS_ENCODING_OFF(2) == 128 && MORI_MORS_DATA_OFF(2) == 192,
                   "MORS sections keep their 64-byte geometry");

#define MORI_AUX_HI_SHIFT 8
#define MORI_AUX_TYPE_MASK ((UINT64_C(1) << MORI_AUX_HI_SHIFT) - 1)
#define MORI_AUX_PACK(type, hi) \
  ((uint64_t) (uint32_t) (type) | ((uint64_t) (hi) << MORI_AUX_HI_SHIFT))

MORI_STATIC_ASSERT(MORI_AUX_HI_SHIFT == 8 && MORI_AUX_TYPE_MASK == UINT64_C(0xFF) &&
                   MORI_TYPE_INT64 < (1 << MORI_AUX_HI_SHIFT) &&
                   MORI_TYPE_TENSOR < (1 << MORI_AUX_HI_SHIFT) &&
                   MORI_AUX_PACK(MORI_TYPE_INT64, 27) ==
                     (UINT64_C(32) | (UINT64_C(27) << 8)),
                   "aux packs a wire type below the high field");


/** The MORS string block's four section offsets from a string count
   (mori_region.h documents the block). data doubles as the size of everything
   before the string bytes. */
typedef struct mori_mors_geom_s {
  int64_t validity;
  int64_t offsets;
  int64_t encoding;
  int64_t data;
} mori_mors_geom;


/** One MORL directory entry plus its validity-table pair (mori_region.h documents
   the 32-byte entry): mori_morl_elem's out-param. sexptype is the wire
   value: MORI_MORL_S4 is the S4 bit, the remainder a listed tag. */
typedef struct mori_morl_entry_s {
  int64_t data_offset;   /**< 64-byte aligned */
  int64_t data_size;
  int32_t sexptype;
  int32_t attrs_size;
  int64_t length;
  int64_t valid[2];      /**< {0, 0} absent, {0, -1} known-NA-free, else
   {bitmap offset, null count} */
} mori_morl_entry;

MORI_STATIC_ASSERT(offsetof(mori_morl_entry, data_offset) ==
                     MORI_MORL_DATA_OFFSET_OFF &&
                   offsetof(mori_morl_entry, data_size) == MORI_MORL_DATA_SIZE_OFF &&
                   offsetof(mori_morl_entry, sexptype) == MORI_MORL_SEXPTYPE_OFF &&
                   offsetof(mori_morl_entry, attrs_size) ==
                     MORI_MORL_ENTRY_ATTRS_SIZE_OFF &&
                   offsetof(mori_morl_entry, length) == MORI_MORL_LENGTH_OFF &&
                   offsetof(mori_morl_entry, valid) == MORI_MORL_ENTRY_SIZE,
                   "mori_morl_entry prefixes the wire directory entry");


MORI_EXT_INLINE mori_mors_geom mori_ext_mors_geometry_impl(int64_t n) {
  mori_mors_geom g;
  g.validity = 0;
  g.offsets  = MORI_MORS_OFFSETS_OFF(n);
  g.encoding = g.offsets + (int64_t) MORI_REGION_ALIGN64(8 * ((uint64_t) n + 1));
  g.data     = g.encoding + (int64_t) MORI_REGION_ALIGN64((uint64_t) n);
  return g;
}


/** The string block's section offsets for n strings (each section 64-byte
   aligned from the block start). Dual form, like the helpers below. */
#ifdef MORI_EXT_NO_INLINES
MORI_API mori_mors_geom mori_mors_geometry(int64_t n);
#else
MORI_EXT_INLINE mori_mors_geom mori_mors_geometry(int64_t n) {
  return mori_ext_mors_geometry_impl(n);
}
#endif


MORI_EXT_INLINE size_t mori_type_elt_size(int type) {
  switch (type) {
  case MORI_TYPE_REAL: return sizeof(double);
  case MORI_TYPE_INT:
  case MORI_TYPE_LGL: return sizeof(int32_t);
  case MORI_TYPE_RAW: return 1;
  case MORI_TYPE_INT64: return sizeof(int64_t);
  case MORI_TYPE_CPLX: return 2 * sizeof(double);
  /* Tensor element width belongs to its dtype, not the layout's wire type. */
  case MORI_TYPE_TENSOR:
  default:           return 0;
  }
}

/** The [32-35] format flags word admits only the assigned S4 and root-table
   bits. MORH and MORS reject the table bit; a MORL reader that wraps a nested
   header rejects it there with mori_ext_table_absent. */
MORI_EXT_INLINE int mori_ext_flags_known(const void *base) {
  uint32_t flags;
  memcpy(&flags, (const unsigned char *) base + MORI_HDR_FLAGS_OFF, 4);
  return (flags & ~MORI_HDR_FLAGS_ALL) == 0;
}

MORI_EXT_INLINE int mori_ext_table_absent(const void *base) {
  uint32_t flags;
  int64_t off;
  memcpy(&flags, (const unsigned char *) base + MORI_HDR_FLAGS_OFF, 4);
  memcpy(&off, (const unsigned char *) base + MORI_MORL_TABLE_OFF, 8);
  return (flags & MORI_HDR_FLAG_MORL_TABLE) == 0 && off == 0;
}

/** The three validity-pair states: a bitmap section, a lazy sentinel scan,
   or a known-NA-free claim. */
typedef enum mori_validity_e {
  MORI_VALIDITY_BITMAP = 0,
  MORI_VALIDITY_LAZY = 1,
  MORI_VALIDITY_NA_FREE = 2
} mori_validity;

MORI_STATIC_ASSERT(MORI_VALIDITY_BITMAP == 0 && MORI_VALIDITY_LAZY == 1 &&
                   MORI_VALIDITY_NA_FREE == 2,
                   "validity classifier states keep their source values");

/** Classify an MORH header or MORL leaf-table validity pair. Dual form (see
   the banner): a nonzero first word names a bitmap section, {0, 0} takes the
   lazy sentinel scan, and {0, -1} is known-NA-free. */
MORI_EXT_INLINE mori_validity mori_ext_valid_kind_impl(
    const int64_t valid[2]) {
  if (valid[0] != MORI_VALID_ABSENT) return MORI_VALIDITY_BITMAP;
  return valid[1] == MORI_VALID_NA_FREE ? MORI_VALIDITY_NA_FREE
                                         : MORI_VALIDITY_LAZY;
}
#ifdef MORI_EXT_NO_INLINES
MORI_API mori_validity mori_valid_kind(const int64_t valid[2]);
#else
MORI_EXT_INLINE mori_validity mori_valid_kind(const int64_t valid[2]) {
  return mori_ext_valid_kind_impl(valid);
}
#endif


/** The three-state validity pair of an MORH header or one MORL leaf-table
   entry: {0, 0} absent, {0, -1} known-NA-free, or a 64-byte-aligned
   offset whose ceil(n / 8)-byte bitmap fits the region, 0 <= count <= n. */
MORI_EXT_INLINE int mori_ext_valid_ok(int64_t off, int64_t count,
                                     uint64_t n, size_t size) {
  if (off == MORI_VALID_ABSENT)
    return count == MORI_VALID_ABSENT || count == MORI_VALID_NA_FREE;
  if (count < 0 || (uint64_t) count > n || (off & 63) != 0) return 0;
  const uint64_t bytes = (n + 7) / 8;
  return (uint64_t) off <= (uint64_t) size &&
         bytes <= (uint64_t) size - (uint64_t) off;
}

/** The atomic subset of listed tags, shared by directory validation and
   NA-free remote claims so their type domains cannot drift apart. */
MORI_EXT_INLINE int mori_ext_atomic_tag_ok(int32_t tag) {
  switch (tag) {
  case MORI_TYPE_LGL:
  case MORI_TYPE_INT:
  case MORI_TYPE_REAL:
  case MORI_TYPE_CPLX:
  case MORI_TYPE_RAW:
  case MORI_TYPE_INT64:
    return 1;
  default:
    return 0;
  }
}


/** A directory entry's sexptype: MORI_MORL_S4 masked off, the remainder a
   listed tag: 0 (a serialized leaf), the atomic tags, STR, VEC, INT64,
   the remote leaf (33) and the tensor leaf (34). Anything else unlisted
   rejects. */
MORI_EXT_INLINE int mori_ext_morl_tag_ok(int32_t sexptype) {
  const int32_t tag = sexptype & ~(int32_t) MORI_MORL_S4;
  switch (tag) {
  case 0:
  case MORI_TYPE_STR:
  case MORI_TYPE_VEC:
  case MORI_MORL_TAG_REMOTE:
  case MORI_TYPE_TENSOR:
    return 1;
  default:
    return mori_ext_atomic_tag_ok(tag);
  }
}


/** One per-element NA test per NA-capable wire type (anything else is
   never null): INT32_MIN for LGL and INT, INT64_MIN, and the NA_real_
   payload discriminated from other NaNs: any NaN whose low word is
   1954 (0x7A2), R's own ISNA test, so a writer's quiet-bit-clear
   NA_real_ (R's verbatim form) and the wire's quiet-bit-set twin both
   read as NA while a genuine NaN stays a value. The CPLX pair either
   part. */
MORI_EXT_INLINE int mori_ext_na_real_bits(uint64_t bits) {
  return (bits & UINT64_C(0x7FF00000FFFFFFFF)) ==
         UINT64_C(0x7FF00000000007A2);
}
MORI_EXT_INLINE int mori_ext_na_at(int type, const void *src, uint64_t i) {
  const unsigned char *p = (const unsigned char *) src;
  uint64_t bits, re, im;
  int32_t v32;
  int64_t v64;
  switch (type) {
  case MORI_TYPE_LGL:
  case MORI_TYPE_INT:
    memcpy(&v32, p + 4 * i, 4);
    return v32 == MORI_NA_INT32;
  case MORI_TYPE_REAL:
    memcpy(&bits, p + 8 * i, 8);
    return mori_ext_na_real_bits(bits);
  case MORI_TYPE_CPLX:
    memcpy(&re, p + 16 * i, 8);
    memcpy(&im, p + 16 * i + 8, 8);
    return mori_ext_na_real_bits(re) || mori_ext_na_real_bits(im);
  case MORI_TYPE_INT64:
    memcpy(&v64, p + 8 * i, 8);
    return v64 == MORI_NA_INT64;
  default:
    return 0;
  }
}


MORI_EXT_INLINE void mori_ext_morh_validity_set_impl(void *base, int64_t off,
                                                    int64_t count) {
  memcpy((unsigned char *) base + MORI_HDR_VALID_OFF, &off, 8);
  memcpy((unsigned char *) base + MORI_HDR_VALID_COUNT, &count, 8);
}

/** Stamp the validity pair of an MORH or MORL header (the one write site):
   {0, 0} absent, {0, -1} known-NA-free, or the section offset and null
   count. */
MORI_EXT_INLINE void mori_morh_validity_set(void *base, int64_t off,
                                          int64_t count) {
  mori_ext_morh_validity_set_impl(base, off, count);
}

/** One MORL directory entry's checks, shared by mori_morl_check's pass and
   mori_morl_elem: alignment and extent, the attrs tail, the listed tag,
   and the length against the leaf kind: the string block's fixed
   sections for STR, the element extent for an atomic leaf. A remote leaf
   (tag 33) skips the attrs-tail and body checks: the span is the
   identifier (1–255 bytes), and length / attrs_size describe the
   referenced column as resolved; the S4 bit rejects. A tensor leaf (tag
   34) checks the entry's shape alone (no S4 bit, no attrs tail, a span
   that holds a layout header); mori_morl_tensor validates the layout.
   Fills *e except the valid pair. */
MORI_EXT_INLINE int mori_ext_morl_ent(const void *base, size_t size,
                                     int64_t i, mori_morl_entry *e) {
  const unsigned char *dir = (const unsigned char *) base + MORI_MORL_ENTRY_OFF(i);
  memcpy(e, dir, MORI_MORL_ENTRY_SIZE);
  if (e->data_offset < 0 || (e->data_offset & 63) != 0 ||
      e->data_size < 0 ||
      (uint64_t) e->data_offset > (uint64_t) size ||
      (uint64_t) e->data_size >
        (uint64_t) size - (uint64_t) e->data_offset ||
      e->attrs_size < 0)
    return -1;
  if (!mori_ext_morl_tag_ok(e->sexptype)) return -1;
  const int32_t tag = e->sexptype & ~(int32_t) MORI_MORL_S4;
  if (tag == MORI_MORL_TAG_REMOTE) {  /* the span is the identifier */
    if ((e->sexptype & (int32_t) MORI_MORL_S4) != 0 || e->length < 0 ||
        e->data_size < 1 || e->data_size > MORI_REF_ID_MAX)
      return -1;
    return 0;
  }
  if (tag == MORI_TYPE_TENSOR) {
    if ((e->sexptype & (int32_t) MORI_MORL_S4) != 0 || e->attrs_size != 0 ||
        e->length < 0 || e->data_size < MORI_HEADER_SIZE)
      return -1;
    return 0;
  }
  if ((int64_t) e->attrs_size > e->data_size) return -1;
  const int64_t body = e->data_size - (int64_t) e->attrs_size;
  const size_t elt = mori_type_elt_size(tag);
  if (elt != 0) {
    if (e->length < 0 || e->length > body / (int64_t) elt) return -1;
  } else if (tag == MORI_TYPE_STR) {
    if (e->length < 0 || e->length > ((int64_t) 1 << 50) ||
        MORI_MORS_DATA_OFF(e->length) > body)
      return -1;
  } else if (tag == MORI_TYPE_VEC) {
    if (e->length < 0) return -1;
  }
  return 0;
}


MORI_EXT_INLINE int mori_ext_morl_elem_impl(const void *base, size_t size,
                                           int64_t i,
                                           mori_morl_entry *elem) {
  if (size < MORI_HEADER_SIZE) return -1;
  uint32_t magic;
  int32_t n32;
  int64_t voff, vcount;
  memcpy(&magic, base, 4);
  if (magic != MORI_MAGIC_LIST) return -1;
  memcpy(&n32, (const unsigned char *) base + MORI_MORL_COUNT_OFF, 4);
  if (n32 < 0 || i < 0 || i >= (int64_t) n32 ||
      (uint64_t) (uint32_t) n32 >
        ((uint64_t) size - (uint64_t) MORI_HEADER_SIZE) / MORI_MORL_ENTRY_SIZE)
    return -1;
  if (!mori_ext_flags_known(base)) return -1;
  if (mori_ext_morl_ent(base, size, i, elem) != 0) return -1;
  memcpy(&voff, (const unsigned char *) base + MORI_HDR_VALID_OFF, 8);
  memcpy(&vcount, (const unsigned char *) base + MORI_HDR_VALID_COUNT, 8);
  if (voff == MORI_VALID_ABSENT) {
    if (vcount != MORI_VALID_ABSENT && vcount != MORI_VALID_NA_FREE) return -1;
    elem->valid[0] = MORI_VALID_ABSENT;
    elem->valid[1] = vcount;
    return 0;
  }
  if ((voff & 63) != 0) return -1;
  const uint64_t bytes = (uint64_t) (uint32_t) n32 * 16;
  if ((uint64_t) voff > (uint64_t) size ||
      bytes > (uint64_t) size - (uint64_t) voff)
    return -1;
  const unsigned char *tab = (const unsigned char *) base + voff;
  int64_t loff, lcount;
  memcpy(&loff, tab + 16 * (size_t) i, 8);
  memcpy(&lcount, tab + 16 * (size_t) i + 8, 8);
  /* a remote leaf (tag 33) carries a {0,0} / {0,-1} claim alone: a
     bitmap offset is region-local and cannot describe a remote column.
     STR / VEC / serialized leaves carry no table bitmap either: the
     string block, the nested header, and the blob each speak for
     themselves, and the writers stamp those rows {0,0} */
  const int32_t ltag = elem->sexptype & ~(int32_t) MORI_MORL_S4;
  if ((ltag == MORI_MORL_TAG_REMOTE || !mori_ext_atomic_tag_ok(ltag)) &&
      loff != MORI_VALID_ABSENT)
    return -1;
  if (!mori_ext_valid_ok(loff, lcount, (uint64_t) elem->length, size))
    return -1;
  elem->valid[0] = loff;
  elem->valid[1] = lcount;
  return 0;
}

MORI_EXT_INLINE int mori_ext_morl_table_impl(const void *base, size_t size,
                                            int64_t table[2]) {
  if (size < MORI_HEADER_SIZE) return -1;
  uint32_t magic, flags;
  int32_t n32;
  int64_t off;
  memcpy(&magic, base, 4);
  memcpy(&n32, (const unsigned char *) base + MORI_MORL_COUNT_OFF, 4);
  memcpy(&flags, (const unsigned char *) base + MORI_HDR_FLAGS_OFF, 4);
  memcpy(&off, (const unsigned char *) base + MORI_MORL_TABLE_OFF, 8);
  if (magic != MORI_MAGIC_LIST || n32 < 0 || !mori_ext_flags_known(base) ||
      ((flags & MORI_HDR_FLAG_MORL_TABLE) != 0) != (off != 0))
    return -1;
  int64_t stream = 0;
  if (off != 0) {
    if (off < 0 || (off & 63) != 0 ||
        (uint64_t) off < MORI_MORL_ENTRY_OFF((uint32_t) n32) ||
        (uint64_t) off > (uint64_t) size ||
        (uint64_t) size - (uint64_t) off < MORI_MORL_TABLE_PREFIX_SIZE)
      return -1;
    memcpy(&stream, (const unsigned char *) base + off, 8);
    if (stream <= 0 ||
        off > INT64_MAX - (int64_t) MORI_MORL_TABLE_PREFIX_SIZE ||
        stream > INT64_MAX - off - (int64_t) MORI_MORL_TABLE_PREFIX_SIZE ||
        (uint64_t) stream >
          (uint64_t) size - (uint64_t) off - MORI_MORL_TABLE_PREFIX_SIZE)
      return -1;
  }
  table[0] = off;
  table[1] = stream;
  return 0;
}

MORI_EXT_INLINE uint64_t mori_ext_na_build_impl(int type, uint8_t *bitmap,
                                               const void *src, uint64_t n,
                                               uint64_t bit_off) {
  const unsigned char *p = (const unsigned char *) src;
  uint64_t nulls = 0, i = 0;
  for (; i < n && ((bit_off + i) & 63) != 0; i++) {
    const uint64_t bit = bit_off + i;
    if (mori_ext_na_at(type, src, i)) {
      bitmap[bit >> 3] &= (uint8_t) ~(1u << (bit & 7));
      nulls++;
    } else {
      bitmap[bit >> 3] |= (uint8_t) (1u << (bit & 7));
    }
  }
  /* Only full, aligned destination words take the wide store: the partial
     head and tail must not touch bits or bytes outside the requested range. */
  for (; n - i >= 64; i += 64) {
    uint64_t word = 0;
    switch (type) {
    case MORI_TYPE_LGL:
    case MORI_TYPE_INT:
      for (unsigned j = 0; j < 64; j++) {
        int32_t v;
        memcpy(&v, p + 4 * (i + j), 4);
        word |= (uint64_t) (v != MORI_NA_INT32) << j;
      }
      break;
    case MORI_TYPE_REAL:
      for (unsigned j = 0; j < 64; j++) {
        uint64_t v;
        memcpy(&v, p + 8 * (i + j), 8);
        word |= (uint64_t) !mori_ext_na_real_bits(v) << j;
      }
      break;
    case MORI_TYPE_CPLX:
      for (unsigned j = 0; j < 64; j++) {
        uint64_t v[2];
        memcpy(v, p + 16 * (i + j), 16);
        word |= (uint64_t) !(mori_ext_na_real_bits(v[0]) |
                             mori_ext_na_real_bits(v[1])) << j;
      }
      break;
    case MORI_TYPE_INT64:
      for (unsigned j = 0; j < 64; j++) {
        int64_t v;
        memcpy(&v, p + 8 * (i + j), 8);
        word |= (uint64_t) (v != MORI_NA_INT64) << j;
      }
      break;
    default:
      word = UINT64_MAX;
      break;
    }
    memcpy(bitmap + ((bit_off + i) >> 3), &word, 8);
    nulls += 64 - (unsigned) __builtin_popcountll(word);
  }
  for (; i < n; i++) {
    const uint64_t bit = bit_off + i;
    if (mori_ext_na_at(type, src, i)) {
      bitmap[bit >> 3] &= (uint8_t) ~(1u << (bit & 7));
      nulls++;
    } else {
      bitmap[bit >> 3] |= (uint8_t) (1u << (bit & 7));
    }
  }
  return nulls;
}

/** The sentinels-to-bitmap scan: bit (bit_off + i) of bitmap records
   element i of src, 1 = present (the MORS string block's convention);
   a type with no missing sentinel is all-present. Returns the null
   count. */
MORI_EXT_INLINE uint64_t mori_na_build(int type, uint8_t *bitmap,
                                     const void *src, uint64_t n,
                                     uint64_t bit_off) {
  return mori_ext_na_build_impl(type, bitmap, src, n, bit_off);
}

/** The shared-reference table of an outermost MORL root, which
   mori_morl_check and mori_morl_elem neither read nor reject. table
   receives {0, 0} when absent, else the record offset and the positive
   opaque-stream size: the flag and locator agree, the record is 64-byte
   aligned at or past the directory, and its prefix and stream fit the
   region. 0 on success, -1 on any rejection. */
MORI_EXT_INLINE int mori_morl_table(const void *base, size_t size,
                                   int64_t table[2]) {
  return mori_ext_morl_table_impl(base, size, table);
}

/** One bounds-checked MORL directory entry (index i), with its
   validity-table pair: a {0, 0}/{0, -1} header state covers every leaf;
   otherwise the table's entry i is validated by the MORH rule against
   the leaf's length. 0 on success, -1 on any rejection. */
MORI_EXT_INLINE int mori_morl_elem(const void *base, size_t size, int64_t i,
                                 mori_morl_entry *elem) {
  return mori_ext_morl_elem_impl(base, size, i, elem);
}

// Region layer internals ---------------------------------------------------------

/* macOS registry dir: "<dir>/mori". The liveness dir env override: */
#define MORI_LIVENESS_DIR_ENV "MORI_LIVENESS_DIR"

/* Stack forms (the public API is the heap form). create returns an
   mori_errcat (MORI_ERRCAT_NONE on success); open returns 0/-1. */
mori_errcat mori_shm_create_stack(mori_shm *shm, size_t size);
int mori_shm_open_stack(mori_shm *shm, const char *name);
/* Heap forms without the error-slot record (the public verbs add it):
   create_heap returns a mori_errcat; open_heap returns NULL on failure. */
mori_errcat mori_shm_create_heap(mori_shm **out, size_t size);
mori_shm *mori_shm_open_heap(const char *name);
/* The OS-level shm open (shm.c, POSIX only), shared by every open path:
   Linux goes through /dev/shm directly to avoid the -lrt link dependency
   that shm_open/shm_unlink would introduce; macOS has them in libc. */
#ifndef _WIN32
int mori_shm_os_open(const char *name, int flags, mode_t mode);
/* The consumer opens' shared half (shm.c, POSIX only): stamp the name,
   open with oflag, size by fstat, map the whole object. 0 with addr and
   size set, -1 otherwise; each open form adds its own post-map advice. */
int mori_shm_map_named(mori_shm *shm, const char *name, int oflag, int prot,
                      int mapflags);
#endif
/* Unmaps only (never frees the struct, never reads the mapping count);
   unlink != 0 also removes the name. */
void mori_shm_close_stack(mori_shm *shm, int unlink);
/* Every heap form allocates here: the mapping count starts at 1. close_heap
   drops one reference (any thread); the last unmaps and frees. A plain copy
   of the struct owns no reference and must never reach it. */
mori_shm *mori_shm_alloc(void);
void mori_shm_close_heap(mori_shm *shm, int unlink);

/* The THP extent MADV_COLLAPSE works in (the PMD unit): its congruence
   gate validates each 2 MiB extent, so collapse lengths round down to
   whole extents and collapse-worthy mappings must be extent-aligned. */
#define MORI_HUGE_EXTENT ((size_t) 2 << 20)

/* mmap `size` bytes of fd (offset 0) — extent-aligned on Linux (shm.c):
   shmem hands out the kernel's unaligned pick under the stock
   shmem_enabled=[never], which fails MADV_COLLAPSE's congruence gate.
   The plain mmap off Linux, for sub-extent sizes, and on any reservation
   failure: alignment is an optimization, never a failure mode. */
void *mori_mmap_aligned(int fd, size_t size, int prot, int flags);

/* The open forms' name copy: NUL-terminated, length stamped. A name past
   the buffer is refused (-1) rather than truncated — a truncated copy
   would open the caller's region but name another at close-with-unlink.
   The public open wrappers record their own message on the refusal, so
   no errno is set. Wire-carried names are bounded by their validators;
   this guards the public region verbs. */
static inline MORI_MAYBE_UNUSED int mori_shm_set_name(mori_shm *shm,
                                                     const char *name) {
  size_t nl = strlen(name);
  if (nl >= sizeof(shm->name)) return -1;
  memcpy(shm->name, name, nl);
  shm->name[nl] = '\0';
  shm->name_len = (uint8_t) nl;
  return 0;
}

/* The POSIX per-user temporary directory (shm.c): $TMPDIR first, then the
   platform default. Resolution is read-through; callers keep their own
   caching and trailing-slash policy. */
#ifndef _WIN32
int mori_posix_temp_dir(char *buf, size_t size);
#endif

/* macOS registry-log exit/unload hook (shm.c; defined under __APPLE__
   only): removes this process's log and prunes the registry dir once
   every created region is torn down. Registered as a library
   destructor; declared here for the unit tier. */
void mori_log_teardown(void);
#ifdef MORI_TEST_HOOKS
long mori_log_trunc_min(void);
#endif



#define MORI_SHM_PID_CONSUMER 0u

/* Host-side teardown of a created region: releases the SHM name (POSIX:
   unlink) / creator handle (Windows) without touching the mapping. */
void mori_shm_host_release(mori_shm *shm);

/** Reap /mori_ orphans of dead creators. Returns a malloc'd array of malloc'd
   names (free each, then the array), *n the count; NULL when none, including on
   platforms that cannot enumerate the shm namespace (Windows, where a mapping
   cannot outlive its creator). The creator-liveness probe is a same-PID-
   namespace signal probe: a shm namespace shared across PID namespaces (a
   container's --ipc=host, a shared /dev/shm mount) reads another namespace's
   live creators as dead, so reap only from the namespace that created the
   regions. */
MORI_API char **mori_shm_reap(int *n);


#endif /* MORI_REGION_H */
