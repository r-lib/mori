/* Generated from mizu by tools/vendor.sh — do not edit.
   Upstream: https://github.com/shikokuchuo/mizu
   Ref: a6ca2153b7a7e97d8f7be1e0284de8eaad6f63e9 (commit a6ca2153b7a7e97d8f7be1e0284de8eaad6f63e9, 2026-12-31T16:11:02Z)
   Source: the mizu view layer's header. */

#ifndef MORI_H
#define MORI_H

#include <Rversion.h>
#include <Rinternals.h>
#include <R_ext/Altrep.h>
#include <string.h>

#include "mori_region.h"

// Identifier grammar constants ------------------------------------------------

#define MORI_MAX_PATH        64                /* max indices in a path */
#define MORI_IDENTIFIER_MAX  1024              /* parser input length cap */
#define MORI_FORMAT_BUFLEN   1024              /* formatter stack buffer */
#define MORI_REF_SPAN_MAX    255               /* tag-33 span, per the
                                                       readers and the core's
                                                       identifier grammar */
_Static_assert(MORI_NAME_MAX + 2 + 11 * MORI_MAX_PATH <
               MORI_FORMAT_BUFLEN,
               "the longest formatted path fits its stack buffer");
_Static_assert(MORI_FORMAT_BUFLEN <= MORI_IDENTIFIER_MAX,
               "every formatted identifier fits the parser's input cap");

/* External-pointer tag strings (installed once at init). */
#define MORI_TAG_SHM   "mori_shm"
#define MORI_TAG_HOST  "mori_host"
#define MORI_TAG_OWNED "mori_owned"
#define MORI_TAG_ROOT  "mori_root"

/* Region header flags word at byte offset 32 of the 64-byte header —
   bytes [24-31] remain embedder cross-process state, [40-55] are the
   MORH / MORL validity pair (a foreign write sets it), the rest of
   [36-63] reserved. Bit 0 records the S4 object bit, which the layouts
   otherwise cannot carry. */
#define MORI_FLAGS_OFF 32
#define MORI_FLAG_S4 0x1u

/* S4 flag riding an MORL directory entry's sexptype: SEXPTYPEs are small
   positive values, so bit 30 is free. Set at write, masked off at read. */
#define MORI_ELEM_S4 0x40000000

/* int64 wire tag: outside SEXPTYPE space. The core's MORI_TYPE_INT64 — the
   vendored unit cannot name the enum constant (mori carries no mori_type_e);
   the embedder _Static_asserts the pin. */
#define MORI_TYPE_INT64 32

/* Remote-leaf wire tag on an MORL directory entry: the column lives in
   another region and crosses by reference — the data span is the view
   layer's identifier string, and length / attrs_size / the validity claim
   describe the referenced column as resolved (the vendored core's tag-33
   checks; DESIGN.md's remote-leaf rules). Outside SEXPTYPE space. */
#define MORI_TAG_REF 33

#define MORI_INDEX_NONE (-1)
#define MORI_DBL_EXACT_MAX 9007199254740992ULL

// Types -----------------------------------------------------------------------

typedef struct mori_buf_s {
  unsigned char *buf;
  size_t len;
  size_t cur;
} mori_buf;

/* Embedder release callback, fired exactly once per view — at COW
   materialization or at the view finalizer, whichever comes first. Embedded
   as the first member of every owned-metadata struct below, so the shared
   finalizer recovers it from any extptr addr (a struct pointer, suitably
   converted, points to its initial member). ALTLIST views fire at the
   finalizer only: extracted element views keep referencing the region, so a
   list is never fully detached before the whole view tree is finalized. */
typedef void (*mori_release_fn)(void *);

typedef struct mori_root_ctx_s {
  const unsigned char *stream;
  size_t size;
  int state;
  size_t decodes;
  SEXP holder;
} mori_root_ctx;

typedef struct mori_owned_s {
  mori_release_fn release;
  void *release_arg;
  mori_root_ctx *root_ctx;
} mori_owned;

typedef struct mori_vec_s {
  mori_owned owned;
  const void *data;
  R_xlen_t length;
  int32_t index;   /* MORI_INDEX_NONE = standalone, else ALTLIST element */
  int32_t diverged;  /* the cached mori_shm_name verdict, or unknown */
} mori_vec;

