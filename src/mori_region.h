/* Generated from libmizu by tools/vendor.sh — do not edit.
   Upstream: https://github.com/shikokuchuo/libmizu
   Ref: 1a2a9be7ee7146882c96ab146aba4c10b05d4fc7 (commit 1a2a9be7ee7146882c96ab146aba4c10b05d4fc7, 2026-12-31T13:51:18Z)
   Source: libmizu region declarations and layout helpers (assembled). */











#ifndef MORI_REGION_H
#define MORI_REGION_H

#include <stddef.h>
#include <stdint.h>
#include <stdatomic.h>
#include <string.h>



#ifndef _WIN32
#  include <sys/types.h>
#endif








#if defined(__linux__)
#  include <sys/mman.h>
#  ifndef MADV_POPULATE_WRITE
#    define MADV_POPULATE_WRITE 23
#  endif
#  ifndef MADV_COLLAPSE
#    define MADV_COLLAPSE 25
#  endif
#endif


#define MORI_API



#if defined(__GNUC__) || defined(__clang__)
#  define MORI_MAYBE_UNUSED __attribute__((unused))
#else
#  define MORI_MAYBE_UNUSED
#endif




#if defined(_MSC_VER)
#  define MORI_COLD
#else
#  define MORI_COLD __attribute__((cold))
#endif






#ifdef __cplusplus
#  define MORI_STATIC_ASSERT static_assert
#else
#  define MORI_STATIC_ASSERT _Static_assert
#endif


#define MORI_ATOMIC(T) _Atomic T
#define MORI_ZC_REFCOUNT_OFF ((size_t) 24)
#define MORI_ZC_FLAGS_OFF    ((size_t) 28)




#define MORI_ASSERT(cond) ((void) 0)

typedef struct mori_shm_s mori_shm;







typedef enum mori_status_e {
  MORI_OK = 0,
  MORI_FULL,
  MORI_TIMEOUT,
  MORI_CLOSED,
  MORI_PEER_GONE,
  MORI_ERR
} mori_status;



typedef enum mori_errcat_e {
  MORI_ERRCAT_NONE = 0,
  MORI_ERRCAT_NOSPACE,
  MORI_ERRCAT_NOMEMORY,
  MORI_ERRCAT_EXISTS,
  MORI_ERRCAT_EXHAUSTED,
  MORI_ERRCAT_STOPPED,
  MORI_ERRCAT_STAGE,
  MORI_ERRCAT_INTERRUPTED,
  MORI_ERRCAT_OTHER,
  MORI_ERRCAT_NOT_PORTABLE
} mori_errcat;








typedef enum mori_type_e {
  MORI_TYPE_LGL = 10,
  MORI_TYPE_INT = 13,
  MORI_TYPE_REAL = 14,
  MORI_TYPE_CPLX = 15,
  MORI_TYPE_STR = 16,
  MORI_TYPE_VEC = 19,
  MORI_TYPE_RAW = 24,
  MORI_TYPE_INT64 = 32,
  MORI_TYPE_TENSOR = 34

} mori_type;

MORI_STATIC_ASSERT(MORI_TYPE_STR == 16 && MORI_TYPE_VEC == 19 &&
                   MORI_TYPE_RAW == 24 && MORI_TYPE_INT64 == 32 &&
                   MORI_TYPE_TENSOR == 34,
                   "wire type tags keep their allocated values");




#define MORI_NA_INT32      INT32_MIN
#define MORI_NA_INT64      INT64_MIN
#define MORI_NA_REAL_R_BITS 0x7FF00000000007A2ULL
#define MORI_NA_REAL_BITS  0x7FF80000000007A2ULL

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

















#define MORI_HDR_FLAGS_OFF      ((size_t) 32)
#define MORI_HDR_FLAG_S4        1u
#define MORI_HDR_FLAG_MORL_TABLE 2u
#define MORI_HDR_FLAGS_ALL \
  (MORI_HDR_FLAG_S4 | MORI_HDR_FLAG_MORL_TABLE)

















#define MORI_HDR_VALID_OFF   ((size_t) 40)
#define MORI_HDR_VALID_COUNT ((size_t) 48)
#define MORI_VALID_ABSENT    0
#define MORI_VALID_NA_FREE   (-1)








#define MORI_MORL_TABLE_OFF         ((size_t) 56)
#define MORI_MORL_TABLE_PREFIX_SIZE ((size_t) 8)




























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

