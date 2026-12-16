#include "task.h"
#include "../fs/vfs.h"
#include "hal/atomic.h"
#include "hal/cpu.h"
#include "heap.h"
#include "isr.h"
#include "sched.h"
#include "smp.h"
#include "spinlock.h"
#include "string.h"

extern void print_serial(const char *str);

extern volatile uint64_t desktop_idle_cycles;

// Idle task — runs when no other task is READY.
// Its cpu_ticks represent "idle" time; sysmon uses this to compute usage.
static void idle_task_entry(void) {
  while (1) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    uint64_t t1 = ((uint64_t)hi << 32) | lo;
    __asm__ volatile("sti; hlt");
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    uint64_t t2 = ((uint64_t)hi << 32) | lo;
    if (t2 > t1) {
      __atomic_fetch_add(&desktop_idle_cycles, (t2 - t1), __ATOMIC_RELAXED);
    }
  }
}
extern uint32_t tick;

// Last time the desktop task reported progress via kernel_heartbeat().
// The watchdog in timer.c uses this to detect a system-wide stall.
uint64_t g_last_heartbeat_ms = 0;

task_t *task_queue = 0;
static int next_pid = 1;
task_t *global_tasks[1024] = {0};
spinlock_t task_queue_lock;

// MLFQ quantum table: index = level, value = ticks
// Level 0 (CPU-bound/demoted): 1 tick, Level 3 (interactive/UI): 10 ticks
// (80ms)
#define MLFQ_LEVELS 4
static uint32_t mlfq_quantum_table[MLFQ_LEVELS] = {1, 2, 4, 10};
static uint32_t mlfq_boost_counter = 0;

static inline uint32_t mlfq_quantum(int level) {
  if (level < 0)
    level = 0;
  if (level >= MLFQ_LEVELS)
    level = MLFQ_LEVELS - 1;
  return mlfq_quantum_table[level];
}

// Stack guard canary pattern
#define STACK_GUARD_MAGIC 0xDEADBEEFCAFEBABEULL
#define STACK_GUARD_SIZE 64 // 64 bytes of guard pattern at stack base

static inline void task_init_stack_guard(task_t *t, uint64_t stack_base, uint64_t stack_size) {
  t->stack_base = stack_base;
  t->stack_size = stack_size;
  for (int i = 0; i < STACK_GUARD_SIZE / 8; i++) {
    ((uint64_t *)stack_base)[i] = STACK_GUARD_MAGIC;
  }
}

static inline task_t *get_current(void) {
  return cpu_cores[get_core_id()].current_task;
}

// Returns 1 if the task is currently executing (or about to be restored) on
// any core. Used by the reaper to avoid freeing a task that is mid-switch.
static int task_is_running_on_any_core(task_t *t) {
  for (int c = 0; c < MAX_CPUS; c++) {
    if (cpu_cores[c].current_task == t)
      return 1;
  }
  return 0;
}

// Public wrapper used by the hang watchdog (hang.c).
int task_is_running_on_any_core_task(task_t *t) {
  return task_is_running_on_any_core(t);
}

extern uint64_t get_timer_ms_hires();

int get_current_task_id(void) {
  task_t *t = get_current();
  if (!t)
    return -1;
  if (t->is_thread && t->tgid > 0)
    return t->tgid;
  return t->id;
}

void wait_queue_init(wait_queue_t *wq) {
  wq->head = 0;
  wq->tail = 0;
}

void task_sleep(wait_queue_t *wq) {
  task_t *t = get_current();
  if (!t)
    return;

  uint64_t rflags;
  __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags));
  spinlock_acquire(&task_queue_lock);

  t->state = TASK_BLOCKED;

  if (wq) {
    t->wait_next = 0;
    if (wq->tail) {
      wq->tail->wait_next = t;
    } else {
      wq->head = t;
    }
    wq->tail = t;
  }

  spinlock_release(&task_queue_lock);
  __asm__ volatile("push %0; popfq" ::"r"(rflags));

  // Yield CPU
  __asm__ volatile("int $49");
}

void task_sleep_enqueue(wait_queue_t *wq) {
  task_t *t = get_current();
  if (!t)
    return;

  uint64_t rflags;
  __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags));
  spinlock_acquire(&task_queue_lock);

  t->state = TASK_BLOCKED;

  if (wq) {
    t->wait_next = 0;
    if (wq->tail) {
      wq->tail->wait_next = t;
    } else {
      wq->head = t;
    }
    wq->tail = t;
  }

  spinlock_release(&task_queue_lock);
  __asm__ volatile("push %0; popfq" ::"r"(rflags));
}

void task_wake_locked(wait_queue_t *wq) {
  if (!wq)
    return;

  task_t *t = wq->head;
  while (t) {
    task_t *next = t->wait_next;
    t->wait_next = 0;
    t->state = TASK_READY;
    sleep_queue_remove_locked(t);
    t->wakeup_time_ns = 0;
    t->wakeup_time_ms = 0; // Clear any timer sleep
    // MLFQ +I/O: bump level toward ceiling on wake from BLOCKED (non-idle only)
    if (t->priority > 0) {
      if (!t->is_batch || g_sched_policy == SCHED_MLFQ) {
        if (t->mlfq_level < t->priority) {
          t->mlfq_level++;
          t->time_slice = mlfq_quantum(t->mlfq_level);
        }
        t->slice_remaining = t->time_slice;
      }
    }
    t = next;
  }
  wq->head = 0;
  wq->tail = 0;
}

void task_wake(wait_queue_t *wq) {
  if (!wq)
    return;
  uint64_t rflags;
  __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags));
  spinlock_acquire(&task_queue_lock);
  task_wake_locked(wq);
  spinlock_release(&task_queue_lock);
  __asm__ volatile("push %0; popfq" ::"r"(rflags));
}

void mlfq_boost_all(void) {
  mlfq_boost_counter += 2; // called every 2 ticks (8ms) from timer ISR
  if (mlfq_boost_counter < MLFQ_BOOST_TICKS)
    return;
  mlfq_boost_counter = 0;

  uint64_t rflags;
  __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags));
  spinlock_acquire(&task_queue_lock);
  task_t *t = task_queue;
  if (t) {
    task_t *start = t;
    do {
      if (t->state != TASK_ZOMBIE && t->priority > 0) { // Never boost idle or zombie tasks
        if (!t->is_batch || sched_get_policy() == SCHED_MLFQ) {
          t->mlfq_level = t->priority; // Reset to ceiling
          t->time_slice = mlfq_quantum(t->mlfq_level);
          t->slice_remaining = t->time_slice;
        }
      }
      t = t->next;
    } while (t != start);
  }
  spinlock_release(&task_queue_lock);
  __asm__ volatile("push %0; popfq" ::"r"(rflags));
}

static task_t *sleep_queue_head = 0;

void sleep_queue_remove_locked(task_t *t) {
  if (!t || !sleep_queue_head)
    return;
  if (sleep_queue_head == t) {
    sleep_queue_head = t->sleep_next;
    t->sleep_next = 0;
    return;
  }
  task_t *prev = sleep_queue_head;
  while (prev->sleep_next && prev->sleep_next != t) {
    prev = prev->sleep_next;
  }
  if (prev->sleep_next == t) {
    prev->sleep_next = t->sleep_next;
    t->sleep_next = 0;
  }
}

void sleep_queue_insert_locked(task_t *t) {
  if (!t)
    return;
  sleep_queue_remove_locked(t);
  if (!sleep_queue_head ||
      t->wakeup_time_ns < sleep_queue_head->wakeup_time_ns) {
    t->sleep_next = sleep_queue_head;
    sleep_queue_head = t;
    return;
  }
  task_t *cur = sleep_queue_head;
  while (cur->sleep_next &&
         cur->sleep_next->wakeup_time_ns <= t->wakeup_time_ns) {
    cur = cur->sleep_next;
  }
  t->sleep_next = cur->sleep_next;
  cur->sleep_next = t;
}

void task_check_sleepers_ns(uint64_t now_ns) {
  if (!sleep_queue_head)
    return;
  uint64_t rflags;
  __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags));
  spinlock_acquire(&task_queue_lock);
  while (sleep_queue_head && now_ns >= sleep_queue_head->wakeup_time_ns) {
    task_t *t = sleep_queue_head;
    sleep_queue_head = t->sleep_next;
    t->sleep_next = 0;
    t->wakeup_time_ns = 0;
    t->wakeup_time_ms = 0;
    if (t->state == TASK_BLOCKED) {
      t->state = TASK_READY;
      if (t->priority > 0) {
        if (!t->is_batch || sched_get_policy() == SCHED_MLFQ) {
          if (t->mlfq_level < t->priority) {
            t->mlfq_level++;
            t->time_slice = mlfq_quantum(t->mlfq_level);
          }
          t->slice_remaining = t->time_slice;
        }
      }
    }
  }
  spinlock_release(&task_queue_lock);
  __asm__ volatile("push %0; popfq" ::"r"(rflags));
}

void task_check_sleepers(uint64_t now_ms) {
  task_check_sleepers_ns(now_ms * 1000000ULL);
}

