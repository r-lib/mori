// mori-efa prototype: resolve mori regions that live on another machine over AWS EFA.
//
//   Reader side: mori's consumer open path calls mori_open_hook(name) on a mapping-cache miss. Our
//   hook first tries the normal local open (same-host behaviour is unchanged). If the region does not
//   exist locally it finds the owner through the registry directory (the PID is embedded in mori's
//   region names), looks the region up over EFA, pulls it with one-sided RDMA reads into a
//   pre-faulted local region (efaf_pool), and returns it as an ordinary read-only consumer mapping.
//
//   Owner side: efafetch's resolver callback opens the owner's own /dev/shm/mori_* object by name when a
//   lookup arrives, so share() needs no change. The lifetime protocol (pins, leases, hold window)
//   keeps the mapping alive while readers fetch it, even if mori's garbage collector unlinks the name.
//
// NOT upstream code. Linux + EFA only. See ../mori-efa.patch for the one edit to vendored files.
#define _GNU_SOURCE
#include <R.h>
#include <Rinternals.h>

#ifdef MORI_NO_EFA
/* Built without libfabric (configure did not find it, or this is not Linux): the package behaves exactly like upstream mori and
   efa_enable() says why it cannot work. */
SEXP mori_efa_enable(SEXP regdir, SEXP share) {
  (void) regdir; (void) share;
  Rf_error("mori: this build has no EFA support (libfabric was not found when the package was installed; set EFA_HOME or LIBFABRIC_HOME and reinstall, see INSTALL-EFA.md)");
  return R_NilValue;
}
SEXP mori_efa_disable(void) { return R_NilValue; }
SEXP mori_efa_reap(SEXP ttl_ms) { (void) ttl_ms; SEXP o = PROTECT(Rf_allocVector(INTSXP, 2)); INTEGER(o)[0] = INTEGER(o)[1] = 0; UNPROTECT(1); return o; }
SEXP mori_efa_status(void) {
  SEXP o = PROTECT(Rf_ScalarReal(0)), nm = PROTECT(Rf_mkString("enabled"));
  Rf_setAttrib(o, R_NamesSymbol, nm); UNPROTECT(2); return o;
}
#else   /* real implementation */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <Rinternals.h>
#include "mori.h"
#include "efafetch.h"
#include "efaf_pool.h"

void mori_set_open_hook(mori_open_hook_fn fn);   /* added by the prototype patch in altrep.c */

#define HOLD_MS 5000           /* how long a resolved (ephemeral) region stays fetchable after its last use */
#define LOOKUP_TIMEOUT_MS 3000      /* defaults; MORI_EFA_LOOKUP_TIMEOUT_MS / MORI_EFA_READ_TIMEOUT_MS override them */
#define READ_TIMEOUT_MS 120000
#define MAX_CANDIDATES 8

static efaf_node *g_node;
static efaf_pool *g_pool;
static pid_t g_pid;
static char g_regdir[512], g_myfile[700];
static int g_debug, g_atexit_set;
static int g_lookup_timeout_ms = LOOKUP_TIMEOUT_MS, g_read_timeout_ms = READ_TIMEOUT_MS;
static int g_swarm = 1;                                  /* segments are exchanged between the reading nodes (MORI_EFA_SWARM) */
static int g_pipeline = 1, g_pop_threads = 8;            /* populate the destination overlapped with the read (pool misses) */
static size_t g_seg_bytes = 0;                            /* 0 = automatic swarm segment size (MORI_EFA_SEG_MB overrides); the pipelined read of a single object uses 256 MiB then */
static int g_share = 1;                                  /* node-level shared copies (see below) */
static int64_t g_share_ttl_ns = 30LL * 1000000000LL;    /* how long an unreferenced copy is kept */

static struct {
  uint64_t fetches, fetch_failures, local_opens, resolves;   /* resolves is bumped by the progress thread */
  uint64_t swarm_fetches, swarm_segs_owner, swarm_segs_peer, swarm_fallbacks, private_fallbacks;
  uint64_t shared_opens, evicted, leader_waits;               /* evicted is bumped by the janitor thread */
  double bytes, secs, lookup_secs, alloc_secs, read_secs, wait_secs;
} g_st;

static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

#define DEBUG(...) do { if (g_debug) { REprintf("mori-efa: " __VA_ARGS__); REprintf("\n"); } } while (0)

// ---- owner side: resolver ---------------------------------------------------------------
static void resolved_free(void *base, size_t len, void *ctx) { (void) ctx; munmap(base, len); }

/* Runs on the efafetch progress thread: libc only, no R API. Exposes only real mori regions. */
static int resolve_mori(const char *name, void **base, size_t *len, efaf_free_fn *fcb, void **fctx, void *ctx) {
  (void) ctx;
  const size_t pl = strlen(MORI_PREFIX_LITERAL);
  if (strncmp(name, MORI_PREFIX_LITERAL, pl) != 0 || strlen(name) >= MORI_NAME_MAX || strchr(name + 1, '/')) return -1;
  int fd = shm_open(name, O_RDONLY, 0);
  if (fd < 0) return -1;
  struct stat st;
  if (fstat(fd, &st) != 0 || st.st_size < 64) { close(fd); return -1; }
  void *p = mmap(NULL, (size_t) st.st_size, PROT_READ, MAP_SHARED, fd, 0);
  close(fd);
  if (p == MAP_FAILED) return -1;
  uint32_t magic; memcpy(&magic, p, sizeof magic);
  if (magic != MORI_MAGIC_VEC && magic != MORI_MAGIC_STR && magic != MORI_MAGIC_LIST) { munmap(p, (size_t) st.st_size); return -1; }
  *base = p; *len = (size_t) st.st_size; *fcb = resolved_free; *fctx = NULL;
  __atomic_fetch_add(&g_st.resolves, 1, __ATOMIC_RELAXED);
  return 0;
}

