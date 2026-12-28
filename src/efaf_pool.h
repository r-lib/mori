/* efaf_pool: pre-faulted POSIX-shm regions to receive fetched data.
 *
 * Why: first-touching a fresh shm destination costs ~0.48 s/GiB on one thread, more than
 * twice the RDMA read itself (phase1/RESULTS.md, phase1/fault_bench.c). This pool
 *   - populates pages with several threads (MADV_POPULATE_WRITE; ~4-8 threads is the sweet
 *     spot on c6i.32xlarge, 32 is slower than 8), so even a miss is ~3-4x faster, and
 *   - keeps likely sizes pre-faulted in the background, so a hit costs only page-table
 *     setup (mmap with MAP_POPULATE over resident pages).
 *
 * SIZE POLICY
 *   Sizes are grouped into classes: below 1 MiB the class is the length rounded up to 64 KiB;
 *   above that it is the length rounded up to 1/8 of its power-of-two floor (at most 12.5%
 *   slack, eight classes per octave). Idle entries are created at the class size; take()
 *   trims the entry to the exact byte length requested (the slack tail is freed), so the
 *   caller gets a file and mapping of exactly len bytes (mori regions have arbitrary sizes).
 *   Which classes are kept pre-faulted:
 *     - explicit: efaf_pool_reserve(len, count) pins `count` idle entries of len's class
 *       until it is called again with 0;
 *     - adaptive (default on): every take of a class sets that class's target to the number of
 *       takes seen in the last 2 s (at least 1, at most auto_max): enough spares for the takes that
 *       arrive while one entry is being rebuilt, so a repeated size is hit from the second fetch on
 *       and a sequential loop keeps about one spare, not many. A class nobody has taken from for idle_ttl_ms loses its
 *       target and its idle entries are freed, so idle memory does not stay behind.
 *   Total idle memory is capped by max_idle_bytes. A refill takes about 0.25 s per GiB, so a
 *   stream of fetches faster than that falls back to misses (still 3-4x faster than a
 *   single-threaded fault-in).
 *
 * Entries are named files /dev/shm/efaf_pool_<pid>_<seq> (Linux). take() can atomically
 * rename one to a caller-chosen final name so other local processes can map it by name.
 * Linux only. Thread safe. Returns 0 or a negative errno.
 */
#ifndef EFAF_POOL_H
#define EFAF_POOL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct efaf_pool efaf_pool;

typedef struct {            /* zero-initialize for defaults */
  size_t max_idle_bytes;    /* cap on pre-faulted bytes kept idle; default 8 GiB */
  int threads;              /* populate threads; default 8 */
  int disable_auto;         /* 1 = only explicit reserve() classes are pre-faulted */
  int auto_max;             /* adaptive target cap per class; default 4 */
  int idle_ttl_ms;          /* adaptive classes expire after this long without a take; default 30000 */
} efaf_pool_opts;

typedef struct {
  void *addr;               /* mapping of exactly len bytes, resident and writable */
  size_t len;               /* the requested length */
  int fd;                   /* caller owns; close it when done; st_size == len */
  int prefaulted;           /* 1: every page is resident (pool hit or eager miss); 0: lazy miss, see efaf_pool_take_ex */
  char name[64];            /* shm name ("/efaf_pool_..." or the final name given to take) */
} efaf_pool_region;

typedef struct {
  uint64_t hits, misses;    /* takes served from idle entries / created on the spot */
  uint64_t expired;         /* idle entries freed by the adaptive policy */
  uint64_t filled;          /* idle entries created by the background filler */
  size_t idle_bytes;        /* pre-faulted bytes currently idle */
  int idle_entries, classes;
} efaf_pool_stats;

int  efaf_pool_open(const efaf_pool_opts *o, efaf_pool **out);
void efaf_pool_close(efaf_pool *p);   /* stops the filler and unlinks idle entries */

/* The size class (bytes) a request of len bytes falls into. */
size_t efaf_pool_class_size(size_t len);

/* Keep `count` idle pre-faulted regions of len's class (0 removes the explicit pin; the
 * adaptive policy may still keep the class). Idle memory is capped by max_idle_bytes. */
int efaf_pool_reserve(efaf_pool *p, size_t len, int count);
/* Number of idle pre-faulted regions in len's class right now. */
int efaf_pool_idle(efaf_pool *p, size_t len);

/* Get a resident region of exactly len bytes. Hit: an idle entry of len's class, trimmed to len
 * (cheap). Miss: created and populated synchronously with the parallel populate. If final_name
 * (e.g. "/mori_1a2b_3c") is non-NULL the entry is renamed to it atomically, failing with
 * -EEXIST if that name is taken. The caller owns the region: munmap(addr, len), close(fd), and
 * shm_unlink(name) when finished. */
int efaf_pool_take(efaf_pool *p, size_t len, const char *final_name, efaf_pool_region *out);
/* As efaf_pool_take, but a miss with lazy != 0 only creates and maps the region (exact size, NOT populated; out->prefaulted = 0)
 * so the caller can populate it overlapped with the transfer (efaf_read_lazy). Hits are always populated. */
int efaf_pool_take_ex(efaf_pool *p, size_t len, const char *final_name, int lazy, efaf_pool_region *out);

void efaf_pool_counts(efaf_pool *p, uint64_t *hits, uint64_t *misses);
void efaf_pool_get_stats(efaf_pool *p, efaf_pool_stats *out);

/* Remove /dev/shm/efaf_pool_<pid>_* left behind by processes that no longer exist. Returns
 * the number removed. */
int efaf_pool_reap(void);

#ifdef __cplusplus
}
#endif
#endif