int task_sleep_ns(uint64_t duration_ns, int is_abstime, uint64_t *rem_ns_out) {
  extern uint64_t get_timer_ns_hires(void);
  uint64_t now = get_timer_ns_hires();
  uint64_t deadline;

  if (is_abstime) {
    deadline = duration_ns;
  } else {
    deadline =
        (duration_ns > (~0ULL - now)) ? (~0ULL - 1) : (now + duration_ns);
  }

  if (now >= deadline) {
    if (rem_ns_out)
      *rem_ns_out = 0;
    return 0;
  }

  task_t *cur = get_current();
  if (!cur || (cur->priority == 0 && strcmp(cur->name, "idle") == 0)) {
    return 0;
  }

  // Hybrid sub-millisecond short wait (< 200us) avoids unnecessary context
  // switch
  if (!is_abstime && duration_ns < 200000ULL) {
    while (get_timer_ns_hires() < deadline) {
      if (signal_has_interrupting_pending(cur)) {
        uint64_t rem = deadline - get_timer_ns_hires();
        if (rem_ns_out)
          *rem_ns_out = rem;
        return -4; // -EINTR
      }
      __asm__ volatile("pause");
    }
    if (rem_ns_out)
      *rem_ns_out = 0;
    return 0;
  }

  while (1) {
    now = get_timer_ns_hires();
    if (now >= deadline) {
      cur->wakeup_time_ns = 0;
      cur->wakeup_time_ms = 0;
      if (rem_ns_out)
        *rem_ns_out = 0;
      return 0;
    }

    if (signal_has_interrupting_pending(cur)) {
      if (!is_abstime && rem_ns_out)
        *rem_ns_out = deadline - now;
      return -4; // -EINTR
    }

    uint64_t rflags;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags));
    spinlock_acquire(&task_queue_lock);
    cur->wakeup_time_ns = deadline;
    cur->wakeup_time_ms = deadline / 1000000ULL;
    cur->state = TASK_BLOCKED;
    sleep_queue_insert_locked(cur);
    spinlock_release(&task_queue_lock);
    __asm__ volatile("push %0; popfq" ::"r"(rflags));

    __asm__ volatile("int $49");

    now = get_timer_ns_hires();
    if (now < deadline && signal_has_interrupting_pending(cur)) {
      __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags));
      spinlock_acquire(&task_queue_lock);
      sleep_queue_remove_locked(cur);
      cur->wakeup_time_ns = 0;
      cur->wakeup_time_ms = 0;
      spinlock_release(&task_queue_lock);
      __asm__ volatile("push %0; popfq" ::"r"(rflags));
      if (!is_abstime && rem_ns_out)
        *rem_ns_out = deadline - now;
      return -4; // -EINTR
    }
  }
}

// The desktop task reports liveness here once per main-loop iteration.
void kernel_heartbeat(void) { g_last_heartbeat_ms = get_timer_ms_hires(); }

uint64_t get_last_heartbeat_ms(void) { return g_last_heartbeat_ms; }

void init_multitasking() {
  spinlock_init(&task_queue_lock);
  task_t *init_task = (task_t *)kmalloc(sizeof(task_t));
  memset(init_task, 0, sizeof(task_t));
  init_task->id = atomic_fetch_inc(&next_pid);
  init_task->home_cpu = 0;
  init_task->last_cpu = 0;
  cpu_cores[0].current_task = init_task;
  task_t *current_task = init_task;
  strcpy(current_task->name, "kernel");
  current_task->state = TASK_RUNNING;
  current_task->priority = 1;
  current_task->mlfq_level = 1;
  current_task->time_slice = mlfq_quantum(1);
  current_task->slice_remaining = current_task->time_slice;
  current_task->cpu_ticks = 0;
  current_task->cpu_usage_percent = 0;

  extern uint64_t kernel_stack_top;
  task_init_stack_guard(current_task, (uint64_t)&kernel_stack_top - 64 * 1024, 64 * 1024);

  uint64_t rsp_val;
  __asm__ volatile("mov %%rsp, %0" : "=r"(rsp_val));
  current_task->rsp = rsp_val;

  extern pml4_table_t *kernel_pml4;
  current_task->pagedir = kernel_pml4;

  current_task->msg_queue.head = 0;
  current_task->msg_queue.tail = 0;
  spinlock_irq_init(&current_task->msg_queue.lock);
  wait_queue_init(&current_task->children_wait);
  global_tasks[current_task->id] = current_task;

  current_task->next = current_task;

  task_queue = current_task;

  // Create 16 idle tasks so SMP cores always have one available
  for (int i = 0; i < 16; i++) {
    task_t *idle = create_task(idle_task_entry, "idle");
    if (idle) {
      idle->priority = 0; // Lowest possible priority
      idle->mlfq_level = 0;
      idle->time_slice = mlfq_quantum(0);
      idle->slice_remaining = idle->time_slice;
      idle->home_cpu = (int8_t)(i % MAX_CPUS);
      idle->last_cpu = -1;
    }
  }
}
task_t *get_current_task() { return get_current(); }

// Return address for a task entry function that returns instead of looping
// forever or calling exit() itself. Without this, create_task() starts the
// entry via iretq with NO return address on the stack, so a returning entry
// would `ret` into uninitialized stack garbage and GPF the whole OS. This
// stub converts that `ret` into a clean task exit (ZOMBIE + int $49).
static void task_entry_return_stub(void) {
  extern void exit(int status);
  exit(0);
}

// Return 1 if addr falls inside task t's stack region.
int task_stack_contains(task_t *t, uint64_t addr) {
  if (!t || !t->stack_base)
    return 0;
  uint64_t sz = t->stack_size ? t->stack_size : (2ULL * 1024 * 1024);
  return addr >= t->stack_base && addr < t->stack_base + sz;
}

// Find the task whose stack region contains addr, or NULL. Used by the crash
// handler to attribute a fault to the right task even when get_current_task()
// is stale or wrong (e.g., a core-id misread during an SMP exception).
task_t *task_from_stack_addr(uint64_t addr) {
  task_t *head = task_queue;
  if (!head)
    return 0;
  task_t *t = head;
  do {
    if (task_stack_contains(t, addr))
      return t;
    t = t->next;
  } while (t != head);
  return 0;
}

task_t *create_task_with_parent(void (*entry)(), char *name, task_t *parent) {
  task_t *t = (task_t *)kmalloc(sizeof(task_t));
  if (!t) {
    print_serial("TASK: Failed to allocate task structure for '");
    print_serial(name);
    print_serial("'\n");
    return 0;
  }
  memset(t, 0, sizeof(task_t));

  t->id = atomic_fetch_inc(&next_pid);
  strcpy(t->name, name);
  t->state = TASK_READY;
  t->home_cpu = (int8_t)get_core_id();
  t->last_cpu = -1;

  // Allocate 2MB stack for tasks (MuPDF is very stack heavy)
  uint32_t stack_size = 2 * 1024 * 1024;
  uint64_t stack_phys = (uint64_t)kmalloc(stack_size + 16);
  if (!stack_phys) {
    print_serial("TASK: Failed to allocate stack for '");
    print_serial(name);
    print_serial("'\n");
    kfree(t);
    return 0;
  }

  // Ensure 16-byte alignment for SSE/Floating point
  uint64_t rsp = (stack_phys + stack_size + 15) & ~0xF;

  // Write guard canary at stack base (bottom of stack)
  task_init_stack_guard(t, stack_phys, stack_size);

  // x86_64 ABI requires (RSP + 8) % 16 == 0 at function entry
  // (or RSP % 16 == 8). Our stack top is 16-byte aligned, so subtract 8.
  rsp -= 8;

  // Set up initial stack state for the ASM stub to restore
  rsp -= sizeof(registers_t);
  registers_t *regs = (registers_t *)rsp;

  memset(regs, 0, sizeof(registers_t));
  // gs, rdi, rsi, rbp, rbx, rdx, rcx, rax... are 0 from memset
  regs->rip = (uint64_t)entry;
  regs->cs = 0x08;      // Kernel Code
  regs->ss = 0x10;      // Kernel Data
  regs->rflags = 0x202; // IF set
  regs->rsp = rsp + sizeof(registers_t);

  // The slot at regs->rsp is the return address a returning entry function
  // would pop. Initialize it to a task-exit stub so it can never `ret` into
  // uninitialized stack garbage.
  *(uint64_t *)regs->rsp = (uint64_t)task_entry_return_stub;

  t->rsp = rsp;
  t->priority = 1;
  t->mlfq_level = 1;
  t->time_slice = mlfq_quantum(1);
  t->slice_remaining = t->time_slice;
  t->cpu_ticks = 0;
  t->cpu_usage_percent = 0;

  // Initialize FPU state for ISR restore
  uintptr_t fpu_area = (rsp - 512) & ~15;
  __asm__ volatile("fxsave (%0)" : : "r"(fpu_area) : "memory");

  // Run as root by default
  t->uid = 0;
  t->gid = 0;
  t->waited = 1;

  extern pml4_table_t *kernel_pml4;
  t->pagedir = kernel_pml4;

  t->msg_queue.head = 0;
  t->msg_queue.tail = 0;
  spinlock_irq_init(&t->msg_queue.lock);
  wait_queue_init(&t->children_wait);
  global_tasks[t->id] = t;

  t->cwd[0] = '/';
  t->cwd[1] = '\0';

  uint64_t rflags;
  __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags));
  spinlock_acquire(&task_queue_lock);
  task_t *cur = get_current();
  if (parent) {
    t->parent = parent;
    t->waited = 0;
  } else {
    t->parent = 0;
    t->waited = 1;
  }
  t->next = cur->next;
  cur->next = t;
  spinlock_release(&task_queue_lock);
  __asm__ volatile("push %0; popfq" ::"r"(rflags));

  print_serial("Task '");
  print_serial(name);
  print_serial("' linked. List order: ");
  task_t *tmp = cur;
  do {
    print_serial(tmp->name);
    print_serial(" -> ");
    tmp = tmp->next;
  } while (tmp != cur);
  print_serial("DONE\n");

  return t;
}

task_t *create_task(void (*entry)(), char *name) {
  return create_task_with_parent(entry, name, NULL);
}

// Launch a GUI app (a kernel task) and return its PID, or -1 on failure.
int task_launch_app(void (*entry)(void)) {
  task_t *t = create_task(entry, "app");
  if (!t)
    return -1;
  return (int)t->id;
}

