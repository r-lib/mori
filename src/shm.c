/* Generated from libmizu by tools/vendor.sh — do not edit.
   Upstream: https://github.com/shikokuchuo/libmizu
   Ref: 1a2a9be7ee7146882c96ab146aba4c10b05d4fc7 (commit 1a2a9be7ee7146882c96ab146aba4c10b05d4fc7, 2026-12-31T13:51:18Z)
   Source: libmizu src/shm.c — the shared-memory region layer of mori. */




#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "mori_region.h"






static unsigned int mori_counter_seed(uint64_t x) {
  x ^= x >> 30; x *= 0xbf58476d1ce4e5b9ULL;
  x ^= x >> 27; x *= 0x94d049bb133111ebULL;
  x ^= x >> 31;
  return (unsigned int) x;
}

static int mori_hex_valid(const char *s) {
  if (*s == '\0') return 0;
  for (; *s != '\0'; s++)
    if (!((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'f'))) return 0;
  return 1;
}

static MORI_MAYBE_UNUSED int mori_region_suffix_valid(const char *s) {
  const char *q = s;
  while ((*q >= '0' && *q <= '9') || (*q >= 'a' && *q <= 'f')) q++;
  return q != s && *q == '_' && mori_hex_valid(q + 1);
}




#ifdef _WIN32

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#define MORI_HINT_NOSPACE \
  "Free disk space backing the system paging file."

static int mori_err_classify(long code) {
  switch ((DWORD) code) {
  case ERROR_DISK_FULL:
    return MORI_ERRCAT_NOSPACE;
  case ERROR_NOT_ENOUGH_MEMORY:
  case ERROR_OUTOFMEMORY:
  case ERROR_COMMITMENT_LIMIT:
  case ERROR_NO_SYSTEM_RESOURCES:
    return MORI_ERRCAT_NOMEMORY;
  default:
    return MORI_ERRCAT_OTHER;
  }
}

static size_t mori_region_name(char *name, size_t size, unsigned int pid) {
  static _Atomic unsigned int counter;
  if (atomic_load_explicit(&counter, memory_order_relaxed) == 0) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    unsigned int seed = mori_counter_seed((uint64_t) t.QuadPart ^
                                          ((uint64_t) pid << 40) ^
                                          (uint64_t) (uintptr_t) &counter);
    if (seed == 0) seed = 1;

    unsigned int expect = 0;
    (void) atomic_compare_exchange_strong_explicit(&counter, &expect, seed,
                                                   memory_order_relaxed,
                                                   memory_order_relaxed);
  }
  unsigned int c = atomic_fetch_add_explicit(&counter, 1,
                                             memory_order_relaxed);
  int n = snprintf(name, size, MORI_PREFIX_LITERAL "%lx_%x",
                   (unsigned long) pid, c);
  return (n > 0 && (size_t) n < size) ? (size_t) n : 0;
}

mori_errcat mori_shm_create_stack(mori_shm *shm, size_t size) {

  shm->addr = NULL;
  shm->size = 0;
  shm->collapsed = 0;
  shm->handle = NULL;
  shm->pid = (unsigned int) GetCurrentProcessId();

  DWORD hi = (DWORD) ((uint64_t) size >> 32);
  DWORD lo = (DWORD) (size & 0xFFFFFFFF);

  shm->name_len = (uint8_t) mori_region_name(shm->name, sizeof(shm->name), shm->pid);
  HANDLE h = CreateFileMappingA(
    INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, hi, lo, shm->name
  );
  if (h == NULL) return mori_err_classify((long) GetLastError());
  if (GetLastError() == ERROR_ALREADY_EXISTS) {
    CloseHandle(h);
    return MORI_ERRCAT_EXISTS;
  }

  void *addr = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, size);
  if (addr == NULL) {
    long code = (long) GetLastError();
    CloseHandle(h);
    return mori_err_classify(code);
  }

  shm->addr = addr;
  shm->size = size;
  shm->handle = h;
  return MORI_ERRCAT_NONE;
}

