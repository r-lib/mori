/* Generated from mizu by tools/vendor.sh — do not edit.
   Upstream: https://github.com/shikokuchuo/mizu
   Ref: a6ca2153b7a7e97d8f7be1e0284de8eaad6f63e9 (commit a6ca2153b7a7e97d8f7be1e0284de8eaad6f63e9, 2026-12-31T16:11:02Z)
   Source: mizu src/serialize.c — the exact-size serialize streams. */

#include <R_ext/Utils.h>
#include "mori.h"

#define MORI_PERSIST_HOOK NULL

// Counting pass: compute exact serialized size -------------------------------

static void mori_count_bytes(R_outpstream_t stream, void *src, int len) {
  mori_buf *buf = (mori_buf *) stream->data;
  if (len < 0 || (size_t) len > SIZE_MAX - buf->cur)
    Rf_error("mori: serialized stream is too large");
  buf->cur += (size_t) len;
}

size_t mori_serialize_count(SEXP object) {

  mori_buf buf = {.buf = NULL, .len = 0, .cur = 0};
  struct R_outpstream_st out;

  R_InitOutPStream(&out, (R_pstream_data_t) &buf, R_pstream_binary_format,
                   3, NULL, mori_count_bytes, MORI_PERSIST_HOOK,
                   R_NilValue);
  R_Serialize(object, &out);

  return buf.cur;
}

#define MORI_SHARED_REF_INITIAL_CAP 16

static size_t mori_shared_ref_at(SEXP key, size_t cap) {
  return ((uintptr_t) key >> 4) & (cap - 1);
}

static mori_shared_ref_entry *mori_shared_ref_find(
    mori_shared_refs *refs, SEXP object) {
  if (refs->cap == 0) return NULL;
  size_t at = mori_shared_ref_at(object, refs->cap);
  while (refs->entries[at].key != NULL) {
    if (refs->entries[at].key == object) return &refs->entries[at];
    at = (at + 1) & (refs->cap - 1);
  }
  return NULL;
}

static void mori_shared_ref_grow(mori_shared_refs *refs) {
  const size_t old_cap = refs->cap;
  if (old_cap > SIZE_MAX / 2)
    Rf_error("mori: shared reference table is too large");
  const size_t cap = old_cap == 0 ? MORI_SHARED_REF_INITIAL_CAP : old_cap * 2;
  if (cap > SIZE_MAX / sizeof(*refs->entries))
    Rf_error("mori: shared reference table is too large");
  mori_shared_ref_entry *entries =
    (mori_shared_ref_entry *) R_alloc(cap, sizeof(*entries));
  memset(entries, 0, cap * sizeof(*entries));
  for (size_t i = 0; i < old_cap; i++) {
    if (refs->entries[i].key == NULL) continue;
    size_t at = mori_shared_ref_at(refs->entries[i].key, cap);
    while (entries[at].key != NULL) at = (at + 1) & (cap - 1);
    entries[at] = refs->entries[i];
  }
  refs->entries = entries;
  refs->cap = cap;
}

static SEXP mori_shared_ref_name(size_t index) {
  char name[32];
  snprintf(name, sizeof name, "%llu", (unsigned long long) index);
  return Rf_mkString(name);
}

static void mori_shared_ref_root(mori_shared_refs *refs, SEXP object) {
  SEXP objects = VECTOR_ELT(refs->root, 0);
  if (objects != R_NilValue && refs->used < (size_t) XLENGTH(objects)) {
    SET_VECTOR_ELT(objects, (R_xlen_t) refs->used, object);
    return;
  }
  if (refs->used == (size_t) R_XLEN_T_MAX || refs->used > R_XLEN_T_MAX / 2)
    Rf_error("mori: shared reference table is too large");
  R_xlen_t cap = refs->used < MORI_SHARED_REF_INITIAL_CAP ?
    MORI_SHARED_REF_INITIAL_CAP : (R_xlen_t) refs->used * 2;
  PROTECT(object);
  SEXP next = PROTECT(Rf_allocVector(VECSXP, cap));
  for (size_t i = 0; i < refs->used; i++)
    SET_VECTOR_ELT(next, (R_xlen_t) i, VECTOR_ELT(objects, (R_xlen_t) i));
  SET_VECTOR_ELT(next, (R_xlen_t) refs->used, object);
  SET_VECTOR_ELT(refs->root, 0, next);
  UNPROTECT(2);
}