// Unlink zombie t from sleep/task queues and reparent children under task_queue_lock.
// Caller MUST hold task_queue_lock!
static void task_unlink_zombie_locked(task_t *t) {
  if (!t || !task_queue)
    return;

  sleep_queue_remove_locked(t);

  // 1. Unlink from circular task_queue
  task_t *prev = task_queue;
  while (prev->next != t && prev->next != task_queue) {
    prev = prev->next;
  }
  if (prev->next == t) {
    if (t->next == t) {
      task_queue = 0;
    } else {
      prev->next = t->next;
      if (task_queue == t) {
        task_queue = t->next;
      }
    }
  }

  // 2. Orphan handling: reparent any children of t to 0 (orphaned)
  if (task_queue) {
    task_t *u = task_queue;
    do {
      if (u->parent == t) {
        u->parent = 0;
      }
      u = u->next;
    } while (u != task_queue);
  }

  t->vma_count = 0;
  global_tasks[t->id] = 0;
}

// Release FDs, network state, stacks, address space, and TCB outside task_queue_lock.
static void task_destroy_unlinked(task_t *t) {
  if (!t)
    return;

  // 3. Free file descriptors, network connections, and sound capture
  vfs_files_put(t->files_tab);
  t->files_tab = 0;
  if (!t->is_thread) {
    extern void lwip_close_all_for_pid(int pid);
    lwip_close_all_for_pid(t->id);
    extern void ac97_release_capture(int pid);
    ac97_release_capture(t->id);
  }

  // 4. Free stacks and address space
  extern pml4_table_t *kernel_pml4;
  if (t->stack_base) {
    kfree((void *)t->stack_base);
  }
  // User stack frames are released by paging_free_address_space walk
  if (!t->is_thread && t->is_user && t->pagedir && t->pagedir != kernel_pml4) {
    paging_free_address_space(t->pagedir);
  }
  kfree(t);
}

static uint64_t task_switch_internal(uint64_t current_rsp, int is_yield) {
  uint64_t irq_flags;
  __asm__ volatile("pushfq; pop %0; cli" : "=r"(irq_flags) :: "memory");

  int this_core = get_core_id();

  // Finish previous switch on this core: old task is guaranteed off this core's stack now.
  task_t *prev_done = cpu_cores[this_core].prev_task;
  if (prev_done) {
    __atomic_store_n(&prev_done->on_cpu, 0, __ATOMIC_RELEASE);
    cpu_cores[this_core].prev_task = 0;
  }

  task_t *current_task = cpu_cores[this_core].current_task;
  task_t *from_task = current_task;

  if (!current_task) {
    spinlock_acquire(&task_queue_lock);
    task_t *next = sched_best_ready(this_core, task_queue, -1);
    if (next) {
      next->state = TASK_RUNNING;
      if (next->slice_remaining == 0)
        next->slice_remaining = next->time_slice;
      if (next->priority > 0 && next->last_cpu >= 0 && next->last_cpu != this_core) {
        sched_note_migration(next->last_cpu, this_core);
      }
      next->last_cpu = this_core;
      cpu_cores[this_core].current_task = next;
      spinlock_release(&task_queue_lock);
      extern void tss_set_stack_cpu(int cpu_num, uint64_t rsp0);
      tss_set_stack_cpu(this_core, next->stack_base + 128 * 1024);
      cpu_state[this_core].kernel_stack = next->stack_base + 128 * 1024;
      if (next->pagedir) {
        switch_page_directory(next->pagedir);
      }
      wrmsr(0xC0000100, next->fs_base); // Restore FS_BASE
      __asm__ volatile("push %0; popfq" ::"r"(irq_flags) : "memory");
      return next->rsp;
    }
    spinlock_release(&task_queue_lock);
    __asm__ volatile("push %0; popfq" ::"r"(irq_flags) : "memory");
    return current_rsp;
  }

  current_task->rsp = current_rsp;
  current_task->fs_base = rdmsr(0xC0000100); // Save current FS_BASE

  spinlock_acquire(&task_queue_lock);

  // --- Reaper: Unlink at most one eligible ZOMBIE under lock, destroy outside lock ---
  task_t *reap_candidate = 0;
  task_t *t_reap = current_task->next;
  while (t_reap && t_reap != current_task) {
    if (t_reap->state == TASK_ZOMBIE && !t_reap->on_cpu &&
        !task_is_running_on_any_core(t_reap) &&
        (t_reap->waited || t_reap->parent == 0 || t_reap->is_thread)) {
      reap_candidate = t_reap;
      task_unlink_zombie_locked(reap_candidate);
      break;
    }
    t_reap = t_reap->next;
  }

  task_t *next_task = 0;

  if (g_sched_policy == SCHED_MLFQ) {
    // --- MLFQ Scheduling ---
    if (!is_yield) {
      if (current_task->slice_remaining > 0)
        current_task->slice_remaining--;

      // R4a: quantum exhausted while still RUNNING → demote one level (non-idle
      // only)
      if (current_task->slice_remaining == 0 &&
          current_task->state == TASK_RUNNING) {
        if (current_task->priority > 0 && current_task->mlfq_level > 0)
          current_task->mlfq_level--;
        current_task->time_slice = mlfq_quantum(current_task->mlfq_level);
        // DO NOT refill current_task->slice_remaining here!
        // Its quantum expired. It must yield its turn to other ready tasks.
      }
    }
    // R4b: voluntary yield before quantum expired → level stays (no demotion,
    // slice preserved)

    // R1/R2: find highest mlfq_level among non-idle READY tasks
    int highest_level = -1;
    task_t *t = current_task->next;
    do {
      if (t->state == TASK_READY && !t->on_cpu &&
          !task_is_running_on_any_core(t) && t->priority > 0 &&
          t->mlfq_level > highest_level)
        highest_level = t->mlfq_level;
      t = t->next;
    } while (t != current_task->next);

    // Keep running if: not yielding, current is non-idle RUNNING, has slice
    // remaining, and at highest level
    if (!is_yield && current_task->state == TASK_RUNNING &&
        current_task->priority > 0 && current_task->slice_remaining > 0 &&
        current_task->mlfq_level >= highest_level) {
      spinlock_release(&task_queue_lock);
      if (reap_candidate)
        task_destroy_unlinked(reap_candidate);
      __asm__ volatile("push %0; popfq" ::"r"(irq_flags) : "memory");
      return current_task->rsp;
    }

    // R2: affinity-aware selection among non-idle READY tasks at the highest
    // level
    if (highest_level >= 0) {
      next_task =
          sched_best_ready(this_core, current_task->next, highest_level);

      // Refill quanta if all non-idle tasks at this level exhausted theirs
      if (next_task && next_task->slice_remaining == 0) {
        t = current_task->next;
        do {
          if (t->state == TASK_READY && t->priority > 0 &&
              t->mlfq_level == highest_level)
            t->slice_remaining = t->time_slice;
          t = t->next;
        } while (t != current_task->next);
        if (current_task->priority > 0 &&
            current_task->mlfq_level == highest_level &&
            current_task->state == TASK_RUNNING)
          current_task->slice_remaining = current_task->time_slice;
      }
    }

    // Fallback:
    if (!next_task) {
      if (current_task->state == TASK_RUNNING && current_task->priority > 0 &&
          !is_yield) {
        // Current non-idle task continues running if not yielding
        next_task = current_task;
      } else {
        // Try to find any ready task across all levels (sched_best_ready
        // prefers non-idle)
        next_task = sched_best_ready(this_core, current_task->next, -1);
        if (!next_task) {
          next_task = current_task;
        }
      }
    }
  } else {
    // --- Two-Tier Scheduling (FIFO / SJF / RR for batch; MLFQ for non-batch)
    // ---
    if (!is_yield) {
      if (current_task->slice_remaining > 0)
        current_task->slice_remaining--;

      if (current_task->slice_remaining == 0 &&
          current_task->state == TASK_RUNNING) {
        if (!current_task->is_batch) {
          if (current_task->priority > 0 && current_task->mlfq_level > 0)
            current_task->mlfq_level--;
          current_task->time_slice = mlfq_quantum(current_task->mlfq_level);
        }
      }
    }

    // Tier 1: Non-batch interactive/system tasks have absolute priority over
    // batch
    int highest_level = -1;
    task_t *t = current_task->next;
    do {
      if (!t->is_batch && t->state == TASK_READY && !t->on_cpu &&
          !task_is_running_on_any_core(t) && t->priority > 0 &&
          t->mlfq_level > highest_level)
        highest_level = t->mlfq_level;
      t = t->next;
    } while (t != current_task->next);

    if (highest_level >= 0) {
      if (!is_yield && !current_task->is_batch &&
          current_task->state == TASK_RUNNING && current_task->priority > 0 &&
          current_task->slice_remaining > 0 &&
          current_task->mlfq_level >= highest_level) {
        spinlock_release(&task_queue_lock);
        if (reap_candidate)
          task_destroy_unlinked(reap_candidate);
        __asm__ volatile("push %0; popfq" ::"r"(irq_flags) : "memory");
        return current_task->rsp;
      }

      next_task =
          sched_best_ready(this_core, current_task->next, highest_level);

      if (next_task && next_task->slice_remaining == 0) {
        t = current_task->next;
        do {
          if (!t->is_batch && t->state == TASK_READY && t->priority > 0 &&
              t->mlfq_level == highest_level)
            t->slice_remaining = t->time_slice;
          t = t->next;
        } while (t != current_task->next);
        if (!current_task->is_batch && current_task->priority > 0 &&
            current_task->mlfq_level == highest_level &&
            current_task->state == TASK_RUNNING)
          current_task->slice_remaining = current_task->time_slice;
      }
    } else if (!current_task->is_batch && current_task->state == TASK_RUNNING &&
               current_task->priority > 0 &&
               current_task->slice_remaining > 0 && !is_yield) {
      next_task = current_task;
    } else {
      // Tier 2: Batch jobs scheduled via active policy (FIFO / SJF / RR)
      next_task = sched_pick_batch(current_task, is_yield);

      // Tier 3: If no batch task ready either, fallback
      if (!next_task) {
        if (current_task->state == TASK_RUNNING && !is_yield) {
          next_task = current_task;
        } else {
          t = current_task->next;
          do {
            if (t->state == TASK_READY && !t->on_cpu &&
                !task_is_running_on_any_core(t)) {
              next_task = t;
              break;
            }
            t = t->next;
          } while (t != current_task->next);
          if (!next_task)
            next_task = current_task;
        }
      }
    }
  }

  // Stamp start time on first dispatch of a batch task
  if (next_task && next_task->is_batch && next_task->sched_start_ms == 0) {
    extern uint64_t get_timer_ms_hires();
    next_task->sched_start_ms = get_timer_ms_hires();
    sched_stat_record_start(next_task->id, next_task->sched_start_ms);
  }

  if (next_task && next_task != current_task) {
    // Protect outgoing kernel stack until next switch on this_core completes
    __atomic_store_n(&from_task->on_cpu, 1, __ATOMIC_RELEASE);
    cpu_cores[this_core].prev_task = from_task;

    if (current_task->state == TASK_RUNNING) {
      current_task->state = TASK_READY;
    }

    current_task = next_task;
    current_task->state = TASK_RUNNING;

    if (current_task->priority > 0 && current_task->last_cpu >= 0 && current_task->last_cpu != this_core) {
      sched_note_migration(current_task->last_cpu, this_core);
    }
    current_task->last_cpu = this_core;

    cpu_cores[this_core].current_task = current_task;

    extern void tss_set_stack_cpu(int cpu_num, uint64_t rsp0);
    tss_set_stack_cpu(this_core, current_task->stack_base + 128 * 1024);
    cpu_state[this_core].kernel_stack = current_task->stack_base + 128 * 1024;

    if (current_task->pagedir) {
      switch_page_directory(current_task->pagedir);
    }
  } else if (current_task) {
    current_task->last_cpu = this_core;
  }

  if (current_task->slice_remaining == 0) {
    if (current_task->is_batch &&
        (g_sched_policy == SCHED_RR || g_sched_policy == SCHED_LOTTERY ||
         g_sched_policy == SCHED_STRIDE)) {
      current_task->slice_remaining = RR_QUANTUM_TICKS;
    } else {
      current_task->slice_remaining = current_task->time_slice;
    }
  }

  wrmsr(0xC0000100, current_task->fs_base); // Restore FS_BASE
  spinlock_release(&task_queue_lock);

  if (reap_candidate) {
    task_destroy_unlinked(reap_candidate);
  }

  uint64_t ret_rsp = (current_task && current_task->rsp != 0) ? current_task->rsp : current_rsp;
  __asm__ volatile("push %0; popfq" ::"r"(irq_flags) : "memory");
  return ret_rsp;
}

