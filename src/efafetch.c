// efafetch: see efafetch.h (including the lifetime protocol). Written against libfabric 2.7 (efa provider).
#define _GNU_SOURCE
#include "efafetch.h"

#include <errno.h>
#include <pthread.h>
#include <rdma/fabric.h>
#include <rdma/fi_cm.h>
#include <rdma/fi_domain.h>
#include <rdma/fi_endpoint.h>
#include <rdma/fi_eq.h>
#include <rdma/fi_errno.h>
#include <rdma/fi_rma.h>
#include <sched.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define MAGIC 0x45464632u /* 'EFF2': wire protocol version with pins */
enum { MSG_LOOKUP = 1, MSG_REPLY = 2, MSG_RELEASE = 3, MSG_RENEW = 4, MSG_SEGREQ = 5 };
#define SEG_ASSIGN 0xffffffffu          /* MSG_SEGREQ: "give me the next unassigned segment" */
#define SEG_NONE UINT64_MAX             /* reply: no segment left to assign */
enum { OP_RECV = 1, OP_READ = 2 };
#define NSLOTS 64
#define SLOT_SZ 512
#define DEFAULT_TIMEOUT_MS 30000
#define DEFAULT_LEASE_MS 5000
#define DRAIN_MS 3000

struct msg_hdr { uint32_t magic; uint16_t type; uint16_t pad; uint64_t id; };
struct msg_lookup {
  struct msg_hdr h;
  uint32_t addrlen, seg;         /* seg: MSG_SEGREQ only (SEG_ASSIGN or a segment index) */
  uint8_t token[16];             /* shared secret of the requester's group (all zero if none) */
  uint32_t segmb, pad2;          /* MSG_SEGREQ: segment size hint in MiB */
  uint8_t addr[EFAF_ADDR_MAX];   /* the requester's endpoint name */
  char name[EFAF_NAME_MAX];
};
struct msg_reply {
  struct msg_hdr h;
  int32_t status; uint32_t lease_ms;
  uint64_t raddr, rkey, len, pin;
  uint32_t addrlen, pad2;        /* MSG_SEGREQ replies: the holder's endpoint name */
  uint8_t addr[EFAF_ADDR_MAX];
};
struct msg_pin { struct msg_hdr h; uint64_t pin; };   /* RELEASE and RENEW */
_Static_assert(sizeof(struct msg_lookup) <= SLOT_SZ, "lookup must fit a slot");
_Static_assert(sizeof(struct msg_reply) <= SLOT_SZ, "reply must fit a slot");

// Anything posted to the provider starts with `struct op`, so the CQ's
// op_context pointer can be cast back to it.
struct op { struct fi_context2 ctx; int kind; };
struct slot { struct op op; int needs_repost; uint8_t buf[SLOT_SZ]; };

struct rdchunk { struct op op; struct rdreq *req; uint32_t seg; };
struct rdreq { size_t done; int err; size_t *segdone; int *segerr; struct rdchunk c[]; };   /* segdone/segerr: swarm reads only */

struct lookup_wait { uint64_t id; int done; struct msg_reply reply; struct lookup_wait *next; };
struct pub {
  char name[EFAF_NAME_MAX]; void *base; size_t len; struct fid_mr *mr; uint64_t rkey;
  int retired, pins; int64_t keep_until_ns;            /* hold window end (monotonic ns) */
  efaf_free_fn free_cb; void *free_ctx;
  struct pub *next;
};
/* Owner side of a swarm fetch: which node holds which segment of one object (see SWARM.md). */
struct swarm { char name[EFAF_NAME_MAX]; size_t len, seg; uint32_t nseg, next; efaf_addr *holder; int64_t born_ns, last_ns; struct swarm *nx; };
#define SWARM_TTL_NS (120LL * 1000000000LL)       /* a table is forgotten after this, or after SWARM_IDLE_NS without a request */
#define SWARM_IDLE_NS (8LL * 1000000000LL)
struct pinrec { uint64_t id; struct pub *p; int64_t deadline_ns; struct pinrec *next; };
struct freeitem { struct freeitem *next; efaf_free_fn cb; void *base; size_t len; void *ctx; };
struct peer { efaf_addr a; fi_addr_t fi; };
/* A pin this node holds as a READER. The progress thread renews it on the caller's behalf, so the
   lease survives slow destination registration or allocation between lookup and read. */
struct held { uint64_t pin; fi_addr_t peer; int lease_ms; int64_t last_ns, give_up_ns; struct held *next; };
#define MAX_PIN_HOLD_MS 300000   /* stop renewing a pin nobody released after 5 minutes */
struct pendsend { struct pendsend *next; fi_addr_t to; struct msg_reply m; };

struct efaf_node {
  struct fi_info *info;
  struct fid_fabric *fabric;
  struct fid_domain *domain;
  struct fid_av *av;
  struct fid_cq *cq;
  struct fid_ep *ep;
  efaf_addr me;

  pthread_mutex_t lock;       // guards everything below and every libfabric call
  pthread_cond_t cv;          // broadcast on every completion batch
  pthread_t th;
  int stop;

  struct slot *slots;
  struct fid_mr *slot_mr;
  void *slot_desc;
  int nrepost;

  struct swarm *swarms;             /* owner side: segment tables of objects being swarm-fetched */
  struct pub *pubs; int nretired;
  struct pinrec *pins; uint64_t next_pin;
  struct held *held;
  struct peer *peers; size_t npeers, cappeers;
  struct lookup_wait *waits;
  uint64_t next_id;
  struct pendsend *pend_head, *pend_tail;
  efaf_stats st;

  size_t chunk, window;
  int idle_us, lease_ms, disable_renew, mr_unlocked, has_token;
  int active_reads;                 /* reads in flight in this process (protected by lock); with pins_now > 0 it keeps the progress thread polling */
  uint8_t token[16];
  efaf_resolve_fn resolver; void *resolver_ctx; int resolve_hold_ms;
};

static void elog(const char *fmt, ...) {
  va_list ap; va_start(ap, fmt);
  fputs("efafetch: ", stderr); vfprintf(stderr, fmt, ap); fputc('\n', stderr);
  va_end(ap);
}

const char *efaf_strerror(int rc) {
  switch (rc) {
    case EFAF_OK: return "success";
    case EFAF_ENOTFOUND: return "region not published by peer";
    case EFAF_ETIMEDOUT: return "timed out";
    case EFAF_EPROTO: return "protocol error";
    case EFAF_EINVAL: return "invalid argument";
    case EFAF_ENOMEM: return "out of memory";
    case EFAF_EREG: return "peer could not register the region";
    default: return rc < 0 ? fi_strerror(-rc) : "unknown";
  }
}

// ---- time helpers --------------------------------------------------------------
static int64_t now_ns(void) {
  struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
  return (int64_t) t.tv_sec * 1000000000LL + t.tv_nsec;
}
static struct timespec ts_of_ns(int64_t ns) {
  struct timespec t; t.tv_sec = (time_t) (ns / 1000000000LL); t.tv_nsec = (long) (ns % 1000000000LL); return t;
}
static struct timespec mono_after_ms(long ms) { return ts_of_ns(now_ns() + (int64_t) ms * 1000000LL); }
static int past(const struct timespec *dl) { return now_ns() >= (int64_t) dl->tv_sec * 1000000000LL + dl->tv_nsec; }
static struct timespec earlier(struct timespec a, struct timespec b) {
  return (a.tv_sec < b.tv_sec || (a.tv_sec == b.tv_sec && a.tv_nsec < b.tv_nsec)) ? a : b;
}

// ---- peers (AV entries; duplicates are undefined behaviour on EFA) --------------
static int peer_add_locked(struct efaf_node *n, const efaf_addr *a, fi_addr_t *out) {
  if (a->len == 0 || a->len > EFAF_ADDR_MAX) return EFAF_EINVAL;
  for (size_t i = 0; i < n->npeers; i++)
    if (n->peers[i].a.len == a->len && memcmp(n->peers[i].a.bytes, a->bytes, a->len) == 0) {
      *out = n->peers[i].fi; return 0;
    }
  fi_addr_t fi;
  int rc = fi_av_insert(n->av, a->bytes, 1, &fi, 0, NULL);
  if (rc != 1) return rc < 0 ? rc : -FI_EINVAL;
  if (n->npeers == n->cappeers) {
    size_t cap = n->cappeers ? n->cappeers * 2 : 16;
    struct peer *p = realloc(n->peers, cap * sizeof *p);
    if (!p) return EFAF_ENOMEM;
    n->peers = p; n->cappeers = cap;
  }
  n->peers[n->npeers].a = *a; n->peers[n->npeers].fi = fi; n->npeers++;
  *out = fi;
  return 0;
}

// ---- sending (inject: no completion, buffer reusable immediately) ----------------
static void send_reply_locked(struct efaf_node *n, fi_addr_t to, const struct msg_reply *r) {
  if (!n->pend_head) {
    ssize_t rc = fi_inject(n->ep, r, sizeof *r, to);
    if (rc == 0) return;
    if (rc != -FI_EAGAIN) { elog("reply inject failed: %s", fi_strerror((int) -rc)); return; }
  }
  struct pendsend *p = malloc(sizeof *p);   // queue and retry from the progress loop
  if (!p) { elog("out of memory queueing reply"); return; }
  p->next = NULL; p->to = to; p->m = *r;
  if (n->pend_tail) n->pend_tail->next = p; else n->pend_head = p;
  n->pend_tail = p;
}

static void flush_pending_locked(struct efaf_node *n) {
  while (n->pend_head) {
    struct pendsend *p = n->pend_head;
    ssize_t rc = fi_inject(n->ep, &p->m, sizeof p->m, p->to);
    if (rc == -FI_EAGAIN) return;
    if (rc != 0) elog("queued reply inject failed: %s", fi_strerror((int) -rc));
    n->pend_head = p->next; if (!n->pend_head) n->pend_tail = NULL;
    free(p);
  }
}