static SEXP mori_shared_ref_hook(SEXP object, SEXP data) {
  mori_shared_refs *refs =
    (mori_shared_refs *) R_ExternalPtrAddr(data);
  if (refs->table) refs->count_calls++;
  if (refs->reject) return R_BlankScalarString;
  mori_shared_ref_entry *found = mori_shared_ref_find(refs, object);
  if (found != NULL) {
    if (refs->table) return mori_shared_ref_name(found->index);
    if (found->index != refs->span) {
      refs->reject = 1;
      return R_BlankScalarString;
    }
    return R_NilValue;
  }
  if (refs->table) mori_shared_ref_root(refs, object);
  if (refs->cap == 0 || refs->used >= refs->cap / 2)
    mori_shared_ref_grow(refs);
  size_t at = mori_shared_ref_at(object, refs->cap);
  while (refs->entries[at].key != NULL) at = (at + 1) & (refs->cap - 1);
  refs->entries[at].key = object;
  refs->entries[at].index = refs->table ? refs->used + 1 : refs->span;
  refs->used++;
  return refs->table ? mori_shared_ref_name(refs->used) : R_NilValue;
}

static SEXP mori_shared_ref_write_hook(SEXP object, SEXP data) {
  mori_shared_refs *refs =
    (mori_shared_refs *) R_ExternalPtrAddr(data);
  refs->write_calls++;
  mori_shared_ref_entry *found = mori_shared_ref_find(refs, object);
  if (found == NULL || found->index == 0 || found->index > refs->used)
    Rf_error("mori: layout write disagrees with its size pass");
  return mori_shared_ref_name(found->index);
}

size_t mori_serialize_count_shared(SEXP object,
                                        mori_shared_refs *refs) {
  if (refs->span == SIZE_MAX)
    Rf_error("mori: too many serialized layout spans");
  refs->span++;
  mori_buf buf = {.buf = NULL, .len = 0, .cur = 0};
  struct R_outpstream_st out;
  SEXP data = PROTECT(R_MakeExternalPtr(refs, R_NilValue, R_NilValue));
  R_InitOutPStream(&out, (R_pstream_data_t) &buf, R_pstream_binary_format,
                   3, NULL, mori_count_bytes, mori_shared_ref_hook,
                   data);
  R_Serialize(object, &out);
  UNPROTECT(1);
  return refs->reject ? 0 : buf.cur;
}

SEXP mori_shared_ref_seal(mori_shared_refs *refs) {
  SEXP objects = VECTOR_ELT(refs->root, 0);
  SEXP sealed = Rf_allocVector(VECSXP, (R_xlen_t) refs->used);
  for (size_t i = 0; i < refs->used; i++)
    SET_VECTOR_ELT(sealed, (R_xlen_t) i, VECTOR_ELT(objects, (R_xlen_t) i));
  SET_VECTOR_ELT(refs->root, 0, sealed);
  return sealed;
}

#undef MORI_SHARED_REF_INITIAL_CAP

// Fixed-buffer counted write ---------------------------------------------------

static void mori_write_fixed(R_outpstream_t stream, void *src, int len) {
  mori_buf *buf = (mori_buf *) stream->data;
  size_t n = len < 0 ? SIZE_MAX : (size_t) len;
#ifdef MORI_TEST_HOOKS
  if (mori_test_view_mode() == MORI_TEST_VIEW_SHORT_SERIALIZE && n > 0) n--;
#endif
  if (buf->cur > buf->len || n > buf->len - buf->cur)
    Rf_error("mori: serialized stream exceeds destination capacity");
  memcpy(buf->buf + buf->cur, src, n);
  buf->cur += n;
}

size_t mori_serialize_into(unsigned char *dst, size_t capacity,
                                SEXP object) {

  mori_buf buf = {.buf = dst, .len = capacity, .cur = 0};
  struct R_outpstream_st out;

  R_InitOutPStream(&out, (R_pstream_data_t) &buf, R_pstream_binary_format,
                   3, NULL, mori_write_fixed, MORI_PERSIST_HOOK,
                   R_NilValue);
  R_Serialize(object, &out);

  return buf.cur;
}

size_t mori_serialize_into_shared(unsigned char *dst, size_t capacity,
                                       SEXP object, mori_shared_refs *refs) {
  mori_buf buf = {.buf = dst, .len = capacity, .cur = 0};
  struct R_outpstream_st out;
  SEXP data = PROTECT(R_MakeExternalPtr(refs, R_NilValue, R_NilValue));
  R_InitOutPStream(&out, (R_pstream_data_t) &buf, R_pstream_binary_format,
                   3, NULL, mori_write_fixed, mori_shared_ref_write_hook,
                   data);
  R_Serialize(object, &out);
  UNPROTECT(1);
  return buf.cur;
}

// Read callbacks for unserialize-from-buffer ---------------------------------

static void mori_read_bytes(R_inpstream_t stream, void *dst, int len) {
  mori_buf *buf = (mori_buf *) stream->data;
  size_t n = (size_t) len;
  /* a truncated stream fails the read: clamping would pad R_Unserialize's
     destination with uninitialized bytes, parsed as lengths and offsets */
  if (buf->cur > buf->len || n > buf->len - buf->cur)
    Rf_error("mori: corrupt payload stream");
  memcpy(dst, buf->buf + buf->cur, n);
  buf->cur += n;
}