int mori_shm_open_stack(mori_shm *shm, const char *name) {

  shm->addr = NULL;
  shm->size = 0;
  shm->collapsed = 0;
  shm->handle = NULL;
  if (mori_shm_set_name(shm, name) != 0) return -1;
  shm->pid = MORI_SHM_PID_CONSUMER;

  HANDLE h = OpenFileMappingA(FILE_MAP_READ, FALSE, name);
  if (h == NULL) return -1;

  void *addr = MapViewOfFile(h, FILE_MAP_READ, 0, 0, 0);
  if (addr == NULL) {
    CloseHandle(h);
    return -1;
  }

  MEMORY_BASIC_INFORMATION mbi;
  if (VirtualQuery(addr, &mbi, sizeof(mbi)) == 0) {
    UnmapViewOfFile(addr);
    CloseHandle(h);
    return -1;
  }






  shm->addr = addr;
  shm->size = mbi.RegionSize;
  shm->handle = h;
  return 0;
}

static void shm_name_remove(mori_shm *shm) {
  (void) shm;
}

void mori_shm_close_stack(mori_shm *shm, int unlink) {
  (void) unlink;
  if (shm->addr != NULL) UnmapViewOfFile(shm->addr);
  if (shm->handle != NULL) CloseHandle(shm->handle);
  shm->addr = NULL;
  shm->handle = NULL;
}



char **mori_shm_reap(int *n) {
  *n = 0;
  return NULL;
}

#else

#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <limits.h>
#include <time.h>

#ifndef MAP_POPULATE
#define MAP_POPULATE 0
#endif

#ifndef PATH_MAX
#define PATH_MAX 1024
#endif

static inline int mori_shm_is_creator(const mori_shm *shm) {
  return shm->pid != MORI_SHM_PID_CONSUMER &&
         shm->pid == (unsigned int) getpid();
}

int mori_posix_temp_dir(char *buf, size_t size) {
  const char *tmp = getenv("TMPDIR");
  if (tmp != NULL && tmp[0] != '\0') {
    int n = snprintf(buf, size, "%s", tmp);
    return (n > 0 && (size_t) n < size) ? 0 : -1;
  }
#ifdef __APPLE__
  size_t len = confstr(_CS_DARWIN_USER_TEMP_DIR, buf, size);
  if (len > 0 && len <= size) return 0;
#endif
  int n = snprintf(buf, size, "%s", "/tmp");
  return (n > 0 && (size_t) n < size) ? 0 : -1;
}

#define MORI_HINT_NOSPACE \
  "Shared memory is provisioned at the OS or container level; in containers, " \
  "raise it at start (e.g. `docker run --shm-size=2g ...`)."

static int mori_err_classify(long code) {
  switch ((int) code) {
  case ENOSPC:
    return MORI_ERRCAT_NOSPACE;
  case ENOMEM:
    return MORI_ERRCAT_NOMEMORY;
  default:
    return MORI_ERRCAT_OTHER;
  }
}

#ifdef __linux__

#include <sys/statvfs.h>

int mori_shm_os_open(const char *name, int flags, mode_t mode) {
  char path[64];
  snprintf(path, sizeof(path), "/dev/shm%s", name);


  return open(path, flags | O_CLOEXEC, mode);
}

static int mori_shm_os_unlink(const char *name) {
  char path[64];
  snprintf(path, sizeof(path), "/dev/shm%s", name);
  return unlink(path);
}

#else

int mori_shm_os_open(const char *name, int flags, mode_t mode) {



  int fd = shm_open(name, flags, mode);
  if (fd >= 0 && fcntl(fd, F_SETFD, FD_CLOEXEC) != 0) {
    int err = errno;
    close(fd);
    errno = err;
    return -1;
  }
  return fd;
}

#ifdef __APPLE__

#include <sys/posix_shm.h>

