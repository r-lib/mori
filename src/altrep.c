/* Generated from mizu by tools/vendor.sh — do not edit.
   Upstream: https://github.com/shikokuchuo/mizu
   Ref: a6ca2153b7a7e97d8f7be1e0284de8eaad6f63e9 (commit a6ca2153b7a7e97d8f7be1e0284de8eaad6f63e9, 2026-12-31T16:11:02Z)
   Source: mizu src/view.c — the ALTREP view layer of mori. */

#include <limits.h>
#include <stdlib.h>
#include <R_ext/Utils.h>
#include "mori.h"
#include "mori_region.h"

/* ANY_ATTRIB() joined the C API in R 4.5.0; equivalent fallback for
   earlier R, where ATTRIB() was still the sanctioned spelling. */
#if R_VERSION < R_Version(4, 5, 0) && !defined(ANY_ATTRIB)
#define ANY_ATTRIB(x) (ATTRIB(x) != R_NilValue)
#endif

// Global ALTREP class handles and sentinel ------------------------------------

static R_altrep_class_t mori_list_class;
static R_altrep_class_t mori_real_class;
static R_altrep_class_t mori_integer_class;
static R_altrep_class_t mori_logical_class;
static R_altrep_class_t mori_raw_class;
static R_altrep_class_t mori_complex_class;
static R_altrep_class_t mori_string_class;
static SEXP mori_shm_tag;    /* tag on SHM mapping extptrs (addr is mori_shm *) */
static SEXP mori_host_tag;   /* tag on host-only unlink extptrs (addr is mori_shm *) */
static SEXP mori_owned_tag;  /* tag on every view ALTREP data1 extptr; addr type dispatched via TYPEOF(x) */
static SEXP mori_root_tag;   /* per-wrap shared-reference table context */
SEXP mori_int64_class;       /* STRSXP(1) "integer64" — preserved at init */

static mori_emit_hook_fn mori_emit_hook;
static mori_resolve_hook_fn mori_resolve_hook;

static mori_open_hook_fn mori_open_hook;



/* VECSXP(1) armed for the write pass of mori_create: the keepers of the
   views emitted by reference, which the new producer must retain */
static SEXP mori_owners;

static void mori_emit(SEXP view) {
  if (mori_emit_hook != NULL) mori_emit_hook(view);
  if (mori_owners == NULL) return;
  SEXP keeper = ALTREP(view) ? R_altrep_data1(view) : view;
  SEXP head = VECTOR_ELT(mori_owners, 0);
  if (head != R_NilValue && CAR(head) == keeper) return;
  SET_VECTOR_ELT(mori_owners, 0, Rf_cons(keeper, head));
}

static mori_attrs_size_fn mori_attrs_size_hook;
static mori_attrs_write_fn mori_attrs_write_hook;
static mori_attrs_read_fn mori_attrs_read_hook;


static int mori_size_add(size_t a, size_t b, size_t *out) {
  if (b > SIZE_MAX - a) return 0;
  *out = a + b;
  return 1;
}

static int mori_size_mul(size_t a, size_t b, size_t *out) {
  if (a != 0 && b > SIZE_MAX / a) return 0;
  *out = a * b;
  return 1;
}

static int mori_size_align(size_t x, size_t *out) {
  return x <= SIZE_MAX - 63 ? (*out = MORI_ALIGN64(x), 1) : 0;
}

static void mori_need(size_t capacity, size_t offset, size_t n) {
  if (offset > capacity || n > capacity - offset)
    Rf_error("mori: layout write exceeds destination capacity");
}

static void mori_put(unsigned char *base, size_t capacity, size_t offset,
                          const void *src, size_t n) {
  mori_need(capacity, offset, n);
  memcpy(base + offset, src, n);
}

static void mori_fill(unsigned char *base, size_t capacity, size_t offset,
                           int value, size_t n) {
  mori_need(capacity, offset, n);
  memset(base + offset, value, n);
}

static size_t mori_write_advance(size_t cur, size_t used,
                                      size_t capacity) {
  size_t end, aligned;
  if (!mori_size_add(cur, used, &end) ||
      !mori_size_align(end, &aligned))
    Rf_error("mori: layout geometry overflow");
  if (aligned > INT64_MAX)
    Rf_error("mori: layout geometry overflow");
  mori_need(capacity, 0, aligned);
  return aligned;
}

static int mori_str_geometry_checked(size_t n,
                                          mori_str_geom *out) {
  if (n > (size_t) (INT64_MAX - 63) / 16) return 0;
  *out = mori_str_geometry(n);
  return 1;
}

#ifdef MORI_TEST_HOOKS
SEXP mori_test_view_geometry(void) {
  size_t out;
  mori_str_geom g;
  return Rf_ScalarLogical(
    !mori_size_add(SIZE_MAX - 1, 2, &out) &&
    !mori_size_mul(SIZE_MAX / 2 + 1, 2, &out) &&
    !mori_size_align(SIZE_MAX, &out) &&
    !mori_str_geometry_checked(SIZE_MAX, &g) &&
    mori_size_add(SIZE_MAX - 1, 1, &out) && out == SIZE_MAX &&
    mori_size_mul(SIZE_MAX / 2, 2, &out) &&
    mori_size_align(65, &out) && out == 128 &&
    mori_str_geometry_checked(1, &g));
}
#endif

/* x is the attributed object (the hook qualifies it); attrs its
   serialized-form container (mori_get_attrs_for_serialize's). */
static size_t mori_attrs_size(SEXP x, SEXP attrs, int *ok, void *shared,
                                   mori_layout_plan *plan) {
  int interop = 0;
  size_t n = 0;
  if (mori_attrs_size_hook != NULL) {
    n = mori_attrs_size_hook(x);
    interop = n != 0;
  }
  if (!interop) {
    n = 0;
    if (shared != NULL)
      n = mori_serialize_count_shared(attrs, shared);
    if (n == 0) {
      if (shared != NULL) {
        if (ok != NULL) *ok = 0;
        return 0;
      }
      n = mori_serialize_count(attrs);
    }
  }
  if (plan != NULL) {
    if (plan->n == plan->cap) {
      if (plan->cap > SIZE_MAX / 2)
        Rf_error("mori: layout plan is too large");
      size_t cap = plan->cap == 0 ? 8 : plan->cap * 2;
      if (cap > SIZE_MAX / sizeof(*plan->v))
        Rf_error("mori: layout plan is too large");
      mori_attr_size *v =
        (mori_attr_size *) R_alloc(cap, sizeof(*v));
      if (plan->n != 0)
        memcpy(v, plan->v, plan->n * sizeof(*v));
      plan->v = v;
      plan->cap = cap;
    }
    plan->v[plan->n].size = n;
    plan->v[plan->n].interop = interop;
    plan->n++;
  }
  return n;
}

static size_t mori_attrs_write(unsigned char *dst, size_t capacity,
                                    SEXP x, SEXP attrs,
                                    mori_layout_plan *plan) {
  size_t expected;
  int interop;
  if (plan != NULL) {
    if (plan->at == plan->n)
      Rf_error("mori: layout write disagrees with its size pass");
    expected = plan->v[plan->at].size;
    interop = plan->v[plan->at].interop;
    plan->at++;
  } else {
    expected = mori_attrs_size_hook != NULL ?
      mori_attrs_size_hook(x) : 0;
    interop = expected != 0;
    if (!interop) expected = mori_serialize_count(attrs);
  }
  mori_need(capacity, 0, expected);
  size_t written;
  if (interop) {
    written = mori_attrs_write_hook(dst, capacity, x);
  } else if (plan != NULL && plan->table_size != 0) {
    written = mori_serialize_into_shared(dst, capacity, attrs, &plan->refs);
  } else {
    written = mori_serialize_into(dst, capacity, attrs);
  }
  if (written != expected)
    Rf_error("mori: attribute blob write disagrees with its size pass");
  return written;
}

// Element directory (for list SHM layout) -------------------------------------

typedef struct {
  int64_t data_offset;
  int64_t data_size;
  int32_t sexptype;
  int32_t attrs_size;
  int64_t length;
} mori_elem;

_Static_assert(sizeof(mori_elem) == MORI_MORL_ENTRY_SIZE &&
               offsetof(mori_elem, data_offset) == MORI_MORL_DATA_OFFSET_OFF &&
               offsetof(mori_elem, data_size) == MORI_MORL_DATA_SIZE_OFF &&
               offsetof(mori_elem, sexptype) == MORI_MORL_SEXPTYPE_OFF &&
               offsetof(mori_elem, attrs_size) ==
                 MORI_MORL_ENTRY_ATTRS_SIZE_OFF &&
               offsetof(mori_elem, length) == MORI_MORL_LENGTH_OFF,
               "the local entry prefixes the MORL wire directory entry");

static inline int mori_shm_eligible(int type) {
  return type == REALSXP || type == INTSXP || type == LGLSXP ||
         type == RAWSXP || type == CPLXSXP || type == STRSXP;
}

// Type-dispatched data pointer (avoids non-API DATAPTR) -----------------------

const void *mori_data_ro(SEXP x) {
  return DATAPTR_RO(x);
}

static inline void *mori_data_ptr(SEXP x) {
  switch (TYPEOF(x)) {
  case REALSXP:  return (void *) REAL(x);
  case INTSXP:   return (void *) INTEGER(x);
  case LGLSXP:   return (void *) LOGICAL(x);
  case RAWSXP:   return (void *) RAW(x);
  case CPLXSXP:  return (void *) COMPLEX(x);
  default:       return (void *) DATAPTR_RO(x);
  }
}

static inline int mori_oob(int64_t offset, int64_t size, int64_t region_size) {
  return offset < 0 || size < 0 || offset > region_size - size;
}

static int mori_morl_header_read(unsigned char *base, int64_t region_size,
                                      int32_t *n, int64_t *attrs_offset,
                                      int64_t *attrs_size, int root,
                                      int64_t table[2]) {
  if (region_size < MORI_HEADER_SIZE) return -1;
  int64_t local_table[2] = { 0, 0 };
  if (table == NULL) table = local_table;
  uint32_t magic;
  int32_t count;
  int64_t offset, size;
  memcpy(&magic, base, 4);
  memcpy(&count, base + MORI_MORL_COUNT_OFF, 4);
  memcpy(&offset, base + MORI_MORL_ATTRS_OFF, 8);
  memcpy(&size, base + MORI_MORL_ATTRS_SIZE_OFF, 8);
  if (magic != MORI_MAGIC_LIST || count < 0 ||
      count > (region_size - MORI_HEADER_SIZE) / MORI_MORL_ENTRY_SIZE ||
      mori_oob(offset, size, region_size) ||
      !mori_flags_known(base))
    return -1;
  if (root) {
    if (mori_morl_table(base, (size_t) region_size, table) != 0) return -1;
  } else {
    if (!mori_ext_table_absent(base)) return -1;
    table[0] = table[1] = 0;
  }
  *n = count;
  *attrs_offset = offset;
  *attrs_size = size;
  return 0;
}

static int mori_morl_elem_read(const unsigned char *base, size_t size,
                                    int64_t index, mori_morl_entry *entry,
                                    int root) {
  if (size < MORI_HEADER_SIZE) return -1;
  int64_t table[2];
  if (root ? mori_morl_table(base, size, table) != 0 :
             !mori_ext_table_absent(base))
    return -1;
  return mori_morl_elem(base, size, index, entry);
}

static int mori_attrs_blob(unsigned char *base, int64_t region_size,
                                const int32_t *path, int path_len, int root,
                                unsigned char **blob, int64_t *blob_size,
                                int *s4) {
  if (path_len < 0 || region_size < MORI_HEADER_SIZE) return -1;
  if (path_len > 0) {
    const unsigned char *leaf;
    mori_morl_entry ent;
    if (mori_path_entry(base, region_size, path, path_len, &leaf,
                             &ent) != 0)
      return -1;
    const int32_t tag = ent.sexptype & ~(int32_t) MORI_ELEM_S4;
    if (tag == MORI_TYPE_VEC) {
      if (ent.data_offset < 0 || ent.data_size < MORI_HEADER_SIZE) return -1;
      return mori_attrs_blob(
        (unsigned char *) leaf + ent.data_offset, ent.data_size, NULL, 0, 0,
        blob, blob_size, s4
      );
    }
    if (tag == 0 || tag == MORI_TAG_REF || ent.attrs_size < 0 ||
        ent.attrs_size > ent.data_size)
      return -1;
    *blob = (unsigned char *) leaf + ent.data_offset + ent.data_size -
      ent.attrs_size;
    *blob_size = ent.attrs_size;
    if (s4 != NULL)
      *s4 = (ent.sexptype & (int32_t) MORI_ELEM_S4) != 0;
    return 0;
  }

  uint32_t magic, flags;
  memcpy(&magic, base, 4);
  memcpy(&flags, base + MORI_FLAGS_OFF, 4);
  if (s4 != NULL) *s4 = (flags & MORI_FLAG_S4) != 0;
  if (magic == MORI_MAGIC_VEC) {
    int32_t sexptype;
    int64_t length, attrs_size;
    memcpy(&sexptype, base + MORI_MORH_TYPE_OFF, 4);
    memcpy(&length, base + MORI_MORH_COUNT_OFF, 8);
    memcpy(&attrs_size, base + MORI_MORH_ATTRS_OFF, 8);
    const int64_t elt = (int64_t) mori_sizeof_elt(sexptype);
    if (length < 0 || attrs_size < 0 ||
        (elt != 0 && length > (region_size - MORI_HEADER_SIZE) / elt) ||
        attrs_size > region_size - MORI_HEADER_SIZE - length * elt ||
        !mori_flags_known(base) || !mori_ext_table_absent(base))
      return -1;
    if (elt == 0) return 1; /* the root wrapper owns the unsupported-type error */
    *blob = base + MORI_HEADER_SIZE + length * elt;
    *blob_size = attrs_size;
    return 0;
  }
  if (magic == MORI_MAGIC_STR) {
    int32_t attrs32;
    int64_t n, str_size;
    memcpy(&attrs32, base + MORI_MORS_ATTRS_OFF, 4);
    memcpy(&n, base + MORI_MORS_COUNT_OFF, 8);
    memcpy(&str_size, base + MORI_MORS_STR_SIZE_OFF, 8);
    if (n < 0 || str_size < 0 || attrs32 < 0 ||
        str_size > region_size - MORI_HEADER_SIZE ||
        attrs32 > region_size - MORI_HEADER_SIZE - str_size ||
        !mori_flags_known(base) || !mori_ext_table_absent(base))
      return -1;
    *blob = base + MORI_HEADER_SIZE + str_size;
    *blob_size = attrs32;
    return 0;
  }
  if (magic == MORI_MAGIC_LIST) {
    int32_t n;
    int64_t attrs_offset, attrs_size;
    if (mori_morl_header_read(base, region_size, &n, &attrs_offset,
                                   &attrs_size, root, NULL) != 0)
      return -1;
    *blob = base + attrs_offset;
    *blob_size = attrs_size;
    return 0;
  }
  return -1;
}

// Attribute helpers for API compliance ----------------------------------------

/* Named list on R >= 4.6.0, pairlist otherwise. R_NilValue if none.
   Caller must PROTECT. */
static inline SEXP mori_get_attrs_for_serialize(SEXP x) {
#if R_VERSION >= R_Version(4, 6, 0)
  return ANY_ATTRIB(x) ? R_getAttributes(x) : R_NilValue;
#else
  return ATTRIB(x);
#endif
}

/* The raw-tier integer64 gate: a REALSXP whose entire attribute set is
   class = "integer64" (bit64's exact layout) stages as bare int64 bytes —
   the wire tag consumes the class at stage and re-applies it at receive, so
   no attrs section rides the layout. Attribute shape follows
   mori_get_attrs_for_serialize's split (named list on R >= 4.6,
   pairlist below); the CHARSXP comparator is interned, so the class test is
   a pointer compare. */
static int view_int64_classed(SEXP x, int altrep_ok) {
  if (TYPEOF(x) != REALSXP || (!altrep_ok && ALTREP(x)) || Rf_isS4(x))
    return 0;
  SEXP cls = Rf_getAttrib(x, R_ClassSymbol);
  if (TYPEOF(cls) != STRSXP || XLENGTH(cls) != 1 ||
      STRING_ELT(cls, 0) != STRING_ELT(mori_int64_class, 0))
    return 0;
#if R_VERSION >= R_Version(4, 6, 0)
  return XLENGTH(R_getAttributes(x)) == 1;
#else
  /* ATTRIB is a pairlist here, and XLENGTH errors on pairlists: the
     class-only test is exactly one node, the class */
  return TAG(ATTRIB(x)) == R_ClassSymbol && CDR(ATTRIB(x)) == R_NilValue;
#endif
}


/* The ALTREP-tolerant half: the capability gates and the interop writer ask
   only whether the class rides the wire tag (an INT64 view's region header
   carries it, and a by-value copy stages through *_GET_REGION either way);
   the raw tier's data-pointer question keeps the ALTREP rejection above. */
int mori_is_int64_any(SEXP x) {
  return view_int64_classed(x, 1);
}

static inline int mori_int64_leaf(SEXP x, int type) {
  return type != STRSXP && mori_is_int64_any(x);
}