SEXP mori_unserialize_from(unsigned char *src, size_t size) {

  mori_buf buf = {.buf = src, .len = size, .cur = 0};
  struct R_inpstream_st in;

  R_InitInPStream(&in, (R_pstream_data_t) &buf, R_pstream_binary_format,
                  NULL, mori_read_bytes, NULL, R_NilValue);
  return R_Unserialize(&in);
}

static SEXP mori_unserialize_table(const unsigned char *src, size_t size) {
  mori_buf buf = {.buf = (unsigned char *) src, .len = size, .cur = 0};
  struct R_inpstream_st in;
  R_InitInPStream(&in, (R_pstream_data_t) &buf, R_pstream_binary_format,
                  NULL, mori_read_bytes, NULL, R_NilValue);
  SEXP table = R_Unserialize(&in);
  if (buf.cur != buf.len || TYPEOF(table) != VECSXP)
    Rf_error("mori: invalid shared reference table");
  return table;
}

enum {
  MORI_TABLE_UNDECODED = 0,
  MORI_TABLE_DECODING = 1,
  MORI_TABLE_READY = 2,
  MORI_TABLE_POISONED = 3
};

static SEXP mori_root_decode_run(void *data) {
  mori_root_ctx *ctx = (mori_root_ctx *) data;
  return mori_unserialize_table(ctx->stream, ctx->size);
}

static void mori_root_decode_cleanup(void *data, Rboolean jump) {
  if (jump) ((mori_root_ctx *) data)->state = MORI_TABLE_POISONED;
}

static SEXP mori_root_table(mori_root_ctx *ctx) {
  if (ctx->state == MORI_TABLE_READY)
    return VECTOR_ELT(ctx->holder, 1);
  if (ctx->state != MORI_TABLE_UNDECODED)
    Rf_error("mori: invalid or unavailable shared reference table");
  ctx->state = MORI_TABLE_DECODING;
  ctx->decodes++;
  SEXP cont = PROTECT(R_MakeUnwindCont());
  SEXP table = R_UnwindProtect(mori_root_decode_run, ctx,
                               mori_root_decode_cleanup, ctx, cont);
  if (ctx->state == MORI_TABLE_POISONED) {
    UNPROTECT(1);
    Rf_error("mori: invalid shared reference table");
  }
  PROTECT(table);
  SET_VECTOR_ELT(ctx->holder, 1, table);
  ctx->state = MORI_TABLE_READY;
  UNPROTECT(2);
  return VECTOR_ELT(ctx->holder, 1);
}

SEXP mori_shared_read_name(SEXP name, mori_root_ctx *ctx) {
  if (TYPEOF(name) != STRSXP || XLENGTH(name) != 1)
    Rf_error("mori: invalid persistent name in serialized layout");
  SEXP chars = STRING_ELT(name, 0);
  if (chars == NA_STRING || LENGTH(chars) < 1 || CHAR(chars)[0] < '1' ||
      CHAR(chars)[0] > '9')
    Rf_error("mori: invalid persistent name in serialized layout");
  uint64_t index = 0;
  const int n = LENGTH(chars);
  const char *s = CHAR(chars);
  for (int i = 0; i < n; i++) {
    if (s[i] < '0' || s[i] > '9')
      Rf_error("mori: invalid persistent name in serialized layout");
    const unsigned int digit = (unsigned int) (s[i] - '0');
    if (index > (UINT64_MAX - digit) / 10)
      Rf_error("mori: persistent name overflows its table index");
    index = index * 10 + digit;
  }
  if (ctx == NULL || index == 0) Rf_error("mori: missing shared reference table");
  SEXP table = mori_root_table(ctx);
  if (index > (uint64_t) XLENGTH(table))
    Rf_error("mori: persistent name is past the shared reference table");
  return VECTOR_ELT(table, (R_xlen_t) index - 1);
}

static SEXP mori_shared_read_hook(SEXP name, SEXP data) {
  return mori_shared_read_name(
    name, (mori_root_ctx *) R_ExternalPtrAddr(data)
  );
}

SEXP mori_unserialize_shared(unsigned char *src, size_t size,
                                  mori_root_ctx *root_ctx) {
  mori_buf buf = {.buf = src, .len = size, .cur = 0};
  struct R_inpstream_st in;
  if (root_ctx == NULL)
    R_InitInPStream(&in, (R_pstream_data_t) &buf, R_pstream_binary_format,
                    NULL, mori_read_bytes, NULL, R_NilValue);
  else {
    SEXP data = PROTECT(R_MakeExternalPtr(root_ctx, R_NilValue, R_NilValue));
    R_InitInPStream(&in, (R_pstream_data_t) &buf, R_pstream_binary_format,
                    NULL, mori_read_bytes, mori_shared_read_hook, data);
    SEXP result = R_Unserialize(&in);
    UNPROTECT(1);
    return result;
  }
  return R_Unserialize(&in);
}