/* A writable pointer request cannot tell a read from a write: it leaves
   the verdict unknown, and the next identifier request compares. */
#define MORI_DIVERGED_UNKNOWN (-1)

typedef struct mori_list_view_s {
  mori_owned owned;
  unsigned char *base;       /* points to child MORL start */
  int64_t region_size;       /* bounds all reads within this region */
  int32_t n_elements;
  int32_t index;             /* MORI_INDEX_NONE = root, else sub-list */
  uint8_t detached;          /* data2 is the value, no longer a read cache */
} mori_list_view;

_Static_assert(offsetof(mori_vec, owned) == 0 &&
               offsetof(mori_list_view, owned) == 0,
               "owned view metadata starts with its release record");

// serialize.c -----------------------------------------------------------------

size_t mori_serialize_count(SEXP object);
typedef struct {
  SEXP key;
  size_t index;
} mori_shared_ref_entry;
typedef struct {
  mori_shared_ref_entry *entries;
  size_t cap, used, span, count_calls, write_calls;
  SEXP root;
  int reject, table;
} mori_shared_refs;
size_t mori_serialize_count_shared(SEXP object,
                                        mori_shared_refs *refs);
SEXP mori_shared_ref_seal(mori_shared_refs *refs);
size_t mori_serialize_into(unsigned char *dst, size_t capacity,
                                SEXP object);
size_t mori_serialize_into_shared(unsigned char *dst, size_t capacity,
                                       SEXP object, mori_shared_refs *refs);
SEXP mori_unserialize_from(unsigned char *src, size_t size);
SEXP mori_unserialize_shared(unsigned char *src, size_t size,
                                  mori_root_ctx *root_ctx);
SEXP mori_shared_read_name(SEXP name, mori_root_ctx *root_ctx);

#ifdef MORI_TEST_HOOKS
#define MORI_TEST_VIEW_SHORT_SERIALIZE 1
#define MORI_TEST_VIEW_SHORT_STRINGS   2
#define MORI_TEST_VIEW_SHORT_INTEROP   3
#define MORI_TEST_VIEW_FAIL_WRITE      4
#define MORI_TEST_VIEW_FAIL_WRAP       5
#define MORI_TEST_VIEW_FAIL_RESULT     6
int mori_test_view_mode(void);
void mori_test_view_created(const mori_shm *shm);
#endif

static inline size_t mori_sizeof_elt(int type) {
  switch (type) {
  case REALSXP:  return sizeof(double);
  case INTSXP:   return sizeof(int);
  case LGLSXP:   return sizeof(int);
  case RAWSXP:   return 1;
  case CPLXSXP:  return sizeof(Rcomplex);
  case MORI_TYPE_INT64: return sizeof(int64_t);  /* int64 bit patterns */
  default:       return 0;
  }
}

/* R's S4 data-part wrapper is an ALTREP that forwards every data method
   to the wrapped vector (data1): directly readable, no compression, no
   keeper chain. Recognize it by that shape — a non-ALTREP data1 of the
   same type whose data pointer the wrapper shares. Anything else foreign
   (a lazy ALTREP, a materialized compact sequence, an extptr-data1 view)
   is rejected: the layout write would materialize it or forfeit its
   compact wire form. R >= 4.6.1 patched / 4.7.0 (svn r90309): the
   wrapper's data-pointer request consolidates a shared data part in
   place (duplicate + swap into data1), so take the wrapper's pointer
   first, then re-read data1. */
static inline int mori_altrep_readable(SEXP x) {
  SEXP inner = R_altrep_data1(x);
  if (ALTREP(inner) || TYPEOF(inner) != TYPEOF(x)) return 0;
  const void *px = DATAPTR_OR_NULL(x);
  if (px == NULL) return 0;
  inner = R_altrep_data1(x);   /* re-read: the pointer request may swap it */
  if (ALTREP(inner) || TYPEOF(inner) != TYPEOF(x)) return 0;
  const void *pi = DATAPTR_OR_NULL(inner);
  return pi != NULL && pi == px;
}

/* The core owns the [32-35] format-word check: a set bit the reader does
   not know rejects the region as corrupt or newer. */
static inline int mori_flags_known(const unsigned char *base) {
  return mori_ext_flags_known(base);
}

// view.c ----------------------------------------------------------------------

const void *mori_data_ro(SEXP x);

