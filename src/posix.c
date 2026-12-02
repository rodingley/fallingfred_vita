/* posix.c -- the parts of Android's C library that Mono and Unity need and
 * Zombie Tsunami's loader (imports.c) did not have:
 *
 *   - signals, made out of flags (Mono's garbage collector uses them to stop
 *     and restart threads; see posix.h)
 *   - mmap: memory that can hold code (Mono compiles the game's C# code to
 *     ARM code while the game runs), and the garbage collector's heap
 *   - fake /proc and /dev files (the garbage collector reads /proc/self/maps,
 *     /proc/self/stat and /proc/stat)
 *   - Android's ctype tables, SHA1, environment, and many small stubs
 *
 * Entries for these are in posix_dynlib[] at the bottom of the file.
 */

#include <vitasdk.h>
#include <kubridge.h>

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "config.h"
#include "posix.h"
#include "mods.h"
#include "so_platform.h"
#include "so_util.h"
#include "stage1.h"
#include "zlib/zlib.h"

#define L_EINTR 4
#define L_EBADF 9
#define L_ENOMEM 12
#define L_EINVAL 22
#define L_ESRCH 3
#define L_ENOSYS 38

#define FAKE_PID 4242
#define FAKE_UID 10042

static SceKernelLwMutexWork sig_lock, map_lock;

/* ================================================================== */
/* threads and signals                                                  */
/* ================================================================== */

#define MAX_THR 128
#define NSIG_ 65

typedef struct {
  volatile SceUID tid; /* 0 = free */
  int detached;
  uint64_t pending;
  uint64_t mask;
  SceUID wake; /* signalled when a signal is sent to this thread */
} thr_t;

static thr_t thr[MAX_THR];
static volatile int pending_total;

typedef struct {
  uintptr_t fn;
  uint64_t mask; /* inside form (bit n = signal n) */
  uint32_t flags;
} sig_handler_t;
static sig_handler_t handlers[NSIG_];

/* Android's sigset_t: bit n-1 is signal n.  Inside here bit n is signal n. */
static uint64_t from_sigset(uint32_t set) { return (uint64_t)set << 1; }
static uint32_t to_sigset(uint64_t m) { return (uint32_t)(m >> 1); }

static thr_t *thr_find(SceUID tid) {
  for (int i = 0; i < MAX_THR; i++)
    if (thr[i].tid == tid)
      return &thr[i];
  return NULL;
}

static thr_t *thr_get(SceUID tid) {
  thr_t *t = thr_find(tid);
  if (t)
    return t;
  sceKernelLockLwMutex(&sig_lock, 1, NULL);
  t = thr_find(tid);
  for (int i = 0; !t && i < MAX_THR; i++) {
    if (thr[i].tid == 0) {
      t = &thr[i];
      t->pending = 0;
      t->mask = 0;
      t->detached = 0;
      if (t->wake <= 0)
        t->wake = sceKernelCreateSema("sigwake", 0, 0, 1, NULL);
      t->tid = tid;
    }
  }
  sceKernelUnlockLwMutex(&sig_lock, 1);
  if (!t)
    so_log("[sig] too many threads");
  return t;
}

void thr_register(SceUID tid, int detached) {
  thr_t *t = thr_get(tid);
  if (t)
    t->detached = detached;
}

void thr_set_detached(SceUID tid) {
  thr_t *t = thr_find(tid);
  if (t)
    t->detached = 1;
}

int thr_is_detached(SceUID tid) {
  thr_t *t = thr_find(tid);
  return t ? t->detached : 0;
}

void thr_exit_self(void) {
  thr_t *t = thr_find(sceKernelGetThreadId());
  if (!t)
    return;
  sceKernelLockLwMutex(&sig_lock, 1, NULL);
  if (t->pending)
    __sync_fetch_and_sub(&pending_total, __builtin_popcountll(t->pending));
  t->pending = 0;
  t->tid = 0;
  sceKernelUnlockLwMutex(&sig_lock, 1);
}

/* the thread that starts Mono: the garbage collector takes its stack as the
 * program's main stack (via /proc/self/stat) */
static uintptr_t main_stack_top;
void thr_set_main(void) {
  SceKernelThreadInfo ti;
  memset(&ti, 0, sizeof(ti));
  ti.size = sizeof(ti);
  if (sceKernelGetThreadInfo(sceKernelGetThreadId(), &ti) >= 0)
    main_stack_top = (uintptr_t)ti.stack + ti.stackSize;
  thr_get(sceKernelGetThreadId());
  so_log("[sig] main thread %d, stack top %08x", (int)sceKernelGetThreadId(), (unsigned)main_stack_top);
}

static void run_handler(thr_t *t, int sig) {
  sig_handler_t h = handlers[sig];
  if (h.fn <= 1) /* SIG_DFL, SIG_IGN */
    return;
  uint64_t saved = t->mask;
  if (!(h.flags & 0x40000000)) /* unless SA_NODEFER */
    t->mask |= 1ull << sig;
  t->mask |= h.mask;
  if (h.flags & 4) { /* SA_SIGINFO */
    uint32_t info[32];
    uint32_t uctx[200];
    memset(info, 0, sizeof(info));
    memset(uctx, 0, sizeof(uctx));
    info[0] = (uint32_t)sig;
    ((void (*)(int, void *, void *))h.fn)(sig, info, uctx);
  } else {
    ((void (*)(int))h.fn)(sig);
  }
  t->mask = saved;
}

/* runs every pending, unmasked signal of this thread; returns how many ran */
static int deliver(thr_t *t) {
  int n = 0;
  for (;;) {
    sceKernelLockLwMutex(&sig_lock, 1, NULL);
    uint64_t ready = t->pending & ~t->mask;
    int sig = ready ? __builtin_ctzll(ready) : -1;
    if (sig >= 0) {
      t->pending &= ~(1ull << sig);
      __sync_fetch_and_sub(&pending_total, 1);
    }
    sceKernelUnlockLwMutex(&sig_lock, 1);
    if (sig < 0)
      return n;
    run_handler(t, sig);
    n++;
  }
}

void sig_poll(void) {
  if (!pending_total)
    return;
  thr_t *t = thr_find(sceKernelGetThreadId());
  if (t && (t->pending & ~t->mask))
    deliver(t);
}

static int sig_send(SceUID tid, int sig) {
  if (sig < 0 || sig >= NSIG_)
    return L_EINVAL;
  thr_t *t = thr_find(tid);
  if (!t)
    return L_ESRCH;
  if (sig == 0)
    return 0;
  sceKernelLockLwMutex(&sig_lock, 1, NULL);
  if (!(t->pending & (1ull << sig))) {
    t->pending |= 1ull << sig;
    __sync_fetch_and_add(&pending_total, 1);
  }
  sceKernelUnlockLwMutex(&sig_lock, 1);
  sceKernelSignalSema(t->wake, 1);
  if (tid == sceKernelGetThreadId())
    sig_poll();
  return 0;
}

static int sig_log_count;

static int pthread_kill_shim(uint32_t tid, int sig) {
  if (sig_log_count++ < 20)
    so_log("[sig] pthread_kill(%d, %d)", (int)tid, sig);
  return sig_send((SceUID)tid, sig);
}

static int tkill_shim(int tid, int sig) { return sig_send(tid, sig); }

static int raise_shim(int sig) {
  so_log("[sig] raise(%d)", sig);
  if (sig >= 0 && sig < NSIG_ && handlers[sig].fn > 1) {
    thr_t *t = thr_get(sceKernelGetThreadId());
    if (t)
      run_handler(t, sig);
    return 0;
  }
  if (sig == 6)
    so_fatal("the game called abort (SIGABRT)");
  return 0;
}

static int kill_shim(int pid, int sig) {
  if (pid == FAKE_PID || pid == 0)
    return raise_shim(sig);
  return -1;
}