static inline int mori_layout_has_attrs(SEXP attrs, int int64) {
  return attrs != R_NilValue && !int64;
}

static inline int mori_layout_type(int type, int int64) {
  return int64 ? MORI_TYPE_INT64 : type;
}

/* Sets class last to avoid validation ordering issues. */
static void mori_set_attrs_from(SEXP result, SEXP attrs) {
#if R_VERSION >= R_Version(4, 6, 0)
  SEXP names = PROTECT(Rf_getAttrib(attrs, R_NamesSymbol));
  R_xlen_t n = XLENGTH(attrs), class_idx = -1;
  for (R_xlen_t i = 0; i < n; i++) {
    SEXP nm = Rf_installChar(STRING_ELT(names, i));
    if (nm == R_ClassSymbol) { class_idx = i; continue; }
    Rf_setAttrib(result, nm, VECTOR_ELT(attrs, i));
  }
  if (class_idx >= 0)
    Rf_classgets(result, VECTOR_ELT(attrs, class_idx));
  UNPROTECT(1);
#else
  SET_ATTRIB(result, attrs);
  if (Rf_getAttrib(result, R_ClassSymbol) != R_NilValue)
    SET_OBJECT(result, 1);
#endif
}

/* An R reader homes any attribute set, so the hook's apply is shape-free —
   a malformed blob rejects in the corrupt-region house style from the
   cursor's own errors. */
SEXP mori_restore_attrs(SEXP result, unsigned char *buf, size_t size,
                             mori_root_ctx *root_ctx) {
  if (size > 0 && buf[0] == MORI_INTEROP_MAGIC &&
      mori_attrs_read_hook != NULL)
    return mori_attrs_read_hook(result, buf, size);
  SEXP attrs = PROTECT(mori_unserialize_shared(buf, size, root_ctx));
  mori_set_attrs_from(result, attrs);
  UNPROTECT(1);
  return result;
}

static SEXP mori_apply_s4(SEXP x, const unsigned char *base) {
  uint32_t flags;
  memcpy(&flags, base + MORI_FLAGS_OFF, 4);
  return (flags & MORI_FLAG_S4) ? Rf_asS4(x, TRUE, 0) : x;
}

SEXP mori_restore_tail(SEXP view, unsigned char *blob, size_t attrs_size,
                            const unsigned char *base,
                            mori_root_ctx *root_ctx) {
  if (attrs_size > 0) {
    view = PROTECT(mori_restore_attrs(view, blob, attrs_size, root_ctx));
    view = mori_apply_s4(view, base);
    UNPROTECT(1);
    return view;
  }
  return mori_apply_s4(view, base);
}

// Identifier formatter, chain walker, and parser -----------------------------

/* Tight u32 → decimal emit. Caller guarantees buffer has >= 10 bytes free. */
static inline char *mori_u32_to_dec(char *p, uint32_t v) {
  char tmp[10];
  int n = 0;
  do { tmp[n++] = (char)('0' + v % 10); v /= 10; } while (v);
  while (n--) *p++ = tmp[n];
  return p;
}

/* Format "<name>" (len == 0) or "<name>[i1+1,i2+1,...]" (len > 0) into buf.
   On entry path_internal[i] is 0-based and the formatter adds 1 per
   element. Returns bytes written (excluding NUL), or -1 on defensive
   truncation. */
static int mori_format_path(char *buf, size_t buflen,
                            const char *name, size_t name_len,
                            const int32_t *path_internal, int len) {

  if (name_len + 2 + 11 * (size_t) len >= buflen)
    return -1;  /* defensive; sized for MORI_MAX_PATH worst case */

  char *p = buf;
  memcpy(p, name, name_len);
  p += name_len;

  if (len == 0) {
    *p = '\0';
    return (int)(p - buf);
  }

  *p++ = '[';
  for (int i = 0; i < len; i++) {
    p = mori_u32_to_dec(p, (uint32_t)(path_internal[i] + 1));
    *p++ = ',';
  }
  p[-1] = ']';                     /* overwrite trailing ',' */
  *p = '\0';
  return (int)(p - buf);
}

/* Walk owned-tag hops up from keeper_extptr (= R_ExternalPtrProtected of the
   leaf's data1), placing the leaf_index (if >= 0) at the rear of `path` and
   each collected view->index ahead of it as the walk proceeds. The result
   ends up in root→leaf order in path[rear..MORI_MAX_PATH) without a second
   pass. Returns 0 on success, -1 on MORI_MAX_PATH overflow, -2 on malformed
   chain (terminus not shm_tag, or NULL addr). */
static int mori_format_chain(SEXP keeper_extptr, int32_t leaf_index,
                             char *buf, size_t buflen) {

  int32_t path[MORI_MAX_PATH];
  int rear = MORI_MAX_PATH;            /* exclusive upper bound; fill toward 0 */

  if (leaf_index >= 0) path[--rear] = leaf_index;

  SEXP hop = keeper_extptr;
  while (TYPEOF(hop) == EXTPTRSXP &&
         R_ExternalPtrTag(hop) == mori_owned_tag) {
    mori_list_view *view = (mori_list_view *) R_ExternalPtrAddr(hop);
    if (view == NULL) return -2;
    int32_t idx = view->index;
    if (idx >= 0) {
      if (rear == 0) return -1;
      path[--rear] = idx;
    }
    hop = mori_keeper_next(hop);
  }

  if (TYPEOF(hop) == EXTPTRSXP && R_ExternalPtrTag(hop) == mori_root_tag)
    hop = mori_keeper_next(hop);
  if (TYPEOF(hop) != EXTPTRSXP || R_ExternalPtrTag(hop) != mori_shm_tag)
    return -2;
  mori_shm *shm = (mori_shm *) R_ExternalPtrAddr(hop);
  if (shm == NULL) return -2;

  return mori_format_path(buf, buflen, shm->name, shm->name_len,
                          path + rear, MORI_MAX_PATH - rear) < 0 ? -1 : 0;
}

/* Parse "<prefix>" or "<prefix>[i1,i2,...]" with 1-based positive indices.
   On MORI_ID_ROOT or MORI_ID_PATH, name_out is NUL-terminated
   with the prefix (variable length, bounded by name_out_size - 1; pass
   MORI_NAME_MAX). On MORI_ID_PATH, path_out (capacity
   MORI_MAX_PATH) is filled with 0-based indices and *path_len is set
   to the count (>= 1). On MORI_ID_BAD, all outputs are indeterminate. */