static ssize_t send_pin_msg_locked(struct efaf_node *n, fi_addr_t to, int type, uint64_t pin) {
  struct msg_pin m; memset(&m, 0, sizeof m);
  m.h.magic = MAGIC; m.h.type = (uint16_t) type; m.pin = pin;
  return fi_inject(n->ep, &m, sizeof m, to);
}

// ---- owner side: pins, sweep, lookup handling -------------------------------------
static void free_pins_of_locked(struct efaf_node *n, struct pub *p) {
  for (struct pinrec **pp = &n->pins; *pp;) {
    struct pinrec *r = *pp;
    if (r->p == p) { *pp = r->next; free(r); n->st.pins_now--; } else pp = &r->next;
  }
  p->pins = 0;
}

// Expires stale pins and frees retired regions that are no longer needed (MR closed first).
// Returns callbacks to run AFTER the lock is released.
static struct freeitem *sweep_locked(struct efaf_node *n) {
  if (!n->pins && !n->nretired) return NULL;
  int64_t now = now_ns();
  for (struct pinrec **pp = &n->pins; *pp;) {
    struct pinrec *r = *pp;
    if (r->deadline_ns <= now) { *pp = r->next; r->p->pins--; n->st.pins_expired++; n->st.pins_now--; free(r); }
    else pp = &r->next;
  }
  struct freeitem *fl = NULL;
  for (struct pub **pp = &n->pubs; *pp;) {
    struct pub *p = *pp;
    if (p->retired && p->pins == 0 && now >= p->keep_until_ns) {
      *pp = p->next; n->nretired--; n->st.regions_freed++;
      if (p->mr) fi_close(&p->mr->fid);               // G1: registration gone before the memory is released
      if (p->free_cb) {
        struct freeitem *it = malloc(sizeof *it);
        if (it) { it->cb = p->free_cb; it->base = p->base; it->len = p->len; it->ctx = p->free_ctx; it->next = fl; fl = it; }
        else elog("out of memory: free callback for %s skipped", p->name);
      }
      free(p);
    } else pp = &p->next;
  }
  return fl;
}

static void run_free(struct freeitem *fl) {
  while (fl) { struct freeitem *nx = fl->next; fl->cb(fl->base, fl->len, fl->ctx); free(fl); fl = nx; }
}

// The published region called `name`; an unknown name is offered to the owner's resolver, which makes it an ephemeral region.
static struct pub *pub_for_name_locked(struct efaf_node *n, const char *name) {
  struct pub *p = n->pubs;
  while (p && strcmp(p->name, name) != 0) p = p->next;
  if (!p && n->resolver) {              // unknown name: ask the owner's resolver, serve the result as an ephemeral region
    void *rbase = NULL; size_t rlen = 0; efaf_free_fn rfree = NULL; void *rfctx = NULL;
    if (n->resolver(name, &rbase, &rlen, &rfree, &rfctx, n->resolver_ctx) == 0 && rbase && rlen) {
      struct pub *e = calloc(1, sizeof *e);
      if (e) {
        snprintf(e->name, sizeof e->name, "%s", name);
        e->base = rbase; e->len = rlen; e->retired = 1; e->free_cb = rfree; e->free_ctx = rfctx;
        e->keep_until_ns = now_ns() + (int64_t) n->resolve_hold_ms * 1000000LL;
        e->next = n->pubs; n->pubs = e; n->nretired++; p = e;
      } else if (rfree) rfree(rbase, rlen, rfctx);
    }
  }
  return p;
}

static void handle_lookup_locked(struct efaf_node *n, const struct msg_lookup *m) {
  struct msg_reply r; memset(&r, 0, sizeof r);
  r.h.magic = MAGIC; r.h.type = MSG_REPLY; r.h.id = m->h.id;
  efaf_addr from; memset(&from, 0, sizeof from);
  if (n->has_token) {                    // constant-time compare; a wrong token is dropped without AV insert and without a reply
    unsigned char d = 0; for (int i = 0; i < 16; i++) d |= (unsigned char) (m->token[i] ^ n->token[i]);
    if (d) { n->st.denied++; return; }
  }
  if (m->addrlen == 0 || m->addrlen > EFAF_ADDR_MAX) { elog("lookup with bad address length %u", m->addrlen); return; }
  from.len = m->addrlen; memcpy(from.bytes, m->addr, m->addrlen);
  fi_addr_t to;
  int rc = peer_add_locked(n, &from, &to);   // the RMA target must know the initiator
  if (rc) { elog("cannot add requester to AV: %s", efaf_strerror(rc)); return; }
  n->st.lookups++;

  if (memchr(m->name, 0, EFAF_NAME_MAX) == NULL) { r.status = EFAF_EINVAL; send_reply_locked(n, to, &r); return; }
  struct pub *p = pub_for_name_locked(n, m->name);
  // A retired region only serves new lookups while its hold window is open.
  if (!p || (p->retired && now_ns() >= p->keep_until_ns)) { r.status = EFAF_ENOTFOUND; send_reply_locked(n, to, &r); return; }
  if (!p->mr) {
    rc = fi_mr_reg(n->domain, p->base, p->len, FI_REMOTE_READ, 0, 0, 0, &p->mr, NULL);
    if (rc) { elog("fi_mr_reg(%s, %zu) failed: %s", p->name, p->len, fi_strerror(-rc)); p->mr = NULL; r.status = EFAF_EREG; send_reply_locked(n, to, &r); return; }
    p->rkey = fi_mr_key(p->mr);
  }
  struct pinrec *pin = malloc(sizeof *pin);
  if (!pin) { r.status = EFAF_ENOMEM; send_reply_locked(n, to, &r); return; }
  pin->id = ++n->next_pin; pin->p = p; pin->deadline_ns = now_ns() + (int64_t) n->lease_ms * 1000000LL;
  pin->next = n->pins; n->pins = pin; p->pins++; n->st.pins_granted++; n->st.pins_now++;
  r.status = 0; r.lease_ms = (uint32_t) n->lease_ms; r.pin = pin->id;
  r.raddr = (uint64_t)(uintptr_t) p->base; r.rkey = p->rkey; r.len = p->len;
  send_reply_locked(n, to, &r);
}

// MSG_SEGREQ at the owner: hand out the next unassigned segment of `name` (seg == SEG_ASSIGN) or tell who holds segment `seg`.
static void handle_segreq_locked(struct efaf_node *n, const struct msg_lookup *m) {
  struct msg_reply r; memset(&r, 0, sizeof r);
  r.h.magic = MAGIC; r.h.type = MSG_REPLY; r.h.id = m->h.id;
  if (n->has_token) {
    unsigned char d = 0; for (int i = 0; i < 16; i++) d |= (unsigned char) (m->token[i] ^ n->token[i]);
    if (d) { n->st.denied++; return; }
  }
  if (m->addrlen == 0 || m->addrlen > EFAF_ADDR_MAX) return;
  efaf_addr from; memset(&from, 0, sizeof from);
  from.len = m->addrlen; memcpy(from.bytes, m->addr, m->addrlen);
  fi_addr_t to;
  if (peer_add_locked(n, &from, &to)) return;
  if (memchr(m->name, 0, EFAF_NAME_MAX) == NULL) { r.status = EFAF_EINVAL; send_reply_locked(n, to, &r); return; }
  struct pub *p = pub_for_name_locked(n, m->name);
  // unlike a new lookup, a table request is also served after the hold window as long as readers still hold pins on the region (a fetch can outlast the window)
  if (!p || (p->retired && p->pins == 0 && now_ns() >= p->keep_until_ns)) { r.status = EFAF_ENOTFOUND; send_reply_locked(n, to, &r); return; }
  int64_t now = now_ns();
  for (struct swarm **pp = &n->swarms; *pp;) {                       // forget old tables
    struct swarm *s = *pp;
    if (now - s->born_ns > SWARM_TTL_NS || now - s->last_ns > SWARM_IDLE_NS) { *pp = s->nx; free(s->holder); free(s); } else pp = &s->nx;
  }
  struct swarm *s = n->swarms;
  while (s && strcmp(s->name, m->name) != 0) s = s->nx;
  if (!s) {
    size_t seg = m->segmb ? (size_t) m->segmb << 20 : (size_t) 256 << 20;
    if (seg < n->chunk) seg = n->chunk;
    seg = (seg + n->chunk - 1) / n->chunk * n->chunk;
    s = calloc(1, sizeof *s);
    if (s) {
      s->nseg = (uint32_t) ((p->len + seg - 1) / seg);
      s->holder = calloc(s->nseg ? s->nseg : 1, sizeof(efaf_addr));
      if (!s->holder) { free(s); s = NULL; }
    }
    if (!s) { r.status = EFAF_ENOMEM; send_reply_locked(n, to, &r); return; }
    snprintf(s->name, sizeof s->name, "%s", m->name); s->len = p->len; s->seg = seg; s->born_ns = s->last_ns = now;
    s->nx = n->swarms; n->swarms = s;
  }
  s->last_ns = now;
  r.len = s->seg; r.rkey = s->nseg; r.pin = s->next;
  if (m->seg == SEG_ASSIGN) {
    if (s->next < s->nseg) { uint32_t k = s->next++; s->holder[k] = from; r.raddr = k; } else r.raddr = SEG_NONE;
  } else if (m->seg >= s->nseg) r.status = EFAF_EINVAL;
  else if (m->seg >= s->next) r.status = EFAF_ENOTFOUND;             // not assigned yet
  else { r.raddr = m->seg; r.addrlen = (uint32_t) s->holder[m->seg].len; memcpy(r.addr, s->holder[m->seg].bytes, s->holder[m->seg].len); }
  send_reply_locked(n, to, &r);
}