/* Android's struct sigaction: handler, mask (4 bytes), flags, restorer */
typedef struct {
  uintptr_t handler;
  uint32_t mask;
  uint32_t flags;
  uintptr_t restorer;
} bionic_sigaction;

static int sigaction_shim(int sig, const bionic_sigaction *act, bionic_sigaction *old) {
  if (sig <= 0 || sig >= NSIG_)
    return -1;
  if (old) {
    memset(old, 0, sizeof(*old));
    old->handler = handlers[sig].fn;
    old->mask = to_sigset(handlers[sig].mask);
    old->flags = handlers[sig].flags;
  }
  if (act) {
    char b[64];
    so_log("[sig] sigaction(%d) -> %s flags 0x%x", sig, mod_where(act->handler, b, sizeof(b)), (unsigned)act->flags);
    handlers[sig].fn = act->handler;
    handlers[sig].mask = from_sigset(act->mask);
    handlers[sig].flags = act->flags;
  }
  return 0;
}

static uintptr_t bsd_signal_shim(int sig, uintptr_t fn) {
  if (sig <= 0 || sig >= NSIG_)
    return (uintptr_t)-1;
  uintptr_t old = handlers[sig].fn;
  handlers[sig].fn = fn;
  handlers[sig].flags = 0;
  handlers[sig].mask = 0;
  return old;
}

static int sigmask_common(int how, const uint32_t *set, uint32_t *old) {
  thr_t *t = thr_get(sceKernelGetThreadId());
  if (!t)
    return 0;
  if (old)
    *old = to_sigset(t->mask);
  if (set) {
    if (how == 0) /* SIG_BLOCK */
      t->mask |= from_sigset(*set);
    else if (how == 1) /* SIG_UNBLOCK */
      t->mask &= ~from_sigset(*set);
    else /* SIG_SETMASK */
      t->mask = from_sigset(*set);
  }
  sig_poll();
  return 0;
}

static int sigprocmask_shim(int how, const uint32_t *set, uint32_t *old) { return sigmask_common(how, set, old); }
static int pthread_sigmask_shim(int how, const uint32_t *set, uint32_t *old) { return sigmask_common(how, set, old); }

/* waits until a signal not in *mask arrives and has run */
static int sigsuspend_shim(const uint32_t *mask) {
  thr_t *t = thr_get(sceKernelGetThreadId());
  if (!t)
    return -1;
  uint64_t saved = t->mask;
  t->mask = mask ? from_sigset(*mask) : 0;
  for (;;) {
    if (deliver(t))
      break;
    SceUInt to = 100 * 1000;
    sceKernelWaitSema(t->wake, 1, &to);
  }
  t->mask = saved;
  errno = L_EINTR;
  return -1;
}

/* ================================================================== */
/* memory mapping                                                       */
/* ================================================================== */

#define PAGE 4096u
#define MAP_FIXED_ 0x10
#define MAP_ANON_ 0x20
#define PROT_EXEC_ 4

/* a run of pages with a bitmap: used for code (exec pool) and for the
 * garbage collector's heap (gc pool) */
typedef struct {
  const char *name;
  uintptr_t base;
  uint32_t pages;
  uint8_t *used; /* 1 byte a page: 0 free, 1 used (first), 2 used (rest) */
  uint32_t used_pages, peak_pages;
} pool_t;

static pool_t exec_pool = { "code", 0, 0, NULL, 0, 0 };
static pool_t gc_pool = { "gc heap", 0, 0, NULL, 0, 0 };

static uintptr_t pool_alloc(pool_t *p, uint32_t size) {
  uint32_t n = (size + PAGE - 1) / PAGE;
  if (!p->base || !n)
    return 0;
  sceKernelLockLwMutex(&map_lock, 1, NULL);
  uintptr_t res = 0;
  for (uint32_t i = 0; i + n <= p->pages;) {
    uint32_t j = 0;
    while (j < n && !p->used[i + j])
      j++;
    if (j == n) {
      p->used[i] = 1;
      memset(p->used + i + 1, 2, n - 1);
      res = p->base + i * PAGE;
      p->used_pages += n;
      if (p->used_pages > p->peak_pages)
        p->peak_pages = p->used_pages;
      break;
    }
    i += j + 1;
  }
  sceKernelUnlockLwMutex(&map_lock, 1);
  return res;
}

static int pool_owns(pool_t *p, uintptr_t a) { return p->base && a >= p->base && a < p->base + p->pages * PAGE; }

static void pool_free(pool_t *p, uintptr_t a, uint32_t size) {
  uint32_t first = (a - p->base) / PAGE, n = (size + PAGE - 1) / PAGE;
  sceKernelLockLwMutex(&map_lock, 1, NULL);
  for (uint32_t i = first; i < first + n && i < p->pages; i++)
    if (p->used[i]) {
      p->used[i] = 0;
      p->used_pages--;
    }
  sceKernelUnlockLwMutex(&map_lock, 1);
}

/* memory from the C heap (file contents, anonymous memory without code) */
#define MAX_HEAPMAPS 1024
static struct {
  uintptr_t addr;
  uint32_t size;
} heapmaps[MAX_HEAPMAPS];

static void heapmap_add(uintptr_t a, uint32_t size) {
  sceKernelLockLwMutex(&map_lock, 1, NULL);
  for (int i = 0; i < MAX_HEAPMAPS; i++)
    if (!heapmaps[i].addr) {
      heapmaps[i].addr = a;
      heapmaps[i].size = size;
      break;
    }
  sceKernelUnlockLwMutex(&map_lock, 1);
}

static int heapmap_take(uintptr_t a) {
  int found = 0;
  sceKernelLockLwMutex(&map_lock, 1, NULL);
  for (int i = 0; i < MAX_HEAPMAPS; i++)
    if (heapmaps[i].addr == a) {
      heapmaps[i].addr = 0;
      found = 1;
      break;
    }
  sceKernelUnlockLwMutex(&map_lock, 1);
  return found;
}

static int heapmap_contains(uintptr_t a) {
  for (int i = 0; i < MAX_HEAPMAPS; i++)
    if (heapmaps[i].addr && a >= heapmaps[i].addr && a < heapmaps[i].addr + heapmaps[i].size)
      return 1;
  return 0;
}

/* the C heap, for /proc/self/maps */
static uintptr_t heap_lo, heap_hi;

static int make_exec_pool(uint32_t size) {
  SceUID id = kuKernelAllocMemBlock("mono_code", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, size, NULL);
  void *base = NULL;
  if (id >= 0 && sceKernelGetMemBlockBase(id, &base) >= 0) {
    int r = kuKernelMemProtect(base, size, KU_KERNEL_PROT_READ | KU_KERNEL_PROT_WRITE | KU_KERNEL_PROT_EXEC);
    so_log("[mmap] code memory %u KB at %p: protect %08x", (unsigned)(size / 1024), base, (unsigned)r);
    if (r >= 0) {
      exec_pool.base = (uintptr_t)base;
      return 0;
    }
    sceKernelFreeMemBlock(id);
  } else {
    so_log("[mmap] code memory block: %08x", (unsigned)id);
  }
  /* second way: reserve, then commit with all three permissions */
  base = NULL;
  SceUID rid = kuKernelMemReserve(&base, size, SCE_KERNEL_MEMBLOCK_TYPE_USER_RW);
  if (rid >= 0) {
    int r = kuKernelMemCommit(base, size, KU_KERNEL_PROT_READ | KU_KERNEL_PROT_WRITE | KU_KERNEL_PROT_EXEC, NULL);
    so_log("[mmap] code memory (reserve/commit) at %p: %08x", base, (unsigned)r);
    if (r >= 0) {
      exec_pool.base = (uintptr_t)base;
      return 0;
    }
  } else {
    so_log("[mmap] reserve failed %08x", (unsigned)rid);
  }
  return -1;
}

