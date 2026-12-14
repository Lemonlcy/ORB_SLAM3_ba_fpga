#define _GNU_SOURCE
/* Diagnostic LD_PRELOAD poll observer. Never changes poll arguments/results.
 * Two optional driver snapshots bracket poll; their overhead is reported apart.
 * CLOCK_THREAD_CPUTIME_ID measures running CPU, not runnable queue delay.
 */
#include <dlfcn.h>
#include <errno.h>
#include <inttypes.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include "../../Thirdparty/g2o/g2o/core/ba_v2/ioctl.h"
#define MAX_ROWS 200000
struct row {
  uint64_t t0, t1, c0, c1, query_ns;
  struct ba_v2_irq_sample before, after;
  int rc, error, timeout, before_rc, after_rc;
};
static struct row rows[MAX_ROWS];
static unsigned used, dropped;
static int enabled;
static int (*real_poll)(struct pollfd *, nfds_t, int);
static uint64_t now(clockid_t clock) {
  struct timespec t;
  if (clock_gettime(clock, &t)) return 0;
  return (uint64_t)t.tv_sec * 1000000000ULL + t.tv_nsec;
}
__attribute__((constructor)) static void init(void) {
  const char *v = getenv("BA_V2_WAIT_PROFILE");
  real_poll = dlsym(RTLD_NEXT, "poll");
  enabled = v && !strcmp(v, "1");
}
int poll(struct pollfd *fds, nfds_t n, int timeout) {
  struct row r = {0};
  uint64_t q0, q1, q2;
  int saved_errno;
  if (!real_poll) { errno = ENOSYS; return -1; }
  if (!enabled || n != 1 || !fds || fds[0].fd < 0)
    return real_poll(fds, n, timeout);
  q0 = now(CLOCK_MONOTONIC);
  r.before_rc = ioctl(fds[0].fd, BA_V2_IRQ_SAMPLE, &r.before);
  q1 = now(CLOCK_MONOTONIC);
  r.c0 = now(CLOCK_THREAD_CPUTIME_ID);
  r.t0 = now(CLOCK_MONOTONIC);
  r.rc = real_poll(fds, n, timeout);
  saved_errno = errno;
  r.t1 = now(CLOCK_MONOTONIC);
  r.c1 = now(CLOCK_THREAD_CPUTIME_ID);
  r.after_rc = ioctl(fds[0].fd, BA_V2_IRQ_SAMPLE, &r.after);
  q2 = now(CLOCK_MONOTONIC);
  r.query_ns = (q1 - q0) + (q2 - r.t1);
  r.error = r.rc < 0 ? saved_errno : 0;
  r.timeout = timeout;
  if (used < MAX_ROWS) rows[used++] = r; else ++dropped;
  errno = saved_errno;
  return r.rc;
}
__attribute__((destructor)) static void finish(void) {
  const char *path = getenv("BA_V2_WAIT_PROFILE_CSV");
  FILE *f;
  unsigned i;
  if (!enabled) return;
  if (!path || !(f = fopen(path, "wx"))) {
    fprintf(stderr, "[ba-v2-wait] CSV_CREATE_FAILED rows=%u dropped=%u\n", used, dropped);
    return;
  }
  fprintf(f,"t0_ns,t1_ns,c0_ns,c1_ns,query_ns,rc,error,timeout_ms,before_rc,after_rc,before_seq,after_seq,irq_entry_ns,wake_begin_ns,wake_end_ns,sample_ns,before_status,before_phase,after_status,after_phase\n");
  for (i = 0; i < used; ++i) {
    const struct row *r = &rows[i];
    fprintf(f,"%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%d,%d,%d,%d,%d,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%u,%u,%u,%u\n",
      r->t0,r->t1,r->c0,r->c1,r->query_ns,r->rc,r->error,r->timeout,
      r->before_rc,r->after_rc,(uint64_t)r->before.sequence,(uint64_t)r->after.sequence,
      (uint64_t)r->after.irq_entry_ns,(uint64_t)r->after.wake_begin_ns,
      (uint64_t)r->after.wake_end_ns,(uint64_t)r->after.sampled_ns,
      r->before.status,r->before.phase,r->after.status,r->after.phase);
  }
  if (fclose(f)) fprintf(stderr,"[ba-v2-wait] CSV_CLOSE_FAILED\n");
  fprintf(stderr,"[ba-v2-wait] rows=%u dropped=%u\n",used,dropped);
}