static void handle_pin_msg_locked(struct efaf_node *n, const struct msg_pin *m) {
  for (struct pinrec **pp = &n->pins; *pp; pp = &(*pp)->next) {
    struct pinrec *r = *pp;
    if (r->id != m->pin) continue;
    if (m->h.type == MSG_RENEW) { r->deadline_ns = now_ns() + (int64_t) n->lease_ms * 1000000LL; n->st.renewals++; }
    else { *pp = r->next; r->p->pins--; n->st.pins_released++; n->st.pins_now--; free(r); }
    return;
  }
  // unknown pin: already expired or released; nothing to do
}

// ---- reader side: handle a REPLY --------------------------------------------------
static void handle_reply_locked(struct efaf_node *n, const struct msg_reply *r) {
  for (struct lookup_wait *w = n->waits; w; w = w->next)
    if (w->id == r->h.id) { w->reply = *r; w->done = 1; return; }
  // late reply for a lookup that already timed out: its pin (if any) expires by lease
}

static void repost_slot_locked(struct efaf_node *n, struct slot *s) {
  s->op.kind = OP_RECV;
  ssize_t rc = fi_recv(n->ep, s->buf, SLOT_SZ, n->slot_desc, FI_ADDR_UNSPEC, &s->op.ctx);
  if (rc == 0) { s->needs_repost = 0; return; }
  if (rc == -FI_EAGAIN) { if (!s->needs_repost) n->nrepost++; s->needs_repost = 1; return; }
  elog("fi_recv repost failed: %s (slot lost)", fi_strerror((int) -rc));
}

static void dispatch_recv_locked(struct efaf_node *n, struct slot *s, size_t len) {
  if (len >= sizeof(struct msg_hdr)) {
    const struct msg_hdr *h = (const struct msg_hdr *) s->buf;
    if (h->magic == MAGIC && h->type == MSG_LOOKUP && len >= sizeof(struct msg_lookup))
      handle_lookup_locked(n, (const struct msg_lookup *) s->buf);
    else if (h->magic == MAGIC && h->type == MSG_SEGREQ && len >= sizeof(struct msg_lookup))
      handle_segreq_locked(n, (const struct msg_lookup *) s->buf);
    else if (h->magic == MAGIC && h->type == MSG_REPLY && len >= sizeof(struct msg_reply))
      handle_reply_locked(n, (const struct msg_reply *) s->buf);
    else if (h->magic == MAGIC && (h->type == MSG_RELEASE || h->type == MSG_RENEW) && len >= sizeof(struct msg_pin))
      handle_pin_msg_locked(n, (const struct msg_pin *) s->buf);
    else elog("dropping unexpected message (type %u, %zu bytes)", h->type, len);
  }
  repost_slot_locked(n, s);
}

// Returns 1 if it did any work.
static int progress_once_locked(struct efaf_node *n) {
  int did = 0;
  flush_pending_locked(n);
  if (n->nrepost) {
    for (int i = 0; i < NSLOTS; i++) if (n->slots[i].needs_repost) { n->nrepost--; repost_slot_locked(n, &n->slots[i]); }
  }
  struct fi_cq_msg_entry e[16];
  ssize_t r = fi_cq_read(n->cq, e, 16);
  if (r > 0) {
    for (ssize_t i = 0; i < r; i++) {
      struct op *op = e[i].op_context;
      if (!op) continue;
      if (op->kind == OP_RECV) dispatch_recv_locked(n, (struct slot *) op, e[i].len);
      else if (op->kind == OP_READ) { struct rdchunk *rc_ = (struct rdchunk *) op; rc_->req->done++; if (rc_->req->segdone) rc_->req->segdone[rc_->seg]++; }
    }
    did = 1;
  } else if (r == -FI_EAVAIL) {
    struct fi_cq_err_entry err; memset(&err, 0, sizeof err);
    if (fi_cq_readerr(n->cq, &err, 0) > 0) {
      struct op *op = err.op_context;
      char msg[128] = "";
      fi_cq_strerror(n->cq, err.prov_errno, err.err_data, msg, sizeof msg);
      if (op && op->kind == OP_READ) {
        struct rdchunk *rc_ = (struct rdchunk *) op; struct rdreq *rq = rc_->req;
        if (rq->segerr) { if (!rq->segerr[rc_->seg]) rq->segerr[rc_->seg] = err.err; } else if (!rq->err) rq->err = err.err;
        rq->done++; if (rq->segdone) rq->segdone[rc_->seg]++;
      } else if (op && op->kind == OP_RECV) {
        elog("recv completion error: %s (%s)", fi_strerror(err.err), msg);
        repost_slot_locked(n, (struct slot *) op);
      } else {
        if (err.err != FI_ENOTCONN) elog("provider error completion without context: %s (%s)", fi_strerror(err.err), msg);   // sends to a dead peer
      }
    }
    did = 1;
  } else if (r != -FI_EAGAIN) {
    elog("fi_cq_read: %s", fi_strerror((int) -r));
  }
  if (did) pthread_cond_broadcast(&n->cv);
  return did;
}

static void renew_held_locked(struct efaf_node *n) {
  if (!n->held) return;
  int64_t now = now_ns();
  for (struct held **pp = &n->held; *pp;) {
    struct held *h = *pp;
    if (now >= h->give_up_ns) { *pp = h->next; free(h); continue; }     // leaked pin: let the lease run out
    if (!n->disable_renew && now - h->last_ns >= (int64_t) h->lease_ms * 1000000LL / 3 &&
        send_pin_msg_locked(n, h->peer, MSG_RENEW, h->pin) == 0)
      h->last_ns = now;                                                 // on EAGAIN: try again next pass
    pp = &h->next;
  }
}

static void held_remove_locked(struct efaf_node *n, uint64_t pin) {
  for (struct held **pp = &n->held; *pp; pp = &(*pp)->next)
    if ((*pp)->pin == pin) { struct held *h = *pp; *pp = h->next; free(h); return; }
}

static void *progress_main(void *arg) {
  struct efaf_node *n = arg;
  for (;;) {
    pthread_mutex_lock(&n->lock);
    if (n->stop) { pthread_mutex_unlock(&n->lock); break; }
    int did = progress_once_locked(n);
    renew_held_locked(n);
    struct freeitem *fl = sweep_locked(n);
    if (fl) pthread_cond_broadcast(&n->cv);
    // Poll hard while a transfer is going on (we are reading, or readers hold pins on us: with emulated reads the owner's
    // progress thread IS the data path); sleep idle_us only when nothing is happening, so an idle process costs ~nothing.
    int hot = n->active_reads > 0 || n->st.pins_now > 0;
    pthread_mutex_unlock(&n->lock);
    run_free(fl);                          // owner callbacks run without our lock held
    if (!did) { if (n->idle_us > 0 && !hot) usleep((useconds_t) n->idle_us); else sched_yield(); }
  }
  return NULL;
}

// ---- open / close ---------------------------------------------------------------
int efaf_node_open(const efaf_opts *o, efaf_node **out) {
  *out = NULL;
  struct efaf_node *n = calloc(1, sizeof *n);
  if (!n) return EFAF_ENOMEM;
  n->chunk = (o && o->chunk) ? o->chunk : (size_t) 4 << 20;
  n->window = (o && o->window) ? o->window : 16;
  if (o && o->token) { memcpy(n->token, o->token, 16); n->has_token = 1; }
  n->idle_us = o ? o->idle_us : 0;
  n->lease_ms = (o && o->lease_ms > 0) ? o->lease_ms : DEFAULT_LEASE_MS;
  n->disable_renew = o ? o->disable_renew : 0;
  pthread_mutex_init(&n->lock, NULL);
  pthread_condattr_t ca; pthread_condattr_init(&ca); pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
  pthread_cond_init(&n->cv, &ca); pthread_condattr_destroy(&ca);

  const char *fabname = (o && o->fabric) ? o->fabric : "efa";
  struct fi_info *hints = fi_allocinfo();
  if (!hints) { free(n); return EFAF_ENOMEM; }
  hints->fabric_attr->prov_name = strdup("efa");
  hints->fabric_attr->name = strdup(fabname);
  hints->ep_attr->type = FI_EP_RDM;
  hints->caps = FI_MSG | FI_RMA | FI_READ | FI_REMOTE_READ;
  hints->mode = FI_CONTEXT2;   // NEVER FI_MSG_PREFIX: it shifts local offsets and breaks fi_read
  hints->domain_attr->mr_mode = FI_MR_LOCAL | FI_MR_ALLOCATED | FI_MR_PROV_KEY | FI_MR_VIRT_ADDR;
  hints->domain_attr->threading = FI_THREAD_SAFE;
  int rc = fi_getinfo(FI_VERSION(1, 18), NULL, NULL, 0, hints, &n->info);
  fi_freeinfo(hints);
  if (rc) { elog("fi_getinfo(efa, fabric=%s): %s", fabname, fi_strerror(-rc)); goto fail; }
  if (n->info->ep_attr->msg_prefix_size != 0) { elog("message prefix active; refusing"); rc = EFAF_EINVAL; goto fail; }
  if (n->info->tx_attr->inject_size < sizeof(struct msg_lookup)) {
    elog("fabric %s inject size %zu is too small for control messages; use the efa fabric",
         n->info->fabric_attr->name, n->info->tx_attr->inject_size);
    rc = EFAF_EINVAL; goto fail;
  }
  // With FI_THREAD_SAFE the provider locks internally, so a slow fi_mr_reg of a fresh buffer need not
  // run under our lock (which would stall the progress thread for seconds).
  n->mr_unlocked = n->info->domain_attr->threading == FI_THREAD_SAFE;
  if ((rc = fi_fabric(n->info->fabric_attr, &n->fabric, NULL))) goto fail;
  if ((rc = fi_domain(n->fabric, n->info, &n->domain, NULL))) goto fail;
  struct fi_av_attr av_attr = { .type = FI_AV_TABLE, .count = 64 };
  if ((rc = fi_av_open(n->domain, &av_attr, &n->av, NULL))) goto fail;
  struct fi_cq_attr cq_attr = { .format = FI_CQ_FORMAT_MSG, .size = 4096, .wait_obj = FI_WAIT_NONE };
  if ((rc = fi_cq_open(n->domain, &cq_attr, &n->cq, NULL))) goto fail;
  if ((rc = fi_endpoint(n->domain, n->info, &n->ep, NULL))) goto fail;
  if ((rc = fi_ep_bind(n->ep, &n->av->fid, 0))) goto fail;
  if ((rc = fi_ep_bind(n->ep, &n->cq->fid, FI_TRANSMIT | FI_RECV))) goto fail;
  if ((rc = fi_enable(n->ep))) goto fail;
  n->me.len = sizeof n->me.bytes;
  if ((rc = fi_getname(&n->ep->fid, n->me.bytes, &n->me.len))) goto fail;

  void *mem;
  if (posix_memalign(&mem, 4096, sizeof(struct slot) * NSLOTS)) { rc = EFAF_ENOMEM; goto fail; }
  memset(mem, 0, sizeof(struct slot) * NSLOTS);
  n->slots = mem;
  if ((rc = fi_mr_reg(n->domain, n->slots, sizeof(struct slot) * NSLOTS, FI_SEND | FI_RECV, 0, 0, 0, &n->slot_mr, NULL))) goto fail;
  n->slot_desc = fi_mr_desc(n->slot_mr);
  for (int i = 0; i < NSLOTS; i++) repost_slot_locked(n, &n->slots[i]);
  if (pthread_create(&n->th, NULL, progress_main, n)) { rc = -FI_EAGAIN; goto fail; }
  *out = n;
  return 0;

fail:
  if (rc < 0 && rc > -1000) elog("open failed: %s", fi_strerror(-rc));
  // Nothing has been published and the thread is not running: tear down what exists.
  if (n->slot_mr) fi_close(&n->slot_mr->fid);
  if (n->ep) fi_close(&n->ep->fid);
  if (n->cq) fi_close(&n->cq->fid);
  if (n->av) fi_close(&n->av->fid);
  if (n->domain) fi_close(&n->domain->fid);
  if (n->fabric) fi_close(&n->fabric->fid);
  if (n->info) fi_freeinfo(n->info);
  free(n->slots); free(n);
  return rc ? rc : -FI_EINVAL;
}