static void pools_init(void) {
  uint32_t code_size = 16 * 1024 * 1024;
  if (make_exec_pool(code_size) == 0) {
    exec_pool.pages = code_size / PAGE;
    exec_pool.used = calloc(exec_pool.pages, 1);
  } else {
    so_log("[mmap] ERROR: no memory for compiled code (kubridge 0.3 or newer is needed)");
  }

  /* the garbage collector's heap: one big piece of the C heap, set aside now
   * (so it is near the start of the heap) and left out of /proc/self/maps */
  for (uint32_t mb = 48; mb >= 12; mb /= 2) {
    void *p = memalign(64 * 1024, mb * 1024 * 1024);
    if (p) {
      gc_pool.base = (uintptr_t)p;
      gc_pool.pages = mb * 1024 * 1024 / PAGE;
      gc_pool.used = calloc(gc_pool.pages, 1);
      so_log("[mmap] gc heap %u MB at %p", (unsigned)mb, p);
      break;
    }
  }

  SceKernelMemBlockInfo info;
  memset(&info, 0, sizeof(info));
  info.size = sizeof(info);
  void *probe = malloc(16);
  if (probe && sceKernelGetMemBlockInfoByAddr(probe, &info) >= 0) {
    heap_lo = (uintptr_t)info.mappedBase;
    heap_hi = heap_lo + info.mappedSize;
    so_log("[mmap] C heap %08x-%08x", (unsigned)heap_lo, (unsigned)heap_hi);
  }
  free(probe);
}

static int fake_fd_kind(int fd);
enum { FK_NONE = 0, FK_MEM, FK_ZERO, FK_RANDOM, FK_NULL };

static int mmap_log_count;

static void *mmap_shim(void *addr, uint32_t len, int prot, int flags, int fd, int32_t off) {
  int anon = (flags & MAP_ANON_) || fd < 0 || fake_fd_kind(fd) == FK_ZERO;
  uintptr_t res = 0;
  const char *how = "";

  if ((flags & MAP_FIXED_) && addr) {
    uintptr_t a = (uintptr_t)addr;
    if (pool_owns(&exec_pool, a) || pool_owns(&gc_pool, a) || heapmap_contains(a)) {
      if (anon)
        memset(addr, 0, len);
      res = a;
      how = "fixed";
    }
  } else if (anon && (prot & PROT_EXEC_) && fd < 0) {
    /* zeroed, as Linux gives it: Mono looks for all-zero slots in it */
    res = pool_alloc(&exec_pool, len);
    if (res)
      memset((void *)res, 0, len);
    how = "code";
  } else if (anon) {
    /* the garbage collector's heap (and Mono's other anonymous memory): its own
     * pool, so it is not inside the C heap that /proc/self/maps lists */
    res = pool_alloc(&gc_pool, len);
    if (res)
      memset((void *)res, 0, len);
    how = "anon";
  }
  if (!res && !(flags & MAP_FIXED_)) {
    void *p = memalign(PAGE, len ? len : 1);
    if (p) {
      if (anon) {
        memset(p, 0, len);
      } else {
        memset(p, 0, len);
        off_t cur = lseek(fd, 0, SEEK_CUR);
        lseek(fd, off, SEEK_SET);
        uint32_t got = 0;
        while (got < len) {
          int r = read(fd, (uint8_t *)p + got, len - got);
          if (r <= 0)
            break;
          got += r;
        }
        lseek(fd, cur, SEEK_SET);
      }
      res = (uintptr_t)p;
      heapmap_add(res, len);
      if (prot & PROT_EXEC_)
        kuKernelMemProtect((void *)(res & ~(PAGE - 1)), (len + PAGE - 1) & ~(PAGE - 1),
                           KU_KERNEL_PROT_READ | KU_KERNEL_PROT_WRITE | KU_KERNEL_PROT_EXEC);
      how = anon ? "heap" : "file";
    }
  }
  if (mmap_log_count++ < 40 || !res)
    so_log("[mmap] mmap(%p, %u, prot %d, flags 0x%x, fd %d) -> %s %08x", addr, (unsigned)len, prot, flags, fd, how,
           (unsigned)res);
  if (!res) {
    errno = L_ENOMEM;
    return (void *)-1;
  }
  return (void *)res;
}

static int munmap_shim(void *addr, uint32_t len) {
  uintptr_t a = (uintptr_t)addr;
  if (pool_owns(&exec_pool, a))
    pool_free(&exec_pool, a, len);
  else if (pool_owns(&gc_pool, a))
    pool_free(&gc_pool, a, len);
  else if (heapmap_take(a))
    free(addr);
  return 0;
}

static int mprotect_shim(void *addr, uint32_t len, int prot) {
  uintptr_t a = (uintptr_t)addr;
  if ((prot & PROT_EXEC_) && !pool_owns(&exec_pool, a)) {
    int r = kuKernelMemProtect((void *)(a & ~(PAGE - 1)), ((a + len + PAGE - 1) & ~(PAGE - 1)) - (a & ~(PAGE - 1)),
                               KU_KERNEL_PROT_READ | KU_KERNEL_PROT_WRITE | KU_KERNEL_PROT_EXEC);
    static int n;
    if (n++ < 20)
      so_log("[mmap] mprotect(%p, %u, %d) as code: %08x", addr, (unsigned)len, prot, (unsigned)r);
  }
  return 0;
}

static void *mremap_shim(void *a, uint32_t o, uint32_t n, int f) {
  (void)a; (void)o; (void)n; (void)f;
  errno = L_ENOMEM;
  return (void *)-1;
}

static int madvise_shim(void *a, uint32_t l, int adv) {
  (void)a; (void)l; (void)adv;
  return 0;
}

/* ================================================================== */
/* paths and fake files                                                 */
/* ================================================================== */

static int starts(const char *s, const char *p) { return strncmp(s, p, strlen(p)) == 0; }

const char *map_path(const char *in, char *out, size_t n) {
  if (!in)
    return in;
  if (!strcmp(in, ANDROID_APK))
    snprintf(out, n, "%s", APK_PATH);
  else if (starts(in, ANDROID_DATA "/"))
    snprintf(out, n, DATA_PATH "/%s", in + strlen(ANDROID_DATA "/"));
  else if (!strcmp(in, ANDROID_DATA))
    snprintf(out, n, DATA_PATH);
  else if (starts(in, ANDROID_SDCARD "/"))
    snprintf(out, n, DATA_PATH "/%s", in + strlen(ANDROID_SDCARD "/"));
  else if (in[0] == '/')
    snprintf(out, n, DATA_PATH "/root%s", in); /* anything else: a folder that does not exist */
  else
    snprintf(out, n, "%s", in);
  return out;
}

#define MAX_FAKE 32
#define FAKE_FD_BASE 900
static struct {
  int kind;
  char *data;
  uint32_t size, pos;
} fakes[MAX_FAKE];

static int fake_fd_kind(int fd) {
  int i = fd - FAKE_FD_BASE;
  return (i >= 0 && i < MAX_FAKE) ? fakes[i].kind : FK_NONE;
}
int is_fake_fd(int fd) { return fake_fd_kind(fd) != FK_NONE; }

static int fake_new(int kind, char *data, uint32_t size) {
  for (int i = 0; i < MAX_FAKE; i++)
    if (!__sync_val_compare_and_swap(&fakes[i].kind, 0, kind)) {
      fakes[i].data = data;
      fakes[i].size = size;
      fakes[i].pos = 0;
      return FAKE_FD_BASE + i;
    }
  free(data);
  return -1;
}