#define MORI_MAGIC_VEC    0x4D4F5248u
#define MORI_MAGIC_STR    0x4D4F5253u
#define MORI_MAGIC_LIST   0x4D4F524Cu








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

#define MORI_NAME_MAX 30

MORI_STATIC_ASSERT(MORI_NAME_MAX <= UINT8_MAX,
                   "the region name length fits its wire-sized byte field");





#if defined(__GNUC__) || defined(__clang__)
#  define MORI_EXT_INLINE static inline __attribute__((unused))
#else
#  define MORI_EXT_INLINE static inline
#endif




#ifdef _WIN32
#  define MORI_PREFIX_LITERAL "Local\\mori_"
#else
#  define MORI_PREFIX_LITERAL "/mori_"
#endif

#define MORI_REGION_ALIGN64(x) (((x) + 63) & ~(size_t) 63)

MORI_STATIC_ASSERT(MORI_REGION_ALIGN64(1) == 64 && MORI_REGION_ALIGN64(64) == 64 &&
                   MORI_REGION_ALIGN64(65) == 128,
                   "the 64-byte section round-up keeps its boundary geometry");






#define MORI_ZC_FLOOR     ((size_t) 32768)
#define MORI_ZC_FLOOR_RAW ((size_t) (256 << 10))

MORI_STATIC_ASSERT(MORI_ZC_FLOOR < MORI_ZC_FLOOR_RAW,
                   "the channel raw floor exceeds the general zc floor");



#define MORI_OPEN_CACHE_MAX  16

MORI_STATIC_ASSERT(MORI_OPEN_CACHE_MAX == 16,
                   "binding view caches share the core cache bound");


#define MORI_POOL_SLOT_MIN 128u






#define MORI_CODEC_MAGIC 0x52u
#define MORI_PYMIZU_CODEC_MAGIC 0x50u
#define MORI_PYMIZU_BUNDLE_MAGIC 0x51u

#define MORI_PYMIZU_PICKLE_MAGIC 0x80u

#define MORI_INTEROP_MAGIC 0x49u

#define MORI_RSER_MAGIC_B 0x42u
#define MORI_RSER_MAGIC_X 0x58u
#define MORI_RSER_MAGIC_A 0x41u

MORI_STATIC_ASSERT(MORI_CODEC_MAGIC == 0x52u &&
                   MORI_PYMIZU_CODEC_MAGIC == 0x50u &&
                   MORI_PYMIZU_BUNDLE_MAGIC == 0x51u &&
                   MORI_PYMIZU_PICKLE_MAGIC == 0x80u &&
                   MORI_INTEROP_MAGIC == 0x49u &&
                   MORI_RSER_MAGIC_B == 0x42u && MORI_RSER_MAGIC_X == 0x58u &&
                   MORI_RSER_MAGIC_A == 0x41u,
                   "the first-byte codec registry keeps its allocated magics");



MORI_EXT_INLINE int mori_stream_is_r_private(uint8_t b) {
  return b == MORI_RSER_MAGIC_B || b == MORI_RSER_MAGIC_X ||
         b == MORI_RSER_MAGIC_A;
}











#define MORI_LANG_NONE   0u
#define MORI_LANG_BYTES  1u
#define MORI_LANG_R      2u
#define MORI_LANG_PYTHON 3u

MORI_STATIC_ASSERT(MORI_LANG_NONE == 0 && MORI_LANG_BYTES == 1 &&
                   MORI_LANG_R == 2 && MORI_LANG_PYTHON == 3,
                   "language identifiers keep their registry values");










#define MORI_CAP_MORS  (1u << 0)
#define MORI_CAP_ATTRS (1u << 1)

#define MORI_CAP_MORL  (1u << 2)
#define MORI_CAP_TASKREF (1u << 3)


#define MORI_CAP_MORL_REF (1u << 4)

#define MORI_CAP_MORL_TSN (1u << 5)

#define MORI_CAP_MORL_U64V (1u << 6)

#define MORI_CAP_LABELED (1u << 7)



#define MORI_CAP_ORDERED (1u << 8)



#define MORI_CAP_LABELED_STR (1u << 9)


#define MORI_CAP_LABELED_FACTOR (1u << 10)


#define MORI_CAP_MORT (1u << 11)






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









struct mori_shm_s {
  void *addr;
  size_t size;
  char name[MORI_NAME_MAX];
  uint8_t name_len;
  unsigned int pid;
  uint8_t collapsed;