void mori_altrep_init(DllInfo *dll, SEXP cache_wraps);

/* bit64-compatible int64: the class singleton (constructed and preserved in
   mori_altrep_init; its interned CHARSXP doubles as the probe's
   comparator) and the class-only gate — a REALSXP whose entire attribute
   set is class = "integer64". */
extern SEXP mori_int64_class;
int mori_is_int64_any(SEXP x);

static inline int mori_root_type(SEXP x) {
  int type = TYPEOF(x);
  if (type == LISTSXP) return VECSXP;
  return mori_is_int64_any(x) ? MORI_TYPE_INT64 : type;
}

/* SHM extptr finalizers, defined alongside the wrap constructors that
   register them: mori_shm_finalizer drops one hold on this side's mapping only;
   mori_host_finalizer releases the SHM name/handle via
   mori_shm_host_release. */
void mori_shm_finalizer(SEXP ptr);
void mori_host_finalizer(SEXP ptr);

/* Wrap constructors: the returned view's data1 pins `keeper` through its
   protected slot; release/release_arg ride the owned metadata and fire
   once (materialize or finalizer). Internal callers pass NULL, NULL. */
SEXP mori_vec_wrap(const void *data, R_xlen_t length, int sexptype,
                   SEXP keeper, mori_release_fn release, void *release_arg);
SEXP mori_str_wrap(const unsigned char *region_base, R_xlen_t n,
                   int64_t data_size, SEXP keeper,
                   mori_release_fn release, void *release_arg);
SEXP mori_list_wrap(unsigned char *base, int64_t region_size, int32_t index,
                    SEXP keeper, mori_release_fn release, void *release_arg);
/* The one attrs-blob restore: returns the possibly-converted result — the
   embedder read hook may substitute the value (a landing conversion), so
   callers reassign. */
SEXP mori_restore_attrs(SEXP result, unsigned char *buf, size_t size,
                             mori_root_ctx *root_ctx);

/* The wrap tail every region root wrap shares: restore the header's attrs
   blob when present (the restore PROTECTs — the result may be a
   substituted value), the S4 flag applied last in both branches. Returns
   the possibly-converted view. */
SEXP mori_restore_tail(SEXP view, unsigned char *blob, size_t attrs_size,
                            const unsigned char *base,
                            mori_root_ctx *root_ctx);

/* Layout oracle and writer for embedder-managed regions: the size pass
   walks the tree and returns 0 for anything the layout writer must not
   take: an ALTREP node is rejected unless it is a view (rides the
   wire hooks) or mori_altrep_readable (R's S4 data-part wrappers
   qualify; a compact 1:1e8 would materialize through DATAPTR_RO at
   write). The write emits at most capacity bytes, raises before any
   out-of-capacity contiguous write, and zeroes header reserved bytes.
   foreign: the cross-language staging mode — the oracle admits ALTREP
   atomic nodes (the write copies them through *_GET_REGION, never
   expanding the sender's vector) and the write builds the
   validity-bitmap section (mizu.h's [40-47]/[48-55] header words) fused
   after each atomic node's copy, returning the actual bytes used. */

typedef struct {
  size_t size;
  int interop;
} mori_attr_size;
typedef struct {
  mori_attr_size *v;
  size_t n, cap, at;
  SEXP root;
  mori_shared_refs refs;
  size_t table_offset, table_size;
} mori_layout_plan;

static inline void mori_layout_plan_reset(mori_layout_plan *plan) {
  SEXP root = plan->root != NULL ? plan->root : R_NilValue;
  *plan = (mori_layout_plan) {
    .root = root,
    .refs = { .root = root, .table = root != R_NilValue }
  };
  if (root != R_NilValue) SET_VECTOR_ELT(root, 0, R_NilValue);
}
/* Attribute sizes recorded in pre-order by the size pass and consumed by
   the write pass. Storage uses R_alloc(), tying the plan to the calling
   R frame; the write checks both per-blob counts and full consumption. */
size_t mori_layout_write_plan(unsigned char *base, size_t capacity,
                                   SEXP x, int foreign,
                                   mori_layout_plan *plan);

/* View introspection: C-level is_shared, the identifier formatter, the
   identifier parser, and a path walk over an already-open region (keeper
   flows to the returned view's chain). */