uint64_t task_switch(uint64_t current_rsp) {
  return task_switch_internal(current_rsp, 0);
}

uint64_t task_yield(uint64_t current_rsp) {
  return task_switch_internal(current_rsp, 1);
}

// Phase 4: Jump to User Mode
void jump_to_user_mode(uint64_t rip) {
  // 64-bit iretq stack frame:
  // [SS] [RSP] [RFLAGS] [CS] [RIP]

  __asm__ volatile(
      "cli\n"
      "mov $0x23, %%ax\n" // User Data Segment (0x23 assumes DS=0x20|3)
      "mov %%ax, %%ds\n"
      "mov %%ax, %%es\n"
      "mov %%ax, %%fs\n"
      "mov %%ax, %%gs\n"
      "pushq $0x23\n"       // SS
      "pushq $0x7FFFFFF0\n" // RSP (test stack top)
      "pushfq\n"            // RFLAGS
      "popq %%rax\n"
      "orq $0x200, %%rax\n"
      "pushq %%rax\n"
      "pushq $0x1B\n" // CS (User Code = 0x18 | 3)
      "pushq %0\n"    // RIP
      "iretq\n"
      :
      : "r"(rip)
      : "rax");
}

task_t *create_user_process(const char *name, void *entry) {
  task_t *t = (task_t *)kmalloc(sizeof(task_t));
  if (!t)
    return 0;
  memset(t, 0, sizeof(task_t));

  t->id = atomic_fetch_inc(&next_pid);
  strcpy(t->name, (char *)name);
  t->state = TASK_READY;
  t->home_cpu = (int8_t)get_core_id();
  t->last_cpu = -1;
  t->is_user = 1;

  // 1. Create Address Space
  t->pagedir = paging_create_user_address_space();

  // 2. Allocate and Map User Stack (at 0x70000000, 64KB)
  uint64_t stack_vaddr = 0x70000000;
  uint32_t stack_phys = frame_alloc_contig(16);
  void *stack_ptr = (void *)(uintptr_t)stack_phys;
  for (int i = 0; i < 16; i++) {
    paging_map_user_page(t->pagedir, stack_vaddr + i * 4096,
                         stack_phys + i * 4096, 0x7); // User, RW, Present
  }
  t->user_stack_base = (uint64_t)stack_ptr;
  t->user_rsp = stack_vaddr + 65536;

  // 3. Allocate Kernel Stack for this task (interrupted state)
  uint32_t kstack_size = 128 * 1024;
  uint64_t kstack_phys = (uint64_t)kmalloc(kstack_size + 16);
  uint64_t rsp = (kstack_phys + kstack_size + 15) & ~0xF;

  // Write guard canary at kernel stack base
  task_init_stack_guard(t, kstack_phys, kstack_size);

  // 4. Set up initial stack state for the ASM stub to restore (iretq frame)
  rsp -= sizeof(registers_t);
  registers_t *regs = (registers_t *)rsp;
  memset(regs, 0, sizeof(registers_t));

  regs->rip = (uint64_t)entry;
  regs->cs = 0x1B;      // User Code
  regs->ss = 0x23;      // User Data
  regs->rflags = 0x202; // IF set
  regs->rsp = t->user_rsp;

  t->rsp = rsp;
  t->priority = 1;
  t->mlfq_level = 1;
  t->time_slice = mlfq_quantum(1);
  t->slice_remaining = t->time_slice;
  t->cpu_ticks = 0;
  t->cpu_usage_percent = 0;

  // Initialize FPU state for ISR restore
  uintptr_t fpu_area = (rsp - 512) & ~15;
  __asm__ volatile("fxsave (%0)" : : "r"(fpu_area) : "memory");

  t->uid = 1000; // User ID
  t->cwd[0] = '/';
  t->cwd[1] = '\0';
  t->is_thread = 0;
  t->tgid = t->id;
  t->clear_child_tid = 0;
  t->robust_list_head = 0;
  t->robust_list_len = 0;
  t->sigaltstack_sp = 0;
  t->sigaltstack_size = 0;
  t->sigaltstack_flags = 2; // SS_DISABLE
  wait_queue_init(&t->children_wait);
  global_tasks[t->id] = t;

  t->files_tab = vfs_files_alloc();
  vfs_init_task_fds(t->files_tab);

  return t;
}

int task_fork(registers_t *regs) {
  uint64_t rflags;
  __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags));
  task_t *parent = get_current();

  // 1. Deep copy page directory
  pml4_table_t *child_pml4 = copy_page_directory(parent->pagedir);

  // 2. Create new task structure
  task_t *child = (task_t *)kmalloc(sizeof(task_t));
  memset(child, 0, sizeof(task_t));
  child->id = atomic_fetch_inc(&next_pid);
  strcpy(child->name, parent->name);
  strcat(child->name, "_child");
  child->pagedir = child_pml4;
  child->state = TASK_READY;
  child->home_cpu = (int8_t)get_core_id();
  child->last_cpu = -1;
  child->priority = parent->priority;
  child->mlfq_level = parent->mlfq_level;
  child->time_slice = mlfq_quantum(child->mlfq_level);
  child->slice_remaining = child->time_slice;
  child->is_batch = parent->is_batch;
  child->sched_length = parent->sched_length;
  child->sched_arrival_ms = parent->sched_arrival_ms;
  child->sched_start_ms = 0;
  child->sched_finish_ms = 0;
  child->tickets = parent->tickets;
  child->stride = 0;
  child->pass = 0;
  child->is_user = parent->is_user;
  child->user_stack_base = parent->user_stack_base;
  child->user_rsp = parent->user_rsp;
  child->uid = parent->uid;
  child->gid = parent->gid;
  child->cpu_ticks = 0;
  child->cpu_usage_percent = 0;
  child->fs_base = parent->fs_base;
  strncpy(child->cwd, parent->cwd, sizeof(child->cwd) - 1);
  child->cwd[sizeof(child->cwd) - 1] = '\0';
  child->is_linux_process = parent->is_linux_process;
  child->linux_brk_end = parent->linux_brk_end;
  child->linux_mmap_end = parent->linux_mmap_end;
  child->sigaltstack_sp = parent->sigaltstack_sp;
  child->sigaltstack_size = parent->sigaltstack_size;
  child->sigaltstack_flags = parent->sigaltstack_flags;
  child->sig_blocked = parent->sig_blocked;
  child->sig_pending =
      0; // Signals pending for parent are NOT pending for child (POSIX)
  child->default_sigrestorer = parent->default_sigrestorer;
  memcpy(child->sigactions, parent->sigactions, sizeof(child->sigactions));
  memset(child->siginfo_pending, 0, sizeof(child->siginfo_pending));
  child->is_thread = 0;
  child->tgid = child->id;
  child->sandbox_enabled = parent->sandbox_enabled;
  child->sandbox_no_new_privs = parent->sandbox_no_new_privs;
  child->sandbox_mask_active = parent->sandbox_mask_active;
  child->sandbox_cbpf_len = parent->sandbox_cbpf_len;
  memcpy(child->sandbox_linux_mask, parent->sandbox_linux_mask, sizeof(child->sandbox_linux_mask));
  memcpy(child->sandbox_native_mask, parent->sandbox_native_mask, sizeof(child->sandbox_native_mask));
  memcpy(child->sandbox_cbpf, parent->sandbox_cbpf, sizeof(child->sandbox_cbpf));
  child->vma_count = 0;
  for (int i = 0; i < parent->vma_count; i++) {
    if (parent->vmas[i].flags & VMA_DONTFORK) {
      vm_unmap_range(child_pml4, parent->vmas[i].start, parent->vmas[i].len);
      continue;
    }
    child->vmas[child->vma_count++] = parent->vmas[i];
  }
  wait_queue_init(&child->children_wait);
  global_tasks[child->id] = child;

  child->files_tab = vfs_files_dup(parent->files_tab);

  // 3. Duplicate Kernel Stack (128 KB) using live syscall regs (Linux
  // copy_thread pattern)
  uint32_t kstack_size = 128 * 1024;
  uint64_t kstack_phys = (uint64_t)kmalloc(kstack_size + 16);
  if (!kstack_phys) {
    kfree(child);
    __asm__ volatile("push %0; popfq" ::"r"(rflags));
    return -12; // -ENOMEM
  }
  task_init_stack_guard(child, kstack_phys, kstack_size);

  uint64_t rsp = (kstack_phys + kstack_size + 15) & ~0xF;
  rsp -= sizeof(registers_t);
  registers_t *child_regs = (registers_t *)rsp;

  if (regs) {
    memcpy(child_regs, regs, sizeof(registers_t));
  } else {
    memset(child_regs, 0, sizeof(registers_t));
  }
  child_regs->rax = 0; // Return 0 in child
  child->rsp = rsp;

  child->parent = parent;
  child->exit_code = 0;
  child->waited = 0;

  // 5. Link to queue
  spinlock_acquire(&task_queue_lock);
  task_t *cur_fork = get_current();
  child->next = cur_fork->next;
  cur_fork->next = child;
  spinlock_release(&task_queue_lock);

  __asm__ volatile("push %0; popfq" ::"r"(rflags));
  return child->id; // Return child PID in parent
}