/* text of the fake files; returns a malloc'd buffer (or NULL: not a fake file) */
static char *fake_content(const char *p, uint32_t *size) {
  char self[32];
  snprintf(self, sizeof(self), "/proc/%d/", FAKE_PID);
  char buf[64];
  if (starts(p, self)) { /* /proc/<our pid>/x is /proc/self/x */
    snprintf(buf, sizeof(buf), "/proc/self/%s", p + strlen(self));
    p = buf;
  }
#define FAKE_MAX 65536
  char *out = malloc(FAKE_MAX);
  if (!out)
    return NULL;
  int n = 0;
  if (!strcmp(p, "/proc/self/maps")) {
    /* the writable parts the garbage collector must scan: the two libraries'
     * data, and the C heap in use (not the gc heap itself) */
    for (int i = 0; i < NUM_GAME_LIBS; i++) {
      so_module *m = &game_mods[i];
      n += snprintf(out + n, FAKE_MAX - n, "%08x-%08x r-xp 00000000 1f:01 %d /data/data/" GAME_PACKAGE "/lib/%s\n",
                    (unsigned)m->text_base, (unsigned)(m->text_base + m->text_size), 100 + i, m->name);
      n += snprintf(out + n, FAKE_MAX - n, "%08x-%08x rw-p 00000000 1f:01 %d /data/data/" GAME_PACKAGE "/lib/%s\n",
                    (unsigned)m->data_base, (unsigned)(m->data_base + m->data_size), 100 + i, m->name);
    }
    if (heap_lo) {
      struct mallinfo mi = mallinfo();
      uintptr_t top = heap_lo + (uintptr_t)mi.arena;
      if (top > heap_hi || top <= heap_lo)
        top = heap_hi;
      top = (top + PAGE - 1) & ~(PAGE - 1);
      uintptr_t glo = gc_pool.base, ghi = gc_pool.base + gc_pool.pages * PAGE;
      if (glo >= heap_lo && ghi <= top) {
        if (glo > heap_lo)
          n += snprintf(out + n, FAKE_MAX - n, "%08x-%08x rw-p 00000000 00:00 0 [heap]\n", (unsigned)heap_lo, (unsigned)glo);
        if (top > ghi)
          n += snprintf(out + n, FAKE_MAX - n, "%08x-%08x rw-p 00000000 00:00 0 [heap]\n", (unsigned)ghi, (unsigned)top);
      } else {
        n += snprintf(out + n, FAKE_MAX - n, "%08x-%08x rw-p 00000000 00:00 0 [heap]\n", (unsigned)heap_lo, (unsigned)top);
      }
    }
    if (exec_pool.base)
      n += snprintf(out + n, FAKE_MAX - n, "%08x-%08x r-xp 00000000 00:00 0\n", (unsigned)exec_pool.base,
                    (unsigned)(exec_pool.base + exec_pool.pages * PAGE));
    /* anonymous memory, as Linux lists it: neighbouring pieces as one line
     * (the collector skips the pieces that are its own heap) */
    sceKernelLockLwMutex(&map_lock, 1, NULL);
    for (uint32_t i = 0; i < gc_pool.pages && n < FAKE_MAX - 64;) {
      if (!gc_pool.used[i]) {
        i++;
        continue;
      }
      uint32_t j = i + 1;
      while (j < gc_pool.pages && gc_pool.used[j])
        j++;
      n += snprintf(out + n, FAKE_MAX - n, "%08x-%08x rw-p 00000000 00:00 0\n", (unsigned)(gc_pool.base + i * PAGE),
                    (unsigned)(gc_pool.base + j * PAGE));
      i = j;
    }
    sceKernelUnlockLwMutex(&map_lock, 1);
  } else if (!strcmp(p, "/proc/self/stat")) {
    /* field 28 is the start (top) of the main thread's stack */
    n = snprintf(out, FAKE_MAX,
                 "%d (fallingfred) R 1 %d %d 0 -1 4194560 0 0 0 0 0 0 0 0 20 0 8 0 100 100000000 5000 "
                 "4294967295 %u %u %u 0 0 0 0 0 0 0 0 0 17 0 0 0 0 0 0\n",
                 FAKE_PID, FAKE_PID, FAKE_PID, (unsigned)game_mods[MOD_UNITY].text_base,
                 (unsigned)(game_mods[MOD_UNITY].text_base + game_mods[MOD_UNITY].text_size),
                 (unsigned)main_stack_top);
  } else if (!strcmp(p, "/proc/stat")) {
    /* one CPU: the collector then marks on one thread, as it should here */
    n = snprintf(out, FAKE_MAX, "cpu  100 0 100 1000 0 0 0 0 0 0\ncpu0 100 0 100 1000 0 0 0 0 0 0\nintr 0\nctxt 0\n"
                            "btime 0\nprocesses 1\nprocs_running 1\nprocs_blocked 0\n");
  } else if (!strcmp(p, "/proc/cpuinfo")) {
    n = snprintf(out, FAKE_MAX, "Processor\t: ARMv7 Processor rev 0 (v7l)\nprocessor\t: 0\nBogoMIPS\t: 444.00\n\n"
                            "Features\t: swp half thumb fastmult vfp edsp neon vfpv3 tls\n"
                            "CPU implementer\t: 0x41\nCPU architecture: 7\nCPU variant\t: 0x0\nCPU part\t: 0xc09\n"
                            "CPU revision\t: 0\n\nHardware\t: PS Vita\nRevision\t: 0000\nSerial\t\t: 0000000000000000\n");
  } else if (!strcmp(p, "/sys/devices/system/cpu/present") || !strcmp(p, "/sys/devices/system/cpu/possible")) {
    n = snprintf(out, FAKE_MAX, "0\n");
  } else if (!strcmp(p, "/proc/self/cmdline")) {
    n = snprintf(out, FAKE_MAX, "%s", GAME_PACKAGE) + 1;
  } else if (!strcmp(p, "/proc/self/status")) {
    n = snprintf(out, FAKE_MAX, "Name:\tfallingfred\nState:\tR (running)\nPid:\t%d\nPPid:\t1\nThreads:\t8\n", FAKE_PID);
  } else if (!strcmp(p, "/proc/uptime")) {
    n = snprintf(out, FAKE_MAX, "%u.00 %u.00\n", (unsigned)(sceKernelGetProcessTimeWide() / 1000000),
                 (unsigned)(sceKernelGetProcessTimeWide() / 1000000));
  } else {
    free(out);
    return NULL;
  }
  *size = (uint32_t)n;
  return out;
}

static int fake_log_count;

int fake_open(const char *p) {
  if (!p)
    return -1;
  if (!strcmp(p, "/dev/zero"))
    return fake_new(FK_ZERO, NULL, 0);
  if (!strcmp(p, "/dev/null"))
    return fake_new(FK_NULL, NULL, 0);
  if (!strcmp(p, "/dev/urandom") || !strcmp(p, "/dev/random"))
    return fake_new(FK_RANDOM, NULL, 0);
  uint32_t size = 0;
  char *c = fake_content(p, &size);
  if (!c)
    return -1;
  if (fake_log_count++ < 30)
    so_log("[file] fake %s (%u bytes)", p, (unsigned)size);
  return fake_new(FK_MEM, c, size);
}

void *fake_fopen(const char *p) {
  uint32_t size = 0;
  char *c = fake_content(p, &size);
  if (!c)
    return NULL;
  /* a FILE in memory (freed by fclose) */
  FILE *f = fmemopen(NULL, size + 1, "w+");
  if (f) {
    fwrite(c, 1, size, f);
    rewind(f);
  }
  free(c);
  if (fake_log_count++ < 30)
    so_log("[file] fake (fopen) %s", p);
  return f;
}

