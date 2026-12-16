// futex.c - Fast Userspace Mutex subsystem (Linux 6.x ABI compatible)
#include "futex.h"
#include "../../drivers/bus/rtc.h"
#include "../mm/heap.h"
#include "../mm/paging.h"
#include "spinlock.h"
#include "../string.h"
#include "task.h"

extern void print_serial(const char *);
extern int is_user_range(const void *addr, size_t len);
extern int signal_has_interrupting_pending(task_t *t);
extern uint64_t get_timer_ns_hires(void);
extern uint64_t get_timer_ms_hires(void);
extern page_t *get_page(uint64_t address, int make, pml4_table_t *pml4);
extern task_t *get_task_by_pid(int pid);
extern void rtc_read(rtc_time_t *time);

#define FUTEX_HASH_SIZE 256

static futex_hash_bucket_t g_futex_buckets[FUTEX_HASH_SIZE];
static int g_futex_inited = 0;

static void futex_init_if_needed(void) {
  if (!g_futex_inited) {
      for (int i = 0; i < FUTEX_HASH_SIZE; i++) {
        spinlock_init(&g_futex_buckets[i].lock);
        g_futex_buckets[i].chain = 0;
      }
      g_futex_inited = 1;
    }
  }

    static inline int futex_key_equal(const futex_key_t *k1,
                                      const futex_key_t *k2) {
      return (k1->uaddr == k2->uaddr) && (k1->id == k2->id) &&
             (k1->shared == k2->shared);
    }

        static void futex_get_key(uint64_t uaddr, int op, futex_key_t *key) {
          task_t *cur = get_current_task();
          int is_private = (op & FUTEX_PRIVATE_FLAG) != 0;
          key->shared = !is_private;

          if (is_private) {
            key->id = cur ? (uint64_t)cur->pagedir : 0;
            key->uaddr = uaddr;
          } else {
            if (cur && cur->pagedir) {
              page_t *p = get_page(uaddr, 0, (pml4_table_t *)cur->pagedir);
              if (p && p->present) {
                key->id = (uint64_t)p->frame;
                key->uaddr = uaddr & 0xFFFULL;
                return;
              }
            }
              key->id = 0;
              key->uaddr = uaddr;
            }
          }

          static inline futex_hash_bucket_t *futex_hash_bucket_for(
              const futex_key_t *key) {
            uint64_t v = key->uaddr ^ (key->id * 0x9e3779b97f4a7c15ULL);
            uint32_t h = (uint32_t)((v ^ (v >> 32)) & (FUTEX_HASH_SIZE - 1));
            return &g_futex_buckets[h];
          }

          static void futex_unlink_waiter_locked(futex_hash_bucket_t * bucket,
                                                 futex_waiter_t * w) {
            if (w->prev) {
              w->prev->next = w->next;
            } else if (bucket->chain == w) {
              bucket->chain = w->next;
            }
            if (w->next) {
              w->next->prev = w->prev;
            }
            w->next = 0;
            w->prev = 0;
          }

          static uint64_t futex_get_realtime_ns(void) {
            rtc_time_t rtc;
            rtc_read(&rtc);
            uint64_t raw_year = rtc.year;
            uint64_t y = (raw_year < 100) ? (2000 + raw_year) : raw_year;
            static const uint32_t days_in_month[] = {0,  31, 28, 31, 30, 31, 30,
                                                     31, 31, 30, 31, 30, 31};
            uint64_t days = 0;
            for (uint64_t i = 1970; i < y; i++) {
              days +=
                  (i % 4 == 0 && (i % 100 != 0 || i % 400 == 0)) ? 366 : 365;
            }
            uint32_t m = rtc.month;
            if (m < 1)
              m = 1;
            if (m > 12)
              m = 12;
            for (uint32_t i = 1; i < m; i++) {
              days += days_in_month[i];
              if (i == 2 && y % 4 == 0 && (y % 100 != 0 || y % 400 == 0)) {
                days += 1;
              }
            }
            days += (rtc.day > 0) ? (rtc.day - 1) : 0;
            uint64_t secs = days * 86400ULL + (uint64_t)rtc.hour * 3600ULL +
                            (uint64_t)rtc.minute * 60ULL + (uint64_t)rtc.second;
            uint64_t sub_ms = get_timer_ms_hires() % 1000ULL;
            return secs * 1000000000ULL + sub_ms * 1000000ULL;
          }

            static int64_t futex_do_wait(uint64_t uaddr, int op, uint32_t val,
                                         uint64_t timeout, uint32_t bitset) {
              if (uaddr & 3)
                return -22; // -EINVAL
              if (bitset == 0)
                return -22; // -EINVAL
              if (!is_user_range((const void *)uaddr, sizeof(uint32_t)))
                return -14; // -EFAULT

              task_t *cur = get_current_task();
              if (!cur)
                return -1;

              int is_bitset_cmd = ((op & FUTEX_CMD_MASK) == FUTEX_WAIT_BITSET);
              int is_realtime = (op & FUTEX_CLOCK_REALTIME) != 0;
              uint64_t deadline_ns = 0;
              int has_timeout = 0;

              if (timeout != 0) {
                if (!is_user_range((const void *)timeout,
                                   sizeof(futex_timespec_t))) {
                  return -14; // -EFAULT
                }
                futex_timespec_t ts = *(const futex_timespec_t *)timeout;
                if (ts.tv_sec < 0 || ts.tv_nsec < 0 ||
                    ts.tv_nsec >= 1000000000LL) {
                  return -22; // -EINVAL
                }

                uint64_t now_mono = get_timer_ns_hires();
                if (is_bitset_cmd) {
                  uint64_t target_ns = (uint64_t)ts.tv_sec * 1000000000ULL +
                                       (uint64_t)ts.tv_nsec;
                  if (is_realtime) {
                    uint64_t now_rt = futex_get_realtime_ns();
                    if (target_ns <= now_rt) {
                      return -110; // -ETIMEDOUT
                    }
                    deadline_ns = now_mono + (target_ns - now_rt);
                  } else {
                    if (target_ns <= now_mono) {
                      return -110; // -ETIMEDOUT
                    }
                    deadline_ns = target_ns;
                  }
                } else {
                  uint64_t rel_ns = (uint64_t)ts.tv_sec * 1000000000ULL +
                                    (uint64_t)ts.tv_nsec;
                  deadline_ns = (rel_ns > (~0ULL - now_mono))
                                    ? (~0ULL - 1)
                                    : (now_mono + rel_ns);
                }
                has_timeout = 1;
              }

              uint32_t current_val = *(volatile uint32_t *)uaddr;
              if (current_val != val) {
                return -11; // -EAGAIN
              }

              futex_key_t key;
              futex_get_key(uaddr, op, &key);
              futex_hash_bucket_t *bucket = futex_hash_bucket_for(&key);

              spinlock_acquire(&bucket->lock);

              current_val = *(volatile uint32_t *)uaddr;
              if (current_val != val) {
                spinlock_release(&bucket->lock);
                return -11; // -EAGAIN
              }

              futex_waiter_t waiter;
              waiter.key = key;
              waiter.task = cur;
              waiter.bitset = bitset;
              waiter.woken = 0;
              waiter.bucket = bucket;

              waiter.next = bucket->chain;
              waiter.prev = 0;
              if (bucket->chain) {
                bucket->chain->prev = &waiter;
              }
              bucket->chain = &waiter;

              uint64_t rflags;
              __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags));
              spinlock_acquire(&task_queue_lock);
              cur->state = TASK_BLOCKED;
              if (has_timeout) {
                cur->wakeup_time_ns = deadline_ns;
                cur->wakeup_time_ms = deadline_ns / 1000000ULL;
                sleep_queue_insert_locked(cur);
              }
              spinlock_release(&task_queue_lock);
              __asm__ volatile("push %0; popfq" ::"r"(rflags));

              spinlock_release(&bucket->lock);

              __asm__ volatile("int $49");

              spinlock_acquire(&bucket->lock);
              futex_unlink_waiter_locked(bucket, &waiter);
              int was_woken = waiter.woken;
              spinlock_release(&bucket->lock);

              if (has_timeout) {
                __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags));
                spinlock_acquire(&task_queue_lock);
                sleep_queue_remove_locked(cur);
                cur->wakeup_time_ns = 0;
                cur->wakeup_time_ms = 0;
                spinlock_release(&task_queue_lock);
                __asm__ volatile("push %0; popfq" ::"r"(rflags));
              }

              if (was_woken) {
                return 0;
              }
              if (signal_has_interrupting_pending(cur)) {
                return -4; // -EINTR
              }
              if (has_timeout && get_timer_ns_hires() >= deadline_ns) {
                return -110; // -ETIMEDOUT
              }
              return 0;
            }

              static int64_t futex_do_wake(uint64_t uaddr, int op, int count,
                                           uint32_t bitset) {
                if (uaddr & 3)
                  return -22; // -EINVAL
                if (bitset == 0)
                  return -22; // -EINVAL
                if (count <= 0)
                  return 0;

                    futex_key_t key;
                    futex_get_key(uaddr, op, &key);
                    futex_hash_bucket_t *bucket = futex_hash_bucket_for(&key);

                    spinlock_acquire(&bucket->lock);

                    int woken = 0;
                    futex_waiter_t *cur = bucket->chain;
                    while (cur && woken < count) {
                      futex_waiter_t *next = cur->next;
                      if (futex_key_equal(&cur->key, &key) &&
                          (cur->bitset & bitset)) {
                        cur->woken = 1;
                        task_t *t = cur->task;
                        futex_unlink_waiter_locked(bucket, cur);

                        uint64_t rflags;
                        __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags));
                        spinlock_acquire(&task_queue_lock);
                          sleep_queue_remove_locked(t);
                          t->wakeup_time_ns = 0;
                          t->wakeup_time_ms = 0;
                          if (t->state == TASK_BLOCKED) {
                            t->state = TASK_READY;
                          }
                          spinlock_release(&task_queue_lock);
                          __asm__ volatile("push %0; popfq" ::"r"(rflags));

                          woken++;
                        }
                        cur = next;
                      }

                      spinlock_release(&bucket->lock);
                      return woken;
                    }

                        static int64_t futex_do_requeue(
                            uint64_t uaddr1, int op, uint64_t uaddr2,
                            int nr_wake, int nr_requeue, uint32_t val3,
                            int is_cmp) {
                          if ((uaddr1 & 3) || (uaddr2 & 3))
                            return -22; // -EINVAL
                          if (!is_user_range((const void *)uaddr1,
                                             sizeof(uint32_t)) ||
                              !is_user_range((const void *)uaddr2,
                                             sizeof(uint32_t))) {
                            return -14; // -EFAULT
                          }

                          futex_key_t key1, key2;
                          futex_get_key(uaddr1, op, &key1);
                          futex_get_key(uaddr2, op, &key2);

                            futex_hash_bucket_t *bucket1 =
                                futex_hash_bucket_for(&key1);
                            futex_hash_bucket_t *bucket2 =
                                futex_hash_bucket_for(&key2);

                            // Address-ordered locking to avoid ABBA deadlocks
                            if (bucket1 < bucket2) {
                              spinlock_acquire(&bucket1->lock);
                              spinlock_acquire(&bucket2->lock);
                            } else if (bucket1 > bucket2) {
                              spinlock_acquire(&bucket2->lock);
                              spinlock_acquire(&bucket1->lock);
                            } else {
                              spinlock_acquire(&bucket1->lock);
                            }

                              if (is_cmp) {
                                uint32_t current_val =
                                    *(volatile uint32_t *)uaddr1;
                                if (current_val != val3) {
                                  if (bucket1 != bucket2) {
                                    spinlock_release(&bucket1->lock);
                                    spinlock_release(&bucket2->lock);
                                  } else {
                                    spinlock_release(&bucket1->lock);
                                  }
                                  return -11; // -EAGAIN
                                }
                              }

                                int woken = 0;
                                futex_waiter_t *cur = bucket1->chain;
                                while (cur && woken < nr_wake) {
                                  futex_waiter_t *next = cur->next;
                                  if (futex_key_equal(&cur->key, &key1)) {
                                    cur->woken = 1;
                                    task_t *t = cur->task;
                                    futex_unlink_waiter_locked(bucket1, cur);

                                    uint64_t rflags;
                                    __asm__ volatile("pushfq; pop %0; cli"
                                                     : "=r"(rflags));
                                    spinlock_acquire(&task_queue_lock);
                                    sleep_queue_remove_locked(t);
                                    t->wakeup_time_ns = 0;
                                    t->wakeup_time_ms = 0;
                                    if (t->state == TASK_BLOCKED) {
                                      t->state = TASK_READY;
                                    }
                                    spinlock_release(&task_queue_lock);
                                    __asm__ volatile(
                                        "push %0; popfq" ::"r"(rflags));

                                    woken++;
                                  }
                                  cur = next;
                                }

                                int requeued = 0;
                                cur = bucket1->chain;
                                while (cur && requeued < nr_requeue) {
                                  futex_waiter_t *next = cur->next;
                                  if (futex_key_equal(&cur->key, &key1)) {
                                    futex_unlink_waiter_locked(bucket1, cur);
                                    cur->key = key2;
                                    cur->bucket = bucket2;
                                    cur->next = bucket2->chain;
                                    cur->prev = 0;
                                    if (bucket2->chain) {
                                      bucket2->chain->prev = cur;
                                    }
                                    bucket2->chain = cur;
                                    requeued++;
                                  }
                                  cur = next;
                                }

                                if (bucket1 != bucket2) {
                                  spinlock_release(&bucket1->lock);
                                  spinlock_release(&bucket2->lock);
                                } else {
                                  spinlock_release(&bucket1->lock);
                                }

                                  return woken + requeued;
                                }

                                static int64_t futex_do_wake_op(
                                    uint64_t uaddr1, int op, uint64_t uaddr2,
                                    int nr_wake, int nr_wake2, uint32_t val3) {
                                  if ((uaddr1 & 3) || (uaddr2 & 3))
                                    return -22; // -EINVAL
                                  if (!is_user_range((const void *)uaddr1,
                                                     sizeof(uint32_t)) ||
                                      !is_user_range((const void *)uaddr2,
                                                     sizeof(uint32_t))) {
                                    return -14; // -EFAULT
                                  }

                                  int op_action = (val3 >> 28) & 0x7;
                                  int op_cmp = (val3 >> 24) & 0xF;
                                  int oparg = (val3 >> 12) & 0xFFF;
                                  int cmparg = val3 & 0xFFF;

                                  if (val3 &
                                      (8U << 28)) { // FUTEX_OP_OPARG_SHIFT
                                    oparg = 1 << oparg;
                                  }

                                  int32_t oldval = *(volatile int32_t *)uaddr2;
                                  int32_t newval = oldval;
                                  switch (op_action) {
                                  case FUTEX_OP_SET:
                                    newval = oparg;
                                    break;
                                  case FUTEX_OP_ADD:
                                    newval += oparg;
                                    break;
                                  case FUTEX_OP_OR:
                                    newval |= oparg;
                                    break;
                                  case FUTEX_OP_ANDN:
                                    newval &= ~oparg;
                                    break;
                                  case FUTEX_OP_XOR:
                                    newval ^= oparg;
                                    break;
                                  default:
                                    return -22; // -EINVAL
                                  }
                                  *(volatile int32_t *)uaddr2 = newval;

                                  int condition_met = 0;
                                  switch (op_cmp) {
                                  case FUTEX_OP_CMP_EQ:
                                    condition_met = (oldval == cmparg);
                                    break;
                                  case FUTEX_OP_CMP_NE:
                                    condition_met = (oldval != cmparg);
                                    break;
                                  case FUTEX_OP_CMP_LT:
                                    condition_met = (oldval < cmparg);
                                    break;
                                  case FUTEX_OP_CMP_LE:
                                    condition_met = (oldval <= cmparg);
                                    break;
                                  case FUTEX_OP_CMP_GT:
                                    condition_met = (oldval > cmparg);
                                    break;
                                  case FUTEX_OP_CMP_GE:
                                    condition_met = (oldval >= cmparg);
                                    break;
                                  default:
                                    return -22; // -EINVAL
                                  }

                                  int64_t woken1 =
                                      futex_do_wake(uaddr1, op, nr_wake,
                                                    FUTEX_BITSET_MATCH_ANY);
                                  if (woken1 < 0)
                                    return woken1;

                                  int64_t woken2 = 0;
                                  if (condition_met && nr_wake2 > 0) {
                                    woken2 =
                                        futex_do_wake(uaddr2, op, nr_wake2,
                                                      FUTEX_BITSET_MATCH_ANY);
                                    if (woken2 < 0)
                                      return woken2;
                                  }

                                  return woken1 + woken2;
                                }

                                int64_t sys_futex(
                                    uint64_t uaddr, int op, uint32_t val,
                                    uint64_t timeout, uint64_t uaddr2,
                                    uint32_t val3) {
                                  futex_init_if_needed();

                                  int cmd = op & FUTEX_CMD_MASK;

                                  switch (cmd) {
                                  case FUTEX_WAIT:
                                    return futex_do_wait(
                                        uaddr, op, val, timeout,
                                        FUTEX_BITSET_MATCH_ANY);

                                  case FUTEX_WAIT_BITSET:
                                    return futex_do_wait(uaddr, op, val,
                                                         timeout, val3);

                                  case FUTEX_WAKE:
                                    return futex_do_wake(
                                        uaddr, op, (int)val,
                                        FUTEX_BITSET_MATCH_ANY);

                                  case FUTEX_WAKE_BITSET:
                                    return futex_do_wake(uaddr, op, (int)val,
                                                         val3);

                                  case FUTEX_REQUEUE:
                                    return futex_do_requeue(uaddr, op, uaddr2,
                                                            (int)val,
                                                            (int)timeout, 0, 0);

                                  case FUTEX_CMP_REQUEUE:
                                    return futex_do_requeue(
                                        uaddr, op, uaddr2, (int)val,
                                        (int)timeout, val3, 1);

                                  case FUTEX_WAKE_OP:
                                    return futex_do_wake_op(uaddr, op, uaddr2,
                                                            (int)val,
                                                            (int)timeout, val3);

                                  case FUTEX_FD:
                                    return -38; // -ENOSYS

                                  case FUTEX_LOCK_PI:
                                  case FUTEX_UNLOCK_PI:
                                  case FUTEX_TRYLOCK_PI:
                                  case FUTEX_WAIT_REQUEUE_PI:
                                  case FUTEX_CMP_REQUEUE_PI:
                                    return -38; // -ENOSYS (musl/glibc falls
                                                // back to standard mutexes)

                                  default:
                                    return -22; // -EINVAL
                                  }
                                }

                                int futex_wake(uint64_t uaddr, int count) {
                                  return (int)futex_do_wake(
                                      uaddr, 0, count, FUTEX_BITSET_MATCH_ANY);
                                }

                                int64_t sys_set_robust_list(uint64_t head,
                                                            uint64_t len) {
                                  if (len != 24)
                                    return -22; // -EINVAL (musl/glibc struct
                                                // robust_list_head is exactly
                                                // 24 bytes)
                                  task_t *cur = get_current_task();
                                  if (!cur)
                                    return -1;
                                  cur->robust_list_head = head;
                                  cur->robust_list_len = len;
                                  return 0;
                                }

                                int64_t sys_get_robust_list(int pid,
                                                            uint64_t head_ptr,
                                                            uint64_t len_ptr) {
                                  if (!head_ptr || !len_ptr)
                                    return -14; // -EFAULT
                                  if (!is_user_range((const void *)head_ptr,
                                                     sizeof(uint64_t)) ||
                                      !is_user_range((const void *)len_ptr,
                                                     sizeof(uint64_t))) {
                                    return -14; // -EFAULT
                                  }
                                  task_t *cur = get_current_task();
                                  task_t *t =
                                      (pid == 0) ? cur : get_task_by_pid(pid);
                                  if (!t)
                                    return -3; // -ESRCH

                                  *(uint64_t *)head_ptr = t->robust_list_head;
                                  *(uint64_t *)len_ptr =
                                      t->robust_list_len ? t->robust_list_len
                                                         : 24;
                                  return 0;
                                }

                                void futex_exit_robust_list(task_t * t) {
                                  if (!t || !t->robust_list_head)
                                    return;
                                  uint64_t head_addr = t->robust_list_head;
                                  if (!is_user_range(
                                          (const void *)head_addr,
                                          sizeof(robust_list_head_t)))
                                    return;

                                  robust_list_head_t head;
                                  memcpy(&head, (const void *)head_addr,
                                         sizeof(head));

                                  uint64_t cur_entry = head.list;
                                  int limit = 1024; // Protect against cyclic
                                                    // user-space lists

                                  while (cur_entry != 0 &&
                                         cur_entry != head_addr &&
                                         limit-- > 0) {
                                    if (!is_user_range((const void *)cur_entry,
                                                       sizeof(robust_list_t)))
                                      break;
                                    robust_list_t entry;
                                    memcpy(&entry, (const void *)cur_entry,
                                           sizeof(entry));

                                    uint64_t futex_addr =
                                        cur_entry + head.futex_offset;
                                    if (is_user_range((const void *)futex_addr,
                                                      sizeof(uint32_t))) {
                                      uint32_t val =
                                          *(volatile uint32_t *)futex_addr;
                                      if ((val & FUTEX_TID_MASK) ==
                                          (uint32_t)t->id) {
                                        val |= FUTEX_OWNER_DIED;
                                        *(volatile uint32_t *)futex_addr = val;
                                        futex_do_wake(futex_addr, FUTEX_WAITERS,
                                                      1,
                                                      FUTEX_BITSET_MATCH_ANY);
                                      }
                                    }
                                    cur_entry = entry.next;
                                  }

                                  if (head.list_op_pending) {
                                    uint64_t futex_addr = head.list_op_pending +
                                                          head.futex_offset;
                                    if (is_user_range((const void *)futex_addr,
                                                      sizeof(uint32_t))) {
                                      uint32_t val =
                                          *(volatile uint32_t *)futex_addr;
                                      if ((val & FUTEX_TID_MASK) ==
                                          (uint32_t)t->id) {
                                        val |= FUTEX_OWNER_DIED;
                                        *(volatile uint32_t *)futex_addr = val;
                                        futex_do_wake(futex_addr, FUTEX_WAITERS,
                                                      1,
                                                      FUTEX_BITSET_MATCH_ANY);
                                      }
                                    }
                                  }
                                }