// ---- registry: endpoint addresses by owner PID ----------------------------------------------
static void to_hex(const uint8_t *b, size_t n, char *out) { for (size_t i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", b[i]); }

static int from_hex(const char *s, efaf_addr *a) {
  size_t n = strcspn(s, "\r\n");
  if (n == 0 || n % 2 || n / 2 > EFAF_ADDR_MAX) return -1;
  for (size_t i = 0; i < n / 2; i++) { unsigned v; if (sscanf(s + 2 * i, "%2x", &v) != 1) return -1; a->bytes[i] = (uint8_t) v; }
  a->len = n / 2;
  return 0;
}

static int write_registry_file(const efaf_addr *me) {
  char host[128] = "host"; gethostname(host, sizeof host - 1);
  for (char *c = host; *c; c++) if (*c == '.' || *c == '/') *c = '-';
  snprintf(g_myfile, sizeof g_myfile, "%s/%x.%s.addr", g_regdir, (unsigned) g_pid, host);
  char tmp[760]; snprintf(tmp, sizeof tmp, "%s.tmp", g_myfile);
  FILE *f = fopen(tmp, "w");
  if (!f) return -1;
  char hex[2 * EFAF_ADDR_MAX + 1]; to_hex(me->bytes, me->len, hex);
  fprintf(f, "%s\n", hex); fclose(f);
  return rename(tmp, g_myfile);
}

// Remove registry entries "<hexpid>.<thishost>.addr" whose process is gone (a daemon that was killed never
// ran its exit handler). Only this host's entries are judged: another host's PIDs mean nothing here.
static void prune_stale_registry(void) {
  char host[128] = "host"; gethostname(host, sizeof host - 1);
  for (char *c = host; *c; c++) if (*c == '.' || *c == '/') *c = '-';
  DIR *d = opendir(g_regdir);
  if (!d) return;
  struct dirent *de; size_t hl = strlen(host);
  while ((de = readdir(d))) {
    const char *dot = strchr(de->d_name, '.');
    size_t l = strlen(de->d_name);
    if (!dot || l < 6 || strcmp(de->d_name + l - 5, ".addr") != 0) continue;
    if ((size_t) (l - 5 - (size_t) (dot + 1 - de->d_name)) != hl || strncmp(dot + 1, host, hl) != 0) continue;
    char *end; unsigned long pid = strtoul(de->d_name, &end, 16);
    if (end != dot || pid == 0 || (pid_t) pid == getpid()) continue;
    if (kill((pid_t) pid, 0) == -1 && errno == ESRCH) { char path[900]; snprintf(path, sizeof path, "%s/%s", g_regdir, de->d_name); unlink(path); }
  }
  closedir(d);
}

// Endpoint addresses registered by processes with this PID (hex, as in mori region names).
static int candidates(const char *pidhex, efaf_addr *out, int max) {
  DIR *d = opendir(g_regdir);
  if (!d) return 0;
  int n = 0; struct dirent *de; size_t pl = strlen(pidhex);
  while (n < max && (de = readdir(d))) {
    size_t l = strlen(de->d_name);
    if (l < pl + 6 || strncmp(de->d_name, pidhex, pl) != 0 || de->d_name[pl] != '.' || strcmp(de->d_name + l - 5, ".addr") != 0) continue;
    char path[900]; snprintf(path, sizeof path, "%s/%s", g_regdir, de->d_name);
    if (strcmp(path, g_myfile) == 0) continue;
    FILE *f = fopen(path, "r");
    if (!f) continue;
    char hex[2 * EFAF_ADDR_MAX + 8] = "";
    if (fgets(hex, sizeof hex, f) && from_hex(hex, &out[n]) == 0) n++;
    fclose(f);
  }
  closedir(d);
  return n;
}

// "/mori_<hexpid>_<hexctr>" -> hexpid
static int pid_of(const char *name, char *out, size_t cap) {
  const size_t pl = strlen(MORI_PREFIX_LITERAL);
  if (strncmp(name, MORI_PREFIX_LITERAL, pl) != 0) return -1;
  const char *u = strchr(name + pl, '_');
  if (!u || u == name + pl || (size_t) (u - (name + pl)) >= cap) return -1;
  memcpy(out, name + pl, (size_t) (u - (name + pl))); out[u - (name + pl)] = 0;
  return 0;
}

// ---- node-level shared copies ---------------------------------------------------------------
// Several R processes on one node (mirai daemons) often need the same remote region. Instead of every one
// fetching its own private copy (N x size of /dev/shm, N x the NIC traffic), the first one fetches and the
// others map its copy:
//   * copy name: /dev/shm/moriefa_<pid>_<ctr> (the owner's mori name with a different prefix, so it can never
//     collide with a local mori region). A file under that name is ALWAYS complete: the leader fills a pool
//     region and renames it into place only after the read succeeded.
//   * leader election: flock(LOCK_EX) on /dev/shm/moriefa_<...>.lk. The kernel drops the lock if the leader dies,
//     so a waiter takes over. After locking, the lock file's inode is checked against the path.
//   * CLEANUP DOES NOT DEPEND ON ANY PROCESS SURVIVING (mirai daemons are routinely ended with SIGTERM, often before
//     or during their exit handlers): the kernel counts the references. Unlinking a copy's NAME leaves every existing
//     mapping valid and frees the memory when the last mapping goes. So only the name is managed, and it is
//     short-lived: any live process's janitor thread unlinks a copy's name `share_ttl` after it was published (ctime
//     at the publishing rename), held or not; a process starting `efa_enable` does the same sweep once; the leader
//     also unlinks its own copies at a clean exit, and a detached helper process removes the name at the TTL even if every
//     R process is already gone. A daemon that arrives after the name is gone simply fetches again.
struct published { char copy[64]; struct published *next; };
static struct published *g_published;                    /* copies this process published (for the exit-time unlink) */
static pthread_mutex_t g_hmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_jmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_jcv = PTHREAD_COND_INITIALIZER;
static pthread_t g_jthr; static int g_jrunning, g_jstop;

static int copy_name_of(const char *name, char *out, size_t cap) {
  const size_t pl = strlen(MORI_PREFIX_LITERAL);
  if (strncmp(name, MORI_PREFIX_LITERAL, pl) != 0) return -1;
  int n = snprintf(out, cap, "/moriefa_%s", name + pl);
  return (n > 0 && (size_t) n < cap) ? 0 : -1;
}

static mori_shm *shm_wrap(const char *name, void *addr, size_t len) {
  mori_shm *s = calloc(1, sizeof *s);
  if (!s) return NULL;
  size_t nl = strlen(name); if (nl >= sizeof s->name) nl = sizeof s->name - 1;
  memcpy(s->name, name, nl); s->name[nl] = 0; s->name_len = (uint8_t) nl;   /* the OWNER's name: re-serializing points back at the owner */
  s->addr = addr; s->size = len; s->pid = MORI_SHM_PID_CONSUMER; s->collapsed = 0;
  return s;
}

static void published_add(const char *copy) {
  struct published *p = calloc(1, sizeof *p);
  if (!p) return;
  snprintf(p->copy, sizeof p->copy, "%s", copy);
  pthread_mutex_lock(&g_hmu); p->next = g_published; g_published = p; pthread_mutex_unlock(&g_hmu);
}

extern char **environ;
/* A detached helper (own session, not a child that matters) that removes the copy's NAME at the TTL. It does not depend on this
   process surviving: mirai daemons are ended with SIGTERM raised by their own socket library, often before any exit handler runs,
   and without this the name of a copy published shortly before the last holder died would stay (pinning the memory) until some
   later process called efa_enable. If a scheduler kills the whole cgroup the helper dies too; the startup sweep is the backstop. */
static void spawn_name_reaper(const char *copy) {
  char path[160], secs[32];
  snprintf(path, sizeof path, "/dev/shm%s", copy);
  snprintf(secs, sizeof secs, "%.3f", (double) g_share_ttl_ns / 1e9);
  posix_spawn_file_actions_t fa; posix_spawnattr_t at;
  if (posix_spawn_file_actions_init(&fa) != 0) return;
  posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
  posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
  posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
  posix_spawnattr_init(&at);
  posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSID);
  char *argv[] = { "sh", "-c", "(sleep \"$1\"; rm -f -- \"$2\" \"$2.lk\") >/dev/null 2>&1 &", "_", secs, path, NULL };
  pid_t pid;
  if (posix_spawn(&pid, "/bin/sh", &fa, &at, argv, environ) == 0) waitpid(pid, NULL, 0);   /* sh returns at once; the subshell lives on */
  posix_spawnattr_destroy(&at); posix_spawn_file_actions_destroy(&fa);
}

/* Map an existing node-local copy (follower path). The mapping stays valid even if the name is unlinked later. */
static mori_shm *open_copy(const char *name, const char *copy) {
  char path[128]; snprintf(path, sizeof path, "/dev/shm%s", copy);
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return NULL;
  struct stat st;
  if (fstat(fd, &st) != 0 || st.st_size < 64) { close(fd); return NULL; }
  void *a = mmap(NULL, (size_t) st.st_size, PROT_READ, MAP_SHARED, fd, 0);
  close(fd);
  if (a == MAP_FAILED) return NULL;
  mori_shm *s = shm_wrap(name, a, (size_t) st.st_size);
  if (!s) { munmap(a, (size_t) st.st_size); return NULL; }
  __atomic_fetch_add(&g_st.shared_opens, 1, __ATOMIC_RELAXED);
  return s;
}

/* Returns 0 when this process is the leader (*lkfd holds the lock), 1 when a copy appeared (*found set), -1 on timeout. */
static int lock_leader(const char *name, const char *copy, int *lkfd, mori_shm **found) {
  char lk[160]; snprintf(lk, sizeof lk, "/dev/shm%s.lk", copy);
  const double t0 = now_s(), dl = t0 + (double) (g_read_timeout_ms + g_lookup_timeout_ms * MAX_CANDIDATES) / 1000.0;
  int waited = 0;
  for (;;) {
    if ((*found = open_copy(name, copy))) goto done_found;
    int fd = open(lk, O_CREAT | O_RDWR | O_CLOEXEC, 0666);
    if (fd >= 0) {
      if (flock(fd, LOCK_EX | LOCK_NB) == 0) {
        struct stat a, b;
        if (fstat(fd, &a) == 0 && stat(lk, &b) == 0 && a.st_ino == b.st_ino && a.st_dev == b.st_dev) {
          if ((*found = open_copy(name, copy))) { close(fd); goto done_found; }   /* the previous leader finished just now */
          *lkfd = fd;
          if (waited) { g_st.leader_waits++; g_st.wait_secs += now_s() - t0; }
          return 0;
        }
      }
      close(fd);
    }
    waited = 1;
    if (now_s() > dl) return -1;
    usleep(2000);
  }
done_found:
  if (waited) { g_st.leader_waits++; g_st.wait_secs += now_s() - t0; }
  return 1;
}

/* Unlink the NAMES of copies older than the TTL (measured from the publishing rename: ctime) and of stale lock files.
   Holders keep working; the kernel frees the memory when the last mapping goes. */
static int sweep_copies_by_age(int64_t ttl_ns) {
  int removed = 0;
  DIR *d = opendir("/dev/shm");
  if (!d) return 0;
  const time_t now = time(NULL);
  struct dirent *de;
  while ((de = readdir(d))) {
    if (strncmp(de->d_name, "moriefa_", 8) != 0) continue;
    size_t l = strlen(de->d_name); int is_lk = l > 3 && strcmp(de->d_name + l - 3, ".lk") == 0;
    char path[300]; snprintf(path, sizeof path, "/dev/shm/%s", de->d_name);
    struct stat st;
    if (stat(path, &st) != 0) continue;
    if ((int64_t) (now - st.st_ctime) * 1000000000LL <= (is_lk ? 2 : 1) * ttl_ns) continue;
    if (is_lk) {                                           /* only if no leader is working on it right now */
      int fd = open(path, O_RDONLY | O_CLOEXEC);
      if (fd < 0) continue;
      if (flock(fd, LOCK_EX | LOCK_NB) == 0 && unlink(path) == 0) removed++;
      close(fd);
    } else if (unlink(path) == 0) {
      __atomic_fetch_add(&g_st.evicted, 1, __ATOMIC_RELAXED);
      removed++;
    }
  }
  closedir(d);
  return removed;
}

static void *janitor_main(void *arg) {
  (void) arg;
  pthread_mutex_lock(&g_jmu);
  while (!g_jstop) {
    pthread_mutex_unlock(&g_jmu);
    sweep_copies_by_age(g_share_ttl_ns);
    pthread_mutex_lock(&g_jmu);
    if (g_jstop) break;
    struct timespec t; clock_gettime(CLOCK_REALTIME, &t); t.tv_sec += 1;
    pthread_cond_timedwait(&g_jcv, &g_jmu, &t);
  }
  pthread_mutex_unlock(&g_jmu);
  return NULL;
}

static void janitor_start(void) {
  g_jstop = 0;
  if (pthread_create(&g_jthr, NULL, janitor_main, NULL) == 0) g_jrunning = 1;
}
static void janitor_stop(void) {
  if (!g_jrunning) return;
  pthread_mutex_lock(&g_jmu); g_jstop = 1; pthread_cond_broadcast(&g_jcv); pthread_mutex_unlock(&g_jmu);
  pthread_join(g_jthr, NULL); g_jrunning = 0;
}
/* At a clean exit / disable: the leader removes the names of the copies it published (mappings elsewhere stay valid). */
static void unlink_published(void) {
  pthread_mutex_lock(&g_hmu);
  for (struct published *p = g_published, *nx; p; p = nx) {
    nx = p->next;
    char path[128]; snprintf(path, sizeof path, "/dev/shm%s", p->copy); unlink(path);
    free(p);
  }
  g_published = NULL;
  pthread_mutex_unlock(&g_hmu);
}

// ---- reader side: the open hook ---------------------------------------------------------------
/* Lookup + pool region + RDMA read into it. On success *reg is filled (name, fd, addr, len), *ok = 1. */
static void test_die_once_if(const char *envname);
static int fetch_remote(const char *name, efaf_pool_region *reg) {
  char pidhex[24];
  if (pid_of(name, pidhex, sizeof pidhex)) return -1;
  efaf_addr cand[MAX_CANDIDATES];
  int nc = candidates(pidhex, cand, MAX_CANDIDATES);
  if (nc == 0) { DEBUG("%s: no registry entry for pid %s in %s", name, pidhex, g_regdir); return -1; }

  int stage = 0;  /* 0: normal; 1: after a garbage collection; 2: private anonymous memory (outside /dev/shm) */
retry: ;       /* /dev/shm full: collect garbage (releases mappings of regions nobody references any more), then fall back to private memory */
  double t0 = now_s();
  efaf_remote rem; int rc = EFAF_ENOTFOUND;
  for (int i = 0; i < nc && rc != 0; i++) {
    efaf_peer peer;
    if (efaf_peer_add(g_node, &cand[i], &peer) != 0) continue;
    rc = efaf_lookup(g_node, peer, name, g_lookup_timeout_ms, &rem);
    if (rc) DEBUG("%s: lookup via candidate %d failed: %s", name, i, efaf_strerror(rc));
  }
  if (rc) { g_st.fetch_failures++; return -1; }
  double t1 = now_s();

  int prc;
  if (stage < 2) {                                      /* is there room in /dev/shm? Finding out half-way leaves a sparse region behind and can hit other processes */
    struct statvfs sv;
    if (statvfs("/dev/shm", &sv) == 0 && (uint64_t) sv.f_bavail * sv.f_frsize < (uint64_t) rem.len + (uint64_t) rem.len / 16 + ((uint64_t) 256 << 20)) {
      efaf_release(g_node, &rem);
      DEBUG("%s: only %.1f GiB free in /dev/shm for %.1f GiB (stage %d)", name, (double) sv.f_bavail * (double) sv.f_frsize / 1073741824.0, (double) rem.len / 1073741824.0, stage);
      if (stage == 0) R_gc();
      stage++; goto retry;
    }
  }
  if (stage == 2) {
    void *a = mmap(NULL, (size_t) rem.len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (a == MAP_FAILED) prc = -ENOMEM;
    else { memset(reg, 0, sizeof *reg); reg->addr = a; reg->len = (size_t) rem.len; reg->fd = -1; reg->prefaulted = 0; prc = 0; }
  } else prc = efaf_pool_take_ex(g_pool, (size_t) rem.len, NULL, g_pipeline, reg);
  if (prc != 0) {
    efaf_release(g_node, &rem);
    if (prc == -ENOSPC && stage < 2) { DEBUG("%s: out of /dev/shm creating the destination (stage %d)", name, stage); if (stage == 0) R_gc(); stage++; goto retry; }
    g_st.fetch_failures++; return -1;
  }
  double t2 = now_s();
  test_die_once_if("MORI_EFA_TEST_DIE_MID_FILE");        /* test hook: crash holding a pin and a half-allocated pool region */
  DEBUG("%s: starting RDMA read of %zu bytes", name, reg->len);
  if (getenv("MORI_EFA_TEST_PAUSE_BEFORE_READ_MS")) usleep((useconds_t) atoi(getenv("MORI_EFA_TEST_PAUSE_BEFORE_READ_MS")) * 1000);   /* test hook */
  /* consumes the pin on every path */
  efaf_swarm sw; memset(&sw, 0, sizeof sw); sw.seg_bytes = g_seg_bytes; sw.threads = g_pop_threads;
  if (g_swarm) {
    rc = efaf_read_swarm(g_node, &rem, name, reg->addr, reg->len, g_read_timeout_ms, &sw);
    if (sw.segs) { g_st.swarm_fetches++; g_st.swarm_segs_owner += sw.segs_owner; g_st.swarm_segs_peer += sw.segs_peer; g_st.swarm_fallbacks += sw.fallbacks; }
  } else
  rc = reg->prefaulted ? efaf_read(g_node, &rem, reg->addr, reg->len, g_read_timeout_ms)
                       : efaf_read_lazy(g_node, &rem, reg->addr, reg->len, g_read_timeout_ms, g_seg_bytes ? g_seg_bytes : (size_t) 256 << 20, g_pop_threads);
  double t3 = now_s();
  if (rc) {
    DEBUG("%s: read failed: %s", name, efaf_strerror(rc));
    munmap(reg->addr, reg->len); if (reg->fd >= 0) { close(reg->fd); shm_unlink(reg->name); }
    if (rc == -ENOSPC && stage < 2) { DEBUG("%s: out of /dev/shm while populating the destination (stage %d)", name, stage); if (stage == 0) R_gc(); stage++; goto retry; }
    g_st.fetch_failures++;
    return -1;
  }
  if (stage == 2) { g_st.private_fallbacks++; DEBUG("%s: /dev/shm is full: this copy lives in private memory (not shared with the other processes of the node)", name); }
  g_st.fetches++; g_st.bytes += (double) reg->len;
  g_st.lookup_secs += t1 - t0; g_st.alloc_secs += t2 - t1; g_st.read_secs += t3 - t2; g_st.secs += t3 - t0;
  DEBUG("%s: fetched %zu bytes (lookup %.1f ms, alloc %.1f ms, read %.1f ms)%s", name, reg->len, (t1 - t0) * 1e3, (t2 - t1) * 1e3, (t3 - t2) * 1e3, sw.segs ? " [swarm]" : "");
  if (sw.segs) DEBUG("%s: swarm segments %u: %u from the owner, %u from peers, %u re-read from the owner", name, sw.segs, sw.segs_owner, sw.segs_peer, sw.fallbacks);
  return 0;
}

static void test_die_once_if(const char *envname) {   /* test hook: the first process to get here dies (simulates a crash) */
  const char *f = getenv(envname);
  if (!f) return;
  int fd = open(f, O_CREAT | O_EXCL | O_WRONLY, 0600);
  if (fd >= 0) { close(fd); _exit(9); }
}

static mori_shm *efa_open_hook(const char *name) {
  mori_shm *local = mori_shm_open_heap(name);          /* same-host regions: unchanged fast path */
  if (local) { g_st.local_opens++; return local; }
  if (!g_node || getpid() != g_pid) return NULL;       /* not enabled here, or a forked child */

  /* Nothing to do unless some registered process owns this name: do not even take the leader lock (a lookup of a bogus or
     corrupt name must not create lock files; the upstream corruption tests probe many such names). */
  { char ph[24]; efaf_addr c0[1];
    if (pid_of(name, ph, sizeof ph) || candidates(ph, c0, 1) == 0) { DEBUG("%s: not local, and no registered owner", name); return NULL; } }

  char copy[64]; int shared = g_share && copy_name_of(name, copy, sizeof copy) == 0;
  int lkfd = -1;
  if (shared) {
    mori_shm *found = NULL;
    int lr = lock_leader(name, copy, &lkfd, &found);
    if (lr == 1) return found;                         /* another process on this node already fetched it */
    if (lr < 0) { DEBUG("%s: timed out waiting for the node-level leader; fetching a private copy", name); shared = 0; lkfd = -1; }   /* a live but stuck leader (a dead one releases the flock): do not fail, fetch privately */
    if (lr == 0) test_die_once_if("MORI_EFA_TEST_DIE_ONCE_FILE");   /* (we are the leader; test hook: crash right after winning) */
  }

  efaf_pool_region reg;
  if (fetch_remote(name, &reg) != 0) {                  /* closing the lock hands leadership to a waiter */
    if (lkfd >= 0) { char lkp[160]; snprintf(lkp, sizeof lkp, "/dev/shm%s.lk", copy); unlink(lkp); close(lkfd); }   /* no stale lock file */
    return NULL;
  }

  mori_shm *s = NULL;
  if (shared && reg.fd < 0) {                           /* private anonymous memory (/dev/shm full): nothing to publish; waiters become leaders themselves */
    char lkp[160]; snprintf(lkp, sizeof lkp, "/dev/shm%s.lk", copy); unlink(lkp); close(lkfd); shared = 0; lkfd = -1;
  }
  if (shared) {
    char from[128], to[128]; snprintf(from, sizeof from, "/dev/shm%s", reg.name); snprintf(to, sizeof to, "/dev/shm%s", copy);
    if (renameat2(AT_FDCWD, from, AT_FDCWD, to, 1 /* RENAME_NOREPLACE */) == 0) {   /* make the FINISHED copy visible */
      mprotect(reg.addr, reg.len, PROT_READ);
      s = shm_wrap(name, reg.addr, reg.len);
      if (s) {
        published_add(copy); close(reg.fd); spawn_name_reaper(copy);
        char lkp[160]; snprintf(lkp, sizeof lkp, "/dev/shm%s.lk", copy); unlink(lkp);   /* waiters re-check the inode and find the copy */
      } else { munmap(reg.addr, reg.len); close(reg.fd); unlink(to); }
    } else {                                           /* could not publish: fall back to a private anonymous copy */
      DEBUG("%s: could not publish the shared copy (%s); using a private one", name, strerror(errno));
      shm_unlink(reg.name); close(reg.fd); mprotect(reg.addr, reg.len, PROT_READ);
      s = shm_wrap(name, reg.addr, reg.len);
      if (!s) munmap(reg.addr, reg.len);
    }
    close(lkfd);
  } else {
    if (reg.fd >= 0) { close(reg.fd); shm_unlink(reg.name); }   /* anonymous from here on: freed when the last mapping goes */
    mprotect(reg.addr, reg.len, PROT_READ);            /* consumer mappings are read-only, like local ones */
    s = shm_wrap(name, reg.addr, reg.len);
    if (!s) munmap(reg.addr, reg.len);
  }
  if (!s) g_st.fetch_failures++;
  return s;
}

// ---- R entry points ----------------------------------------------------------------------------
/* At exit: withdraw the registry entry, free the pool's idle pre-faulted regions and release this process's claims on
   node-level copies (deleting the ones nobody else holds). The node is not closed here: an exit path must not block on
   the network. Forked children skip all of this. */
static void efa_atexit(void) {
  if (getpid() != g_pid) return;
  if (g_myfile[0]) unlink(g_myfile);
  if (g_pool) { efaf_pool_close(g_pool); g_pool = NULL; }
  janitor_stop();
  unlink_published();
}

/* Access control: a per-registry secret. The first process creates <registry>/.token (16 random bytes, hex, mode 0600) with an atomic
   link(); everybody who can read it (same user, same registry directory = same job) sends it with every lookup, and an owner drops
   lookups with a different token before the requester is added to its address vector. Not encryption: it keeps other jobs/users in
   the same security group from looking up or reading regions. MORI_EFA_ACCESS=0 switches it off. Returns 0, or -1 if the file is unsafe. */
static unsigned char g_token[16];
static int g_have_token;

static int read_token_file(const char *path, unsigned char out[16]) {
  int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) return errno == ENOENT ? 1 : -1;
  struct stat st; char hex[64]; ssize_t n = -1;
  if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == geteuid() && (st.st_mode & 077) == 0) n = read(fd, hex, sizeof hex - 1);
  close(fd);
  if (n < 32) return -1;
  for (int i = 0; i < 16; i++) { unsigned v; if (sscanf(hex + 2 * i, "%2x", &v) != 1) return -1; out[i] = (unsigned char) v; }
  return 0;
}