static int read_shim(int fd, void *buf, uint32_t n) {
  int k = fake_fd_kind(fd);
  if (k == FK_MEM) {
    int i = fd - FAKE_FD_BASE;
    uint32_t left = fakes[i].pos < fakes[i].size ? fakes[i].size - fakes[i].pos : 0;
    if (n > left)
      n = left;
    memcpy(buf, fakes[i].data + fakes[i].pos, n);
    fakes[i].pos += n;
    return (int)n;
  }
  if (k == FK_ZERO) {
    memset(buf, 0, n);
    return (int)n;
  }
  if (k == FK_NULL)
    return 0;
  if (k == FK_RANDOM) {
    for (uint32_t i = 0; i < n; i++)
      ((uint8_t *)buf)[i] = (uint8_t)(rand() ^ (sceKernelGetProcessTimeLow() >> 3));
    return (int)n;
  }
  return read(fd, buf, n);
}

static int write_shim(int fd, const void *buf, uint32_t n) {
  if (fd == 1 || fd == 2) {
    char line[300];
    uint32_t m = n < sizeof(line) - 1 ? n : sizeof(line) - 1;
    memcpy(line, buf, m);
    while (m && (line[m - 1] == '\n' || line[m - 1] == '\r'))
      m--;
    line[m] = 0;
    so_log("[fd%d] %s", fd, line);
    return (int)n;
  }
  if (is_fake_fd(fd))
    return (int)n;
  return write(fd, buf, n);
}

static int close_shim(int fd) {
  int i = fd - FAKE_FD_BASE;
  if (is_fake_fd(fd)) {
    free(fakes[i].data);
    fakes[i].data = NULL;
    __sync_synchronize();
    fakes[i].kind = FK_NONE;
    return 0;
  }
  if (fd >= 0 && fd <= 2)
    return 0;
  return close(fd);
}

int close_fake(int fd) { return close_shim(fd); }

static int32_t lseek_shim(int fd, int32_t off, int whence) {
  if (fake_fd_kind(fd) == FK_MEM) {
    int i = fd - FAKE_FD_BASE;
    int32_t base = whence == 0 ? 0 : whence == 1 ? (int32_t)fakes[i].pos : (int32_t)fakes[i].size;
    int32_t np = base + off;
    if (np < 0)
      return -1;
    fakes[i].pos = (uint32_t)np;
    return np;
  }
  if (is_fake_fd(fd))
    return 0;
  return (int32_t)lseek(fd, off, whence);
}

static int pread_shim(int fd, void *buf, uint32_t n, int32_t off) {
  int32_t cur = lseek_shim(fd, 0, 1);
  lseek_shim(fd, off, 0);
  int r = read_shim(fd, buf, n);
  lseek_shim(fd, cur, 0);
  return r;
}

static int readlink_shim(const char *path, char *buf, uint32_t n) {
  const char *target = NULL;
  char pidexe[32];
  snprintf(pidexe, sizeof(pidexe), "/proc/%d/exe", FAKE_PID);
  if (!strcmp(path, "/proc/self/exe") || !strcmp(path, pidexe))
    target = "/system/bin/app_process";
  if (!target) {
    errno = L_EINVAL;
    return -1;
  }
  uint32_t l = strlen(target);
  if (l > n)
    l = n;
  memcpy(buf, target, l);
  return (int)l;
}

/* path-taking calls the loader did not wrap before */
static int unlink_shim(const char *p) {
  char b[256];
  return unlink(map_path(p, b, sizeof(b)));
}
static int rmdir_shim(const char *p) {
  char b[256];
  return rmdir(map_path(p, b, sizeof(b)));
}
static int chmod_shim(const char *p, int m) {
  (void)p; (void)m;
  return 0;
}
static int utime_shim(const char *p, const void *t) {
  (void)p; (void)t;
  return 0;
}
static int chdir_shim(const char *p) {
  (void)p;
  return 0;
}
static char *getcwd_shim(char *buf, uint32_t n) {
  if (!buf) {
    n = 256;
    buf = malloc(n);
  }
  if (buf)
    snprintf(buf, n, "%s", ANDROID_DATA);
  return buf;
}

/* ================================================================== */
/* environment                                                          */
/* ================================================================== */

#define MAX_ENV 64
static char *env_list[MAX_ENV + 1];
static char **environ_ptr = env_list;

static int env_find(const char *name) {
  size_t l = strlen(name);
  for (int i = 0; i < MAX_ENV && env_list[i]; i++)
    if (!strncmp(env_list[i], name, l) && env_list[i][l] == '=')
      return i;
  return -1;
}

static int setenv_shim(const char *name, const char *value, int overwrite) {
  if (!name || !*name || strchr(name, '='))
    return -1;
  so_log("[env] setenv %s=%s", name, value ? value : "");
  int i = env_find(name);
  if (i >= 0 && !overwrite)
    return 0;
  size_t l = strlen(name) + strlen(value ? value : "") + 2;
  char *e = malloc(l);
  if (!e)
    return -1;
  snprintf(e, l, "%s=%s", name, value ? value : "");
  if (i >= 0) {
    env_list[i] = e; /* the old string may still be in use by someone: kept */
    return 0;
  }
  for (i = 0; i < MAX_ENV; i++)
    if (!env_list[i]) {
      env_list[i] = e;
      return 0;
    }
  free(e);
  return -1;
}

static int unsetenv_shim(const char *name) {
  int i = env_find(name);
  if (i < 0)
    return 0;
  int last = i;
  while (last + 1 < MAX_ENV && env_list[last + 1])
    last++;
  env_list[i] = env_list[last];
  env_list[last] = NULL;
  return 0;
}

static int getenv_log_count;
static char *getenv_shim(const char *name) {
  int i = env_find(name);
  char *v = i >= 0 ? strchr(env_list[i], '=') + 1 : NULL;
  if (getenv_log_count++ < 60)
    so_log("[env] getenv %s -> %s", name, v ? v : "(none)");
  return v;
}

static int file_exists(const char *p) {
  SceIoStat st;
  return sceIoGetstat(p, &st) >= 0;
}

static void env_init(void) {
  /* Mono: no null-pointer faults (the Vita cannot turn them into exceptions),
   * no shared memory files */
  setenv_shim("MONO_DEBUG", "explicit-null-checks", 1);
  setenv_shim("MONO_DISABLE_SHM", "1", 1);
  setenv_shim("HOME", ANDROID_DATA, 1);
  setenv_shim("TMPDIR", ANDROID_DATA "/cache", 1);
  setenv_shim("EXTERNAL_STORAGE", "/sdcard", 1);
  setenv_shim("ANDROID_DATA", "/data", 1);
  setenv_shim("ANDROID_ROOT", "/system", 1);
  /* test switches: an empty file with this name turns it on */
  if (file_exists(DATA_PATH "/gc_off"))
    setenv_shim("GC_DONT_GC", "1", 1);
  if (file_exists(DATA_PATH "/gc_stats"))
    setenv_shim("GC_PRINT_STATS", "1", 1);
  if (file_exists(DATA_PATH "/mono_debug_log")) {
    setenv_shim("MONO_LOG_LEVEL", "debug", 1);
    setenv_shim("MONO_LOG_MASK", "all", 1);
  }
}

/* ================================================================== */
/* Android's ctype tables                                               */
/* ================================================================== */

static char ctype_tab[257];
static short tolower_tab[257], toupper_tab[257];
static const char *ctype_ptr = ctype_tab;
static const short *tolower_ptr = tolower_tab;
static const short *toupper_ptr = toupper_tab;
static int page_size_var = 4096;
static int h_errno_var;

static void ctype_init(void) {
  ctype_tab[0] = 0;
  tolower_tab[0] = toupper_tab[0] = -1;
  for (int c = 0; c < 256; c++) {
    char f = 0;
    if (c < 128) {
      if (isupper(c)) f |= 0x01;
      if (islower(c)) f |= 0x02;
      if (isdigit(c)) f |= 0x04;
      if (isspace(c)) f |= 0x08;
      if (ispunct(c)) f |= 0x10;
      if (iscntrl(c)) f |= 0x20;
      if (isxdigit(c) && !isdigit(c)) f |= 0x40;
      if (c == ' ') f |= (char)0x80;
    }
    ctype_tab[c + 1] = f;
    tolower_tab[c + 1] = (short)(c < 128 ? tolower(c) : c);
    toupper_tab[c + 1] = (short)(c < 128 ? toupper(c) : c);
  }
}