MORI_STATIC_ASSERT(MORI_NAME_MAX <= PSHMNAMLEN + 1,
                   "region names fit Darwin's shared-memory name bound");

















static int mori_log_dir(char *out, size_t size) {
  char base[PATH_MAX];
  if (mori_posix_temp_dir(base, sizeof(base)) != 0) return -1;

  size_t bl = strlen(base);
  while (bl > 1 && base[bl - 1] == '/') base[--bl] = '\0';

  int n = snprintf(out, size, "%s/mori", base);
  return (n > 0 && (size_t) n < size) ? 0 : -1;
}








#define MORI_LOG_PID_MASK 0xffffffff00000000ull
#define MORI_LOG_NO_FD    0xffffffffu
#define MORI_LOG_MINE     ((uint64_t) (uint32_t) getpid() << 32)
static _Atomic uint64_t mori_log_state = MORI_LOG_NO_FD;





#define MORI_LOG_TRUNC_MIN 256

#ifdef MORI_TEST_HOOKS
long mori_log_trunc_min(void) {
  return MORI_LOG_TRUNC_MIN;
}
#endif






static _Atomic long mori_log_live  = 0;
static _Atomic long mori_log_dirty = 0;


static int mori_log_path(char *dir, size_t dsize, char *path, size_t psize) {
  if (mori_log_dir(dir, dsize) != 0) return -1;
  int n = snprintf(path, psize, "%s/%s%x", dir, &MORI_PREFIX_LITERAL[1],
                   (unsigned) getpid());
  return n > 0 && (size_t) n < psize ? 0 : -1;
}





static void mori_log_append(const char *name) {
  atomic_fetch_add_explicit(&mori_log_live, 1, memory_order_relaxed);
  atomic_fetch_add_explicit(&mori_log_dirty, 1, memory_order_relaxed);

  const char *us = strrchr(name, '_');
  if (us == NULL) return;
  uint32_t rec = (uint32_t) strtoul(us + 1, NULL, 16);

  const uint64_t mine = MORI_LOG_MINE;
  uint64_t cur = atomic_load_explicit(&mori_log_state, memory_order_acquire);
  if ((cur & MORI_LOG_PID_MASK) != mine) {


    uint64_t want = mine | MORI_LOG_NO_FD;
    if (atomic_compare_exchange_strong_explicit(&mori_log_state, &cur, want,
                                                memory_order_acq_rel,
                                                memory_order_acquire))
      cur = want;
  }
  int fd = (int32_t) (uint32_t) cur;
  if (fd < 0) {
    char dir[PATH_MAX], path[PATH_MAX];
    if (mori_log_path(dir, sizeof(dir), path, sizeof(path)) != 0) return;
    int nfd = open(path, O_CREAT | O_WRONLY | O_APPEND | O_CLOEXEC, 0600);
    if (nfd < 0 && errno == ENOENT) {
      mkdir(dir, 0700);
      nfd = open(path, O_CREAT | O_WRONLY | O_APPEND | O_CLOEXEC, 0600);
    }
    if (nfd < 0) return;



    const uint64_t want = mine | MORI_LOG_NO_FD;
    while (cur == want &&
           !atomic_compare_exchange_weak_explicit(&mori_log_state, &cur,
                                                  mine | (uint32_t) nfd,
                                                  memory_order_acq_rel,
                                                  memory_order_acquire))
      ;
    if (cur == want) {
      fd = nfd;
    } else {
      close(nfd);
      fd = (int32_t) (uint32_t) cur;
    }
  }
  ssize_t w = write(fd, &rec, sizeof(rec));
  (void) w;
}