int task_clone_thread(registers_t *regs, uint64_t flags, uint64_t child_stack,
                      uint64_t ptid, uint64_t ctid, uint64_t new_tls) {
  uint64_t rflags;
  __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags));
  task_t *parent = get_current();
  if (!parent) {
    __asm__ volatile("push %0; popfq" ::"r"(rflags));
    return -1;
  }

  // Allocate new task structure
  task_t *child = (task_t *)kmalloc(sizeof(task_t));
  if (!child) {
    __asm__ volatile("push %0; popfq" ::"r"(rflags));
    return -1;
  }
  memset(child, 0, sizeof(task_t));
  child->id = atomic_fetch_inc(&next_pid);
  strcpy(child->name, parent->name);
  strcat(child->name, "_thrd");

  if (flags & 0x100) { // CLONE_VM
    child->pagedir = parent->pagedir;
    child->is_thread = 1;
    child->tgid = parent->is_thread ? parent->tgid : parent->id;
  } else {
    child->pagedir = copy_page_directory(parent->pagedir);
    child->is_thread = 0;
    child->tgid = child->id;
  }

  child->state = TASK_READY;
  child->home_cpu = (int8_t)get_core_id();
  child->last_cpu = -1;
  child->priority = parent->priority;
  child->mlfq_level = parent->mlfq_level;
  child->time_slice = mlfq_quantum(child->mlfq_level);
  child->slice_remaining = child->time_slice;
  child->is_batch = parent->is_batch;
  child->sched_length = parent->sched_length;
  child->sched_arrival_ms = parent->sched_arrival_ms;
  child->sched_start_ms = 0;
  child->sched_finish_ms = 0;
  child->tickets = parent->tickets;
  child->stride = 0;
  child->pass = 0;
  child->is_user = parent->is_user;
  child->user_stack_base = parent->user_stack_base;
  child->user_rsp = child_stack ? child_stack : parent->user_rsp;
  child->uid = parent->uid;
  child->gid = parent->gid;
  child->cpu_ticks = 0;
  child->cpu_usage_percent = 0;

  if (flags & 0x80000) { // CLONE_SETTLS
    child->fs_base = new_tls;
  } else {
    child->fs_base = parent->fs_base;
  }

  strncpy(child->cwd, parent->cwd, sizeof(child->cwd) - 1);
  child->cwd[sizeof(child->cwd) - 1] = '\0';
  child->is_linux_process = parent->is_linux_process;
  child->linux_brk_end = parent->linux_brk_end;
  child->linux_mmap_end = parent->linux_mmap_end;
  child->sandbox_enabled = parent->sandbox_enabled;
  child->sandbox_no_new_privs = parent->sandbox_no_new_privs;
  child->sandbox_mask_active = parent->sandbox_mask_active;
  child->sandbox_cbpf_len = parent->sandbox_cbpf_len;
  memcpy(child->sandbox_linux_mask, parent->sandbox_linux_mask, sizeof(child->sandbox_linux_mask));
  memcpy(child->sandbox_native_mask, parent->sandbox_native_mask, sizeof(child->sandbox_native_mask));
  memcpy(child->sandbox_cbpf, parent->sandbox_cbpf, sizeof(child->sandbox_cbpf));
  child->parent = parent;
  if (!(flags &
        0x100)) { // Not CLONE_VM: separate address space, strip DONTFORK
    child->vma_count = 0;
    for (int i = 0; i < parent->vma_count; i++) {
      if (parent->vmas[i].flags & VMA_DONTFORK) {
        vm_unmap_range(child->pagedir, parent->vmas[i].start,
                       parent->vmas[i].len);
        continue;
      }
      child->vmas[child->vma_count++] = parent->vmas[i];
    }
  } else {
    child->vma_count = parent->vma_count;
    memcpy(child->vmas, parent->vmas, sizeof(child->vmas));
  }
  wait_queue_init(&child->children_wait);
  global_tasks[child->id] = child;

  if (flags & 0x400) { // CLONE_FILES: share descriptor table across threads
    if (!parent->files_tab) {
      parent->files_tab = vfs_files_alloc();
    }
    child->files_tab = vfs_files_retain(parent->files_tab);
  } else {
    child->files_tab = vfs_files_dup(parent->files_tab);
  }

  extern int is_user_range(const void *addr, size_t len);
  child->clear_child_tid = 0;
  child->robust_list_head = 0;
  child->robust_list_len = 0;
  child->sigaltstack_sp = 0;
  child->sigaltstack_size = 0;
  child->sigaltstack_flags = 2; // SS_DISABLE
  if (flags & 0x200000) {       // CLONE_CHILD_CLEARTID
    child->clear_child_tid = ctid;
  }
  if ((flags & 0x1000000) && ctid &&
      is_user_range((void *)ctid, sizeof(int))) { // CLONE_CHILD_SETTID
    int *c_tidptr = (int *)ctid;
    *c_tidptr = child->id;
  }
  if ((flags & 0x100000) && ptid &&
      is_user_range((void *)ptid, sizeof(int))) { // CLONE_PARENT_SETTID
    int *p_tidptr = (int *)ptid;
    *p_tidptr = child->id;
  }

  // Allocate fresh kernel stack for child (128 KB)
  uint32_t kstack_size = 128 * 1024;
  uint64_t kstack_phys = (uint64_t)kmalloc(kstack_size + 16);
  if (!kstack_phys) {
    kfree(child);
    __asm__ volatile("push %0; popfq" ::"r"(rflags));
    return -1;
  }
  task_init_stack_guard(child, kstack_phys, kstack_size);

  uint64_t rsp = (kstack_phys + kstack_size + 15) & ~0xF;
  rsp -= sizeof(registers_t);
  registers_t *child_regs = (registers_t *)rsp;

  if (regs) {
    memcpy(child_regs, regs, sizeof(registers_t));
  } else {
    memset(child_regs, 0, sizeof(registers_t));
  }

  child_regs->rax = 0; // Child returns 0 from clone
  if (child_stack) {
    child_regs->rsp = child_stack;
  }
  child_regs->cs = 0x1B;
  child_regs->ss = 0x23;
  if ((child_regs->rflags & 0x200) == 0) {
    child_regs->rflags |= 0x200; // IF set
  }

  child->rsp = rsp;
  child->parent = parent;
  child->exit_code = 0;
  child->waited = 0;

  // Initialize FPU state for ISR restore
  uintptr_t fpu_area = (rsp - 512) & ~15;
  __asm__ volatile("fxsave (%0)" : : "r"(fpu_area) : "memory");

  // Link child into runqueue
  spinlock_acquire(&task_queue_lock);
  task_t *cur_clone = get_current();
  child->next = cur_clone->next;
  cur_clone->next = child;
  spinlock_release(&task_queue_lock);

  __asm__ volatile("push %0; popfq" ::"r"(rflags));
  return child->id; // Return child TID in parent
}

void task_set_priority(int pid, int priority) {
  uint64_t rflags;
  __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags));
  task_t *t = task_queue;
  if (!t) {
    __asm__ volatile("push %0; popfq" ::"r"(rflags));
    return;
  }
  do {
    if (t->id == pid) {
      t->priority = priority;
      t->mlfq_level = priority; // Reset to new ceiling
      t->time_slice = mlfq_quantum(priority);
      t->slice_remaining = t->time_slice;
      break;
    }
    t = t->next;
  } while (t != task_queue);
  __asm__ volatile("push %0; popfq" ::"r"(rflags));
}

