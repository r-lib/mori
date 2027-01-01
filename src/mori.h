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



#define MORI_MAX_PATH        64
#define MORI_IDENTIFIER_MAX  1024
#define MORI_FORMAT_BUFLEN   1024
#define MORI_REF_SPAN_MAX    255


_Static_assert(MORI_NAME_MAX + 2 + 11 * MORI_MAX_PATH <
               MORI_FORMAT_BUFLEN,
               "the longest formatted path fits its stack buffer");
_Static_assert(MORI_FORMAT_BUFLEN <= MORI_IDENTIFIER_MAX,
               "every formatted identifier fits the parser's input cap");


#define MORI_TAG_SHM   "mori_shm"
#define MORI_TAG_HOST  "mori_host"
#define MORI_TAG_OWNED "mori_owned"
#define MORI_TAG_ROOT  "mori_root"






#define MORI_FLAGS_OFF 32
#define MORI_FLAG_S4 0x1u



#define MORI_ELEM_S4 0x40000000




#define MORI_TYPE_INT64 32






#define MORI_TAG_REF 33

#define MORI_INDEX_NONE (-1)
#define MORI_DBL_EXACT_MAX 9007199254740992ULL



typedef struct mori_buf_s {
  unsigned char *buf;
  size_t len;
  size_t cur;
} mori_buf;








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
  int32_t index;
  int32_t diverged;
} mori_vec;



#define MORI_DIVERGED_UNKNOWN (-1)

typedef struct mori_list_view_s {
  mori_owned owned;
  unsigned char *base;
  int64_t region_size;
  int32_t n_elements;
  int32_t index;
  uint8_t detached;
} mori_list_view;

_Static_assert(offsetof(mori_vec, owned) == 0 &&
               offsetof(mori_list_view, owned) == 0,
               "owned view metadata starts with its release record");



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
  case MORI_TYPE_INT64: return sizeof(int64_t);
  default:       return 0;
  }
}











static inline int mori_altrep_readable(SEXP x) {
  SEXP inner = R_altrep_data1(x);
  if (ALTREP(inner) || TYPEOF(inner) != TYPEOF(x)) return 0;
  const void *px = DATAPTR_OR_NULL(x);
  if (px == NULL) return 0;
  inner = R_altrep_data1(x);
  if (ALTREP(inner) || TYPEOF(inner) != TYPEOF(x)) return 0;
  const void *pi = DATAPTR_OR_NULL(inner);
  return pi != NULL && pi == px;
}



static inline int mori_flags_known(const unsigned char *base) {
  return mori_ext_flags_known(base);
}



const void *mori_data_ro(SEXP x);

void mori_altrep_init(DllInfo *dll, SEXP cache_wraps);





extern SEXP mori_int64_class;
int mori_is_int64_any(SEXP x);

static inline int mori_root_type(SEXP x) {
  int type = TYPEOF(x);
  if (type == LISTSXP) return VECSXP;
  return mori_is_int64_any(x) ? MORI_TYPE_INT64 : type;
}





void mori_shm_finalizer(SEXP ptr);
void mori_host_finalizer(SEXP ptr);




SEXP mori_vec_wrap(const void *data, R_xlen_t length, int sexptype,
                   SEXP keeper, mori_release_fn release, void *release_arg);
SEXP mori_str_wrap(const unsigned char *region_base, R_xlen_t n,
                   int64_t data_size, SEXP keeper,
                   mori_release_fn release, void *release_arg);
SEXP mori_list_wrap(unsigned char *base, int64_t region_size, int32_t index,
                    SEXP keeper, mori_release_fn release, void *release_arg);



SEXP mori_restore_attrs(SEXP result, unsigned char *buf, size_t size,
                             mori_root_ctx *root_ctx);





SEXP mori_restore_tail(SEXP view, unsigned char *blob, size_t attrs_size,
                            const unsigned char *base,
                            mori_root_ctx *root_ctx);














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



size_t mori_layout_write_plan(unsigned char *base, size_t capacity,
                                   SEXP x, int foreign,
                                   mori_layout_plan *plan);




int mori_view_check(SEXP x);




int mori_written(SEXP x);





int mori_refable(SEXP x);
SEXP mori_shm_name(SEXP x);





SEXP mori_remote_id(SEXP x);





mori_shm *mori_chain_shm(SEXP x);

mori_shm *mori_keeper_shm(SEXP keeper);



SEXP mori_keeper(SEXP x);
SEXP mori_keeper_next(SEXP hop);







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









SEXP mori_resolve_id(const char *id, SEXP keeper);









typedef void (*mori_emit_hook_fn)(SEXP view);
typedef void (*mori_resolve_hook_fn)(SEXP view, mori_shm *shm);











#define MORI_CACHE_MAX 16
typedef mori_shm *(*mori_open_hook_fn)(const char *name);
















typedef size_t (*mori_attrs_size_fn)(SEXP x);
typedef size_t (*mori_attrs_write_fn)(unsigned char *dst, size_t capacity,
                                           SEXP x);
typedef SEXP (*mori_attrs_read_fn)(SEXP result, const unsigned char *buf,
                                        size_t size);





#define MORI_ALIGN64(x) (((x) + 63) & ~(size_t)63)



















typedef struct mori_str_geom_s {
  size_t validity;
  size_t offsets;
  size_t encoding;
  size_t data;
} mori_str_geom;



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

#endif