static void mori_log_release(void) {
  if (atomic_fetch_sub_explicit(&mori_log_live, 1, memory_order_relaxed) != 1)
    return;
  uint64_t cur = atomic_load_explicit(&mori_log_state, memory_order_acquire);
  if ((cur & MORI_LOG_PID_MASK) != MORI_LOG_MINE)
    return;
  int fd = (int32_t) (uint32_t) cur;
  if (fd < 0) return;
  if (atomic_load_explicit(&mori_log_dirty, memory_order_relaxed) <
      MORI_LOG_TRUNC_MIN)
    return;
  ftruncate(fd, 0);


  atomic_store_explicit(&mori_log_dirty, 0, memory_order_relaxed);
}










__attribute__((destructor)) void mori_log_teardown(void) {
  if (atomic_load_explicit(&mori_log_live, memory_order_relaxed) != 0)
    return;
  uint64_t cur = atomic_load_explicit(&mori_log_state, memory_order_acquire);
  if ((cur & MORI_LOG_PID_MASK) != MORI_LOG_MINE)
    return;
  char dir[PATH_MAX], path[PATH_MAX];
  if (mori_log_path(dir, sizeof(dir), path, sizeof(path)) != 0) return;
  unlink(path);
  rmdir(dir);
  atomic_store_explicit(&mori_log_state, MORI_LOG_MINE | MORI_LOG_NO_FD,
                        memory_order_relaxed);
}

#endif

static int mori_shm_os_unlink(const char *name) {
  return shm_unlink(name);
}

#endif

#if defined(__linux__) || defined(__APPLE__)

#include <signal.h>
#include <dirent.h>

static int mori_pid_alive(pid_t pid) {
  if (pid <= 0) return 1;
  if (kill(pid, 0) == 0) return 1;
  return errno == EPERM;
}





static int mori_reap_unlink(const char *name,
                            char ***list, size_t *cap, size_t *count) {
  if (mori_shm_os_unlink(name) != 0) return 0;
  if (*count == *cap) {
    size_t ncap = *cap ? *cap * 2 : 8;
    char **grown = realloc(*list, ncap * sizeof(**list));
    if (grown == NULL) return -1;
    *list = grown;
    *cap = ncap;
  }
  size_t len = strlen(name) + 1;
  char *copy = malloc(len);
  if (copy == NULL) return -1;
  memcpy(copy, name, len);
  (*list)[(*count)++] = copy;
  return 0;
}

#ifdef __APPLE__




static int mori_reap_log(const char *path, unsigned long pid,
                        char ***list, size_t *cap, size_t *count) {
  FILE *f = fopen(path, "rbe");
  if (f == NULL) return 0;
  uint32_t rec;
  int rc = 0;
  while (fread(&rec, sizeof(rec), 1, f) == 1) {
    char name[MORI_NAME_MAX];
    int n = snprintf(name, sizeof(name), "%s%lx_%x",
                     MORI_PREFIX_LITERAL, pid, (unsigned int) rec);
    if (n <= 0 || (size_t) n >= sizeof(name)) continue;
    if (mori_reap_unlink(name, list, cap, count) != 0) {
      rc = -1;
      break;
    }
  }
  (void) fclose(f);
  return rc;
}
#endif