void exit(int exit_code) {
  task_t *cur_exit = get_current();
  if (cur_exit) {
    if (cur_exit->clear_child_tid) {
      extern int is_user_range(const void *addr, size_t len);
      if (is_user_range((void *)cur_exit->clear_child_tid, sizeof(int))) {
        *(int *)cur_exit->clear_child_tid = 0;
        extern int futex_wake(uint64_t uaddr, int count);
        futex_wake((uint64_t)cur_exit->clear_child_tid, 1);
      }
    }
    if (cur_exit->robust_list_head) {
      extern void futex_exit_robust_list(task_t *t);
      futex_exit_robust_list(cur_exit);
    }
    vfs_files_put(cur_exit->files_tab);
    cur_exit->files_tab = 0;
    if (!cur_exit->is_thread) {
      extern void lwip_close_all_for_pid(int pid);
      lwip_close_all_for_pid(cur_exit->id);
      extern void ac97_release_capture(int pid);
      ac97_release_capture(cur_exit->id);
      extern void wm_cleanup_task(task_t *t);
      wm_cleanup_task(cur_exit);
    }

    uint64_t rflags;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags));
    spinlock_acquire(&task_queue_lock);

    sleep_queue_remove_locked(cur_exit);
    cur_exit->wakeup_time_ns = 0;
    cur_exit->wakeup_time_ms = 0;
    cur_exit->exit_code = exit_code;
    cur_exit->state = TASK_ZOMBIE;
    cur_exit->waited = 0;

    if (cur_exit->is_batch) {
      extern uint64_t get_timer_ms_hires();
      cur_exit->sched_finish_ms = get_timer_ms_hires();
      sched_stat_record_finish(cur_exit->id, cur_exit->sched_finish_ms);
    }

    // Notify parent via SIGCHLD (lock already held!) and wake children_wait
    if (cur_exit->parent) {
      cur_exit->parent->sig_pending |= (1ULL << (SIGCHLD - 1));
      sleep_queue_remove_locked(cur_exit->parent);
      task_wake_locked(&cur_exit->parent->children_wait);
    }

    // Reparent any children of cur_exit to 0
    if (task_queue) {
      task_t *u = task_queue;
      do {
        if (u->parent == cur_exit) {
          u->parent = 0;
        }
        u = u->next;
      } while (u != task_queue);
    }

    spinlock_release(&task_queue_lock);
    __asm__ volatile("push %0; popfq" ::"r"(rflags));

    print_serial(" [TASK EXIT: ");
    print_serial(cur_exit->name);
    print_serial("] ");
  }

  // Force a switch immediately
  __asm__ volatile("int $49");

  while (1)
    __asm__ volatile("hlt");
}

void task_kill(int pid) {
  task_t *cur_kill = get_current();
  uint64_t rflags;
  __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags));
  spinlock_acquire(&task_queue_lock);
  task_t *t = task_queue;
  if (!t) {
    spinlock_release(&task_queue_lock);
    __asm__ volatile("push %0; popfq" ::"r"(rflags));
    return;
  }

  do {
    if (t->id == pid) {
      if (t == cur_kill) {
        spinlock_release(&task_queue_lock);
        __asm__ volatile("push %0; popfq" ::"r"(rflags));
        exit(-1);
        return;
      }
      vfs_files_put(t->files_tab);
      t->files_tab = 0;
      if (!t->is_thread) {
        extern void lwip_close_all_for_pid(int pid);
        lwip_close_all_for_pid(t->id);
        extern void ac97_release_capture(int pid);
        ac97_release_capture(t->id);
      }

      t->exit_code = -1;
      t->state = TASK_ZOMBIE;
      t->waited = 0;

      if (t->parent) {
        task_wake_locked(&t->parent->children_wait);
      }

      // Reparent any children of t to 0
      task_t *u = task_queue;
      do {
        if (u->parent == t) {
          u->parent = 0;
        }
        u = u->next;
      } while (u != task_queue);

      print_serial(" [TASK KILLED: ");
      print_serial(t->name);
      print_serial("] ");
      break;
    }
    t = t->next;
  } while (t != task_queue);
  spinlock_release(&task_queue_lock);
  __asm__ volatile("push %0; popfq" ::"r"(rflags));
}

#include "elf.h"

int task_execve(const char *path, char *const argv[], char *const envp[],
                registers_t *regs) {
  task_t *t = get_current();
  if (!path || !t)
    return -14; // -EFAULT

  // 0. Pre-validate target file and ELF header BEFORE destroying caller address
  // space!
  int chk_fd = vfs_open(path, O_RDONLY);
  if (chk_fd < 0) {
    return -2; // -ENOENT
  }
  elf64_header_t chk_hdr;
  int chk_rd = vfs_read(chk_fd, (uint8_t *)&chk_hdr, sizeof(elf64_header_t));
  vfs_close(chk_fd);
  if (chk_rd != (int)sizeof(elf64_header_t) ||
      *(uint32_t *)chk_hdr.e_ident != ELF_MAGIC) {
    return -8; // -ENOEXEC
  }

// Snapshot argv/envp before switching pagedir into kernel staging buffers
#define MAX_EXEC_ARGS 64
#define MAX_EXEC_ARG_LEN 256
  char *staged_argv[MAX_EXEC_ARGS + 1];
  char *staged_envp[MAX_EXEC_ARGS + 1];
  int argc = 0;
  int envc = 0;

  if (argv) {
    while (argc < MAX_EXEC_ARGS && argv[argc]) {
      char *arg = argv[argc];
      int len = strlen(arg);
      if (len >= MAX_EXEC_ARG_LEN)
        len = MAX_EXEC_ARG_LEN - 1;
      staged_argv[argc] = (char *)kmalloc(len + 1);
      if (staged_argv[argc]) {
        memcpy(staged_argv[argc], arg, len);
        staged_argv[argc][len] = '\0';
      }
      argc++;
    }
  }
  if (argc == 0) {
    int len = strlen(path);
    if (len >= MAX_EXEC_ARG_LEN)
      len = MAX_EXEC_ARG_LEN - 1;
    staged_argv[0] = (char *)kmalloc(len + 1);
    if (staged_argv[0]) {
      memcpy(staged_argv[0], path, len);
      staged_argv[0][len] = '\0';
    }
    argc = 1;
  }
  staged_argv[argc] = 0;

  if (envp) {
    while (envc < MAX_EXEC_ARGS && envp[envc]) {
      char *env = envp[envc];
      int len = strlen(env);
      if (len >= MAX_EXEC_ARG_LEN)
        len = MAX_EXEC_ARG_LEN - 1;
      staged_envp[envc] = (char *)kmalloc(len + 1);
      if (staged_envp[envc]) {
        memcpy(staged_envp[envc], env, len);
        staged_envp[envc][len] = '\0';
      }
      envc++;
    }
  }
  staged_envp[envc] = 0;

  // 1. Clear current user address space
  pml4_table_t *old_pml4 = t->pagedir;
  t->pagedir = paging_create_user_address_space();
  t->vma_count = 0;
  switch_page_directory(t->pagedir);

  // 2. Allocate user stack BEFORE loading ELF (elf_load_into_process sets it
  // up)
  uint64_t stack_vaddr = 0x70000000;
  uint32_t stack_phys = frame_alloc_contig(16);
  void *stack_ptr = (void *)(uintptr_t)stack_phys;
  for (int i = 0; i < 16; i++) {
    paging_map_user_page(t->pagedir, stack_vaddr + i * 4096,
                         stack_phys + i * 4096, 0x7); // User, RW, Present
  }
  t->user_stack_base = (uint64_t)stack_ptr;
  t->user_rsp = stack_vaddr + 65536;

  // 3. Load the new ELF with staged args
  if (!elf_load_into_process(t, path, staged_argv, staged_envp)) {
    print_serial("EXECVE: Failed to load ");
    print_serial(path);
    print_serial("\n");
    paging_free_address_space(t->pagedir);
    t->pagedir = old_pml4;
    switch_page_directory(old_pml4);
    for (int i = 0; i < argc; i++)
      if (staged_argv[i])
        kfree(staged_argv[i]);
    for (int i = 0; i < envc; i++)
      if (staged_envp[i])
        kfree(staged_envp[i]);
    return -1;
  }

  // Free staging memory
  for (int i = 0; i < argc; i++)
    if (staged_argv[i])
      kfree(staged_argv[i]);
  for (int i = 0; i < envc; i++)
    if (staged_envp[i])
      kfree(staged_envp[i]);

  // Clean old address space if it wasn't kernel
  extern pml4_table_t *kernel_pml4;
  if (old_pml4 && old_pml4 != kernel_pml4) {
    paging_free_address_space(old_pml4);
  }

  // 4. Set up user-mode iret frame
  regs->rip = t->rip;
  regs->rsp = t->user_rsp;
  regs->cs = 0x1B;      // User code selector
  regs->ss = 0x23;      // User data selector
  regs->rflags = 0x202; // IF set
  regs->rax = regs->rbx = regs->rcx = regs->rdx = 0;
  regs->rsi = regs->rdi = regs->rbp = 0;
  regs->r8 = regs->r9 = regs->r10 = regs->r11 = 0;
  regs->r12 = regs->r13 = regs->r14 = regs->r15 = 0;
  t->is_user = 1;

  // Reset custom signal handlers to SIG_DFL and clear sigaltstack (POSIX
  // execve)
  for (int i = 0; i < LINUX_NSIG; i++) {
    if (t->sigactions[i].sa_handler > 1) {
      t->sigactions[i].sa_handler = 0;
      t->sigactions[i].sa_flags = 0;
      t->sigactions[i].sa_restorer = 0;
      t->sigactions[i].sa_mask = 0;
    }
  }
  t->sigaltstack_sp = 0;
  t->sigaltstack_size = 0;
  t->sigaltstack_flags = 2; // SS_DISABLE

  // Unshare shared FD table before closing FD_CLOEXEC FDs (POSIX execve)
  vfs_files_unshare();
  vfs_files_close_cloexec();

  // Update task name
  strncpy(t->name, path, sizeof(t->name) - 1);
  t->name[sizeof(t->name) - 1] = '\0';

  return 0;
}

