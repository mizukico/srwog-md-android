#ifndef PS4_HOSTTEST_WIN_PTHREAD_STUB_H
#define PS4_HOSTTEST_WIN_PTHREAD_STUB_H
// Windows-only host-test compatibility shim: the present-pace test exercises only the pure
// pacer functions of ps4_present_queue.c and never calls the queue mutex/cond functions.
#include <time.h>

typedef struct { int unused; } pthread_mutex_t;
typedef struct { int unused; } pthread_cond_t;
#define PTHREAD_MUTEX_INITIALIZER { 0 }
#define PTHREAD_COND_INITIALIZER { 0 }

static inline int pthread_mutex_init(pthread_mutex_t *m, const void *attr) { (void)m; (void)attr; return 0; }
static inline int pthread_mutex_lock(pthread_mutex_t *m) { (void)m; return 0; }
static inline int pthread_mutex_unlock(pthread_mutex_t *m) { (void)m; return 0; }
static inline int pthread_mutex_destroy(pthread_mutex_t *m) { (void)m; return 0; }
static inline int pthread_cond_init(pthread_cond_t *c, const void *attr) { (void)c; (void)attr; return 0; }
static inline int pthread_cond_broadcast(pthread_cond_t *c) { (void)c; return 0; }
static inline int pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m) { (void)c; (void)m; return 0; }
static inline int pthread_cond_timedwait_relative_np(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *ts) {
    (void)c; (void)m; (void)ts; return 0;
}
static inline int pthread_cond_destroy(pthread_cond_t *c) { (void)c; return 0; }
#endif
