#ifndef POSIX_H
#define POSIX_H

#include <stddef.h>
#include <stdint.h>
#include <psp2/types.h>

/* Android's pthread_attr_t (24 bytes), filled in by our pthread shims */
typedef struct {
  uint32_t flags; /* 1 = detached */
  void *stack_base;
  uint32_t stack_size;
  uint32_t guard_size;
  int32_t sched_policy;
  int32_t sched_priority;
} bionic_attr;

void posix_init(void);

/* ---- signals (posix.c) ----
 * The Vita has no signals.  Mono's garbage collector stops the other threads
 * by sending them a signal, and their handler waits until it is told to go
 * on.  Here a "signal" is a flag: every blocking call (waits, sleeps, locks)
 * checks for one and runs the handler right there, in the right thread. */
void sig_poll(void);
/* how long a blocking call may wait before checking again (us) */
#define SIG_POLL_US 2000

/* thread bookkeeping */
void thr_register(SceUID tid, int detached);
void thr_set_detached(SceUID tid);
int thr_is_detached(SceUID tid);
void thr_exit_self(void);
void thr_set_main(void); /* the game thread: its stack is the "main" stack */

/* ---- files (posix.c) ---- */
/* Android path -> Vita path.  Returns out. */
const char *map_path(const char *in, char *out, size_t n);
/* /proc, /dev, /sys files the game reads: a fake file descriptor, or -1 */
int fake_open(const char *android_path);
/* the same as a FILE* (through a temporary file), or NULL */
void *fake_fopen(const char *android_path);
int is_fake_fd(int fd);
int close_fake(int fd);

#endif