  uint8_t view_rw;

  MORI_ATOMIC(uint32_t) refs;

#ifdef _WIN32
  void *handle;
#endif
};







MORI_API void mori_err_describe(mori_errcat, const char **summary,
                              const char **hint);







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





typedef struct mori_mors_geom_s {
  int64_t validity;
  int64_t offsets;
  int64_t encoding;
  int64_t data;
} mori_mors_geom;





typedef struct mori_morl_entry_s {
  int64_t data_offset;
  int64_t data_size;
  int32_t sexptype;
  int32_t attrs_size;
  int64_t length;
  int64_t valid[2];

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

  case MORI_TYPE_TENSOR:
  default:           return 0;
  }
}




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



typedef enum mori_validity_e {
  MORI_VALIDITY_BITMAP = 0,
  MORI_VALIDITY_LAZY = 1,
  MORI_VALIDITY_NA_FREE = 2
} mori_validity;

MORI_STATIC_ASSERT(MORI_VALIDITY_BITMAP == 0 && MORI_VALIDITY_LAZY == 1 &&
                   MORI_VALIDITY_NA_FREE == 2,
                   "validity classifier states keep their source values");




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





MORI_EXT_INLINE int mori_ext_valid_ok(int64_t off, int64_t count,
                                     uint64_t n, size_t size) {
  if (off == MORI_VALID_ABSENT)
    return count == MORI_VALID_ABSENT || count == MORI_VALID_NA_FREE;
  if (count < 0 || (uint64_t) count > n || (off & 63) != 0) return 0;
  const uint64_t bytes = (n + 7) / 8;
  return (uint64_t) off <= (uint64_t) size &&
         bytes <= (uint64_t) size - (uint64_t) off;
}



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




MORI_EXT_INLINE void mori_morh_validity_set(void *base, int64_t off,
                                          int64_t count) {
  mori_ext_morh_validity_set_impl(base, off, count);
}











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
  if (tag == MORI_MORL_TAG_REMOTE) {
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





MORI_EXT_INLINE uint64_t mori_na_build(int type, uint8_t *bitmap,
                                     const void *src, uint64_t n,
                                     uint64_t bit_off) {
  return mori_ext_na_build_impl(type, bitmap, src, n, bit_off);
}







MORI_EXT_INLINE int mori_morl_table(const void *base, size_t size,
                                   int64_t table[2]) {
  return mori_ext_morl_table_impl(base, size, table);
}





MORI_EXT_INLINE int mori_morl_elem(const void *base, size_t size, int64_t i,
                                 mori_morl_entry *elem) {
  return mori_ext_morl_elem_impl(base, size, i, elem);
}




#define MORI_LIVENESS_DIR_ENV "MORI_LIVENESS_DIR"



mori_errcat mori_shm_create_stack(mori_shm *shm, size_t size);
int mori_shm_open_stack(mori_shm *shm, const char *name);


mori_errcat mori_shm_create_heap(mori_shm **out, size_t size);
mori_shm *mori_shm_open_heap(const char *name);



#ifndef _WIN32
int mori_shm_os_open(const char *name, int flags, mode_t mode);



int mori_shm_map_named(mori_shm *shm, const char *name, int oflag, int prot,
                      int mapflags);
#endif


void mori_shm_close_stack(mori_shm *shm, int unlink);



mori_shm *mori_shm_alloc(void);
void mori_shm_close_heap(mori_shm *shm, int unlink);




#define MORI_HUGE_EXTENT ((size_t) 2 << 20)






void *mori_mmap_aligned(int fd, size_t size, int prot, int flags);







static inline MORI_MAYBE_UNUSED int mori_shm_set_name(mori_shm *shm,
                                                     const char *name) {
  size_t nl = strlen(name);
  if (nl >= sizeof(shm->name)) return -1;
  memcpy(shm->name, name, nl);
  shm->name[nl] = '\0';
  shm->name_len = (uint8_t) nl;
  return 0;
}




#ifndef _WIN32
int mori_posix_temp_dir(char *buf, size_t size);
#endif





void mori_log_teardown(void);
#ifdef MORI_TEST_HOOKS
long mori_log_trunc_min(void);
#endif



#define MORI_SHM_PID_CONSUMER 0u



void mori_shm_host_release(mori_shm *shm);









MORI_API char **mori_shm_reap(int *n);


#endif
