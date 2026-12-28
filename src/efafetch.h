/* efafetch: fetch an immutable memory region from another node over AWS EFA.
 *
 * Phase 1 prototype for "mori remote regions" (see the project plan). One node
 * object plays both roles:
 *   - owner: efaf_publish(name, base, len) makes a local mapping readable by
 *     peers. Registration with the NIC happens lazily on the first lookup.
 *   - reader: efaf_lookup() asks a peer for (addr, rkey, len) of a named region
 *     over libfabric send/recv, efaf_read() pulls it with chunked, pipelined
 *     one-sided fi_read()s into a caller-owned buffer.
 *
 * Design notes (measured in phase0/RESULTS.md and phase1/RESULTS.md):
 *   - fabric "efa" (not efa-direct); never claims FI_MSG_PREFIX (breaks fi_read);
 *   - the RMA target must have the initiator in its AV before the read: the
 *     lookup request carries the reader's address and the owner inserts it;
 *   - the target keeps polling its CQ: a progress thread does that.
 *
 * LIFETIME PROTOCOL (who may free what, when)
 *   Guarantees:
 *     G1  A read never returns wrong or stale data: it completes with the owner's bytes
 *         or fails. The owner closes the NIC registration BEFORE it lets the memory go,
 *         so no DMA touches freed memory.
 *     G2  While a reader is mid-fetch the owner keeps the region alive, even if the
 *         owner's own copy was released in the meantime.
 *     G3  A reader that dies cannot pin a region forever (leases expire).
 *     G4  A region that was handed out (its identifier sent somewhere) but not yet
 *         fetched survives for a bounded grace period (efaf_hold).
 *   Mechanism:
 *     - Every successful lookup takes a PIN on the region with a lease (opts.lease_ms,
 *       default 5000). The library renews it at lease/3 from its progress thread for as long
 *       as the reader holds it (covering destination allocation and registration, not just the
 *       read itself; at most 5 minutes), and efaf_read releases it when it returns (success or
 *       failure). A pin that is neither
 *       renewed nor released expires after the lease and stops protecting the region.
 *     - efaf_retire(name, free_cb, ctx) is the GRACEFUL release by the owner: the region
 *       stops accepting new lookups once its hold window has passed, and the memory is
 *       freed (MR closed, then free_cb called exactly once) when there are no pins and
 *       the hold window is over. If that is already true, free_cb runs before
 *       efaf_retire returns, in the caller's thread; otherwise it runs later in the
 *       library's progress thread (so free_cb must be thread safe and must not call
 *       back into efafetch).
 *     - efaf_hold(name, ttl_ms) extends the hold window: "I just sent this region's
 *       identifier to someone; keep it fetchable for ttl_ms even if I retire it". In the
 *       mori integration this is what the identifier-emit step calls.
 *     - efaf_unpublish is the FORCE path: the MR closes immediately, in-flight remote
 *       reads fail, no callback is made (the caller frees the memory itself).
 *   Not covered: owner process death (the kernel drops the registration; readers see read
 *   errors or timeouts) and reader-side lifetime (the destination buffer is the caller's).
 *
 * Thread safety: all functions may be called from any thread; they serialize on
 * one internal lock. Return values: 0 on success, negative on failure, either
 * one of the EFAF_E* codes below or a negated libfabric error (-FI_*).
 */
#ifndef EFAFETCH_H
#define EFAFETCH_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EFAF_ADDR_MAX 64   /* EFA endpoint names are 32 bytes; room to spare */
#define EFAF_NAME_MAX 96   /* region names (mori names are <= 30 chars) */

enum {
  EFAF_OK        = 0,
  EFAF_ENOTFOUND = -1001,  /* peer has no (more) published region with that name */
  EFAF_ETIMEDOUT = -1002,
  EFAF_EPROTO    = -1003,  /* malformed or unexpected message */
  EFAF_EINVAL    = -1005,
  EFAF_ENOMEM    = -1006,
  EFAF_EREG      = -1007   /* peer failed to register the region with the NIC */
};