int mori_view_check(SEXP x);
/* A view whose value may differ from its region's: a vector or string view
   once materialized (data2 set), a list view once detached. Such a view
   crosses by value on every tier, and keeps its identifier only while its
   value still equals the region's. Callers gate on mori_view_check. */
int mori_written(SEXP x);
/* A view that would REF top-level, unadorned — the remote-leaf writer's
   gate (the REF tier's predicate plus no local attributes: a remote leaf
   carries the referenced column's own attributes, so a locally attributed
   view keeps the serialize path's wire hooks; a written one is written by
   value). */
int mori_refable(SEXP x);
SEXP mori_shm_name(SEXP x);
/* The remote-leaf identifier: mori_shm_name(x) bounded to the
   readers' tag-33 span. R_NilValue when the chain has no identifier OR
   its span exceeds MORI_REF_SPAN_MAX — the same verdict as a broken
   identifier, so every stage's broken-id fallback carries it (the tree
   probe rejects; the layout's serialize branch writes the value). */
SEXP mori_remote_id(SEXP x);
/* The region mapping a view's keeper chain anchors at — the shm_tag
   terminus. Borrowed (the view pins it); NULL on a malformed chain or a
   finalized mapping. Callers gate on mori_view_check: the chain and the
   identifier are the same truth, so addr/size match the parsed
   identifier's region. */
mori_shm *mori_chain_shm(SEXP x);
/* The same walk from a keeper. */
mori_shm *mori_keeper_shm(SEXP keeper);
/* The keeper a vector or string view's data1 pins — the first hop of its
   chain, whatever it is (a region wrap, a parent view's record, an
   embedder's own handle). Borrowed; R_NilValue when x is not a view. */
SEXP mori_keeper(SEXP x);
SEXP mori_keeper_next(SEXP hop);
/* The terminal directory entry of a path over an open region, and the MORL
   base containing it: every hop re-validated (a VEC entry with attrs_size 0,
   each span bounding the next read — a tag-33 hop fails the VEC check, so a
   resolved chain's flattened path never meets one), the terminal read
   through mori_morl_elem. 0 on success, -1 on any rejection; non-raising,
   so the callers shape the error — the descriptor's corrupt-or-newer raise,
   an embedder's decline. */
int mori_path_entry(const unsigned char *base, int64_t region_size,
                         const int32_t *path, int path_len,
                         const unsigned char **leaf_base,
                         mori_morl_entry *out);
typedef enum {
  MORI_ID_BAD = -1,
  MORI_ID_ROOT = 0,
  MORI_ID_PATH = 1
} mori_id_kind;

mori_id_kind mori_parse_id(const char *s, char *name_out,
                                    size_t name_out_size, int32_t *path_out,
                                    int *path_len);
SEXP mori_walk_path(unsigned char *base, int64_t region_size,
                    const int32_t *path, int path_len, SEXP keeper);
/* The one resolve path behind every identifier resolve (the serialize
   consumer's Unserialize methods and the 'I' ref leaf alike): parse the
   identifier, open-or-cache the consumer mapping through the embedder
   open hook, wrap the root or walk the path, fire the resolve hook.
   keeper, when not R_NilValue, replaces the cached mapping wrap as the
   view's chain anchor — the caller's own composition, which must then
   keep the mapping alive (the default anchor pins it through the cache).
   R_NilValue on a malformed identifier; a gone region errors in the
   open. */
SEXP mori_resolve_id(const char *id, SEXP keeper);


/* Embedder wire hooks (optional; set once at embedder load): `emit` fires
   from the Serialized_state methods when an identifier — not a
   materialization — is emitted for a view (the holder set then widens
   beyond the direct peer); `resolve` fires from the identifier resolve
   paths after the wrap, with the freshly opened consumer mapping. An
   embedder running a cross-process lifetime protocol uses the pair to
   flag regions on escape and to count remote references on arrival. */
typedef void (*mori_emit_hook_fn)(SEXP view);
typedef void (*mori_resolve_hook_fn)(SEXP view, mori_shm *shm);

