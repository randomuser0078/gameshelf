/* overlay.c built alone (-DOVL_TEST): the runtime pieces it uses */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
typedef struct { pthread_mutex_t l; } PMutex;
static inline void pm_init(PMutex* m){ pthread_mutex_init(&m->l, NULL); }
static inline void pm_lock(PMutex* m){ pthread_mutex_lock(&m->l); }
static inline void pm_unlock(PMutex* m){ pthread_mutex_unlock(&m->l); }
extern uint64_t test_now;
static inline uint64_t plat_ns(void){ return test_now; }
static inline void plat_sleep_ns(long long ns){ struct timespec t = {0, ns}; nanosleep(&t, NULL); }
#define LOG(...) fprintf(stderr, __VA_ARGS__)
extern volatile int g_quit;
#define g_frames g_frames_stub
static int g_frames_stub;
typedef void (*PThreadFn)(void* arg);
static inline int plat_thread(PThreadFn fn, void* arg, size_t stack){ (void)stack; pthread_t t; return pthread_create(&t, NULL, (void*(*)(void*))fn, arg); }