static int spawn_user_program_ex(const char *path, char *const argv[],
                                 char *const envp[], int is_batch, int length,
                                 int tickets) {
  int fd = vfs_open(path, O_RDONLY);
  if (fd < 0)
    return -1;

  elf64_header_t header;
  if (vfs_read(fd, (uint8_t *)&header, sizeof(elf64_header_t)) !=
          sizeof(elf64_header_t) ||
      *(uint32_t *)header.e_ident != ELF_MAGIC) {
    vfs_close(fd);
    return -1;
  }
  vfs_close(fd);

  task_t *parent = get_current();
  task_t *child = create_user_process(path, (void *)(uintptr_t)header.e_entry);
  if (!child)
    return -1;

  child->parent = parent;
  if (parent) {
    child->uid = parent->uid;
    child->gid = parent->gid;
    child->sandbox_enabled = parent->sandbox_enabled;
    child->sandbox_no_new_privs = parent->sandbox_no_new_privs;
    memcpy(child->sandbox_linux_mask, parent->sandbox_linux_mask, sizeof(child->sandbox_linux_mask));
    memcpy(child->sandbox_native_mask, parent->sandbox_native_mask, sizeof(child->sandbox_native_mask));
  }
  if (parent && parent->files_tab) {
    strncpy(child->cwd, parent->cwd, sizeof(child->cwd) - 1);
    child->cwd[sizeof(child->cwd) - 1] = '\0';
    vfs_files_put(child->files_tab);
    child->files_tab = vfs_files_dup(parent->files_tab);
  } else if (parent) {
    strncpy(child->cwd, parent->cwd, sizeof(child->cwd) - 1);
    child->cwd[sizeof(child->cwd) - 1] = '\0';
  }
  vfs_init_task_fds(child->files_tab);

  child->is_batch = is_batch;
  child->sched_length = length;
  if (is_batch) {
    extern uint64_t get_timer_ms_hires();
    child->sched_arrival_ms = get_timer_ms_hires();
    child->sched_start_ms = 0;
    child->sched_finish_ms = 0;
    child->tickets = tickets > 0 ? tickets : 1;
    child->stride = 0;
    child->pass = 0;
    if (g_sched_policy == SCHED_RR || g_sched_policy == SCHED_LOTTERY ||
        g_sched_policy == SCHED_STRIDE) {
      child->time_slice = RR_QUANTUM_TICKS;
      child->slice_remaining = RR_QUANTUM_TICKS;
    }
    sched_stat_record_spawn(child->id, length, child->sched_arrival_ms);
  }

  if (!elf_load_into_process(child, path, argv, envp)) {
    global_tasks[child->id] = 0;
    task_destroy_unlinked(child);
    return -1;
  }

  uint64_t rflags;
  __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags));
  spinlock_acquire(&task_queue_lock);
  if (parent) {
    child->next = parent->next;
    parent->next = child;
  } else if (task_queue) {
    child->next = task_queue->next;
    task_queue->next = child;
  }
  spinlock_release(&task_queue_lock);
  __asm__ volatile("push %0; popfq" ::"r"(rflags));

  return child->id;
}

int spawn_user_program(const char *path, char *const argv[],
                       char *const envp[]) {
  return spawn_user_program_ex(path, argv, envp, 0, 0, 0);
}

int spawn_user_program_batch(const char *path, char *const argv[],
                             char *const envp[], int length) {
  return spawn_user_program_ex(path, argv, envp, 1, length, 1);
}

int spawn_user_program_batch_share(const char *path, char *const argv[],
                                   char *const envp[], int length,
                                   int tickets) {
  return spawn_user_program_ex(path, argv, envp, 1, length, tickets);
}

task_t *get_task_by_pid(int pid) {
  if (!task_queue)
    return 0;
  task_t *t = task_queue;
  do {
    if (t->id == pid)
      return t;
    t = t->next;
  } while (t != task_queue);
  return 0;
}

int task_waitpid(int pid, int *status, int options) {
  task_t *self = get_current();
  if (!self)
    return -1;

  for (;;) {
    uint64_t rflags;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags));
    spinlock_acquire(&task_queue_lock);

    int matched_alive = 0;
    int matched_zombie_switching = 0;
    int matched_freed_pid = 0;
    task_t *reap_target = 0;

    if (task_queue) {
      task_t *t = task_queue;
      do {
        // Match condition: direct child of self, and matching pid (or any child
        // if pid <= 0)
        if (t->parent == self && (pid <= 0 || t->id == pid)) {
          if (t->state == TASK_ZOMBIE) {
            if (!t->on_cpu && !task_is_running_on_any_core(t)) {
              if (status) {
                if (t->exit_code >= 128 && t->exit_code < 192) {
                  *status = (t->exit_code - 128) & 0x7F; // WIFSIGNALED / WTERMSIG
                } else {
                  *status = (t->exit_code & 0xFF) << 8; // WIFEXITED / WEXITSTATUS
                }
              }
              t->waited = 1;
              matched_freed_pid = t->id;
              reap_target = t;
              task_unlink_zombie_locked(reap_target);
              break;
            } else {
              // Zombie already exited & fired children_wait wakeup, still switching off CPU
              matched_zombie_switching = 1;
            }
          } else {
            matched_alive++;
          }
        }
        t = t->next;
      } while (t != task_queue);
    }

    if (matched_freed_pid > 0) {
      spinlock_release(&task_queue_lock);
      __asm__ volatile("push %0; popfq" ::"r"(rflags));
      if (reap_target) {
        task_destroy_unlinked(reap_target);
      }
      return matched_freed_pid;
    }

    if (matched_zombie_switching && !(options & WNOHANG)) {
      // Do NOT sleep on children_wait: child already called task_wake_locked before switching off CPU
      spinlock_release(&task_queue_lock);
      __asm__ volatile("push %0; popfq" ::"r"(rflags));
      __asm__ volatile("pause");
      continue;
    }

    if (!matched_alive && !matched_zombie_switching) {
      // ESRCH / ECHILD: no matching children found
      spinlock_release(&task_queue_lock);
      __asm__ volatile("push %0; popfq" ::"r"(rflags));
      return -1;
    }

    if (options & WNOHANG) {
      // Child is still alive, return 0 for non-blocking wait
      spinlock_release(&task_queue_lock);
      __asm__ volatile("push %0; popfq" ::"r"(rflags));
      return 0;
    }

    if (self->is_linux_process) {
      uint64_t deliverable = self->sig_pending & ~self->sig_blocked;
      // Do not abort waitpid on default-ignored SIGCHLD
      if ((deliverable & ~(1ULL << (SIGCHLD - 1))) != 0) {
        spinlock_release(&task_queue_lock);
        __asm__ volatile("push %0; popfq" ::"r"(rflags));
        return -4; // -EINTR
      }
    }

    // Blocking wait: sleep on self->children_wait
    self->state = TASK_BLOCKED;

    int already_enqueued = 0;
    task_t *chk = self->children_wait.head;
    while (chk) {
      if (chk == self) {
        already_enqueued = 1;
        break;
      }
      chk = chk->wait_next;
    }

    if (!already_enqueued) {
      self->wait_next = 0;
      if (self->children_wait.tail) {
        self->children_wait.tail->wait_next = self;
      } else {
        self->children_wait.head = self;
      }
      self->children_wait.tail = self;
    }

    spinlock_release(&task_queue_lock);
    __asm__ volatile("push %0; popfq" ::"r"(rflags));

    // Yield CPU
    __asm__ volatile("int $49");
  }
}

task_t *get_task_by_name(const char *name) {
  if (!task_queue)
    return 0;
  task_t *t = task_queue;
  do {
    if (strcmp(t->name, name) == 0)
      return t;
    t = t->next;
  } while (t != task_queue);
  return 0;
}

// IPC Functions
int msg_send(int pid, msg_t *msg) {
  if (!msg)
    return -1;
  uint64_t rflags;
  __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags));

  task_t *target = get_task_by_pid(pid);
  if (!target) {
    __asm__ volatile("push %0; popfq" ::"r"(rflags));
    return -1;
  }

  msg_queue_t *q = &target->msg_queue;
  spinlock_irq_acquire(&q->lock);

  int next_head = (q->head + 1) % TASK_MSG_QUEUE_SIZE;
  if (next_head == q->tail) {
    // Queue full
    spinlock_irq_release(&q->lock);
    __asm__ volatile("push %0; popfq" ::"r"(rflags));
    return -1; // Or block? For now just drop
  }

  q->queue[q->head] = *msg;
  q->head = next_head;

  /* Wake the target if it was sleeping (waiting for messages)
     CRITICAL: Only wake if it's TASK_STOPPED.
     DO NOT wake if it's TASK_ZOMBIE (exiting/dead). */
  if (target->state == TASK_STOPPED) {
    target->state = TASK_READY;
  }

  spinlock_irq_release(&q->lock);
  __asm__ volatile("push %0; popfq" ::"r"(rflags));
  return 0;
}

int msg_send_to_name(const char *name, msg_t *msg) {
  task_t *t = get_task_by_name(name);
  if (!t)
    return -1;
  return msg_send(t->id, msg);
}

int msg_receive(msg_t *msg) {
  task_t *cur_recv = get_current();
  if (!cur_recv || !msg)
    return -1;

  msg_queue_t *q = &cur_recv->msg_queue;
  spinlock_irq_acquire(&q->lock);

  if (q->head == q->tail) {
    // Queue empty
    spinlock_irq_release(&q->lock);
    return 0; // Return 0 messages read
  }

  *msg = q->queue[q->tail];
  q->tail = (q->tail + 1) % TASK_MSG_QUEUE_SIZE;

  spinlock_irq_release(&q->lock);
  return 1; // 1 message read
}