void efaf_node_close(efaf_node *n) {
  if (!n) return;
  pthread_mutex_lock(&n->lock); n->stop = 1; pthread_mutex_unlock(&n->lock);
  pthread_join(n->th, NULL);
  struct freeitem *fl = NULL;
  for (struct pub *p = n->pubs, *nx; p; p = nx) {
    nx = p->next;
    if (p->mr) fi_close(&p->mr->fid);
    if (p->retired && p->free_cb) {          // the owner still wants to hear about retired regions
      struct freeitem *it = malloc(sizeof *it);
      if (it) { it->cb = p->free_cb; it->base = p->base; it->len = p->len; it->ctx = p->free_ctx; it->next = fl; fl = it; }
    }
    free(p);
  }
  for (struct swarm *s = n->swarms, *nx; s; s = nx) { nx = s->nx; free(s->holder); free(s); }
  for (struct pinrec *r = n->pins, *nx; r; r = nx) { nx = r->next; free(r); }
  for (struct held *h = n->held, *nx; h; h = nx) { nx = h->next; free(h); }
  for (struct pendsend *p = n->pend_head, *nx; p; p = nx) { nx = p->next; free(p); }
  fi_close(&n->slot_mr->fid);
  fi_close(&n->ep->fid); fi_close(&n->cq->fid); fi_close(&n->av->fid);
  fi_close(&n->domain->fid); fi_close(&n->fabric->fid);
  fi_freeinfo(n->info);
  run_free(fl);
  free(n->slots); free(n->peers); free(n);
}

int efaf_node_addr(efaf_node *n, efaf_addr *out) { *out = n->me; return 0; }

int efaf_set_resolver(efaf_node *n, efaf_resolve_fn fn, void *ctx, int hold_ms) {
  pthread_mutex_lock(&n->lock);
  n->resolver = fn; n->resolver_ctx = ctx; n->resolve_hold_ms = hold_ms > 0 ? hold_ms : 5000;
  pthread_mutex_unlock(&n->lock);
  return 0;
}

void efaf_node_stats(efaf_node *n, efaf_stats *out) {
  pthread_mutex_lock(&n->lock);
  *out = n->st; out->regions = 0;
  for (struct pub *p = n->pubs; p; p = p->next) out->regions++;
  pthread_mutex_unlock(&n->lock);
}

// ---- owner role -------------------------------------------------------------------
int efaf_publish(efaf_node *n, const char *name, void *base, size_t len) {
  if (!name || !base || len == 0 || strlen(name) >= EFAF_NAME_MAX) return EFAF_EINVAL;
  struct pub *p = calloc(1, sizeof *p);
  if (!p) return EFAF_ENOMEM;
  strcpy(p->name, name); p->base = base; p->len = len;
  pthread_mutex_lock(&n->lock);
  for (struct pub *q = n->pubs; q; q = q->next)
    if (strcmp(q->name, name) == 0) { pthread_mutex_unlock(&n->lock); free(p); return EFAF_EINVAL; }
  p->next = n->pubs; n->pubs = p;
  pthread_mutex_unlock(&n->lock);
  return 0;
}

static struct pub *find_pub_locked(struct efaf_node *n, const char *name) {
  struct pub *p = n->pubs;
  while (p && strcmp(p->name, name) != 0) p = p->next;
  return p;
}

int efaf_retire(efaf_node *n, const char *name, efaf_free_fn free_cb, void *ctx) {
  pthread_mutex_lock(&n->lock);
  struct pub *p = find_pub_locked(n, name);
  if (!p) { pthread_mutex_unlock(&n->lock); return EFAF_ENOTFOUND; }
  if (p->retired) { pthread_mutex_unlock(&n->lock); return EFAF_EINVAL; }
  p->retired = 1; n->nretired++; p->free_cb = free_cb; p->free_ctx = ctx;
  struct freeitem *fl = sweep_locked(n);   // frees right away if nothing needs it
  pthread_mutex_unlock(&n->lock);
  run_free(fl);
  return 0;
}

int efaf_hold(efaf_node *n, const char *name, int ttl_ms) {
  if (ttl_ms < 0) return EFAF_EINVAL;
  pthread_mutex_lock(&n->lock);
  struct pub *p = find_pub_locked(n, name);
  if (!p) { pthread_mutex_unlock(&n->lock); return EFAF_ENOTFOUND; }
  int64_t until = now_ns() + (int64_t) ttl_ms * 1000000LL;
  if (until > p->keep_until_ns) p->keep_until_ns = until;
  pthread_mutex_unlock(&n->lock);
  return 0;
}

int efaf_unpublish(efaf_node *n, const char *name) {
  pthread_mutex_lock(&n->lock);
  struct pub **pp = &n->pubs;
  while (*pp && strcmp((*pp)->name, name) != 0) pp = &(*pp)->next;
  struct pub *p = *pp;
  if (p) {
    *pp = p->next;
    if (p->retired) n->nretired--;
    free_pins_of_locked(n, p);
    if (p->mr) fi_close(&p->mr->fid);   // in-flight remote reads fail rather than see stale data
  }
  pthread_mutex_unlock(&n->lock);
  if (!p) return EFAF_ENOTFOUND;
  free(p);
  return 0;
}

int efaf_region_info_get(efaf_node *n, const char *name, efaf_region_info *out) {
  pthread_mutex_lock(&n->lock);
  struct pub *p = find_pub_locked(n, name);
  if (!p) { pthread_mutex_unlock(&n->lock); return EFAF_ENOTFOUND; }
  out->retired = p->retired; out->pins = p->pins;
  int64_t left = (p->keep_until_ns - now_ns()) / 1000000LL;
  out->hold_ms_left = left > 0 ? left : 0;
  pthread_mutex_unlock(&n->lock);
  return 0;
}

// ---- reader role ------------------------------------------------------------------
int efaf_peer_add(efaf_node *n, const efaf_addr *a, efaf_peer *out) {
  fi_addr_t fi;
  pthread_mutex_lock(&n->lock);
  int rc = peer_add_locked(n, a, &fi);
  pthread_mutex_unlock(&n->lock);
  if (rc == 0) *out = fi;
  return rc;
}

int efaf_lookup(efaf_node *n, efaf_peer peer, const char *name, int timeout_ms, efaf_remote *out) {
  if (!name || strlen(name) >= EFAF_NAME_MAX) return EFAF_EINVAL;
  struct timespec dl = mono_after_ms(timeout_ms > 0 ? timeout_ms : DEFAULT_TIMEOUT_MS);
  struct msg_lookup m; memset(&m, 0, sizeof m);
  m.h.magic = MAGIC; m.h.type = MSG_LOOKUP;
  m.addrlen = (uint32_t) n->me.len; memcpy(m.addr, n->me.bytes, n->me.len);
  if (n->has_token) memcpy(m.token, n->token, 16);
  strcpy(m.name, name);
  struct lookup_wait w; memset(&w, 0, sizeof w);

  pthread_mutex_lock(&n->lock);
  w.id = m.h.id = ++n->next_id;
  w.next = n->waits; n->waits = &w;
  int rc = 0;
  for (;;) {
    ssize_t r = fi_inject(n->ep, &m, sizeof m, (fi_addr_t) peer);
    if (r == 0) break;
    if (r != -FI_EAGAIN) { rc = (int) r; break; }
    if (past(&dl)) { rc = EFAF_ETIMEDOUT; break; }
    struct timespec t = earlier(mono_after_ms(1), dl);
    pthread_cond_timedwait(&n->cv, &n->lock, &t);
  }
  while (rc == 0 && !w.done) {
    if (past(&dl)) { rc = EFAF_ETIMEDOUT; break; }
    pthread_cond_timedwait(&n->cv, &n->lock, &dl);
  }
  for (struct lookup_wait **pp = &n->waits; *pp; pp = &(*pp)->next)   // w lives on our stack: always unlink
    if (*pp == &w) { *pp = w.next; break; }
  int64_t t_ns = now_ns();
  pthread_mutex_unlock(&n->lock);
  if (rc) return rc;
  if (w.reply.status != 0) return w.reply.status;
  out->peer = peer; out->addr = w.reply.raddr; out->rkey = w.reply.rkey; out->len = w.reply.len;
  out->pin = w.reply.pin; out->lease_ms = w.reply.lease_ms; out->pad_ = 0; out->t_ns = t_ns;
  if (out->pin && out->lease_ms) {
    struct held *h = malloc(sizeof *h);
    if (h) {
      h->pin = out->pin; h->peer = (fi_addr_t) peer; h->lease_ms = (int) out->lease_ms;
      h->last_ns = t_ns; h->give_up_ns = t_ns + (int64_t) MAX_PIN_HOLD_MS * 1000000LL;
      pthread_mutex_lock(&n->lock); h->next = n->held; n->held = h; pthread_mutex_unlock(&n->lock);
    }   // without a record the pin still works, it just is not renewed
  }
  return 0;
}

