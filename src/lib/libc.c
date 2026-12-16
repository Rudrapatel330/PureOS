#include "../kernel/string.h"
#include "../kernel/syscall.h"
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/socket.h>

// User-space strlen implementation since we can't use kernel's directly without
// more headers
size_t strlen(const char *str) {
  size_t len = 0;
  while (str[len])
    len++;
  return len;
}

static inline uint64_t _syscall(uint64_t num, uint64_t a1, uint64_t a2,
                                uint64_t a3, uint64_t a4, uint64_t a5) {
  uint64_t ret;
  __asm__ volatile("mov %1, %%rax\n"
                   "mov %2, %%rbx\n"
                   "mov %3, %%rcx\n"
                   "mov %4, %%rdx\n"
                   "mov %5, %%rsi\n"
                   "mov %6, %%rdi\n"
                   "int $0x80\n"
                   "mov %%rax, %0"
                   : "=r"(ret)
                   : "r"(num), "r"(a1), "r"(a2), "r"(a3), "r"(a4), "r"(a5)
                   : "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "memory");
  return ret;
}

static inline uint64_t _syscall6(uint64_t num, uint64_t a1, uint64_t a2,
                                 uint64_t a3, uint64_t a4, uint64_t a5,
                                 uint64_t a6) {
  uint64_t ret;
  __asm__ volatile("mov %1, %%rax\n"
                   "mov %2, %%rbx\n"
                   "mov %3, %%rcx\n"
                   "mov %4, %%rdx\n"
                   "mov %5, %%rsi\n"
                   "mov %6, %%rdi\n"
                   "mov %7, %%r8\n"
                   "int $0x80\n"
                   "mov %%rax, %0"
                   : "=r"(ret)
                   : "r"(num), "r"(a1), "r"(a2), "r"(a3), "r"(a4), "r"(a5), "r"(a6)
                   : "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "r8", "memory");
  return ret;
}

int open(const char *pathname, int flags) {
  return (int)_syscall(SYS_OPEN, (uint64_t)pathname, (uint64_t)flags, 0, 0, 0);
}

int close(int fd) { return (int)_syscall(SYS_CLOSE, (uint64_t)fd, 0, 0, 0, 0); }

ssize_t read(int fd, void *buf, size_t count) {
  return (ssize_t)_syscall(SYS_READ, (uint64_t)fd, (uint64_t)buf,
                           (uint64_t)count, 0, 0);
}

ssize_t write(int fd, const void *buf, size_t count) {
  return (ssize_t)_syscall(SYS_WRITE, (uint64_t)fd, (uint64_t)buf,
                           (uint64_t)count, 0, 0);
}

#include <sys/mman.h>

void *mmap(void *addr, size_t length, int prot, int flags, int fd, int64_t offset) {
  (void)flags;
  if (fd >= 0) {
    return (void *)_syscall6(SYS_MMAP_FILE, (uint64_t)addr, (uint64_t)length, (uint64_t)fd, (uint64_t)offset, 0, 0);
  }
  return (void *)_syscall(SYS_MMAP, (uint64_t)addr, (uint64_t)length, (uint64_t)prot, 0, 0);
}

int munmap(void *addr, size_t length) {
  return (int)_syscall(SYS_MUNMAP, (uint64_t)addr, (uint64_t)length, 0, 0, 0);
}

int mprotect(void *addr, size_t len, int prot) {
  return (int)_syscall(SYS_MPROTECT, (uint64_t)addr, (uint64_t)len, (uint64_t)prot, 0, 0);
}

int madvise(void *addr, size_t length, int advice) {
  return (int)_syscall(SYS_MADVISE, (uint64_t)addr, (uint64_t)length, (uint64_t)advice, 0, 0);
}

void *malloc(size_t size) {
  return mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
}

void free(void *ptr) {
  (void)ptr;
}

static void _print_num(int n) {
  if (n < 0) {
    write(1, "-", 1);
    n = -n;
  }
  if (n == 0) {
    write(1, "0", 1);
    return;
  }
  char buf[16];
  int i = 0;
  while (n > 0) {
    buf[i++] = '0' + (n % 10);
    n /= 10;
  }
  for (int j = i - 1; j >= 0; j--) {
    write(1, &buf[j], 1);
  }
}

int printf(const char *format, ...) {
  va_list args;
  va_start(args, format);
  for (size_t i = 0; format[i] != '\0'; i++) {
    if (format[i] == '%' && format[i + 1] != '\0') {
      i++;
      if (format[i] == 's') {
        const char *s = va_arg(args, const char *);
        if (!s) s = "(null)";
        write(1, s, strlen(s));
      } else if (format[i] == 'd' || format[i] == 'i') {
        int val = va_arg(args, int);
        _print_num(val);
      } else if (format[i] == '%') {
        write(1, "%", 1);
      } else {
        write(1, &format[i - 1], 2);
      }
    } else {
      write(1, &format[i], 1);
    }
  }
  va_end(args);
  return 0;
}
dirent_t *readdir(int fd, int index) {
  // We use malloc to allocate a dirent. The user should free it.
  // This matches the kernel's vfs_readdir behavior for now.
  dirent_t *d = (dirent_t *)malloc(sizeof(dirent_t));
  if (_syscall(SYS_LISTDIR, (uint64_t)fd, (uint64_t)index, (uint64_t)d, 0, 0) ==
      0) {
    return d;
  }
  free(d);
  return NULL;
}

int strcmp(const char *a, const char *b) {
  while (*a && *a == *b) { a++; b++; }
  return (unsigned char)*a - (unsigned char)*b;
}

char *strrchr(const char *s, int c) {
  const char *last = NULL;
  while (*s) { if (*s == c) last = s; s++; }
  return (char *)last;
}

void exit(int status) {
  _syscall(SYS_EXIT, (uint64_t)status, 0, 0, 0, 0);
  while (1)
    ;
}

// === BSD Sockets ===

int socket(int domain, int type, int protocol) {
  return (int)_syscall(SYS_SOCKET, (uint64_t)domain, (uint64_t)type, (uint64_t)protocol, 0, 0);
}

int bind(int sockfd, const struct sockaddr *addr, socklen_t addrlen) {
  return (int)_syscall(SYS_BIND, (uint64_t)sockfd, (uint64_t)addr, (uint64_t)addrlen, 0, 0);
}

int connect(int sockfd, const struct sockaddr *addr, socklen_t addrlen) {
  return (int)_syscall(SYS_CONNECT, (uint64_t)sockfd, (uint64_t)addr, (uint64_t)addrlen, 0, 0);
}

int listen(int sockfd, int backlog) {
  return (int)_syscall(SYS_LISTEN, (uint64_t)sockfd, (uint64_t)backlog, 0, 0, 0);
}

int accept(int sockfd, struct sockaddr *addr, socklen_t *addrlen) {
  return (int)_syscall(SYS_ACCEPT, (uint64_t)sockfd, (uint64_t)addr, (uint64_t)addrlen, 0, 0);
}

int64_t send(int sockfd, const void *buf, size_t len, int flags) {
  return (int64_t)_syscall(SYS_SEND, (uint64_t)sockfd, (uint64_t)buf, (uint64_t)len, (uint64_t)flags, 0);
}

int64_t recv(int sockfd, void *buf, size_t len, int flags) {
  return (int64_t)_syscall(SYS_RECV, (uint64_t)sockfd, (uint64_t)buf, (uint64_t)len, (uint64_t)flags, 0);
}

int64_t sendto(int sockfd, const void *buf, size_t len, int flags,
               const struct sockaddr *dest_addr, socklen_t addrlen) {
  return (int64_t)_syscall6(SYS_SENDTO, (uint64_t)sockfd, (uint64_t)buf, (uint64_t)len,
                            (uint64_t)flags, (uint64_t)dest_addr, (uint64_t)addrlen);
}

int64_t recvfrom(int sockfd, void *buf, size_t len, int flags,
                 struct sockaddr *src_addr, socklen_t *addrlen) {
  return (int64_t)_syscall6(SYS_RECVFROM, (uint64_t)sockfd, (uint64_t)buf, (uint64_t)len,
                            (uint64_t)flags, (uint64_t)src_addr, (uint64_t)addrlen);
}

int shutdown(int sockfd, int how) {
  return (int)_syscall(SYS_SHUTDOWN, (uint64_t)sockfd, (uint64_t)how, 0, 0, 0);
}

int setsockopt(int sockfd, int level, int optname, const void *optval, socklen_t optlen) {
  return (int)_syscall(SYS_SETSOCKOPT, (uint64_t)sockfd, (uint64_t)level, (uint64_t)optname, (uint64_t)optval, (uint64_t)optlen);
}

int getsockopt(int sockfd, int level, int optname, void *optval, socklen_t *optlen) {
  return (int)_syscall(SYS_GETSOCKOPT, (uint64_t)sockfd, (uint64_t)level, (uint64_t)optname, (uint64_t)optval, (uint64_t)optlen);
}

int getsockname(int sockfd, struct sockaddr *addr, socklen_t *addrlen) {
  return (int)_syscall(SYS_GETSOCKNAME, (uint64_t)sockfd, (uint64_t)addr, (uint64_t)addrlen, 0, 0);
}

int getpeername(int sockfd, struct sockaddr *addr, socklen_t *addrlen) {
  return (int)_syscall(SYS_GETPEERNAME, (uint64_t)sockfd, (uint64_t)addr, (uint64_t)addrlen, 0, 0);
}

uint32_t dns_resolve(const char *hostname) {
  return (uint32_t)_syscall(SYS_DNS_RESOLVE, (uint64_t)hostname, 0, 0, 0, 0);
}

// === POSIX Threading (pthreads) Implementation ===
#include <pthread.h>

#define MAX_PTHREADS 64
#define DEFAULT_STACK_SIZE (128 * 1024)

typedef struct {
  pthread_t tid;
  void *stack_addr;
  size_t stack_size;
  void *(*start_routine)(void *);
  void *arg;
  void *retval;
  volatile int finished;
  volatile int detached;
  volatile int child_tid;
} pure_thread_info_t;

static pure_thread_info_t thread_table[MAX_PTHREADS];
static volatile int thread_table_lock = 0;

static void _thread_lock(void) {
  int exp = 0;
  while (!__atomic_compare_exchange_n(&thread_table_lock, &exp, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
    exp = 0;
    sched_yield();
  }
}

static void _thread_unlock(void) {
  __atomic_store_n(&thread_table_lock, 0, __ATOMIC_RELEASE);
}

static int _pthread_trampoline(void *arg) {
  pure_thread_info_t *info = (pure_thread_info_t *)arg;
  if (!info || !info->start_routine) {
    return -1;
  }
  void *res = info->start_routine(info->arg);
  info->retval = res;
  __atomic_store_n(&info->finished, 1, __ATOMIC_RELEASE);
  return 0;
}

int sched_yield(void) {
  return (int)_syscall(SYS_YIELD, 0, 0, 0, 0, 0);
}

int usleep(unsigned long usec) {
  uint64_t ms = (usec + 999) / 1000;
  if (ms == 0) ms = 1;
  return (int)_syscall(SYS_SLEEP, ms, 0, 0, 0, 0);
}

unsigned int sleep(unsigned int seconds) {
  _syscall(SYS_SLEEP, (uint64_t)seconds * 1000, 0, 0, 0, 0);
  return 0;
}

int pthread_create(pthread_t *thread, const pthread_attr_t *attr, void *(*start_routine)(void *), void *arg) {
  if (!start_routine) return 22; // EINVAL

  _thread_lock();
  int slot = -1;
  for (int i = 0; i < MAX_PTHREADS; i++) {
    if (thread_table[i].tid == 0) {
      slot = i;
      thread_table[i].tid = 1; // Mark reserved
      break;
    }
  }
  _thread_unlock();

  if (slot < 0) {
    return 11; // EAGAIN
  }

  pure_thread_info_t *info = &thread_table[slot];
  info->stack_size = (attr && attr->stacksize > 0) ? attr->stacksize : DEFAULT_STACK_SIZE;
  info->stack_size = (info->stack_size + 4095) & ~4095ULL;

  info->stack_addr = malloc(info->stack_size);
  if (!info->stack_addr) {
    _thread_lock();
    info->tid = 0;
    _thread_unlock();
    return 12; // ENOMEM
  }

  info->start_routine = start_routine;
  info->arg = arg;
  info->retval = NULL;
  info->finished = 0;
  info->detached = (attr && attr->detachstate == PTHREAD_CREATE_DETACHED) ? 1 : 0;
  info->child_tid = 1;

  void *stack_top = (void *)((uintptr_t)info->stack_addr + info->stack_size);
  int flags = CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD | CLONE_CHILD_CLEARTID;

  int tid = clone(_pthread_trampoline, stack_top, flags, info, NULL, NULL, (int *)&info->child_tid);
  if (tid <= 0) {
    _thread_lock();
    free(info->stack_addr);
    info->stack_addr = NULL;
    info->tid = 0;
    _thread_unlock();
    return 11; // EAGAIN
  }

  _thread_lock();
  info->tid = (pthread_t)tid;
  _thread_unlock();

  if (thread) {
    *thread = (pthread_t)tid;
  }
  return 0;
}

int pthread_join(pthread_t thread, void **retval) {
  pure_thread_info_t *info = NULL;
  _thread_lock();
  for (int i = 0; i < MAX_PTHREADS; i++) {
    if (thread_table[i].tid == thread) {
      info = &thread_table[i];
      break;
    }
  }
  _thread_unlock();

  if (!info) return 3; // ESRCH
  if (info->detached) return 22; // EINVAL

  while (!__atomic_load_n(&info->finished, __ATOMIC_ACQUIRE)) {
    sched_yield();
  }

  if (retval) {
    *retval = info->retval;
  }

  _thread_lock();
  if (info->stack_addr) {
    free(info->stack_addr);
    info->stack_addr = NULL;
  }
  info->tid = 0;
  _thread_unlock();

  return 0;
}

int pthread_detach(pthread_t thread) {
  _thread_lock();
  for (int i = 0; i < MAX_PTHREADS; i++) {
    if (thread_table[i].tid == thread) {
      thread_table[i].detached = 1;
      _thread_unlock();
      return 0;
    }
  }
  _thread_unlock();
  return 3; // ESRCH
}

pthread_t pthread_self(void) {
  return (pthread_t)_syscall(SYS_GETPID, 0, 0, 0, 0, 0);
}

int pthread_equal(pthread_t t1, pthread_t t2) {
  return t1 == t2;
}

void pthread_exit(void *retval) {
  pthread_t self = pthread_self();
  _thread_lock();
  for (int i = 0; i < MAX_PTHREADS; i++) {
    if (thread_table[i].tid == self) {
      thread_table[i].retval = retval;
      __atomic_store_n(&thread_table[i].finished, 1, __ATOMIC_RELEASE);
      break;
    }
  }
  _thread_unlock();
  _syscall(SYS_EXIT, 0, 0, 0, 0, 0);
  while (1);
}

int pthread_mutex_init(pthread_mutex_t *mutex, const pthread_mutexattr_t *attr) {
  if (!mutex) return 22;
  mutex->lock = 0;
  mutex->owner = 0;
  mutex->recursive_count = 0;
  mutex->type = attr ? attr->type : PTHREAD_MUTEX_NORMAL;
  return 0;
}

int pthread_mutex_destroy(pthread_mutex_t *mutex) {
  if (!mutex) return 22;
  return 0;
}

int pthread_mutex_trylock(pthread_mutex_t *mutex) {
  if (!mutex) return 22;
  int self = (int)pthread_self();
  if (mutex->type == PTHREAD_MUTEX_RECURSIVE && mutex->owner == self) {
    mutex->recursive_count++;
    return 0;
  }
  int expected = 0;
  if (__atomic_compare_exchange_n(&mutex->lock, &expected, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
    mutex->owner = self;
    mutex->recursive_count = 1;
    return 0;
  }
  return 16; // EBUSY
}

int pthread_mutex_lock(pthread_mutex_t *mutex) {
  if (!mutex) return 22;
  int self = (int)pthread_self();
  if (mutex->type == PTHREAD_MUTEX_RECURSIVE && mutex->owner == self) {
    mutex->recursive_count++;
    return 0;
  }
  while (1) {
    int expected = 0;
    if (__atomic_compare_exchange_n(&mutex->lock, &expected, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
      mutex->owner = self;
      mutex->recursive_count = 1;
      return 0;
    }
    for (int i = 0; i < 50; i++) {
      __asm__ volatile("pause");
      if (mutex->lock == 0) break;
    }
    sched_yield();
  }
}

int pthread_mutex_unlock(pthread_mutex_t *mutex) {
  if (!mutex) return 22;
  int self = (int)pthread_self();
  if (mutex->owner != self && mutex->lock != 0) {
    return 1; // EPERM
  }
  if (mutex->type == PTHREAD_MUTEX_RECURSIVE && --mutex->recursive_count > 0) {
    return 0;
  }
  mutex->owner = 0;
  mutex->recursive_count = 0;
  __atomic_store_n(&mutex->lock, 0, __ATOMIC_RELEASE);
  return 0;
}

int pthread_cond_init(pthread_cond_t *cond, const pthread_condattr_t *attr) {
  (void)attr;
  if (!cond) return 22;
  cond->seq = 0;
  return 0;
}

int pthread_cond_destroy(pthread_cond_t *cond) {
  if (!cond) return 22;
  return 0;
}

int pthread_cond_wait(pthread_cond_t *cond, pthread_mutex_t *mutex) {
  if (!cond || !mutex) return 22;
  uint32_t current_seq = __atomic_load_n(&cond->seq, __ATOMIC_ACQUIRE);
  pthread_mutex_unlock(mutex);
  while (__atomic_load_n(&cond->seq, __ATOMIC_ACQUIRE) == current_seq) {
    sched_yield();
  }
  pthread_mutex_lock(mutex);
  return 0;
}

int pthread_cond_signal(pthread_cond_t *cond) {
  if (!cond) return 22;
  __atomic_fetch_add(&cond->seq, 1, __ATOMIC_RELEASE);
  return 0;
}

int pthread_cond_broadcast(pthread_cond_t *cond) {
  if (!cond) return 22;
  __atomic_fetch_add(&cond->seq, 1, __ATOMIC_RELEASE);
  return 0;
}