/* ================================================================== */
/* SHA1 (Android's libc has it; Unity uses it)                          */
/* ================================================================== */

typedef struct {
  uint32_t state[5];
  uint32_t count[2];
  uint8_t buffer[64];
} sha1_ctx;

#define ROL(v, b) (((v) << (b)) | ((v) >> (32 - (b))))

static void sha1_transform(uint32_t st[5], const uint8_t buf[64]) {
  uint32_t w[80];
  for (int i = 0; i < 16; i++)
    w[i] = (uint32_t)buf[i * 4] << 24 | (uint32_t)buf[i * 4 + 1] << 16 | (uint32_t)buf[i * 4 + 2] << 8 | buf[i * 4 + 3];
  for (int i = 16; i < 80; i++)
    w[i] = ROL(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
  uint32_t a = st[0], b = st[1], c = st[2], d = st[3], e = st[4];
  for (int i = 0; i < 80; i++) {
    uint32_t f, k;
    if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
    else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
    else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
    else { f = b ^ c ^ d; k = 0xCA62C1D6; }
    uint32_t t = ROL(a, 5) + f + e + k + w[i];
    e = d; d = c; c = ROL(b, 30); b = a; a = t;
  }
  st[0] += a; st[1] += b; st[2] += c; st[3] += d; st[4] += e;
}

static void sha1_init(sha1_ctx *c) {
  c->state[0] = 0x67452301; c->state[1] = 0xEFCDAB89; c->state[2] = 0x98BADCFE;
  c->state[3] = 0x10325476; c->state[4] = 0xC3D2E1F0;
  c->count[0] = c->count[1] = 0;
}

static void sha1_update(sha1_ctx *c, const uint8_t *data, uint32_t len) {
  uint32_t j = (c->count[0] >> 3) & 63;
  if ((c->count[0] += len << 3) < (len << 3))
    c->count[1]++;
  c->count[1] += len >> 29;
  uint32_t i = 0;
  if (j + len > 63) {
    memcpy(&c->buffer[j], data, (i = 64 - j));
    sha1_transform(c->state, c->buffer);
    for (; i + 63 < len; i += 64)
      sha1_transform(c->state, &data[i]);
    j = 0;
  }
  memcpy(&c->buffer[j], &data[i], len - i);
}

static void sha1_final(uint8_t digest[20], sha1_ctx *c) {
  uint8_t fc[8];
  for (int i = 0; i < 8; i++)
    fc[i] = (uint8_t)(c->count[(i >= 4 ? 0 : 1)] >> ((3 - (i & 3)) * 8));
  uint8_t p = 0x80;
  sha1_update(c, &p, 1);
  p = 0;
  while ((c->count[0] & 504) != 448)
    sha1_update(c, &p, 1);
  sha1_update(c, fc, 8);
  for (int i = 0; i < 20; i++)
    digest[i] = (uint8_t)(c->state[i >> 2] >> ((3 - (i & 3)) * 8));
}

/* ================================================================== */
/* threads: what pthread functions the loader did not have               */
/* ================================================================== */

static int getattr_np_shim(uint32_t tid, bionic_attr *a) {
  memset(a, 0, sizeof(*a));
  SceKernelThreadInfo ti;
  memset(&ti, 0, sizeof(ti));
  ti.size = sizeof(ti);
  if (sceKernelGetThreadInfo((SceUID)tid, &ti) < 0)
    return L_ESRCH;
  a->stack_base = ti.stack;
  a->stack_size = ti.stackSize;
  a->flags = thr_is_detached((SceUID)tid) ? 1 : 0;
  return 0;
}

static int attr_getstack_shim(const bionic_attr *a, void **base, uint32_t *size) {
  *base = a->stack_base;
  *size = a->stack_size;
  return 0;
}
static int attr_getstacksize_shim(const bionic_attr *a, uint32_t *size) {
  *size = a->stack_size;
  return 0;
}
static int attr_getdetachstate_shim(const bionic_attr *a, int *st) {
  *st = (a->flags & 1) ? 1 : 0;
  return 0;
}
static int attr_set_ignored(bionic_attr *a, int v) {
  (void)a; (void)v;
  return 0;
}
static int setschedparam_shim(uint32_t t, int pol, const int *param) {
  (void)t; (void)pol; (void)param;
  return 0;
}
static int getschedparam_shim(uint32_t t, int *pol, int *param) {
  (void)t;
  if (pol)
    *pol = 0;
  if (param)
    *param = 0;
  return 0;
}
static int sched_prio_shim(int pol) {
  (void)pol;
  return 0;
}
static int equal_shim(uint32_t a, uint32_t b) { return a == b; }

static void pthread_exit_shim(void *ret) {
  extern void tls_release_self(void);
  so_log("[thread] %d pthread_exit", (int)sceKernelGetThreadId());
  int detached = thr_is_detached(sceKernelGetThreadId());
  tls_release_self();
  thr_exit_self();
  if (detached)
    sceKernelExitDeleteThread((int)(intptr_t)ret);
  sceKernelExitThread((int)(intptr_t)ret);
  for (;;)
    sceKernelDelayThread(1000000);
}

typedef struct cleanup {
  struct cleanup *prev;
  void (*routine)(void *);
  void *arg;
} cleanup_t;

static void cleanup_push_shim(cleanup_t *c, void (*routine)(void *), void *arg) {
  c->prev = NULL;
  c->routine = routine;
  c->arg = arg;
}
static void cleanup_pop_shim(cleanup_t *c, int execute) {
  if (execute && c->routine)
    c->routine(c->arg);
}

/* C++ static guards (bionic's libstdc++ has them) */
static SceKernelLwMutexWork guard_lock;
static int cxa_guard_acquire_shim(volatile uint32_t *g) {
  if (*g & 1)
    return 0;
  sceKernelLockLwMutex(&guard_lock, 1, NULL);
  if (*g & 1) {
    sceKernelUnlockLwMutex(&guard_lock, 1);
    return 0;
  }
  return 1; /* keeps the lock until release */
}
static void cxa_guard_release_shim(volatile uint32_t *g) {
  *g = 1;
  sceKernelUnlockLwMutex(&guard_lock, 1);
}
static void cxa_pure_virtual_shim(void) { so_fatal("pure virtual function called"); }

/* ================================================================== */
/* time and sleeping (sleeps check for signals)                          */
/* ================================================================== */

static void sleep_us(uint64_t us) {
  while (us > 0) {
    sig_poll();
    uint32_t step = us > SIG_POLL_US ? SIG_POLL_US : (uint32_t)us;
    sceKernelDelayThread(step);
    us -= step;
  }
  sig_poll();
}

static int usleep_shim(uint32_t us) {
  sleep_us(us);
  return 0;
}
static unsigned sleep_shim(unsigned s) {
  sleep_us((uint64_t)s * 1000000);
  return 0;
}
static int32_t clock_shim(void) { return (int32_t)sceKernelGetProcessTimeWide(); }
static int clock_getres_shim(int clk, int32_t *ts) {
  (void)clk;
  if (ts) {
    ts[0] = 0;
    ts[1] = 1000;
  }
  return 0;
}

static int poll_shim(void *fds, uint32_t n, int timeout) {
  (void)fds; (void)n;
  if (timeout > 0)
    sleep_us((uint64_t)timeout * 1000);
  return 0;
}

/* ================================================================== */
/* stdio on Android's own stdout/stderr                                 */
/* ================================================================== */

extern int is_std_stream(const void *f);
extern void std_stream_write(const char *s, int n);

static int fputs_shim(const char *s, void *f) {
  if (is_std_stream(f)) {
    std_stream_write(s, (int)strlen(s));
    return 1;
  }
  return fputs(s, (FILE *)f);
}
static int putc_shim(int c, void *f) {
  if (is_std_stream(f)) {
    char ch = (char)c;
    std_stream_write(&ch, 1);
    return c;
  }
  return putc(c, (FILE *)f);
}
static int fclose_shim(void *f) {
  if (is_std_stream(f))
    return 0;
  return fclose((FILE *)f);
}
static int setvbuf_shim(void *f, char *b, int mode, uint32_t size) {
  if (is_std_stream(f))
    return 0;
  return setvbuf((FILE *)f, b, mode, size);
}
static int ferror_shim(void *f) { return is_std_stream(f) ? 0 : ferror((FILE *)f); }
static char *fgets_shim(char *s, int n, void *f) { return is_std_stream(f) ? NULL : fgets(s, n, (FILE *)f); }
static int vprintf_shim(const char *fmt, va_list ap) {
  char buf[512];
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  std_stream_write(buf, n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1);
  return n;
}
static void perror_shim(const char *s) { so_log("[perror] %s: errno %d", s ? s : "", errno); }
/* Android's fpos_t is 4 bytes; the SDK's may be bigger */
static int fgetpos_shim(void *f, int32_t *pos) {
  long p = ftell((FILE *)f);
  if (p < 0)
    return -1;
  *pos = (int32_t)p;
  return 0;
}
static int fsetpos_shim(void *f, const int32_t *pos) { return fseek((FILE *)f, *pos, SEEK_SET); }
static int android_log_vprint_shim(int prio, const char *tag, const char *fmt, va_list ap) {
  char buf[400];
  vsnprintf(buf, sizeof(buf), fmt, ap);
  so_log("[android %d] %s: %s", prio, tag ? tag : "?", buf);
  return 0;
}

/* ================================================================== */
/* system information and things a game console does not do              */
/* ================================================================== */

typedef struct {
  char sysname[65], nodename[65], release[65], version[65], machine[65], domainname[65];
} bionic_utsname;

static int uname_shim(bionic_utsname *u) {
  memset(u, 0, sizeof(*u));
  strcpy(u->sysname, "Linux");
  strcpy(u->nodename, "localhost");
  strcpy(u->release, "2.6.35");
  strcpy(u->version, "#1 SMP PREEMPT");
  strcpy(u->machine, "armv7l");
  return 0;
}

static int getrusage_shim(int who, void *ru) {
  (void)who;
  memset(ru, 0, 72);
  uint64_t us = sceKernelGetProcessTimeWide();
  ((int32_t *)ru)[0] = (int32_t)(us / 1000000);
  ((int32_t *)ru)[1] = (int32_t)(us % 1000000);
  return 0;
}

static int getpid_shim(void) { return FAKE_PID; }
static int getuid_shim(void) { return FAKE_UID; }
static int getresuid_shim(uint32_t *r, uint32_t *e, uint32_t *s) {
  if (r) *r = FAKE_UID;
  if (e) *e = FAKE_UID;
  if (s) *s = FAKE_UID;
  return 0;
}
static int gethostname_shim(char *n, uint32_t l) {
  snprintf(n, l, "localhost");
  return 0;
}
static char *setlocale_shim(int cat, const char *l) {
  (void)cat; (void)l;
  return "C";
}
static int *h_errno_shim(void) { return &h_errno_var; }
static const char *dlerror_shim(void) { return "symbol not found"; }
static const char *gai_strerror_shim(int e) {
  (void)e;
  return "no network";
}
static char *inet_ntoa_shim(uint32_t a) {
  (void)a;
  return "0.0.0.0";
}
static int fpclassifyf_shim(float f) {
  /* Android's FP_* values: NaN 1? -- bionic: FP_INFINITE 0x01, FP_NAN 0x02, FP_NORMAL 0x04,
   * FP_SUBNORMAL 0x08, FP_ZERO 0x10 */
  if (isnan(f)) return 0x02;
  if (isinf(f)) return 0x01;
  if (f == 0.0f) return 0x10;
  if (fabsf(f) < 1.17549435e-38f) return 0x08;
  return 0x04;
}

static int ret0_(void) { return 0; }
static int ret_m1_nosys(void) {
  errno = L_ENOSYS;
  return -1;
}
static void *ret_null_(void) { return NULL; }
static int ret_1024(void) { return 1024; }
static void exit_now(int code) {
  so_log("_exit(%d)", code);
  so_log_flush();
  sceKernelExitProcess(code);
}

/* the C++ exception helpers ARM's unwinder calls: from the SDK's libsupc++ */
extern int __cxa_begin_cleanup(void *);
extern void __cxa_call_unexpected(void *);
extern int __cxa_type_match(void *, const void *, int, void **);

static uintptr_t gnu_unwind_find_exidx(uintptr_t pc, int *count) { return so_find_exidx(pc, count); }

/* ================================================================== */
/* Unity's C# bindings: Unity hands Mono a C function for each of them.   */
/* A few are kept, so the loader can call them to see what the game sees. */
/* ================================================================== */

void *icall_accel, *icall_platform;
static int icall_count;

static void (*set_active_real)(void *, uint32_t);
static void set_active_shim(void *go, uint32_t on) {
  if (mods_set_active(go, on, set_active_real))
    return;
  set_active_real(go, on);
}

/* a few of Unity's own functions the game's (stripped) C# can't reach, kept
 * as Unity hands them to Mono (mods.c calls them directly) */
static struct {
  const char *name;
  const void *fn;
} kept_icalls[] = {
  { "UnityEngine.Rigidbody::get_isKinematic", NULL }, /* the C# getter is stripped from the game (parking) */
  { "UnityEngine.MonoBehaviour::set_useGUILayout", NULL },
};
const void *unity_fn(const char *name) {
  for (unsigned i = 0; i < sizeof(kept_icalls) / sizeof(kept_icalls[0]); i++)
    if (!strcmp(name, kept_icalls[i].name))
      return kept_icalls[i].fn;
  return NULL;
}

/* Application.Quit: a Vita game never closes itself (it closes from the PS
 * button). The game called it for Back on its main menu (EscapeButton, the
 * Android way) and when Android's licence check failed (ARMLicenseListener);
 * Back from level select closed the game to the LiveArea (1 Dec 2026) */
static void quit_ignored(void) {
  extern int mods_screen(void);
  so_log("[mods] the game asked to close (Application.Quit, screen %d): ignored", mods_screen());
}

static void add_internal_call_shim(const char *name, const void *fn) {
  static void (*real)(const char *, const void *);
  if (!real)
    real = (void *)so_symbol(&game_mods[MOD_MONO], "mono_add_internal_call");
  icall_count++;
  if (name && !strcmp(name, "UnityEngine.Input::get_acceleration"))
    icall_accel = (void *)fn;
  else if (name && !strcmp(name, "UnityEngine.Application::get_platform"))
    icall_platform = (void *)fn;
  if (name && !strcmp(name, "UnityEngine.GameObject::SetActiveRecursively")) {
    set_active_real = (void (*)(void *, uint32_t))fn;
    fn = (const void *)set_active_shim; /* a run's walls parked, not switched off (mods.c) */
  }
  if (name && !strcmp(name, "UnityEngine.Application::Quit"))
    fn = (const void *)quit_ignored;
  for (unsigned i = 0; name && i < sizeof(kept_icalls) / sizeof(kept_icalls[0]); i++)
    if (!strcmp(name, kept_icalls[i].name))
      kept_icalls[i].fn = fn;
  if (real)
    real(name, fn);
}

void posix_log_icalls(void) {
  char a[48], b[48];
  so_log("[unity] %d internal calls; Input.acceleration %s, Application.platform %s", icall_count,
         mod_where((uintptr_t)icall_accel, a, sizeof(a)), mod_where((uintptr_t)icall_platform, b, sizeof(b)));
}

/* ================================================================== */

void posix_init(void) {
  sceKernelCreateLwMutex(&sig_lock, "sig", SCE_KERNEL_MUTEX_ATTR_RECURSIVE, 0, NULL);
  sceKernelCreateLwMutex(&map_lock, "map", SCE_KERNEL_MUTEX_ATTR_RECURSIVE, 0, NULL);
  sceKernelCreateLwMutex(&guard_lock, "cxa_guard", SCE_KERNEL_MUTEX_ATTR_RECURSIVE, 0, NULL);
  ctype_init();
  env_init();
  pools_init();
}


extern int _newlib_heap_size_user;

/* how much of the pools is in use, for the log */
void posix_log_memory(void) {
  struct mallinfo mi = mallinfo();
  so_log("[mem] code %u KB (peak %u KB), mono heap %u KB (peak %u KB) of %u KB; C heap %u MB in use of %u MB",
         (unsigned)(exec_pool.used_pages * 4), (unsigned)(exec_pool.peak_pages * 4),
         (unsigned)(gc_pool.used_pages * 4), (unsigned)(gc_pool.peak_pages * 4), (unsigned)(gc_pool.pages * 4),
         (unsigned)(mi.uordblks >> 20), (unsigned)(_newlib_heap_size_user >> 20));
}


#define S(name, fn) { name, (uintptr_t)(fn) }

const so_default_dynlib posix_dynlib[] = {
  /* Unity's C# bindings (logged, then passed on to Mono) */
  S("mono_add_internal_call", add_internal_call_shim),

  /* data */
  S("_ctype_", &ctype_ptr),
  S("_tolower_tab_", &tolower_ptr),
  S("_toupper_tab_", &toupper_ptr),
  S("__page_size", &page_size_var),
  S("environ", &environ_ptr),

  /* signals */
  S("sigaction", sigaction_shim),
  S("bsd_signal", bsd_signal_shim),
  S("sigprocmask", sigprocmask_shim),
  S("pthread_sigmask", pthread_sigmask_shim),
  S("sigsuspend", sigsuspend_shim),
  S("pthread_kill", pthread_kill_shim),
  S("tkill", tkill_shim),
  S("kill", kill_shim),
  S("raise", raise_shim),
  S("sigsetjmp", setjmp),
  S("siglongjmp", longjmp),

  /* memory */
  S("mmap", mmap_shim),
  S("munmap", munmap_shim),
  S("mprotect", mprotect_shim),
  S("mremap", mremap_shim),
  S("madvise", madvise_shim),

  /* files */
  S("read", read_shim),
  S("write", write_shim),
  S("close", close_shim),
  S("lseek", lseek_shim),
  S("pread", pread_shim),
  S("readlink", readlink_shim),
  S("unlink", unlink_shim),
  S("rmdir", rmdir_shim),
  S("chmod", chmod_shim),
  S("utime", utime_shim),
  S("chdir", chdir_shim),
  S("getcwd", getcwd_shim),
  S("flock", ret0_),
  S("fsync", ret0_),
  S("mkstemp", ret_m1_nosys),
  S("dup2", ret0_),
  S("pipe", ret_m1_nosys),
  S("poll", poll_shim),
  S("epoll_create", ret_m1_nosys),
  S("epoll_ctl", ret_m1_nosys),
  S("epoll_wait", ret_m1_nosys),

  /* stdio */
  S("fputs", fputs_shim),
  S("putc", putc_shim),
  S("fclose", fclose_shim),
  S("setvbuf", setvbuf_shim),
  S("ferror", ferror_shim),
  S("fgets", fgets_shim),
  S("vprintf", vprintf_shim),
  S("perror", perror_shim),
  S("fgetpos", fgetpos_shim),
  S("fsetpos", fsetpos_shim),
  S("__android_log_vprint", android_log_vprint_shim),

  /* environment */
  S("getenv", getenv_shim),
  S("inflate", inflate), /* zlib, for Unity unzipping the APK's files */
  S("setenv", setenv_shim),
  S("unsetenv", unsetenv_shim),

  /* pthread extras */
  S("pthread_getattr_np", getattr_np_shim),
  S("pthread_attr_getstack", attr_getstack_shim),
  S("pthread_attr_getstacksize", attr_getstacksize_shim),
  S("pthread_attr_getdetachstate", attr_getdetachstate_shim),
  S("pthread_attr_setschedparam", attr_set_ignored),
  S("pthread_attr_setschedpolicy", attr_set_ignored),
  S("pthread_setschedparam", setschedparam_shim),
  S("pthread_getschedparam", getschedparam_shim),
  S("sched_get_priority_max", sched_prio_shim),
  S("sched_get_priority_min", sched_prio_shim),
  S("pthread_equal", equal_shim),
  S("pthread_exit", pthread_exit_shim),
  S("__pthread_cleanup_push", cleanup_push_shim),
  S("__pthread_cleanup_pop", cleanup_pop_shim),
  S("__cxa_guard_acquire", cxa_guard_acquire_shim),
  S("__cxa_guard_release", cxa_guard_release_shim),
  S("__cxa_pure_virtual", cxa_pure_virtual_shim),
  S("__aeabi_atexit", ret0_),
  S("atexit", ret0_),
  S("__cxa_begin_cleanup", __cxa_begin_cleanup),
  S("__cxa_call_unexpected", __cxa_call_unexpected),
  S("__cxa_type_match", __cxa_type_match),
  S("__gnu_Unwind_Find_exidx", gnu_unwind_find_exidx),

  /* time */
  S("usleep", usleep_shim),
  S("sleep", sleep_shim),
  S("clock", clock_shim),
  S("clock_getres", clock_getres_shim),
  S("setitimer", ret0_),
  S("getrusage", getrusage_shim),

  /* system */
  S("uname", uname_shim),
  S("getpid", getpid_shim),
  S("getuid", getuid_shim),
  S("geteuid", getuid_shim),
  S("getgid", getuid_shim),
  S("getegid", getuid_shim),
  S("getresuid", getresuid_shim),
  S("setresuid", ret0_),
  S("getpriority", ret0_),
  S("prctl", ret0_),
  S("gethostname", gethostname_shim),
  S("getdtablesize", ret_1024),
  S("setlocale", setlocale_shim),
  S("_exit", exit_now),
  S("__fpclassifyf", fpclassifyf_shim),
  S("SHA1Init", sha1_init),
  S("SHA1Update", sha1_update),
  S("SHA1Final", sha1_final),
  S("dlerror", dlerror_shim),

  /* no processes */
  S("fork", ret_m1_nosys),
  S("execv", ret_m1_nosys),
  S("execve", ret_m1_nosys),
  S("waitpid", ret_m1_nosys),
  S("system", ret_m1_nosys),
  S("popen", ret_null_),
  S("pclose", ret_m1_nosys),

  /* no users */
  S("getpwuid", ret_null_),
  S("getpwnam", ret_null_),
  S("getgrgid", ret_null_),
  S("getgrnam", ret_null_),

  /* no network */
  S("gethostbyname", ret_null_),
  S("gethostbyaddr", ret_null_),
  S("__get_h_errno", h_errno_shim),
  S("gai_strerror", gai_strerror_shim),
  S("inet_addr", ret_m1_nosys),
  S("inet_aton", ret0_),
  S("inet_ntoa", inet_ntoa_shim),
  S("inet_pton", ret0_),
  S("inet_ntop", ret_null_),
  S("getsockname", ret_m1_nosys),
  S("getpeername", ret_m1_nosys),
  S("recv", ret_m1_nosys),
  S("send", ret_m1_nosys),
  S("recvmsg", ret_m1_nosys),
  S("sendmsg", ret_m1_nosys),
};

const int posix_dynlib_count = sizeof(posix_dynlib) / sizeof(posix_dynlib[0]);