int efaf_release(efaf_node *n, efaf_remote *rem) {
  if (!rem->pin) return 0;
  struct timespec dl = mono_after_ms(200);
  pthread_mutex_lock(&n->lock);
  held_remove_locked(n, rem->pin);
  ssize_t r;
  while ((r = send_pin_msg_locked(n, (fi_addr_t) rem->peer, MSG_RELEASE, rem->pin)) == -FI_EAGAIN && !past(&dl)) {
    struct timespec t = earlier(mono_after_ms(1), dl);
    pthread_cond_timedwait(&n->cv, &n->lock, &t);
  }
  pthread_mutex_unlock(&n->lock);
  rem->pin = 0;       // if the release did not go out, the lease expiry covers it
  return r == 0 ? 0 : (int) r;
}

int efaf_read(efaf_node *n, efaf_remote *rem, void *dst, size_t dstlen, int timeout_ms) {
  if (!rem->pin) return EFAF_EINVAL;               // single-use: look the region up again
  if (dstlen < rem->len) { efaf_release(n, rem); return EFAF_EINVAL; }
  if (rem->len == 0) { efaf_release(n, rem); return 0; }
  struct timespec dl = mono_after_ms(timeout_ms > 0 ? timeout_ms : DEFAULT_TIMEOUT_MS);
  size_t chunk = n->chunk, window = n->window;
  size_t nchunks = (size_t) ((rem->len + chunk - 1) / chunk);
  struct rdreq *req = calloc(1, sizeof *req + nchunks * sizeof(struct rdchunk));
  if (!req) { efaf_release(n, rem); return EFAF_ENOMEM; }
  for (size_t i = 0; i < nchunks; i++) { req->c[i].op.kind = OP_READ; req->c[i].req = req; }

  // Registering a fresh buffer faults its pages in (~0.5 s/GiB): do it outside our lock when the provider
  // allows, and rely on the progress thread renewing our pin meanwhile (see renew_held_locked).
  struct fid_mr *mr = NULL;
  const uint64_t acc = FI_READ | FI_WRITE | FI_SEND | FI_RECV;
  int rc;
  if (n->mr_unlocked) rc = fi_mr_reg(n->domain, dst, rem->len, acc, 0, 0, 0, &mr, NULL);
  else { pthread_mutex_lock(&n->lock); rc = fi_mr_reg(n->domain, dst, rem->len, acc, 0, 0, 0, &mr, NULL); pthread_mutex_unlock(&n->lock); }
  if (rc) {
    elog("fi_mr_reg(dst, %llu) failed: %s", (unsigned long long) rem->len, fi_strerror(-rc));
    free(req); efaf_release(n, rem); return rc;
  }
  void *desc = fi_mr_desc(mr);
  pthread_mutex_lock(&n->lock);
  n->active_reads++;

  size_t submitted = 0;
  int timed_out = 0;
  for (;;) {
    int eagain = 0;
    while (!req->err && submitted < nchunks && submitted - req->done < window) {
      size_t off = submitted * chunk, sz = rem->len - off < chunk ? (size_t) (rem->len - off) : chunk;
      ssize_t r = fi_read(n->ep, (char *) dst + off, sz, desc, (fi_addr_t) rem->peer, rem->addr + off, rem->rkey, &req->c[submitted].op.ctx);
      if (r == -FI_EAGAIN) { eagain = 1; break; }
      if (r < 0) { req->err = (int) -r; break; }
      submitted++;
    }
    if (req->done == submitted && (req->err || submitted == nchunks)) break;
    if (past(&dl)) { timed_out = 1; break; }
    struct timespec t = eagain ? earlier(mono_after_ms(1), dl) : dl;
    pthread_cond_timedwait(&n->cv, &n->lock, &t);
  }

  int leaked = 0;
  if (req->done < submitted) {
    // Timed out with reads in flight: closing the MR cancels them (libfabric >= 2.7 on both ends).
    fi_close(&mr->fid); mr = NULL;
    struct timespec dd = mono_after_ms(DRAIN_MS);
    while (req->done < submitted && !past(&dd)) pthread_cond_timedwait(&n->cv, &n->lock, &dd);
    if (req->done < submitted) { leaked = 1; elog("%zu reads did not drain after MR close; leaking request, dst is poisoned", submitted - req->done); }
  }
  if (mr) fi_close(&mr->fid);
  int err = req->err;
  n->active_reads--;
  pthread_mutex_unlock(&n->lock);
  if (!leaked) free(req);
  efaf_release(n, rem);                            // the pin goes back on every path
  if (timed_out) return EFAF_ETIMEDOUT;
  return err ? -err : 0;
}

// ---- lazy (pipelined) read: populate + register segment k+1 while segment k is being read -------------
#ifndef MADV_POPULATE_WRITE
#define MADV_POPULATE_WRITE 23
#endif
#ifndef MADV_HUGEPAGE
#define MADV_HUGEPAGE 14
#endif
struct pslice { char *p; size_t len; int rc; };
static void *pslice_main(void *a) {
  struct pslice *s = a;
  if (madvise(s->p, s->len, MADV_POPULATE_WRITE) == 0) { s->rc = 0; return NULL; }
  if (errno != EINVAL && errno != ENOSYS) { s->rc = errno == EFAULT ? -ENOSPC : -errno; return NULL; }   // on tmpfs a full file system shows up as EFAULT (the fault would raise SIGBUS)
  for (size_t off = 0; off < s->len; off += 4096) s->p[off] = 0;          // old kernel: touch each page
  s->rc = 0;
  return NULL;
}
// base must be page aligned. Returns 0 or a negative errno.
static int populate_range(char *base, size_t len, int threads) {
  madvise(base, len, MADV_HUGEPAGE);                    // tmpfs mounted huge=advise: ask for 2 MiB pages (ignored elsewhere)
  const size_t min_slice = (size_t) 32 << 20;
  int k = (int) (len / min_slice); if (k < 1) k = 1; if (k > threads) k = threads; if (k > 32) k = 32; if (k < 1) k = 1;
  pthread_t th[32]; struct pslice sl[32]; int started[32] = {0};
  size_t per = (len / (size_t) k) & ~(size_t) 4095;
  for (int i = 0; i < k; i++) { sl[i].p = base + (size_t) i * per; sl[i].len = i == k - 1 ? len - (size_t) i * per : per; sl[i].rc = 0; }
  for (int i = 1; i < k; i++) started[i] = pthread_create(&th[i], NULL, pslice_main, &sl[i]) == 0;
  pslice_main(&sl[0]);
  for (int i = 1; i < k; i++) { if (started[i]) pthread_join(th[i], NULL); else pslice_main(&sl[i]); }
  int rc = 0;
  for (int i = 0; i < k; i++) if (sl[i].rc) rc = sl[i].rc;
  return rc;
}

struct lazyprep {
  struct efaf_node *n; char *dst; size_t len, seg, nseg; int threads;
  struct fid_mr **mr; size_t ready; int err, stop;       // ready/err/stop are protected by n->lock
};
static void *lazyprep_main(void *a) {
  struct lazyprep *p = a; struct efaf_node *n = p->n;
  const uint64_t acc = FI_READ | FI_WRITE | FI_SEND | FI_RECV;
  for (size_t k = 0; k < p->nseg; k++) {
    pthread_mutex_lock(&n->lock); int stop = p->stop; pthread_mutex_unlock(&n->lock);
    if (stop) break;
    size_t off = k * p->seg, sl = p->len - off < p->seg ? p->len - off : p->seg;
    int rc = populate_range(p->dst + off, sl, p->threads);
    struct fid_mr *mr = NULL;
    if (!rc) {
      if (n->mr_unlocked) rc = fi_mr_reg(n->domain, p->dst + off, sl, acc, 0, 0, 0, &mr, NULL);
      else { pthread_mutex_lock(&n->lock); rc = fi_mr_reg(n->domain, p->dst + off, sl, acc, 0, 0, 0, &mr, NULL); pthread_mutex_unlock(&n->lock); }
    }
    pthread_mutex_lock(&n->lock);
    if (rc) p->err = -rc; else { p->mr[k] = mr; p->ready = k + 1; }
    pthread_cond_broadcast(&n->cv);
    pthread_mutex_unlock(&n->lock);
    if (rc) break;
  }
  return NULL;
}