typedef struct efaf_node efaf_node;

typedef struct {
  uint8_t bytes[EFAF_ADDR_MAX];
  size_t len;
} efaf_addr;                /* opaque endpoint address; ship it out of band */

typedef uint64_t efaf_peer; /* handle from efaf_peer_add (an fi_addr_t) */

typedef struct {            /* from efaf_lookup; single use (efaf_read or efaf_release consumes the pin) */
  efaf_peer peer;
  uint64_t addr;            /* remote virtual address of the region */
  uint64_t rkey;            /* remote key from the owner's MR */
  uint64_t len;             /* region length in bytes */
  uint64_t pin;             /* lease on the region at the owner; 0 = none */
  uint32_t lease_ms;        /* lease the owner granted */
  uint32_t pad_;
  int64_t t_ns;             /* local monotonic time the pin was granted */
} efaf_remote;

typedef struct {            /* zero-initialize for defaults */
  const char *fabric;       /* default "efa" */
  size_t chunk;             /* bytes per fi_read, default 4 MiB */
  size_t window;            /* reads in flight, default 16 */
  int idle_us;              /* progress thread sleep when idle; 0 = yield-spin */
  int lease_ms;             /* owner side: lease granted to readers, default 5000 */
  int disable_renew;        /* reader side: do not renew pins (testing only) */
  const unsigned char *token; /* 16-byte shared secret, NULL = none. Readers send it with every lookup; an owner that has one
                               * drops lookups carrying a different token BEFORE adding the requester to its address vector, so a
                               * peer without the token can neither look up nor RDMA-read anything (it simply times out). */
} efaf_opts;

typedef struct {            /* where fetched bytes land */
  void *(*alloc)(size_t len, void *ctx);          /* returns NULL on failure */
  void (*release)(void *buf, size_t len, void *ctx); /* called if the read fails; may be NULL */
  void *ctx;
} efaf_region_ops;

typedef void (*efaf_free_fn)(void *base, size_t len, void *ctx);

/* Owner-side RESOLVER: lets the owner serve regions it never published explicitly. On a lookup for
 * an unknown name the library calls resolve(name, ...). On success (return 0) the resolver hands back
 * a mapping (base, len) it owns and, optionally, a free callback; the library registers it with the
 * NIC and serves it as an EPHEMERAL region: it behaves exactly like a retired region with a hold
 * window of hold_ms (see the lifetime protocol), so it stays fetchable for hold_ms, is kept alive by
 * pins, and is freed (MR closed, then *free_cb called) once nothing needs it. Repeated lookups of
 * the same name while it lives reuse it. The resolver runs on the library's progress thread under
 * its lock: it must be quick, thread safe and must not call back into efafetch. It decides what
 * may be exposed (e.g. only names with a given prefix): the library does no access control. */
typedef int (*efaf_resolve_fn)(const char *name, void **base, size_t *len,
                               efaf_free_fn *free_cb, void **free_ctx, void *ctx);
int efaf_set_resolver(efaf_node *n, efaf_resolve_fn fn, void *ctx, int hold_ms);

typedef struct {
  int retired;              /* efaf_retire was called */
  int pins;                 /* live reader leases */
  int64_t hold_ms_left;     /* remaining hold window, 0 if none */
} efaf_region_info;

typedef struct {
  uint64_t lookups, pins_granted, pins_released, pins_expired, renewals, regions_freed, denied;   /* denied: lookups dropped for a wrong token */
  int pins_now, regions;    /* regions = published or retired-but-not-yet-freed */
} efaf_stats;

const char *efaf_strerror(int rc);

int  efaf_node_open(const efaf_opts *opts, efaf_node **out);
/* Frees nothing the caller owns; retired regions still waiting get their free_cb called. */
void efaf_node_close(efaf_node *n);
int  efaf_node_addr(efaf_node *n, efaf_addr *out);
void efaf_node_stats(efaf_node *n, efaf_stats *out);

