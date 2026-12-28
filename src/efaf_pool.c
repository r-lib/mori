// efaf_pool: see efaf_pool.h. Linux only.
#define _GNU_SOURCE
#include "efaf_pool.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#ifndef MADV_HUGEPAGE
#define MADV_HUGEPAGE 14
#endif
#ifndef MADV_POPULATE_WRITE
#define MADV_POPULATE_WRITE 23
#endif
#ifndef RENAME_NOREPLACE
#define RENAME_NOREPLACE (1 << 0)
#endif

#define PAGE 4096UL
#define MIN_SLICE (16UL << 20)       /* don't spawn a thread for less than 16 MiB */
#define RATE_WINDOW_NS (2LL * 1000000000LL)   /* ~ a few refill periods: how many takes arrive while one entry is rebuilt */

struct entry { struct entry *next; int fd; char name[64]; };
struct cls {
  struct cls *next;
  size_t cap;                          /* class size in bytes */
  int explicit_target, auto_target;    /* idle entries to keep; the larger one wins */
  int have;                            /* idle entries */
  struct entry *idle;
  int64_t last_take_ns, window_start_ns; int takes_in_window;
};

struct efaf_pool {
  pthread_mutex_t lock;
  pthread_cond_t cv;
  pthread_t th;
  int stop;
  struct cls *classes;
  size_t idle_bytes, max_idle;         /* idle_bytes includes entries being built */
  int threads, auto_on, auto_max;
  int64_t ttl_ns;
  unsigned long seq;
  uint64_t hits, misses, expired, filled;
};

static int64_t now_ns(void) {
  struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
  return (int64_t) t.tv_sec * 1000000000LL + t.tv_nsec;
}

// ---- size classes -----------------------------------------------------------------------
size_t efaf_pool_class_size(size_t len) {
  if (len <= (64UL << 10)) return 64UL << 10;
  if (len < (1UL << 20)) return (len + 65535) & ~(size_t) 65535;
  size_t pw = 1;
  while ((pw << 1) <= len) pw <<= 1;                 /* power-of-two floor */
  size_t step = pw / 8;
  if (step < (128UL << 10)) step = 128UL << 10;
  return (len + step - 1) / step * step;
}

// ---- parallel populate ---------------------------------------------------------------
struct slice { char *p; size_t len; int rc; };

static void *populate_slice(void *arg) {
  struct slice *s = arg;
  if (madvise(s->p, s->len, MADV_POPULATE_WRITE) == 0) { s->rc = 0; return NULL; }
  if (errno != EINVAL && errno != ENOSYS) { s->rc = errno == EFAULT ? -ENOSPC : -errno; return NULL; }   // tmpfs full shows up as EFAULT
  for (size_t off = 0; off < s->len; off += PAGE) s->p[off] = 0;   // old kernel: touch each page
  s->rc = 0;
  return NULL;
}

// Makes every page of [fd, 0..len) resident in the page cache. Uses a temporary mapping.
static int populate(int fd, size_t len, int threads) {
  char *base = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (base == MAP_FAILED) return -errno;
  madvise(base, len, MADV_HUGEPAGE);                    // tmpfs mounted huge=advise: ask for 2 MiB pages (ignored elsewhere)
  int n = (int) (len / MIN_SLICE); if (n < 1) n = 1; if (n > threads) n = threads; if (n > 64) n = 64;
  pthread_t th[64]; struct slice sl[64];
  size_t per = (len / (size_t) n) & ~(PAGE - 1);
  for (int i = 0; i < n; i++) {
    sl[i].p = base + (size_t) i * per;
    sl[i].len = i == n - 1 ? len - (size_t) i * per : per;
    sl[i].rc = 0;
  }
  int started[64] = {0};
  for (int i = 1; i < n; i++) started[i] = pthread_create(&th[i], NULL, populate_slice, &sl[i]) == 0;
  populate_slice(&sl[0]);
  for (int i = 1; i < n; i++) { if (started[i]) pthread_join(th[i], NULL); else populate_slice(&sl[i]); }
  int rc = 0;
  for (int i = 0; i < n; i++) if (sl[i].rc) rc = sl[i].rc;
  munmap(base, len);
  return rc;
}

static int make_entry(struct efaf_pool *p, size_t size, struct entry *e, int lazy) {
  pthread_mutex_lock(&p->lock); unsigned long seq = ++p->seq; pthread_mutex_unlock(&p->lock);
  snprintf(e->name, sizeof e->name, "/efaf_pool_%d_%lu", (int) getpid(), seq);
  e->fd = shm_open(e->name, O_CREAT | O_EXCL | O_RDWR, 0600);
  if (e->fd < 0) return -errno;
  if (ftruncate(e->fd, (off_t) size)) { int rc = -errno; close(e->fd); shm_unlink(e->name); return rc; }
  int rc = lazy ? 0 : populate(e->fd, size, p->threads);
  if (rc) { close(e->fd); shm_unlink(e->name); return rc; }
  return 0;
}