int efaf_read_lazy(efaf_node *n, efaf_remote *rem, void *dst, size_t dstlen, int timeout_ms, size_t seg_bytes, int threads) {
  if (!rem->pin) return EFAF_EINVAL;
  if (dstlen < rem->len) { efaf_release(n, rem); return EFAF_EINVAL; }
  if (rem->len == 0) { efaf_release(n, rem); return 0; }
  if (threads < 1) threads = 1;
  size_t chunk = n->chunk, window = n->window, len = (size_t) rem->len;
  size_t seg = seg_bytes < chunk ? chunk : (seg_bytes + chunk - 1) / chunk * chunk;
  size_t nseg = (len + seg - 1) / seg, nchunks = (len + chunk - 1) / chunk;
  struct lazyprep p; memset(&p, 0, sizeof p);
  pthread_t th; int have_thread = 0;
  if (nseg >= 2) {
    p.n = n; p.dst = dst; p.len = len; p.seg = seg; p.nseg = nseg; p.threads = threads;
    p.mr = calloc(nseg, sizeof *p.mr);
    if (p.mr) have_thread = pthread_create(&th, NULL, lazyprep_main, &p) == 0;
    if (!have_thread) { free(p.mr); p.mr = NULL; }
  }
  if (!have_thread) {                                   // small buffer or no thread: populate first, then the ordinary read
    int rc = populate_range(dst, len, threads);
    if (rc) { efaf_release(n, rem); return rc; }
    return efaf_read(n, rem, dst, dstlen, timeout_ms);
  }
  struct timespec dl = mono_after_ms(timeout_ms > 0 ? timeout_ms : DEFAULT_TIMEOUT_MS);
  struct rdreq *req = calloc(1, sizeof *req + nchunks * sizeof(struct rdchunk));
  if (!req) {
    pthread_mutex_lock(&n->lock); p.stop = 1; pthread_mutex_unlock(&n->lock); pthread_join(th, NULL);
    for (size_t k = 0; k < nseg; k++) if (p.mr[k]) fi_close(&p.mr[k]->fid);
    free(p.mr); efaf_release(n, rem); return EFAF_ENOMEM;
  }
  for (size_t i = 0; i < nchunks; i++) { req->c[i].op.kind = OP_READ; req->c[i].req = req; }

  pthread_mutex_lock(&n->lock);
  n->active_reads++;
  size_t submitted = 0; int timed_out = 0;
  for (;;) {
    int eagain = 0;
    if (p.err && !req->err) req->err = p.err;
    while (!req->err && submitted < nchunks && submitted - req->done < window) {
      size_t off = submitted * chunk, sz = len - off < chunk ? len - off : chunk, k = off / seg;
      if (k >= p.ready) break;                          // segment not populated/registered yet: wait for the helper
      ssize_t r = fi_read(n->ep, (char *) dst + off, sz, fi_mr_desc(p.mr[k]), (fi_addr_t) rem->peer, rem->addr + off, rem->rkey, &req->c[submitted].op.ctx);
      if (r == -FI_EAGAIN) { eagain = 1; break; }
      if (r < 0) { req->err = (int) -r; break; }
      submitted++;
    }
    if (req->done == submitted && (req->err || submitted == nchunks)) break;
    if (past(&dl)) { timed_out = 1; break; }
    struct timespec t = eagain ? earlier(mono_after_ms(1), dl) : dl;
    pthread_cond_timedwait(&n->cv, &n->lock, &t);
  }
  p.stop = 1;                                           // stop the helper (it may still be inside one segment's populate)
  pthread_mutex_unlock(&n->lock);
  pthread_join(th, NULL);
  pthread_mutex_lock(&n->lock);

  int leaked = 0;
  if (req->done < submitted) {                          // timed out with reads in flight: closing the MRs cancels them
    for (size_t k = 0; k < nseg; k++) if (p.mr[k]) { fi_close(&p.mr[k]->fid); p.mr[k] = NULL; }
    struct timespec dd = mono_after_ms(DRAIN_MS);
    while (req->done < submitted && !past(&dd)) pthread_cond_timedwait(&n->cv, &n->lock, &dd);
    if (req->done < submitted) { leaked = 1; elog("%zu reads did not drain after MR close; leaking request, dst is poisoned", submitted - req->done); }
  }
  for (size_t k = 0; k < nseg; k++) if (p.mr[k]) fi_close(&p.mr[k]->fid);
  int err = req->err;
  n->active_reads--;
  pthread_mutex_unlock(&n->lock);
  free(p.mr);
  if (!leaked) free(req);
  efaf_release(n, rem);
  if (timed_out) return EFAF_ETIMEDOUT;
  return err ? -err : 0;
}

// Optional diagnostics of the swarm (EFAF_SWARM_LOG=<file>): one line per event, appended, with the elapsed time since the fetch started.
static void slog(int64_t t0, const char *fmt, ...) {
  const char *path = getenv("EFAF_SWARM_LOG");
  if (!path) return;
  FILE *f = fopen(path, "a");
  if (!f) return;
  fprintf(f, "pid %d t=%.3f ", (int) getpid(), (double) (now_ns() - t0) / 1e9);
  va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
  fputc('\n', f); fclose(f);
}

// ---- swarm fetch: reader side (see SWARM.md) -----------------------------------------------------------------
static int swarm_rpc(struct efaf_node *n, fi_addr_t peer, const char *name, uint32_t seg, uint32_t segmb, int timeout_ms, struct msg_reply *out) {
  struct timespec dl = mono_after_ms(timeout_ms > 0 ? timeout_ms : DEFAULT_TIMEOUT_MS);
  struct msg_lookup m; memset(&m, 0, sizeof m);
  m.h.magic = MAGIC; m.h.type = MSG_SEGREQ; m.seg = seg; m.segmb = segmb;
  m.addrlen = (uint32_t) n->me.len; memcpy(m.addr, n->me.bytes, n->me.len);
  if (n->has_token) memcpy(m.token, n->token, 16);
  snprintf(m.name, sizeof m.name, "%s", name);
  struct lookup_wait w; memset(&w, 0, sizeof w);
  pthread_mutex_lock(&n->lock);
  w.id = m.h.id = ++n->next_id; w.next = n->waits; n->waits = &w;
  int rc = 0;
  for (;;) {
    ssize_t r = fi_inject(n->ep, &m, sizeof m, peer);
    if (r == 0) break;
    if (r != -FI_EAGAIN) { rc = (int) r; break; }
    if (past(&dl)) { rc = EFAF_ETIMEDOUT; break; }
    struct timespec t = earlier(mono_after_ms(1), dl); pthread_cond_timedwait(&n->cv, &n->lock, &t);
  }
  while (rc == 0 && !w.done) { if (past(&dl)) { rc = EFAF_ETIMEDOUT; break; } pthread_cond_timedwait(&n->cv, &n->lock, &dl); }
  for (struct lookup_wait **pp = &n->waits; *pp; pp = &(*pp)->next) if (*pp == &w) { *pp = w.next; break; }
  pthread_mutex_unlock(&n->lock);
  if (rc) return rc;
  *out = w.reply;
  return w.reply.status;
}

// Makes the finished segment k of `name` fetchable by other nodes as "<name>#<k>" for hold_ms (no free callback: the memory is the caller's).
static void publish_seg_locked(struct efaf_node *n, const char *name, uint32_t k, void *base, size_t len, int hold_ms) {
  char nm[EFAF_NAME_MAX];
  if (snprintf(nm, sizeof nm, "%s#%u", name, k) >= (int) sizeof nm) return;
  for (struct pub *q = n->pubs; q; q = q->next) if (strcmp(q->name, nm) == 0) return;
  struct pub *p = calloc(1, sizeof *p);
  if (!p) return;
  strcpy(p->name, nm); p->base = base; p->len = len; p->retired = 1; p->keep_until_ns = now_ns() + (int64_t) hold_ms * 1000000LL;
  p->next = n->pubs; n->pubs = p; n->nretired++;
}

// Withdraws a segment published by an aborted swarm fetch (its memory is about to be unmapped): readers pinned on it fail and take the owner instead.
static void unpublish_seg_locked(struct efaf_node *n, const char *name, uint32_t k) {
  char nm[EFAF_NAME_MAX];
  if (snprintf(nm, sizeof nm, "%s#%u", name, k) >= (int) sizeof nm) return;
  for (struct pub **pp = &n->pubs; *pp; pp = &(*pp)->next) {
    struct pub *p = *pp;
    if (strcmp(p->name, nm) != 0) continue;
    *pp = p->next; if (p->retired) n->nretired--;
    free_pins_of_locked(n, p);
    if (p->mr) fi_close(&p->mr->fid);
    free(p);
    return;
  }
}

static void release_pin_locked(struct efaf_node *n, efaf_remote *r) {   // gives a pin held on a peer back (best effort: the lease covers a failure)
  if (!r->pin) return;
  held_remove_locked(n, r->pin);
  send_pin_msg_locked(n, (fi_addr_t) r->peer, MSG_RELEASE, r->pin);
  r->pin = 0;
}

enum { SG_IDLE = 0, SG_QUEUED, SG_READING, SG_DONE, SG_CANCEL };
enum { SRC_NONE = 0, SRC_OWNER, SRC_PEER };
struct sseg {
  uint8_t state, src, ready;                     /* ready: destination populated and registered (set by the helper thread) */
  int holder;                                    /* index into the holder table, -1 = unknown */
  fi_addr_t peer; uint64_t raddr, rkey; efaf_remote pin;   /* peer source */
  size_t issued, prev_done; int tries; int64_t last_ns, next_try_ns, first_try_ns;
  struct fid_mr *mr;
};
struct sprep {                                   /* helper thread: populates + registers segments in the order they are queued */
  struct efaf_node *n; char *dst; size_t len, seg; int threads;
  struct sseg *sg; uint32_t *q; size_t qh, qt; int stop, err;
};
static void *sprep_main(void *a) {
  struct sprep *p = a; struct efaf_node *n = p->n;
  const uint64_t acc = FI_READ | FI_WRITE | FI_SEND | FI_RECV;
  for (;;) {
    pthread_mutex_lock(&n->lock);
    while (p->qh == p->qt && !p->stop) pthread_cond_wait(&n->cv, &n->lock);
    if (p->stop) { pthread_mutex_unlock(&n->lock); break; }
    uint32_t k = p->q[p->qh++];
    pthread_mutex_unlock(&n->lock);
    size_t off = (size_t) k * p->seg, sl = p->len - off < p->seg ? p->len - off : p->seg;
    int rc = populate_range(p->dst + off, sl, p->threads);
    struct fid_mr *mr = NULL;
    if (!rc) {
      if (n->mr_unlocked) rc = fi_mr_reg(n->domain, p->dst + off, sl, acc, 0, 0, 0, &mr, NULL);
      else { pthread_mutex_lock(&n->lock); rc = fi_mr_reg(n->domain, p->dst + off, sl, acc, 0, 0, 0, &mr, NULL); pthread_mutex_unlock(&n->lock); }
    }
    pthread_mutex_lock(&n->lock);
    if (rc) p->err = -rc; else { p->sg[k].mr = mr; p->sg[k].ready = 1; }
    pthread_cond_broadcast(&n->cv);
    pthread_mutex_unlock(&n->lock);
    if (rc) break;
  }
  return NULL;
}