int msg_peek(msg_t *msg) {
  task_t *cur_peek = get_current();
  if (!cur_peek || !msg)
    return -1;

  msg_queue_t *q = &cur_peek->msg_queue;
  spinlock_irq_acquire(&q->lock);

  if (q->head == q->tail) {
    // Queue empty
    spinlock_irq_release(&q->lock);
    return 0;
  }

  *msg = q->queue[q->tail];

  spinlock_irq_release(&q->lock);
  return 1;
}

// Check stack guard canary integrity for a given task
int task_check_stack(task_t *t) {
  if (!t || !t->stack_base)
    return -1;
  uint64_t *guard = (uint64_t *)t->stack_base;
  for (int i = 0; i < STACK_GUARD_SIZE / 8; i++) {
    if (guard[i] != STACK_GUARD_MAGIC) {
      print_serial("STACK OVERFLOW DETECTED in task '");
      print_serial(t->name);
      print_serial("'!\n");
      return 0; // Corrupted
    }
  }
  return 1; // OK
}

uint32_t task_get_uid(void) {
  task_t *cur = get_current();
  if (cur)
    return cur->uid;
  return 0;
}

uint32_t task_get_gid(void) {
  task_t *cur = get_current();
  if (cur)
    return cur->gid;
  return 0;
}

void task_set_uid(uint32_t uid) {
  task_t *cur = get_current();
  if (cur)
    cur->uid = uid;
}

void task_set_gid(uint32_t gid) {
  task_t *cur = get_current();
  if (cur)
    cur->gid = gid;
}

void update_cpu_stats(void) {
  uint64_t rflags;
  __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags));
  spinlock_acquire(&task_queue_lock);
  if (!task_queue) {
    spinlock_release(&task_queue_lock);
    __asm__ volatile("push %0; popfq" ::"r"(rflags));
    return;
  }
  uint64_t total_ticks = 0;
  task_t *t = task_queue;
  do {
    total_ticks += t->cpu_ticks;
    t = t->next;
  } while (t != task_queue);

  if (total_ticks == 0) {
    spinlock_release(&task_queue_lock);
    __asm__ volatile("push %0; popfq" ::"r"(rflags));
    return;
  }

  t = task_queue;
  do {
    int pct = (t->cpu_ticks * 100) / total_ticks;
    t->cpu_usage_percent = pct;
    t->cpu_ticks = 0; // reset for next window
    t = t->next;
  } while (t != task_queue);

  spinlock_release(&task_queue_lock);
  __asm__ volatile("push %0; popfq" ::"r"(rflags));
}

uint32_t get_idle_cpu_usage(void) {
  // Called from task context (sysmon) with interrupts enabled. Disable them
  // while holding the queue lock so a timer IRQ (which takes the same lock
  // via task_switch) cannot preempt us mid-walk and spin forever.
  uint64_t rflags;
  __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags));
  spinlock_acquire(&task_queue_lock);
  if (!task_queue) {
    spinlock_release(&task_queue_lock);
    __asm__ volatile("push %0; popfq" ::"r"(rflags));
    return 0;
  }
  uint32_t idle_sum = 0;
  task_t *t = task_queue;
  do {
    if (strcmp(t->name, "idle") == 0) {
      idle_sum += t->cpu_usage_percent;
    }
    t = t->next;
  } while (t != task_queue);
  spinlock_release(&task_queue_lock);
  __asm__ volatile("push %0; popfq" ::"r"(rflags));
  return idle_sum;
}

int task_sandbox_enable(task_t *t, const uint64_t *linux_mask,
                        const uint64_t *native_mask) {
  if (!t) return -1;
  if (!t->sandbox_mask_active) {
    if (linux_mask) {
      memcpy(t->sandbox_linux_mask, linux_mask, sizeof(t->sandbox_linux_mask));
    } else {
      memset(t->sandbox_linux_mask, 0, sizeof(t->sandbox_linux_mask));
    }
    if (native_mask) {
      memcpy(t->sandbox_native_mask, native_mask, sizeof(t->sandbox_native_mask));
    } else {
      memset(t->sandbox_native_mask, 0, sizeof(t->sandbox_native_mask));
    }
    t->sandbox_mask_active = 1;
    t->sandbox_enabled = 1;
  } else {
    // Monotonic one-way intersection: an enabled sandbox can only narrow further
    for (int i = 0; i < 8; i++) {
      t->sandbox_linux_mask[i] &= linux_mask ? linux_mask[i] : 0ULL;
    }
    for (int i = 0; i < 4; i++) {
      t->sandbox_native_mask[i] &= native_mask ? native_mask[i] : 0ULL;
    }
  }
  return 0;
}

typedef struct {
  int32_t nr;
  uint32_t arch;
  uint64_t instruction_pointer;
  uint64_t args[6];
} __attribute__((packed)) seccomp_data_t;

int task_sandbox_attach_cbpf(task_t *t, const seccomp_bpf_insn_t *insns,
                             uint16_t len) {
  if (!t || !insns || len == 0 || len > SECCOMP_MAX_BPF_INSNS) return -22;
  // Validate jump targets never escape program bounds (acyclic forward jumps only)
  for (uint16_t pc = 0; pc < len; pc++) {
    uint16_t c = insns[pc].code;
    if (c == 0x05 /* JMP|JA */) {
      if (pc + 1 + insns[pc].k >= len) return -22;
    } else if (c == 0x15 || c == 0x25 || c == 0x35 || c == 0x45) {
      if (pc + 1 + insns[pc].jt >= len || pc + 1 + insns[pc].jf >= len) {
        return -22;
      }
    }
  }
  memcpy(t->sandbox_cbpf, insns, (size_t)len * sizeof(seccomp_bpf_insn_t));
  t->sandbox_cbpf_len = len;
  t->sandbox_enabled = 1;
  return 0;
}

static uint32_t seccomp_run_cbpf(const seccomp_bpf_insn_t *prog, uint16_t len,
                                 const seccomp_data_t *sd) {
  uint32_t A = 0;
  const uint8_t *raw = (const uint8_t *)sd;
  for (uint16_t pc = 0; pc < len; pc++) {
    const seccomp_bpf_insn_t *in = &prog[pc];
    switch (in->code) {
    case 0x20: // BPF_LD | BPF_W | BPF_ABS
      if ((in->k & 3U) != 0 || in->k > sizeof(seccomp_data_t) - 4U) {
        return 0; // SECCOMP_RET_KILL on out-of-bounds load
      }
      memcpy(&A, raw + in->k, 4);
      break;
    case 0x44: // BPF_ALU | BPF_OR | BPF_K
      A |= in->k;
      break;
    case 0x54: // BPF_ALU | BPF_AND | BPF_K
      A &= in->k;
      break;
    case 0x05: // BPF_JMP | BPF_JA | BPF_K
      pc = (uint16_t)(pc + in->k);
      break;
    case 0x15: // BPF_JMP | BPF_JEQ | BPF_K
      pc = (uint16_t)(pc + ((A == in->k) ? in->jt : in->jf));
      break;
    case 0x25: // BPF_JMP | BPF_JGT | BPF_K
      pc = (uint16_t)(pc + ((A > in->k) ? in->jt : in->jf));
      break;
    case 0x35: // BPF_JMP | BPF_JGE | BPF_K
      pc = (uint16_t)(pc + ((A >= in->k) ? in->jt : in->jf));
      break;
    case 0x45: // BPF_JMP | BPF_JSET | BPF_K
      pc = (uint16_t)(pc + (((A & in->k) != 0) ? in->jt : in->jf));
      break;
    case 0x06: // BPF_RET | BPF_K
      return in->k;
    default:
      return 0; // Fail-closed kill/deny on unknown instruction
    }
  }
  return 0;
}

int64_t task_sandbox_eval_linux(task_t *t, registers_t *regs) {
  if (!t || !t->sandbox_enabled) return 0; // Allowed
  uint64_t nr = regs ? regs->rax : 0;

  if (t->sandbox_mask_active) {
    if (nr >= 512ULL ||
        (t->sandbox_linux_mask[nr >> 6] & (1ULL << (nr & 63U))) == 0ULL) {
      return -1; // -EPERM
    }
  }

  if (t->sandbox_cbpf_len > 0 && regs) {
    seccomp_data_t sd;
    sd.nr = (int32_t)nr;
    sd.arch = 0xC000003EU; // AUDIT_ARCH_X86_64
    sd.instruction_pointer = regs->rip;
    sd.args[0] = regs->rdi;
    sd.args[1] = regs->rsi;
    sd.args[2] = regs->rdx;
    sd.args[3] = regs->r10;
    sd.args[4] = regs->r8;
    sd.args[5] = regs->r9;

    uint32_t action = seccomp_run_cbpf(t->sandbox_cbpf, t->sandbox_cbpf_len, &sd);
    uint32_t cls = action & 0xFFFF0000U;
    if (cls == 0x7FFF0000U /* SECCOMP_RET_ALLOW */) {
      return 0;
    }
    if (cls == 0x00050000U /* SECCOMP_RET_ERRNO */) {
      uint32_t err = action & 0x0000FFFFU;
      return err ? -(int64_t)err : -1;
    }
    return -1; // KILL / TRAP -> fail closed
  }
  return 0;
}

int task_sandbox_check_linux(task_t *t, uint64_t nr) {
  if (!t || !t->sandbox_enabled) return 1;
  if (nr >= 512ULL) return 0;
  return (t->sandbox_linux_mask[nr >> 6] & (1ULL << (nr & 63U))) != 0ULL;
}

int task_sandbox_check_native(task_t *t, uint64_t nr) {
  if (!t || !t->sandbox_enabled) return 1;
  if (nr >= 256ULL) return 0; // Fail-closed on out-of-range syscall number
  return (t->sandbox_native_mask[nr >> 6] & (1ULL << (nr & 63U))) != 0ULL;
}
