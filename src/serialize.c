/* Generated from mizu by tools/vendor.sh — do not edit.
   Upstream: https://github.com/shikokuchuo/mizu
   Ref: 2794eec95e3f35a7a16e18f6d50a0e582e0898e3 (commit 2794eec95e3f35a7a16e18f6d50a0e582e0898e3, 2026-12-05T13:04:05Z)
   Source: mizu src/serialize.c — the exact-size serialize streams. */

#include "mori.h"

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
                   3, NULL, mori_count_bytes, NULL, R_NilValue);
  R_Serialize(object, &out);

  return buf.cur;
}

// Fixed-buffer counted write ---------------------------------------------------

static void mori_write_fixed(R_outpstream_t stream, void *src, int len) {
  mori_buf *buf = (mori_buf *) stream->data;
  size_t n = len < 0 ? SIZE_MAX : (size_t) len;
#ifdef MORI_TEST_HOOKS
  if (mizu_test_view_mode() == MORI_TEST_VIEW_SHORT_SERIALIZE && n > 0) n--;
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
                   3, NULL, mori_write_fixed, NULL, R_NilValue);
  R_Serialize(object, &out);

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