struct hld { fi_addr_t fi; int dead; };
static int hld_index(struct hld **hl, size_t *nhl, size_t *cap, fi_addr_t fi) {     // find or append (lock held)
  for (size_t i = 0; i < *nhl; i++) if ((*hl)[i].fi == fi) return (int) i;
  if (*nhl == *cap) { size_t nc = *cap ? *cap * 2 : 16; struct hld *t = realloc(*hl, nc * sizeof *t); if (!t) return -1; *hl = t; *cap = nc; }
  (*hl)[*nhl].fi = fi; (*hl)[*nhl].dead = 0;
  return (int) (*nhl)++;
}

int efaf_read_swarm(efaf_node *n, efaf_remote *rem, const char *name, void *dst, size_t dstlen, int timeout_ms, efaf_swarm *sw) {
  efaf_swarm dflt; if (!sw) { memset(&dflt, 0, sizeof dflt); sw = &dflt; }
  size_t seg_hint = sw->seg_bytes; const int autoseg = seg_hint == 0;     // 0 = automatic: object size / 16, between 32 and 256 MiB; objects below 256 MiB are not split
  int threads = sw->threads > 0 ? sw->threads : 8, hold_ms = sw->hold_ms > 0 ? sw->hold_ms : 30000;
  int peer_to = sw->peer_timeout_ms > 0 ? sw->peer_timeout_ms : 500;
  int64_t stall_ns = (int64_t) (sw->stall_ms > 0 ? sw->stall_ms : 3000) * 1000000LL;
  sw->segs = sw->segs_owner = sw->segs_peer = sw->fallbacks = 0;
  if (!rem->pin) return EFAF_EINVAL;
  if (dstlen < rem->len) { efaf_release(n, rem); return EFAF_EINVAL; }
  if (rem->len == 0) { efaf_release(n, rem); return 0; }
  size_t chunk = n->chunk, window = n->window, len = (size_t) rem->len;
  fi_addr_t owner = (fi_addr_t) rem->peer;
  if (autoseg) { size_t q = (len / 16) / ((size_t) 32 << 20) * ((size_t) 32 << 20); seg_hint = q < ((size_t) 32 << 20) ? ((size_t) 32 << 20) : q > ((size_t) 256 << 20) ? ((size_t) 256 << 20) : q; }
  if (!name || len < (autoseg ? (size_t) 256 << 20 : 2 * seg_hint)) return efaf_read_lazy(n, rem, dst, dstlen, timeout_ms, seg_hint, threads);
  struct timespec dl = mono_after_ms(timeout_ms > 0 ? timeout_ms : DEFAULT_TIMEOUT_MS);

  // First request: assigns us a segment and tells the table's geometry. An owner that does not answer gets the plain lazy read.
  struct msg_reply rp;
  uint32_t segmb = (uint32_t) ((seg_hint + (((size_t) 1 << 20) - 1)) >> 20);
  int rc = swarm_rpc(n, owner, name, SEG_ASSIGN, segmb, 3000, &rp);
  if (rc) return efaf_read_lazy(n, rem, dst, dstlen, timeout_ms, seg_hint, threads);
  size_t seg = (size_t) rp.len, nseg = (size_t) rp.rkey;
  if (seg == 0 || seg % chunk || nseg < 2 || nseg * seg < len || (nseg - 1) * seg >= len) return efaf_read_lazy(n, rem, dst, dstlen, timeout_ms, seg_hint, threads);
  size_t nchunks = (len + chunk - 1) / chunk, cps = seg / chunk;
  sw->segs = (uint32_t) nseg;

  struct sseg *S = calloc(nseg, sizeof *S);
  uint32_t *order = malloc(nseg * sizeof *order), *pq = malloc(nseg * 2 * sizeof *pq);
  struct rdreq *req = calloc(1, sizeof *req + nchunks * sizeof(struct rdchunk));
  size_t *segdone = calloc(nseg, sizeof *segdone); int *segerr = calloc(nseg, sizeof *segerr);
  struct hld *hl = NULL; size_t nhl = 0, caphl = 0;
  struct sprep P; memset(&P, 0, sizeof P);
  pthread_t th; int have_thread = 0;
  if (S && order && pq && req && segdone && segerr) {
    P.n = n; P.dst = dst; P.len = len; P.seg = seg; P.threads = threads; P.sg = S; P.q = pq;
    have_thread = pthread_create(&th, NULL, sprep_main, &P) == 0;
  }
  if (!have_thread) { free(S); free(order); free(pq); free(req); free(segdone); free(segerr); efaf_release(n, rem); return EFAF_ENOMEM; }
  req->segdone = segdone; req->segerr = segerr;
  for (size_t i = 0; i < nchunks; i++) { req->c[i].op.kind = OP_READ; req->c[i].req = req; req->c[i].seg = (uint32_t) (i / cps); }
  { uint32_t h = 2166136261u; for (size_t i = 0; i < n->me.len; i++) h = (h ^ n->me.bytes[i]) * 16777619u;   // node-specific start of the peer pass
    for (size_t i = 0; i < nseg; i++) order[i] = (uint32_t) ((h % nseg + i) % nseg); }
  for (size_t k = 0; k < nseg; k++) S[k].holder = -1;

  size_t ndone = 0, total_issued = 0, rr = 0; int exhausted = 0, fatal = 0, timed_out = 0, assign_fail = 0; const int64_t T0 = now_ns();
  #define NCH(k) ((k) == nseg - 1 ? nchunks - (nseg - 1) * cps : cps)
  pthread_mutex_lock(&n->lock);
  n->active_reads++;
  if (rp.raddr == SEG_NONE) exhausted = 1;
  else if (rp.raddr < nseg) { uint32_t k = (uint32_t) rp.raddr; S[k].state = SG_QUEUED; S[k].src = SRC_OWNER; P.q[P.qt++] = k; pthread_cond_broadcast(&n->cv); }

  while (ndone < nseg && !fatal) {
    int64_t now = now_ns();
    int progressed = 0;
    if (P.err) { fatal = P.err; break; }
    if (past(&dl)) { timed_out = 1; break; }
    // A. finished, failed and stalled segments
    for (size_t k = 0; k < nseg && !fatal; k++) {
      struct sseg *g = &S[k];
      if (g->state == SG_READING) {
        size_t nch = NCH(k);
        if (segdone[k] != g->prev_done) { g->prev_done = segdone[k]; g->last_ns = now; }
        if (segdone[k] == g->issued && (g->issued == nch || segerr[k])) {
          if (!segerr[k]) {
            g->state = SG_DONE; ndone++; progressed = 1;
            if (g->src == SRC_PEER) { release_pin_locked(n, &g->pin); sw->segs_peer++; } else sw->segs_owner++;
            size_t off = k * seg, sl = len - off < seg ? len - off : seg;
            publish_seg_locked(n, name, (uint32_t) k, (char *) dst + off, sl, hold_ms);
          } else if (g->src == SRC_PEER) {                       // the peer failed: the owner has it
            release_pin_locked(n, &g->pin);
            if (g->holder >= 0) hl[g->holder].dead = 1;
            slog(T0, "seg %zu: read from peer failed (err %d), holder %d marked dead, re-read from the owner", k, segerr[k], g->holder);
            g->src = SRC_OWNER; g->state = SG_QUEUED; g->issued = 0; g->prev_done = 0; segdone[k] = 0; segerr[k] = 0; sw->fallbacks++; progressed = 1;
          } else fatal = segerr[k];
        } else if (g->src == SRC_PEER && g->issued > segdone[k] && now - g->last_ns > stall_ns) {   // stalled: closing the registration cancels the reads
          if (g->mr) { fi_close(&g->mr->fid); g->mr = NULL; g->ready = 0; }
          if (g->holder >= 0) hl[g->holder].dead = 1;
          slog(T0, "seg %zu: stalled %.1f s (%zu of %zu chunks done), holder %d marked dead, cancelling", k, (double) (now - g->last_ns) / 1e9, segdone[k], g->issued, g->holder);
          g->state = SG_CANCEL; progressed = 1;
        }
      } else if (g->state == SG_CANCEL && segdone[k] == g->issued) {   // drained: register again and ask the owner
        size_t off = k * seg, sl = len - off < seg ? len - off : seg;
        rc = fi_mr_reg(n->domain, (char *) dst + off, sl, FI_READ | FI_WRITE | FI_SEND | FI_RECV, 0, 0, 0, &g->mr, NULL);
        if (rc) { fatal = -rc; break; }
        release_pin_locked(n, &g->pin);
        g->ready = 1; g->src = SRC_OWNER; g->state = SG_QUEUED; g->issued = 0; g->prev_done = 0; segdone[k] = 0; segerr[k] = 0; sw->fallbacks++; progressed = 1;
      }
    }
    if (fatal) break;
    // B. segments whose destination is ready start reading
    for (size_t k = 0; k < nseg; k++) if (S[k].state == SG_QUEUED && S[k].ready) { S[k].state = SG_READING; S[k].last_ns = now; S[k].prev_done = 0; }
    // C. issue chunk reads, round robin over the segments being read
    int eagain = 0;
    for (size_t pass = 0; pass < nseg && total_issued - req->done < window && !eagain; pass++) {
      size_t k = order[(rr + pass) % nseg]; struct sseg *g = &S[k];
      while (g->state == SG_READING && !segerr[k] && g->issued < NCH(k) && total_issued - req->done < window) {
        size_t ci = k * cps + g->issued, off = ci * chunk, sz = len - off < chunk ? len - off : chunk;
        uint64_t ra = g->src == SRC_PEER ? g->raddr + (off - k * seg) : rem->addr + off;
        uint64_t rk = g->src == SRC_PEER ? g->rkey : rem->rkey;
        fi_addr_t from = g->src == SRC_PEER ? g->peer : owner;
        ssize_t r = fi_read(n->ep, (char *) dst + off, sz, fi_mr_desc(g->mr), from, ra, rk, &req->c[ci].op.ctx);
        if (r == -FI_EAGAIN) { eagain = 1; break; }
        if (r < 0) { segerr[k] = (int) -r; break; }                    // treated like a failed read of this segment once the issued ones have completed
        g->issued++; total_issued++; g->last_ns = now; progressed = 1;
      }
    }
    rr++;
    // D. control plane with the lock released, one request per round: ask the owner for a segment, or find and look up a holder
    size_t own_inflight = 0, peer_inflight = 0;
    for (size_t k = 0; k < nseg; k++)
      if (S[k].state == SG_QUEUED || S[k].state == SG_READING || S[k].state == SG_CANCEL) { if (S[k].src == SRC_OWNER) own_inflight++; else peer_inflight++; }
    if (!exhausted && own_inflight < 2) {
      pthread_mutex_unlock(&n->lock);
      int64_t ta = now_ns();
      struct msg_reply a; int arc = swarm_rpc(n, owner, name, SEG_ASSIGN, segmb, 3000, &a);
      pthread_mutex_lock(&n->lock);
      if (arc) {                                                      // a slow owner (it may be registering a large region) is not an exhausted table: retry, give up after 3 failures
        slog(T0, "assign request failed (%d) after %.2f s (%d so far)", arc, (double) (now_ns() - ta) / 1e9, assign_fail + 1);
        if (++assign_fail >= 3) exhausted = 1;
      } else if (a.raddr == SEG_NONE) { assign_fail = 0; exhausted = 1; slog(T0, "table exhausted (%zu segments assigned in total)", (size_t) a.pin); }
      else if (a.raddr < nseg && S[a.raddr].state == SG_IDLE) { assign_fail = 0; uint32_t k = (uint32_t) a.raddr; S[k].state = SG_QUEUED; S[k].src = SRC_OWNER; P.q[P.qt++] = k; pthread_cond_broadcast(&n->cv); }
      progressed = 1;
    } else if (exhausted && peer_inflight < 4) {
      size_t pick = nseg;
      for (size_t i = 0; i < nseg; i++) { size_t k = order[i]; if (S[k].state == SG_IDLE && S[k].next_try_ns <= now) { pick = k; break; } }
      if (pick < nseg) {
        struct sseg *g = &S[pick];
        if (!g->first_try_ns) g->first_try_ns = now;
        size_t sl = len - pick * seg < seg ? len - pick * seg : seg;
        enum { LATER, USE_PEER, USE_OWNER, HOLDER_KNOWN } outcome = LATER; int mark_dead = 0;
        efaf_remote r2; memset(&r2, 0, sizeof r2);
        fi_addr_t hfi = 0;
        if (g->holder < 0) {
          // step 1: ask the owner who holds this segment
          pthread_mutex_unlock(&n->lock);
          struct msg_reply q; int qrc = swarm_rpc(n, owner, name, (uint32_t) pick, segmb, 1500, &q);
          if (qrc == 0 && q.addrlen && q.addrlen <= EFAF_ADDR_MAX) {
            efaf_addr ha; memset(&ha, 0, sizeof ha); ha.len = q.addrlen; memcpy(ha.bytes, q.addr, q.addrlen);
            efaf_peer pp;
            if (ha.len == n->me.len && memcmp(ha.bytes, n->me.bytes, ha.len) == 0) outcome = USE_OWNER;     // ours, the reply was lost
            else if (efaf_peer_add(n, &ha, &pp) == 0) { hfi = (fi_addr_t) pp; outcome = HOLDER_KNOWN; }
            else outcome = USE_OWNER;
          } else if (qrc != EFAF_ENOTFOUND) outcome = USE_OWNER;      // owner silent or confused: do not depend on it
          pthread_mutex_lock(&n->lock);
          if (outcome == HOLDER_KNOWN) g->holder = hld_index(&hl, &nhl, &caphl, hfi);   // the lookup is the next step (after a look at the dead flag)
          else if (outcome == LATER && now_ns() - g->first_try_ns > 3000000000LL) { slog(T0, "seg %zu: still unassigned after 3 s, reading it from the owner", pick); outcome = USE_OWNER; }   // stale or restarted table
        } else if (hl[g->holder].dead) { slog(T0, "seg %zu: holder %d is dead, reading it from the owner", pick, g->holder); outcome = USE_OWNER; }   // step 2: this holder already failed us
        else {
          hfi = hl[g->holder].fi; int hidx = g->holder;
          pthread_mutex_unlock(&n->lock);
          char nm[EFAF_NAME_MAX];
          if (snprintf(nm, sizeof nm, "%s#%zu", name, pick) >= (int) sizeof nm) outcome = USE_OWNER;
          else {
            int lrc = efaf_lookup(n, (efaf_peer) hfi, nm, peer_to, &r2);
            if (lrc == 0 && r2.len == sl) outcome = USE_PEER;
            else if (lrc == 0) { efaf_release(n, &r2); outcome = USE_OWNER; }
            else if (lrc != EFAF_ENOTFOUND) { outcome = USE_OWNER; mark_dead = 1; slog(T0, "seg %zu: lookup at holder %d failed (%d), holder marked dead", pick, hidx, lrc); }    // silent holder: give it up for this fetch
          }
          pthread_mutex_lock(&n->lock);
          if (mark_dead) hl[hidx].dead = 1;
        }
        if (outcome == HOLDER_KNOWN) { /* next round */ }
        else if (outcome == LATER) { g->tries++; g->next_try_ns = now_ns() + ((int64_t) (g->tries < 6 ? 1 << g->tries : 32)) * 1000000LL; }
        else {
          if (outcome == USE_PEER) { g->src = SRC_PEER; g->peer = hfi; g->raddr = r2.addr; g->rkey = r2.rkey; g->pin = r2; }
          else { g->src = SRC_OWNER; sw->fallbacks++; }
          g->state = SG_QUEUED; P.q[P.qt++] = (uint32_t) pick; pthread_cond_broadcast(&n->cv);
        }
        progressed = 1;
      }
    }
    if (!progressed) { struct timespec t = earlier(mono_after_ms(1), dl); pthread_cond_timedwait(&n->cv, &n->lock, &t); }
    else { pthread_mutex_unlock(&n->lock); sched_yield(); pthread_mutex_lock(&n->lock); }   // let the progress thread (completions, lookups of our peers) in
  }
  slog(T0, "done: ndone=%zu segs_owner=%u segs_peer=%u fallbacks=%u fatal=%d timed_out=%d", ndone, sw->segs_owner, sw->segs_peer, sw->fallbacks, fatal, timed_out);

  // clean up (lock held)
  P.stop = 1; pthread_cond_broadcast(&n->cv);
  pthread_mutex_unlock(&n->lock);
  pthread_join(th, NULL);
  pthread_mutex_lock(&n->lock);
  int leaked = 0;
  if (fatal || timed_out) {                                           // cancel what is still in flight by closing the registrations
    for (size_t k = 0; k < nseg; k++) if (S[k].mr) { fi_close(&S[k].mr->fid); S[k].mr = NULL; }
    struct timespec dd = mono_after_ms(DRAIN_MS);
    while (req->done < total_issued && !past(&dd)) pthread_cond_timedwait(&n->cv, &n->lock, &dd);
    if (req->done < total_issued) { leaked = 1; elog("%zu swarm reads did not drain after MR close; leaking the request, dst is poisoned", total_issued - (size_t) req->done); }
  }
  for (size_t k = 0; k < nseg; k++) {
    release_pin_locked(n, &S[k].pin);
    if (S[k].mr) { fi_close(&S[k].mr->fid); S[k].mr = NULL; }
    if ((fatal || timed_out) && S[k].state == SG_DONE) unpublish_seg_locked(n, name, (uint32_t) k);   // the destination is about to be unmapped
  }
  n->active_reads--;
  pthread_mutex_unlock(&n->lock);
  free(S); free(order); free(pq); free(hl);
  if (!leaked) { free(req); free(segdone); free(segerr); }
  #undef NCH
  efaf_release(n, rem);                                               // the pin at the owner goes back on every path
  if (timed_out) return EFAF_ETIMEDOUT;
  return fatal ? -fatal : 0;
}

int efaf_fetch(efaf_node *n, efaf_peer peer, const char *name, const efaf_region_ops *ops,
               int timeout_ms, void **buf, size_t *len) {
  *buf = NULL; *len = 0;
  if (!ops || !ops->alloc) return EFAF_EINVAL;
  efaf_remote rem;
  int rc = efaf_lookup(n, peer, name, timeout_ms, &rem);
  if (rc) return rc;
  void *dst = ops->alloc((size_t) rem.len, ops->ctx);
  if (!dst) { efaf_release(n, &rem); return EFAF_ENOMEM; }
  rc = efaf_read(n, &rem, dst, (size_t) rem.len, timeout_ms);
  if (rc) { if (ops->release) ops->release(dst, (size_t) rem.len, ops->ctx); return rc; }
  *buf = dst; *len = (size_t) rem.len;
  return 0;
}