static int load_token(void) {
  char path[600], tmp[700];
  snprintf(path, sizeof path, "%s/.token", g_regdir);
  for (int attempt = 0; attempt < 5; attempt++) {
    int rc = read_token_file(path, g_token);
    if (rc == 0) return 0;
    if (rc < 0) return -1;                                   /* exists but unsafe (other owner, group/world access, not a file) */
    unsigned char t[16];
    if (getrandom(t, sizeof t, 0) != (ssize_t) sizeof t) return -1;
    snprintf(tmp, sizeof tmp, "%s/.token.%x.tmp", g_regdir, (unsigned) g_pid);
    unlink(tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    char hex[40]; for (int i = 0; i < 16; i++) sprintf(hex + 2 * i, "%02x", t[i]);
    hex[32] = '\n';
    int ok = write(fd, hex, 33) == 33;
    close(fd);
    int lr = ok ? link(tmp, path) : -1;                      /* atomic create-if-absent; losers read the winner's file */
    unlink(tmp);
    if (lr == 0) { memcpy(g_token, t, 16); return 0; }
    if (!ok || errno != EEXIST) return -1;
  }
  return -1;
}

SEXP mori_efa_enable(SEXP regdir, SEXP share) {
  if (g_node) Rf_error("mori: EFA is already enabled in this process");
  if (TYPEOF(regdir) != STRSXP || XLENGTH(regdir) != 1 || STRING_ELT(regdir, 0) == NA_STRING) Rf_error("mori: `registry` must be a single string");
  snprintf(g_regdir, sizeof g_regdir, "%s", CHAR(STRING_ELT(regdir, 0)));
  mkdir(g_regdir, 0700);
  g_debug = getenv("MORI_EFA_DEBUG") != NULL;
  g_pid = getpid();
  g_lookup_timeout_ms = getenv("MORI_EFA_LOOKUP_TIMEOUT_MS") ? atoi(getenv("MORI_EFA_LOOKUP_TIMEOUT_MS")) : LOOKUP_TIMEOUT_MS;
  g_read_timeout_ms = getenv("MORI_EFA_READ_TIMEOUT_MS") ? atoi(getenv("MORI_EFA_READ_TIMEOUT_MS")) : READ_TIMEOUT_MS;
  if (g_lookup_timeout_ms <= 0) g_lookup_timeout_ms = LOOKUP_TIMEOUT_MS;
  if (g_read_timeout_ms <= 0) g_read_timeout_ms = READ_TIMEOUT_MS;
  g_share = (TYPEOF(share) == LGLSXP && XLENGTH(share) == 1 && LOGICAL(share)[0] != NA_LOGICAL) ? LOGICAL(share)[0] : 1;
  if (getenv("MORI_EFA_SWARM")) g_swarm = atoi(getenv("MORI_EFA_SWARM")) != 0;
  if (getenv("MORI_EFA_PIPELINE")) g_pipeline = atoi(getenv("MORI_EFA_PIPELINE")) != 0;
  if (getenv("MORI_EFA_SEG_MB") && atoi(getenv("MORI_EFA_SEG_MB")) > 0) g_seg_bytes = (size_t) atoi(getenv("MORI_EFA_SEG_MB")) << 20;
  if (getenv("MORI_EFA_POPULATE_THREADS") && atoi(getenv("MORI_EFA_POPULATE_THREADS")) > 0) g_pop_threads = atoi(getenv("MORI_EFA_POPULATE_THREADS"));
  if (getenv("MORI_EFA_SHARE")) g_share = atoi(getenv("MORI_EFA_SHARE")) != 0;
  if (getenv("MORI_EFA_SHARE_TTL_MS")) g_share_ttl_ns = (int64_t) atoll(getenv("MORI_EFA_SHARE_TTL_MS")) * 1000000LL;

  prune_stale_registry();
  sweep_copies_by_age(g_share_ttl_ns);   /* copies of earlier processes that were killed before they could clean up */
  efaf_pool_reap();   /* idle pool entries left by processes that died without running exit handlers */
  g_have_token = 0;
  if (!(getenv("MORI_EFA_ACCESS") && atoi(getenv("MORI_EFA_ACCESS")) == 0)) {
    if (load_token() != 0) Rf_error("mori: cannot create or read the access token '%s/.token' (it must be a regular file of this user with mode 0600); set MORI_EFA_ACCESS=0 to run without access control", g_regdir);
    g_have_token = 1;
  }
  efaf_opts o; memset(&o, 0, sizeof o);
  if (g_have_token) o.token = g_token;
  o.idle_us = getenv("MORI_EFA_IDLE_US") ? atoi(getenv("MORI_EFA_IDLE_US")) : 100;   /* do not burn a core per R process */
  int rc = efaf_node_open(&o, &g_node);
  if (rc) Rf_error("mori: could not open an EFA endpoint: %s (is the EFA provider available? try `fi_info -p efa`)", efaf_strerror(rc));
  efaf_pool_opts po; memset(&po, 0, sizeof po);                   /* knobs for experiments; defaults otherwise */
  po.disable_auto = 1;                                             /* no adaptive spares by default: with pipelined reads and huge pages a miss costs little, and each idle spare is as big as an object (measured: +85% node memory) */
  if (getenv("MORI_EFA_POOL_AUTO") && atoi(getenv("MORI_EFA_POOL_AUTO")) != 0) po.disable_auto = 0;   /* MORI_EFA_POOL_AUTO=1 turns them on */
  if (getenv("MORI_EFA_POOL_MAX_IDLE_GB")) po.max_idle_bytes = (size_t) (atof(getenv("MORI_EFA_POOL_MAX_IDLE_GB")) * 1073741824.0);
  if (getenv("MORI_EFA_POOL_TTL_MS")) po.idle_ttl_ms = atoi(getenv("MORI_EFA_POOL_TTL_MS"));
  if (getenv("MORI_EFA_POOL_THREADS")) po.threads = atoi(getenv("MORI_EFA_POOL_THREADS"));
  rc = efaf_pool_open(&po, &g_pool);
  if (rc) { efaf_node_close(g_node); g_node = NULL; Rf_error("mori: could not start the region pool"); }
  efaf_set_resolver(g_node, resolve_mori, NULL, HOLD_MS);

  efaf_addr me; efaf_node_addr(g_node, &me);
  if (write_registry_file(&me) != 0) {
    efaf_pool_close(g_pool); g_pool = NULL; efaf_node_close(g_node); g_node = NULL;
    Rf_error("mori: cannot write to the registry directory '%s'", g_regdir);
  }
  if (!g_atexit_set) { atexit(efa_atexit); g_atexit_set = 1; }
  if (g_share) janitor_start();
  mori_set_open_hook(efa_open_hook);

  char hex[2 * EFAF_ADDR_MAX + 1]; to_hex(me.bytes, me.len, hex);
  return Rf_mkString(hex);
}

/* efa_reap(): remove, on THIS node, node-level copies and lock files older than ttl_ms and pool entries of processes that no
   longer exist. Works without efa_enable(); meant for a Slurm epilog or a cron job. Returns c(copies = n, pool_entries = n). */
SEXP mori_efa_reap(SEXP ttl_ms) {
  double ttl = (TYPEOF(ttl_ms) == REALSXP && XLENGTH(ttl_ms) == 1) ? REAL(ttl_ms)[0] : (TYPEOF(ttl_ms) == INTSXP && XLENGTH(ttl_ms) == 1 ? (double) INTEGER(ttl_ms)[0] : 30000.0);
  if (!(ttl >= 0)) ttl = 30000.0;
  int copies = sweep_copies_by_age((int64_t) (ttl * 1e6));
  int pool = efaf_pool_reap();
  SEXP out = PROTECT(Rf_allocVector(INTSXP, 2)), nm = PROTECT(Rf_allocVector(STRSXP, 2));
  INTEGER(out)[0] = copies; INTEGER(out)[1] = pool < 0 ? 0 : pool;
  SET_STRING_ELT(nm, 0, Rf_mkChar("copies")); SET_STRING_ELT(nm, 1, Rf_mkChar("pool_entries"));
  Rf_setAttrib(out, R_NamesSymbol, nm);
  UNPROTECT(2);
  return out;
}

SEXP mori_efa_disable(void) {
  if (!g_node) return R_NilValue;
  mori_set_open_hook(NULL);
  if (g_myfile[0]) { unlink(g_myfile); g_myfile[0] = 0; }
  janitor_stop();
  unlink_published();   /* mappings stay valid */
  efaf_pool_close(g_pool); g_pool = NULL;
  efaf_node_close(g_node); g_node = NULL;
  return R_NilValue;
}

SEXP mori_efa_status(void) {
  enum { N = 31 };
  const char *nm[N] = { "enabled", "fetches", "fetch_failures", "fetched_bytes", "fetch_secs", "lookup_secs", "alloc_secs", "read_secs",
                        "local_opens", "resolves", "pool_hits", "pool_misses", "pool_idle_entries",
                        "lookups_served", "pins_granted", "pins_released", "pins_expired", "regions_live", "pins_now", "regions_freed",
                        "shared_opens", "leader_waits", "wait_secs", "copies_published", "copies_evicted", "lookups_denied",
                        "swarm_fetches", "swarm_segs_owner", "swarm_segs_peer", "swarm_fallbacks", "private_fallbacks" };
  double v[N] = {0};
  v[0] = g_node != NULL; v[1] = (double) g_st.fetches; v[2] = (double) g_st.fetch_failures; v[3] = g_st.bytes; v[4] = g_st.secs;
  v[5] = g_st.lookup_secs; v[6] = g_st.alloc_secs; v[7] = g_st.read_secs; v[8] = (double) g_st.local_opens;
  v[9] = (double) __atomic_load_n(&g_st.resolves, __ATOMIC_RELAXED);
  if (g_pool) { efaf_pool_stats ps; efaf_pool_get_stats(g_pool, &ps); v[10] = (double) ps.hits; v[11] = (double) ps.misses; v[12] = ps.idle_entries; }
  if (g_node) {
    efaf_stats st; efaf_node_stats(g_node, &st);
    v[13] = (double) st.lookups; v[14] = (double) st.pins_granted; v[15] = (double) st.pins_released; v[16] = (double) st.pins_expired;
    v[17] = st.regions; v[18] = st.pins_now; v[19] = (double) st.regions_freed; v[25] = (double) st.denied;
  }
  v[20] = (double) __atomic_load_n(&g_st.shared_opens, __ATOMIC_RELAXED); v[21] = (double) g_st.leader_waits; v[22] = g_st.wait_secs;
  pthread_mutex_lock(&g_hmu); for (struct published *p = g_published; p; p = p->next) v[23] += 1; pthread_mutex_unlock(&g_hmu);
  v[24] = (double) __atomic_load_n(&g_st.evicted, __ATOMIC_RELAXED);
  v[26] = (double) g_st.swarm_fetches; v[27] = (double) g_st.swarm_segs_owner; v[28] = (double) g_st.swarm_segs_peer; v[29] = (double) g_st.swarm_fallbacks; v[30] = (double) g_st.private_fallbacks;
  SEXP out = PROTECT(Rf_allocVector(REALSXP, N)), names = PROTECT(Rf_allocVector(STRSXP, N));
  for (int i = 0; i < N; i++) { REAL(out)[i] = v[i]; SET_STRING_ELT(names, i, Rf_mkChar(nm[i])); }
  Rf_setAttrib(out, R_NamesSymbol, names);
  UNPROTECT(2);
  return out;
}
#endif /* MORI_NO_EFA */
