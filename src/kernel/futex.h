// futex.h - Fast Userspace Mutex subsystem (Linux 6.x ABI compatible)
#ifndef FUTEX_H
#define FUTEX_H

#include <stdint.h>
#include <stddef.h>
#include "task.h"
#include "spinlock.h"

// Linux Futex Operations
#define FUTEX_WAIT            0
#define FUTEX_WAKE            1
#define FUTEX_FD              2
#define FUTEX_REQUEUE         3
#define FUTEX_CMP_REQUEUE     4
#define FUTEX_WAKE_OP         5
#define FUTEX_LOCK_PI         6
#define FUTEX_UNLOCK_PI       7
#define FUTEX_TRYLOCK_PI      8
#define FUTEX_WAIT_BITSET     9
#define FUTEX_WAKE_BITSET     10
#define FUTEX_WAIT_REQUEUE_PI 11
#define FUTEX_CMP_REQUEUE_PI  12

#define FUTEX_PRIVATE_FLAG     128
#define FUTEX_CLOCK_REALTIME   256

#define FUTEX_CMD_MASK         (~(FUTEX_PRIVATE_FLAG | FUTEX_CLOCK_REALTIME))
#define FUTEX_BITSET_MATCH_ANY 0xffffffffU

// Futex wake op arithmetic actions
#define FUTEX_OP_SET           0
#define FUTEX_OP_ADD           1
#define FUTEX_OP_OR            2
#define FUTEX_OP_ANDN          3
#define FUTEX_OP_XOR           4
#define FUTEX_OP_OPARG_SHIFT   8

// Futex wake op comparisons
#define FUTEX_OP_CMP_EQ        0
#define FUTEX_OP_CMP_NE        1
#define FUTEX_OP_CMP_LT        2
#define FUTEX_OP_CMP_LE        3
#define FUTEX_OP_CMP_GT        4
#define FUTEX_OP_CMP_GE        5

// Robust list flags
#define FUTEX_WAITERS          0x80000000U
#define FUTEX_OWNER_DIED       0x40000000U
#define FUTEX_TID_MASK         0x3fffffffU

// Timespec for futex timeouts
typedef struct futex_timespec {
  int64_t tv_sec;
  int64_t tv_nsec;
} futex_timespec_t;

// Linux robust list entry and head
typedef struct robust_list {
  uint64_t next;
} robust_list_t;

typedef struct robust_list_head {
  uint64_t list;
  uint64_t futex_offset;
  uint64_t list_op_pending;
} robust_list_head_t;

// Futex key structure for hash lookup
typedef struct futex_key {
  uint64_t uaddr;
  uint64_t id;      // Private: pagedir pointer; Shared: physical frame
  int shared;       // 0 = private, 1 = shared
} futex_key_t;

struct futex_hash_bucket;

// Stack-allocated futex waiter node
typedef struct futex_waiter {
  futex_key_t key;
  task_t *task;
  uint32_t bitset;
  int woken;
  struct futex_waiter *next;
  struct futex_waiter *prev;
  struct futex_hash_bucket *bucket;
} futex_waiter_t;

// Hash bucket with per-bucket spinlock
typedef struct futex_hash_bucket {
  spinlock_t lock;
  futex_waiter_t *chain;
} futex_hash_bucket_t;

// Syscall entry point
int64_t sys_futex(uint64_t uaddr, int op, uint32_t val, uint64_t timeout,
                  uint64_t uaddr2, uint32_t val3);
int futex_wake(uint64_t uaddr, int count);
int64_t sys_set_robust_list(uint64_t head, uint64_t len);
int64_t sys_get_robust_list(int pid, uint64_t head_ptr, uint64_t len_ptr);
void futex_exit_robust_list(task_t *t);

#endif // FUTEX_H