/* owner role */
int efaf_publish(efaf_node *n, const char *name, void *base, size_t len);
int efaf_retire(efaf_node *n, const char *name, efaf_free_fn free_cb, void *ctx);
int efaf_hold(efaf_node *n, const char *name, int ttl_ms);
int efaf_unpublish(efaf_node *n, const char *name);   /* force; see above */
int efaf_region_info_get(efaf_node *n, const char *name, efaf_region_info *out);

/* reader role. timeout_ms <= 0 means the default of 30000. */
int efaf_peer_add(efaf_node *n, const efaf_addr *a, efaf_peer *out);
int efaf_lookup(efaf_node *n, efaf_peer peer, const char *name, int timeout_ms, efaf_remote *out);
/* dst must hold at least rem->len bytes and stay valid until this returns. Consumes the
 * pin (releases it on every path). On timeout the destination MR is closed to cancel
 * in-flight reads; if the provider does not drain them within 3 s the call still returns
 * EFAF_ETIMEDOUT and dst must be treated as poisoned (do not reuse it). */
int efaf_read(efaf_node *n, efaf_remote *rem, void *dst, size_t dstlen, int timeout_ms);
/* Like efaf_read, but dst has NOT been populated (fresh shm or anonymous memory). The buffer is split into
 * segments of about seg_bytes (rounded up to a multiple of the read chunk); a helper thread populates a segment
 * (MADV_POPULATE_WRITE in `threads` parallel slices) and registers it with the NIC while reads of the earlier segments
 * are in flight, so page-fault time hides behind transfer time instead of adding to it. Falls back to
 * populate + efaf_read for buffers of fewer than two segments. Same pin, timeout and poisoning rules as efaf_read;
 * a populate failure (e.g. out of space) is returned as a negative errno. */
int efaf_read_lazy(efaf_node *n, efaf_remote *rem, void *dst, size_t dstlen, int timeout_ms, size_t seg_bytes, int threads);
/* Swarm fetch (see SWARM.md): like efaf_read_lazy, but the owner hands each segment of the object to exactly one reading node, which publishes it
 * as `<name>#<k>` once complete; every node reads the segments it lacks from their holders. The owner's link carries the object once instead of once
 * per node. `rem` is the lookup of `name` at the owner (its pin is the fallback source and is consumed as in efaf_read). Silent, dead or stalled holders
 * are replaced by the owner for the segments concerned; only a failure of the owner fails the fetch. If the owner does not support it (or the object has
 * fewer than two segments) this is efaf_read_lazy. Fill in `*sw` (zero = defaults) and read the counters from it afterwards. */
typedef struct {
  size_t seg_bytes;         /* segment size; 0 = automatic: object size / 16 clamped to 32..256 MiB, and objects below 256 MiB are read whole (measured: phase5/RESULTS.md section 14) */
  int threads;              /* populate threads, default 8 */
  int hold_ms;              /* how long a finished segment stays fetchable by other nodes, default 30000 */
  int peer_timeout_ms;      /* a holder that does not answer within this is given up for the fetch, default 1000 */
  int stall_ms;             /* a segment read from a peer that makes no progress this long is re-read from the owner, default 3000 */
  uint32_t segs, segs_owner, segs_peer, fallbacks;   /* out: segments in total / completed from the owner / from peers / re-read from the owner after a peer failed */
} efaf_swarm;
int efaf_read_swarm(efaf_node *n, efaf_remote *rem, const char *name, void *dst, size_t dstlen, int timeout_ms, efaf_swarm *sw);
/* Give the pin back without reading (e.g. the destination allocation failed). */
int efaf_release(efaf_node *n, efaf_remote *rem);
/* lookup + alloc + read in one call. On success buf and len describe the bytes. */
int efaf_fetch(efaf_node *n, efaf_peer peer, const char *name, const efaf_region_ops *ops,
               int timeout_ms, void **buf, size_t *len);

#ifdef __cplusplus
}
#endif
#endif
