// cairo_quickjs_stubs.c - POSIX/libc compatibility stubs for Cairo & QuickJS in PureOS Kernel
#include <stddef.h>
#include <stdint.h>
#include <time.h>
#include <math.h>

struct lconv {
    char *decimal_point;
    char *thousands_sep;
    char *grouping;
    char *int_curr_symbol;
    char *currency_symbol;
    char *mon_decimal_point;
    char *mon_thousands_sep;
    char *mon_grouping;
    char *positive_sign;
    char *negative_sign;
    char int_frac_digits;
    char frac_digits;
    char p_cs_precedes;
    char p_sep_by_space;
    char n_cs_precedes;
    char n_sep_by_space;
    char p_sign_posn;
    char n_sign_posn;
};

struct timeval {
    long tv_sec;
    long tv_usec;
};

struct timespec {
    time_t tv_sec;
    long   tv_nsec;
};


extern uint32_t k_rand(void);
extern uint64_t get_timer_ms_hires(void);
extern void print_serial(const char *);
extern void *memset(void *s, int c, size_t n);
extern double log(double x);

// Assert fail stub
void __assert_fail(const char *expr, const char *file, int line, const char *func) {
    (void)expr; (void)file; (void)line; (void)func;
}

// Locale stub
static struct lconv s_lconv = {
    .decimal_point = ".",
    .thousands_sep = "",
    .grouping = "",
    .int_curr_symbol = "",
    .currency_symbol = "",
    .mon_decimal_point = "",
    .mon_thousands_sep = "",
    .mon_grouping = "",
    .positive_sign = "",
    .negative_sign = "",
    .int_frac_digits = 127,
    .frac_digits = 127,
    .p_cs_precedes = 127,
    .p_sep_by_space = 127,
    .n_cs_precedes = 127,
    .n_sep_by_space = 127,
    .p_sign_posn = 127,
    .n_sign_posn = 127
};

struct lconv *localeconv(void) {
    return &s_lconv;
}

// Random
int rand(void) {
    return (int)(k_rand() & 0x7FFFFFFF);
}

// Memory
size_t malloc_usable_size(void *ptr) {
    (void)ptr;
    return 0;
}

// Math functions
double modf(double x, double *iptr) {
    long long i = (long long)x;
    if (iptr) *iptr = (double)i;
    return x - (double)i;
}

long int lrint(double x) {
    return (long int)(x >= 0.0 ? (x + 0.5) : (x - 0.5));
}

double atanh(double x) {
    if (x <= -1.0 || x >= 1.0) return 0.0;
    return 0.5 * log((1.0 + x) / (1.0 - x));
}

// Pthreads stubs
int pthread_mutex_init(void *m, const void *a) { (void)m; (void)a; return 0; }
int pthread_mutex_destroy(void *m) { (void)m; return 0; }
int pthread_mutex_lock(void *m) { (void)m; return 0; }
int pthread_mutex_unlock(void *m) { (void)m; return 0; }
int pthread_mutexattr_init(void *a) { (void)a; return 0; }
int pthread_mutexattr_destroy(void *a) { (void)a; return 0; }
int pthread_mutexattr_settype(void *a, int t) { (void)a; (void)t; return 0; }
int pthread_cond_init(void *c, const void *a) { (void)c; (void)a; return 0; }
int pthread_cond_destroy(void *c) { (void)c; return 0; }
int pthread_cond_wait(void *c, void *m) { (void)c; (void)m; return 0; }
int pthread_cond_timedwait(void *c, void *m, const void *t) { (void)c; (void)m; (void)t; return 0; }
int pthread_cond_signal(void *c) { (void)c; return 0; }

// Time
struct tm *localtime_r(const time_t *timer, struct tm *buf) {
    if (!buf) return NULL;
    memset(buf, 0, sizeof(*buf));
    if (timer) {
        long t = (long)*timer;
        buf->tm_sec = t % 60;
        buf->tm_min = (t / 60) % 60;
        buf->tm_hour = (t / 3600) % 24;
        buf->tm_mday = 1;
        buf->tm_year = 126;
    }
    return buf;
}

int gettimeofday(struct timeval *tv, void *tz) {
    (void)tz;
    if (tv) {
        uint64_t ms = get_timer_ms_hires();
        tv->tv_sec = ms / 1000;
        tv->tv_usec = (ms % 1000) * 1000;
    }
    return 0;
}

int clock_gettime(int clk_id, struct timespec *tp) {
    (void)clk_id;
    if (tp) {
        uint64_t ms = get_timer_ms_hires();
        tp->tv_sec = ms / 1000;
        tp->tv_nsec = (ms % 1000) * 1000000;
    }
    return 0;
}