mori_id_kind mori_parse_id(const char *s, char *name_out,
                                    size_t name_out_size, int32_t *path_out,
                                    int *path_len) {

  /* Step 1: length cap (cheapest possible bound) */
  const char *eos = (const char *) memchr(s, '\0', MORI_IDENTIFIER_MAX);
  if (eos == NULL) return MORI_ID_BAD;

  /* Step 2: literal-prefix match */
  const size_t lit_len = sizeof(MORI_PREFIX_LITERAL) - 1;
  if ((size_t)(eos - s) < lit_len) return MORI_ID_BAD;
  if (memcmp(s, MORI_PREFIX_LITERAL, lit_len) != 0) return MORI_ID_BAD;
  const char *p = s + lit_len;

  /* Step 3: variable-width random-part scan: hex+ '_' hex+. Each *p deref
     is guarded by p < eos; each iteration advances p by 1; total work is
     bounded by MORI_NAME_MAX via the (p - s) < name_out_size cap. */
  const char *r = p;
  while (p < eos && (size_t)(p - s) < name_out_size &&
         ((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f')))
    p++;
  if (p == r) return MORI_ID_BAD;       /* empty first hex run */
  if (p >= eos || *p != '_') return MORI_ID_BAD; /* missing separator */
  p++;
  r = p;
  while (p < eos && (size_t)(p - s) < name_out_size &&
         ((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f')))
    p++;
  if (p == r) return MORI_ID_BAD;       /* empty second hex run */

  /* Step 4: copy prefix, dispatch on next byte */
  size_t prefix_len = (size_t)(p - s);
  if (prefix_len >= name_out_size) return MORI_ID_BAD;
  memcpy(name_out, s, prefix_len);
  name_out[prefix_len] = '\0';

  if (p == eos) return MORI_ID_ROOT;
  if (*p != '[') return MORI_ID_BAD;
  p++;

  /* Step 5: path parse */
  int count = 0;
  while (1) {
    /* First digit of token: must be 1-9 (rejects empty, leading zero,
       junk, and '\0' since '\0' < '1') */
    if (*p < '1' || *p > '9') return MORI_ID_BAD;
    uint32_t val = (uint32_t)(*p - '0');
    p++;
    while (*p >= '0' && *p <= '9') {
      uint32_t d = (uint32_t)(*p - '0');
      if (val > (uint32_t) INT32_MAX / 10 ||
          (val == (uint32_t) INT32_MAX / 10 &&
           d > (uint32_t) INT32_MAX % 10))
        return MORI_ID_BAD;
      val = val * 10 + d;
      p++;
    }
    if (count >= MORI_MAX_PATH) return MORI_ID_BAD;
    path_out[count++] = (int32_t)(val - 1);  /* convert to 0-based */

    if (*p == ',') { p++; continue; }
    if (*p == ']') { p++; break; }
    return MORI_ID_BAD;
  }

  if (p != eos) return MORI_ID_BAD;  /* trailing junk after ']' */
  *path_len = count;
  return MORI_ID_PATH;
}

// Generic finalizer for mori_owned_tag extptrs (vec / str / view) ------------

/* The embedder release callback (the mori_owned first member of every owned
   struct): fired here or at COW materialization, whichever comes first — the
   NULL store is what makes it once-only. */
static inline void mori_release_once(mori_owned *o) {
  if (o->release != NULL) {
    o->release(o->release_arg);
    o->release = NULL;
  }
}

static void mori_owned_finalizer(SEXP ptr) {
  mori_owned *o = R_ExternalPtrAddr(ptr);
  if (o != NULL) {
    mori_release_once(o);
    free(o);
    R_ClearExternalPtr(ptr);
  }
}

static void mori_root_finalizer(SEXP ptr) {
  mori_root_ctx *ctx = R_ExternalPtrAddr(ptr);
  if (ctx != NULL) {
    free(ctx);
    R_ClearExternalPtr(ptr);
  }
}

static mori_root_ctx *mori_root_from_keeper(SEXP keeper) {
  if (TYPEOF(keeper) != EXTPTRSXP) return NULL;
  if (R_ExternalPtrTag(keeper) == mori_root_tag)
    return (mori_root_ctx *) R_ExternalPtrAddr(keeper);
  if (R_ExternalPtrTag(keeper) != mori_owned_tag) return NULL;
  mori_owned *owned = (mori_owned *) R_ExternalPtrAddr(keeper);
  return owned != NULL ? owned->root_ctx : NULL;
}

SEXP mori_keeper_next(SEXP hop) {
  if (TYPEOF(hop) != EXTPTRSXP) return R_NilValue;
  if (R_ExternalPtrTag(hop) == mori_root_tag) {
    SEXP holder = R_ExternalPtrProtected(hop);
    if (TYPEOF(holder) != VECSXP || XLENGTH(holder) < 1) return R_NilValue;
    return VECTOR_ELT(holder, 0);
  }
  return R_ExternalPtrProtected(hop);
}

// ALTREP atomic vector methods (shared by all 5 types) ------------------------

/*
 * Layout:
 *   data1 = extptr (tag = mori_owned_tag, addr = mori_vec *)
 *           protected value keeps the parent SHM extptr alive (shm_tag for
 *           standalone, parent view for element within an ALTLIST)
 *   data2 = R_NilValue while SHM-backed; regular SEXP after materialization
 */

static R_xlen_t mori_vec_Length(SEXP x) {
  SEXP d2 = R_altrep_data2(x);
  if (d2 != R_NilValue)
    return XLENGTH(d2);
  mori_vec *v = (mori_vec *) R_ExternalPtrAddr(R_altrep_data1(x));
  return v->length;
}

static const void *mori_vec_Dataptr_or_null(SEXP x) {
  SEXP d2 = R_altrep_data2(x);
  if (d2 != R_NilValue)
    return mori_data_ro(d2);
  mori_vec *v = (mori_vec *) R_ExternalPtrAddr(R_altrep_data1(x));
  return v->data;
}

static void *mori_vec_Dataptr(SEXP x, Rboolean writable) {

  SEXP d2 = R_altrep_data2(x);
  mori_vec *v = (mori_vec *) R_ExternalPtrAddr(R_altrep_data1(x));
  if (writable) v->diverged = MORI_DIVERGED_UNKNOWN;
  if (d2 != R_NilValue)
    return writable ? mori_data_ptr(d2) : (void *) mori_data_ro(d2);

  if (!writable)
    return (void *) v->data;

  /* COW: materialize to a regular R vector. Attributes live on the ALTREP
     wrapper x, not on data2 — no method reads data2's attrs, and R's
     ALTREP serialize reapplies ATTRIB(x) on top of the unserialized state. */
  R_xlen_t n = v->length;
  int type = TYPEOF(x);
  SEXP mat = PROTECT(Rf_allocVector(type, n));
  void *p = mori_data_ptr(mat);
  memcpy(p, v->data, (size_t) n * mori_sizeof_elt(type));
  R_set_altrep_data2(x, mat);
  UNPROTECT(1);

  /* the shared pages are dead weight from here — release them early */
  mori_release_once(&v->owned);

  return p;
}

/* Element and range reads straight off the shared pages (data2 once
   materialized): without them R's defaults issue a writable DATAPTR
   request, so the first x[1] would COW-materialize the whole view and fire
   the loan. */
static double mori_real_Elt(SEXP x, R_xlen_t i) {
  SEXP d2 = R_altrep_data2(x);
  if (d2 != R_NilValue) return REAL_ELT(d2, i);
  mori_vec *v = (mori_vec *) R_ExternalPtrAddr(R_altrep_data1(x));
  return ((const double *) v->data)[i];
}

static int mori_integer_Elt(SEXP x, R_xlen_t i) {
  SEXP d2 = R_altrep_data2(x);
  if (d2 != R_NilValue) return INTEGER_ELT(d2, i);
  mori_vec *v = (mori_vec *) R_ExternalPtrAddr(R_altrep_data1(x));
  return ((const int *) v->data)[i];
}

static int mori_logical_Elt(SEXP x, R_xlen_t i) {
  SEXP d2 = R_altrep_data2(x);
  if (d2 != R_NilValue) return LOGICAL_ELT(d2, i);
  mori_vec *v = (mori_vec *) R_ExternalPtrAddr(R_altrep_data1(x));
  return ((const int *) v->data)[i];
}

static Rbyte mori_raw_Elt(SEXP x, R_xlen_t i) {
  SEXP d2 = R_altrep_data2(x);
  if (d2 != R_NilValue) return RAW_ELT(d2, i);
  mori_vec *v = (mori_vec *) R_ExternalPtrAddr(R_altrep_data1(x));
  return ((const Rbyte *) v->data)[i];
}

static Rcomplex mori_complex_Elt(SEXP x, R_xlen_t i) {
  SEXP d2 = R_altrep_data2(x);
  if (d2 != R_NilValue) return COMPLEX_ELT(d2, i);
  mori_vec *v = (mori_vec *) R_ExternalPtrAddr(R_altrep_data1(x));
  return ((const Rcomplex *) v->data)[i];
}

static R_xlen_t mori_vec_region(SEXP x, R_xlen_t i, R_xlen_t n,
                                     void *buf) {
  SEXP d2 = R_altrep_data2(x);
  const size_t elt = mori_sizeof_elt(TYPEOF(x));
  const char *src;
  R_xlen_t len;
  if (d2 != R_NilValue) {
    src = (const char *) mori_data_ro(d2);
    len = XLENGTH(d2);
  } else {
    mori_vec *v = (mori_vec *) R_ExternalPtrAddr(R_altrep_data1(x));
    src = (const char *) v->data;
    len = v->length;
  }
  if (i >= len) return 0;
  const R_xlen_t ncopy = len - i < n ? len - i : n;
  memcpy(buf, src + (size_t) i * elt, (size_t) ncopy * elt);
  return ncopy;
}

static R_xlen_t mori_real_Get_region(SEXP x, R_xlen_t i, R_xlen_t n,
                                          double *buf) {
  return mori_vec_region(x, i, n, buf);
}

static R_xlen_t mori_integer_Get_region(SEXP x, R_xlen_t i, R_xlen_t n,
                                             int *buf) {
  return mori_vec_region(x, i, n, buf);
}

static R_xlen_t mori_logical_Get_region(SEXP x, R_xlen_t i, R_xlen_t n,
                                             int *buf) {
  return mori_vec_region(x, i, n, buf);
}

static R_xlen_t mori_raw_Get_region(SEXP x, R_xlen_t i, R_xlen_t n,
                                         Rbyte *buf) {
  return mori_vec_region(x, i, n, buf);
}

static R_xlen_t mori_complex_Get_region(SEXP x, R_xlen_t i, R_xlen_t n,
                                         Rcomplex *buf) {
  return mori_vec_region(x, i, n, buf);
}

/* `[` gathers straight off the shared pages (data2 once materialized):
   without this hook base R's ExtractSubset falls back to a per-element
   Elt loop. indx arrives normalized by makeSubscript (no negatives or
   zeros); NA and out-of-range yield NA. */
static SEXP mori_vec_Extract_subset(SEXP x, SEXP indx, SEXP call) {
  (void) call;
  SEXP d2 = R_altrep_data2(x);
  const void *src;
  R_xlen_t nx;
  if (d2 != R_NilValue) {
    src = mori_data_ro(d2);
    nx = XLENGTH(d2);
  } else {
    mori_vec *v = (mori_vec *) R_ExternalPtrAddr(R_altrep_data1(x));
    src = v->data;
    nx = v->length;
  }
  const R_xlen_t n = XLENGTH(indx);
  SEXP result = PROTECT(Rf_allocVector(TYPEOF(x), n));
  void *dst = mori_data_ptr(result);

  /* range-test in the double domain, before the cast: casting NaN, Inf or
     a huge value to R_xlen_t is undefined behaviour (NaN fails both
     comparisons, Inf the upper one) */
#define MORI_SUBSET(TYPE, NA_STMT) do { \
    TYPE *out = (TYPE *) dst; \
    const TYPE *s = (const TYPE *) src; \
    if (TYPEOF(indx) == INTSXP) { \
      const int *pi = (const int *) mori_data_ro(indx); \
      for (R_xlen_t i = 0; i < n; i++) { \
        const int ii = pi[i]; \
        if (ii > 0 && ii <= nx) out[i] = s[ii - 1]; else { NA_STMT; } \
      } \
    } else { \
      const double *pd = (const double *) mori_data_ro(indx); \
      const double hi = (double) nx + 1.0; \
      for (R_xlen_t i = 0; i < n; i++) { \
        const double di = pd[i]; \
        if (di > 0 && di < hi) out[i] = s[(R_xlen_t) (di - 1.0)]; else { NA_STMT; } \
      } \
    } \
  } while (0)

  switch (TYPEOF(x)) {
  case REALSXP: MORI_SUBSET(double, out[i] = NA_REAL); break;
  case INTSXP:  /* fall through */
  case LGLSXP:  MORI_SUBSET(int, out[i] = NA_INTEGER); break;
  case RAWSXP:  MORI_SUBSET(Rbyte, out[i] = 0); break;
  case CPLXSXP: MORI_SUBSET(Rcomplex, out[i].r = NA_REAL; out[i].i = NA_REAL); break;
  default: break;
  }
#undef MORI_SUBSET
  UNPROTECT(1);
  return result;
}

SEXP mori_vec_wrap(const void *data, R_xlen_t length, int sexptype,
                   SEXP keeper, mori_release_fn release, void *release_arg) {

  R_altrep_class_t cls;
  switch (sexptype) {
  case REALSXP:  cls = mori_real_class;    break;
  case INTSXP:   cls = mori_integer_class; break;
  case LGLSXP:   cls = mori_logical_class; break;
  case RAWSXP:   cls = mori_raw_class;     break;
  case CPLXSXP:  cls = mori_complex_class; break;
  case MORI_TYPE_INT64: cls = mori_real_class; break;
  default:       Rf_error("mori: unsupported ALTREP type %d", sexptype);
  }

  mori_vec *v = malloc(sizeof(mori_vec));
  if (v == NULL) Rf_error("mori: allocation failure");
  v->owned.release = release;
  v->owned.release_arg = release_arg;
  v->owned.root_ctx = mori_root_from_keeper(keeper);
  v->data = data;
  v->length = length;
  v->index = MORI_INDEX_NONE;
  v->diverged = 0;

  SEXP ptr = PROTECT(R_MakeExternalPtr(v, mori_owned_tag, keeper));
  R_RegisterCFinalizerEx(ptr, mori_owned_finalizer, TRUE);

  SEXP result = PROTECT(R_new_altrep(cls, ptr, R_NilValue));
  /* the single class-application home: covers the SHM_VEC/REF top-level
     read, the identifier walk/resolve path, and MORL leaf reads */
  if (sexptype == MORI_TYPE_INT64)
    Rf_classgets(result, mori_int64_class);
  UNPROTECT(2);
  return result;
}


// ALTSTRING methods -----------------------------------------------------------

/*
 * Layout:
 *   data1 = extptr (tag = mori_owned_tag, addr = mori_str *)
 *           protected value keeps the parent SHM extptr alive (shm_tag for
 *           standalone, parent view for element within an ALTLIST)
 *   data2 = R_NilValue while SHM-backed; regular STRSXP after materialization
 */

typedef struct {
  mori_owned owned;
  const unsigned char *validity;
  const unsigned char *offsets;
  const unsigned char *encoding;
  const unsigned char *data;
  R_xlen_t length;
  int64_t str_bytes;  /* size of the packed string area; bounds each span */
  int32_t index;   /* MORI_INDEX_NONE = standalone, else ALTLIST element */
  int32_t diverged;  /* as mori_vec's */
} mori_str;

_Static_assert(offsetof(mori_str, owned) == 0,
               "string view metadata starts with its release record");

static inline SEXP mori_string_elt_shm(mori_str *s, R_xlen_t i) {
  if (!mori_str_valid(s->validity, (size_t) i)) return NA_STRING;

  int64_t lo, hi;
  memcpy(&lo, s->offsets + 8 * (size_t) i, 8);
  memcpy(&hi, s->offsets + 8 * ((size_t) i + 1), 8);
  unsigned enc = s->encoding[i];

  /* Bounds-check the span against the packed string area before reading;
     a CHARSXP holds at most INT_MAX bytes. */
  if (lo < 0 || hi < lo || hi > s->str_bytes || hi - lo > INT_MAX ||
      enc > CE_BYTES)
    Rf_error("mori: invalid string data");

  return Rf_mkCharLenCE((const char *) (s->data + lo), (int) (hi - lo),
                        (cetype_t) enc);
}

static R_xlen_t mori_string_Length(SEXP x) {
  SEXP d2 = R_altrep_data2(x);
  if (d2 != R_NilValue)
    return XLENGTH(d2);
  mori_str *s = (mori_str *) R_ExternalPtrAddr(R_altrep_data1(x));
  return s->length;
}

static SEXP mori_string_Elt(SEXP x, R_xlen_t i) {
  SEXP d2 = R_altrep_data2(x);
  if (d2 != R_NilValue)
    return STRING_ELT(d2, i);
  mori_str *s = (mori_str *) R_ExternalPtrAddr(R_altrep_data1(x));
  return mori_string_elt_shm(s, i);
}

static const void *mori_string_Dataptr_or_null(SEXP x) {
  SEXP d2 = R_altrep_data2(x);
  if (d2 != R_NilValue)
    return mori_data_ro(d2);
  return NULL;
}

static void *mori_string_Dataptr(SEXP x, Rboolean writable) {
  SEXP d2 = R_altrep_data2(x);
  mori_str *s = (mori_str *) R_ExternalPtrAddr(R_altrep_data1(x));
  if (writable) s->diverged = MORI_DIVERGED_UNKNOWN;
  if (d2 != R_NilValue)
    return (void *) mori_data_ro(d2);

  R_xlen_t n = s->length;
  SEXP mat = PROTECT(Rf_allocVector(STRSXP, n));
  for (R_xlen_t i = 0; i < n; i++)
    SET_STRING_ELT(mat, i, mori_string_elt_shm(s, i));
  R_set_altrep_data2(x, mat);
  UNPROTECT(1);

  mori_release_once(&s->owned);

  return (void *) mori_data_ro(mat);
}

static void mori_string_Set_elt(SEXP x, R_xlen_t i, SEXP v) {
  mori_string_Dataptr(x, TRUE);
  SET_STRING_ELT(R_altrep_data2(x), i, v);
}

static SEXP mori_string_Duplicate(SEXP x, Rboolean deep) {
  (void) deep;
  R_xlen_t n = XLENGTH(x);
  SEXP result = PROTECT(Rf_allocVector(STRSXP, n));
  for (R_xlen_t i = 0; i < n; i++)
    SET_STRING_ELT(result, i, STRING_ELT(x, i));
  DUPLICATE_ATTRIB(result, x);
  UNPROTECT(1);
  return result;
}

/* region_base: points to the string block. data_size: bytes available for
   the block (the caller excludes any trailing attributes) — the sections
   ahead of the string bytes must fit within it, and the remainder is
   recorded as str_bytes to bound each offset span at Elt time. The two end
   offsets are checked here, in O(1); every span is checked as it is read. */
SEXP mori_str_wrap(const unsigned char *region_base, R_xlen_t n,
                   int64_t data_size, SEXP keeper,
                   mori_release_fn release, void *release_arg) {

  /* n bounded by the offsets section alone keeps the geometry overflow-free */
  if (n < 0 || data_size < 0 || n > data_size / 8)
    Rf_error("mori: invalid string data");

  mori_str_geom g = mori_str_geometry((size_t) n);
  if (g.data > (size_t) data_size)
    Rf_error("mori: invalid string data");

  int64_t str_bytes = data_size - (int64_t) g.data, first, last;
  memcpy(&first, region_base + g.offsets, 8);
  memcpy(&last, region_base + g.offsets + 8 * (size_t) n, 8);
  if (first != 0 || last < 0 || last > str_bytes)
    Rf_error("mori: invalid string data");

  mori_str *s = malloc(sizeof(mori_str));
  if (s == NULL) Rf_error("mori: allocation failure");

  s->owned.release = release;
  s->owned.release_arg = release_arg;
  s->owned.root_ctx = mori_root_from_keeper(keeper);
  s->validity = region_base + g.validity;
  s->offsets = region_base + g.offsets;
  s->encoding = region_base + g.encoding;
  s->data = region_base + g.data;
  s->length = n;
  s->str_bytes = str_bytes;
  s->index = MORI_INDEX_NONE;
  s->diverged = 0;

  SEXP ptr = PROTECT(R_MakeExternalPtr(s, mori_owned_tag, keeper));
  R_RegisterCFinalizerEx(ptr, mori_owned_finalizer, TRUE);

  SEXP result = R_new_altrep(mori_string_class, ptr, R_NilValue);
  UNPROTECT(1);
  return result;
}

// Element extraction helper (shared by list Elt and open_path) ----------------

static SEXP mori_unwrap_remote(unsigned char *base, int64_t region_size,
                                    int32_t index, int root);

static SEXP mori_unwrap_element(unsigned char *base, int64_t region_size,
                                int32_t index, SEXP keeper) {

  int root = 0;
  if (TYPEOF(keeper) == EXTPTRSXP && R_ExternalPtrTag(keeper) == mori_owned_tag) {
    mori_list_view *owner = (mori_list_view *) R_ExternalPtrAddr(keeper);
    root = owner != NULL && owner->index == MORI_INDEX_NONE;
  }
  unsigned char *dir = base + MORI_MORL_ENTRY_OFF(index);
  int32_t tag;
  memcpy(&tag, dir + MORI_MORL_SEXPTYPE_OFF, sizeof(tag));
  if ((tag & ~MORI_ELEM_S4) == MORI_TAG_REF)
    return mori_unwrap_remote(base, region_size, index, root);
  /* The remote branch below still covers a peer changing the tag between
     this dispatch and the full entry read. */

  mori_elem entry;
  memcpy(&entry, dir, sizeof(mori_elem));
  int64_t data_offset = entry.data_offset, data_size = entry.data_size;
  int64_t length = entry.length;
  int32_t sexptype = entry.sexptype, attrs_size = entry.attrs_size;
  int s4 = sexptype & MORI_ELEM_S4;
  sexptype &= ~MORI_ELEM_S4;

  if (mori_oob(data_offset, data_size, region_size))
    Rf_error("mori: invalid element data");
  if ((data_offset & 63) != 0)
    Rf_error("mori: invalid element data");   /* entries are 64-aligned */
  /* A remote leaf's attrs_size describes the referenced column as resolved
     — no relation to the local identifier span (the factor case: a 30-byte
     span referencing a leaf with a 200-byte blob) */
  if (attrs_size < 0 ||
      (sexptype != MORI_TAG_REF && attrs_size > data_size))
    Rf_error("mori: invalid element data");

  SEXP result;
  if (sexptype == VECSXP) {
    /* Nested MORL at base+data_offset; attrs live inside child region */
    result = PROTECT(mori_list_wrap(
      base + data_offset, data_size, index, keeper, NULL, NULL
    ));
  } else if (sexptype == STRSXP) {
    result = PROTECT(mori_str_wrap(
      base + data_offset, (R_xlen_t) length, data_size - attrs_size, keeper,
      NULL, NULL
    ));
    ((mori_str *) R_ExternalPtrAddr(R_altrep_data1(result)))->index = index;
  } else if (sexptype == MORI_TAG_REF) {
    result = PROTECT(mori_unwrap_remote(base, region_size, index, root));
  } else if (sexptype != 0) {
    /* The claimed element data must fit within the directory entry's data
       region (minus trailing attributes) */
    size_t elt_size = mori_sizeof_elt(sexptype);
    if (elt_size != 0 &&
        (length < 0 ||
         length > (data_size - attrs_size) / (int64_t) elt_size))
      Rf_error("mori: invalid element data");
    result = PROTECT(mori_vec_wrap(
      base + data_offset, (R_xlen_t) length, sexptype, keeper, NULL, NULL
    ));
    ((mori_vec *) R_ExternalPtrAddr(R_altrep_data1(result)))->index = index;
  } else {
    result = PROTECT(mori_unserialize_shared(
      base + (size_t) data_offset, (size_t) data_size,
      mori_root_from_keeper(keeper)
    ));
  }

  /* A remote leaf skips the local attr restore: its attrs_size describes
     the referenced column, and the resolved view carries its own
     attributes (the S4 tail needs no guard — s4 rejects on a remote leaf) */
  if (attrs_size > 0 && sexptype != 0 && sexptype != VECSXP &&
      sexptype != MORI_TAG_REF) {
    unsigned char *blob;
    int64_t blob_size;
    if (mori_attrs_blob(base, region_size, &index, 1, 0, &blob, &blob_size,
                             NULL) != 0 || blob_size != attrs_size)
      Rf_error("mori: invalid element data");
    SEXP restored = PROTECT(mori_restore_attrs(
      result, blob, (size_t) attrs_size, mori_root_from_keeper(keeper)
    ));
    if (s4) restored = Rf_asS4(restored, TRUE, 0);
    UNPROTECT(2);
    return restored;
  }
  if (s4) result = Rf_asS4(result, TRUE, 0);

  UNPROTECT(1);
  return result;
}

// ALTLIST methods -------------------------------------------------------------

/*
 * Layout:
 *   data1 = extptr (tag = mori_owned_tag, addr = mori_list_view *)
 *           prot: parent extptr (shm_tag for root; parent view for sub-list)
 *   data2 = R_NilValue or cache VECSXP (length n; R_NilValue slot = uncached
 *           or NIL element — re-extracted on cache miss either way). Once the
 *           view is detached it is the value itself: every slot is final and
 *           a NIL slot is a NULL element
 *
 * MORL region layout (same whether root SHM or nested inside a parent):
 *   Bytes 0-3:   uint32_t magic (MORI_MAGIC_LIST, "MORL")
 *   Bytes 4-7:   int32_t  n_elements
 *   Bytes 8-15:  int64_t  attrs_offset
 *   Bytes 16-23: int64_t  attrs_size
 *   Bytes 24-31: reserved (zero) — embedder cross-process state
 *   Bytes 32-35: uint32_t flags (bit 0: S4 object bit)
 *   Bytes 36-39: reserved (zero)
 *   Bytes 40-55: validity pair (int64_t offset, int64_t null count) — set
 *                by a foreign write, else zero
 *   Bytes 56-63: reserved (zero)
 *   Byte 64+:    element directory (32 bytes per element)
 *   Then the element data, each entry's data_offset 64-byte aligned: bare
 *   element bytes (an atomic leaf, int64 as sexptype 32), a string block (a
 *   STRSXP leaf — mori.h, mori_str_geometry), a nested MORL (a VECSXP),
 *   an R_Serialize stream (sexptype 0) or a view identifier (a remote leaf,
 *   sexptype 33); a leaf's attrs blob trails its data (the last attrs_size
 *   bytes of data_size — a remote leaf's attrs_size describes the
 *   referenced column instead).
 */

static SEXP mori_list_extptr(unsigned char *base, int64_t region_size,
                                  int32_t n, int32_t index, SEXP keeper,
                                  mori_root_ctx *ctx) {
  mori_list_view *v = malloc(sizeof(mori_list_view));
  if (v == NULL) Rf_error("mori: allocation failure");
  v->owned.release = NULL;
  v->owned.release_arg = NULL;
  v->owned.root_ctx = ctx;
  v->base = base;
  v->region_size = region_size;
  v->n_elements = n;
  v->index = index;
  v->detached = 0;
  SEXP ptr = R_MakeExternalPtr(v, mori_owned_tag, keeper);
  R_RegisterCFinalizerEx(ptr, mori_owned_finalizer, TRUE);
  return ptr;
}

/* Validate a MORL region and return a freshly allocated owned-tag extptr
   wrapping its mori_list_view. No ALTREP wrapper, no attribute restoration —
   suitable for path-walk intermediates whose ALTLIST view is never observed.
   keeper: parent extptr (shm_tag for root, owned_tag for sub-list).
   out_attrs_offset / out_attrs_size: optional out-params (NULL to skip);
   when non-NULL, populated with the validated attrs locator so the caller
   can avoid re-reading the header.
   Errors cleanly on corrupt input rather than SEGV. */
static SEXP mori_make_extptr(unsigned char *base, int64_t region_size,
                                  int32_t index, SEXP keeper,
                                  int64_t *out_attrs_offset,
                                  int64_t *out_attrs_size) {

  int32_t n;
  int64_t attrs_offset, attrs_size, table[2] = { 0, 0 };
  const int root = index == MORI_INDEX_NONE;
  if (mori_morl_header_read(base, region_size, &n, &attrs_offset,
                                 &attrs_size, root, table) != 0)
    Rf_error("mori: invalid nested list region");

  if (out_attrs_offset != NULL) *out_attrs_offset = attrs_offset;
  if (out_attrs_size != NULL)   *out_attrs_size   = attrs_size;
  if (root && table[0] != 0) {
    SEXP holder = PROTECT(Rf_allocVector(VECSXP, 2));
    SET_VECTOR_ELT(holder, 0, keeper);
    SEXP ctx_ptr = PROTECT(R_MakeExternalPtr(NULL, mori_root_tag, holder));
    R_RegisterCFinalizerEx(ctx_ptr, mori_root_finalizer, TRUE);
    mori_root_ctx *ctx = calloc(1, sizeof(*ctx));
    if (ctx == NULL) Rf_error("mori: allocation failure");
    ctx->stream = base + (size_t) table[0] + MORI_MORL_TABLE_PREFIX_SIZE;
    ctx->size = (size_t) table[1];
    ctx->holder = holder;
    R_SetExternalPtrAddr(ctx_ptr, ctx);
    SEXP ptr = mori_list_extptr(base, region_size, n, index, ctx_ptr, ctx);
    UNPROTECT(2);
    return ptr;
  }
  return mori_list_extptr(base, region_size, n, index, keeper,
                               mori_root_from_keeper(keeper));
}

SEXP mori_list_wrap(unsigned char *base, int64_t region_size, int32_t index,
                    SEXP keeper, mori_release_fn release, void *release_arg) {

  int64_t attrs_offset, attrs_size;
  SEXP ptr = PROTECT(mori_make_extptr(
    base, region_size, index, keeper, &attrs_offset, &attrs_size
  ));
  mori_list_view *v = (mori_list_view *) R_ExternalPtrAddr(ptr);
  v->owned.release = release;
  v->owned.release_arg = release_arg;

  /* Cache is allocated lazily on first Elt access */
  SEXP result = PROTECT(R_new_altrep(mori_list_class, ptr, R_NilValue));

  result = mori_restore_tail(result, base + (size_t) attrs_offset,
                                  (size_t) attrs_size, base, v->owned.root_ctx);

  UNPROTECT(2);
  return result;
}

static R_xlen_t mori_list_Length(SEXP x) {
  mori_list_view *v = (mori_list_view *) R_ExternalPtrAddr(R_altrep_data1(x));
  return v != NULL ? v->n_elements : 0;
}

static SEXP mori_list_Elt(SEXP x, R_xlen_t i) {

  SEXP d1 = R_altrep_data1(x);
  mori_list_view *view = (mori_list_view *) R_ExternalPtrAddr(d1);

  /* Lazy cache allocation. Fresh VECSXP is naturally R_NilValue-filled,
     which serves as the "uncached" sentinel — no init loop needed. We
     don't cache results that are themselves R_NilValue: it's a singleton
     (`mori_unwrap_element`'s only NIL-producing path returns R's one true
     R_NilValue), so re-extracting on a cache miss preserves identity for
     free without needing a separate sentinel. */
  SEXP cache = R_altrep_data2(x);
  if (cache == R_NilValue) {
    cache = PROTECT(Rf_allocVector(VECSXP, view->n_elements));
    R_set_altrep_data2(x, cache);
    UNPROTECT(1);
  }

  SEXP cached = VECTOR_ELT(cache, i);
  if (cached != R_NilValue || view->detached) return cached;

  SEXP result = mori_unwrap_element(view->base, view->region_size,
                                    (int32_t) i, d1);
  if (result != R_NilValue)
    SET_VECTOR_ELT(cache, i, result);
  return result;
}

/* NULL forces R to use Elt() for element access */
static const void *mori_list_Dataptr_or_null(SEXP x) {
  return NULL;
}

/* Full materialization fallback. The release hook is NOT fired here,
   unlike the leaf-vector materializations: extracted element views keep
   referencing the region's pages through their own keeper chains, so the
   pages stay in use while the list view or its elements live — the
   release fires at the finalizer only. A writable request detaches the
   view, and only once every element has unwrapped: a fill that raises
   part-way must leave the unfilled slots reading the region. */
static void *mori_list_Dataptr(SEXP x, Rboolean writable) {
  mori_list_view *view =
    (mori_list_view *) R_ExternalPtrAddr(R_altrep_data1(x));
  R_xlen_t n = mori_list_Length(x);
  if (view == NULL || !view->detached) {
    for (R_xlen_t i = 0; i < n; i++)
      mori_list_Elt(x, i);
    if (R_altrep_data2(x) == R_NilValue) {
      SEXP cache = PROTECT(Rf_allocVector(VECSXP, n));
      R_set_altrep_data2(x, cache);
      UNPROTECT(1);
    }
    if (writable && view != NULL) view->detached = 1;
  }
  SEXP d2 = R_altrep_data2(x);
  return writable ? mori_data_ptr(d2) : (void *) mori_data_ro(d2);
}

static void mori_list_Set_elt(SEXP x, R_xlen_t i, SEXP v) {
  mori_list_Dataptr(x, TRUE);
  SET_VECTOR_ELT(R_altrep_data2(x), i, v);
}

/* COW: modification produces a regular list */
static SEXP mori_list_Duplicate(SEXP x, Rboolean deep) {
  R_xlen_t n = mori_list_Length(x);
  SEXP result = PROTECT(Rf_allocVector(VECSXP, n));
  for (R_xlen_t i = 0; i < n; i++) {
    SEXP elt = mori_list_Elt(x, i);
    SET_VECTOR_ELT(result, i, deep ? Rf_duplicate(elt) : elt);
  }
  DUPLICATE_ATTRIB(result, x);
  UNPROTECT(1);
  return result;
}

static SEXP mori_dispatch_by_magic(SEXP shm_ptr, const char *err_name);

// SHM extptr finalizers ------------------------------------------------------

/* The name (POSIX) / creator handle (Windows) is released independently
   by mori_host_finalizer on the chained host_tag extptr — so a consumer
   keeps reading after the host is GC'd. */
void mori_shm_finalizer(SEXP ptr) {
  mori_shm *shm = (mori_shm *) R_ExternalPtrAddr(ptr);
  if (shm != NULL) {
    mori_shm_close_heap(shm, 0);
    R_ClearExternalPtr(ptr);
  }
}

void mori_host_finalizer(SEXP ptr) {
  mori_shm *shm = (mori_shm *) R_ExternalPtrAddr(ptr);
  if (shm != NULL) {
    mori_shm_host_release(shm);
    free(shm);
    R_ClearExternalPtr(ptr);
  }
}

// SHM keeper wrappers: transfer heap mori_shm ownership to R -----------------

/* Consumer-side: single shm_tag extptr with munmap-only finalizer. Takes
   ownership of shm; the returned SEXP's finalizer frees it on GC. */
static SEXP mori_shm_wrap_consumer(mori_shm *shm) {
  SEXP ptr = R_MakeExternalPtr(shm, mori_shm_tag, R_NilValue);
  R_RegisterCFinalizerEx(ptr, mori_shm_finalizer, TRUE);
  return ptr;
}

/* Producer-side: shm_tag extptr (munmap finalizer) chained to a host_tag
   extptr (unlink / CloseHandle finalizer) via its protected slot. Takes
   ownership of shm. The host copy gets the name / Windows handle; shm
   keeps only the mapping, so munmap and unlink fire independently. */
static SEXP mori_shm_wrap_producer(mori_shm *shm) {

  SEXP host_ptr = PROTECT(R_MakeExternalPtr(NULL, mori_host_tag,
                                            R_NilValue));
  R_RegisterCFinalizerEx(host_ptr, mori_host_finalizer, TRUE);
  SEXP shm_ptr = PROTECT(R_MakeExternalPtr(NULL, mori_shm_tag, host_ptr));
  R_RegisterCFinalizerEx(shm_ptr, mori_shm_finalizer, TRUE);

  mori_shm *host = malloc(sizeof(mori_shm));
  if (host == NULL) Rf_error("mori: allocation failure");
  memcpy(host, shm, sizeof(mori_shm));
  host->addr = NULL;
  host->size = 0;
#ifdef _WIN32
  shm->handle = NULL;
#endif
  R_SetExternalPtrAddr(host_ptr, host);
  R_SetExternalPtrAddr(shm_ptr, shm);

  UNPROTECT(2);
  return shm_ptr;
}

static SEXP mori_make_result(mori_shm *shm, SEXP *anchor, int *wrapped) {
  SEXP shm_ptr = PROTECT(mori_shm_wrap_producer(shm));
  R_PreserveObject(shm_ptr);
  *anchor = shm_ptr;
  *wrapped = 1;
#ifdef MORI_TEST_HOOKS
  if (mori_test_view_mode() == MORI_TEST_VIEW_FAIL_WRAP)
    Rf_error("mizu test: result ownership transfer unwind");
#endif
  SEXP result = mori_dispatch_by_magic(shm_ptr, NULL);
#ifdef MORI_TEST_HOOKS
  if (mori_test_view_mode() == MORI_TEST_VIEW_FAIL_RESULT)
    Rf_error("mizu test: allocated result unwind");
#endif
  UNPROTECT(1);
  return result;
}

// Consumer-mapping cache (identifier resolve paths) -----------------------------

/* The wire-resolve paths (the ALTREP Unserialize methods) dedupe consumer
   mappings per region name: a payload carrying many references to few
   regions would otherwise multiply mappings on the receiver (Linux caps a
   process's VMA count — enough nested references against stock limits wedge
   the resolve with ENOMEM). Process-global, not per-handle: R_Unserialize's
   ALTREP method gets (class_info, state) only — no handle rides the resolve.
   Sound because the protocol separates the concerns: mappings are per-region
   (shared here), refcounts per-view (each resolve fires the resolve hook and
   each view adds/subs its own count on the shared base). Eviction never
   unmaps: a live view pins the cached wrap through its keeper chain, so
   eviction only drops the cache's reference. One behavioral caveat: a cached
   mapping resolves a name whose region was since unlinked (a forged/stale
   identifier then reads stale-but-valid pages instead of erroring "not
   found") — unreachable in-protocol, where the sender's keeper pins the
   region through the read. */
static SEXP mori_cache_wraps;  /* VECSXP(MORI_CACHE_MAX), borrowed:
                                       rooted by the embedder for the session */
static char mori_cache_names[MORI_CACHE_MAX][MORI_NAME_MAX];
static uint8_t mori_cache_len[MORI_CACHE_MAX];   /* 0 = empty slot */
static uint64_t mori_cache_stamp[MORI_CACHE_MAX];
static uint64_t mori_cache_tick;

/* The name-keyed lookup: the wrap SEXP on a hit (stamp bumped), R_NilValue
   on a miss or a finalized entry (the caller re-opens and re-stores). A
   forked child inherits the entries — the mappings are its own; an entry
   finalized before the fork reads as a miss and reopens. */
static SEXP mori_cache_find(const char *name, size_t len) {
  for (int i = 0; i < MORI_CACHE_MAX; i++)
    if (mori_cache_len[i] == len &&
        memcmp(mori_cache_names[i], name, len) == 0) {
      SEXP wrap = VECTOR_ELT(mori_cache_wraps, i);
      if (R_ExternalPtrAddr(wrap) == NULL) return R_NilValue;  /* finalized */
      mori_cache_stamp[i] = ++mori_cache_tick;
      return wrap;
    }
  return R_NilValue;
}

static void mori_cache_store(const char *name, size_t len, SEXP wrap) {
  int slot = 0;
  for (int i = 0; i < MORI_CACHE_MAX; i++) {
    if (mori_cache_len[i] == 0) {
      slot = i;
      break;
    }
    if (mori_cache_stamp[i] < mori_cache_stamp[slot]) slot = i;
  }
  SET_VECTOR_ELT(mori_cache_wraps, slot, wrap);  /* the evicted LRU drops to GC */
  memcpy(mori_cache_names[slot], name, len);
  mori_cache_len[slot] = (uint8_t) len;
  mori_cache_stamp[slot] = ++mori_cache_tick;
}

/* The single home of the resolve paths' consumer open: cache consult, then
   the embedder's open hook or the default fully-RO open, wrapped and cached.
   The resolve hook is the call sites', fired per resolve (the counted add
   belongs to the view, not the mapping) — never inside this miss branch, or
   a cache hit would skip it. Returns the wrap UNPROTECTED — the caller
   PROTECTs (nothing allocates between). The _or_null form lets the caller
   shape the gone-region error (the remote-leaf reader's decline). */
static SEXP mori_open_consumer_or_null(const char *name) {
  size_t len = strlen(name);
  SEXP wrap = mori_cache_find(name, len);
  if (wrap != R_NilValue) return wrap;
  mori_shm *shm = mori_open_hook != NULL ?
    mori_open_hook(name) : mori_shm_open_heap(name);
  if (shm == NULL) return R_NilValue;
  wrap = mori_shm_wrap_consumer(shm);
  mori_cache_store(name, len, wrap);
  return wrap;
}

static SEXP mori_open_consumer(const char *name) {
  SEXP wrap = mori_open_consumer_or_null(name);
  if (wrap == R_NilValue)
    Rf_error("mori: shared memory region not found: '%s'", name);
  return wrap;
}

// String write helper (shared by standalone and list paths) -------------------

/* Returns total bytes written (including alignment padding). Every
   section is written in full — validity starts all-present with NA bits
   cleared in the loop, offsets one running store per element (the
   geometry 64-byte aligns the section, so the cast is safe), encoding
   one bulk fill on the foreign path (the gate has already excluded
   latin1/bytes; UTF-8 marks and validated ASCII both read correctly as
   UTF-8, and the foreign reader skips its native-mark validation
   defense) against per-element marks same-language (the wire contract
   pins them) — the inter-section alignment gaps are never written and
   carry nothing a reader consults (every access is geometry-keyed). */
_Static_assert(MORI_HEADER_SIZE % _Alignof(int64_t) == 0 &&
               MORI_ALIGN64(MORI_MORL_ENTRY_OFF(1)) %
               _Alignof(int64_t) == 0 &&
               MORI_MORS_OFFSETS_OFF(0) % _Alignof(int64_t) == 0 &&
               MORI_MORS_OFFSETS_OFF(1) % _Alignof(int64_t) == 0,
               "string offset stores keep their int64 alignment");
static size_t mori_write_strings(unsigned char *dest, size_t capacity,
                                      SEXP x, int foreign) {
  MORI_ASSERT(((uintptr_t) dest & (MORI_HEADER_SIZE - 1)) == 0);
  R_xlen_t n = XLENGTH(x);
  mori_str_geom g;
  if (!mori_str_geometry_checked((size_t) n, &g))
    Rf_error("mori: string layout geometry overflow");
  mori_need(capacity, 0, g.data);
  unsigned char *validity = dest + g.validity;
  int64_t *offsets = (int64_t *) (dest + g.offsets);
  unsigned char *encoding = dest + g.encoding;
  unsigned char *data = dest + g.data;

  memset(validity, 0xFF, (size_t) n / 8 + ((n & 7) != 0));
  if (foreign) memset(encoding, CE_UTF8, (size_t) n);
  offsets[0] = 0;

  const SEXP *elts = mori_str_base(x);
  size_t cur = 0;
  for (R_xlen_t i = 0; i < n; i++) {
    SEXP elt = mori_str_elt(x, i, elts);
    if (elt == NA_STRING) {
      validity[i >> 3] &= (unsigned char) ~(1u << (i & 7));
      encoding[i] = 0;
    } else {
      size_t slen = (size_t) LENGTH(elt);
      if (cur > INT64_MAX || slen > (size_t) INT64_MAX - cur)
        Rf_error("mori: string layout geometry overflow");
      mori_need(capacity, g.data + cur, slen);
      memcpy(data + cur, CHAR(elt), slen);
      cur += slen;
      if (!foreign) encoding[i] = (unsigned char) Rf_getCharCE(elt);
    }
    offsets[i + 1] = (int64_t) cur;
  }

  size_t total = g.data + cur;
#ifdef MORI_TEST_HOOKS
  if (mori_test_view_mode() == MORI_TEST_VIEW_SHORT_STRINGS && cur > 0)
    total--;
#endif
  return total;
}

static size_t mori_string_data_size(SEXP x) {
  R_xlen_t n = XLENGTH(x);
  mori_str_geom g;
  if (!mori_str_geometry_checked((size_t) n, &g)) return 0;
  const SEXP *base = mori_str_base(x);
  size_t str_bytes = 0;
  for (R_xlen_t i = 0; i < n; i++) {
    SEXP elt = mori_str_elt(x, i, base);
    if (elt != NA_STRING &&
        !mori_size_add(str_bytes, (size_t) LENGTH(elt), &str_bytes))
      return 0;
  }
  size_t total;
  return mori_size_add(g.data, str_bytes, &total) ? total : 0;
}

// .Call entry points: host-side SHM creation ---------------------------------

// Recursive size/write helpers for nested list regions -----------------------

/* The pre-measured string-leaf sums' cursor (the pre-measured size pass):
   one consumption per STRSXP leaf, in the tree's pre-order. NULL walks
   the leaves itself. */
typedef struct {
  const size_t *p;
  size_t left;
} mori_sump;

static size_t mori_nested_size(SEXP x, int *ok, void *shared, int foreign,
                                    mori_sump *sp,
                                    mori_layout_plan *plan);
static size_t mori_nested_write(unsigned char *base, size_t capacity,
                                     SEXP x, int foreign, int clear_header,
                                     mori_layout_plan *plan);
static int mori_ref_descriptor(SEXP elt, SEXP id, int64_t *length,
                                    int64_t *attrs, int *na_free);

/* Total bytes occupied by a MORL region for VECSXP x, including header,
   directory, elements (recursing into VECSXP/LISTSXP children), trailing
   attrs, and all 64-byte alignment padding. Caller passes a VECSXP; any
   LISTSXP children are coerced locally during recursion. The foreign
   staging mode adds the validity tail's reserve (the write spends it
   only where NAs are present, so the write returns at most this).
   ok is NULL on the host path. When non-NULL (the embedder layout oracle),
   each node is vetted before sizing and the first rejection sets *ok = 0 and
   bails out with return 0: an ALTREP node that is neither a view
   nor directly readable with no keeper chain (mori_altrep_readable)
   would materialize through DATAPTR_RO at write or duplicate a wire
   identity (a compact 1:1e8 becomes an 800 MB memcpy). The foreign mode
   relaxes this: the foreign filter has already vetted the tree, and the
   write copies any atomic ALTREP through *_GET_REGION. */
static size_t mori_nested_size(SEXP x, int *ok, void *shared, int foreign,
                                    mori_sump *sp,
                                    mori_layout_plan *plan) {

  R_CheckStack();   /* deep trees must raise here, not segfault below */
  R_xlen_t n = XLENGTH(x);
  size_t total, valid_reserve = 0;
  if ((uint64_t) n > INT32_MAX ||
      !mori_size_mul((size_t) n, MORI_MORL_ENTRY_SIZE, &total) ||
      !mori_size_add(MORI_HEADER_SIZE, total, &total) ||
      !mori_size_align(total, &total)) {
    if (ok != NULL) *ok = 0;
    return 0;
  }
  int any_na_atomic = 0;
  int any_remote = 0;

  for (R_xlen_t i = 0; i < n; i++) {
    SEXP elt = VECTOR_ELT(x, i);
    int serialized = 0;

    if (ok != NULL && !foreign) {
      if (ALTREP(elt) && !mori_view_check(elt) && !mori_altrep_readable(elt)) {
        if (!serialized) { *ok = 0; return 0; }
      }
    }

    int type = TYPEOF(elt);
    size_t elt_size;

    if (mori_refable(elt)) {
      SEXP id = PROTECT(mori_remote_id(elt));
      if (id != R_NilValue) {
        elt_size = (size_t) LENGTH(STRING_ELT(id, 0));
        any_remote = 1;
      } else {
        if (ok != NULL) { *ok = 0; UNPROTECT(1); return 0; }
        elt_size = shared != NULL ? mori_serialize_count_shared(elt, shared) :
          mori_serialize_count(elt);
      }
      UNPROTECT(1);
    } else if (!serialized &&
               (type == VECSXP || (type == LISTSXP && !Rf_isS4(elt)))) {
      SEXP coerced = (type == LISTSXP) ? Rf_coerceVector(elt, VECSXP) : elt;
      PROTECT(coerced);
      elt_size = mori_nested_size(coerced, ok, shared, foreign, sp, plan);
      UNPROTECT(1);
      if ((ok != NULL && !*ok) || elt_size == 0) return 0;
    } else if (!serialized && mori_shm_eligible(type)) {
      int int64 = mori_int64_leaf(elt, type);
      size_t raw_size;
      if (type == STRSXP) {
        if (sp != NULL) {
          if (sp->left == 0) { if (ok != NULL) *ok = 0; return 0; }
          raw_size = *sp->p++;
          sp->left--;
        } else {
          raw_size = mori_string_data_size(elt);
        }
        if (raw_size == 0) { if (ok != NULL) *ok = 0; return 0; }
      } else if (!mori_size_mul((size_t) XLENGTH(elt),
                                     mori_sizeof_elt(type), &raw_size)) {
        if (ok != NULL) *ok = 0;
        return 0;
      }
      SEXP elt_attrs = PROTECT(mori_get_attrs_for_serialize(elt));
      size_t attrs_size = 0;
      if (mori_layout_has_attrs(elt_attrs, int64))
        attrs_size = mori_attrs_size(elt, elt_attrs, ok, shared, plan);
      UNPROTECT(1);
      if (ok != NULL && !*ok) return 0;
      if (attrs_size > INT32_MAX ||
          !mori_size_add(raw_size, attrs_size, &elt_size)) {
        if (ok != NULL) *ok = 0;
        return 0;
      }
      if (foreign && type != STRSXP && type != RAWSXP) {
        size_t bitmap = (size_t) XLENGTH(elt) / 8 +
          ((XLENGTH(elt) & 7) != 0);
        any_na_atomic = 1;
        if (!mori_size_add(valid_reserve, 63, &valid_reserve) ||
            !mori_size_add(valid_reserve, bitmap, &valid_reserve)) {
          if (ok != NULL) *ok = 0;
          return 0;
        }
      }
    } else {
      elt_size = 0;
      if (shared != NULL)
        elt_size = mori_serialize_count_shared(elt, shared);
      if (elt_size == 0) {
        if (shared != NULL) {
          if (ok != NULL) *ok = 0;
          return 0;
        }
        elt_size = mori_serialize_count(elt);
      }
    }

    size_t aligned;
    if (elt_size > INT64_MAX || !mori_size_align(elt_size, &aligned) ||
        !mori_size_add(total, aligned, &total)) {
      if (ok != NULL) *ok = 0;
      return 0;
    }
  }

  SEXP attrs = PROTECT(mori_get_attrs_for_serialize(x));
  size_t attrs_size = (attrs != R_NilValue) ?
    mori_attrs_size(x, attrs, ok, shared, plan) : 0;
  UNPROTECT(1);
  if (ok != NULL && !*ok) return 0;
  size_t aligned;
  if (attrs_size > INT64_MAX || !mori_size_align(attrs_size, &aligned) ||
      !mori_size_add(total, aligned, &total)) {
    if (ok != NULL) *ok = 0;
    return 0;
  }
  if (foreign && (any_na_atomic || any_remote)) {
    size_t table;
    if (!mori_size_mul((size_t) n, 16, &table) ||
        !mori_size_add(valid_reserve, 63, &valid_reserve) ||
        !mori_size_add(valid_reserve, table, &valid_reserve) ||
        !mori_size_add(total, valid_reserve, &total) ||
        total > INT64_MAX) {
      if (ok != NULL) *ok = 0;
      return 0;
    }
  }
  return total <= INT64_MAX ? total : 0;
}

/* Returns total bytes written (mori_nested_size(x) exactly when
   foreign == 0; at most it in the foreign staging mode, the difference the
   clean leaves' unspent validity bytes). A plan supplies each attribute
   blob's recorded size; string and serialized leaves report their own. */
static size_t mori_nested_write(unsigned char *base, size_t capacity,
                                     SEXP x, int foreign, int clear_header,
                                     mori_layout_plan *plan) {

  R_CheckStack();
  R_xlen_t n = XLENGTH(x);
  size_t cur;
  if ((uint64_t) n > INT32_MAX ||
      !mori_size_mul((size_t) n, MORI_MORL_ENTRY_SIZE, &cur) ||
      !mori_size_add(MORI_HEADER_SIZE, cur, &cur) ||
      !mori_size_align(cur, &cur))
    Rf_error("mori: list layout geometry overflow");
  mori_need(capacity, 0, cur);

  /* Nested headers always clear here. A staged root's band was cleared by
     its zc checkout; direct roots retain the self-clearing contract. */
  if (clear_header)
    mori_fill(base, capacity, MORI_ZC_REFCOUNT_OFF, 0,
                   MORI_HEADER_SIZE - MORI_ZC_REFCOUNT_OFF);
  uint32_t flags = Rf_isS4(x) ? MORI_FLAG_S4 : 0u;
  mori_put(base, capacity, MORI_FLAGS_OFF, &flags, 4);
  Rbyte *remote_claims = NULL;

  for (R_xlen_t i = 0; i < n; i++) {
    SEXP elt = VECTOR_ELT(x, i);
    int is_remote = 0, serialized = 0;
    int type = TYPEOF(elt);
    mori_elem entry;
    entry.data_offset = (int64_t) cur;

    if (mori_refable(elt)) {
      SEXP id = PROTECT(mori_remote_id(elt));
      int64_t rlength = 0, rattrs = 0;
      int rna_free = 0;
      if (id != R_NilValue) {
        if (mori_ref_descriptor(elt, id, &rlength, &rattrs,
                                     &rna_free) != 0) {
          UNPROTECT(1);
          Rf_error("mori: a view's identifier no longer resolves its region");
        }
        size_t len = (size_t) LENGTH(STRING_ELT(id, 0));
        mori_put(base, capacity, cur, CHAR(STRING_ELT(id, 0)), len);
        entry.sexptype = MORI_TAG_REF;
        entry.attrs_size = (int32_t) rattrs;
        entry.length = rlength;
        entry.data_size = (int64_t) len;
        if (foreign) {
          if (remote_claims == NULL)
            remote_claims = (Rbyte *) R_alloc(n, 1);
          remote_claims[i] = (Rbyte) rna_free;
        }
        mori_emit(elt);
        is_remote = 1;
      } else {
        serialized = 1;
      }
      UNPROTECT(1);
    }

    if (is_remote) {
      cur = mori_write_advance(cur, (size_t) entry.data_size, capacity);
    } else if (!serialized &&
               (type == VECSXP || (type == LISTSXP && !Rf_isS4(elt)))) {
      SEXP coerced = (type == LISTSXP) ? Rf_coerceVector(elt, VECSXP) : elt;
      PROTECT(coerced);
      size_t written = mori_nested_write(base + cur, capacity - cur,
                                              coerced, foreign, 1, plan);
      entry.sexptype = VECSXP;
      entry.attrs_size = 0;
      entry.length = (int64_t) XLENGTH(coerced);
      entry.data_size = (int64_t) written;
      UNPROTECT(1);
      cur = mori_write_advance(cur, written, capacity);
    } else if (!serialized && mori_shm_eligible(type)) {
      int int64 = mori_int64_leaf(elt, type);
      SEXP elt_attrs = PROTECT(mori_get_attrs_for_serialize(elt));
      size_t raw_size, attrs_size = 0;

      if (type == STRSXP) {
        raw_size = mori_write_strings(base + cur, capacity - cur, elt,
                                           foreign);
      } else {
        if (!mori_size_mul((size_t) XLENGTH(elt),
                                mori_sizeof_elt(type), &raw_size))
          Rf_error("mori: atomic layout geometry overflow");
        mori_need(capacity, cur, raw_size);
        if (ALTREP(elt) && DATAPTR_OR_NULL(elt) == NULL) {
          switch (type) {
          case LGLSXP:
          case INTSXP:
            INTEGER_GET_REGION(elt, 0, XLENGTH(elt), (int *) (base + cur));
            break;
          case REALSXP:
            REAL_GET_REGION(elt, 0, XLENGTH(elt), (double *) (base + cur));
            break;
          case CPLXSXP:
            COMPLEX_GET_REGION(elt, 0, XLENGTH(elt), (Rcomplex *) (base + cur));
            break;
          default:
            RAW_GET_REGION(elt, 0, XLENGTH(elt), (Rbyte *) (base + cur));
            break;
          }
        } else {
          memcpy(base + cur, mori_data_ro(elt), raw_size);
        }
      }
      if (mori_layout_has_attrs(elt_attrs, int64))
        attrs_size = mori_attrs_write(base + cur + raw_size,
                                           capacity - cur - raw_size,
                                           elt, elt_attrs, plan);
      if (attrs_size > INT32_MAX)
        Rf_error("mori: attribute blob is too large");

      entry.sexptype = mori_layout_type(type, int64) |
        (Rf_isS4(elt) ? MORI_ELEM_S4 : 0);
      entry.attrs_size = (int32_t) attrs_size;
      entry.length = (int64_t) XLENGTH(elt);
      size_t data_size;
      if (!mori_size_add(raw_size, attrs_size, &data_size) ||
          data_size > INT64_MAX)
        Rf_error("mori: list leaf geometry overflow");
      entry.data_size = (int64_t) data_size;

      UNPROTECT(1);
      cur = mori_write_advance(cur, data_size, capacity);
    } else {
      size_t elt_size = plan != NULL && plan->table_size != 0 ?
        mori_serialize_into_shared(base + cur, capacity - cur, elt,
                                        &plan->refs) :
        mori_serialize_into(base + cur, capacity - cur, elt);
      if (elt_size > INT64_MAX)
        Rf_error("mori: serialized leaf is too large");
      entry.sexptype = 0;
      entry.attrs_size = 0;
      entry.length = 0;
      entry.data_size = (int64_t) elt_size;
      cur = mori_write_advance(cur, elt_size, capacity);
    }

    mori_put(base, capacity, MORI_MORL_ENTRY_OFF(i), &entry,
                  sizeof(mori_elem));
  }

  SEXP list_attrs = PROTECT(mori_get_attrs_for_serialize(x));
  int64_t attrs_offset = (int64_t) cur;
  size_t attrs_size = 0;
  if (list_attrs != R_NilValue)
    attrs_size = mori_attrs_write(base + cur, capacity - cur, x,
                                       list_attrs, plan);
  cur = mori_write_advance(cur, attrs_size, capacity);
  UNPROTECT(1);

  if (foreign) {
    /* The validity tail: a bitmap per NA-capable atomic leaf, built from
       the just-written data and spent only where NAs are present, then
       the n-entry table — a clean run collapses to the header's
       known-NA-free and no tail bytes, but only when every remote leaf
       claims known-NA-free too (the header never speaks for a remote
       column: no bitmap and no count from one). */
    size_t table_size;
    if (!mori_size_mul((size_t) n, 16, &table_size))
      Rf_error("mori: validity table geometry overflow");
    int64_t *tab = (int64_t *) malloc(table_size != 0 ? table_size : 1);
    if (tab == NULL) Rf_error("mori: allocation failure");
    int64_t total_nulls = 0;
    int any_remote_unknown = 0;
    for (R_xlen_t i = 0; i < n; i++) {
      mori_elem entry;
      memcpy(&entry, base + MORI_MORL_ENTRY_OFF(i),
             sizeof(mori_elem));
      int32_t tag = entry.sexptype & ~MORI_ELEM_S4;
      if (tag == MORI_TAG_REF) {
        MORI_ASSERT(remote_claims != NULL);
        const int64_t claim = remote_claims[i] ?
          MORI_VALID_NA_FREE : MORI_VALID_ABSENT;
        tab[2 * i] = MORI_VALID_ABSENT;
        tab[2 * i + 1] = claim;
        if (claim != MORI_VALID_NA_FREE) any_remote_unknown = 1;
        continue;
      }
      if (mori_sizeof_elt(tag) == 0) {
        tab[2 * i] = MORI_VALID_ABSENT;
        tab[2 * i + 1] = MORI_VALID_ABSENT;
        continue;
      }
      if (tag == RAWSXP) {
        tab[2 * i] = MORI_VALID_ABSENT;
        tab[2 * i + 1] = MORI_VALID_NA_FREE;
        continue;
      }
      size_t off;
      if (!mori_size_align(cur, &off)) {
        free(tab);
        Rf_error("mori: validity geometry overflow");
      }
      const size_t bitmap = (size_t) entry.length / 8 +
        ((entry.length & 7) != 0);
      if (off > capacity || bitmap > capacity - off) {
        free(tab);
        Rf_error("mori: layout write exceeds destination capacity");
      }
      int64_t nulls = (int64_t) mori_na_build(
        tag, base + off, base + entry.data_offset, (uint64_t) entry.length, 0);
      if (nulls > 0) {
        tab[2 * i] = (int64_t) off;
        tab[2 * i + 1] = nulls;
        if (nulls > INT64_MAX - total_nulls) {
          free(tab);
          Rf_error("mori: validity count overflow");
        }
        total_nulls += nulls;
        if (!mori_size_add(off, bitmap, &cur)) {
          free(tab);
          Rf_error("mori: validity geometry overflow");
        }
      } else {
        tab[2 * i] = MORI_VALID_ABSENT;
        tab[2 * i + 1] = MORI_VALID_NA_FREE;
      }
    }
    if (total_nulls > 0 || any_remote_unknown) {
      size_t tab_off;
      if (!mori_size_align(cur, &tab_off)) {
        free(tab);
        Rf_error("mori: validity table geometry overflow");
      }
      if (tab_off > capacity || table_size > capacity - tab_off) {
        free(tab);
        Rf_error("mori: layout write exceeds destination capacity");
      }
      memcpy(base + tab_off, tab, table_size);
      mori_morh_validity_set(base, (int64_t) tab_off, total_nulls);
      if (!mori_size_add(tab_off, table_size, &cur)) {
        free(tab);
        Rf_error("mori: validity table geometry overflow");
      }
    } else {
      mori_morh_validity_set(base, MORI_VALID_ABSENT, MORI_VALID_NA_FREE);
    }
    free(tab);
  }

  uint32_t magic = MORI_MAGIC_LIST;
  int32_t n32 = (int32_t) n;
  int64_t as64 = (int64_t) attrs_size;
  mori_put(base, capacity, 0, &magic, 4);
  mori_put(base, capacity, MORI_MORL_COUNT_OFF, &n32, 4);
  mori_put(base, capacity, MORI_MORL_ATTRS_OFF, &attrs_offset, 8);
  mori_put(base, capacity, MORI_MORL_ATTRS_SIZE_OFF, &as64, 8);

  return cur;
}

static void mori_format_bytes(size_t n, char *buf, size_t buflen) {
  static const char *unit[] = {"bytes", "KB", "MB", "GB", "TB", "PB"};
  if (n < 1024) {
    snprintf(buf, buflen, "%llu bytes", (unsigned long long) n);
    return;
  }
  double v = (double) n;
  int u = 0;
  while (v >= 1024.0 && u < 5) {
    v /= 1024.0;
    u++;
  }
  snprintf(buf, buflen, "%.1f %s", v, unit[u]);
}

static void mori_shm_create_failed(int category, size_t requested) {
  char sizebuf[32];
  const char *summary, *hint;
  mori_format_bytes(requested, sizebuf, sizeof(sizebuf));
  mori_err_describe(category, &summary, &hint);
  Rf_error("mori: cannot create region (requested %s): %s%s%s",
           sizebuf, summary, hint[0] != '\0' ? ". " : "", hint);
}

/* MORH layout size: 64-byte header + data + attrs, plus the foreign
   staging mode's validity reserve (the write spends the bitmap bytes
   only when NAs are present, so the write returns at most this). */
static size_t morh_size(SEXP x, int foreign, mori_layout_plan *plan) {
  size_t data_size, total;
  if (!mori_size_mul((size_t) XLENGTH(x),
                          mori_sizeof_elt(TYPEOF(x)), &data_size) ||
      !mori_size_add(MORI_HEADER_SIZE, data_size, &total))
    return 0;
  if (!mori_int64_leaf(x, TYPEOF(x))) {
    SEXP attrs = PROTECT(mori_get_attrs_for_serialize(x));
    if (attrs != R_NilValue &&
        !mori_size_add(total, mori_attrs_size(x, attrs, NULL, NULL, plan), &total)) {
      UNPROTECT(1);
      return 0;
    }
    UNPROTECT(1);
  }
  if (foreign && TYPEOF(x) != RAWSXP) {
    size_t bitmap = (size_t) XLENGTH(x) / 8 + ((XLENGTH(x) & 7) != 0);
    if (!mori_size_align(total, &total) ||
        !mori_size_add(total, bitmap, &total))
      return 0;
  }
  return total <= INT64_MAX ? total : 0;
}

/* MORH write: header (reserved bytes zeroed) + bare data + attrs, then
   the foreign staging mode's validity section — the bitmap built from
   the just-written data, spent only when NAs are present (a clean vector
   stamps known-NA-free); the returned total is the actual bytes used.
   Header fields are written last, once the counted attr write reports
   its size. An ALTREP with no readable pointer (a top-level ALTREP
   atomic admitted on a foreign handle, zc.c's baseline) copies through
   *_GET_REGION — never expanded on the sender. */
static size_t morh_write(unsigned char *base, size_t capacity, SEXP x,
                         int foreign, int clear_header,
                         mori_layout_plan *plan) {

  int type = TYPEOF(x);
  int int64 = mori_int64_leaf(x, type);
  R_xlen_t n = XLENGTH(x);
  size_t data_size, body_size;
  if (!mori_size_mul((size_t) n, mori_sizeof_elt(type), &data_size) ||
      !mori_size_add(MORI_HEADER_SIZE, data_size, &body_size))
    Rf_error("mori: atomic layout geometry overflow");
  mori_need(capacity, 0, body_size);

  if (clear_header)
    mori_fill(base, capacity, 0, 0, MORI_HEADER_SIZE);
  if (ALTREP(x) && DATAPTR_OR_NULL(x) == NULL) {
    switch (type) {
    case LGLSXP:
    case INTSXP:
      INTEGER_GET_REGION(x, 0, n, (int *) (base + MORI_HEADER_SIZE));
      break;
    case REALSXP:
      REAL_GET_REGION(x, 0, n, (double *) (base + MORI_HEADER_SIZE));
      break;
    case CPLXSXP:
      COMPLEX_GET_REGION(x, 0, n, (Rcomplex *) (base + MORI_HEADER_SIZE));
      break;
    default:
      RAW_GET_REGION(x, 0, n, (Rbyte *) (base + MORI_HEADER_SIZE));
      break;
    }
  } else {
    memcpy(base + MORI_HEADER_SIZE, mori_data_ro(x), data_size);
  }

  size_t attrs_size = 0;
  if (!int64) {
    SEXP attrs = PROTECT(mori_get_attrs_for_serialize(x));
    if (attrs != R_NilValue)
      attrs_size = mori_attrs_write(base + body_size, capacity - body_size,
                                         x, attrs, plan);
    UNPROTECT(1);
  }

  uint32_t magic = MORI_MAGIC_VEC;
  int32_t sexptype = (int32_t) mori_layout_type(type, int64);
  int64_t length = (int64_t) n;
  int64_t as64 = (int64_t) attrs_size;
  uint32_t flags = Rf_isS4(x) ? MORI_FLAG_S4 : 0u;
  mori_put(base, capacity, 0, &magic, 4);
  mori_put(base, capacity, MORI_MORH_TYPE_OFF, &sexptype, 4);
  mori_put(base, capacity, MORI_MORH_COUNT_OFF, &length, 8);
  mori_put(base, capacity, MORI_MORH_ATTRS_OFF, &as64, 8);
  mori_put(base, capacity, MORI_FLAGS_OFF, &flags, 4);

  size_t total;
  if (!mori_size_add(body_size, attrs_size, &total))
    Rf_error("mori: atomic layout geometry overflow");
  if (foreign && type != RAWSXP) {
    size_t off;
    if (!mori_size_align(total, &off))
      Rf_error("mori: validity geometry overflow");
    const size_t bitmap = (size_t) n / 8 + ((n & 7) != 0);
    mori_need(capacity, off, bitmap);
    uint64_t nulls = mori_na_build(
      int64 ? MORI_TYPE_INT64 : type, base + off, base + MORI_HEADER_SIZE,
      (uint64_t) n, 0);
    if (nulls > 0) {
      mori_morh_validity_set(base, (int64_t) off, (int64_t) nulls);
      if (!mori_size_add(off, bitmap, &total))
        Rf_error("mori: validity geometry overflow");
    } else {
      mori_morh_validity_set(base, MORI_VALID_ABSENT, MORI_VALID_NA_FREE);
    }
  }
  if (total > INT64_MAX)
    Rf_error("mori: atomic layout geometry overflow");
  return total;
}

/*
 * MORS region layout:
 *   Bytes 0-3:   uint32_t magic (MORI_MAGIC_STR, "MORS")
 *   Bytes 4-7:   int32_t  attrs_size
 *   Bytes 8-15:  int64_t  n (string count)
 *   Bytes 16-23: int64_t  str_size (the string block's byte size)
 *   Bytes 24-31: reserved (zero) — embedder cross-process state
 *   Bytes 32-35: uint32_t flags (bit 0: S4 object bit)
 *   Bytes 36-63: reserved (zero)
 *   Byte 64+:    the string block (mori.h, mori_str_geometry), then
 *                the attrs blob at 64 + str_size
 */

static size_t mors_size(SEXP x, mori_layout_plan *plan) {
  size_t str_size = mori_string_data_size(x);
  if (str_size == 0) return 0;
  SEXP attrs = PROTECT(mori_get_attrs_for_serialize(x));
  size_t attrs_size = (attrs != R_NilValue) ?
    mori_attrs_size(x, attrs, NULL, NULL, plan) : 0;
  UNPROTECT(1);
  size_t total;
  if (attrs_size > INT32_MAX ||
      !mori_size_add(MORI_HEADER_SIZE, str_size, &total) ||
      !mori_size_add(total, attrs_size, &total) || total > INT64_MAX)
    return 0;
  return total;
}

/* The block write reports its exact size, so no separate sizing walk;
   header fields are written last, once both sizes are known. The string
   block carries its own validity bitmap — no header section. */
static size_t mors_write(unsigned char *base, size_t capacity, SEXP x,
                         int foreign, int clear_header,
                         mori_layout_plan *plan) {

  R_xlen_t n = XLENGTH(x);
  mori_need(capacity, 0, MORI_HEADER_SIZE);
  if (clear_header)
    mori_fill(base, capacity, 0, 0, MORI_HEADER_SIZE);
  size_t str_size = mori_write_strings(base + MORI_HEADER_SIZE,
                                            capacity - MORI_HEADER_SIZE,
                                            x, foreign);

  SEXP attrs = PROTECT(mori_get_attrs_for_serialize(x));
  size_t attrs_size = 0;
  if (attrs != R_NilValue)
    attrs_size = mori_attrs_write(base + MORI_HEADER_SIZE + str_size,
                                       capacity - MORI_HEADER_SIZE - str_size,
                                       x, attrs, plan);
  if (attrs_size > INT32_MAX)
    Rf_error("mori: attribute blob is too large");

  uint32_t magic = MORI_MAGIC_STR;
  int32_t as32 = (int32_t) attrs_size;
  int64_t n64 = (int64_t) n;
  int64_t sd = (int64_t) str_size;
  uint32_t flags = Rf_isS4(x) ? MORI_FLAG_S4 : 0u;
  mori_put(base, capacity, 0, &magic, 4);
  mori_put(base, capacity, MORI_MORS_ATTRS_OFF, &as32, 4);
  mori_put(base, capacity, MORI_MORS_COUNT_OFF, &n64, 8);
  mori_put(base, capacity, MORI_MORS_STR_SIZE_OFF, &sd, 8);
  mori_put(base, capacity, MORI_FLAGS_OFF, &flags, 4);

  UNPROTECT(1);
  size_t total;
  if (!mori_size_add(MORI_HEADER_SIZE, str_size, &total) ||
      !mori_size_add(total, attrs_size, &total) || total > INT64_MAX)
    Rf_error("mori: string layout geometry overflow");
  return total;
}

static size_t mori_table_total(mori_layout_plan *plan, size_t content) {
  if (plan == NULL || !plan->refs.table || plan->refs.used == 0) return content;
  SEXP objects = PROTECT(mori_shared_ref_seal(&plan->refs));
  const size_t stream_size = mori_serialize_count(objects);
  UNPROTECT(1);
  size_t end, total;
  if (stream_size == 0 || stream_size > INT64_MAX ||
      !mori_size_add(stream_size, MORI_MORL_TABLE_PREFIX_SIZE, &end) ||
      !mori_size_add(content, end, &end) ||
      !mori_size_align(end, &total) || total > INT64_MAX)
    Rf_error("mori: shared reference table geometry overflow");
  plan->table_offset = content;
  plan->table_size = stream_size;
  return total;
}

/* Shared size dispatcher for the host (mori_create) and embedder
   (mori_layout_size) paths. ok == NULL vets nothing — the host path
   materializes foreign ALTREPs through DATAPTR_RO at write. The embedder
   oracle passes &ok: the root is vetted here and every descendant inside
   mori_nested_size (list trees recurse; everything else is a leaf), and
   the first rejection sets *ok = 0 and yields a 0 return; the foreign
   staging mode relaxes the ALTREP rejection (the write copies through
   *_GET_REGION). Non-layoutable types also return 0 — never ambiguous:
   every region opens with a 64-byte header. */
static size_t mori_layout_size_impl(SEXP x, int *ok, void *shared,
                                         int foreign, mori_sump *sp,
                                         mori_layout_plan *plan) {
  if (ok != NULL && !foreign) {
    if (ALTREP(x) && !mori_view_check(x) && !mori_altrep_readable(x)) {
      *ok = 0; return 0;
    }
  }
  int type = TYPEOF(x);
  /* An S4 pairlist root passes through: VECSXP coercion drops the bit. */
  if (type == LISTSXP && Rf_isS4(x)) return 0;
  if (type == VECSXP || type == LISTSXP) {
    if (type == LISTSXP) {
      x = PROTECT(Rf_coerceVector(x, VECSXP));
    } else {
      PROTECT(x);
    }
    size_t total = mori_nested_size(x, ok, shared, foreign, sp, plan);
    if (total != 0) total = mori_table_total(plan, total);
    UNPROTECT(1);
    return total;
  }
  if (type == STRSXP) return mors_size(x, plan);
  if (mori_shm_eligible(type)) return morh_size(x, foreign, plan);
  return 0;
}


static size_t mori_table_write(unsigned char *base, size_t capacity,
                                    mori_layout_plan *plan, size_t content) {
  if (plan == NULL || plan->table_size == 0) return content;
  if (!plan->refs.table || plan->root == R_NilValue ||
      content != plan->table_offset || plan->at != plan->n)
    Rf_error("mori: layout write disagrees with its size pass");
  size_t body;
  if (!mori_size_add(content, MORI_MORL_TABLE_PREFIX_SIZE, &body))
    Rf_error("mori: shared reference table geometry overflow");
  mori_need(capacity, content, MORI_MORL_TABLE_PREFIX_SIZE);
  mori_need(capacity, body, plan->table_size);
  const int64_t stream_size = (int64_t) plan->table_size;
  mori_put(base, capacity, content, &stream_size,
                MORI_MORL_TABLE_PREFIX_SIZE);
  SEXP objects = VECTOR_ELT(plan->root, 0);
  if (objects == R_NilValue ||
      (size_t) XLENGTH(objects) != plan->refs.used)
    Rf_error("mori: layout write disagrees with its size pass");
  const size_t written = mori_serialize_into(base + body, capacity - body,
                                                  objects);
  size_t end, total;
  if (written != plan->table_size ||
      plan->refs.count_calls != plan->refs.write_calls ||
      !mori_size_add(body, written, &end) ||
      !mori_size_align(end, &total) || total > INT64_MAX)
    Rf_error("mori: layout write disagrees with its size pass");
  mori_need(capacity, 0, total);
  const int64_t table_offset = (int64_t) plan->table_offset;
  uint32_t flags;
  memcpy(&flags, base + MORI_FLAGS_OFF, 4);
  flags |= MORI_HDR_FLAG_MORL_TABLE;
  memcpy(base + MORI_MORL_TABLE_OFF, &table_offset, 8);
  memcpy(base + MORI_FLAGS_OFF, &flags, 4);
  return total;
}

static void mori_plan_spent(const mori_layout_plan *plan) {
  if (plan->at != plan->n)
    Rf_error("mori: layout write disagrees with its size pass");
}

static size_t mori_layout_write_impl(unsigned char *base, size_t capacity,
                                          SEXP x, int foreign, int staged,
                                          mori_layout_plan *plan) {
  const int clear_header = !staged;
  int type = TYPEOF(x);
  if (type == VECSXP || type == LISTSXP) {
    if (type == LISTSXP) {
      x = PROTECT(Rf_coerceVector(x, VECSXP));
    } else {
      PROTECT(x);
    }
    size_t total = mori_nested_write(base, capacity, x, foreign,
                                          clear_header, plan);
    total = mori_table_write(base, capacity, plan, total);
    UNPROTECT(1);
    return total;
  }
  if (type == STRSXP)
    return mors_write(base, capacity, x, foreign, clear_header, plan);
  if (!mori_shm_eligible(type))
    Rf_error("mori: value has no shared-memory layout");
  return morh_write(base, capacity, x, foreign, clear_header, plan);
}


size_t mori_layout_write_plan(unsigned char *base, size_t capacity,
                                   SEXP x, int foreign,
                                   mori_layout_plan *plan) {
  size_t total = mori_layout_write_impl(base, capacity, x, foreign, 0,
                                             plan);
  mori_plan_spent(plan);
  return total;
}


/* Until the producer wrap is preserved the fresh region is C-owned;
   afterwards its two finalizers own the mapping and name. */
struct mori_write_ctx {
  mori_shm *shm;
  SEXP x;
  SEXP cont;
  SEXP shm_ptr;
  SEXP result;          /* set on success; protected by the caller */
  SEXP owners;
  SEXP outer_owners;
  size_t total;
  mori_layout_plan *plan;
  int wrapped;
};

static SEXP mori_write_run(void *data) {
  struct mori_write_ctx *c = (struct mori_write_ctx *) data;
  mori_owners = c->owners;
  size_t used = mori_layout_write_plan((unsigned char *) c->shm->addr,
                                            c->total, c->x, 0, c->plan);
  if (used != c->total)
    Rf_error("mori: layout write disagrees with its size pass");
#ifdef MORI_TEST_HOOKS
  if (mori_test_view_mode() == MORI_TEST_VIEW_FAIL_WRITE)
    Rf_error("mizu test: post-checkout unwind");
#endif
  mori_owners = c->outer_owners;
  c->result = mori_make_result(c->shm, &c->shm_ptr, &c->wrapped);
  R_SetExternalPtrProtected(R_ExternalPtrProtected(c->shm_ptr),
                            VECTOR_ELT(c->owners, 0));
  /* the result crosses in the ctx (the caller protects it on arrival —
     nothing allocates in between), never the unwind channel or a container
     slot: an R_UnwindProtect return value arrives shared (NAMED) and a
     VECSXP slot references it (REFCNT). The view must leave NAMED 0 so a
     first in-place write COWs in place rather than duplicating off the
     class. */
  return R_NilValue;
}

static void mori_write_cleanup(void *data, Rboolean jump) {
  if (!jump) return;
  struct mori_write_ctx *c = (struct mori_write_ctx *) data;
  mori_owners = c->outer_owners;
  if (c->wrapped) {
    SEXP host_ptr = R_ExternalPtrProtected(c->shm_ptr);
    mori_shm_finalizer(c->shm_ptr);
    mori_host_finalizer(host_ptr);
    R_ReleaseObject(c->shm_ptr);
  } else {
    mori_shm_close_stack(c->shm, 1);
    free(c->shm);
  }
}

/* Whether a view's value differs from its region's. The compare runs once
   per writable pointer request, and only here: the region stays mapped
   through the keeper chain after the release fires. */
static int mori_diverged(SEXP x) {
  if (TYPEOF(x) == VECSXP) return mori_written(x);
  SEXP d2 = R_altrep_data2(x);
  if (d2 == R_NilValue) return 0;
  void *addr = R_ExternalPtrAddr(R_altrep_data1(x));
  if (TYPEOF(x) == STRSXP) {
    mori_str *s = (mori_str *) addr;
    if (s->diverged == MORI_DIVERGED_UNKNOWN) {
      /* CHARSXPs are interned: pointer equality is value equality */
      int differs = 0;
      for (R_xlen_t i = 0; i < s->length && !differs; i++) {
        SEXP elt = mori_string_elt_shm(s, i);
        differs = elt != STRING_ELT(d2, i);
      }
      s->diverged = differs;
    }
    return s->diverged;
  }
  mori_vec *v = (mori_vec *) addr;
  if (v->diverged == MORI_DIVERGED_UNKNOWN)
    v->diverged = memcmp(
      mori_data_ro(d2), v->data,
      (size_t) v->length * mori_sizeof_elt(TYPEOF(x))) != 0;
  return v->diverged;
}

/* Unified entry point: a view whose value is still its region's returns
   unchanged (idempotent); a diverged view is written to a new region like
   the plain value it reads as. Layoutable types size, allocate, and write
   through the shared layout dispatchers; a 0 size means pass-through. A
   LISTSXP root is coerced once per dispatcher — pairlist roots are rare
   enough to pay that for a single dispatch. */
SEXP mori_create(SEXP x) {
  if (mori_view_check(x) && !mori_diverged(x)) return x;

  SEXP holder = PROTECT(Rf_allocVector(VECSXP, 1));
  mori_layout_plan plan = { .root = holder };
  mori_layout_plan_reset(&plan);
  size_t total = mori_layout_size_impl(x, NULL, &plan.refs, 0, NULL, &plan);
  if (total == 0) {
    UNPROTECT(1);
    return x;
  }

  mori_shm *shm;
  int rc = mori_shm_create_heap(&shm, total);
  if (rc) mori_shm_create_failed(rc, total);
#ifdef MORI_TEST_HOOKS
  mori_test_view_created(shm);
#endif

  SEXP owners = PROTECT(Rf_allocVector(VECSXP, 1));
  SEXP cont = PROTECT(R_MakeUnwindCont());
  struct mori_write_ctx ctx = {
    .shm = shm, .x = x, .cont = cont, .shm_ptr = R_NilValue,
    .result = R_NilValue, .owners = owners, .outer_owners = mori_owners,
    .total = total, .plan = &plan
  };
  R_UnwindProtect(mori_write_run, &ctx,
                  mori_write_cleanup, &ctx, cont);
  SEXP result = PROTECT(ctx.result);
  UNPROTECT(4);
  if (ctx.wrapped) R_ReleaseObject(ctx.shm_ptr);
  return result;
}

// .Call entry points: daemon-side SHM open and wrap --------------------------

/* All three open_* take an already-wrapped shm_ptr (shm_tag extptr) that the
   caller has PROTECTed. The shm_ptr flows through as the keeper for the
   returned ALTREP's data1 extptr, pinning the mapping to its lifetime. */

static SEXP mori_open_list(SEXP shm_ptr) {
  mori_shm *shm = (mori_shm *) R_ExternalPtrAddr(shm_ptr);
  return mori_list_wrap(
    (unsigned char *) shm->addr, (int64_t) shm->size, MORI_INDEX_NONE,
    shm_ptr, NULL, NULL
  );
}

static SEXP mori_open_vector(SEXP shm_ptr) {

  mori_shm *shm = (mori_shm *) R_ExternalPtrAddr(shm_ptr);
  unsigned char *base = (unsigned char *) shm->addr;
  int64_t region_size = (int64_t) shm->size;
  unsigned char *blob;
  int64_t attrs_size;
  const int locate_rc = mori_attrs_blob(
    base, region_size, NULL, 0, 1, &blob, &attrs_size, NULL
  );
  if (locate_rc < 0)
    Rf_error("mori: invalid or corrupted shared memory region");
  int32_t sexptype;
  int64_t length;
  memcpy(&sexptype, base + MORI_MORH_TYPE_OFF, 4);
  memcpy(&length, base + MORI_MORH_COUNT_OFF, 8);
  if (locate_rc > 0)
    return mori_vec_wrap(
      base + MORI_HEADER_SIZE, (R_xlen_t) length, sexptype, shm_ptr, NULL, NULL
    );

  SEXP result = PROTECT(mori_vec_wrap(
    base + MORI_HEADER_SIZE, (R_xlen_t) length, sexptype, shm_ptr, NULL, NULL
  ));

  result = mori_restore_tail(result, blob, (size_t) attrs_size, base, NULL);

  UNPROTECT(1);
  return result;
}

static SEXP mori_open_string(SEXP shm_ptr) {

  mori_shm *shm = (mori_shm *) R_ExternalPtrAddr(shm_ptr);
  unsigned char *base = (unsigned char *) shm->addr;
  int64_t region_size = (int64_t) shm->size;
  unsigned char *blob;
  int64_t attrs_size;
  if (mori_attrs_blob(base, region_size, NULL, 0, 1, &blob, &attrs_size,
                           NULL) != 0)
    Rf_error("mori: invalid or corrupted shared memory region");
  int64_t n, str_data_size;
  memcpy(&n, base + MORI_MORS_COUNT_OFF, 8);
  memcpy(&str_data_size, base + MORI_MORS_STR_SIZE_OFF, 8);

  SEXP result = PROTECT(mori_str_wrap(
    base + MORI_HEADER_SIZE, (R_xlen_t) n, str_data_size, shm_ptr, NULL, NULL
  ));

  result = mori_restore_tail(result, blob, (size_t) attrs_size, base, NULL);

  UNPROTECT(1);
  return result;
}

/* On unknown magic, errors — GC cleans up shm_ptr's finalizer after longjmp. */
static SEXP mori_dispatch_by_magic(SEXP shm_ptr, const char *err_name) {
  mori_shm *shm = (mori_shm *) R_ExternalPtrAddr(shm_ptr);
  unsigned char *base = (unsigned char *) shm->addr;
  uint32_t magic;
  memcpy(&magic, base, 4);
  if (magic == MORI_MAGIC_LIST) return mori_open_list(shm_ptr);
  if (magic == MORI_MAGIC_VEC) return mori_open_vector(shm_ptr);
  if (magic == MORI_MAGIC_STR) return mori_open_string(shm_ptr);
  Rf_error("mori: invalid or corrupted shared memory region: '%s'",
           err_name != NULL ? err_name : "");
}

/* Malformed input (wrong type/length, NA, or not a recognized SHM identifier)
   returns NULL silently. A well-formed identifier that fails to open or
   has unexpected magic bytes errors with a specific message. Accepts both
   bare prefix form (root) and bracketed path form (sub-object). */
SEXP mori_shm_open_and_wrap(SEXP name) {

  if (TYPEOF(name) != STRSXP || XLENGTH(name) != 1)
    return R_NilValue;
  SEXP nm_sxp = STRING_ELT(name, 0);
  if (nm_sxp == NA_STRING)
    return R_NilValue;
  return mori_resolve_id(CHAR(nm_sxp), R_NilValue);
}

int mori_view_check(SEXP x) {
  if (!ALTREP(x)) return 0;
  SEXP d1 = R_altrep_data1(x);
  return TYPEOF(d1) == EXTPTRSXP &&
    R_ExternalPtrTag(d1) == mori_owned_tag;
}

/* A list view's data2 is a read cache until the view is detached, so
   reads alone never mark it written. */
int mori_written(SEXP x) {
  if (TYPEOF(x) != VECSXP) return R_altrep_data2(x) != R_NilValue;
  mori_list_view *view =
    (mori_list_view *) R_ExternalPtrAddr(R_altrep_data1(x));
  return view != NULL && view->detached;
}

/* The remote-leaf writer's gate (mori.h): the REF tier's predicate — an
   unwritten view — plus no local attributes: a remote leaf carries the
   referenced column's own attributes, so a locally attributed view would
   silently downgrade. */
int mori_refable(SEXP x) {
  return mori_view_check(x) && !mori_written(x) && !ANY_ATTRIB(x);
}


SEXP mori_is_shared(SEXP x) {
  return Rf_ScalarLogical(mori_view_check(x));
}

static inline int32_t mori_index_of(SEXP x) {
  void *addr = R_ExternalPtrAddr(R_altrep_data1(x));
  switch (TYPEOF(x)) {
  case VECSXP:  return ((mori_list_view *) addr)->index;
  case STRSXP:  return ((mori_str *) addr)->index;
  default:      return ((mori_vec *) addr)->index;
  }
}

mori_shm *mori_chain_shm(SEXP x) {
  if (!ALTREP(x)) return NULL;
  SEXP d1 = R_altrep_data1(x);
  if (TYPEOF(d1) != EXTPTRSXP ||
      R_ExternalPtrTag(d1) != mori_owned_tag)
    return NULL;
  return mori_keeper_shm(R_ExternalPtrProtected(d1));
}

mori_shm *mori_keeper_shm(SEXP hop) {
  while (TYPEOF(hop) == EXTPTRSXP && R_ExternalPtrTag(hop) != mori_shm_tag)
    hop = mori_keeper_next(hop);
  if (TYPEOF(hop) != EXTPTRSXP) return NULL;
  mori_shm *shm = (mori_shm *) R_ExternalPtrAddr(hop);
  if (shm == NULL || shm->addr == NULL) return NULL;
  return shm;
}


SEXP mori_keeper(SEXP x) {
  if (!mori_view_check(x)) return R_NilValue;
  return R_ExternalPtrProtected(R_altrep_data1(x));
}

SEXP mori_shm_name(SEXP x) {
  if (!mori_view_check(x)) return R_NilValue;
  SEXP d1 = R_altrep_data1(x);

  char buf[MORI_FORMAT_BUFLEN];
  if (mori_format_chain(R_ExternalPtrProtected(d1), mori_index_of(x),
                        buf, sizeof(buf)) != 0 ||
      mori_diverged(x))
    return R_NilValue;
  return Rf_mkString(buf);
}

SEXP mori_remote_id(SEXP x) {
  SEXP id = mori_shm_name(x);
  if (id == R_NilValue ||
      LENGTH(STRING_ELT(id, 0)) > MORI_REF_SPAN_MAX)
    return R_NilValue;
  return id;
}

/* Only names matching the region name grammar are ever unlinked, so
   unrelated names are silently ignored. */
SEXP mori_prune(void) {
  int n = 0;
  char **list = mori_shm_reap(&n);
  if (n == 0) return R_NilValue;                  /* list is NULL when n == 0 */
  SEXP out = PROTECT(Rf_allocVector(STRSXP, n));
  for (int i = 0; i < n; i++) {
    SET_STRING_ELT(out, i, Rf_mkChar(list[i]));
    free(list[i]);
  }
  free(list);
  UNPROTECT(1);
  return out;
}

// ALTREP serialization hooks --------------------------------------------------

/* All four Serialized_state methods emit the same string form as
   mori_shm_name (the .Call): bare prefix for root standalones, prefix +
   bracketed 1-based path for sub-objects. mori_format_chain is the single
   source of truth shared with mori_shm_name. On overflow / malformed
   chain, and for a written view, fall back to materialization. The string
   class wraps materialized states in a length-1 VECSXP (see mori_wrap_string_state) so that a bare
   STRSXP state is always an identifier. */

static SEXP mori_vec_Serialized_state(SEXP x) {
  SEXP data2 = R_altrep_data2(x);
  if (data2 != R_NilValue) return data2;

  SEXP data1 = R_altrep_data1(x);
  mori_vec *v = (mori_vec *) R_ExternalPtrAddr(data1);

  char buf[MORI_FORMAT_BUFLEN];
  if (mori_format_chain(R_ExternalPtrProtected(data1), v->index,
                        buf, sizeof(buf)) == 0) {
    mori_emit(x);
    return Rf_mkString(buf);
  }

  R_xlen_t n = v->length;
  int type = TYPEOF(x);
  SEXP mat = PROTECT(Rf_allocVector(type, n));
  memcpy(mori_data_ptr(mat), v->data, (size_t) n * mori_sizeof_elt(type));
  UNPROTECT(1);
  return mat;
}

/* Wrap a materialized string vector in a length-1 VECSXP so the wire form
   is unambiguous: a bare STRSXP state is always an SHM identifier, and the
   materialized data — whose content could itself look like an identifier —
   is never mistaken for one. The fallback paths are cold (COW or nesting
   beyond MORI_MAX_PATH), so the wrapper costs nothing on the hot path. */
static SEXP mori_wrap_string_state(SEXP x) {
  SEXP state = PROTECT(Rf_allocVector(VECSXP, 1));
  SET_VECTOR_ELT(state, 0, x);
  UNPROTECT(1);
  return state;
}

static SEXP mori_string_Serialized_state(SEXP x) {
  SEXP data2 = R_altrep_data2(x);
  if (data2 != R_NilValue) return mori_wrap_string_state(data2);

  SEXP data1 = R_altrep_data1(x);
  mori_str *s = (mori_str *) R_ExternalPtrAddr(data1);

  char buf[MORI_FORMAT_BUFLEN];
  if (mori_format_chain(R_ExternalPtrProtected(data1), s->index,
                        buf, sizeof(buf)) == 0) {
    mori_emit(x);
    return Rf_mkString(buf);
  }

  R_xlen_t n = s->length;
  SEXP mat = PROTECT(Rf_allocVector(STRSXP, n));
  for (R_xlen_t i = 0; i < n; i++)
    SET_STRING_ELT(mat, i, mori_string_elt_shm(s, i));
  SEXP state = mori_wrap_string_state(mat);
  UNPROTECT(1);
  return state;
}

static SEXP mori_list_Serialized_state(SEXP x) {
  SEXP data1 = R_altrep_data1(x);
  if (R_ExternalPtrTag(data1) != mori_owned_tag)
    return Rf_allocVector(VECSXP, 0);

  mori_list_view *view = (mori_list_view *) R_ExternalPtrAddr(data1);
  if (view == NULL) return Rf_allocVector(VECSXP, 0);

  char buf[MORI_FORMAT_BUFLEN];
  if (!view->detached &&
      mori_format_chain(R_ExternalPtrProtected(data1), view->index,
                        buf, sizeof(buf)) == 0) {
    mori_emit(x);
    return Rf_mkString(buf);
  }

  R_xlen_t n = view->n_elements;
  SEXP mat = PROTECT(Rf_allocVector(VECSXP, n));
  for (R_xlen_t i = 0; i < n; i++)
    SET_VECTOR_ELT(mat, i, mori_list_Elt(x, i));
  DUPLICATE_ATTRIB(mat, x);
  UNPROTECT(1);
  return mat;
}

/* path has length >= 1. Intermediate steps must be VECSXP children
   (nested MORL regions); the final step is the leaf. keeper anchors the
   chain (the caller's region wrap — shm_ptr below, or an embedder's). */
SEXP mori_walk_path(unsigned char *base, int64_t region_size,
                    const int32_t *path, int path_len, SEXP keeper) {
  if (path_len <= 0) Rf_error("mori: empty view path");

  /* Root view: uniform chain shape with mori_open_list. */
  SEXP root_view = PROTECT(mori_make_extptr(
    base, region_size, MORI_INDEX_NONE, keeper, NULL, NULL
  ));
  mori_list_view *rv = (mori_list_view *) R_ExternalPtrAddr(root_view);

  SEXP cur_keeper = root_view;
  unsigned char *cur_base = rv->base;
  int64_t cur_region_size = rv->region_size;
  int32_t cur_n = rv->n_elements;

  PROTECT_INDEX child_idx;
  SEXP child = R_NilValue;
  PROTECT_WITH_INDEX(child, &child_idx);

  for (int k = 0; k < path_len - 1; k++) {
    int32_t idx = path[k];
    if (idx < 0 || idx >= cur_n)
      Rf_error("mori: path index out of bounds");

    unsigned char *dir = cur_base + MORI_MORL_ENTRY_OFF(idx);
    mori_elem entry;
    memcpy(&entry, dir, sizeof(mori_elem));
    int64_t data_offset = entry.data_offset, data_size = entry.data_size;
    int32_t sexptype = entry.sexptype & ~MORI_ELEM_S4;

    if (sexptype != VECSXP)
      Rf_error("mori: path step is not a nested list");
    if (mori_oob(data_offset, data_size, cur_region_size))
      Rf_error("mori: invalid nested region");

    /* Bare extptr: no ALTLIST wrapper, no attr restore (intermediate is
       never observed; only its index in the keeper chain matters). */
    REPROTECT(child = mori_make_extptr(
      cur_base + data_offset, data_size, idx, cur_keeper, NULL, NULL
    ), child_idx);
    cur_keeper = child;

    mori_list_view *cv = (mori_list_view *) R_ExternalPtrAddr(child);
    cur_base = cv->base;
    cur_region_size = cv->region_size;
    cur_n = cv->n_elements;
  }

  int32_t leaf_idx = path[path_len - 1];
  if (leaf_idx < 0 || leaf_idx >= cur_n)
    Rf_error("mori: leaf index out of bounds");

  SEXP result = mori_unwrap_element(cur_base, cur_region_size,
                                    leaf_idx, cur_keeper);
  UNPROTECT(2);
  return result;
}

SEXP mori_resolve_id(const char *id, SEXP keeper) {
  char shm_name[MORI_NAME_MAX];
  int32_t path[MORI_MAX_PATH];
  int path_len = 0;
  mori_id_kind rc = mori_parse_id(id, shm_name, sizeof(shm_name),
                                            path, &path_len);
  if (rc == MORI_ID_BAD) return R_NilValue;
  SEXP shm_ptr = PROTECT(mori_open_consumer(shm_name));
  mori_shm *shm = (mori_shm *) R_ExternalPtrAddr(shm_ptr);
  SEXP anchor = keeper != R_NilValue ? keeper : shm_ptr;
  SEXP result = PROTECT(rc == MORI_ID_ROOT ?
    mori_dispatch_by_magic(anchor, shm_name) :
    mori_walk_path((unsigned char *) shm->addr, (int64_t) shm->size,
                        path, path_len, anchor));
  if (mori_resolve_hook != NULL) mori_resolve_hook(result, shm);
  UNPROTECT(2);
  return result;
}

// Remote-leaf (MORL directory tag 33) reader ------------------------------------

/* The resolved leaf's descriptor for a bare-name reference: length and
   attrs-blob size off the root header, whose magic is re-checked against peer
   rewrites, and whether the form records known-NA-free — an MORH header pair
   does; a bare MORS root and an MORL root do not. */
static void mori_root_descriptor(const unsigned char *base,
                                      size_t region_size, int64_t *length,
                                      int64_t *attrs,
                                      int *na_free) {
  uint32_t magic;
  memcpy(&magic, base, 4);
  if (magic == MORI_MAGIC_VEC) {
    int64_t voff, vcount;
    memcpy(length, base + MORI_MORH_COUNT_OFF, 8);
    memcpy(attrs, base + MORI_MORH_ATTRS_OFF, 8);
    memcpy(&voff, base + MORI_HDR_VALID_OFF, 8);
    memcpy(&vcount, base + MORI_HDR_VALID_COUNT, 8);
    const int64_t valid[2] = {voff, vcount};
    *na_free = mori_valid_kind(valid) == MORI_VALIDITY_NA_FREE;
  } else if (magic == MORI_MAGIC_STR) {
    int32_t attrs32;
    memcpy(&attrs32, base + MORI_MORS_ATTRS_OFF, 4);
    memcpy(length, base + MORI_MORS_COUNT_OFF, 8);
    *attrs = attrs32;
    *na_free = 0;
  } else if (magic == MORI_MAGIC_LIST) {
    int32_t n;
    memcpy(&n, base + MORI_MORL_COUNT_OFF, 4);
    memcpy(attrs, base + MORI_MORL_ATTRS_SIZE_OFF, 8);
    *length = n;
    *na_free = 0;
  } else {
    Rf_error("mori: invalid or corrupted shared memory region");
  }
}

/* The re-validation is the resolve-side discipline: the walk that produced
   a view ran over the same pages, but a re-sent view resolves against the
   region as it is now — a peer may have rewritten a directory entry since. */
int mori_path_entry(const unsigned char *base, int64_t region_size,
                         const int32_t *path, int path_len,
                         const unsigned char **leaf_base,
                         mori_morl_entry *out) {
  if (path_len <= 0) return -1;
  const unsigned char *cur = base;
  int64_t cur_size = region_size;
  for (int k = 0; k < path_len - 1; k++) {
    mori_morl_entry step;
    if (mori_morl_elem_read(cur, (size_t) cur_size, path[k], &step,
                                 k == 0) != 0 ||
        (step.sexptype & ~(int32_t) MORI_MORL_S4) != MORI_TYPE_VEC ||
        step.attrs_size != 0)
      return -1;
    cur += step.data_offset;
    cur_size = step.data_size;
  }
  if (mori_morl_elem_read(cur, (size_t) cur_size, path[path_len - 1], out,
                               path_len == 1) != 0)
    return -1;
  *leaf_base = cur;
  return 0;
}

/* The resolved leaf's descriptor for a path reference: the terminal
   directory entry through mori_path_entry — the view layer's one read
   of MORL leaf validity (R reads NA in-band otherwise). A known-NA-free
   record exists only on an atomic leaf's pair or a chained remote leaf's —
   STR, serialized and nested-list entries record none. */
static void mori_path_descriptor(unsigned char *base, int64_t region_size,
                                      const int32_t *path, int path_len,
                                      int64_t *length, int64_t *attrs,
                                      int *na_free) {
  const unsigned char *leaf;
  mori_morl_entry ent;
  if (mori_path_entry(base, region_size, path, path_len, &leaf,
                           &ent) != 0)
    Rf_error("mori: invalid MORL remote leaf — corrupt or newer region");
  int32_t tag = ent.sexptype & ~(int32_t) MORI_MORL_S4;
  *length = ent.length;
  *attrs = ent.attrs_size;
  *na_free = mori_valid_kind(ent.valid) == MORI_VALIDITY_NA_FREE &&
    (mori_ext_atomic_tag_ok(tag) || tag == MORI_TAG_REF);
}

/* A REF-able view's referenced-leaf descriptor for the remote-leaf write:
   the view's identifier resolved against its own region — the
   chain terminus's MORH/MORS/MORL header for a bare name, the terminal
   directory entry for a path. */
static int mori_ref_descriptor(SEXP elt, SEXP id, int64_t *length,
                                    int64_t *attrs, int *na_free) {
  char shm_name[MORI_NAME_MAX];
  int32_t path[MORI_MAX_PATH];
  int path_len = 0;
  mori_id_kind rc = mori_parse_id(CHAR(STRING_ELT(id, 0)), shm_name,
                                            sizeof(shm_name), path, &path_len);
  if (rc == MORI_ID_BAD) return -1;
  mori_shm *shm = mori_chain_shm(elt);
  if (shm == NULL) return -1;
  if (rc == MORI_ID_ROOT)
    mori_root_descriptor((unsigned char *) shm->addr, shm->size, length,
                              attrs, na_free);
  else
    mori_path_descriptor((unsigned char *) shm->addr, (int64_t) shm->size,
                              path, path_len, length, attrs, na_free);
  return 0;
}

/* Resolves through the one path (parse, the consumer-mapping cache, magic
   dispatch or the path walk), validates the claims against the resolved
   leaf, and only then fires the resolve hook (the counted add — a decline
   holds no transient count). The resolved view chains to the
   consumer-mapping wrap, not the parent: its region is not the parent's.
   Every decline is the corrupt-or-newer shape — behind the capability
   gate, meeting one unadvertised is exactly that. */
static SEXP mori_unwrap_remote(unsigned char *base, int64_t region_size,
                                    int32_t index, int root) {

  mori_morl_entry entry;
  if (mori_morl_elem_read(base, (size_t) region_size, index, &entry,
                               root) != 0 ||
      entry.sexptype != MORI_TAG_REF)
    Rf_error("mori: invalid MORL remote leaf — corrupt or newer region");
  int64_t claim = entry.valid[1];

  char id[MORI_REF_SPAN_MAX + 1];
  memcpy(id, base + entry.data_offset, (size_t) entry.data_size);
  id[entry.data_size] = '\0';

  char shm_name[MORI_NAME_MAX];
  int32_t path[MORI_MAX_PATH];
  int path_len = 0;
  mori_id_kind rc = mori_parse_id(id, shm_name, sizeof(shm_name),
                                            path, &path_len);
  if (rc == MORI_ID_BAD)
    Rf_error("mori: invalid MORL remote leaf — corrupt or newer region");

  SEXP shm_ptr = PROTECT(mori_open_consumer_or_null(shm_name));
  if (shm_ptr == R_NilValue)
    Rf_error("mori: invalid MORL remote leaf — referenced region not found: '%s'",
             shm_name);
  mori_shm *shm = (mori_shm *) R_ExternalPtrAddr(shm_ptr);

  int64_t rlength = 0, rattrs = 0;
  int rna_free = 0;
  SEXP result = PROTECT(rc == MORI_ID_ROOT ?
    mori_dispatch_by_magic(shm_ptr, shm_name) :
    mori_walk_path((unsigned char *) shm->addr, (int64_t) shm->size,
                        path, path_len, shm_ptr));
  if (rc == MORI_ID_ROOT)
    mori_root_descriptor((unsigned char *) shm->addr, shm->size, &rlength,
                              &rattrs, &rna_free);
  else
    mori_path_descriptor((unsigned char *) shm->addr, (int64_t) shm->size,
                              path, path_len, &rlength, &rattrs, &rna_free);

  if (rlength != entry.length || rattrs != (int64_t) entry.attrs_size ||
      (claim == -1 && !rna_free))
    Rf_error("mori: invalid MORL remote leaf — claims do not match the referenced region");

  if (mori_resolve_hook != NULL) mori_resolve_hook(result, shm);
  UNPROTECT(2);
  return result;
}



/* Vec and list classes: a STRSXP state is always an SHM identifier (their
   materialized fallbacks are atomic vectors or VECSXP, never STRSXP), so a
   probe miss means a corrupt stream. A well-formed identifier whose region
   is gone errors inside mori_shm_open_and_wrap (corruption, not user
   data). Any other state is materialized data, returned as-is (R restores
   ALTREP attributes separately). The string class has its own method
   below, since both of its wire forms are string-like. */
static SEXP mori_Unserialize(SEXP class_info, SEXP state) {
  (void) class_info;
  if (TYPEOF(state) == STRSXP) {
    SEXP opened = mori_shm_open_and_wrap(state);
    if (opened != R_NilValue) return opened;
    Rf_error("mori: invalid serialized state for a shared object");
  }
  return state;
}

/* String class: the identifier form is a bare STRSXP; the materialized
   fallback is wrapped in a length-1 VECSXP (see mori_wrap_string_state).
   The forms are disjoint by construction, so anything else is a corrupt
   stream. */
static SEXP mori_string_Unserialize(SEXP class_info, SEXP state) {
  (void) class_info;
  if (TYPEOF(state) == VECSXP && XLENGTH(state) == 1 &&
      TYPEOF(VECTOR_ELT(state, 0)) == STRSXP)
    return VECTOR_ELT(state, 0);
  if (TYPEOF(state) == STRSXP) {
    SEXP opened = mori_shm_open_and_wrap(state);
    if (opened != R_NilValue) return opened;
  }
  Rf_error("mori: invalid serialized state for a shared string vector");
}

// ALTREP class registration ---------------------------------------------------

typedef R_altrep_class_t (*mori_make_class_fn)(const char *, const char *,
                                               DllInfo *);

static R_altrep_class_t mori_register_vec_class(mori_make_class_fn make,
                                                const char *name,
                                                DllInfo *dll) {
  R_altrep_class_t cls = make(name, "mori", dll);
  R_set_altrep_Length_method(cls, mori_vec_Length);
  R_set_altvec_Dataptr_method(cls, mori_vec_Dataptr);
  R_set_altvec_Dataptr_or_null_method(cls, mori_vec_Dataptr_or_null);
  R_set_altvec_Extract_subset_method(cls, mori_vec_Extract_subset);
  R_set_altrep_Serialized_state_method(cls, mori_vec_Serialized_state);
  R_set_altrep_Unserialize_method(cls, mori_Unserialize);
  return cls;
}

void mori_altrep_init(DllInfo *dll, SEXP cache_wraps) {
  if (TYPEOF(cache_wraps) != VECSXP ||
      XLENGTH(cache_wraps) != MORI_CACHE_MAX)
    Rf_error("mori: internal: invalid view cache anchor");

  mori_shm_tag = Rf_install(MORI_TAG_SHM);
  mori_host_tag = Rf_install(MORI_TAG_HOST);
  mori_owned_tag = Rf_install(MORI_TAG_OWNED);
  mori_root_tag = Rf_install(MORI_TAG_ROOT);

  /* the integer64 class singleton: a STRSXP does not self-root like an
     interned tag, so preserve it explicitly */
  mori_int64_class = Rf_mkString("integer64");
  R_PreserveObject(mori_int64_class);

  mori_cache_wraps = cache_wraps;

  mori_list_class = R_make_altlist_class("mori_list", "mori", dll);
  R_set_altrep_Length_method(mori_list_class, mori_list_Length);
  R_set_altrep_Duplicate_method(mori_list_class, mori_list_Duplicate);
  R_set_altvec_Dataptr_method(mori_list_class, mori_list_Dataptr);
  R_set_altvec_Dataptr_or_null_method(mori_list_class,
                                      mori_list_Dataptr_or_null);
  R_set_altlist_Elt_method(mori_list_class, mori_list_Elt);
  R_set_altlist_Set_elt_method(mori_list_class, mori_list_Set_elt);
  R_set_altrep_Serialized_state_method(mori_list_class,
                                       mori_list_Serialized_state);
  R_set_altrep_Unserialize_method(mori_list_class, mori_Unserialize);

  mori_real_class    = mori_register_vec_class(R_make_altreal_class,
                                               "mori_real",    dll);
  R_set_altreal_Elt_method(mori_real_class, mori_real_Elt);
  R_set_altreal_Get_region_method(mori_real_class,
                                  mori_real_Get_region);
  mori_integer_class = mori_register_vec_class(R_make_altinteger_class,
                                               "mori_integer", dll);
  R_set_altinteger_Elt_method(mori_integer_class, mori_integer_Elt);
  R_set_altinteger_Get_region_method(mori_integer_class,
                                     mori_integer_Get_region);
  mori_logical_class = mori_register_vec_class(R_make_altlogical_class,
                                               "mori_logical", dll);
  R_set_altlogical_Elt_method(mori_logical_class, mori_logical_Elt);
  R_set_altlogical_Get_region_method(mori_logical_class,
                                     mori_logical_Get_region);
  mori_raw_class     = mori_register_vec_class(R_make_altraw_class,
                                               "mori_raw",     dll);
  R_set_altraw_Elt_method(mori_raw_class, mori_raw_Elt);
  R_set_altraw_Get_region_method(mori_raw_class,
                                 mori_raw_Get_region);
  mori_complex_class = mori_register_vec_class(R_make_altcomplex_class,
                                               "mori_complex", dll);
  R_set_altcomplex_Elt_method(mori_complex_class, mori_complex_Elt);
  R_set_altcomplex_Get_region_method(mori_complex_class,
                                     mori_complex_Get_region);


  mori_string_class = R_make_altstring_class("mori_string", "mori", dll);
  R_set_altrep_Length_method(mori_string_class, mori_string_Length);
  R_set_altrep_Duplicate_method(mori_string_class, mori_string_Duplicate);
  R_set_altvec_Dataptr_method(mori_string_class, mori_string_Dataptr);
  R_set_altvec_Dataptr_or_null_method(mori_string_class,
                                      mori_string_Dataptr_or_null);
  R_set_altstring_Elt_method(mori_string_class, mori_string_Elt);
  R_set_altstring_Set_elt_method(mori_string_class,
                                 mori_string_Set_elt);
  R_set_altrep_Serialized_state_method(mori_string_class,
                                       mori_string_Serialized_state);
  R_set_altrep_Unserialize_method(mori_string_class, mori_string_Unserialize);
}