char **mori_shm_reap(int *n) {
  *n = 0;

  const char *prefix = &MORI_PREFIX_LITERAL[1];
  const size_t prefix_len = strlen(prefix);
  char **list = NULL;
  size_t cap = 0, count = 0;

#ifdef __linux__
  DIR *dir = opendir("/dev/shm");
  if (dir == NULL) return NULL;

  struct dirent *ent;
  while ((ent = readdir(dir)) != NULL) {
    const char *fname = ent->d_name;
    if (strncmp(fname, prefix, prefix_len) != 0) continue;
    if (strlen(fname) + 1 >= MORI_NAME_MAX) continue;

    const char *pid_str = fname + prefix_len;
    if (!mori_region_suffix_valid(pid_str))
      continue;
    long pid = strtol(pid_str, NULL, 16);
    if (mori_pid_alive((pid_t) pid)) continue;

    char shm_name[MORI_NAME_MAX];
    int wn = snprintf(shm_name, sizeof(shm_name), "/%s", fname);
    if (wn <= 0 || (size_t) wn >= sizeof(shm_name)) continue;
    if (mori_reap_unlink(shm_name, &list, &cap, &count) != 0) break;
  }
  closedir(dir);
#else
  char scan[PATH_MAX];
  if (mori_log_dir(scan, sizeof(scan)) != 0) return NULL;
  DIR *dir = opendir(scan);
  if (dir == NULL) return NULL;

  struct dirent *ent;
  while ((ent = readdir(dir)) != NULL) {
    const char *fname = ent->d_name;
    if (strncmp(fname, prefix, prefix_len) != 0) continue;
    if (strlen(fname) + 3 >= MORI_NAME_MAX) continue;

    const char *pid_str = fname + prefix_len;
    if (!mori_hex_valid(pid_str)) continue;
    long pid = strtol(pid_str, NULL, 16);
    if (mori_pid_alive((pid_t) pid)) continue;

    char path[PATH_MAX];
    int pn = snprintf(path, sizeof(path), "%s/%s", scan, fname);
    if (pn <= 0 || (size_t) pn >= sizeof(path)) continue;
    if (mori_reap_log(path, (unsigned long) pid, &list, &cap, &count) != 0)
      break;
    unlink(path);
  }
  closedir(dir);
  rmdir(scan);
#endif

  *n = (int) count;
  return list;
}

#else

char **mori_shm_reap(int *n) {
  *n = 0;
  return NULL;
}

#endif

static size_t mori_region_name(char *name, size_t size, unsigned int pid) {
  static _Atomic unsigned int counter;
  if (atomic_load_explicit(&counter, memory_order_relaxed) == 0) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    unsigned int seed = mori_counter_seed(((uint64_t) ts.tv_sec << 32) ^
                                          (uint64_t) ts.tv_nsec ^
                                          ((uint64_t) pid << 40) ^
                                          (uint64_t) (uintptr_t) &counter);
    if (seed == 0) seed = 1;

    unsigned int expect = 0;
    (void) atomic_compare_exchange_strong_explicit(&counter, &expect, seed,
                                                   memory_order_relaxed,
                                                   memory_order_relaxed);
  }
  unsigned int c = atomic_fetch_add_explicit(&counter, 1,
                                             memory_order_relaxed);
  int n = snprintf(name, size, MORI_PREFIX_LITERAL "%x_%x", pid, c);
  return (n > 0 && (size_t) n < size) ? (size_t) n : 0;
}




static int mori_create_fail(int fd, const char *name, int code) {
  close(fd);
  mori_shm_os_unlink(name);
#ifdef __APPLE__
  mori_log_release();
#endif
  return mori_err_classify(code);
}