/* Embedder open hook (optional; set once at embedder load): the identifier
   resolve paths dedupe consumer mappings through a process-global
   name-keyed cache whose miss branch opens through this hook instead of the
   default fully-RO mori_shm_open_heap. An embedder whose cross-process
   protocol writes the region header (a refcount word on page 0) installs a
   page-0-RW open here; the hook returns a heap mori_shm * the layer wraps
   and owns, same as the default open. The cache size is a view-layer
   constant on purpose: a bare MORI_OPEN_CACHE_MAX would survive vendoring
   verbatim into mori, whose region layer defines only MORI_OPEN_CACHE_MAX —
   the MORI_ prefix renames to MORI_CACHE_MAX and cannot collide. */
#define MORI_CACHE_MAX 16
typedef mori_shm *(*mori_open_hook_fn)(const char *name);

/* Embedder attribute-blob hooks (optional; set once at embedder load, as
   a triple). When set, the layout writer offers every non-empty
   attribute set to `size` first: a nonzero return is the blob's encoded
   size and `write` emits exactly those bytes for the same object within
   its supplied capacity (a decline or short write is a bug, never a
   fallback); a zero `size` return declines and the blob is an
   R_Serialize stream, the pre-hook form.
   Every blob read passes through mori_restore_attrs, which hands
   the embedder's form to `read` (dispatched on the blob's first byte)
   and keeps R_Unserialize for anything else. `read` returns the
   possibly-converted result — `result` itself when it only applies
   attributes, a substitute value when the blob names a landing
   conversion. An embedder that leaves
   the triple unset keeps R_Serialize both ways and never meets the
   embedder form on read. */
typedef size_t (*mori_attrs_size_fn)(SEXP x);
typedef size_t (*mori_attrs_write_fn)(unsigned char *dst, size_t capacity,
                                           SEXP x);
typedef SEXP (*mori_attrs_read_fn)(SEXP result, const unsigned char *buf,
                                        size_t size);



// Alignment macro and the MORS string block geometry -------------------------

#define MORI_ALIGN64(x) (((x) + 63) & ~(size_t)63)

/* The string block: the body of an MORS region (at byte 64) and the form of
   an MORL STRSXP leaf (at its directory entry's data_offset). For n strings,
   four sections, each 64-byte aligned from the block start:

     validity   ceil(n / 8) bytes — a bitmap, LSB first (bit i of byte i / 8):
                set = present, clear = NA_STRING
     offsets    (n + 1) int64 — offsets[0] = 0, non-decreasing; string i is
                data[offsets[i], offsets[i + 1]) and an NA spans zero bytes
     encoding   n uint8 — the cetype_t of each string (CE_NATIVE, CE_UTF8,
                CE_LATIN1 or CE_BYTES); 0 for an NA
     data       offsets[n] bytes — the packed string bytes, no terminators

   validity, offsets and data are the three buffers of a columnar large_utf8
   array verbatim, so a consumer that has checked every encoding byte is
   UTF-8-compatible can hand the block to a columnar reader without a copy; the
   encoding section is the R addition (a per-CHARSXP mark that format has no
   home for). Every writer, reader and size oracle takes the section offsets
   from this one function. */
typedef struct mori_str_geom_s {
  size_t validity;
  size_t offsets;
  size_t encoding;
  size_t data;      /* also the size of everything before the string bytes */
} mori_str_geom;

/* The core's mori_mors_geometry owns the section arithmetic (vendored
   mori_region.h); this wrapper keeps the embedder-local types. */
static inline mori_str_geom mori_str_geometry(size_t n) {
  mori_mors_geom g = mori_mors_geometry((int64_t) n);
  mori_str_geom v = {
    (size_t) g.validity, (size_t) g.offsets, (size_t) g.encoding,
    (size_t) g.data
  };
  return v;
}

static inline int mori_str_valid(const unsigned char *validity, size_t i) {
  return (validity[i >> 3] >> (i & 7)) & 1;
}

/* One-call element base for the string walks: STRING_PTR_RO (R >= 4.5)
   instead of a STRING_ELT call per element. An ALTREP input gets NULL
   and keeps STRING_ELT — a data-pointer request on a view could
   materialize it. */
static inline const SEXP *mori_str_base(SEXP x) {
#if R_VERSION >= R_Version(4, 5, 0)
  if (!ALTREP(x)) return STRING_PTR_RO(x);
#else
  (void) x;
#endif
  return NULL;
}

static inline SEXP mori_str_elt(SEXP x, R_xlen_t i,
                                     const SEXP *base) {
  return base != NULL ? base[i] : STRING_ELT(x, i);
}

#endif /* MORI_H */