// ---- class bookkeeping --------------------------------------------------------------------
static int target_of(const struct cls *c) { return c->explicit_target > c->auto_target ? c->explicit_target : c->auto_target; }

static struct cls *find_cls_locked(struct efaf_pool *p, size_t cap, int create) {
  for (struct cls *c = p->classes; c; c = c->next) if (c->cap == cap) return c;
  if (!create) return NULL;
  struct cls *c = calloc(1, sizeof *c);
  if (!c) return NULL;
  c->cap = cap; c->next = p->classes; p->classes = c;
  return c;
}

// Among classes below target that fit the budget, the one taken from most recently.
static struct cls *needy_locked(struct efaf_pool *p) {
  struct cls *best = NULL;
  for (struct cls *c = p->classes; c; c = c->next)
    if (c->have < target_of(c) && p->idle_bytes + c->cap <= p->max_idle && (!best || c->last_take_ns > best->last_take_ns)) best = c;
  return best;
}

// Expire adaptive targets of classes nobody takes from; free idle entries above target.
static void expire_locked(struct efaf_pool *p, struct entry **freed) {
  int64_t now = now_ns();
  for (struct cls *c = p->classes; c; c = c->next) {
    if (c->auto_target > 0 && now - c->last_take_ns > p->ttl_ns) c->auto_target = 0;
    while (c->have > target_of(c) && c->idle) {
      struct entry *e = c->idle; c->idle = e->next; c->have--; p->idle_bytes -= c->cap; p->expired++;
      e->next = *freed; *freed = e;
    }
  }
}

static void free_entries(struct entry *e) {
  while (e) { struct entry *nx = e->next; close(e->fd); shm_unlink(e->name); free(e); e = nx; }
}

// ---- background filler ------------------------------------------------------------------
static void *filler(void *arg) {
  struct efaf_pool *p = arg;
  pthread_mutex_lock(&p->lock);
  while (!p->stop) {
    struct entry *freed = NULL;
    expire_locked(p, &freed);
    struct cls *c = needy_locked(p);
    if (freed) { pthread_mutex_unlock(&p->lock); free_entries(freed); pthread_mutex_lock(&p->lock); continue; }
    if (!c) {                                          // nothing to build: sleep, but wake for expiry checks
      struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); t.tv_nsec += 250000000L;
      if (t.tv_nsec >= 1000000000L) { t.tv_sec++; t.tv_nsec -= 1000000000L; }
      pthread_cond_timedwait(&p->cv, &p->lock, &t);
      continue;
    }
    size_t cap = c->cap;
    p->idle_bytes += cap;                              // reserve budget while we build it
    pthread_mutex_unlock(&p->lock);
    struct entry *e = calloc(1, sizeof *e);
    int rc = e ? make_entry(p, cap, e, 0) : -ENOMEM;
    pthread_mutex_lock(&p->lock);
    if (rc) {
      p->idle_bytes -= cap; free(e);
      c->explicit_target = c->auto_target = 0;         // stop retrying this class after a failure
      fprintf(stderr, "efaf_pool: background fill of %zu bytes failed: %s\n", cap, strerror(-rc));
    } else {
      e->next = c->idle; c->idle = e; c->have++; p->filled++;
    }
    pthread_cond_broadcast(&p->cv);
  }
  pthread_mutex_unlock(&p->lock);
  return NULL;
}

// ---- API -----------------------------------------------------------------------------
int efaf_pool_open(const efaf_pool_opts *o, efaf_pool **out) {
  struct efaf_pool *p = calloc(1, sizeof *p);
  if (!p) return -ENOMEM;
  p->max_idle = (o && o->max_idle_bytes) ? o->max_idle_bytes : (size_t) 8 << 30;
  p->threads = (o && o->threads > 0) ? o->threads : 8;
  p->auto_on = !(o && o->disable_auto);
  p->auto_max = (o && o->auto_max > 0) ? o->auto_max : 4;
  p->ttl_ns = (int64_t) ((o && o->idle_ttl_ms > 0) ? o->idle_ttl_ms : 30000) * 1000000LL;
  pthread_mutex_init(&p->lock, NULL);
  pthread_condattr_t ca; pthread_condattr_init(&ca); pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
  pthread_cond_init(&p->cv, &ca); pthread_condattr_destroy(&ca);
  if (pthread_create(&p->th, NULL, filler, p)) { free(p); return -EAGAIN; }
  *out = p;
  return 0;
}

void efaf_pool_close(efaf_pool *p) {
  if (!p) return;
  pthread_mutex_lock(&p->lock); p->stop = 1; pthread_cond_broadcast(&p->cv); pthread_mutex_unlock(&p->lock);
  pthread_join(p->th, NULL);
  for (struct cls *c = p->classes, *cn; c; c = cn) { cn = c->next; free_entries(c->idle); free(c); }
  free(p);
}