void *mori_mmap_aligned(int fd, size_t size, int prot, int flags) {
#ifdef __linux__
  if (size >= MORI_HUGE_EXTENT) {
    void *base = mmap(NULL, size + MORI_HUGE_EXTENT, PROT_NONE,
                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (base != MAP_FAILED) {
      const uintptr_t lo = (uintptr_t) base;
      const uintptr_t at = (lo + MORI_HUGE_EXTENT - 1) &
                           ~(uintptr_t) (MORI_HUGE_EXTENT - 1);
      void *addr = mmap((void *) at, size, prot, flags | MAP_FIXED, fd, 0);
      if (addr != MAP_FAILED) {


        const long ps = sysconf(_SC_PAGESIZE);
        const size_t mapped =
          ps > 0 ? (size + (size_t) ps - 1) / (size_t) ps * (size_t) ps : size;
        const uintptr_t map_end = at + mapped;
        const uintptr_t rsv_end = lo + size + MORI_HUGE_EXTENT;
        if (at > lo) (void) munmap((void *) lo, at - lo);
        if (rsv_end > map_end)
          (void) munmap((void *) map_end, rsv_end - map_end);
        return addr;
      }
      (void) munmap(base, size + MORI_HUGE_EXTENT);
    }
  }
#endif
  return mmap(NULL, size, prot, flags, fd, 0);
}





mori_errcat mori_shm_create_stack(mori_shm *shm, size_t size) {

  shm->addr = NULL;
  shm->size = 0;
  shm->collapsed = 0;

  shm->pid = (unsigned int) getpid();
  shm->name_len = (uint8_t) mori_region_name(shm->name, sizeof(shm->name), shm->pid);
  int fd = mori_shm_os_open(shm->name, O_CREAT | O_EXCL | O_RDWR, 0600);
  if (fd < 0)
    return errno == EEXIST ? MORI_ERRCAT_EXISTS : mori_err_classify(errno);

#ifdef __APPLE__
  mori_log_append(shm->name);
#endif

  if (ftruncate(fd, (off_t) size) != 0)
    return mori_create_fail(fd, shm->name, errno);

#ifdef __linux__







  struct statvfs sv;



  if (fstatvfs(fd, &sv) == 0 && sv.f_blocks != 0 &&
      (uint64_t) size > (uint64_t) sv.f_bavail * sv.f_frsize)
    return mori_create_fail(fd, shm->name, ENOSPC);
#endif

#if defined(__linux__)





  void *addr = mori_mmap_aligned(fd, size, PROT_READ | PROT_WRITE,
                                 MAP_SHARED);
  if (addr == MAP_FAILED)
    return mori_create_fail(fd, shm->name, errno);
#ifdef MADV_HUGEPAGE



  if (size >= MORI_HUGE_EXTENT)
    (void) madvise(addr, size, MADV_HUGEPAGE);
#endif
  int reserved = 0;











  if (size >= MORI_HUGE_EXTENT) {
    const size_t whole = size & ~(MORI_HUGE_EXTENT - 1);






    int touched = 1;
    for (size_t off = 0; touched && off < whole; off += MORI_HUGE_EXTENT)
      touched = madvise((char *) addr + off, 1, MADV_POPULATE_WRITE) == 0;
    if (touched && madvise(addr, whole, MADV_COLLAPSE) == 0) {
      shm->collapsed = 1;
      reserved = whole == size ||
                 madvise((char *) addr + whole, size - whole,
                         MADV_POPULATE_WRITE) == 0;
    }
  }
  if (!reserved && madvise(addr, size, MADV_POPULATE_WRITE) != 0) {
    int perr = errno;
    munmap(addr, size);
    if (perr != EINVAL)
      return mori_create_fail(fd, shm->name, perr);




    int ferr = posix_fallocate(fd, 0, (off_t) size);
    if (ferr != 0)
      return mori_create_fail(fd, shm->name, ferr);
    addr = mori_mmap_aligned(fd, size, PROT_READ | PROT_WRITE,
                             MAP_SHARED | MAP_POPULATE);
    if (addr == MAP_FAILED)
      return mori_create_fail(fd, shm->name, errno);
#ifdef MADV_HUGEPAGE
    if (size >= MORI_HUGE_EXTENT)
      (void) madvise(addr, size, MADV_HUGEPAGE);
#endif
  }
  close(fd);
#else
  void *addr = mori_mmap_aligned(fd, size, PROT_READ | PROT_WRITE,
                                 MAP_SHARED | MAP_POPULATE);
  if (addr == MAP_FAILED)
    return mori_create_fail(fd, shm->name, errno);

  close(fd);

#ifdef MADV_HUGEPAGE
  if (size >= MORI_HUGE_EXTENT)
    (void) madvise(addr, size, MADV_HUGEPAGE);
#endif
#endif



  shm->addr = addr;
  shm->size = size;
  return MORI_ERRCAT_NONE;
}

int mori_shm_map_named(mori_shm *shm, const char *name, int oflag, int prot,
                      int mapflags) {
  shm->addr = NULL;
  shm->size = 0;
  shm->collapsed = 0;
  if (mori_shm_set_name(shm, name) != 0) return -1;
  shm->pid = MORI_SHM_PID_CONSUMER;

  int fd = mori_shm_os_open(name, oflag, 0);
  if (fd < 0) return -1;

  struct stat st;
  if (fstat(fd, &st) != 0) {
    close(fd);
    return -1;
  }
  size_t size = (size_t) st.st_size;
  void *addr = mori_mmap_aligned(fd, size, prot, mapflags);
  if (addr == MAP_FAILED) {
    close(fd);
    return -1;
  }
  close(fd);

  shm->addr = addr;
  shm->size = size;
  return 0;
}

int mori_shm_open_stack(mori_shm *shm, const char *name) {




  if (mori_shm_map_named(shm, name, O_RDONLY, PROT_READ, MAP_SHARED) != 0)
    return -1;

#ifdef MADV_HUGEPAGE
  if (shm->size >= MORI_HUGE_EXTENT)
    (void) madvise(shm->addr, shm->size, MADV_HUGEPAGE);
#endif


  return 0;
}

static void shm_name_remove(mori_shm *shm) {
  mori_shm_os_unlink(shm->name);
#ifdef __APPLE__


  if (mori_shm_is_creator(shm)) mori_log_release();
#endif
}

void mori_shm_close_stack(mori_shm *shm, int unlink) {
  if (shm->addr != NULL) munmap(shm->addr, shm->size);
  if (unlink) shm_name_remove(shm);
  shm->addr = NULL;
}

#endif



MORI_COLD void mori_err_describe(mori_errcat category, const char **summary,
                      const char **hint) {
  *hint = "";
  switch (category) {
  case MORI_ERRCAT_NOSPACE:
    *summary = "out of space";
    *hint = MORI_HINT_NOSPACE;
    break;
  case MORI_ERRCAT_NOMEMORY:
    *summary = "not enough memory";
    break;
  case MORI_ERRCAT_EXISTS:



    *summary = "the region name is already in use";
    *hint = "Clear orphans of crashed processes with prune_shared() before a "
            "PID is reused.";
    break;
  case MORI_ERRCAT_NOT_PORTABLE:
    *summary = "the value has no portable representation";
    break;
  default:
    *summary = "an unexpected error occurred";
    break;
  }
}



mori_shm *mori_shm_alloc(void) {
  mori_shm *shm = malloc(sizeof(mori_shm));
  if (shm != NULL) atomic_init(&shm->refs, 1);
  return shm;
}

void mori_shm_close_heap(mori_shm *shm, int unlink) {
  if (unlink) shm_name_remove(shm);
  if (atomic_fetch_sub_explicit(&shm->refs, 1, memory_order_acq_rel) != 1)
    return;
  mori_shm_close_stack(shm, 0);
  free(shm);
}

mori_errcat mori_shm_create_heap(mori_shm **out, size_t size) {
  *out = NULL;
  mori_shm *shm = mori_shm_alloc();
  if (shm == NULL) return MORI_ERRCAT_NOMEMORY;
  mori_errcat rc = mori_shm_create_stack(shm, size);
  if (rc != MORI_ERRCAT_NONE) {
    free(shm);
    return rc;
  }
  *out = shm;
  return MORI_ERRCAT_NONE;
}

mori_shm *mori_shm_open_heap(const char *name) {
  mori_shm *shm = mori_shm_alloc();
  if (shm == NULL) return NULL;
  if (mori_shm_open_stack(shm, name) != 0) {
    free(shm);
    return NULL;
  }
  return shm;
}





void mori_shm_host_release(mori_shm *shm) {
#ifdef _WIN32
  if (shm->handle != NULL) CloseHandle(shm->handle);
#else
  if (shm->name[0] != '\0' && mori_shm_is_creator(shm)) {
    mori_shm_os_unlink(shm->name);
#ifdef __APPLE__
    mori_log_release();
#endif
  }
#endif
}

