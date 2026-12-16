#ifndef SPINLOCK_H
#define SPINLOCK_H

#include "types.h"

typedef struct {
  volatile uint32_t locked;
} __attribute__((packed)) spinlock_t;

static inline void spinlock_init(spinlock_t *lock) { lock->locked = 0; }

static inline int spinlock_is_locked(const spinlock_t *lock) {
  return __atomic_load_n(&lock->locked, __ATOMIC_RELAXED) != 0;
}

static inline int spinlock_trylock(spinlock_t *lock) {
  uint32_t old_val;
  __asm__ volatile("lock xchgl %0, %1"
                   : "=r"(old_val), "+m"(lock->locked)
                   : "0"(1)
                   : "memory");
  return old_val == 0;
}

static inline void spinlock_acquire(spinlock_t *lock) {
  // TTAS: spin on shared read before issuing atomic xchg to reduce cache-line bouncing
  for (;;) {
    while (__atomic_load_n(&lock->locked, __ATOMIC_RELAXED) != 0) {
      __asm__ volatile("pause");
    }
    uint32_t old_val;
    __asm__ volatile("lock xchgl %0, %1"
                     : "=r"(old_val), "+m"(lock->locked)
                     : "0"(1)
                     : "memory");
    if (old_val == 0)
      break;
    __asm__ volatile("pause");
  }
}

static inline void spinlock_release(spinlock_t *lock) {
  __asm__ volatile("movl $0, %0" : "+m"(lock->locked) : : "memory");
}

// Spinlock with interrupt safety
typedef struct {
  spinlock_t lock;
  uint64_t rflags;
} __attribute__((packed)) spinlock_irq_t;

static inline void spinlock_irq_init(spinlock_irq_t *lock) {
  spinlock_init(&lock->lock);
  lock->rflags = 0;
}

static inline void spinlock_irq_acquire(spinlock_irq_t *lock) {
  // Save rflags and disable interrupts
  uint64_t rflags;
  __asm__ volatile("pushfq\n"
                   "pop %0\n"
                   "cli"
                   : "=r"(rflags)
                   :
                   : "memory");

  spinlock_acquire(&lock->lock);
  lock->rflags = rflags;
}

static inline void spinlock_irq_release(spinlock_irq_t *lock) {
  uint64_t rflags = lock->rflags;
  spinlock_release(&lock->lock);

  // Restore rflags
  __asm__ volatile("push %0\n"
                   "popfq"
                   :
                   : "r"(rflags)
                   : "memory");
}

// Bounded IRQ-safe acquire. Returns 0 on success, -1 on timeout. On timeout
// the lock is force-released and the caller's RFLAGS are restored, then a
// diagnostic is printed, so an unrecoverable lock contention turns into a
// recoverable error instead of an infinite IRQ-off spin (which used to wedge
// the scheduler core and freeze the whole OS). The timeout clock is the TSC,
// which still advances while interrupts are disabled.
static inline int spinlock_irq_acquire_timeout(spinlock_irq_t *lock,
                                               uint64_t timeout_ms) {
  uint64_t rflags;
  __asm__ volatile("pushfq\n"
                   "pop %0\n"
                   "cli"
                   : "=r"(rflags)
                   :
                   : "memory");

  uint64_t tsc;
  uint32_t lo, hi;
  __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
  tsc = ((uint64_t)hi << 32) | lo;

  extern uint64_t get_tsc_freq_ms(void);
  uint64_t deadline = tsc + (get_tsc_freq_ms() ? get_tsc_freq_ms() : 2000000ULL) *
                                timeout_ms;

  for (;;) {
    while (__atomic_load_n(&lock->lock.locked, __ATOMIC_RELAXED) == 0) {
      uint32_t old_val;
      __asm__ volatile("lock xchgl %0, %1"
                       : "=r"(old_val), "+m"(lock->lock.locked)
                       : "0"(1)
                       : "memory");
      if (old_val == 0) {
        lock->rflags = rflags;
        return 0;
      }
      break;
    }

    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    tsc = ((uint64_t)hi << 32) | lo;
    if (tsc > deadline) {
      // Never force-release another CPU's lock; restore caller RFLAGS and fail cleanly.
      extern void print_serial(const char *s);
      extern void k_itoa_hex(uint32_t n, char *s);
      char tmp[16];
      print_serial("[LOCK] spinlock_irq timeout, caller=0x");
      k_itoa_hex((uint32_t)(uintptr_t)__builtin_return_address(0), tmp);
      print_serial(tmp);
      print_serial("\n");
      __asm__ volatile("push %0\n"
                       "popfq"
                       :
                       : "r"(rflags)
                       : "memory");
      return -1;
    }
    __asm__ volatile("pause");
  }
}

#endif // SPINLOCK_H