int efaf_pool_reserve(efaf_pool *p, size_t len, int count) {
  if (len == 0 || count < 0) return -EINVAL;
  size_t cap = efaf_pool_class_size(len);
  pthread_mutex_lock(&p->lock);
  struct cls *c = find_cls_locked(p, cap, 1);
  if (c) { c->explicit_target = count; c->last_take_ns = now_ns(); }
  pthread_cond_broadcast(&p->cv);
  pthread_mutex_unlock(&p->lock);
  return c ? 0 : -ENOMEM;
}

int efaf_pool_idle(efaf_pool *p, size_t len) {
  size_t cap = efaf_pool_class_size(len);
  pthread_mutex_lock(&p->lock);
  struct cls *c = find_cls_locked(p, cap, 0);
  int n = c ? c->have : 0;
  pthread_mutex_unlock(&p->lock);
  return n;
}

int efaf_pool_take_ex(efaf_pool *p, size_t len, const char *final_name, int lazy, efaf_pool_region *out) {
  if (len == 0) return -EINVAL;
  if (final_name && (final_name[0] != '/' || strlen(final_name) >= sizeof out->name || strchr(final_name + 1, '/'))) return -EINVAL;
  size_t cap = efaf_pool_class_size(len);
  struct entry e; memset(&e, 0, sizeof e);

  pthread_mutex_lock(&p->lock);
  struct cls *c = find_cls_locked(p, cap, p->auto_on);
  struct entry *hit = NULL;
  if (c) {
    hit = c->idle;
    if (hit) { c->idle = hit->next; c->have--; p->idle_bytes -= cap; }
    if (p->auto_on) {                                    // learn the workload: target = takes in the last 10 s
      int64_t now = now_ns();
      if (now - c->window_start_ns > RATE_WINDOW_NS) { c->window_start_ns = now; c->takes_in_window = 0; }
      c->takes_in_window++; c->last_take_ns = now;
      c->auto_target = c->takes_in_window < p->auto_max ? c->takes_in_window : p->auto_max;
    }
  }
  if (hit) p->hits++; else p->misses++;
  pthread_cond_broadcast(&p->cv);                        // let the filler top the class up again
  pthread_mutex_unlock(&p->lock);

  if (hit) {
    e = *hit; free(hit);
    if (ftruncate(e.fd, (off_t) len)) { int rc = -errno; close(e.fd); shm_unlink(e.name); return rc; }   // trim the class slack
  } else {
    int rc = make_entry(p, len, &e, lazy);               // miss: exact size, no slack to trim
    if (rc) return rc;
  }

  if (final_name) {
    char from[128], to[128];
    snprintf(from, sizeof from, "/dev/shm%s", e.name);
    snprintf(to, sizeof to, "/dev/shm%s", final_name);
    if (renameat2(AT_FDCWD, from, AT_FDCWD, to, RENAME_NOREPLACE)) {
      int rc = -errno; close(e.fd); shm_unlink(e.name); return rc;
    }
    snprintf(e.name, sizeof e.name, "%s", final_name);
  }
  int fill = hit ? 1 : !lazy;
  void *addr = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED | (fill ? MAP_POPULATE : 0), e.fd, 0);
  if (addr == MAP_FAILED) { int rc = -errno; close(e.fd); shm_unlink(e.name); return rc; }
  out->addr = addr; out->len = len; out->fd = e.fd; out->prefaulted = fill; memcpy(out->name, e.name, sizeof out->name);
  return 0;
}

int efaf_pool_take(efaf_pool *p, size_t len, const char *final_name, efaf_pool_region *out) { return efaf_pool_take_ex(p, len, final_name, 0, out); }

void efaf_pool_counts(efaf_pool *p, uint64_t *hits, uint64_t *misses) {
  pthread_mutex_lock(&p->lock); *hits = p->hits; *misses = p->misses; pthread_mutex_unlock(&p->lock);
}

void efaf_pool_get_stats(efaf_pool *p, efaf_pool_stats *out) {
  memset(out, 0, sizeof *out);
  pthread_mutex_lock(&p->lock);
  out->hits = p->hits; out->misses = p->misses; out->expired = p->expired; out->filled = p->filled;
  for (struct cls *c = p->classes; c; c = c->next) { out->classes++; out->idle_entries += c->have; out->idle_bytes += (size_t) c->have * c->cap; }
  pthread_mutex_unlock(&p->lock);
}

int efaf_pool_reap(void) {
  DIR *d = opendir("/dev/shm");
  if (!d) return -errno;
  int removed = 0; struct dirent *de;
  while ((de = readdir(d))) {
    int pid; unsigned long seq;
    if (sscanf(de->d_name, "efaf_pool_%d_%lu", &pid, &seq) != 2 || pid <= 0) continue;
    if (kill((pid_t) pid, 0) == 0 || errno != ESRCH) continue;   // owner still alive (or not ours to judge)
    char path[300]; snprintf(path, sizeof path, "/dev/shm/%s", de->d_name);
    if (unlink(path) == 0) removed++;
  }
  closedir(d);
  return removed;
}
