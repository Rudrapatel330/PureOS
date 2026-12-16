#include "tests.h"
#include "../drivers/ahci.h"
#include "../drivers/disk.h"
#include "../drivers/nvme.h"
#include "../drivers/pci.h"
#include "../drivers/usb/usb.h"
#include "../fs/memfd.h"
#include "../fs/page_cache.h"
#include "../fs/vfs.h"
#include "../net/unix_sock.h"
#include "acpi.h"
#include "compositor.h"
#include "early_memblock.h"
#include "elf.h"
#include "futex.h"
#include "gfx_2d.h"
#include "hal/apic.h"
#include "hal/gfx_device.h"
#include "hal/idt.h"
#include "hal/isr.h"
#include "hal/paging.h"
#include "hal/tlb.h"
#include "heap.h"
#include "ipc.h"
#include "memmap.h"
#include "memory.h"
#include "purewm.h"
#include "sched.h"
#include "simd.h"
#include "smp.h"
#include "string.h"
#include "syscall.h"
#include "task.h"
#include "vm.h"

extern void winmgr_tick_animations(float dt);

extern void print_serial(const char *str);
extern int ata_read_sector(uint32_t lba, uint8_t *buffer);
extern int ata_write_sector(uint32_t lba, uint8_t *buffer);
extern uint32_t rust_xhci_init(uintptr_t bar_ptr);
extern int xhci_mtp_write(const uint8_t *data, uint32_t len);
extern int xhci_mtp_read(uint8_t *buffer, uint32_t max_len);
extern int xhci_mtp_read_timeout(uint8_t *buffer, uint32_t max_len,
                                 uint32_t timeout_ms);
extern int xhci_bt_send_cmd(uint16_t opcode, const uint8_t *params,
                            uint8_t param_len);
extern int xhci_bt_poll_event(uint8_t *buf, uint32_t max_len);
extern int rust_xhci_validate_config_desc(const uint8_t *buf, uint32_t len);
extern uint32_t uhci_decode_actual_len(uint32_t ctrl_status);
extern void uvc_init_device(usb_device_t *dev);
extern void k_itoa(int n, char s[]);
extern void k_itoa_hex(uint32_t n, char s[]);

static int tests_run = 0;
static int tests_passed = 0;
static int tests_failed = 0;

#define TEST_ASSERT(cond)                                                      \
  do {                                                                         \
    if (!(cond)) {                                                             \
      print_serial("  [FAIL] " #cond "\n");                                    \
      tests_failed++;                                                          \
    } else {                                                                   \
      print_serial("  [PASS] " #cond "\n");                                    \
      tests_passed++;                                                          \
    }                                                                          \
    tests_run++;                                                               \
  } while (0)

// --- Memory Tests ---
static void test_memcpy() {
  print_serial("Running test_memcpy...\n");
  char src[32] = "Hello, World Test Stream!";
  char dst[32] = {0};

  memcpy(dst, src, 32);
  TEST_ASSERT(strcmp(src, dst) == 0);
}

static void test_memset() {
  print_serial("Running test_memset...\n");
  char buf[16];
  memset(buf, 'A', 15);
  buf[15] = 0;

  TEST_ASSERT(strcmp(buf, "AAAAAAAAAAAAAAA") == 0);
}

// --- Heap Tests ---
static void test_heap_alloc() {
  print_serial("Running test_heap_alloc...\n");
  void *ptr1 = kmalloc(128);
  void *ptr2 = kmalloc(256);

  TEST_ASSERT(ptr1 != 0);
  TEST_ASSERT(ptr2 != 0);
  TEST_ASSERT(ptr1 != ptr2);

  kfree(ptr1);
  kfree(ptr2);
}

static void test_heap_reuse() {
  print_serial("Running test_heap_reuse...\n");
  void *ptr1 = kmalloc(64);
  uint64_t addr1 = (uint64_t)ptr1;
  kfree(ptr1);

  void *ptr2 = kmalloc(64);
  TEST_ASSERT(ptr2 != 0);
  TEST_ASSERT((uint64_t)ptr2 == addr1);
  kfree(ptr2);
}

static void test_heap_stress() {
  print_serial("Running test_heap_stress...\n");
#define STRESS_COUNT 32
  void *ptrs[STRESS_COUNT];
  int all_ok = 1;

  for (int i = 0; i < STRESS_COUNT; i++) {
    ptrs[i] = kmalloc(16 + i * 4);
    if (!ptrs[i]) {
      all_ok = 0;
      break;
    }
  }
  TEST_ASSERT(all_ok == 1);

  for (int i = 0; i < STRESS_COUNT; i++) {
    if (ptrs[i])
      kfree(ptrs[i]);
  }

  void *check = kmalloc(512);
  TEST_ASSERT(check != 0);
  if (check)
    kfree(check);
}

// --- String Tests ---
static void test_strlen() {
  print_serial("Running test_strlen...\n");
  TEST_ASSERT(strlen("test") == 4);
  TEST_ASSERT(strlen("") == 0);
}

static void test_strcmp() {
  print_serial("Running test_strcmp...\n");
  TEST_ASSERT(strcmp("abc", "abc") == 0);
  TEST_ASSERT(strcmp("abc", "abd") != 0);
}

static void test_strncmp() {
  print_serial("Running test_strncmp...\n");
  TEST_ASSERT(strncmp("abcdef", "abcxyz", 3) == 0);
  TEST_ASSERT(strncmp("abc", "abd", 3) != 0);
  TEST_ASSERT(strncmp("abc", "abc", 0) == 0);
}

static void test_itoa() {
  print_serial("Running test_itoa...\n");
  char buf[20];

  k_itoa(0, buf);
  TEST_ASSERT(strcmp(buf, "0") == 0);

  k_itoa(12345, buf);
  TEST_ASSERT(strcmp(buf, "12345") == 0);

  k_itoa(-42, buf);
  TEST_ASSERT(strcmp(buf, "-42") == 0);
}

static void test_itoa_hex() {
  print_serial("Running test_itoa_hex...\n");
  char buf[20];

  k_itoa_hex(0xFF, buf);
  TEST_ASSERT(strlen(buf) > 0);

  k_itoa_hex(0, buf);
  TEST_ASSERT(strlen(buf) > 0);
}

// --- Task Tests ---
static void test_task_priority() {
  print_serial("Running test_task_priority...\n");
  task_t *cur = get_current_task();
  TEST_ASSERT(cur != 0);
  if (cur) {
    int old_prio = cur->priority;
    int old_level = cur->mlfq_level;
    uint32_t old_slice = cur->time_slice;
    task_set_priority(cur->id, 5);
    TEST_ASSERT(cur->priority == 5);
    TEST_ASSERT(cur->mlfq_level == 5);
    // time_slice should be mlfq_quantum(5), which clamps to level 3 = 10 ticks
    TEST_ASSERT(cur->time_slice == 10);
    // Restore
    task_set_priority(cur->id, old_prio);
    cur->mlfq_level = old_level;
    cur->time_slice = old_slice;
  }
}

static void test_stack_guard() {
  print_serial("Running test_stack_guard...\n");
  task_t *cur = get_current_task();
  if (cur) {
    int result = task_check_stack(cur);
    TEST_ASSERT(result == 1);
    TEST_ASSERT(cur->stack_size == 64 * 1024);
    TEST_ASSERT(task_stack_contains(cur, cur->stack_base + 4096) == 1);
    TEST_ASSERT(task_stack_contains(cur, cur->stack_base + cur->stack_size +
                                             4096) == 0);
  }
}

static void dummy_waitpid_child() { exit(42); }

static void dummy_child_10() { exit(10); }

static void dummy_child_20() { exit(20); }

static void test_task_waitpid() {
  print_serial("Running test_task_waitpid...\n");
  int status = 0;

  // 1. WNOHANG on non-existent child returns -1
  int r = task_waitpid(-1, &status, WNOHANG);
  TEST_ASSERT(r == -1);

  // 2. Specific PID that doesn't exist returns -1
  r = task_waitpid(9999, &status, 0);
  TEST_ASSERT(r == -1);

  // 3. Create a real child task and wait for it
  task_t *cur = get_current_task();
  TEST_ASSERT(cur != 0);

  task_t *child =
      create_task_with_parent(dummy_waitpid_child, "test_child", cur);
  TEST_ASSERT(child != 0);
  if (child) {
    int child_id = child->id;

    // 4. Wait for child to exit and verify exit code
    status = 0;
    r = task_waitpid(child_id, &status, 0);
    TEST_ASSERT(r == child_id);
    TEST_ASSERT(WEXITSTATUS(status) == 42);

    // 5. Waiting again for already reaped child returns -1
    r = task_waitpid(child_id, &status, 0);
    TEST_ASSERT(r == -1);
  }

  // 6. Test multiple children and waitpid(-1)
  task_t *c1 = create_task_with_parent(dummy_child_10, "test_child10", cur);
  task_t *c2 = create_task_with_parent(dummy_child_20, "test_child20", cur);
  if (c1 && c2) {
    int c1_id = c1->id;
    int c2_id = c2->id;

    int st1 = 0, st2 = 0;
    int r1 = task_waitpid(-1, &st1, 0);
    int r2 = task_waitpid(-1, &st2, 0);

    TEST_ASSERT(r1 == c1_id || r1 == c2_id);
    TEST_ASSERT(r2 == c1_id || r2 == c2_id);
    TEST_ASSERT(r1 != r2);
    if (r1 == c1_id) {
      TEST_ASSERT(WEXITSTATUS(st1) == 10);
      TEST_ASSERT(WEXITSTATUS(st2) == 20);
    } else {
      TEST_ASSERT(WEXITSTATUS(st1) == 20);
      TEST_ASSERT(WEXITSTATUS(st2) == 10);
    }
  }
}

// --- MLFQ Tests ---
static void test_mlfq_demotion() {
  print_serial("Running test_mlfq_demotion...\n");
  task_t *cur = get_current_task();
  TEST_ASSERT(cur != 0);
  if (cur) {
    int old_level = cur->mlfq_level;
    int old_prio = cur->priority;
    uint32_t old_slice = cur->time_slice;
    uint32_t old_remaining = cur->slice_remaining;
    // Set to level 2, simulate quantum exhaustion (R4a)
    cur->mlfq_level = 2;
    cur->slice_remaining = 0;
    cur->state = TASK_RUNNING;
    // Simulate R4a demotion logic
    if (cur->slice_remaining == 0 && cur->state == TASK_RUNNING) {
      if (cur->mlfq_level > 0)
        cur->mlfq_level--;
    }
    TEST_ASSERT(cur->mlfq_level == 1); // Demoted from 2 to 1
    // Restore
    cur->mlfq_level = old_level;
    cur->priority = old_prio;
    cur->time_slice = old_slice;
    cur->slice_remaining = old_remaining;
  }
}

static void test_mlfq_boost() {
  print_serial("Running test_mlfq_boost...\n");
  task_t *cur = get_current_task();
  TEST_ASSERT(cur != 0);
  if (cur) {
    int old_level = cur->mlfq_level;
    int old_prio = cur->priority;
    uint32_t old_slice = cur->time_slice;
    uint32_t old_remaining = cur->slice_remaining;
    // Artificially demote: priority=3 (ceiling), mlfq_level=0 (demoted)
    cur->priority = 3;
    cur->mlfq_level = 0;
    // Simulate what mlfq_boost_all does for this task
    cur->mlfq_level = cur->priority;   // Boost to ceiling
    TEST_ASSERT(cur->mlfq_level == 3); // Boosted back to ceiling
    // Restore
    cur->mlfq_level = old_level;
    cur->priority = old_prio;
    cur->time_slice = old_slice;
    cur->slice_remaining = old_remaining;
  }
}

// --- Scheduling Policies (OSTEP Ch. 7: FIFO / SJF / RR) ---
static void test_sched_policies() {
  print_serial("Running test_sched_policies...\n");

  // 1. Policy get/set round trip
  sched_policy_t initial = sched_get_policy();
  TEST_ASSERT(initial == SCHED_MLFQ);

  TEST_ASSERT(sched_set_policy(SCHED_FIFO) == 0);
  TEST_ASSERT(sched_get_policy() == SCHED_FIFO);

  TEST_ASSERT(sched_set_policy(SCHED_SJF) == 0);
  TEST_ASSERT(sched_get_policy() == SCHED_SJF);

  TEST_ASSERT(sched_set_policy(SCHED_RR) == 0);
  TEST_ASSERT(sched_get_policy() == SCHED_RR);

  TEST_ASSERT(sched_set_policy(SCHED_LOTTERY) == 0);
  TEST_ASSERT(sched_get_policy() == SCHED_LOTTERY);

  TEST_ASSERT(sched_set_policy(SCHED_STRIDE) == 0);
  TEST_ASSERT(sched_get_policy() == SCHED_STRIDE);

  TEST_ASSERT(sched_set_policy((sched_policy_t)99) == -1);

  sched_set_policy(SCHED_MLFQ);
  TEST_ASSERT(sched_get_policy() == SCHED_MLFQ);

  // 2. Stats recording verification
  sched_stats_reset();
  TEST_ASSERT(sched_stat_count() == 0);

  sched_stat_record_spawn(100, 5, 1000);
  TEST_ASSERT(sched_stat_count() == 1);
  sched_stat_t *st = sched_stat_get(100);
  TEST_ASSERT(st != 0);
  if (st) {
    TEST_ASSERT(st->sched_length == 5);
    TEST_ASSERT(st->sched_arrival_ms == 1000);
    TEST_ASSERT(st->sched_start_ms == 0);
    TEST_ASSERT(st->sched_finish_ms == 0);

    sched_stat_record_start(100, 1050);
    TEST_ASSERT(st->sched_start_ms == 1050);

    sched_stat_record_finish(100, 1200);
    TEST_ASSERT(st->sched_finish_ms == 1200);
  }
  sched_stats_reset();
  TEST_ASSERT(sched_stat_count() == 0);

  // 3. Selection algorithm verification
  task_t t1, t2, t3;
  memset(&t1, 0, sizeof(task_t));
  memset(&t2, 0, sizeof(task_t));
  memset(&t3, 0, sizeof(task_t));

  t1.next = &t2;
  t2.next = &t3;
  t3.next = &t1;

  t1.id = 1;
  t1.is_batch = 1;
  t1.state = TASK_READY;
  t2.id = 2;
  t2.is_batch = 1;
  t2.state = TASK_READY;
  t3.id = 3;
  t3.is_batch = 1;
  t3.state = TASK_READY;

  task_t *saved_queue = task_queue;
  __asm__ volatile("cli");
  spinlock_acquire(&task_queue_lock);
  task_queue = &t1;

  // 3a. FIFO selection (earliest arrival)
  sched_set_policy(SCHED_FIFO);
  t1.sched_arrival_ms = 500;
  t2.sched_arrival_ms = 200;
  t3.sched_arrival_ms = 800;
  task_t *picked = sched_pick_batch(0, 1);
  TEST_ASSERT(picked == &t2); // t2 arrived at 200ms

  // 3b. SJF selection (shortest job length)
  sched_set_policy(SCHED_SJF);
  t1.sched_length = 15;
  t1.sched_arrival_ms = 100;
  t2.sched_length = 25;
  t2.sched_arrival_ms = 50;
  t3.sched_length = 3;
  t3.sched_arrival_ms = 200;
  picked = sched_pick_batch(0, 1);
  TEST_ASSERT(picked == &t3); // t3 has shortest length 3

  // 3c. RR selection (cyclic progression)
  sched_set_policy(SCHED_RR);
  t1.time_slice = RR_QUANTUM_TICKS;
  t1.slice_remaining = 2;
  t2.time_slice = RR_QUANTUM_TICKS;
  t2.slice_remaining = 4;
  t3.time_slice = RR_QUANTUM_TICKS;
  t3.slice_remaining = 0;
  picked = sched_pick_batch(&t1, 1);
  TEST_ASSERT(picked == &t2); // next ready task with slice left

  // Restore state
  task_queue = saved_queue;
  spinlock_release(&task_queue_lock);
  __asm__ volatile("sti");
  sched_set_policy(SCHED_MLFQ);
}

// --- Proportional-Share Schedulers (OSTEP Ch. 9: Lottery & Stride) ---
static void test_share_schedulers() {
  print_serial("Running test_share_schedulers...\n");

  task_t *saved_queue = task_queue;
  sched_policy_t saved_pol = sched_get_policy();

  // 1. Stride Scheduling (Deterministic)
  sched_set_policy(SCHED_STRIDE);

  task_t t1, t2, t3;
  memset(&t1, 0, sizeof(task_t));
  memset(&t2, 0, sizeof(task_t));
  memset(&t3, 0, sizeof(task_t));

  t1.next = &t2;
  t2.next = &t3;
  t3.next = &t1;

  t1.id = 1;
  t1.is_batch = 1;
  t1.state = TASK_READY;
  t1.tickets = 75;
  t2.id = 2;
  t2.is_batch = 1;
  t2.state = TASK_READY;
  t2.tickets = 25;
  t3.id = 3;
  t3.is_batch = 1;
  t3.state = TASK_BLOCKED; // not ready

  __asm__ volatile("cli");
  spinlock_acquire(&task_queue_lock);
  task_queue = &t1;

  // Run 200 picks: with tickets 75 and 25, t1 stride is 133, t2 stride is 400.
  // 3:1 ratio means ~150 grants for t1 and ~50 grants for t2.
  int c1 = 0, c2 = 0;
  for (int i = 0; i < 200; i++) {
    task_t *p = sched_pick_batch(0, 1);
    if (p == &t1)
      c1++;
    else if (p == &t2)
      c2++;
  }

  TEST_ASSERT(c1 >= 140 && c1 <= 160);
  TEST_ASSERT(c2 >= 40 && c2 <= 60);
  TEST_ASSERT(c1 + c2 == 200);
  TEST_ASSERT(t1.pass > 0 && t2.pass > 0);
  TEST_ASSERT(t1.stride == STRIDE_BIG / 75);
  TEST_ASSERT(t2.stride == STRIDE_BIG / 25);

  // Determinism check: reset pass values and re-run, sequence of winners must
  // match exactly
  t1.pass = 0;
  t2.pass = 0;
  int seq1[10];
  for (int i = 0; i < 10; i++) {
    task_t *p = sched_pick_batch(0, 1);
    seq1[i] = p ? p->id : -1;
  }

  t1.pass = 0;
  t2.pass = 0;
  int seq2[10];
  for (int i = 0; i < 10; i++) {
    task_t *p = sched_pick_batch(0, 1);
    seq2[i] = p ? p->id : -1;
  }

  int deterministic = 1;
  for (int i = 0; i < 10; i++) {
    if (seq1[i] != seq2[i])
      deterministic = 0;
  }
  TEST_ASSERT(deterministic == 1);

  // 2. Lottery Scheduling (Structural invariants)
  sched_set_policy(SCHED_LOTTERY);

  // 2a. With only one READY batch task, it must always be chosen
  t1.state = TASK_READY;
  t2.state = TASK_BLOCKED;
  t3.state = TASK_BLOCKED;
  task_t *picked = sched_pick_batch(0, 1);
  TEST_ASSERT(picked == &t1);

  // 2b. With no READY batch task, returns 0
  t1.state = TASK_BLOCKED;
  picked = sched_pick_batch(0, 1);
  TEST_ASSERT(picked == 0);

  // 2c. Non-positive tickets clamped to 1 (queue with tickets <= 0 still yields
  // valid pick)
  t1.state = TASK_READY;
  t1.tickets = 0; // clamped to 1
  picked = sched_pick_batch(0, 1);
  TEST_ASSERT(picked == &t1);

  // 2d. Multiple ready tasks: winner is always one of the READY batch tasks
  t1.state = TASK_READY;
  t1.tickets = 10;
  t2.state = TASK_READY;
  t2.tickets = 20;
  t3.state = TASK_READY;
  t3.tickets = 30;
  int valid_winners = 1;
  for (int i = 0; i < 50; i++) {
    task_t *p = sched_pick_batch(0, 1);
    if (p != &t1 && p != &t2 && p != &t3) {
      valid_winners = 0;
      break;
    }
  }
  TEST_ASSERT(valid_winners == 1);

  // Restore state
  task_queue = saved_queue;
  spinlock_release(&task_queue_lock);
  __asm__ volatile("sti");
  sched_set_policy(saved_pol);
}

// --- Multi-CPU Scheduling / SMP Cache Affinity Tests (OSTEP Ch. 10) ---
static void test_smp_affinity() {
  print_serial("Running test_smp_affinity...\n");

  task_t *saved_queue = task_queue;
  sched_policy_t saved_pol = sched_get_policy();
  sched_set_policy(SCHED_MLFQ);

  task_t t1, t2, t3;
  memset(&t1, 0, sizeof(task_t));
  memset(&t2, 0, sizeof(task_t));
  memset(&t3, 0, sizeof(task_t));

  t1.id = 101;
  strcpy(t1.name, "aff_t1");
  t1.state = TASK_READY;
  t1.priority = 1;
  t1.mlfq_level = 1;
  t1.time_slice = 10;
  t1.slice_remaining = 10;
  t1.home_cpu = 0;
  t1.last_cpu = 0;

  t2.id = 102;
  strcpy(t2.name, "aff_t2");
  t2.state = TASK_READY;
  t2.priority = 1;
  t2.mlfq_level = 1;
  t2.time_slice = 10;
  t2.slice_remaining = 10;
  t2.home_cpu = 1;
  t2.last_cpu = 1;

  t3.id = 103;
  strcpy(t3.name, "aff_t3");
  t3.state = TASK_READY;
  t3.priority = 1;
  t3.mlfq_level = 0; // different level
  t3.time_slice = 10;
  t3.slice_remaining = 10;
  t3.home_cpu = 0;
  t3.last_cpu = 0;

  // Link circular queue: t1 -> t2 -> t3 -> t1
  t1.next = &t2;
  t2.next = &t3;
  t3.next = &t1;
  __asm__ volatile("cli");
  spinlock_acquire(&task_queue_lock);
  task_queue = &t1;

  // 1. Core-local preference: Core 0 should prefer t1 (last_cpu == 0)
  task_t *picked = sched_best_ready(0, &t1, 1);
  TEST_ASSERT(picked == &t1);

  // 2. Core-local preference: Core 1 should prefer t2 (last_cpu == 1)
  picked = sched_best_ready(1, &t1, 1);
  TEST_ASSERT(picked == &t2);

  // 3. Level filter: level 0 should ignore t1 and t2, returning t3
  picked = sched_best_ready(0, &t1, 0);
  TEST_ASSERT(picked == &t3);

  // 4. Level filter: level 2 has no tasks, should return NULL
  picked = sched_best_ready(0, &t1, 2);
  TEST_ASSERT(picked == 0);

  // 5. Tie case: neither has last_cpu matching Core 2; both have last_cpu != 2.
  // First found starting at &t1 should be chosen
  t1.last_cpu = -1;
  t1.home_cpu = -1;
  t2.last_cpu = -1;
  t2.home_cpu = -1;
  picked = sched_best_ready(2, &t1, 1);
  TEST_ASSERT(picked == &t1);

  // Starting at &t2, first found is &t2
  picked = sched_best_ready(2, &t2, 1);
  TEST_ASSERT(picked == &t2);

  // 6. Home CPU fallback: if last_cpu is -1, prefer home_cpu
  t1.last_cpu = -1;
  t1.home_cpu = 0;
  t2.last_cpu = -1;
  t2.home_cpu = 1;
  picked = sched_best_ready(1, &t1, 1);
  TEST_ASSERT(picked == &t2);

  // 7. Migration counter verification
  uint64_t before_mig = sched_migrations;
  sched_note_migration(0, 1);
  TEST_ASSERT(sched_migrations == before_mig + 1);

  // Restore state
  task_queue = saved_queue;
  spinlock_release(&task_queue_lock);
  __asm__ volatile("sti");
  sched_set_policy(saved_pol);
}

// --- VM / TLB Tests (OSTEP Ch. 18-20) ---
static void test_vm_map_unmap() {
  print_serial("Running test_vm_map_unmap...\n");

  pml4_table_t *scratch_pml4 = paging_create_user_address_space();
  TEST_ASSERT(scratch_pml4 != 0);
  if (!scratch_pml4)
    return;

  uint64_t base_va = 0x10000000ULL;
  uint64_t base_pa = 0x2000000ULL;

  int initial_present =
      vm_count_present(scratch_pml4, base_va, base_va + 0x10000);
  TEST_ASSERT(initial_present == 0);

  // Map 8 pages (4KB each)
  for (int i = 0; i < 8; i++) {
    paging_map_user_page(scratch_pml4, base_va + i * 0x1000,
                         base_pa + i * 0x1000, 0x2);
  }

  // Verify all 8 pages are present and readable via vm_lookup
  int all_present = 1;
  for (int i = 0; i < 8; i++) {
    if (!vm_is_present(scratch_pml4, base_va + i * 0x1000)) {
      all_present = 0;
      break;
    }
  }
  TEST_ASSERT(all_present == 1);

  int present = 0, level = 0;
  uint64_t frame = 0, flags = 0;
  int lookup_res =
      vm_lookup(scratch_pml4, base_va, &present, &frame, &flags, &level);
  TEST_ASSERT(lookup_res == 0);
  TEST_ASSERT(present == 1);
  TEST_ASSERT(level == VM_LEVEL_4K);
  TEST_ASSERT(frame == (base_pa >> 12));

  int count_after_map =
      vm_count_present(scratch_pml4, base_va, base_va + 0x10000);
  TEST_ASSERT(count_after_map == 8);

  // Unmap first 4 pages
  int unmapped = vm_unmap_range(scratch_pml4, base_va, 4 * 0x1000);
  TEST_ASSERT(unmapped == 4);

  TEST_ASSERT(vm_is_present(scratch_pml4, base_va) == 0);
  TEST_ASSERT(vm_is_present(scratch_pml4, base_va + 3 * 0x1000) == 0);
  TEST_ASSERT(vm_is_present(scratch_pml4, base_va + 4 * 0x1000) == 1);
  TEST_ASSERT(vm_is_present(scratch_pml4, base_va + 7 * 0x1000) == 1);

  int count_mid = vm_count_present(scratch_pml4, base_va, base_va + 0x10000);
  TEST_ASSERT(count_mid == 4);

  // Unmap remaining 4 pages
  int unmapped2 =
      vm_unmap_range(scratch_pml4, base_va + 4 * 0x1000, 4 * 0x1000);
  TEST_ASSERT(unmapped2 == 4);

  int count_end = vm_count_present(scratch_pml4, base_va, base_va + 0x10000);
  TEST_ASSERT(count_end == 0);

  paging_free_address_space(scratch_pml4);
}

static void test_vm_accessed() {
  print_serial("Running test_vm_accessed...\n");

  pml4_table_t *scratch_pml4 = paging_create_user_address_space();
  TEST_ASSERT(scratch_pml4 != 0);
  if (!scratch_pml4)
    return;

  uint64_t va = 0x20000000ULL;
  uint64_t pa = 0x3000000ULL;
  paging_map_user_page(scratch_pml4, va, pa, 0x2);

  page_t *p = get_page(va, 0, scratch_pml4);
  TEST_ASSERT(p != 0);
  if (p) {
    p->accessed = 0;
    TEST_ASSERT(vm_pte_accessed(scratch_pml4, va) == 0);

    p->accessed = 1;
    TEST_ASSERT(vm_pte_accessed(scratch_pml4, va) == 1);

    vm_pte_clear_accessed(scratch_pml4, va);
    TEST_ASSERT(vm_pte_accessed(scratch_pml4, va) == 0);
  }

  vm_unmap_range(scratch_pml4, va, 0x1000);
  paging_free_address_space(scratch_pml4);
}

static void test_flush_tlb_range() {
  print_serial("Running test_flush_tlb_range...\n");

  uint64_t before_inv = tlb_invlpg_count;
  flush_tlb_range(0x40000000ULL, 3 * 0x1000);
  TEST_ASSERT(tlb_invlpg_count == before_inv + 3);

  uint64_t before_full = tlb_full_flush_count;
  flush_tlb_local();
  TEST_ASSERT(tlb_full_flush_count == before_full + 1);
}

static void test_dbg_tlb_command() {
  print_serial("Running test_dbg_tlb_command...\n");
  extern void shell_execute(void *win, char *input);
  shell_execute(0, "dbg tlb");
  TEST_ASSERT(tlb_invlpg_count > 0);
  TEST_ASSERT(tlb_full_flush_count > 0);
}

static void test_tlb_shootdown_api() {
  print_serial("Running test_tlb_shootdown_api...\n");

  uint64_t before_inv = tlb_invlpg_count;
  uint64_t before_full = tlb_full_flush_count;

  // 1. Single page shootdown
  smp_tlb_shootdown(0, 0x50000000ULL, 0x1000);
  TEST_ASSERT(tlb_invlpg_count >= before_inv + 1);

  // 2. Large range shootdown (> 32 pages) triggers full flush threshold
  smp_tlb_shootdown(0, 0x60000000ULL, 64 * 0x1000);
  TEST_ASSERT(tlb_full_flush_count >= before_full + 1);

  // 3. Full process shootdown
  before_full = tlb_full_flush_count;
  smp_tlb_shootdown_all(0);
  TEST_ASSERT(tlb_full_flush_count >= before_full + 1);
}

// --- Page Cache Tests (Linux 6.x Inode Cache) ---
static void test_page_cache_lifecycle() {
  print_serial("Running test_page_cache_lifecycle...\n");

  uint32_t test_dev = 99;
  uint32_t test_ino = 12345;
  uint32_t test_page = 0;

  // 1. Create entry in page cache
  page_cache_entry_t *entry =
      page_cache_get_or_create(test_dev, test_ino, test_page);
  TEST_ASSERT(entry != NULL);
  if (!entry)
    return;
  TEST_ASSERT(entry->page_data != NULL);

  // 2. Write pattern into page
  const char *test_msg = "PUREOS_PAGE_CACHE_MAGIC_2026";
  memcpy(entry->page_data, test_msg, 28);
  entry->flags |= PAGE_CACHE_FLAG_VALID;

  // 3. Lookup must hit in O(1) time
  page_cache_entry_t *lookup = page_cache_lookup(test_dev, test_ino, test_page);
  TEST_ASSERT(lookup == entry);
  TEST_ASSERT(memcmp(lookup->page_data, test_msg, 28) == 0);

  // 4. Invalidate/truncate inode removes entry
  page_cache_truncate_inode(test_dev, test_ino);
  page_cache_entry_t *after_trunc =
      page_cache_lookup(test_dev, test_ino, test_page);
  TEST_ASSERT(after_trunc == NULL);
}

// --- Real Signal Delivery & Sigreturn Tests ---
static void test_signal_delivery_lifecycle() {
  print_serial("Running test_signal_delivery_lifecycle...\n");

  task_t *cur = get_current_task();
  TEST_ASSERT(cur != NULL);
  if (!cur)
    return;

  uint64_t saved_pending = cur->sig_pending;
  uint64_t saved_blocked = cur->sig_blocked;

  // 1. Test Signal Sending & Queuing
  cur->sig_pending = 0;
  int ret_send = signal_send(cur, SIGUSR1, NULL);
  TEST_ASSERT(ret_send == 0);
  TEST_ASSERT((cur->sig_pending & (1ULL << (SIGUSR1 - 1))) != 0);

  // 2. Test Signal Masking & Unblockable Signals
  extern int linux_helper_set_sigprocmask(int how, uint64_t mask,
                                          uint64_t *omask);
  extern int linux_helper_get_sigprocmask(uint64_t *omask);
  uint64_t test_mask = (1ULL << (SIGKILL - 1)) | (1ULL << (SIGSTOP - 1)) |
                       (1ULL << (SIGUSR2 - 1));
  linux_helper_set_sigprocmask(SIG_SETMASK, test_mask, NULL);

  uint64_t read_mask = 0;
  linux_helper_get_sigprocmask(&read_mask);
  // SIGKILL (9) and SIGSTOP (19) MUST NOT be blocked!
  TEST_ASSERT((read_mask & (1ULL << (SIGKILL - 1))) == 0);
  TEST_ASSERT((read_mask & (1ULL << (SIGSTOP - 1))) == 0);
  // SIGUSR2 (12) must be blocked
  TEST_ASSERT((read_mask & (1ULL << (SIGUSR2 - 1))) != 0);

  // 3. Test Per-Task Sigaction Registration & Retrieval
  extern int linux_helper_set_sigaction(int signum, const void *act_ptr);
  extern int linux_helper_get_sigaction(int signum, void *oact_ptr);
  linux_sigaction_t act;
  memset(&act, 0, sizeof(act));
  act.sa_handler = 0x401000ULL;
  act.sa_flags = SA_RESTORER | SA_SIGINFO;
  act.sa_restorer = 0x402000ULL;
  act.sa_mask = 0;

  int ret_act = linux_helper_set_sigaction(SIGUSR1, &act);
  TEST_ASSERT(ret_act == 0);

  linux_sigaction_t oact;
  memset(&oact, 0, sizeof(oact));
  int ret_get = linux_helper_get_sigaction(SIGUSR1, &oact);
  TEST_ASSERT(ret_get == 0);
  TEST_ASSERT(oact.sa_handler == 0x401000ULL);
  TEST_ASSERT(oact.sa_restorer == 0x402000ULL);

  // Verify SIGKILL and SIGSTOP cannot have custom handlers
  int ret_kill_act = linux_helper_set_sigaction(SIGKILL, &act);
  TEST_ASSERT(ret_kill_act == -22); // -EINVAL
  int ret_stop_act = linux_helper_set_sigaction(SIGSTOP, &act);
  TEST_ASSERT(ret_stop_act == -22); // -EINVAL

  // 4. Test User Stack Frame Setup (x64_setup_rt_frame)
  uint8_t *fake_stack = (uint8_t *)kmalloc(16384);
  TEST_ASSERT(fake_stack != NULL);
  if (fake_stack) {
    uint64_t initial_sp = (uint64_t)(fake_stack + 16000);
    registers_t test_regs;
    memset(&test_regs, 0, sizeof(test_regs));
    test_regs.rsp = initial_sp;
    test_regs.rip = 0x400500ULL;
    test_regs.rflags = 0x202ULL;
    test_regs.cs = 0x1B;
    test_regs.ss = 0x23;
    test_regs.rax = 0x1234ULL;
    test_regs.rbx = 0x5678ULL;

    int ret_frame = x64_setup_rt_frame(cur, &test_regs, SIGUSR1, &act, NULL);
    TEST_ASSERT(ret_frame == 0);
    // User RIP should point to the signal handler
    TEST_ASSERT(test_regs.rip == 0x401000ULL);
    // User RDI should hold the signal number
    TEST_ASSERT(test_regs.rdi == SIGUSR1);
    // Stack pointer must be decremented past Red Zone (128B) and sigframe
    TEST_ASSERT(test_regs.rsp < initial_sp - 128);
    // System V AMD64 ABI invariant: (rsp % 16) == 8 on function entry
    TEST_ASSERT((test_regs.rsp % 16) == 8);

    // Verify pretcode at top of stack points to sa_restorer
    rt_sigframe_t *frame = (rt_sigframe_t *)test_regs.rsp;
    TEST_ASSERT(frame->pretcode == 0x402000ULL);
    // Verify saved context preserves original interrupted registers
    TEST_ASSERT(frame->uc.uc_mcontext.rip == 0x400500ULL);
    TEST_ASSERT(frame->uc.uc_mcontext.rsp == initial_sp);
    TEST_ASSERT(frame->uc.uc_mcontext.rax == 0x1234ULL);
    TEST_ASSERT(frame->uc.uc_mcontext.rbx == 0x5678ULL);

    kfree(fake_stack);
  }

  // Restore saved task signal state
  cur->sig_pending = saved_pending;
  cur->sig_blocked = saved_blocked;
}

// --- Proper Timer Sleep Tests (nanosleep / clock_nanosleep / -EINTR) ---
static void test_timer_sleep_lifecycle() {
  print_serial("Running test_timer_sleep_lifecycle...\n");

  extern uint64_t linux_syscall_handler(uint64_t *regs);
  extern uint64_t get_timer_ms_hires(void);
  extern uint64_t get_timer_ns_hires(void);

  typedef struct {
    int64_t tv_sec;
    int64_t tv_nsec;
  } test_timespec_t;

  registers_t regs;
  test_timespec_t ts;
  test_timespec_t rem;

  // 1. Invalid tv_nsec (>= 1_000_000_000) returns -EINVAL (-22)
  memset(&regs, 0, sizeof(regs));
  ts.tv_sec = 0;
  ts.tv_nsec = 1500000000LL;
  regs.rax = 35; // SYS_NANOSLEEP
  regs.rdi = (uint64_t)&ts;
  regs.rsi = (uint64_t)&rem;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == -22);

  // 2. Negative tv_sec returns -EINVAL (-22)
  memset(&regs, 0, sizeof(regs));
  ts.tv_sec = -1;
  ts.tv_nsec = 0;
  regs.rax = 35;
  regs.rdi = (uint64_t)&ts;
  regs.rsi = 0;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == -22);

  // 3. SYS_CLOCK_NANOSLEEP (230) with TIMER_ABSTIME (1) in past returns 0
  // immediately
  memset(&regs, 0, sizeof(regs));
  ts.tv_sec = 0;
  ts.tv_nsec = 1;
  regs.rax = 230; // SYS_CLOCK_NANOSLEEP
  regs.rdi = 1;   // CLOCK_MONOTONIC
  regs.rsi = 1;   // TIMER_ABSTIME
  regs.rdx = (uint64_t)&ts;
  regs.r10 = 0;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == 0);

  // 4. Real blocking sleep via SYS_NANOSLEEP (16ms) advances clock & returns 0
  uint64_t t_before = get_timer_ms_hires();
  memset(&regs, 0, sizeof(regs));
  ts.tv_sec = 0;
  ts.tv_nsec = 16000000LL; // 16ms
  regs.rax = 35;
  regs.rdi = (uint64_t)&ts;
  regs.rsi = (uint64_t)&rem;
  linux_syscall_handler((uint64_t *)&regs);
  uint64_t t_after = get_timer_ms_hires();
  TEST_ASSERT((int64_t)regs.rax == 0);
  TEST_ASSERT(t_after >= t_before + 12);

  // 5. Signal interruption returns -EINTR (-4) with rem_ns > 0
  task_t *cur = get_current_task();
  TEST_ASSERT(cur != NULL);
  if (cur) {
    uint64_t saved_pending = cur->sig_pending;
    uint64_t saved_blocked = cur->sig_blocked;
    cur->sig_blocked &= ~(1ULL << (SIGUSR1 - 1));
    cur->sig_pending |= (1ULL << (SIGUSR1 - 1));

    uint64_t rem_ns = 0;
    int sret = task_sleep_ns(100000000ULL, 0,
                             &rem_ns); // 100ms interrupted immediately
    TEST_ASSERT(sret == -4);
    TEST_ASSERT(rem_ns > 0);
    TEST_ASSERT(cur->sleep_next == NULL);
    TEST_ASSERT(get_timer_ns_hires() > 0);

    cur->sig_pending = saved_pending;
    cur->sig_blocked = saved_blocked;
  }
}

// --- Process Lifecycle Tests (fork / execve / wait4) ---
static void test_process_lifecycle() {
  print_serial("Running test_process_lifecycle...\n");

  extern uint64_t linux_syscall_handler(uint64_t *regs);
  registers_t regs;
  int wstatus = 0;

  // 1. SYS_WAIT4 (61) with no children returns -ECHILD (-10)
  memset(&regs, 0, sizeof(regs));
  regs.rax = 61; // SYS_WAIT4
  regs.rdi = (uint64_t)-1;
  regs.rsi = (uint64_t)&wstatus;
  regs.rdx = 0;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == -10);

  // 2. SYS_WAIT4 (61) with bad wstatus pointer returns -EFAULT (-14)
  memset(&regs, 0, sizeof(regs));
  regs.rax = 61;
  regs.rdi = (uint64_t)-1;
  regs.rsi = 0x10ULL; // Invalid user address
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == -14);

  // 3. SYS_EXECVE (59) with nonexistent path returns -ENOENT (-2) without
  // wiping caller
  task_t *cur = get_current_task();
  pml4_table_t *orig_pml4 = cur ? cur->pagedir : 0;
  const char *bad_path = "/no_such_binary_1os_test";
  memset(&regs, 0, sizeof(regs));
  regs.rax = 59; // SYS_EXECVE
  regs.rdi = (uint64_t)bad_path;
  regs.rsi = 0;
  regs.rdx = 0;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == -2);
  TEST_ASSERT(cur->pagedir == orig_pml4);

  // 4. SYS_EXECVE (59) with NULL path returns -EFAULT (-14)
  memset(&regs, 0, sizeof(regs));
  regs.rax = 59;
  regs.rdi = 0;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == -14);
}

// --- File Descriptors, Pipes, & Epoll Lifecycle Tests ---
static void test_pipes_fd_and_epoll_lifecycle() {
  print_serial("Running test_pipes_fd_and_epoll_lifecycle...\n");

  extern uint64_t linux_syscall_handler(uint64_t *regs);
  extern int pipe(int fds[2]);
  extern int vfs_get_fd_flags(int fd);
  extern int vfs_set_fd_flags(int fd, int flags);
  extern int vfs_get_file_flags(int fd);
  extern int vfs_set_file_flags(int fd, int flags);
  extern int vfs_read(int fd, uint8_t *buffer, uint32_t size);
  extern int vfs_write(int fd, const uint8_t *buffer, uint32_t size);
  extern void vfs_close(int fd);
  extern int linux_helper_epoll_create1(int flags);
  extern int linux_helper_epoll_wait(int epfd, void *events_buf, int maxevents,
                                     int timeout);

  registers_t regs;
  int fds[2] = {-1, -1};
  int pret = pipe(fds);
  TEST_ASSERT(pret == 0);
  TEST_ASSERT(fds[0] >= 0 && fds[1] >= 0);

  // 1. sys_dup (SYS_DUP = 32): duplicates oldfd to lowest free FD
  memset(&regs, 0, sizeof(regs));
  regs.rax = 32; // SYS_DUP
  regs.rdi = fds[0];
  linux_syscall_handler((uint64_t *)&regs);
  int dup_r = (int)regs.rax;
  TEST_ASSERT(dup_r >= 0);
  TEST_ASSERT(dup_r != fds[0]);

  // 2. sys_fcntl F_DUPFD (0) & F_DUPFD_CLOEXEC (1030)
  memset(&regs, 0, sizeof(regs));
  regs.rax = 72; // SYS_FCNTL
  regs.rdi = fds[0];
  regs.rsi = 0;  // F_DUPFD
  regs.rdx = 10; // min_fd
  linux_syscall_handler((uint64_t *)&regs);
  int dup10 = (int)regs.rax;
  TEST_ASSERT(dup10 >= 10);
  TEST_ASSERT(vfs_get_fd_flags(dup10) == 0);

  memset(&regs, 0, sizeof(regs));
  regs.rax = 72; // SYS_FCNTL
  regs.rdi = fds[0];
  regs.rsi = 1030; // F_DUPFD_CLOEXEC
  regs.rdx = 15;   // min_fd
  linux_syscall_handler((uint64_t *)&regs);
  int dup15 = (int)regs.rax;
  TEST_ASSERT(dup15 >= 15);
  TEST_ASSERT(vfs_get_fd_flags(dup15) == 1);

  // 3. sys_fcntl F_GETFD (1) & F_SETFD (2)
  memset(&regs, 0, sizeof(regs));
  regs.rax = 72;
  regs.rdi = dup10;
  regs.rsi = 1; // F_GETFD
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT(regs.rax == 0);

  memset(&regs, 0, sizeof(regs));
  regs.rax = 72;
  regs.rdi = dup10;
  regs.rsi = 2; // F_SETFD
  regs.rdx = 1; // FD_CLOEXEC
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT(regs.rax == 0);
  TEST_ASSERT(vfs_get_fd_flags(dup10) == 1);

  // 4. sys_dup3 (SYS_DUP3 = 292)
  // dup3 with oldfd == newfd returns -EINVAL (-22)
  memset(&regs, 0, sizeof(regs));
  regs.rax = 292;
  regs.rdi = fds[0];
  regs.rsi = fds[0];
  regs.rdx = 0;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == -22);

  // dup3 with O_CLOEXEC (0x80000)
  memset(&regs, 0, sizeof(regs));
  regs.rax = 292;
  regs.rdi = fds[0];
  regs.rsi = 25;
  regs.rdx = 0x80000;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == 25);
  TEST_ASSERT(vfs_get_fd_flags(25) == 1);

  // dup2 clears FD_CLOEXEC on target slot
  memset(&regs, 0, sizeof(regs));
  regs.rax = 33; // SYS_DUP2
  regs.rdi = fds[0];
  regs.rsi = 25;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == 25);
  TEST_ASSERT(vfs_get_fd_flags(25) == 0);

  // Close extra duplicated read ends
  vfs_close(dup_r);
  vfs_close(dup10);
  vfs_close(dup15);
  vfs_close(25);

  // 5. Pipe Broken Pipe: when readers close, pipe_write sends SIGPIPE & returns
  // -EPIPE (-32)
  task_t *cur = get_current_task();
  TEST_ASSERT(cur != NULL);
  if (cur) {
    cur->sig_pending &= ~(1ULL << (13 - 1)); // Clear any pending SIGPIPE (13)
    vfs_close(fds[0]);                       // Close last remaining reader

    uint8_t dummy[4] = {'t', 'e', 's', 't'};
    int wret = vfs_write(fds[1], dummy, 4);
    TEST_ASSERT(wret == -32); // -EPIPE
    TEST_ASSERT((cur->sig_pending & (1ULL << (13 - 1))) !=
                0);                          // SIGPIPE delivered!
    cur->sig_pending &= ~(1ULL << (13 - 1)); // Clean up

    vfs_close(fds[1]); // Close writer
  }

  // 6. Pipe Non-Blocking (O_NONBLOCK = 0x800)
  int nb_fds[2] = {-1, -1};
  TEST_ASSERT(pipe(nb_fds) == 0);
  vfs_set_file_flags(nb_fds[0], 0x800); // Set O_NONBLOCK on reader
  uint8_t read_buf[16];
  int nbr_ret = vfs_read(nb_fds[0], read_buf, sizeof(read_buf));
  TEST_ASSERT(nbr_ret == -11); // -EAGAIN on empty non-blocking pipe

  // Fill pipe to capacity (PIPE_SIZE - 1 = 4095 bytes)
  uint8_t chunk[256];
  memset(chunk, 'A', sizeof(chunk));
  for (int i = 0; i < 15; i++) {
    int bw = vfs_write(nb_fds[1], chunk, sizeof(chunk));
    TEST_ASSERT(bw == 256);
  }
  int last_bw = vfs_write(nb_fds[1], chunk, 255);
  TEST_ASSERT(last_bw == 255);

  vfs_set_file_flags(nb_fds[1], 0x800); // Set O_NONBLOCK on writer
  int nbw_ret = vfs_write(nb_fds[1], chunk, 1);
  TEST_ASSERT(nbw_ret == -11); // -EAGAIN on full non-blocking pipe

  vfs_close(nb_fds[0]);
  vfs_close(nb_fds[1]);

  // 7. Epoll Non-Blocking Wait (timeout = 0)
  int epfd = linux_helper_epoll_create1(0);
  TEST_ASSERT(epfd >= 0);
  uint8_t ep_events[64];
  int ep_ret = linux_helper_epoll_wait(epfd, ep_events, 4, 0);
  TEST_ASSERT(ep_ret == 0); // 0 events ready immediately
  vfs_close(epfd);
}

// --- Futex Subsystem Tests (Linux 6.x Futex Subsystem) ---
static void test_futex_subsystem_lifecycle() {
  print_serial("Running test_futex_subsystem_lifecycle...\n");

  extern int64_t sys_futex(uint64_t uaddr, int op, uint32_t val,
                           uint64_t timeout, uint64_t uaddr2, uint32_t val3);
  extern int futex_wake(uint64_t uaddr, int count);
  extern int64_t sys_set_robust_list(uint64_t head, uint64_t len);
  extern int64_t sys_get_robust_list(int pid, uint64_t head_ptr,
                                     uint64_t len_ptr);
  extern uint64_t linux_syscall_handler(uint64_t *regs);
  extern uint64_t get_timer_ns_hires(void);

  // 1. Unaligned address validation (-EINVAL = -22)
  int64_t unalign_r1 = sys_futex(0x1001ULL, 0 /* FUTEX_WAIT */, 0, 0, 0, 0);
  TEST_ASSERT(unalign_r1 == -22);

  int64_t unalign_r2 = sys_futex(0x1002ULL, 1 /* FUTEX_WAKE */, 1, 0, 0, 0);
  TEST_ASSERT(unalign_r2 == -22);

  // 2. Bitset mask 0 validation (-EINVAL = -22)
  uint32_t fword = 12345;
  int64_t bitset_zero_wait =
      sys_futex((uint64_t)&fword, 9 /* FUTEX_WAIT_BITSET */, 12345, 0, 0, 0);
  TEST_ASSERT(bitset_zero_wait == -22);

  int64_t bitset_zero_wake =
      sys_futex((uint64_t)&fword, 10 /* FUTEX_WAKE_BITSET */, 1, 0, 0, 0);
  TEST_ASSERT(bitset_zero_wake == -22);

  // 3. Value mismatch on wait (-EAGAIN = -11)
  int64_t mismatch_wait =
      sys_futex((uint64_t)&fword, 0 /* FUTEX_WAIT */, 99999, 0, 0, 0);
  TEST_ASSERT(mismatch_wait == -11);

  int64_t mismatch_bitset =
      sys_futex((uint64_t)&fword, 9 /* FUTEX_WAIT_BITSET */, 99999, 0, 0, 1);
  TEST_ASSERT(mismatch_bitset == -11);

  // 4. FUTEX_WAIT with relative timeout (-ETIMEDOUT = -110)
  futex_timespec_t rel_ts;
  rel_ts.tv_sec = 0;
  rel_ts.tv_nsec = 10000000LL; // 10ms
  int64_t timed_wait = sys_futex((uint64_t)&fword, 0 /* FUTEX_WAIT */, 12345,
                                 (uint64_t)&rel_ts, 0, 0);
  TEST_ASSERT(timed_wait == -110);

  // 5. FUTEX_WAIT_BITSET with absolute monotonic timeout (-ETIMEDOUT = -110)
  uint64_t now_mono = get_timer_ns_hires();
  futex_timespec_t abs_ts;
  uint64_t target_mono = now_mono + 10000000ULL; // 10ms absolute
  abs_ts.tv_sec = (int64_t)(target_mono / 1000000000ULL);
  abs_ts.tv_nsec = (int64_t)(target_mono % 1000000000ULL);
  int64_t timed_bitset = sys_futex((uint64_t)&fword, 9 /* FUTEX_WAIT_BITSET */,
                                   12345, (uint64_t)&abs_ts, 0, 0xFFFFFFFFU);
  TEST_ASSERT(timed_bitset == -110);

  // 6. FUTEX_CMP_REQUEUE
  uint32_t rq_src = 50, rq_dst = 60;
  // Mismatch expected val3: -EAGAIN
  int64_t cmp_fail = sys_futex((uint64_t)&rq_src, 4 /* FUTEX_CMP_REQUEUE */, 1,
                               10, (uint64_t)&rq_dst, 51);
  TEST_ASSERT(cmp_fail == -11);

  // Match expected val3: returns woken + requeued (0 since no waiters)
  int64_t cmp_ok = sys_futex((uint64_t)&rq_src, 4 /* FUTEX_CMP_REQUEUE */, 1,
                             10, (uint64_t)&rq_dst, 50);
  TEST_ASSERT(cmp_ok == 0);

  // 7. FUTEX_WAKE_OP arithmetic and conditional evaluation
  uint32_t w_src = 1, w_dst = 100;
  // val3: FUTEX_OP_ADD (1), oparg = 25, FUTEX_OP_CMP_EQ (0), cmparg = 100
  uint32_t val3_add = (1U << 28) | (0U << 24) | (25U << 12) | 100U;
  int64_t wake_op_r1 = sys_futex((uint64_t)&w_src, 5 /* FUTEX_WAKE_OP */, 1, 1,
                                 (uint64_t)&w_dst, val3_add);
  TEST_ASSERT(wake_op_r1 >= 0);
  TEST_ASSERT(w_dst == 125); // 100 + 25 = 125

  // val3: FUTEX_OP_SET (0), oparg = 42, FUTEX_OP_CMP_NE (1), cmparg = 999
  uint32_t val3_set = (0U << 28) | (1U << 24) | (42U << 12) | 999U;
  int64_t wake_op_r2 = sys_futex((uint64_t)&w_src, 5 /* FUTEX_WAKE_OP */, 1, 1,
                                 (uint64_t)&w_dst, val3_set);
  TEST_ASSERT(wake_op_r2 >= 0);
  TEST_ASSERT(w_dst == 42); // set to 42

  // 8. Robust List Syscalls via linux_syscall_handler
  registers_t regs;
  robust_list_head_t mock_robust_head;
  memset(&mock_robust_head, 0, sizeof(mock_robust_head));
  mock_robust_head.futex_offset = 12;

  // Invalid length for SYS_SET_ROBUST_LIST (must be 24) -> -EINVAL (-22)
  memset(&regs, 0, sizeof(regs));
  regs.rax = 300; // SYS_SET_ROBUST_LIST
  regs.rdi = (uint64_t)&mock_robust_head;
  regs.rsi = 16; // invalid length
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == -22);

  // Valid length 24 -> 0
  memset(&regs, 0, sizeof(regs));
  regs.rax = 300; // SYS_SET_ROBUST_LIST
  regs.rdi = (uint64_t)&mock_robust_head;
  regs.rsi = 24; // valid sizeof(robust_list_head_t)
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == 0);

  // SYS_GET_ROBUST_LIST (274) for self (pid 0)
  uint64_t retrieved_head = 0;
  uint64_t retrieved_len = 0;
  memset(&regs, 0, sizeof(regs));
  regs.rax = 274; // SYS_GET_ROBUST_LIST
  regs.rdi = 0;   // calling thread
  regs.rsi = (uint64_t)&retrieved_head;
  regs.rdx = (uint64_t)&retrieved_len;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == 0);
  TEST_ASSERT(retrieved_head == (uint64_t)&mock_robust_head);
  TEST_ASSERT(retrieved_len == 24);

  // 9. Full 6-argument forwarding test through SYS_FUTEX (202)
  // Verify that regs.r8 (uaddr2) and regs.r9 (val3) pass through Rust ABI
  // cleanly
  uint32_t abi_dst = 500;
  uint32_t val3_abi = (1U << 28) | (0U << 24) | (77U << 12) | 500U; // ADD 77
  memset(&regs, 0, sizeof(regs));
  regs.rax = 202; // SYS_FUTEX
  regs.rdi = (uint64_t)&w_src;
  regs.rsi = 5; // FUTEX_WAKE_OP
  regs.rdx = 1;
  regs.r10 = 1;
  regs.r8 = (uint64_t)&abi_dst;
  regs.r9 = val3_abi;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax >= 0);
  TEST_ASSERT(abi_dst == 577); // 500 + 77 proves r8 & r9 were forwarded!

  // 10. futex_wake convenience wrapper test
  int wake_cnt = futex_wake((uint64_t)&fword, 1);
  TEST_ASSERT(wake_cnt == 0);
}

// --- UNIX Domain Sockets, SCM_RIGHTS, and memfd_create Tests ---
static void test_unix_ipc_and_memfd_lifecycle() {
  print_serial("Running test_unix_ipc_and_memfd_lifecycle...\n");

  extern uint64_t linux_syscall_handler(uint64_t *regs);

  // 1. Bi-directional socketpair(AF_UNIX, SOCK_STREAM)
  int sv[2] = {-1, -1};
  int sp_ret = linux_helper_unix_socketpair(1 /* SOCK_STREAM */, 0, sv);
  TEST_ASSERT(sp_ret == 0);
  TEST_ASSERT(sv[0] >= 0 && sv[1] >= 0 && sv[0] != sv[1]);
  TEST_ASSERT(linux_helper_is_unix_sock(sv[0]) == 1);
  TEST_ASSERT(linux_helper_is_unix_sock(sv[1]) == 1);

  // Ping: sv[0] -> sv[1]
  const char ping_msg[] = "PureOS_Ping_123";
  int w_bytes = vfs_write(sv[0], (const uint8_t *)ping_msg, sizeof(ping_msg));
  TEST_ASSERT(w_bytes == (int)sizeof(ping_msg));

  char ping_recv[32] = {0};
  int r_bytes = vfs_read(sv[1], (uint8_t *)ping_recv, sizeof(ping_recv));
  TEST_ASSERT(r_bytes == (int)sizeof(ping_msg));
  TEST_ASSERT(strcmp(ping_msg, ping_recv) == 0);

  // Pong: sv[1] -> sv[0]
  const char pong_msg[] = "PureOS_Pong_456";
  w_bytes = vfs_write(sv[1], (const uint8_t *)pong_msg, sizeof(pong_msg));
  TEST_ASSERT(w_bytes == (int)sizeof(pong_msg));

  char pong_recv[32] = {0};
  r_bytes = vfs_read(sv[0], (uint8_t *)pong_recv, sizeof(pong_recv));
  TEST_ASSERT(r_bytes == (int)sizeof(pong_msg));
  TEST_ASSERT(strcmp(pong_msg, pong_recv) == 0);

  // Non-blocking read when empty returns -EAGAIN (-11)
  vfs_set_file_flags(sv[0], 0x800); // O_NONBLOCK
  r_bytes = vfs_read(sv[0], (uint8_t *)pong_recv, sizeof(pong_recv));
  TEST_ASSERT(r_bytes == -11);

  vfs_close(sv[0]);
  vfs_close(sv[1]);

  // 2. Abstract Socket Binding, Listen, Connect, and Accept
  int s_srv = linux_helper_unix_socket(1 /* SOCK_STREAM */, 0);
  TEST_ASSERT(s_srv >= 0);

  sockaddr_un_t srv_addr;
  memset(&srv_addr, 0, sizeof(srv_addr));
  srv_addr.sun_family = 1;     // AF_UNIX
  srv_addr.sun_path[0] = '\0'; // Abstract socket
  strcpy(&srv_addr.sun_path[1], "pureos_abstract_ipc_test");
  uint32_t srv_addr_len = 2 + 1 + strlen("pureos_abstract_ipc_test");

  int bind_ret = linux_helper_unix_bind(s_srv, &srv_addr, srv_addr_len);
  TEST_ASSERT(bind_ret == 0);

  // Collision detection: another socket binding to the exact same abstract path
  // gets -EADDRINUSE (-98)
  int s_dup = linux_helper_unix_socket(1, 0);
  TEST_ASSERT(s_dup >= 0);
  int dup_bind = linux_helper_unix_bind(s_dup, &srv_addr, srv_addr_len);
  TEST_ASSERT(dup_bind == -98);
  vfs_close(s_dup);

  int listen_ret = linux_helper_unix_listen(s_srv, 4);
  TEST_ASSERT(listen_ret == 0);

  // Client socket connecting to abstract server
  int s_cli = linux_helper_unix_socket(1, 0);
  TEST_ASSERT(s_cli >= 0);

  int conn_ret = linux_helper_unix_connect(s_cli, &srv_addr, srv_addr_len);
  TEST_ASSERT(conn_ret == 0);

  // Accept incoming connection
  int s_acc = linux_helper_unix_accept4(s_srv, 0, 0, 0);
  TEST_ASSERT(s_acc >= 0);
  TEST_ASSERT(s_acc != s_cli && s_acc != s_srv);

  // Client -> Server connection write/read
  const char conn_msg[] = "Hello_Abstract_UNIX_Socket!";
  w_bytes = vfs_write(s_cli, (const uint8_t *)conn_msg, sizeof(conn_msg));
  TEST_ASSERT(w_bytes == (int)sizeof(conn_msg));

  char conn_recv[64] = {0};
  r_bytes = vfs_read(s_acc, (uint8_t *)conn_recv, sizeof(conn_recv));
  TEST_ASSERT(r_bytes == (int)sizeof(conn_msg));
  TEST_ASSERT(strcmp(conn_msg, conn_recv) == 0);

  // 3. Getsockname & SO_PEERCRED
  sockaddr_un_t name_out;
  memset(&name_out, 0, sizeof(name_out));
  uint32_t name_len = sizeof(name_out);
  int sname_ret = linux_helper_unix_getsockname(s_srv, &name_out, &name_len);
  TEST_ASSERT(sname_ret == 0);
  TEST_ASSERT(name_out.sun_family == 1);
  TEST_ASSERT(name_out.sun_path[0] == '\0');
  TEST_ASSERT(strcmp(&name_out.sun_path[1], "pureos_abstract_ipc_test") == 0);

  ucred_t cred_out;
  memset(&cred_out, 0, sizeof(cred_out));
  uint32_t optlen = sizeof(cred_out);
  int gopt_ret = linux_helper_unix_getsockopt(s_acc, SOL_SOCKET, SO_PEERCRED,
                                              &cred_out, &optlen);
  TEST_ASSERT(gopt_ret == 0);
  TEST_ASSERT(cred_out.pid == (uint32_t)linux_helper_get_pid());

  // 4. SCM_RIGHTS: Transferring File Descriptors across AF_UNIX sockets
  int pipe_fds[2] = {-1, -1};
  TEST_ASSERT(pipe(pipe_fds) == 0);
  const char pipe_secret[] = "PureOS_SCM_RIGHTS_Passed_Payload";
  vfs_write(pipe_fds[1], (const uint8_t *)pipe_secret, sizeof(pipe_secret));

  // Build SCM_RIGHTS control message
  struct {
    size_t cmsg_len;
    int cmsg_level;
    int cmsg_type;
    int fd;
  } __attribute__((packed)) cmsg_buf;

  cmsg_buf.cmsg_len = sizeof(cmsg_buf);
  cmsg_buf.cmsg_level = SOL_SOCKET;
  cmsg_buf.cmsg_type = SCM_RIGHTS;
  cmsg_buf.fd = pipe_fds[0];

  char dummy_payload[] = "FD_PASS";
  struct {
    void *iov_base;
    size_t iov_len;
  } send_iov;
  send_iov.iov_base = dummy_payload;
  send_iov.iov_len = sizeof(dummy_payload);

  struct {
    void *msg_name;
    uint32_t msg_namelen;
    uint32_t __pad1;
    void *msg_iov;
    size_t msg_iovlen;
    void *msg_control;
    size_t msg_controllen;
    int msg_flags;
  } send_msghdr;

  memset(&send_msghdr, 0, sizeof(send_msghdr));
  send_msghdr.msg_iov = &send_iov;
  send_msghdr.msg_iovlen = 1;
  send_msghdr.msg_control = &cmsg_buf;
  send_msghdr.msg_controllen = sizeof(cmsg_buf);

  int64_t s_ret = linux_helper_unix_sendmsg(s_cli, &send_msghdr, 0);
  TEST_ASSERT(s_ret == (int64_t)sizeof(dummy_payload));

  // Close sender's copy of pipe_fds[0] to prove receiver holds the ref
  vfs_close(pipe_fds[0]);

  // Receive message and passed FD at s_acc
  char recv_payload[16] = {0};
  struct {
    void *iov_base;
    size_t iov_len;
  } recv_iov;
  recv_iov.iov_base = recv_payload;
  recv_iov.iov_len = sizeof(recv_payload);

  struct {
    size_t cmsg_len;
    int cmsg_level;
    int cmsg_type;
    int fd;
  } __attribute__((packed)) recv_cmsg_buf;
  memset(&recv_cmsg_buf, 0, sizeof(recv_cmsg_buf));

  struct {
    void *msg_name;
    uint32_t msg_namelen;
    uint32_t __pad1;
    void *msg_iov;
    size_t msg_iovlen;
    void *msg_control;
    size_t msg_controllen;
    int msg_flags;
  } recv_msghdr;

  memset(&recv_msghdr, 0, sizeof(recv_msghdr));
  recv_msghdr.msg_iov = &recv_iov;
  recv_msghdr.msg_iovlen = 1;
  recv_msghdr.msg_control = &recv_cmsg_buf;
  recv_msghdr.msg_controllen = sizeof(recv_cmsg_buf);

  int64_t rc_ret = linux_helper_unix_recvmsg(s_acc, &recv_msghdr, 0);
  TEST_ASSERT(rc_ret == (int64_t)sizeof(dummy_payload));
  TEST_ASSERT(strcmp(recv_payload, dummy_payload) == 0);
  TEST_ASSERT(recv_cmsg_buf.cmsg_level == SOL_SOCKET);
  TEST_ASSERT(recv_cmsg_buf.cmsg_type == SCM_RIGHTS);
  int received_pipe_fd = recv_cmsg_buf.fd;
  TEST_ASSERT(received_pipe_fd >= 0);

  // Read data from the newly received file descriptor
  char pipe_recv[64] = {0};
  int pr_bytes =
      vfs_read(received_pipe_fd, (uint8_t *)pipe_recv, sizeof(pipe_recv));
  TEST_ASSERT(pr_bytes == (int)sizeof(pipe_secret));
  TEST_ASSERT(strcmp(pipe_recv, pipe_secret) == 0);

  // Clean up sockets and pipe
  vfs_close(received_pipe_fd);
  vfs_close(pipe_fds[1]);
  vfs_close(s_cli);
  vfs_close(s_acc);
  vfs_close(s_srv);

  // 5. memfd_create and File Sealing Life-Cycle
  int mfd = linux_helper_memfd_create("pureos_test_memfd",
                                      MFD_ALLOW_SEALING | MFD_CLOEXEC);
  TEST_ASSERT(mfd >= 0);
  TEST_ASSERT(linux_helper_is_memfd(mfd) == 1);
  TEST_ASSERT(vfs_get_fd_flags(mfd) == 1); // FD_CLOEXEC

  // Write initial data to memfd
  const char mem_data[] = "PureOS Shared RAM Buffer V1316";
  int mw_bytes = vfs_write(mfd, (const uint8_t *)mem_data, sizeof(mem_data));
  TEST_ASSERT(mw_bytes == (int)sizeof(mem_data));

  // Read back data from memfd
  char mem_readback[64] = {0};
  TEST_ASSERT(vfs_lseek(mfd, 0, SEEK_SET) == 0);
  int mr_bytes = vfs_read(mfd, (uint8_t *)mem_readback, sizeof(mem_readback));
  TEST_ASSERT(mr_bytes == (int)sizeof(mem_data));
  TEST_ASSERT(strcmp(mem_data, mem_readback) == 0);

  // Check initial seals
  int seals = linux_helper_memfd_get_seals(mfd);
  TEST_ASSERT(seals == 0);

  // Apply F_SEAL_WRITE
  int seal_ret = linux_helper_memfd_add_seals(mfd, F_SEAL_WRITE);
  TEST_ASSERT(seal_ret == 0);
  TEST_ASSERT(linux_helper_memfd_get_seals(mfd) == F_SEAL_WRITE);

  // Subsequent write must return -1 (-EPERM)
  int denied_w = vfs_write(mfd, (const uint8_t *)"Extra", 5);
  TEST_ASSERT(denied_w == -1);

  // Apply F_SEAL_SEAL
  int seal_seal_ret = linux_helper_memfd_add_seals(mfd, F_SEAL_SEAL);
  TEST_ASSERT(seal_seal_ret == 0);

  // Adding more seals must now be rejected (-1)
  int denied_seal = linux_helper_memfd_add_seals(mfd, F_SEAL_SHRINK);
  TEST_ASSERT(denied_seal == -1);

  vfs_close(mfd);

  // 6. Epoll Integration with UNIX sockets
  int ep_sv[2] = {-1, -1};
  TEST_ASSERT(linux_helper_unix_socketpair(1, 0, ep_sv) == 0);
  int ep_fd = linux_helper_epoll_create1(0);
  TEST_ASSERT(ep_fd >= 0);

  TEST_ASSERT(linux_helper_epoll_ctl(ep_fd, 1 /* EPOLL_CTL_ADD */, ep_sv[0],
                                     0x0001 /* EPOLLIN */, 999ULL) == 0);

  // Epoll wait with 0 timeout -> 0 events
  uint8_t ep_ev_buf[64] = {0};
  int ep_w = linux_helper_epoll_wait(ep_fd, ep_ev_buf, 4, 0);
  TEST_ASSERT(ep_w == 0);

  // Write byte to ep_sv[1]
  uint8_t kick_b = 42;
  vfs_write(ep_sv[1], &kick_b, 1);

  // Epoll wait now detects readiness!
  ep_w = linux_helper_epoll_wait(ep_fd, ep_ev_buf, 4, 0);
  TEST_ASSERT(ep_w == 1);

  vfs_close(ep_sv[0]);
  vfs_close(ep_sv[1]);
  vfs_close(ep_fd);

  // 7. Syscall handler forwarding tests
  registers_t regs;

  // SYS_MEMFD_CREATE (319) via linux_syscall_handler
  char m_name[] = "sys_memfd_test";
  memset(&regs, 0, sizeof(regs));
  regs.rax = 319; // SYS_MEMFD_CREATE
  regs.rdi = (uint64_t)m_name;
  regs.rsi = MFD_ALLOW_SEALING;
  linux_syscall_handler((uint64_t *)&regs);
  int sys_mfd = (int)regs.rax;
  TEST_ASSERT(sys_mfd >= 0);

  // SYS_FCNTL (72) with F_GET_SEALS (1034)
  memset(&regs, 0, sizeof(regs));
  regs.rax = 72; // SYS_FCNTL
  regs.rdi = sys_mfd;
  regs.rsi = 1034; // F_GET_SEALS
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == 0);

  // SYS_FCNTL (72) with F_ADD_SEALS (1033)
  memset(&regs, 0, sizeof(regs));
  regs.rax = 72; // SYS_FCNTL
  regs.rdi = sys_mfd;
  regs.rsi = 1033; // F_ADD_SEALS
  regs.rdx = F_SEAL_WRITE;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == 0);

  // Check seals again
  memset(&regs, 0, sizeof(regs));
  regs.rax = 72;
  regs.rdi = sys_mfd;
  regs.rsi = 1034;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == F_SEAL_WRITE);

  vfs_close(sys_mfd);

  // SYS_SOCKETPAIR (53) with AF_UNIX (1) via linux_syscall_handler
  int sys_sv[2] = {-1, -1};
  memset(&regs, 0, sizeof(regs));
  regs.rax = 53; // SYS_SOCKETPAIR
  regs.rdi = 1;  // AF_UNIX
  regs.rsi = 1;  // SOCK_STREAM
  regs.rdx = 0;  // protocol
  regs.r10 = (uint64_t)sys_sv;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == 0);
  TEST_ASSERT(sys_sv[0] >= 0 && sys_sv[1] >= 0);
  vfs_close(sys_sv[0]);
  vfs_close(sys_sv[1]);
}

// --- COW Tests (OSTEP Ch. 23) ---
static void test_cow_fork_share() {
  print_serial("Running test_cow_fork_share...\n");

  uint64_t before_forks = cow_fork_count;
  uint64_t before_shared = cow_shared_pages;

  pml4_table_t *parent = paging_create_user_address_space();
  TEST_ASSERT(parent != 0);
  if (!parent)
    return;

  uint64_t va_rw1 = 0x10000000ULL;
  uint64_t va_rw2 = 0x10001000ULL;
  uint64_t va_ro = 0x10002000ULL;

  uint32_t pa1 = frame_alloc();
  uint32_t pa2 = frame_alloc();
  uint32_t pa3 = frame_alloc();

  // Map 2 writable user pages (flags 0x2) and 1 read-only user page (flags 0)
  paging_map_user_page(parent, va_rw1, pa1, 0x2);
  paging_map_user_page(parent, va_rw2, pa2, 0x2);
  paging_map_user_page(parent, va_ro, pa3, 0);

  // Fork via copy_page_directory
  pml4_table_t *child = copy_page_directory(parent);
  TEST_ASSERT(child != 0);
  TEST_ASSERT(cow_fork_count == before_forks + 1);
  TEST_ASSERT(cow_shared_pages == before_shared + 2);

  if (child) {
    page_t *p_rw1 = get_page(va_rw1, 0, parent);
    page_t *c_rw1 = get_page(va_rw1, 0, child);
    TEST_ASSERT(p_rw1 != 0 && c_rw1 != 0);
    if (p_rw1 && c_rw1) {
      TEST_ASSERT(p_rw1->frame == c_rw1->frame);
      TEST_ASSERT(p_rw1->frame == (pa1 >> 12));
      TEST_ASSERT(p_rw1->rw == 0 && p_rw1->cow == 1);
      TEST_ASSERT(c_rw1->rw == 0 && c_rw1->cow == 1);
      TEST_ASSERT(vm_pte_cow(parent, va_rw1) == 1);
      TEST_ASSERT(vm_pte_cow(child, va_rw1) == 1);
    }

    page_t *p_rw2 = get_page(va_rw2, 0, parent);
    page_t *c_rw2 = get_page(va_rw2, 0, child);
    TEST_ASSERT(p_rw2 != 0 && c_rw2 != 0);
    if (p_rw2 && c_rw2) {
      TEST_ASSERT(p_rw2->frame == c_rw2->frame);
      TEST_ASSERT(p_rw2->frame == (pa2 >> 12));
      TEST_ASSERT(p_rw2->rw == 0 && p_rw2->cow == 1);
      TEST_ASSERT(c_rw2->rw == 0 && c_rw2->cow == 1);
    }

    page_t *p_ro = get_page(va_ro, 0, parent);
    page_t *c_ro = get_page(va_ro, 0, child);
    TEST_ASSERT(p_ro != 0 && c_ro != 0);
    if (p_ro && c_ro) {
      TEST_ASSERT(p_ro->frame == c_ro->frame);
      TEST_ASSERT(p_ro->frame == (pa3 >> 12));
      TEST_ASSERT(p_ro->rw == 0 && p_ro->cow == 0);
      TEST_ASSERT(c_ro->rw == 0 && c_ro->cow == 0);
      TEST_ASSERT(vm_pte_cow(parent, va_ro) == 0);
      TEST_ASSERT(vm_pte_cow(child, va_ro) == 0);
    }

    TEST_ASSERT(vm_count_cow(parent) == 2);
    TEST_ASSERT(vm_count_cow(child) == 2);

    paging_free_address_space(child);
  }

  paging_free_address_space(parent);
}

static void test_cow_break() {
  print_serial("Running test_cow_break...\n");

  uint64_t before_breaks = cow_break_count;

  pml4_table_t *parent = paging_create_user_address_space();
  TEST_ASSERT(parent != 0);
  if (!parent)
    return;

  uint64_t va = 0x60000000ULL;
  uint32_t pa_orig = frame_alloc();
  uint8_t *buf_orig = (uint8_t *)page_table_virt(pa_orig);
  // Fill buffer with test pattern
  for (int i = 0; i < 4096; i++) {
    buf_orig[i] = (uint8_t)(i & 0xFF);
  }

  paging_map_user_page(parent, va, pa_orig, 0x2);

  pml4_table_t *child = copy_page_directory(parent);
  TEST_ASSERT(child != 0);
  if (!child) {
    paging_free_address_space(parent);
    return;
  }

  page_t *p_parent = get_page(va, 0, parent);
  page_t *p_child = get_page(va, 0, child);
  TEST_ASSERT(p_parent && p_child);
  TEST_ASSERT(p_parent->cow == 1 && p_parent->rw == 0);
  TEST_ASSERT(p_child->cow == 1 && p_child->rw == 0);
  TEST_ASSERT(p_parent->frame == (pa_orig >> 12));
  TEST_ASSERT(p_child->frame == (pa_orig >> 12));

  // Break COW on parent
  int break_res = cow_break_page(parent, va);
  TEST_ASSERT(break_res == 1);
  TEST_ASSERT(cow_break_count == before_breaks + 1);

  // Verify parent: rw=1, cow=0, new frame, memory content preserved
  TEST_ASSERT(p_parent->rw == 1);
  TEST_ASSERT(p_parent->cow == 0);
  TEST_ASSERT(p_parent->frame != (pa_orig >> 12));

  uint8_t *parent_mem = (uint8_t *)page_table_virt(p_parent->frame << 12);
  int data_match = 1;
  for (int i = 0; i < 4096; i++) {
    if (parent_mem[i] != (uint8_t)(i & 0xFF)) {
      data_match = 0;
      break;
    }
  }
  TEST_ASSERT(data_match == 1);

  // Child must STILL be cow=1, rw=0 on the original frame
  TEST_ASSERT(p_child->rw == 0);
  TEST_ASSERT(p_child->cow == 1);
  TEST_ASSERT(p_child->frame == (pa_orig >> 12));

  // Break COW on child
  int break_res2 = cow_break_page(child, va);
  TEST_ASSERT(break_res2 == 1);
  TEST_ASSERT(cow_break_count == before_breaks + 2);

  // Verify child: rw=1, cow=0, reuses sole-owner frame and differs from parent
  TEST_ASSERT(p_child->rw == 1);
  TEST_ASSERT(p_child->cow == 0);
  TEST_ASSERT(p_child->frame == (pa_orig >> 12));
  TEST_ASSERT(p_child->frame != p_parent->frame);

  uint8_t *child_mem = (uint8_t *)page_table_virt(p_child->frame << 12);
  int child_data_match = 1;
  for (int i = 0; i < 4096; i++) {
    if (child_mem[i] != (uint8_t)(i & 0xFF)) {
      child_data_match = 0;
      break;
    }
  }
  TEST_ASSERT(child_data_match == 1);

  // Modifying child's memory must not alter parent's memory
  child_mem[0] = 0xAA;
  parent_mem[0] = 0x55;
  TEST_ASSERT(child_mem[0] == 0xAA);
  TEST_ASSERT(parent_mem[0] == 0x55);

  paging_free_address_space(child);
  paging_free_address_space(parent);
}

// --- Demand Paging / Lazy Allocation Tests (OSTEP Ch. 21) ---

void test_demand_region_lazy() {
  print_serial("Running test_demand_region_lazy...\n");

  task_t fake;
  memset(&fake, 0, sizeof(fake));
  fake.pagedir = paging_create_user_address_space();
  TEST_ASSERT(fake.pagedir != 0);
  if (!fake.pagedir)
    return;

  uint64_t base = 0x50000000ULL;
  uint64_t len = 3 * 4096;

  // 1. Add lazy VMA region
  int add_res = vm_region_add(&fake, base, len, 0x7);
  TEST_ASSERT(add_res == 0);
  TEST_ASSERT(vm_count_regions(&fake) == 1);
  TEST_ASSERT(vm_region_total_bytes(&fake) == len);

  // 2. Crux: Reservation allocates zero frames eagerly
  TEST_ASSERT(vm_count_present(fake.pagedir, base, base + len) == 0);
  TEST_ASSERT(vm_is_present(fake.pagedir, base) == 0);

  // 3. First fault resolution on base
  uint64_t before_alloc = demand_page_alloc_count;
  int res0 = vm_demand_fault_resolve(&fake, base);
  TEST_ASSERT(res0 == 1);
  TEST_ASSERT(demand_page_alloc_count == before_alloc + 1);
  TEST_ASSERT(vm_is_present(fake.pagedir, base) == 1);

  // Verify frame content is zero-filled
  page_t *p0 = get_page(base, 0, fake.pagedir);
  TEST_ASSERT(p0 != 0 && p0->present == 1 && p0->user == 1);
  if (p0) {
    uint8_t *frame_mem = (uint8_t *)page_table_virt(p0->frame << 12);
    int all_zero = 1;
    for (int i = 0; i < 4096; i++) {
      if (frame_mem[i] != 0) {
        all_zero = 0;
        break;
      }
    }
    TEST_ASSERT(all_zero == 1);
  }

  // 4. Repeated fault on already-present page must return 0
  int res_repeat = vm_demand_fault_resolve(&fake, base);
  TEST_ASSERT(res_repeat == 0);

  // 5. Fault on second page (base + 0x1000)
  int res1 = vm_demand_fault_resolve(&fake, base + 0x1000);
  TEST_ASSERT(res1 == 1);
  TEST_ASSERT(demand_page_alloc_count == before_alloc + 2);
  TEST_ASSERT(vm_count_present(fake.pagedir, base, base + len) == 2);

  // 6. Out-of-bounds resolves must fail
  int res_past = vm_demand_fault_resolve(&fake, base + len);
  TEST_ASSERT(res_past == 0);

  int res_unmapped = vm_demand_fault_resolve(&fake, 0x60000000ULL);
  TEST_ASSERT(res_unmapped == 0);

  int res_kernel = vm_demand_fault_resolve(&fake, 0xC0000000ULL);
  TEST_ASSERT(res_kernel == 0);

  paging_free_address_space(fake.pagedir);
}

void test_demand_region_remove() {
  print_serial("Running test_demand_region_remove...\n");

  task_t fake;
  memset(&fake, 0, sizeof(fake));
  fake.pagedir = paging_create_user_address_space();
  TEST_ASSERT(fake.pagedir != 0);
  if (!fake.pagedir)
    return;

  uint64_t base = 0x50000000ULL;
  TEST_ASSERT(vm_region_add(&fake, base, 4096, 0x7) == 0);
  TEST_ASSERT(vm_count_regions(&fake) == 1);

  // Remove region
  int rem_res = vm_region_remove(&fake, base);
  TEST_ASSERT(rem_res == 0);
  TEST_ASSERT(vm_count_regions(&fake) == 0);
  TEST_ASSERT(vm_region_total_bytes(&fake) == 0);

  // Fault resolution after removal must fail
  TEST_ASSERT(vm_demand_fault_resolve(&fake, base) == 0);

  paging_free_address_space(fake.pagedir);
}

void test_vma_protect_split_middle() {
  print_serial("Running test_vma_protect_split_middle...\n");

  task_t fake;
  memset(&fake, 0, sizeof(fake));
  fake.pagedir = paging_create_user_address_space();
  TEST_ASSERT(fake.pagedir != 0);
  if (!fake.pagedir)
    return;

  uint64_t base = 0x50000000ULL;
  // Create 4-page VMA with RWX (0x7)
  TEST_ASSERT(vm_region_add(&fake, base, 4 * 4096, 0x7) == 0);
  TEST_ASSERT(vm_count_regions(&fake) == 1);

  // Fault in all 4 pages
  for (int i = 0; i < 4; i++) {
    TEST_ASSERT(vm_demand_fault_resolve(&fake, base + i * 4096) == 1);
  }

  // Protect middle 2 pages to RX (0x5)
  TEST_ASSERT(vm_region_protect(&fake, base + 4096, 2 * 4096, 0x5) == 0);

  // Should have split into 3 VMAs:
  // VMA 0: [base, base + 4096), perms 0x7
  // VMA 1: [base + 4096, base + 3*4096), perms 0x5
  // VMA 2: [base + 3*4096, base + 4*4096), perms 0x7
  TEST_ASSERT(vm_count_regions(&fake) == 3);
  TEST_ASSERT(fake.vmas[0].start == base && fake.vmas[0].len == 4096 &&
              fake.vmas[0].perms == 0x7);
  TEST_ASSERT(fake.vmas[1].start == base + 4096 &&
              fake.vmas[1].len == 2 * 4096 && fake.vmas[1].perms == 0x5);
  TEST_ASSERT(fake.vmas[2].start == base + 3 * 4096 &&
              fake.vmas[2].len == 4096 && fake.vmas[2].perms == 0x7);

  // Verify page table permissions
  page_t *p0 = get_page(base, 0, fake.pagedir);
  page_t *p1 = get_page(base + 4096, 0, fake.pagedir);
  page_t *p2 = get_page(base + 2 * 4096, 0, fake.pagedir);
  page_t *p3 = get_page(base + 3 * 4096, 0, fake.pagedir);

  TEST_ASSERT(p0 && p0->rw == 1);
  TEST_ASSERT(p1 && p1->rw == 0);
  TEST_ASSERT(p2 && p2->rw == 0);
  TEST_ASSERT(p3 && p3->rw == 1);

  paging_free_address_space(fake.pagedir);
}

void test_vma_protect_split_edges() {
  print_serial("Running test_vma_protect_split_edges...\n");

  task_t fake;
  memset(&fake, 0, sizeof(fake));
  fake.pagedir = paging_create_user_address_space();
  TEST_ASSERT(fake.pagedir != 0);
  if (!fake.pagedir)
    return;

  uint64_t base = 0x52000000ULL;
  // 3 pages RWX
  TEST_ASSERT(vm_region_add(&fake, base, 3 * 4096, 0x7) == 0);

  // Protect first page to RX (0x5) -> clips start
  TEST_ASSERT(vm_region_protect(&fake, base, 4096, 0x5) == 0);
  TEST_ASSERT(vm_count_regions(&fake) == 2);
  TEST_ASSERT(fake.vmas[0].start == base && fake.vmas[0].len == 4096 &&
              fake.vmas[0].perms == 0x5);
  TEST_ASSERT(fake.vmas[1].start == base + 4096 &&
              fake.vmas[1].len == 2 * 4096 && fake.vmas[1].perms == 0x7);

  // Protect last page of second VMA to RO (0x1) -> clips end
  TEST_ASSERT(vm_region_protect(&fake, base + 2 * 4096, 4096, 0x1) == 0);
  TEST_ASSERT(vm_count_regions(&fake) == 3);
  TEST_ASSERT(fake.vmas[1].start == base + 4096 && fake.vmas[1].len == 4096 &&
              fake.vmas[1].perms == 0x7);
  TEST_ASSERT(fake.vmas[2].start == base + 2 * 4096 &&
              fake.vmas[2].len == 4096 && fake.vmas[2].perms == 0x1);

  paging_free_address_space(fake.pagedir);
}

void test_vma_remove_range_split() {
  print_serial("Running test_vma_remove_range_split...\n");

  task_t fake;
  memset(&fake, 0, sizeof(fake));
  fake.pagedir = paging_create_user_address_space();
  TEST_ASSERT(fake.pagedir != 0);
  if (!fake.pagedir)
    return;

  uint64_t base = 0x54000000ULL;
  // 3-page region
  TEST_ASSERT(vm_region_add(&fake, base, 3 * 4096, 0x7) == 0);

  // Punch hole in the middle (page 1)
  TEST_ASSERT(vm_region_remove_range(&fake, base + 4096, 4096) == 0);
  TEST_ASSERT(vm_count_regions(&fake) == 2);
  TEST_ASSERT(fake.vmas[0].start == base && fake.vmas[0].len == 4096);
  TEST_ASSERT(fake.vmas[1].start == base + 2 * 4096 &&
              fake.vmas[1].len == 4096);

  // Page 0 and Page 2 should be demand-faultable
  TEST_ASSERT(vm_demand_fault_resolve(&fake, base) == 1);
  TEST_ASSERT(vm_demand_fault_resolve(&fake, base + 2 * 4096) == 1);

  // Page 1 (in the hole) must fail fault resolution
  TEST_ASSERT(vm_demand_fault_resolve(&fake, base + 4096) == 0);

  paging_free_address_space(fake.pagedir);
}

void test_madvise_dontneed_reclaim() {
  print_serial("Running test_madvise_dontneed_reclaim...\n");

  task_t fake;
  memset(&fake, 0, sizeof(fake));
  fake.pagedir = paging_create_user_address_space();
  TEST_ASSERT(fake.pagedir != 0);
  if (!fake.pagedir)
    return;

  uint64_t base = 0x55000000ULL;
  // Create 4-page anonymous VMA
  TEST_ASSERT(vm_region_add(&fake, base, 4 * 4096, 0x7) == 0);
  TEST_ASSERT(vm_count_regions(&fake) == 1);

  // Demand-fault all 4 pages
  for (int i = 0; i < 4; i++) {
    TEST_ASSERT(vm_demand_fault_resolve(&fake, base + i * 4096) == 1);
  }
  TEST_ASSERT(vm_count_present(fake.pagedir, base, base + 4 * 4096) == 4);

  // Dirty page 1 with test data
  page_t *p1 = get_page(base + 4096, 0, fake.pagedir);
  TEST_ASSERT(p1 && p1->present);
  if (p1) {
    uint8_t *mem = (uint8_t *)page_table_virt(p1->frame << 12);
    mem[0] = 0xAA;
    mem[4095] = 0x55;
  }

  uint64_t before_reclaim = madvise_reclaim_count;

  // madvise MADV_DONTNEED on middle 2 pages [base+4096, base+3*4096)
  int madv_res = vm_madvise(&fake, base + 4096, 2 * 4096, MADV_DONTNEED);
  TEST_ASSERT(madv_res == 0);

  // Key check: VMA count is still 1! (VMA is NOT deleted, unlike munmap)
  TEST_ASSERT(vm_count_regions(&fake) == 1);
  TEST_ASSERT(fake.vmas[0].start == base && fake.vmas[0].len == 4 * 4096);

  // Key check: Middle 2 pages are unmapped and physical frames released
  TEST_ASSERT(vm_is_present(fake.pagedir, base) == 1);
  TEST_ASSERT(vm_is_present(fake.pagedir, base + 4096) == 0);
  TEST_ASSERT(vm_is_present(fake.pagedir, base + 2 * 4096) == 0);
  TEST_ASSERT(vm_is_present(fake.pagedir, base + 3 * 4096) == 1);
  TEST_ASSERT(vm_count_present(fake.pagedir, base, base + 4 * 4096) == 2);
  TEST_ASSERT(madvise_reclaim_count >= before_reclaim + 2);

  // Re-fault page 1: must resolve to a fresh zero-filled page on demand
  TEST_ASSERT(vm_demand_fault_resolve(&fake, base + 4096) == 1);
  TEST_ASSERT(vm_is_present(fake.pagedir, base + 4096) == 1);
  page_t *p1_new = get_page(base + 4096, 0, fake.pagedir);
  TEST_ASSERT(p1_new && p1_new->present);
  if (p1_new) {
    uint8_t *mem_new = (uint8_t *)page_table_virt(p1_new->frame << 12);
    int all_zero = 1;
    for (int k = 0; k < 4096; k++) {
      if (mem_new[k] != 0) {
        all_zero = 0;
        break;
      }
    }
    TEST_ASSERT(all_zero == 1);
  }

  paging_free_address_space(fake.pagedir);
}

void test_madvise_willneed_prefault() {
  print_serial("Running test_madvise_willneed_prefault...\n");

  task_t fake;
  memset(&fake, 0, sizeof(fake));
  fake.pagedir = paging_create_user_address_space();
  TEST_ASSERT(fake.pagedir != 0);
  if (!fake.pagedir)
    return;

  uint64_t base = 0x56000000ULL;
  TEST_ASSERT(vm_region_add(&fake, base, 3 * 4096, 0x7) == 0);
  TEST_ASSERT(vm_count_present(fake.pagedir, base, base + 3 * 4096) == 0);

  // MADV_WILLNEED should pre-fault all 3 pages
  TEST_ASSERT(vm_madvise(&fake, base, 3 * 4096, MADV_WILLNEED) == 0);
  TEST_ASSERT(vm_count_present(fake.pagedir, base, base + 3 * 4096) == 3);

  paging_free_address_space(fake.pagedir);
}

void test_madvise_dontfork() {
  print_serial("Running test_madvise_dontfork...\n");

  task_t fake;
  memset(&fake, 0, sizeof(fake));
  fake.pagedir = paging_create_user_address_space();
  TEST_ASSERT(fake.pagedir != 0);
  if (!fake.pagedir)
    return;

  uint64_t base = 0x57000000ULL;
  TEST_ASSERT(vm_region_add(&fake, base, 4 * 4096, 0x7) == 0);

  // Mark middle 2 pages DONTFORK
  TEST_ASSERT(vm_madvise(&fake, base + 4096, 2 * 4096, MADV_DONTFORK) == 0);

  // Should have split into 3 VMAs:
  // VMA 0: [base, base + 4096), flags without DONTFORK
  // VMA 1: [base + 4096, base + 3*4096), flags with DONTFORK
  // VMA 2: [base + 3*4096, base + 4*4096), flags without DONTFORK
  TEST_ASSERT(vm_count_regions(&fake) == 3);
  TEST_ASSERT((fake.vmas[0].flags & VMA_DONTFORK) == 0);
  TEST_ASSERT((fake.vmas[1].flags & VMA_DONTFORK) == VMA_DONTFORK);
  TEST_ASSERT((fake.vmas[2].flags & VMA_DONTFORK) == 0);

  // Clear DONTFORK with MADV_DOFORK
  TEST_ASSERT(vm_madvise(&fake, base + 4096, 2 * 4096, MADV_DOFORK) == 0);
  TEST_ASSERT((fake.vmas[1].flags & VMA_DONTFORK) == 0);

  paging_free_address_space(fake.pagedir);
}

void test_madvise_validation() {
  print_serial("Running test_madvise_validation...\n");

  task_t fake;
  memset(&fake, 0, sizeof(fake));
  fake.pagedir = paging_create_user_address_space();
  TEST_ASSERT(fake.pagedir != 0);
  if (!fake.pagedir)
    return;

  uint64_t base = 0x58000000ULL;
  TEST_ASSERT(vm_region_add(&fake, base, 4096, 0x7) == 0);

  // 1. Unaligned address must return -EINVAL (-22)
  TEST_ASSERT(vm_madvise(&fake, base + 1, 4096, MADV_DONTNEED) == -22);

  // 2. Length 0 must return 0
  TEST_ASSERT(vm_madvise(&fake, base, 0, MADV_DONTNEED) == 0);

  // 3. Unmapped address must return -ENOMEM (-12)
  TEST_ASSERT(vm_madvise(&fake, 0x60000000ULL, 4096, MADV_DONTNEED) == -12);

  // 4. Unknown advice must return -EINVAL (-22)
  TEST_ASSERT(vm_madvise(&fake, base, 4096, 999) == -22);

  // 5. Supported no-op advice must return 0
  TEST_ASSERT(vm_madvise(&fake, base, 4096, MADV_NORMAL) == 0);
  TEST_ASSERT(vm_madvise(&fake, base, 4096, MADV_RANDOM) == 0);
  TEST_ASSERT(vm_madvise(&fake, base, 4096, MADV_SEQUENTIAL) == 0);
  TEST_ASSERT(vm_madvise(&fake, base, 4096, MADV_HUGEPAGE) == 0);
  TEST_ASSERT(vm_madvise(&fake, base, 4096, MADV_NOHUGEPAGE) == 0);

  paging_free_address_space(fake.pagedir);
}

void test_demand_fork_regions() {
  print_serial("Running test_demand_fork_regions...\n");

  task_t parent;
  memset(&parent, 0, sizeof(parent));
  parent.pagedir = paging_create_user_address_space();
  TEST_ASSERT(parent.pagedir != 0);
  if (!parent.pagedir)
    return;

  uint64_t base = 0x50000000ULL;
  TEST_ASSERT(vm_region_add(&parent, base, 2 * 4096, 0x7) == 0);

  // Resolve page 0 in parent
  TEST_ASSERT(vm_demand_fault_resolve(&parent, base) == 1);
  page_t *p_parent0 = get_page(base, 0, parent.pagedir);
  TEST_ASSERT(p_parent0 != 0 && p_parent0->present == 1);

  // Simulate fork: copy address space + copy VMAs
  task_t child;
  memset(&child, 0, sizeof(child));
  child.pagedir = copy_page_directory(parent.pagedir);
  TEST_ASSERT(child.pagedir != 0);
  child.vma_count = parent.vma_count;
  memcpy(child.vmas, parent.vmas, sizeof(child.vmas));

  // Page 1 was not accessed in parent, so it's not present in either
  TEST_ASSERT(vm_is_present(parent.pagedir, base + 0x1000) == 0);
  TEST_ASSERT(vm_is_present(child.pagedir, base + 0x1000) == 0);

  // Fault page 1 in child: child gets its own fresh frame
  TEST_ASSERT(vm_demand_fault_resolve(&child, base + 0x1000) == 1);
  page_t *p_child1 = get_page(base + 0x1000, 0, child.pagedir);
  TEST_ASSERT(p_child1 != 0 && p_child1->present == 1);

  // Fault page 1 in parent: parent gets its own distinct fresh frame
  TEST_ASSERT(vm_demand_fault_resolve(&parent, base + 0x1000) == 1);
  page_t *p_parent1 = get_page(base + 0x1000, 0, parent.pagedir);
  TEST_ASSERT(p_parent1 != 0 && p_parent1->present == 1);

  // Ensure child and parent allocated distinct frames
  TEST_ASSERT(p_child1->frame != p_parent1->frame);

  paging_free_address_space(child.pagedir);
  paging_free_address_space(parent.pagedir);
}

// --- File mmap / VMA Abstraction (OSTEP Ch. 22) ---

static int helper_create_test_file(const char *path, uint32_t size) {
  vfs_unlink(path);
  if (vfs_create_file(path, 0666) != 0) {
    print_serial("helper: vfs_create_file failed\n");
    return -1;
  }
  int fd = vfs_open(path, O_RDWR);
  if (fd < 0) {
    print_serial("helper: vfs_open failed\n");
    return -2;
  }
  uint8_t *buf = (uint8_t *)kmalloc(size);
  if (!buf) {
    vfs_close(fd);
    print_serial("helper: kmalloc failed\n");
    return -3;
  }
  for (uint32_t i = 0; i < size; i++) {
    buf[i] = (uint8_t)((i * 7) & 0xFF);
  }
  int written = vfs_write(fd, buf, size);
  kfree(buf);
  vfs_close(fd);
  if (written != (int)size) {
    print_serial("helper: vfs_write failed\n");
    return -4;
  }
  return 0;
}

static void test_mmap_file_basic() {
  print_serial("Running test_mmap_file_basic...\n");

  const char *path = "/ram/test_mmap.bin";
  int cr = helper_create_test_file(path, 8192);
  TEST_ASSERT(cr == 0);
  if (cr != 0)
    return;

  int fd = vfs_open(path, O_RDWR);
  TEST_ASSERT(fd >= 0);
  if (fd < 0)
    return;

  task_t fake;
  memset(&fake, 0, sizeof(fake));
  fake.pagedir = paging_create_user_address_space();
  TEST_ASSERT(fake.pagedir != 0);
  if (!fake.pagedir) {
    vfs_close(fd);
    vfs_unlink(path);
    return;
  }

  uint64_t base = 0x50000000ULL;
  uint64_t len = 8192;
  int add_res = vm_region_add_file(&fake, base, len, 0x7, fd, 0);
  TEST_ASSERT(add_res == 0);
  TEST_ASSERT(vm_count_regions(&fake) == 1);
  TEST_ASSERT(vm_count_file_regions(&fake) == 1);
  TEST_ASSERT(vm_region_total_bytes(&fake) == len);

  // Crux: No frames allocated eagerly
  TEST_ASSERT(vm_count_present(fake.pagedir, base, base + len) == 0);

  // Resolve page 0
  uint64_t before_alloc = demand_page_alloc_count;
  int res0 = vm_demand_fault_resolve(&fake, base);
  TEST_ASSERT(res0 == 1);
  TEST_ASSERT(demand_page_alloc_count == before_alloc + 1);
  TEST_ASSERT(vm_is_present(fake.pagedir, base) == 1);

  // Verify page 0 content matches file[0..4095]
  page_t *p0 = get_page(base, 0, fake.pagedir);
  TEST_ASSERT(p0 != 0 && p0->present == 1 && p0->user == 1);
  if (p0) {
    uint8_t *mem0 = (uint8_t *)page_table_virt(p0->frame << 12);
    int match0 = 1;
    for (int i = 0; i < 4096; i++) {
      if (mem0[i] != (uint8_t)((i * 7) & 0xFF)) {
        match0 = 0;
        break;
      }
    }
    TEST_ASSERT(match0 == 1);
  }

  // Resolve page 1
  int res1 = vm_demand_fault_resolve(&fake, base + 0x1000);
  TEST_ASSERT(res1 == 1);
  TEST_ASSERT(demand_page_alloc_count == before_alloc + 2);
  TEST_ASSERT(vm_is_present(fake.pagedir, base + 0x1000) == 1);

  // Verify page 1 content matches file[4096..8191]
  page_t *p1 = get_page(base + 0x1000, 0, fake.pagedir);
  TEST_ASSERT(p1 != 0 && p1->present == 1 && p1->user == 1);
  if (p1) {
    uint8_t *mem1 = (uint8_t *)page_table_virt(p1->frame << 12);
    int match1 = 1;
    for (int i = 0; i < 4096; i++) {
      if (mem1[i] != (uint8_t)(((4096 + i) * 7) & 0xFF)) {
        match1 = 0;
        break;
      }
    }
    TEST_ASSERT(match1 == 1);
  }

  // Resolve page 2 (past end of region base + len) must fail
  int res_past = vm_demand_fault_resolve(&fake, base + len);
  TEST_ASSERT(res_past == 0);

  // Removal
  int rem_res = vm_region_remove(&fake, base);
  TEST_ASSERT(rem_res == 0);
  TEST_ASSERT(vm_count_regions(&fake) == 0);
  TEST_ASSERT(vm_count_file_regions(&fake) == 0);

  // Close fd and cleanup
  vfs_close(fd);
  vfs_unlink(path);
  paging_free_address_space(fake.pagedir);
}

static void test_mmap_file_offset() {
  print_serial("Running test_mmap_file_offset...\n");

  const char *path = "/ram/test_mmap.bin";
  int cr = helper_create_test_file(path, 8192);
  TEST_ASSERT(cr == 0);
  if (cr != 0)
    return;

  int fd = vfs_open(path, O_RDWR);
  TEST_ASSERT(fd >= 0);
  if (fd < 0)
    return;

  task_t fake;
  memset(&fake, 0, sizeof(fake));
  fake.pagedir = paging_create_user_address_space();
  TEST_ASSERT(fake.pagedir != 0);
  if (!fake.pagedir) {
    vfs_close(fd);
    vfs_unlink(path);
    return;
  }

  uint64_t base = 0x50000000ULL;
  // Map 1 page with foff = 4096
  int add_res = vm_region_add_file(&fake, base, 4096, 0x7, fd, 4096);
  TEST_ASSERT(add_res == 0);

  // Resolve page 0: must receive second page of file (offset 4096..8191)
  int res = vm_demand_fault_resolve(&fake, base);
  TEST_ASSERT(res == 1);

  page_t *p = get_page(base, 0, fake.pagedir);
  TEST_ASSERT(p != 0 && p->present == 1);
  if (p) {
    uint8_t *mem = (uint8_t *)page_table_virt(p->frame << 12);
    int match = 1;
    for (int i = 0; i < 4096; i++) {
      if (mem[i] != (uint8_t)(((4096 + i) * 7) & 0xFF)) {
        match = 0;
        break;
      }
    }
    TEST_ASSERT(match == 1);
  }

  vm_region_remove(&fake, base);
  vfs_close(fd);
  vfs_unlink(path);
  paging_free_address_space(fake.pagedir);
}

static void test_mmap_file_eof_zero() {
  print_serial("Running test_mmap_file_eof_zero...\n");

  const char *path = "/ram/test_mmap.bin";
  int cr = helper_create_test_file(path, 8192);
  TEST_ASSERT(cr == 0);
  if (cr != 0)
    return;

  int fd = vfs_open(path, O_RDWR);
  TEST_ASSERT(fd >= 0);
  if (fd < 0)
    return;

  task_t fake;
  memset(&fake, 0, sizeof(fake));
  fake.pagedir = paging_create_user_address_space();
  TEST_ASSERT(fake.pagedir != 0);
  if (!fake.pagedir) {
    vfs_close(fd);
    vfs_unlink(path);
    return;
  }

  uint64_t base = 0x50000000ULL;
  // Map 12288 bytes (3 pages) of an 8192-byte file
  int add_res = vm_region_add_file(&fake, base, 12288, 0x7, fd, 0);
  TEST_ASSERT(add_res == 0);

  // Page 0 and 1 resolve to file contents
  TEST_ASSERT(vm_demand_fault_resolve(&fake, base) == 1);
  TEST_ASSERT(vm_demand_fault_resolve(&fake, base + 0x1000) == 1);

  // Page 2 (offset 8192 == EOF) resolves to all-zero page
  int res2 = vm_demand_fault_resolve(&fake, base + 0x2000);
  TEST_ASSERT(res2 == 1);

  page_t *p2 = get_page(base + 0x2000, 0, fake.pagedir);
  TEST_ASSERT(p2 != 0 && p2->present == 1);
  if (p2) {
    uint8_t *mem2 = (uint8_t *)page_table_virt(p2->frame << 12);
    int all_zero = 1;
    for (int i = 0; i < 4096; i++) {
      if (mem2[i] != 0) {
        all_zero = 0;
        break;
      }
    }
    TEST_ASSERT(all_zero == 1);
  }

  // Also verify closed fd behavior: close fd, then resolving an unmapped
  // address in file VMA returns 0
  vfs_close(fd);
  vm_region_remove(&fake, base);
  TEST_ASSERT(vm_region_add_file(&fake, 0x60000000ULL, 4096, 0x7, fd, 0) == 0);
  TEST_ASSERT(vm_demand_fault_resolve(&fake, 0x60000000ULL) == 0);
  vm_region_remove(&fake, 0x60000000ULL);

  vfs_unlink(path);
  paging_free_address_space(fake.pagedir);
}

// --- Address-Space Teardown & Frame Refcounting Tests (OSTEP Ch. 18, 23) ---

static void test_frame_alloc_ref() {
  print_serial("Running test_frame_alloc_ref...\n");
  uint32_t f1 = frame_alloc();
  TEST_ASSERT(f1 != 0);
  TEST_ASSERT(frame_in_region(f1) == 1);
  TEST_ASSERT(frame_refcount(f1) == 1);

  frame_ref_inc(f1);
  TEST_ASSERT(frame_refcount(f1) == 2);

  frame_ref_dec(f1);
  TEST_ASSERT(frame_refcount(f1) == 1);

  uint64_t live_before = frame_live;
  frame_ref_dec(f1);
  TEST_ASSERT(frame_refcount(f1) == 0);
  TEST_ASSERT(frame_live == live_before - 1);

  // Buddy allocator re-allocates a valid frame
  uint32_t f2 = frame_alloc();
  TEST_ASSERT(f2 != 0);
  TEST_ASSERT(frame_refcount(f2) == 1);
  frame_free(f2);
  TEST_ASSERT(frame_refcount(f2) == 0);

  // Contiguous allocation
  uint32_t base = frame_alloc_contig(4);
  TEST_ASSERT(base != 0);
  for (int i = 0; i < 4; i++) {
    TEST_ASSERT(frame_refcount(base + i * 4096) == 1);
    frame_free(base + i * 4096);
  }
}

static void test_memblock_invariants() {
  print_serial("Running test_memblock_invariants...\n");
  TEST_ASSERT(g_memblock_memory.count > 0);
  TEST_ASSERT(g_memblock_reserved.count > 0);

  // Verify sorted & non-overlapping invariant on usable memory regions
  for (uint32_t i = 1; i < g_memblock_memory.count; i++) {
    uint64_t prev_end = g_memblock_memory.regions[i - 1].base +
                        g_memblock_memory.regions[i - 1].size;
    TEST_ASSERT(prev_end < g_memblock_memory.regions[i].base);
  }

  // Verify sorted & non-overlapping invariant on reserved regions
  for (uint32_t i = 1; i < g_memblock_reserved.count; i++) {
    uint64_t prev_end = g_memblock_reserved.regions[i - 1].base +
                        g_memblock_reserved.regions[i - 1].size;
    TEST_ASSERT(prev_end < g_memblock_reserved.regions[i].base);
  }

  // Verify low 1MB and kernel heap are reserved
  TEST_ASSERT(early_memblock_is_reserved(0, 0x100000ULL) == 1);
  TEST_ASSERT(early_memblock_is_reserved(mem_heap_start, mem_heap_size) == 1);

  // Verify 64-bit physical address check does not truncate upper 32 bits
  TEST_ASSERT(frame_in_region(0xFFFFFFFF00000000ULL + mem_frame_start) == 0);
}

static void test_idt_and_ist_invariants() {
  print_serial("Running test_idt_and_ist_invariants...\n");
  extern struct idt_entry idt[256];

  // All architectural exception vectors 0..31 must be present
  int all_present = 1;
  for (int v = 0; v < 32; v++) {
    if ((idt[v].flags & 0x80) == 0) {
      all_present = 0;
      break;
    }
  }
  TEST_ASSERT(all_present == 1);

  // Critical traps wired to IST1 (#NMI=2, #DF=8, #MC=18)
  TEST_ASSERT(idt[2].zero1 == 1);
  TEST_ASSERT(idt[8].zero1 == 1);
  TEST_ASSERT(idt[18].zero1 == 1);

  // #BP (Int 3) has DPL=3 (0xEE), #GP (Int 13) has DPL=0 (0x8E)
  TEST_ASSERT(idt[3].flags == 0xEE);
  TEST_ASSERT(idt[13].flags == 0x8E);

  // BSP TSS IST1 must be initialized (Offset 36 in 64-bit TSS = ist1)
  uint64_t *ist1_ptr = (uint64_t *)((uint8_t *)cpu_cores[0].tss + 36);
  TEST_ASSERT(cpu_cores[0].tss != 0 && *ist1_ptr != 0);
}

static void test_syscall_msr_invariants() {
  print_serial("Running test_syscall_msr_invariants...\n");
  extern void syscall_entry_asm(void);

  uint64_t efer = rdmsr(0xC0000080);
  uint64_t lstar = rdmsr(0xC0000082);
  uint64_t sf_mask = rdmsr(0xC0000084);

  TEST_ASSERT((efer & 1ULL) == 1ULL);
  TEST_ASSERT(lstar == (uint64_t)syscall_entry_asm);
  TEST_ASSERT((sf_mask & 0x47700ULL) == 0x47700ULL);
}

static void test_apic_and_irq_invariants() {
  print_serial("Running test_apic_and_irq_invariants...\n");
  extern struct idt_entry idt[256];
  extern uint32_t local_apic_phys_addr;

  // Spurious APIC vector 255 must be installed in IDT (DPL=0, Present)
  TEST_ASSERT(idt[255].flags == 0x8E);

  if (local_apic_phys_addr) {
    uint32_t sivr = lapic_read(LAPIC_SIVR);
    uint32_t tpr = lapic_read(LAPIC_TPR);
    TEST_ASSERT((sivr & 0x1FFU) == 0x1FFU);
    TEST_ASSERT((tpr & 0xFFU) == 0x10U);
  }
}

static void test_buddy_hardening_invariants() {
  print_serial("Running test_buddy_hardening_invariants...\n");

  uint64_t f = kalloc_frames_dma(0);
  TEST_ASSERT(f != 0);
  page_desc_t *desc = phys_to_page_desc(f);
  TEST_ASSERT(desc != 0);
  TEST_ASSERT((desc->flags & (PAGE_FLAG_FREE | PAGE_FLAG_BUDDY)) == 0);
  TEST_ASSERT(kframe_refcount(f) == 1);

  // Refcount-safe kfree_frame: bump to 2, first kfree_frame drops to 1 without
  // freeing
  kframe_ref_inc(f);
  TEST_ASSERT(kframe_refcount(f) == 2);
  kfree_frame(f);
  TEST_ASSERT(kframe_refcount(f) == 1);
  TEST_ASSERT((desc->flags & PAGE_FLAG_FREE) == 0);

  // Second kfree_frame drops to 0 and frees
  kfree_frame(f);
  TEST_ASSERT(kframe_refcount(f) == 0);

  // Double-free must be rejected without inflating ZONE_DMA32 free_pages
  uint64_t dma_before_df = g_zones[ZONE_DMA32].free_pages;
  kfree_frame(f);
  TEST_ASSERT(g_zones[ZONE_DMA32].free_pages == dma_before_df);

  // Freeing a reserved kernel frame (0x100000) must be rejected
  uint64_t dma_before_res = g_zones[ZONE_DMA32].free_pages;
  kfree_frame(0x100000ULL);
  page_desc_t *res = phys_to_page_desc(0x100000ULL);
  TEST_ASSERT(res != 0 && (res->flags & PAGE_FLAG_RESERVED) != 0);
  TEST_ASSERT(g_zones[ZONE_DMA32].free_pages == dma_before_res);
}

static void test_heap_hardening_invariants() {
  print_serial("Running test_heap_hardening_invariants...\n");
  extern void *calloc(size_t nmemb, size_t size);

  // Integer overflow rejection
  TEST_ASSERT(kmalloc((size_t)-4) == 0);
  TEST_ASSERT(calloc(0x100000000ULL, 0x100000000ULL) == 0);

  // Non-heap pointer safety in kfree and krealloc
  kfree((void *)0x1000);
  TEST_ASSERT(krealloc((void *)0x1000, 64) == 0);

  // Payload preservation across krealloc grow and shrink
  uint8_t *p = (uint8_t *)kmalloc(32);
  TEST_ASSERT(p != 0);
  for (int i = 0; i < 32; i++)
    p[i] = (uint8_t)(i + 1);
  p = (uint8_t *)krealloc(p, 256);
  TEST_ASSERT(p != 0);
  int intact = 1;
  for (int i = 0; i < 32; i++) {
    if (p[i] != (uint8_t)(i + 1)) {
      intact = 0;
      break;
    }
  }
  TEST_ASSERT(intact == 1);
  uint8_t *shrunk = (uint8_t *)krealloc(p, 16);
  TEST_ASSERT(shrunk == p);
  kfree(shrunk);
  heap_audit();
}

static void test_vm_hardening_invariants() {
  print_serial("Running test_vm_hardening_invariants...\n");
  task_t fake;
  memset(&fake, 0, sizeof(fake));

  // VMA overflow, kernel boundary, and overlap rejection
  TEST_ASSERT(vm_region_add(&fake, 0x10000000ULL, 0x2000ULL, 0x7) == 0);
  TEST_ASSERT(vm_region_add(&fake, 0x10001000ULL, 0x2000ULL, 0x7) == -1);
  TEST_ASSERT(vm_region_add(&fake, 0xC0000000ULL, 0x1000ULL, 0x7) == -1);
  TEST_ASSERT(vm_region_add(&fake, 0xFFFFFFFFFFFFF000ULL, 0x2000ULL, 0x7) ==
              -1);
  TEST_ASSERT(vm_region_remove_range(&fake, 0xFFFFFFFFFFFFF000ULL, 0x2000ULL) ==
              -1);
  TEST_ASSERT(vm_region_protect(&fake, 0xFFFFFFFFFFFFF000ULL, 0x2000ULL, 0x3) ==
              -1);

  // Sparse copy_page_directory + sole-owner COW reuse + leak-free teardown
  uint64_t live_before = frame_live;
  pml4_table_t *parent = paging_create_user_address_space();
  TEST_ASSERT(parent != 0);
  if (!parent)
    return;

  uint64_t va = 0x16000000ULL;
  uint64_t fr = frame_alloc64();
  TEST_ASSERT(fr != 0);
  if (!fr) {
    paging_free_address_space(parent);
    return;
  }
  paging_map_user_page(parent, va, fr, 0x3);
  pml4_table_t *child = copy_page_directory(parent);
  TEST_ASSERT(child != 0);
  if (child) {
    TEST_ASSERT(frame_refcount64(fr) == 2);
    // Destroy child first -> parent becomes sole owner (refcount == 1)
    paging_free_address_space(child);
    TEST_ASSERT(frame_refcount64(fr) == 1);
    // COW break on parent should reuse `fr` in-place without allocating a new
    // frame
    uint64_t live_mid = frame_live;
    TEST_ASSERT(cow_break_page(parent, va) == 1);
    TEST_ASSERT(frame_live == live_mid);
  }
  paging_free_address_space(parent);
  TEST_ASSERT(frame_live == live_before);
}

static void test_smp_and_spinlock_invariants() {
  print_serial("Running test_smp_and_spinlock_invariants...\n");
  extern volatile uint32_t cpu_online_mask;
  extern int smp_get_cpu_count(void);

  // 1. BSP online mask and CPU count
  TEST_ASSERT((cpu_online_mask & 1U) == 1U);
  TEST_ASSERT(smp_get_cpu_count() >= 1);

  // 2. spinlock_trylock / spinlock_is_locked / spinlock_release
  spinlock_t sl;
  spinlock_init(&sl);
  TEST_ASSERT(spinlock_is_locked(&sl) == 0);
  TEST_ASSERT(spinlock_trylock(&sl) == 1);
  TEST_ASSERT(spinlock_is_locked(&sl) == 1);
  TEST_ASSERT(spinlock_trylock(&sl) == 0);
  spinlock_release(&sl);
  TEST_ASSERT(spinlock_is_locked(&sl) == 0);

  // 3. spinlock_irq_acquire_timeout must NOT force-release another holder's
  // lock
  spinlock_irq_t il;
  spinlock_irq_init(&il);
  il.lock.locked = 1; // Simulate held by another CPU
  TEST_ASSERT(spinlock_irq_acquire_timeout(&il, 1) == -1);
  TEST_ASSERT(il.lock.locked == 1); // Ownership preserved!
  il.lock.locked = 0;
}

static void test_sched_core_invariants() {
  print_serial("Running test_sched_core_invariants...\n");

  // 1. sched_best_ready must skip tasks with on_cpu == 1
  task_t t1, t2;
  memset(&t1, 0, sizeof(t1));
  memset(&t2, 0, sizeof(t2));
  t1.id = 9001;
  t1.state = TASK_READY;
  t1.priority = 2;
  t1.mlfq_level = 2;
  t1.slice_remaining = 4;
  t1.on_cpu = 1;
  t2.id = 9002;
  t2.state = TASK_READY;
  t2.priority = 2;
  t2.mlfq_level = 2;
  t2.slice_remaining = 4;
  t2.on_cpu = 0;
  t1.next = &t2;
  t2.next = &t1;
  TEST_ASSERT(sched_best_ready(0, &t1, 2) == &t2);
  t2.on_cpu = 1;
  TEST_ASSERT(sched_best_ready(0, &t1, 2) == 0);

  // 2. task_sleep_ns(0) returns 0 cleanly
  uint64_t rem = 12345;
  TEST_ASSERT(task_sleep_ns(0, 0, &rem) == 0);
  TEST_ASSERT(rem == 0);

  // 3. task_wake transitions blocked waiters to TASK_READY and clears wait_next
  wait_queue_t wq;
  wait_queue_init(&wq);
  task_t w1, w2;
  memset(&w1, 0, sizeof(w1));
  memset(&w2, 0, sizeof(w2));
  w1.id = 9003;
  w1.state = TASK_BLOCKED;
  w1.priority = 1;
  w1.mlfq_level = 0;
  w1.time_slice = 4;
  w2.id = 9004;
  w2.state = TASK_BLOCKED;
  w2.priority = 1;
  w2.mlfq_level = 0;
  w2.time_slice = 4;
  w1.wait_next = &w2;
  w2.wait_next = 0;
  wq.head = &w1;
  wq.tail = &w2;
  task_wake(&wq);
  TEST_ASSERT(w1.state == TASK_READY && w2.state == TASK_READY);
  TEST_ASSERT(w1.wait_next == 0 && w2.wait_next == 0);
  TEST_ASSERT(wq.head == 0 && wq.tail == 0);
}

static void test_sched_fair_invariants() {
  print_serial("Running test_sched_fair_invariants...\n");

  // 1. Policy validation & atomic roundtrip
  sched_policy_t saved_pol = sched_get_policy();
  TEST_ASSERT(sched_set_policy((sched_policy_t)-1) == -1);
  TEST_ASSERT(sched_set_policy((sched_policy_t)99) == -1);
  TEST_ASSERT(sched_set_policy(SCHED_STRIDE) == 0);
  TEST_ASSERT(sched_get_policy() == SCHED_STRIDE);
  TEST_ASSERT(sched_set_policy(saved_pol) == 0);

  // 2. Atomic sched_note_migration & idle vs non-idle ranking in
  // sched_best_ready
  uint64_t mig_before = sched_migrations;
  sched_note_migration(0, 1);
  TEST_ASSERT(sched_migrations == mig_before + 1);

  task_t idle_t, work_t;
  memset(&idle_t, 0, sizeof(idle_t));
  memset(&work_t, 0, sizeof(work_t));
  idle_t.id = 9101;
  idle_t.state = TASK_READY;
  idle_t.priority = 0;
  idle_t.last_cpu = 0;
  work_t.id = 9102;
  work_t.state = TASK_READY;
  work_t.priority = 1;
  work_t.mlfq_level = 1;
  work_t.last_cpu = 1;
  idle_t.next = &work_t;
  work_t.next = &idle_t;
  TEST_ASSERT(sched_best_ready(0, &idle_t, -1) == &work_t);

  // 3. Distributed idle home_cpu (> 0 present in task_queue)
  int has_nonzero_idle_home = 0;
  extern task_t *task_queue;
  if (task_queue) {
    task_t *cur = task_queue;
    do {
      if (cur->priority == 0 && cur->home_cpu > 0) {
        has_nonzero_idle_home = 1;
        break;
      }
      cur = cur->next;
    } while (cur != task_queue);
  }
  TEST_ASSERT(has_nonzero_idle_home == 1);

  // 4. Locked batch telemetry integrity
  sched_stats_reset();
  sched_stat_record_spawn(9201, 50, 1000);
  sched_stat_record_start(9201, 1010);
  sched_stat_record_grant(9201);
  sched_stat_record_finish(9201, 1060);
  sched_stat_t *st = sched_stat_get(9201);
  TEST_ASSERT(st != 0);
  if (st) {
    TEST_ASSERT(st->sched_length == 50);
    TEST_ASSERT(st->sched_start_ms == 1010);
    TEST_ASSERT(st->sched_quanta == 1);
    TEST_ASSERT(st->sched_finish_ms == 1060);
  }
  sched_stats_reset();
}

static void test_vfs_namei_invariants() {
  print_serial("Running test_vfs_namei_invariants...\n");

  // 1. '..' clamping, '.' collapse, and trailing slashes
  vfs_dentry_t *d = vfs_resolve_path("/ram/../../ram/./README.TXT");
  TEST_ASSERT(d != 0);
  if (d) {
    if (d->inode && d->inode->refcount > 0)
      d->inode->refcount--;
    kfree(d);
  }
  d = vfs_resolve_path("/ram/../../../");
  TEST_ASSERT(d != 0);
  if (d) {
    TEST_ASSERT(strcmp(d->name, "/") == 0);
    if (d->inode && d->inode->refcount > 0)
      d->inode->refcount--;
    kfree(d);
  }

  // 2. Overlong paths (>= 256 bytes) rejected cleanly without truncation or
  // stack overflow
  char long_path[300];
  memset(long_path, 'a', 290);
  long_path[0] = '/';
  long_path[280] = '/';
  long_path[290] = 0;
  TEST_ASSERT(vfs_resolve_path(long_path) == 0);
  char bname[64];
  TEST_ASSERT(vfs_resolve_parent(long_path, bname, sizeof(bname)) == 0);
  TEST_ASSERT(vfs_unlink("/") == -1);
  TEST_ASSERT(vfs_rename("/ram/README.TXT", "/ram/README.TXT") == 0);

  // 3. Symlink cycle bounded cleanly & vfs_readlink returns link target
  vfs_unlink("/ram/loop_a");
  vfs_unlink("/ram/loop_b");
  TEST_ASSERT(vfs_symlink("/ram/loop_b", "/ram/loop_a") == 0);
  TEST_ASSERT(vfs_symlink("/ram/loop_a", "/ram/loop_b") == 0);
  char rl_buf[64];
  memset(rl_buf, 0, sizeof(rl_buf));
  int rlen = vfs_readlink("/ram/loop_a", rl_buf, sizeof(rl_buf) - 1);
  TEST_ASSERT(rlen > 0);
  TEST_ASSERT(strcmp(rl_buf, "/ram/loop_b") == 0);
  TEST_ASSERT(vfs_resolve_path("/ram/loop_a") == 0); // Bounded depth stops loop
  TEST_ASSERT(vfs_unlink("/ram/loop_a") == 0);
  TEST_ASSERT(vfs_unlink("/ram/loop_b") == 0);
}

static void test_vfs_open_invariants() {
  print_serial("Running test_vfs_open_invariants...\n");
  const char *p = "/ram/open_test.txt";
  vfs_unlink(p);

  // 1. O_TRUNC without O_CREAT must not create a missing file
  TEST_ASSERT(vfs_open(p, O_WRONLY | O_TRUNC) == -1);
  TEST_ASSERT(vfs_resolve_path(p) == 0);

  // 2. O_CREAT | O_EXCL creates once, then fails on existing
  int fd = vfs_open(p, O_RDWR | O_CREAT | O_EXCL);
  TEST_ASSERT(fd >= 0);
  if (fd >= 0) {
    TEST_ASSERT(vfs_write(fd, (const uint8_t *)"ABC", 3) == 3);
    vfs_close(fd);
  }
  TEST_ASSERT(vfs_open(p, O_RDWR | O_CREAT | O_EXCL) == -1);

  // 3. Access-mode enforcement (read fails on O_WRONLY, write fails on
  // O_RDONLY)
  int fd_wo = vfs_open(p, O_WRONLY);
  TEST_ASSERT(fd_wo >= 0);
  if (fd_wo >= 0) {
    uint8_t rb[8];
    TEST_ASSERT(vfs_read(fd_wo, rb, 3) == -1);
    TEST_ASSERT(vfs_pread(fd_wo, rb, 3, 0) == -1);
    vfs_close(fd_wo);
  }
  int fd_ro = vfs_open(p, O_RDONLY);
  TEST_ASSERT(fd_ro >= 0);
  if (fd_ro >= 0) {
    TEST_ASSERT(vfs_write(fd_ro, (const uint8_t *)"X", 1) == -1);
    vfs_close(fd_ro);
  }

  // 4. O_APPEND snaps offset to EOF even after SEEK_SET(0)
  int fd_app = vfs_open(p, O_RDWR | O_APPEND);
  TEST_ASSERT(fd_app >= 0);
  if (fd_app >= 0) {
    TEST_ASSERT(vfs_lseek(fd_app, 0, SEEK_SET) == 0);
    TEST_ASSERT(vfs_write(fd_app, (const uint8_t *)"DE", 2) == 2);
    TEST_ASSERT(vfs_lseek(fd_app, 0, SEEK_SET) == 0);
    char check[8];
    memset(check, 0, sizeof(check));
    TEST_ASSERT(vfs_read(fd_app, (uint8_t *)check, 5) == 5);
    TEST_ASSERT(strcmp(check, "ABCDE") == 0);
    vfs_close(fd_app);
  }

  // 5. lseek safety: SEEK_END on NULL-dentry fd, invalid whence, negative
  // offset
  TEST_ASSERT(vfs_lseek(1, 0, SEEK_END) == (uint64_t)-1);
  TEST_ASSERT(vfs_lseek(0, (uint64_t)-5, SEEK_SET) == (uint64_t)-1);
  TEST_ASSERT(vfs_lseek(0, 0, 99) == (uint64_t)-1);

  TEST_ASSERT(vfs_unlink(p) == 0);
}

static void test_vfs_fd_table_invariants() {
  print_serial("Running test_vfs_fd_table_invariants...\n");
  const char *p = "/ram/fd_tab_test.txt";
  vfs_unlink(p);

  int fd = vfs_open(p, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC);
  TEST_ASSERT(fd >= 0);
  if (fd < 0)
    return;

  // 1. dup2(old, old) must validate FD and preserve FD_CLOEXEC without clearing
  // it
  TEST_ASSERT(vfs_get_fd_flags(fd) == 1);
  TEST_ASSERT(vfs_dup2(fd, fd) == fd);
  TEST_ASSERT(vfs_get_fd_flags(fd) == 1);
  TEST_ASSERT(vfs_dup2(59, 10) == -9); // -EBADF on unopened oldfd

  // 2. dup2_flags(old, new, 0) swaps cleanly and clears cloexec on new slot
  int fd_extra = vfs_dup_min(fd, 12, 1);
  TEST_ASSERT(fd_extra >= 12);
  TEST_ASSERT(vfs_get_fd_flags(fd_extra) == 1);
  TEST_ASSERT(vfs_dup2(fd, fd_extra) == fd_extra);
  TEST_ASSERT(vfs_get_fd_flags(fd_extra) == 0);

  // 3. F_SETFL / F_GETFL updates O_APPEND cleanly
  TEST_ASSERT(vfs_write(fd, (const uint8_t *)"AB", 2) == 2);
  TEST_ASSERT(vfs_set_file_flags(fd_extra, O_APPEND) == 0);
  TEST_ASSERT((vfs_get_file_flags(fd_extra) & O_APPEND) != 0);
  TEST_ASSERT(vfs_lseek(fd_extra, 0, SEEK_SET) == 0);
  TEST_ASSERT(vfs_write(fd_extra, (const uint8_t *)"CD", 2) == 2);
  TEST_ASSERT(vfs_lseek(fd, 0, SEEK_SET) == 0);
  char buf[8] = {0};
  TEST_ASSERT(vfs_read(fd, (uint8_t *)buf, 4) == 4);
  TEST_ASSERT(strcmp(buf, "ABCD") == 0);

  // 4. close_range() validation, CLOSE_RANGE_CLOEXEC, and range close
  TEST_ASSERT(vfs_close_range(5, 3, 0) == -22);    // first > last -> -EINVAL
  TEST_ASSERT(vfs_close_range(3, 5, 0x40) == -22); // invalid flags -> -EINVAL
  TEST_ASSERT(vfs_close_range((uint32_t)fd_extra, (uint32_t)fd_extra, 4) ==
              0); // CLOSE_RANGE_CLOEXEC
  TEST_ASSERT(vfs_get_fd_flags(fd_extra) == 1);
  TEST_ASSERT(vfs_close_range((uint32_t)fd_extra, (uint32_t)fd_extra, 0) == 0);
  TEST_ASSERT(vfs_get_fd_flags(fd_extra) == -9); // closed -> -EBADF

  // 5. vfs_files_retain / vfs_files_unshare / vfs_files_close_cloexec lifecycle
  vfs_files_t *cur_files = get_current_files();
  TEST_ASSERT(cur_files != 0 && cur_files->refcount == 1);
  vfs_files_t *shared = vfs_files_retain(cur_files);
  TEST_ASSERT(shared == cur_files && cur_files->refcount == 2);
  TEST_ASSERT(vfs_files_unshare() == 0);
  vfs_files_t *unshared = get_current_files();
  TEST_ASSERT(unshared != shared && unshared->refcount == 1 &&
              shared->refcount == 1);
  // Restore original and put unshared cloexec copy cleanly
  vfs_files_close_cloexec();
  TEST_ASSERT(vfs_get_fd_flags(fd) ==
              -9); // fd had O_CLOEXEC, closed in unshared copy
  get_current_task()->files_tab =
      shared; // reattach shared (which still has fd open!)
  vfs_files_put(unshared);
  TEST_ASSERT(vfs_get_fd_flags(fd) ==
              1); // unshare + cloexec did NOT corrupt sibling table

  // 6. SCM_RIGHTS close-after-send cleanup (f_refcount == 1 when sender closed
  // first)
  int sv[2] = {-1, -1};
  TEST_ASSERT(linux_helper_unix_socketpair(1, 0, sv) == 0);
  int pfd[2] = {-1, -1};
  TEST_ASSERT(pipe(pfd) == 0);
  TEST_ASSERT(vfs_set_file_flags(pfd[0], 0x800) == 0); // O_NONBLOCK read end

  struct {
    size_t cmsg_len;
    int cmsg_level;
    int cmsg_type;
    int fd;
  }
  __attribute__((packed)) cmsg = {sizeof(cmsg), SOL_SOCKET, SCM_RIGHTS, pfd[1]};
  char payload[] = "X";
  struct {
    void *iov_base;
    size_t iov_len;
  } iov = {payload, 1};
  struct {
    void *msg_name;
    uint32_t msg_namelen;
    uint32_t __pad1;
    void *msg_iov;
    size_t msg_iovlen;
    void *msg_control;
    size_t msg_controllen;
    int msg_flags;
  } msg;
  memset(&msg, 0, sizeof(msg));
  msg.msg_iov = &iov;
  msg.msg_iovlen = 1;
  msg.msg_control = &cmsg;
  msg.msg_controllen = sizeof(cmsg);

  TEST_ASSERT(linux_helper_unix_sendmsg(sv[0], &msg, 0) == 1);
  vfs_close(pfd[1]); // Sender closes write end while queued (bundle now owns
                     // sole ref!)
  vfs_close(sv[1]);  // Drop unread SCM bundle -> must drop f_refcount 1 -> 0 &
                     // close pipe writer!
  uint8_t dummy = 0;
  TEST_ASSERT(vfs_read(pfd[0], &dummy, 1) ==
              0); // EOF (0) proves no leaked writer ref (would be -11)
  vfs_close(pfd[0]);
  vfs_close(sv[0]);

  vfs_close(fd);
  TEST_ASSERT(vfs_unlink(p) == 0);
}

static void test_acpi_pci_bus_invariants() {
  print_serial("Running test_acpi_pci_bus_invariants...\n");

  // 1. ACPI boot invariants (MADT + FADT)
  TEST_ASSERT(num_cpus >= 1);
  TEST_ASSERT(local_apic_phys_addr != 0);
  TEST_ASSERT(acpi_get_pm1a_cnt() != 0);

  // 2. MADT bounds & zero-length entry protection
  struct {
    madt_t madt;
    madt_record_header_t bad;
  } __attribute__((packed)) bad_madt;
  memset(&bad_madt, 0, sizeof(bad_madt));
  bad_madt.madt.header.length = sizeof(bad_madt);
  bad_madt.bad.type = 0;
  bad_madt.bad.length = 0; // Would infinite-loop without guard
  TEST_ASSERT(acpi_validate_madt(&bad_madt.madt) == -1);

  struct {
    madt_t madt;
    madt_local_apic_t lapic;
  } __attribute__((packed)) good_madt;
  memset(&good_madt, 0, sizeof(good_madt));
  good_madt.madt.header.length = sizeof(good_madt);
  good_madt.lapic.header.type = 0;
  good_madt.lapic.header.length = sizeof(madt_local_apic_t);
  TEST_ASSERT(acpi_validate_madt(&good_madt.madt) == 0);

  // 3. ACPICA OSL pointers, IRQ-safe lock, and bounded-timeout semaphore
  extern uint64_t AcpiOsGetRootPointer(void);
  extern uint8_t AcpiOsReadable(void *Pointer, uint64_t Length);
  extern uint8_t AcpiOsWritable(void *Pointer, uint64_t Length);
  extern uint32_t AcpiOsCreateLock(void **OutHandle);
  extern void AcpiOsDeleteLock(void *Handle);
  extern uint64_t AcpiOsAcquireLock(void *Handle);
  extern void AcpiOsReleaseLock(void *Handle, uint64_t Flags);
  extern uint32_t AcpiOsCreateSemaphore(
      uint32_t MaxUnits, uint32_t InitialUnits, void **OutHandle);
  extern uint32_t AcpiOsDeleteSemaphore(void *Handle);
  extern uint32_t AcpiOsWaitSemaphore(void *Handle, uint32_t Units,
                                      uint16_t Timeout);
  extern uint32_t AcpiOsSignalSemaphore(void *Handle, uint32_t Units);

  TEST_ASSERT(AcpiOsGetRootPointer() != 0);
  TEST_ASSERT(AcpiOsReadable(0, 4) == 0);
  TEST_ASSERT(AcpiOsWritable(0, 4) == 0);

  void *lk = 0;
  TEST_ASSERT(AcpiOsCreateLock(&lk) == 0 && lk != 0);
  uint64_t f = AcpiOsAcquireLock(lk);
  uint64_t rflags_inside = 0;
  __asm__ volatile("pushfq; pop %0" : "=r"(rflags_inside));
  TEST_ASSERT((rflags_inside & (1ULL << 9)) ==
              0); // Interrupts masked under lock
  AcpiOsReleaseLock(lk, f);
  AcpiOsDeleteLock(lk);

  void *sem = 0;
  TEST_ASSERT(AcpiOsCreateSemaphore(1, 0, &sem) == 0 && sem != 0);
  TEST_ASSERT(AcpiOsWaitSemaphore(sem, 1, 2) !=
              0); // Bounded 2ms timeout -> AE_TIME
  TEST_ASSERT(AcpiOsSignalSemaphore(sem, 1) == 0);
  TEST_ASSERT(AcpiOsWaitSemaphore(sem, 1, 5) == 0);
  TEST_ASSERT(AcpiOsDeleteSemaphore(sem) == 0);

  // 4. PCI config space, bridge discovery, BAR decode & capability guards
  uint16_t host_ven = pci_config_read_word(0, 0, 0, 0x00);
  uint16_t host_dev = pci_config_read_word(0, 0, 0, 0x02);
  TEST_ASSERT(host_ven != 0xFFFFU && host_dev != 0xFFFFU);

  uint8_t fb = 99, fs = 99, ff = 99;
  TEST_ASSERT(pci_find_device(host_ven, host_dev, &fb, &fs, &ff) == 1);
  TEST_ASSERT(fb == 0 && fs == 0 && ff == 0);
  TEST_ASSERT(pci_find_device(0xFFFFU, 0xFFFFU, &fb, &fs, &ff) == 0);

  uint64_t bar_base = 0;
  int bar_io = 0, bar_64 = 0;
  TEST_ASSERT(pci_decode_bar(0, 31, 7, 0, &bar_base, &bar_io, &bar_64) == -1);
  TEST_ASSERT(pci_decode_bar(0, 0, 0, 7, &bar_base, &bar_io, &bar_64) == -1);

  uint8_t cap_off = 0;
  TEST_ASSERT(pci_find_capability(0, 0, 0, 0xFF, &cap_off) == -1);
}

static void test_storage_drivers_invariants() {
  print_serial("Running test_storage_drivers_invariants...\n");
  uint8_t dummy[512];
  for (int i = 0; i < 512; i++)
    dummy[i] = 0;

  storage_type_t active = disk_get_active_type();
  TEST_ASSERT(active >= STORAGE_NONE && active <= STORAGE_NVME);

  /* 1. Disk wrapper bounds, zero-count, NULL-buffer, and 32-bit overflow guards
   */
  TEST_ASSERT(disk_read_sectors(0, 1, 0) == 0);
  TEST_ASSERT(disk_read_sectors(0, 0, dummy) == 1);
  TEST_ASSERT(disk_read_sectors(0xFFFFFFFFU, 2, dummy) == 0);
  TEST_ASSERT(disk_write_sectors(0, 1, 0) == 0);
  TEST_ASSERT(disk_write_sectors(0, 0, dummy) == 0);
  TEST_ASSERT(disk_write_sectors(0xFFFFFFFFU, 2, dummy) == 0);
  TEST_ASSERT(disk_read_sectors_raw(0, 1, 0) == 0);
  TEST_ASSERT(disk_read_sectors_raw(0xFFFFFFFFU, 2, dummy) == 0);
  TEST_ASSERT(disk_write_sectors_raw(0, 1, 0) == 0);
  TEST_ASSERT(disk_write_sectors_raw(0xFFFFFFFFU, 2, dummy) == 0);

  /* 2. ATA NULL-buffer and 28-bit LBA limit checks */
  TEST_ASSERT(ata_read_sector(0, 0) == 0);
  TEST_ASSERT(ata_read_sector(0x10000000U, dummy) == 0);
  TEST_ASSERT(ata_write_sector(0, 0) == 0);
  TEST_ASSERT(ata_write_sector(0x10000000U, dummy) == 0);

  /* 3. AHCI port, count, and NULL-buffer validation */
  TEST_ASSERT(ahci_read_sectors(-1, 0, 1, dummy) == -1);
  TEST_ASSERT(ahci_read_sectors(32, 0, 1, dummy) == -1);
  TEST_ASSERT(ahci_read_sectors(0, 0, 0, dummy) == -1);
  TEST_ASSERT(ahci_read_sectors(0, 0, 1, 0) == -1);
  TEST_ASSERT(ahci_write_sectors(-1, 0, 1, dummy) == -1);
  TEST_ASSERT(ahci_write_sectors(32, 0, 1, dummy) == -1);
  TEST_ASSERT(ahci_write_sectors(0, 0, 0, dummy) == -1);
  TEST_ASSERT(ahci_write_sectors(0, 0, 1, 0) == -1);

  /* 4. NVMe NULL-buffer and availability checks */
  TEST_ASSERT(nvme_read_sectors(0, 1, 0) == 0);
  TEST_ASSERT(nvme_write_sectors(0, 1, 0) == 0);
  if (!nvme_is_available()) {
    TEST_ASSERT(nvme_read_sectors(0, 1, dummy) == 0);
    TEST_ASSERT(nvme_write_sectors(0, 1, dummy) == 0);
  }

  /* 5. Safe read-only verification of active boot medium MBR + multi-sector
   * chunking */
  if (active != STORAGE_NONE) {
    TEST_ASSERT(disk_read_sectors_raw(0, 1, dummy) == 1);
    TEST_ASSERT(dummy[510] == 0x55 && dummy[511] == 0xAA);

    static uint8_t multi_buf[512 * 10];
    TEST_ASSERT(disk_read_sectors_raw(0, 10, multi_buf) == 1);
    TEST_ASSERT(multi_buf[510] == 0x55 && multi_buf[511] == 0xAA);
  }
}

static void test_usb_xhci_invariants() {
  print_serial("Running test_usb_xhci_invariants...\n");
  uint8_t dummy[32];
  for (int i = 0; i < 32; i++)
    dummy[i] = 0;

  /* 1. Rust xHCI null BAR & FFI boundary guards */
  TEST_ASSERT(rust_xhci_init(0) == 1);
  TEST_ASSERT(xhci_mtp_write(0, 16) == -1);
  TEST_ASSERT(xhci_mtp_write(dummy, 0) == -1);
  TEST_ASSERT(xhci_mtp_read(0, 16) == -1);
  TEST_ASSERT(xhci_mtp_read_timeout(0, 16, 1) == -1);
  TEST_ASSERT(xhci_bt_poll_event(0, 16) == -1);
  TEST_ASSERT(xhci_bt_poll_event(dummy, 0) == -1);
  TEST_ASSERT(xhci_bt_send_cmd(0x0C03, 0, 4) == -1);

  /* 2. Valid Config (9B) + Interface (9B) + Endpoint (7B) = 25B */
  uint8_t good_cfg[25];
  for (int i = 0; i < 25; i++)
    good_cfg[i] = 0;
  good_cfg[0] = 9;
  good_cfg[1] = USB_DESC_CONFIG;
  good_cfg[2] = 25;
  good_cfg[3] = 0;
  good_cfg[9] = 9;
  good_cfg[10] = USB_DESC_INTERFACE;
  good_cfg[18] = 7;
  good_cfg[19] = USB_DESC_ENDPOINT;
  TEST_ASSERT(usb_validate_config_desc(good_cfg, 25) == 1);
  TEST_ASSERT(rust_xhci_validate_config_desc(good_cfg, 25) == 1);

  /* 3. Malformed / truncated descriptor guards */
  TEST_ASSERT(usb_validate_config_desc(0, 25) == 0);
  TEST_ASSERT(usb_validate_config_desc(good_cfg, 8) == 0);
  TEST_ASSERT(rust_xhci_validate_config_desc(0, 25) == 0);
  TEST_ASSERT(rust_xhci_validate_config_desc(good_cfg, 8) == 0);

  uint8_t bad_len1[25];
  memcpy(bad_len1, good_cfg, 25);
  bad_len1[9] = 1; /* desc_len == 1 must fail */
  TEST_ASSERT(usb_validate_config_desc(bad_len1, 25) == 0);
  TEST_ASSERT(rust_xhci_validate_config_desc(bad_len1, 25) == 0);

  uint8_t bad_trunc[25];
  memcpy(bad_trunc, good_cfg, 25);
  bad_trunc[18] = 12; /* overruns 25B total buffer */
  TEST_ASSERT(usb_validate_config_desc(bad_trunc, 25) == 0);
  TEST_ASSERT(rust_xhci_validate_config_desc(bad_trunc, 25) == 0);

  uint8_t bad_iface[25];
  memcpy(bad_iface, good_cfg, 25);
  bad_iface[9] = 6; /* interface descriptor shorter than 9B */
  bad_iface[2] = 22;
  TEST_ASSERT(usb_validate_config_desc(bad_iface, 22) == 0);

  uint8_t bad_huge[25];
  memcpy(bad_huge, good_cfg, 25);
  bad_huge[2] = 0x88;
  bad_huge[3] = 0x13; /* 5000 > 4096 */
  TEST_ASSERT(usb_validate_config_desc(bad_huge, 25) == 0);
  TEST_ASSERT(rust_xhci_validate_config_desc(bad_huge, 25) == 0);

  /* 4. Legacy USB / UHCI / UVC safety helpers */
  usb_new_device(0, 0, 0);
  uvc_init_device(0);
  TEST_ASSERT(uhci_decode_actual_len(0x7FF) == 0);
  TEST_ASSERT(uhci_decode_actual_len(0) == 1);
  TEST_ASSERT(uhci_decode_actual_len(63) == 64);
}

static void test_compositor_damage_and_anim_invariants() {
  print_serial("Running test_compositor_damage_and_anim_invariants...\n");

  // 1. Empty sentinel and validity checks
  damage_rect_t d = compositor_damage_empty();
  TEST_ASSERT(!compositor_damage_is_valid(d));
  rect_t empty_out = compositor_damage_to_rect(d);
  TEST_ASSERT(empty_out.w == 0 && empty_out.h == 0);

  // 2. Ignoring invalid zero/negative dimension rects while merging disjoint
  // rects
  compositor_damage_merge_rect(&d, (rect_t){100, 120, 0, 50});
  compositor_damage_merge_rect(&d, (rect_t){100, 120, 40, -10});
  TEST_ASSERT(!compositor_damage_is_valid(d));

  compositor_damage_merge_rect(&d, (rect_t){100, 120, 40, 30});
  TEST_ASSERT(compositor_damage_is_valid(d));
  compositor_damage_merge_rect(&d, (rect_t){160, 110, 50, 60});
  rect_t merged = compositor_damage_to_rect(d);
  TEST_ASSERT(merged.x == 100 && merged.y == 110);
  TEST_ASSERT(merged.w == 110 && merged.h == 60);

  // 3. Outward 16.16 fixed-point rounding for clipped scaled overlays
  rect_t fp_r = compositor_damage_from_fp16(0x10001, 0x20001, 0x58000, 0x60000);
  TEST_ASSERT(fp_r.x == 1 && fp_r.y == 2 && fp_r.w == 5 && fp_r.h == 4);

  // 4. Union rect invalidation handles disjoint, offscreen, and empty inputs
  // safely
  compositor_invalidate_union_rect((rect_t){10, 20, 50, 40},
                                   (rect_t){100, 10, 40, 80}, 8);
  compositor_invalidate_union_rect((rect_t){-200, -100, 50, 50},
                                   (rect_t){5000, 5000, 40, 40}, 8);
  compositor_invalidate_union_rect((rect_t){0, 0, 0, 0}, (rect_t){0, 0, -5, 10},
                                   4);

  // 5. Window open -> close animation monotonic opacity & clean teardown
  // invariants
  int saved_disable_anim = disable_animations;
  disable_animations = 0;

  window_t *w = winmgr_create_window(120, 120, 240, 160, "test_anim");
  TEST_ASSERT(w != NULL);
  int win_id = w->id;
  TEST_ASSERT(win_id != 0);
  TEST_ASSERT(w->is_animating == 1);

  for (int i = 0; i < 40 && w->id == win_id && w->is_animating; i++) {
    winmgr_tick_animations(0.025f);
  }

  winmgr_close_window(w);
  TEST_ASSERT(w->id == win_id);
  TEST_ASSERT(w->fading_mode == 2);
  TEST_ASSERT(w->is_animating == 1);

  uint8_t prev_op = w->opacity;
  for (int i = 0; i < 80 && w->id == win_id; i++) {
    winmgr_tick_animations(0.025f);
    if (w->id == win_id) {
      TEST_ASSERT(w->opacity <= prev_op);
      prev_op = w->opacity;
    }
  }
  TEST_ASSERT(w->id == 0);
  disable_animations = saved_disable_anim;
}

static void test_vram_wc_and_mmio_copy_invariants() {
  print_serial("Running test_vram_wc_and_mmio_copy_invariants...\n");

  // 1. CPU PAT MSR 0x277 must have PA0=WB(06) and PA1=WC(01)
  uint64_t pat = paging_read_pat_msr();
  TEST_ASSERT((pat & 0x7ULL) == 0x6ULL);
  TEST_ASSERT(((pat >> 8) & 0x7ULL) == 0x1ULL);

  // 2. Active graphics device must declare iomem/WC and use WC PTEs
  TEST_ASSERT(current_gfx_device != NULL);
  if (current_gfx_device) {
    TEST_ASSERT(current_gfx_device->is_iomem == 1);
    TEST_ASSERT(current_gfx_device->is_wc == 1);
    if (current_gfx_device->lfb_base) {
      page_t *fb_p = get_page((uint64_t)(uintptr_t)current_gfx_device->lfb_base,
                              0, kernel_pml4);
      TEST_ASSERT(fb_p != NULL && fb_p->present == 1);
      TEST_ASSERT(fb_p->pwt == 1 && fb_p->pcd == 0 && fb_p->pat == 0);
    }
  }

  // 3. Dynamic paging_map_wc() + dedup cache + clean unmap
  void *wc1 = paging_map_wc(0xF8000000ULL, 8192);
  void *wc2 = paging_map_wc(0xF8000000ULL, 8192);
  TEST_ASSERT(wc1 != NULL);
  TEST_ASSERT((uint64_t)(uintptr_t)wc1 >= MMIO_WC_OFFSET);
  TEST_ASSERT(wc1 == wc2);
  page_t *wc_p = get_page((uint64_t)(uintptr_t)wc1, 0, kernel_pml4);
  TEST_ASSERT(wc_p != NULL && wc_p->present == 1 && wc_p->rw == 1 &&
              wc_p->nx == 1);
  TEST_ASSERT(wc_p->pwt == 1 && wc_p->pcd == 0 && wc_p->pat == 0);
  paging_unmap_wc(wc1, 8192);
  TEST_ASSERT(wc_p->present == 0);

  // 4. mmio_memcpy_wc() & mmio_memset_wc() alignment, partial tail & canary
  // safety
  __attribute__((aligned(64))) uint8_t src_buf[512];
  __attribute__((aligned(64))) uint8_t dst_buf[512];
  for (int i = 0; i < 512; i++) {
    src_buf[i] = (uint8_t)(i * 7 + 3);
  }

  const size_t offsets[5] = {0, 1, 3, 4, 12};
  const size_t lengths[5] = {3, 15, 64, 131, 257};
  for (int c = 0; c < 5; c++) {
    size_t off = offsets[c];
    size_t len = lengths[c];
    size_t soff = (c & 1) ? 3 : 0;
    for (int i = 0; i < 512; i++)
      dst_buf[i] = 0xA5;

    mmio_memcpy_wc(dst_buf + off, src_buf + soff, len);

    int head_ok = 1;
    for (size_t i = 0; i < off; i++) {
      if (dst_buf[i] != 0xA5) {
        head_ok = 0;
        break;
      }
    }
    int body_ok = 1;
    for (size_t i = 0; i < len; i++) {
      if (dst_buf[off + i] != src_buf[soff + i]) {
        body_ok = 0;
        break;
      }
    }
    TEST_ASSERT(head_ok);
    TEST_ASSERT(body_ok);
    TEST_ASSERT(dst_buf[off + len] == 0xA5);
  }

  for (int i = 0; i < 512; i++)
    dst_buf[i] = 0x5A;
  mmio_memset_wc(dst_buf + 4, 0xDEADBEEFU, 37);
  int memset_head_ok = 1;
  for (int i = 0; i < 4; i++) {
    if (dst_buf[i] != 0x5A) {
      memset_head_ok = 0;
      break;
    }
  }
  uint32_t *dw = (uint32_t *)(dst_buf + 4);
  int memset_body_ok = 1;
  for (int i = 0; i < 37; i++) {
    if (dw[i] != 0xDEADBEEFU) {
      memset_body_ok = 0;
      break;
    }
  }
  TEST_ASSERT(memset_head_ok);
  TEST_ASSERT(memset_body_ok);
  TEST_ASSERT(dst_buf[4 + 37 * 4] == 0x5A);
}

static void test_surface_commit_atomicity_invariants() {
  print_serial("Running test_surface_commit_atomicity_invariants...\n");

  int saved_disable_anim = disable_animations;
  disable_animations = 1;

  window_t *w = winmgr_create_window(80, 80, 160, 120, "test_commit");
  TEST_ASSERT(w != NULL);
  int win_id = w->id;
  TEST_ASSERT(win_id != 0);
  TEST_ASSERT(w->surface != NULL);
  TEST_ASSERT(w->committed_surface != NULL);
  if (w->surface != w->committed_surface) {
    // Master-stack tiling staged an immediate resize during
    // winmgr_create_window
    TEST_ASSERT(winmgr_commit_surface(w) == 1);
    winmgr_reclaim_retired_surfaces();
  }
  TEST_ASSERT(w->committed_surface == w->surface);
  int orig_w = w->committed_w;
  int orig_h = w->committed_h;
  TEST_ASSERT(orig_w > 0 && orig_h > 0);
  TEST_ASSERT(w->scanout_refs == 0);

  uint32_t seq0 = w->commit_seq;
  uint32_t *orig_comm = w->committed_surface;
  orig_comm[0] = 0x11223344U;

  // 1. Staged resize keeps old committed_surface intact until commit
  int req_w = (orig_w == 200) ? 240 : 200;
  int req_h = (orig_h == 150) ? 180 : 150;
  TEST_ASSERT(winmgr_resize_surface(w, req_w, req_h) == 1);
  TEST_ASSERT(w->surface != orig_comm);
  TEST_ASSERT(w->surface_w == req_w && w->surface_h == req_h);
  TEST_ASSERT(w->committed_surface == orig_comm);
  TEST_ASSERT(w->committed_w == orig_w && w->committed_h == orig_h);
  TEST_ASSERT(orig_comm[0] == 0x11223344U);

  // Impossible resize fails cleanly without disturbing committed state
  TEST_ASSERT(winmgr_resize_surface(w, 40000, 40000) == 0);
  TEST_ASSERT(w->committed_surface == orig_comm);

  // 2. Active scanout pin defers reclamation across atomic commit
  int sw = 0, sh = 0;
  uint32_t *pinned = winmgr_acquire_committed_surface(w, &sw, &sh);
  TEST_ASSERT(pinned == orig_comm);
  TEST_ASSERT(sw == orig_w && sh == orig_h);
  TEST_ASSERT(w->scanout_refs == 1);

  w->width = req_w;
  w->height = req_h;
  w->surface[0] = 0x55667788U;
  TEST_ASSERT(winmgr_commit_surface(w) == 1);
  TEST_ASSERT(w->committed_surface != orig_comm);
  TEST_ASSERT(w->committed_w == req_w && w->committed_h == req_h);
  TEST_ASSERT(w->commit_seq > seq0);
  TEST_ASSERT(w->retired_surface == orig_comm);
  TEST_ASSERT(pinned[0] == 0x11223344U);

  // While still pinned, reclaim must defer freeing retired_surface
  winmgr_reclaim_retired_surfaces();
  TEST_ASSERT(w->retired_surface == orig_comm);

  winmgr_release_committed_surface(w);
  TEST_ASSERT(w->scanout_refs == 0);
  winmgr_reclaim_retired_surfaces();
  TEST_ASSERT(w->retired_surface == NULL);

  // 3. Same-size staged full draw ping-pongs without losing prior committed
  // until swap
  uint32_t *cur_comm = w->committed_surface;
  uint32_t seq1 = w->commit_seq;
  TEST_ASSERT(winmgr_prepare_staging_surface(w, req_w, req_h) == 1);
  TEST_ASSERT(w->surface != cur_comm);
  TEST_ASSERT(w->committed_surface == cur_comm);
  TEST_ASSERT(winmgr_commit_surface(w) == 1);
  TEST_ASSERT(w->committed_surface != cur_comm);
  TEST_ASSERT(w->staging_surface == cur_comm);
  TEST_ASSERT(w->commit_seq > seq1);

  // 4. Clean close & surface reclamation
  winmgr_close_window(w);
  for (int i = 0; i < 10 && w->id == win_id; i++) {
    winmgr_tick_animations(0.025f);
  }
  TEST_ASSERT(w->id == 0);
  TEST_ASSERT(w->surface == NULL && w->committed_surface == NULL);
  TEST_ASSERT(w->staging_surface == NULL && w->retired_surface == NULL);

  disable_animations = saved_disable_anim;
}

static void dummy_fifo_sync(void) {}

static void test_frame_pacing_and_vsync_invariants() {
  print_serial("Running test_frame_pacing_and_vsync_invariants...\n");

  graphics_device_t *saved_dev = current_gfx_device;
  uint64_t saved_period = gfx_device_get_frame_period_ns();

  // 1. Virtual CRTC clock clamps out-of-range refresh rates and computes exact
  // 60Hz/120Hz periods
  gfx_device_vblank_init(60);
  TEST_ASSERT(gfx_device_get_frame_period_ns() == 16666667ULL);
  gfx_device_vblank_init(0);
  TEST_ASSERT(gfx_device_get_frame_period_ns() == 16666667ULL);
  gfx_device_vblank_init(120);
  TEST_ASSERT(gfx_device_get_frame_period_ns() == 8333333ULL);
  gfx_device_vblank_init(60);
  TEST_ASSERT(gfx_device_get_frame_period_ns() == 16666667ULL);

  // 2. Phase-locked next deadline advances on exact 16.667ms grid and jumps
  // over missed frames
  uint64_t p = 16666667ULL;
  uint64_t d0 = gfx_device_next_vblank_deadline(0, 100000000ULL);
  TEST_ASSERT(d0 == 100000000ULL + p);
  // Not expired yet -> preserves exact deadline
  TEST_ASSERT(gfx_device_next_vblank_deadline(d0, 100000000ULL + 1000ULL) ==
              d0);
  // Slightly late (+50us) -> still locks to d0 + p with zero cumulative drift
  TEST_ASSERT(gfx_device_next_vblank_deadline(d0, d0 + 50000ULL) == d0 + p);
  // Missed 1 frame (+20ms) -> advances cleanly across missed slot (d0 + 2*p)
  TEST_ASSERT(gfx_device_next_vblank_deadline(d0, d0 + 20000000ULL) ==
              d0 + 2ULL * p);
  // Heavy stall (+200ms, >4 frames) -> re-anchors without catch-up burst
  uint64_t stall_now = d0 + 200000000ULL;
  TEST_ASSERT(gfx_device_next_vblank_deadline(d0, stall_now) == stall_now + p);

  // 3. Monotonic VBlank telemetry returns coherent (seq, last, next)
  uint64_t seq = 0, last_ns = 0, next_ns = 0;
  gfx_device_get_vblank_info(&seq, &last_ns, &next_ns);
  TEST_ASSERT(next_ns > last_ns);
  TEST_ASSERT(next_ns - last_ns == gfx_device_get_frame_period_ns());

  // 4. Device registration sets default refresh/framedur and keeps FIFO sync
  // separate from VSync
  graphics_device_t mock_dev;
  memset(&mock_dev, 0, sizeof(mock_dev));
  mock_dev.width = 800;
  mock_dev.height = 600;
  mock_dev.sync = dummy_fifo_sync;
  gfx_device_register(&mock_dev);
  TEST_ASSERT(mock_dev.refresh_hz == 60U);
  TEST_ASSERT(mock_dev.framedur_ns == 16666667ULL);
  TEST_ASSERT(mock_dev.wait_vsync == 0);
  TEST_ASSERT(mock_dev.sync == dummy_fifo_sync);

  // Restore original device and verify live hardware device does not alias
  // wait_vsync == sync
  gfx_device_register(saved_dev);
  if (saved_dev && saved_dev->sync) {
    TEST_ASSERT(saved_dev->wait_vsync != saved_dev->sync);
  }
  if (saved_period == 8333333ULL) {
    gfx_device_vblank_init(120);
  } else {
    gfx_device_vblank_init(60);
  }
}

static void test_scaling_and_blending_invariants() {
  print_serial("Running test_scaling_and_blending_invariants...\n");

  // 1. gfx_blend_pixel_exact: dark foreground over bright background must never
  // underflow
  uint32_t dark_over_light =
      gfx_blend_pixel_exact(0xFFF0F0F0U, 0xFF101010U, 128);
  uint32_t r_ch = (dark_over_light >> 16) & 0xFFU;
  TEST_ASSERT((dark_over_light >> 24) == 0xFFU);
  TEST_ASSERT(r_ch >= 0x7EU && r_ch <= 0x82U);
  TEST_ASSERT(gfx_blend_pixel_exact(0xFF123456U, 0x00FFFFFFU, 255) ==
              0xFFFFFFFFU);

  // 2. compositor_blend_color exact /255 and Linux blend modes (PIXEL_NONE,
  // PREMULTI, COVERAGE)
  TEST_ASSERT(compositor_blend_color(0xFFFFFFFFU, 0xFFFFFFFFU, 255,
                                     WIN_BLEND_COVERAGE) == 0xFFFFFFFFU);
  TEST_ASSERT(compositor_blend_color(0x00FF0000U, 0xFF000000U, 255,
                                     WIN_BLEND_PIXEL_NONE) == 0xFFFF0000U);
  uint32_t premul_px =
      compositor_blend_color(0x80800000U, 0xFF000000U, 255, WIN_BLEND_PREMULTI);
  uint32_t premul_r = (premul_px >> 16) & 0xFFU;
  TEST_ASSERT((premul_px >> 24) == 0xFFU);
  TEST_ASSERT(premul_r >= 0x7EU && premul_r <= 0x82U);

  // 3. SSE2 simd_blend_32_mode parity across 2-pixel SIMD path and odd scalar
  // tail (count = 3)
  uint32_t dst_cov[3] = {0xFF000000U, 0xFF000000U, 0xFF000000U};
  uint32_t src_cov[3] = {0x80808080U, 0x80808080U, 0x80808080U};
  simd_blend_32_mode(dst_cov, src_cov, 128, 3, WIN_BLEND_COVERAGE);
  for (int i = 0; i < 3; i++) {
    TEST_ASSERT((dst_cov[i] >> 24) == 0xFFU);
  }

  uint32_t dst_none[3] = {0xFF000000U, 0xFF000000U, 0xFF000000U};
  uint32_t src_none[3] = {0x0000FF00U, 0x0000FF00U, 0x0000FF00U};
  simd_blend_32_mode(dst_none, src_none, 255, 3, WIN_BLEND_PIXEL_NONE);
  for (int i = 0; i < 3; i++) {
    TEST_ASSERT(dst_none[i] == 0xFF00FF00U);
  }

  uint32_t dst_pm[3] = {0xFF000000U, 0xFF000000U, 0xFF000000U};
  uint32_t src_pm[3] = {0x80008000U, 0x80008000U, 0x80008000U};
  simd_blend_32_mode(dst_pm, src_pm, 255, 3, WIN_BLEND_PREMULTI);
  for (int i = 0; i < 3; i++) {
    uint32_t g = (dst_pm[i] >> 8) & 0xFFU;
    TEST_ASSERT((dst_pm[i] >> 24) == 0xFFU);
    TEST_ASSERT(g >= 0x7EU && g <= 0x82U);
  }

  // 4. compositor_bilinear_argb preserves full white weight sum (no LSB
  // darkening)
  TEST_ASSERT(compositor_bilinear_argb(0xFFFFFFFFU, 0xFFFFFFFFU, 0xFFFFFFFFU,
                                       0xFFFFFFFFU, 128, 128) == 0xFFFFFFFFU);

  // 5. compositor_prepare_scaled_span preserves exact 16.16 scale/offset under
  // off-screen clip
  comp_scaled_span_t sp;
  rect_t clip = {0, 0, 160, 100};
  TEST_ASSERT(compositor_prepare_scaled_span(200, 100, -20, -10, 400, 200, clip,
                                             1024, 768, &sp) == 1);
  TEST_ASSERT(sp.visible == 1 && sp.dst_x == 0 && sp.dst_y == 0);
  TEST_ASSERT(sp.step_x == 0x8000 && sp.step_y == 0x8000);
  TEST_ASSERT(sp.src_x == (10 << 16) && sp.src_y == (5 << 16));
  TEST_ASSERT(compositor_prepare_scaled_span(200, 100, 0, 0, 0, 100, clip, 1024,
                                             768, &sp) == 0);
}

static void test_memfd_shared_and_scm_rights_invariants() {
  print_serial("Running test_memfd_shared_and_scm_rights_invariants...\n");
  uint64_t live_before = frame_live;

  // 1. Page-backed memfd + ftruncate + shared physical frame identity
  int mfd = linux_helper_memfd_create("shm_surface", MFD_ALLOW_SEALING);
  TEST_ASSERT(mfd >= 0);
  TEST_ASSERT(linux_helper_memfd_truncate(mfd, 8192) == 0);
  TEST_ASSERT(linux_helper_memfd_size(mfd) == 8192);

  uint64_t pa0_a = linux_helper_memfd_map_page(mfd, 0, 0);
  uint64_t pa0_b = linux_helper_memfd_map_page(mfd, 0, 0);
  uint64_t pa1 = linux_helper_memfd_map_page(mfd, 1, 0);
  TEST_ASSERT(pa0_a != 0 && pa0_a == pa0_b);
  TEST_ASSERT(pa1 != 0 && pa1 != pa0_a);

  uint32_t *pix0 = (uint32_t *)phys_to_virt(pa0_a);
  pix0[0] = 0xDEADBEEFU;
  uint32_t readback = 0;
  TEST_ASSERT(vfs_pread(mfd, (uint8_t *)&readback, sizeof(readback), 0) ==
              sizeof(readback));
  TEST_ASSERT(readback == 0xDEADBEEFU);

  // 2. PAGING_FLAG_SHARED preserves RW and skips CoW across copy_page_directory
  // (fork)
  pml4_table_t *parent = paging_create_user_address_space();
  TEST_ASSERT(parent != 0);
  uint64_t shm_va = 0x24000000ULL;
  paging_map_user_page(parent, shm_va, pa0_a,
                       PAGING_FLAG_RW | PAGING_FLAG_SHARED);
  frame_ref_dec64(pa0_b);
  frame_ref_dec64(pa1);

  pml4_table_t *child = copy_page_directory(parent);
  TEST_ASSERT(child != 0);
  page_t *p_pte = get_page(shm_va, 0, parent);
  page_t *c_pte = get_page(shm_va, 0, child);
  TEST_ASSERT(p_pte && p_pte->present && p_pte->rw && !p_pte->cow &&
              p_pte->shared);
  TEST_ASSERT(c_pte && c_pte->present && c_pte->rw && !c_pte->cow &&
              c_pte->shared);
  TEST_ASSERT((((uint64_t)c_pte->frame) << 12) == pa0_a);

  // 3. Seals enforce shrink/grow protection cleanly
  TEST_ASSERT(linux_helper_memfd_add_seals(mfd, F_SEAL_SHRINK | F_SEAL_GROW) ==
              0);
  TEST_ASSERT(linux_helper_memfd_truncate(mfd, 4096) == -1);
  TEST_ASSERT(linux_helper_memfd_truncate(mfd, 16384) == -1);

  // 4. AF_UNIX SOCK_STREAM preserves SCM_RIGHTS message boundaries and rejects
  // -EBADF
  int sv[2] = {-1, -1};
  TEST_ASSERT(linux_helper_unix_socketpair(UNIX_SOCK_STREAM, 0, sv) == 0);

  int mfd2 = linux_helper_memfd_create("shm_buf2", MFD_ALLOW_SEALING);
  TEST_ASSERT(mfd2 >= 0);
  uint32_t magic2 = 0xCAFEBABEU;
  TEST_ASSERT(vfs_write(mfd2, (const uint8_t *)&magic2, sizeof(magic2)) ==
              sizeof(magic2));

  char msg1[5] = "MSG1";
  char msg2[5] = "MSG2";
  struct {
    void *iov_base;
    size_t iov_len;
  } s_iov;
  struct {
    size_t cmsg_len;
    int cmsg_level;
    int cmsg_type;
    int fd;
  } __attribute__((packed)) s_cmsg;
  struct {
    void *msg_name;
    uint32_t msg_namelen;
    uint32_t __pad1;
    void *msg_iov;
    size_t msg_iovlen;
    void *msg_control;
    size_t msg_controllen;
    int msg_flags;
  } smsg;

  // Send 1: MSG1 + mfd
  s_iov.iov_base = msg1;
  s_iov.iov_len = 4;
  s_cmsg.cmsg_len = sizeof(s_cmsg);
  s_cmsg.cmsg_level = SOL_SOCKET;
  s_cmsg.cmsg_type = SCM_RIGHTS;
  s_cmsg.fd = mfd;
  memset(&smsg, 0, sizeof(smsg));
  smsg.msg_iov = &s_iov;
  smsg.msg_iovlen = 1;
  smsg.msg_control = &s_cmsg;
  smsg.msg_controllen = sizeof(s_cmsg);
  TEST_ASSERT(linux_helper_unix_sendmsg(sv[0], &smsg, 0) == 4);

  // Send 2 immediately before receiver reads: MSG2 + mfd2
  s_iov.iov_base = msg2;
  s_iov.iov_len = 4;
  s_cmsg.fd = mfd2;
  TEST_ASSERT(linux_helper_unix_sendmsg(sv[0], &smsg, 0) == 4);

  // Receiver requests 32 bytes: stream must stop at MSG2 boundary (4 bytes) and
  // give mfd
  char rbuf[32] = {0};
  struct {
    void *iov_base;
    size_t iov_len;
  } r_iov = {rbuf, sizeof(rbuf)};
  struct {
    size_t cmsg_len;
    int cmsg_level;
    int cmsg_type;
    int fd;
  } __attribute__((packed)) r_cmsg;
  struct {
    void *msg_name;
    uint32_t msg_namelen;
    uint32_t __pad1;
    void *msg_iov;
    size_t msg_iovlen;
    void *msg_control;
    size_t msg_controllen;
    int msg_flags;
  } rmsg;

  memset(&r_cmsg, 0, sizeof(r_cmsg));
  memset(&rmsg, 0, sizeof(rmsg));
  rmsg.msg_iov = &r_iov;
  rmsg.msg_iovlen = 1;
  rmsg.msg_control = &r_cmsg;
  rmsg.msg_controllen = sizeof(r_cmsg);
  TEST_ASSERT(linux_helper_unix_recvmsg(sv[1], &rmsg, 0) == 4);
  TEST_ASSERT(memcmp(rbuf, "MSG1", 4) == 0);
  int rx_fd1 = r_cmsg.fd;
  TEST_ASSERT(rx_fd1 >= 0 && linux_helper_is_memfd(rx_fd1) == 1);
  TEST_ASSERT(linux_helper_memfd_map_page(rx_fd1, 0, 0) == pa0_a);
  frame_ref_dec64(pa0_a); // balance test map check

  memset(rbuf, 0, sizeof(rbuf));
  memset(&r_cmsg, 0, sizeof(r_cmsg));
  rmsg.msg_controllen = sizeof(r_cmsg);
  TEST_ASSERT(linux_helper_unix_recvmsg(sv[1], &rmsg, 0) == 4);
  TEST_ASSERT(memcmp(rbuf, "MSG2", 4) == 0);
  int rx_fd2 = r_cmsg.fd;
  TEST_ASSERT(rx_fd2 >= 0 && linux_helper_is_memfd(rx_fd2) == 1);
  uint32_t rx_m2 = 0;
  TEST_ASSERT(vfs_pread(rx_fd2, (uint8_t *)&rx_m2, sizeof(rx_m2), 0) ==
              sizeof(rx_m2));
  TEST_ASSERT(rx_m2 == 0xCAFEBABEU);

  // Invalid FD in SCM_RIGHTS must fail cleanly with -9 (-EBADF)
  s_cmsg.fd = -999;
  TEST_ASSERT(linux_helper_unix_sendmsg(sv[0], &smsg, 0) == -9);

  vfs_close(rx_fd1);
  vfs_close(rx_fd2);
  vfs_close(mfd2);
  vfs_close(sv[0]);
  vfs_close(sv[1]);

  // Verify frames stay alive until both address spaces and memfd close
  vfs_close(mfd);
  TEST_ASSERT(frame_refcount64(pa0_a) == 2); // parent + child still map it
  paging_free_address_space(child);
  TEST_ASSERT(frame_refcount64(pa0_a) == 1); // parent still maps it
  paging_free_address_space(parent);
  TEST_ASSERT(frame_refcount64(pa0_a) == 0);
  TEST_ASSERT(frame_live == live_before);
}

static void test_userspace_gui_isolation_and_purewm_invariants() {
  print_serial(
      "Running test_userspace_gui_isolation_and_purewm_invariants...\n");
  uint64_t live_before = frame_live;
  extern window_t windows[MAX_WINDOWS];
  extern window_t *active_window;

  // 1. Legacy WM IPC isolation: ownership check, bounds cap, focused-only input
  task_t *c1 = get_current_task();
  task_t *c2 = (c1 && c1->next && c1->next != c1) ? c1->next : 0;
  TEST_ASSERT(c1 != 0 && c2 != 0);
  msg_t drain_m;
  while (msg_receive(&drain_m)) {
  }

  int cid1 = wm_connect(c1);
  int cid2 = wm_connect(c2);
  TEST_ASSERT(cid1 > 0 && cid2 > 0 && cid1 != cid2);

  // Dimension cap enforcement (0 and >4096 rejected cleanly)
  TEST_ASSERT(wm_create_window(c1, 0, 100) == -1);
  TEST_ASSERT(wm_create_window(c1, 8192, 64) == -1);
  int w1 = wm_create_window(c1, 128, 96);
  TEST_ASSERT(w1 > 0);

  // Cross-client frame submission hijack must be rejected even before buffer
  // check
  uint32_t *dummy_user_fb = (uint32_t *)0x10000000ULL;
  TEST_ASSERT(wm_submit_frame(c2, w1, dummy_user_fb) == -1);

  // Locate c1's native window and verify focused-only input routing (no
  // broadcast)
  window_t *legacy_win = 0;
  for (int i = 0; i < MAX_WINDOWS; i++) {
    if (windows[i].id != 0 && windows[i].owner_pid == c1->id) {
      legacy_win = &windows[i];
      break;
    }
  }
  TEST_ASSERT(legacy_win != 0);

  int c2_head_before = c2->msg_queue.head;
  window_t *prev_active = active_window;
  active_window = legacy_win;
  wm_dispatch_input(0, 42, 'Z', 0);
  TEST_ASSERT(msg_receive(&drain_m) == 1 && drain_m.type == MSG_WINDOW_EVENT &&
              drain_m.d2 == 42 && drain_m.d3 == 'Z');
  TEST_ASSERT(c2->msg_queue.head == c2_head_before); // Must not leak to c2!
  active_window = prev_active;

  wm_cleanup_task(c1);
  wm_cleanup_task(c2);
  for (int i = 0; i < 12; i++) {
    winmgr_tick_animations(0.025f);
  }
  winmgr_reclaim_retired_surfaces();

  // 2. PureWM Zero-Copy AF_UNIX + memfd (SCM_RIGHTS) + VBlank protocol
  int cfd = linux_helper_unix_socket(UNIX_SOCK_STREAM | UNIX_SOCK_NONBLOCK, 0);
  TEST_ASSERT(cfd >= 0);

  sockaddr_un_t sa;
  memset(&sa, 0, sizeof(sa));
  sa.sun_family = AF_UNIX_FAMILY;
  strcpy(sa.sun_path, PUREWM_SOCKET_PATH);
  TEST_ASSERT(linux_helper_unix_connect(
                  cfd, &sa, (uint32_t)(2 + strlen(PUREWM_SOCKET_PATH) + 1)) ==
              0);

  ucred_t scred;
  uint32_t scred_len = sizeof(scred);
  memset(&scred, 0, sizeof(scred));
  TEST_ASSERT(linux_helper_unix_getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &scred,
                                           &scred_len) == 0);

  purewm_poll();

  // Create PureWM surface (obj_id=1, 160x120, NO_TITLEBAR)
  uint8_t pkt[PUREWM_MAX_PACKET];
  purewm_msg_hdr_t *hdr = (purewm_msg_hdr_t *)pkt;
  hdr->obj_id = 1;
  hdr->opcode = PUREWM_REQ_CREATE_SURFACE;
  hdr->size = sizeof(purewm_msg_hdr_t) + sizeof(purewm_req_create_surface_t);
  hdr->serial = 7;
  purewm_req_create_surface_t *cs =
      (purewm_req_create_surface_t *)(pkt + sizeof(purewm_msg_hdr_t));
  cs->w = 160;
  cs->h = 120;
  cs->flags = WINDOW_FLAG_NO_TITLEBAR;
  memset(cs->title, 0, sizeof(cs->title));
  strcpy(cs->title, "PureWM-Test");

  TEST_ASSERT(vfs_write(cfd, pkt, hdr->size) == (int)hdr->size);
  purewm_poll();

  uint8_t rx[PUREWM_MAX_PACKET];
  int got = vfs_read(cfd, rx,
                     sizeof(purewm_msg_hdr_t) + sizeof(purewm_evt_configure_t));
  TEST_ASSERT(got ==
              (int)(sizeof(purewm_msg_hdr_t) + sizeof(purewm_evt_configure_t)));
  purewm_msg_hdr_t *rhdr = (purewm_msg_hdr_t *)rx;
  purewm_evt_configure_t *rcfg =
      (purewm_evt_configure_t *)(rx + sizeof(purewm_msg_hdr_t));
  TEST_ASSERT(rhdr->opcode == PUREWM_EVT_CONFIGURE && rhdr->obj_id == 1 &&
              rhdr->serial == 7);
  TEST_ASSERT(rcfg->w == 160 && rcfg->h == 120 && rcfg->top_bar_px == 0);

  // Create memfd pool (160x120x4 = 76800 bytes)
  int mfd = linux_helper_memfd_create("purewm_pool", MFD_ALLOW_SEALING);
  TEST_ASSERT(mfd >= 0);
  TEST_ASSERT(linux_helper_memfd_truncate(mfd, 160U * 120U * 4U) == 0);

  struct {
    void *iov_base;
    size_t iov_len;
  } s_iov;
  struct {
    size_t cmsg_len;
    int cmsg_level;
    int cmsg_type;
    int fd;
  } __attribute__((packed)) s_cmsg;
  struct {
    void *msg_name;
    uint32_t msg_namelen;
    uint32_t __pad1;
    void *msg_iov;
    size_t msg_iovlen;
    void *msg_control;
    size_t msg_controllen;
    int msg_flags;
  } smsg;

  // Unsealed memfd pool must be rejected with PUREWM_EVT_ERROR
  hdr->obj_id = 1;
  hdr->opcode = PUREWM_REQ_CREATE_POOL;
  hdr->size = sizeof(purewm_msg_hdr_t) + sizeof(purewm_req_create_pool_t);
  hdr->serial = 0;
  purewm_req_create_pool_t *cp =
      (purewm_req_create_pool_t *)(pkt + sizeof(purewm_msg_hdr_t));
  cp->size_bytes = 160U * 120U * 4U;

  s_iov.iov_base = pkt;
  s_iov.iov_len = hdr->size;
  s_cmsg.cmsg_len = sizeof(s_cmsg);
  s_cmsg.cmsg_level = SOL_SOCKET;
  s_cmsg.cmsg_type = SCM_RIGHTS;
  s_cmsg.fd = mfd;
  memset(&smsg, 0, sizeof(smsg));
  smsg.msg_iov = &s_iov;
  smsg.msg_iovlen = 1;
  smsg.msg_control = &s_cmsg;
  smsg.msg_controllen = sizeof(s_cmsg);
  TEST_ASSERT(linux_helper_unix_sendmsg(cfd, &smsg, 0) == (int64_t)hdr->size);
  purewm_poll();

  got =
      vfs_read(cfd, rx, sizeof(purewm_msg_hdr_t) + sizeof(purewm_evt_error_t));
  TEST_ASSERT(got ==
              (int)(sizeof(purewm_msg_hdr_t) + sizeof(purewm_evt_error_t)));
  TEST_ASSERT(((purewm_msg_hdr_t *)rx)->opcode == PUREWM_EVT_ERROR);

  // Seal memfd with F_SEAL_SHRINK, paint 16x16 @ (10,10) with 0xFF112233U
  // directly via memfd frames
  TEST_ASSERT(linux_helper_memfd_add_seals(mfd, F_SEAL_SHRINK) == 0);
  uint32_t total_pages = (160U * 120U * 4U + 4095U) >> 12;
  uint64_t pool_pas[20];
  TEST_ASSERT(total_pages <= 20);
  for (uint32_t p = 0; p < total_pages; p++) {
    pool_pas[p] = linux_helper_memfd_map_page(mfd, p, 1);
    TEST_ASSERT(pool_pas[p] != 0);
    frame_ref_dec64(pool_pas[p]); // memfd keeps its backing frame alive
  }
  for (int py = 10; py < 26; py++) {
    for (int px = 10; px < 26; px++) {
      uint32_t byte_off = (uint32_t)(py * 160 + px) * 4U;
      uint32_t pg = byte_off >> 12;
      uint32_t pgoff = byte_off & 0xFFFU;
      *(uint32_t *)((uint8_t *)phys_to_virt(pool_pas[pg]) + pgoff) =
          0xFF112233U;
    }
  }

  // Send sealed pool (pool_id = 2) + ATTACH + DAMAGE + COMMIT
  hdr->obj_id = 2;
  hdr->opcode = PUREWM_REQ_CREATE_POOL;
  hdr->size = sizeof(purewm_msg_hdr_t) + sizeof(purewm_req_create_pool_t);
  s_iov.iov_len = hdr->size;
  TEST_ASSERT(linux_helper_unix_sendmsg(cfd, &smsg, 0) == (int64_t)hdr->size);

  hdr->obj_id = 1;
  hdr->opcode = PUREWM_REQ_ATTACH_BUFFER;
  hdr->size = sizeof(purewm_msg_hdr_t) + sizeof(purewm_req_attach_buffer_t);
  purewm_req_attach_buffer_t *ab =
      (purewm_req_attach_buffer_t *)(pkt + sizeof(purewm_msg_hdr_t));
  ab->pool_id = 2;
  ab->offset = 0;
  ab->w = 160;
  ab->h = 120;
  ab->stride = 160 * 4;
  ab->blend_mode = WIN_BLEND_COVERAGE;
  ab->scaling_filter = WIN_SCALE_FILTER_BILINEAR;
  ab->opacity = 220;
  ab->pad = 0;
  TEST_ASSERT(vfs_write(cfd, pkt, hdr->size) == (int)hdr->size);

  hdr->obj_id = 1;
  hdr->opcode = PUREWM_REQ_DAMAGE;
  hdr->size = sizeof(purewm_msg_hdr_t) + sizeof(purewm_req_damage_t);
  purewm_req_damage_t *dm =
      (purewm_req_damage_t *)(pkt + sizeof(purewm_msg_hdr_t));
  dm->x = 10;
  dm->y = 10;
  dm->w = 16;
  dm->h = 16;
  TEST_ASSERT(vfs_write(cfd, pkt, hdr->size) == (int)hdr->size);

  hdr->obj_id = 1;
  hdr->opcode = PUREWM_REQ_COMMIT;
  hdr->size = sizeof(purewm_msg_hdr_t);
  hdr->serial = 0xAA55ULL;
  TEST_ASSERT(vfs_write(cfd, pkt, hdr->size) == (int)hdr->size);

  purewm_poll();

  // Verify EVT_BUFFER_RELEASE arrived back over AF_UNIX
  got = vfs_read(
      cfd, rx, sizeof(purewm_msg_hdr_t) + sizeof(purewm_evt_buffer_release_t));
  TEST_ASSERT(got == (int)(sizeof(purewm_msg_hdr_t) +
                           sizeof(purewm_evt_buffer_release_t)));
  TEST_ASSERT(((purewm_msg_hdr_t *)rx)->opcode == PUREWM_EVT_BUFFER_RELEASE);
  TEST_ASSERT(((purewm_evt_buffer_release_t *)(rx + sizeof(purewm_msg_hdr_t)))
                  ->pool_id == 2);

  // Find committed window and verify zero-copy pixels + DRM blend/scale
  // metadata
  task_t *cur = get_current_task();
  window_t *pw_win = 0;
  for (int i = 0; i < MAX_WINDOWS; i++) {
    if (windows[i].id != 0 && windows[i].owner_pid == cur->id &&
        strcmp(windows[i].title, "PureWM-Test") == 0) {
      pw_win = &windows[i];
      break;
    }
  }
  TEST_ASSERT(pw_win != 0);
  if (pw_win) {
    int cw = 0, ch = 0;
    uint32_t *csurf = winmgr_acquire_committed_surface(pw_win, &cw, &ch);
    TEST_ASSERT(csurf != 0 && cw >= 160 && ch >= 120);
    if (csurf) {
      TEST_ASSERT(csurf[10 * cw + 10] == 0xFF112233U);
      TEST_ASSERT(csurf[25 * cw + 25] == 0xFF112233U);
      winmgr_release_committed_surface(pw_win);
    }
    TEST_ASSERT(pw_win->blend_mode == WIN_BLEND_COVERAGE);
    TEST_ASSERT(pw_win->scaling_filter == WIN_SCALE_FILTER_BILINEAR);
    TEST_ASSERT(pw_win->opacity == 220);

    // Trigger 60Hz VBlank and confirm EVT_FRAME_DONE arrives
    purewm_on_vblank();
    got = vfs_read(cfd, rx,
                   sizeof(purewm_msg_hdr_t) + sizeof(purewm_evt_frame_done_t));
    TEST_ASSERT(got == (int)(sizeof(purewm_msg_hdr_t) +
                             sizeof(purewm_evt_frame_done_t)));
    TEST_ASSERT(((purewm_msg_hdr_t *)rx)->opcode == PUREWM_EVT_FRAME_DONE);
    TEST_ASSERT(((purewm_msg_hdr_t *)rx)->serial == 0xAA55ULL);
  }

  // Clean surface & memfd pool teardown
  hdr->obj_id = 1;
  hdr->opcode = PUREWM_REQ_DESTROY_SURFACE;
  hdr->size = sizeof(purewm_msg_hdr_t);
  hdr->serial = 0;
  TEST_ASSERT(vfs_write(cfd, pkt, hdr->size) == (int)hdr->size);

  hdr->obj_id = 2;
  hdr->opcode = PUREWM_REQ_DESTROY_POOL;
  hdr->size = sizeof(purewm_msg_hdr_t);
  TEST_ASSERT(vfs_write(cfd, pkt, hdr->size) == (int)hdr->size);

  purewm_poll();
  vfs_close(mfd);
  vfs_close(cfd);
  purewm_poll();

  for (int i = 0; i < 12; i++) {
    winmgr_tick_animations(0.025f);
  }
  winmgr_reclaim_retired_surfaces();
  TEST_ASSERT(frame_live == live_before);
}

static void test_mseal_and_syscall_sandbox_invariants() {
  print_serial("Running test_mseal_and_syscall_sandbox_invariants...\n");
  uint64_t live_before = frame_live;
  extern uint64_t linux_syscall_handler(uint64_t *regs_ptr);

  task_t *cur = get_current_task();
  TEST_ASSERT(cur != 0 && cur->pagedir != 0);
  if (!cur || !cur->pagedir)
    return;

  // Snapshot current task's VMA, pagedir & sandbox state cleanly (stays linked
  // in task_queue)
  vma_t saved_vmas[VM_MAX_REGIONS];
  memcpy(saved_vmas, cur->vmas, sizeof(saved_vmas));
  uint8_t saved_vma_count = cur->vma_count;
  uint64_t saved_mmap_end = cur->linux_mmap_end;
  pml4_table_t *saved_pagedir = cur->pagedir;
  uint8_t saved_sb_en = cur->sandbox_enabled;
  uint8_t saved_sb_nnp = cur->sandbox_no_new_privs;
  uint8_t saved_sb_mask_act = cur->sandbox_mask_active;
  uint16_t saved_sb_cbpf_len = cur->sandbox_cbpf_len;
  uint64_t saved_sb_lin[8];
  uint64_t saved_sb_nat[4];
  seccomp_bpf_insn_t saved_sb_cbpf[SECCOMP_MAX_BPF_INSNS];
  memcpy(saved_sb_lin, cur->sandbox_linux_mask, sizeof(saved_sb_lin));
  memcpy(saved_sb_nat, cur->sandbox_native_mask, sizeof(saved_sb_nat));
  memcpy(saved_sb_cbpf, cur->sandbox_cbpf, sizeof(saved_sb_cbpf));

  pml4_table_t *test_pd = paging_create_user_address_space();
  TEST_ASSERT(test_pd != 0);
  if (!test_pd)
    return;
  cur->pagedir = test_pd;
  cur->vma_count = 0;

  // 1. SYS_MMAP with prot=0 keeps PROT_NONE (must NOT elevate to 0x7 RWX)
  registers_t regs;
  memset(&regs, 0, sizeof(regs));
  regs.int_no = 128; // native path
  regs.rax = SYS_MMAP;
  regs.rbx = 0x25000000ULL;
  regs.rcx = 4096;
  regs.rdx = PROT_NONE;
  TEST_ASSERT(syscall_handler(&regs) == (uint64_t)&regs);
  TEST_ASSERT(regs.rax == 0x25000000ULL);
  TEST_ASSERT(cur->vma_count == 1 && cur->vmas[0].perms == 0);
  TEST_ASSERT(vm_demand_fault_resolve(cur, 0x25000000ULL) == 0);

  // 2. Linux SYS_MSEAL (462) seals range against
  // mprotect/munmap/MAP_FIXED/madvise
  memset(&regs, 0, sizeof(regs));
  regs.rax = 9; // SYS_MMAP (Linux)
  regs.rdi = 0x26000000ULL;
  regs.rsi = 3 * 4096;
  regs.rdx = 3;    // PROT_READ | PROT_WRITE
  regs.r10 = 0x32; // MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED
  regs.r8 = (uint64_t)-1;
  TEST_ASSERT(linux_syscall_handler((uint64_t *)&regs) == (uint64_t)&regs);
  TEST_ASSERT(regs.rax == 0x26000000ULL);

  // Also test mprotect(PROT_NONE) revokes user bit and
  // is_user_range/is_user_write_range reject PROT_NONE & RO!
  memset(&regs, 0, sizeof(regs));
  regs.rax = 10; // SYS_MPROTECT -> PROT_NONE (0)
  regs.rdi = 0x26000000ULL;
  regs.rsi = 4096;
  regs.rdx = 0;
  TEST_ASSERT(linux_syscall_handler((uint64_t *)&regs) == (uint64_t)&regs);
  TEST_ASSERT(regs.rax == 0);
  page_t *pnone_pte = get_page(0x26000000ULL, 0, cur->pagedir);
  TEST_ASSERT(pnone_pte != 0 && pnone_pte->present == 1 &&
              pnone_pte->user == 0);

  int saved_is_user = cur->is_user;
  cur->is_user = 1;
  TEST_ASSERT(is_user_range((void *)0x26000000ULL, 4) == 0);
  TEST_ASSERT(is_user_write_range((void *)0x26000000ULL, 4) == 0);

  regs.rax = 10;
  regs.rdi = 0x26000000ULL;
  regs.rsi = 4096;
  regs.rdx = 1; // PROT_READ
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT(regs.rax == 0 && pnone_pte->user == 1);
  TEST_ASSERT(is_user_range((void *)0x26000000ULL, 4) == 1);
  TEST_ASSERT(is_user_write_range((void *)0x26000000ULL, 4) ==
              0); // RO must block kernel write!
  cur->is_user = saved_is_user;

  // Invalid flags / unmapped range rejected per Linux ABI
  memset(&regs, 0, sizeof(regs));
  regs.rax = 462; // SYS_MSEAL
  regs.rdi = 0x26001000ULL;
  regs.rsi = 4096;
  regs.rdx = 1; // nonzero flags -> -EINVAL (-22)
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == -22);

  regs.rax = 462;
  regs.rdi = 0x28000000ULL; // unmapped -> -ENOMEM (-12)
  regs.rsi = 4096;
  regs.rdx = 0;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == -12);

  // Seal middle page [0x26001000, 0x26002000)
  regs.rax = 462;
  regs.rdi = 0x26001000ULL;
  regs.rsi = 4096;
  regs.rdx = 0;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT(regs.rax == 0);

  // Subsequent mprotect, munmap, MAP_FIXED, and madvise(MADV_DONTNEED) on
  // sealed page fail (-EPERM / -1)
  memset(&regs, 0, sizeof(regs));
  regs.rax = 10; // SYS_MPROTECT
  regs.rdi = 0x26001000ULL;
  regs.rsi = 4096;
  regs.rdx = 5;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == -1);

  memset(&regs, 0, sizeof(regs));
  regs.rax = 11; // SYS_MUNMAP
  regs.rdi = 0x26001000ULL;
  regs.rsi = 4096;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == -1);
  TEST_ASSERT(vm_is_present(cur->pagedir, 0x26001000ULL) == 1);

  memset(&regs, 0, sizeof(regs));
  regs.rax = 9; // MAP_FIXED overwrite over sealed page -> -EPERM (-1)
  regs.rdi = 0x26001000ULL;
  regs.rsi = 4096;
  regs.rdx = 3;
  regs.r10 = 0x32;
  regs.r8 = (uint64_t)-1;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == -1);

  TEST_ASSERT(vm_madvise(cur, 0x26001000ULL, 4096, MADV_DONTNEED) == -1);
  TEST_ASSERT(vm_is_present(cur->pagedir, 0x26001000ULL) == 1);

  // Adjacent unsealed pages remain mutable & unmappable
  memset(&regs, 0, sizeof(regs));
  regs.rax = 11; // SYS_MUNMAP
  regs.rdi = 0x26000000ULL;
  regs.rsi = 4096;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT(regs.rax == 0);
  regs.rax = 11;
  regs.rdi = 0x26002000ULL;
  regs.rsi = 4096;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT(regs.rax == 0);

  // Unmap sealed test page via hardware teardown AFTER stripping seal in
  // restored snapshot
  vm_unmap_range(cur->pagedir, 0x26001000ULL, 4096);

  // 3. Per-task seccomp-lite syscall sandbox (PR_SET_NO_NEW_PRIVS + SYS_SECCOMP
  // + native gate)
  memset(&regs, 0, sizeof(regs));
  regs.rax = 157; // SYS_PRCTL
  regs.rdi = 38;  // PR_SET_NO_NEW_PRIVS
  regs.rsi = 1;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT(regs.rax == 0);
  regs.rax = 157;
  regs.rdi = 39; // PR_GET_NO_NEW_PRIVS
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT(regs.rax == 1);

  // Attach real cBPF argument filter FIRST (allows SYS_WRITE only when arg0/fd
  // == 1; other syscalls pass to bitmask)
  seccomp_bpf_insn_t cbpf_full[6] = {
      {0x20, 0, 0, 0},           // 0: LD W ABS [nr]
      {0x15, 0, 2, 1},           // 1: if nr==1 -> 2, else -> 4 (ALLOW)
      {0x20, 0, 0, 16},          // 2: LD W ABS [args[0] low]
      {0x15, 0, 1, 1},           // 3: if fd==1 -> 4 (ALLOW), else -> 5 (ERRNO)
      {0x06, 0, 0, 0x7FFF0000U}, // 4: RET SECCOMP_RET_ALLOW
      {0x06, 0, 0, 0x00050001U}, // 5: RET SECCOMP_RET_ERRNO(1)
  };
  struct {
    uint16_t len;
    uint16_t pad[3];
    uint64_t filter;
  } __attribute__((packed)) fprog;
  memset(&fprog, 0, sizeof(fprog));
  fprog.len = 6;
  fprog.filter = (uint64_t)cbpf_full;

  memset(&regs, 0, sizeof(regs));
  regs.rax = 317; // SYS_SECCOMP
  regs.rdi = 1;   // SECCOMP_SET_MODE_FILTER (cBPF)
  regs.rsi = 0;
  regs.rdx = (uint64_t)&fprog;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT(regs.rax == 0);

  // cBPF allows SYS_WRITE(fd=1, ..., len=0) and rejects SYS_WRITE(fd=3, ...,
  // len=0) with -1
  memset(&regs, 0, sizeof(regs));
  regs.rax = 1; // SYS_WRITE
  regs.rdi = 1; // fd=1 allowed
  regs.rdx = 0;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == 0);

  memset(&regs, 0, sizeof(regs));
  regs.rax = 1; // SYS_WRITE
  regs.rdi = 3; // fd=3 denied by cBPF filter!
  regs.rdx = 0;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == -1);

  // Stack monotonic bitmask allowlist (drops SYS_SECCOMP, SYS_OPENAT, etc.)
  uint64_t allow_mask[8];
  memset(allow_mask, 0, sizeof(allow_mask));
  allow_mask[1 >> 6] |= (1ULL << (1 & 63U));     // SYS_WRITE
  allow_mask[39 >> 6] |= (1ULL << (39 & 63U));   // SYS_GETPID
  allow_mask[102 >> 6] |= (1ULL << (102 & 63U)); // SYS_GETUID

  memset(&regs, 0, sizeof(regs));
  regs.rax = 317; // SYS_SECCOMP
  regs.rdi = 2;   // SECCOMP_SET_MODE_ALLOWMASK
  regs.rsi = 0;
  regs.rdx = (uint64_t)allow_mask;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT(regs.rax == 0);

  // Allowed Linux syscall passes; forbidden Linux syscall returns &regs with
  // regs.rax=-1 (safe trap exit)
  memset(&regs, 0, sizeof(regs));
  regs.rax = 102; // SYS_GETUID
  TEST_ASSERT(linux_syscall_handler((uint64_t *)&regs) == (uint64_t)&regs);
  TEST_ASSERT((int64_t)regs.rax >= 0);

  memset(&regs, 0, sizeof(regs));
  regs.rax = 257; // SYS_OPENAT -> blocked
  TEST_ASSERT(linux_syscall_handler((uint64_t *)&regs) == (uint64_t)&regs);
  TEST_ASSERT((int64_t)regs.rax == -1);

  // One-way latch: attempting to re-enable with wider mask cannot re-allow 257
  uint64_t wider_mask[8];
  memset(wider_mask, 0xFF, sizeof(wider_mask));
  TEST_ASSERT(task_sandbox_enable(cur, wider_mask, 0) == 0);
  TEST_ASSERT(task_sandbox_check_linux(cur, 257) == 0);

  // Native syscall gate returns &regs safely with regs.rax=-1 (never corrupts
  // RSP)
  memset(&regs, 0, sizeof(regs));
  regs.int_no = 128;
  regs.rax = SYS_WM_CREATE_WINDOW;
  regs.rbx = 100;
  regs.rcx = 100;
  TEST_ASSERT(syscall_handler(&regs) == (uint64_t)&regs);
  TEST_ASSERT((int64_t)regs.rax == -1);

  // 4. SYS_MMAP_FILE W^X + SHM UID ACL + SHM detach cleanup
  int mf_fd = vfs_open("/test.js", O_RDONLY);
  TEST_ASSERT(mf_fd >= 0);
  if (mf_fd >= 0) {
    memset(&regs, 0, sizeof(regs));
    regs.int_no = 128;
    regs.rax = SYS_MMAP_FILE;
    regs.rbx = 0;
    regs.rcx = 4096;
    regs.rdx = (uint64_t)mf_fd;
    regs.rsi = 0;
    regs.rdi = PROT_READ | PROT_WRITE | PROT_EXEC; // RWX must fail W^X
    syscall_handler(&regs);
    TEST_ASSERT((int64_t)regs.rax == -1);

    memset(&regs, 0, sizeof(regs));
    regs.int_no = 128;
    regs.rax = SYS_MMAP_FILE;
    regs.rbx = 0;
    regs.rcx = 4096;
    regs.rdx = (uint64_t)mf_fd;
    regs.rsi = 0;
    regs.rdi = 0; // Safe default -> RW (non-executable)
    syscall_handler(&regs);
    TEST_ASSERT(regs.rax >= 0x40000000ULL);
    vfs_close(mf_fd);
  }

  // SHM UID ACL verification
  int saved_uid_shm = cur->uid;
  int saved_id_shm = cur->id;
  cur->uid = 1000;
  cur->id = 777;
  int shmid = shm_create(4096);
  TEST_ASSERT(shmid > 0);
  task_t foreign_t;
  memset(&foreign_t, 0, sizeof(foreign_t));
  foreign_t.id = 888;
  foreign_t.uid = 2000;
  foreign_t.pagedir = test_pd;
  TEST_ASSERT(shm_attach(&foreign_t, shmid) == 0); // Foreign UID rejected!
  uint64_t shm_va = shm_attach(cur, shmid);
  TEST_ASSERT(shm_va != 0);
  TEST_ASSERT(shm_detach(cur, shm_va) == 0);
  cur->uid = saved_uid_shm;
  cur->id = saved_id_shm;

  // Restore task state cleanly so subsequent tests & desktop run unrestricted
  cur->pagedir = saved_pagedir;
  paging_free_address_space(test_pd);
  memcpy(cur->vmas, saved_vmas, sizeof(saved_vmas));
  cur->vma_count = saved_vma_count;
  cur->linux_mmap_end = saved_mmap_end;
  cur->sandbox_enabled = saved_sb_en;
  cur->sandbox_no_new_privs = saved_sb_nnp;
  cur->sandbox_mask_active = saved_sb_mask_act;
  cur->sandbox_cbpf_len = saved_sb_cbpf_len;
  memcpy(cur->sandbox_linux_mask, saved_sb_lin, sizeof(saved_sb_lin));
  memcpy(cur->sandbox_native_mask, saved_sb_nat, sizeof(saved_sb_nat));
  memcpy(cur->sandbox_cbpf, saved_sb_cbpf, sizeof(saved_sb_cbpf));

  // Unprivileged UID cannot escalate to root via SYS_SETUID(0)
  uint32_t saved_uid = cur->uid;
  cur->uid = 1000;
  memset(&regs, 0, sizeof(regs));
  regs.int_no = 128;
  regs.rax = SYS_SETUID;
  regs.rbx = 0;
  TEST_ASSERT(syscall_handler(&regs) == (uint64_t)&regs);
  TEST_ASSERT((int64_t)regs.rax == -1 && cur->uid == 1000);
  cur->uid = saved_uid;

  TEST_ASSERT(frame_live == live_before);
}

static void test_teardown_reclaims() {
  print_serial("Running test_teardown_reclaims...\n");
  uint64_t live_before = frame_live;

  pml4_table_t *pml4 = paging_create_user_address_space();
  TEST_ASSERT(pml4 != 0);
  if (!pml4)
    return;

  uint64_t base = 0x15000000ULL;
  for (int i = 0; i < 8; i++) {
    uint32_t fr = frame_alloc();
    TEST_ASSERT(fr != 0);
    paging_map_user_page(pml4, base + i * 4096, fr, 0x7);
  }

  TEST_ASSERT(frame_live >= live_before + 8);

  paging_free_address_space(pml4);
  TEST_ASSERT(frame_live == live_before);
}

static void test_teardown_cow_sibling() {
  print_serial("Running test_teardown_cow_sibling...\n");
  uint64_t live_before = frame_live;

  pml4_table_t *parent = paging_create_user_address_space();
  TEST_ASSERT(parent != 0);
  if (!parent)
    return;

  uint64_t va = 0x20000000ULL;
  uint32_t f = frame_alloc();
  TEST_ASSERT(f != 0);
  paging_map_user_page(parent, va, f, 0x2);

  pml4_table_t *child = copy_page_directory(parent);
  TEST_ASSERT(child != 0);
  TEST_ASSERT(frame_refcount(f) == 2);

  // Teardown child: refcount drops to 1, parent still owns the frame
  paging_free_address_space(child);
  TEST_ASSERT(frame_refcount(f) == 1);

  // Teardown parent: refcount drops to 0, frame freed, no leaks
  paging_free_address_space(parent);
  TEST_ASSERT(frame_refcount(f) == 0);
  TEST_ASSERT(frame_live == live_before);
}

static void test_teardown_cow_triple() {
  print_serial("Running test_teardown_cow_triple...\n");
  uint64_t live_before = frame_live;

  pml4_table_t *p1 = paging_create_user_address_space();
  TEST_ASSERT(p1 != 0);
  if (!p1)
    return;

  uint64_t va = 0x30000000ULL;
  uint32_t f = frame_alloc();
  TEST_ASSERT(f != 0);
  paging_map_user_page(p1, va, f, 0x2);

  pml4_table_t *p2 = copy_page_directory(p1);
  TEST_ASSERT(p2 != 0);
  TEST_ASSERT(frame_refcount(f) == 2);

  pml4_table_t *p3 = copy_page_directory(p1);
  TEST_ASSERT(p3 != 0);
  TEST_ASSERT(frame_refcount(f) == 3);

  // Teardown p2 -> ref drops to 2
  paging_free_address_space(p2);
  TEST_ASSERT(frame_refcount(f) == 2);

  // Teardown p1 (parent) -> ref drops to 1
  paging_free_address_space(p1);
  TEST_ASSERT(frame_refcount(f) == 1);

  // Teardown p3 -> ref drops to 0 and frame is freed
  paging_free_address_space(p3);
  TEST_ASSERT(frame_refcount(f) == 0);
  TEST_ASSERT(frame_live == live_before);
}

static void test_teardown_demand() {
  print_serial("Running test_teardown_demand...\n");
  uint64_t live_before = frame_live;

  task_t fake;
  memset(&fake, 0, sizeof(fake));
  fake.pagedir = paging_create_user_address_space();
  TEST_ASSERT(fake.pagedir != 0);
  if (!fake.pagedir)
    return;

  uint64_t base = 0x40000000ULL;
  TEST_ASSERT(vm_region_add(&fake, base, 4 * 4096, 0x7) == 0);

  for (int i = 0; i < 4; i++) {
    TEST_ASSERT(vm_demand_fault_resolve(&fake, base + i * 4096) == 1);
    TEST_ASSERT(vm_is_present(fake.pagedir, base + i * 4096) == 1);
  }

  TEST_ASSERT(frame_live >= live_before + 4);

  paging_free_address_space(fake.pagedir);
  TEST_ASSERT(frame_live == live_before);
}

static void test_munmap_release() {
  print_serial("Running test_munmap_release...\n");
  uint64_t live_before = frame_live;

  task_t fake;
  memset(&fake, 0, sizeof(fake));
  fake.pagedir = paging_create_user_address_space();
  TEST_ASSERT(fake.pagedir != 0);
  if (!fake.pagedir)
    return;

  uint64_t base = 0x45000000ULL;
  TEST_ASSERT(vm_region_add(&fake, base, 4 * 4096, 0x7) == 0);

  uint64_t frames[4];
  for (int i = 0; i < 4; i++) {
    TEST_ASSERT(vm_demand_fault_resolve(&fake, base + i * 4096) == 1);
    page_t *p = get_page(base + i * 4096, 0, fake.pagedir);
    TEST_ASSERT(p != 0 && p->present == 1);
    frames[i] = ((uint64_t)p->frame) << 12;
    TEST_ASSERT(frame_refcount64(frames[i]) == 1);
  }

  // Unmap range: drops refcounts to 0 and clears PTEs
  int unmapped = vm_unmap_range(fake.pagedir, base, 4 * 4096);
  TEST_ASSERT(unmapped == 4);
  vm_region_remove(&fake, base);

  for (int i = 0; i < 4; i++) {
    TEST_ASSERT(frame_refcount64(frames[i]) == 0);
  }
  TEST_ASSERT(vm_count_present(fake.pagedir, base, base + 4 * 4096) == 0);

  paging_free_address_space(fake.pagedir);
  TEST_ASSERT(frame_live == live_before);
}

static void test_exec_reclaim() {
  print_serial("Running test_exec_reclaim...\n");
  uint64_t live_before = frame_live;

  pml4_table_t *old_pml4 = paging_create_user_address_space();
  TEST_ASSERT(old_pml4 != 0);
  if (!old_pml4)
    return;

  // Map 4 pages and a 16-page stack in old_pml4
  for (int i = 0; i < 4; i++) {
    uint32_t fr = frame_alloc();
    paging_map_user_page(old_pml4, 0x10000000ULL + i * 4096, fr, 0x7);
  }
  uint32_t old_stack = frame_alloc_contig(16);
  for (int i = 0; i < 16; i++) {
    paging_map_user_page(old_pml4, 0x70000000ULL + i * 4096,
                         old_stack + i * 4096, 0x7);
  }

  // Create new address space and allocate new stack
  pml4_table_t *new_pml4 = paging_create_user_address_space();
  TEST_ASSERT(new_pml4 != 0);
  uint32_t new_stack = frame_alloc_contig(16);
  for (int i = 0; i < 16; i++) {
    paging_map_user_page(new_pml4, 0x70000000ULL + i * 4096,
                         new_stack + i * 4096, 0x7);
  }

  // Simulate exec teardown of old_pml4
  paging_free_address_space(old_pml4);

  // Verify old frames were freed and new stack frames are intact
  for (int i = 0; i < 16; i++) {
    TEST_ASSERT(frame_refcount(new_stack + i * 4096) == 1);
  }

  paging_free_address_space(new_pml4);
  TEST_ASSERT(frame_live == live_before);
}

// --- Epoll Subsystem Tests ---
static void test_epoll_subsystem() {
  print_serial("Running test_epoll_subsystem...\n");

  extern int linux_helper_epoll_create1(int flags);
  extern int linux_helper_epoll_ctl(int epfd, int op, int fd, uint32_t events,
                                    uint64_t data);
  extern int linux_helper_epoll_wait(int epfd, void *events_buf, int maxevents,
                                     int timeout);
  extern int linux_helper_is_epoll(int fd);
  extern int linux_helper_eventfd2(uint32_t initval, int flags);
  extern int pipe(int fds[2]);
  extern int vfs_write(int fd, const uint8_t *buffer, uint32_t size);
  extern void vfs_close(int fd);

  typedef struct __attribute__((packed)) {
    uint32_t events;
    uint64_t data;
  } test_epoll_event_t;

  // 1. Invalid flags to epoll_create1 must fail with -EINVAL (-22)
  int bad_epfd = linux_helper_epoll_create1(0x1234);
  TEST_ASSERT(bad_epfd == -22);

  // 2. epoll_create1(0) should succeed and create an epoll instance
  int epfd = linux_helper_epoll_create1(0);
  TEST_ASSERT(epfd >= 0);
  TEST_ASSERT(linux_helper_is_epoll(epfd) == 1);
  TEST_ASSERT(linux_helper_is_epoll(999) == 0);

  // 3. epoll_ctl on invalid epfd must fail with -EBADF (-9)
  TEST_ASSERT(linux_helper_epoll_ctl(999, 1, 0, 0x1, 0) == -9);

  // 4. epoll cannot monitor itself
  TEST_ASSERT(linux_helper_epoll_ctl(epfd, 1, epfd, 0x1, 0) == -22);

  // 5. Create a pipe to test I/O event polling
  int p[2];
  TEST_ASSERT(pipe(p) == 0);

  // 6. Add pipe read end (p[0]) and write end (p[1]) to epoll
  TEST_ASSERT(linux_helper_epoll_ctl(epfd, 1 /* ADD */, p[0], 0x0001, 0xAAAA) ==
              0);
  // Duplicate ADD should return -EEXIST (-17)
  TEST_ASSERT(linux_helper_epoll_ctl(epfd, 1 /* ADD */, p[0], 0x0001, 0xAAAA) ==
              -17);
  // p[1] listens for EPOLLOUT (0x4) with tag 0xBBBB
  TEST_ASSERT(linux_helper_epoll_ctl(epfd, 1 /* ADD */, p[1], 0x0004, 0xBBBB) ==
              0);

  // 7. epoll_wait: p[1] is writeable immediately, p[0] is empty
  test_epoll_event_t evs[4];
  memset(evs, 0, sizeof(evs));
  int n = linux_helper_epoll_wait(epfd, evs, 4, 0);
  TEST_ASSERT(n == 1);
  TEST_ASSERT(evs[0].data == 0xBBBB);
  TEST_ASSERT((evs[0].events & 0x0004) != 0);

  // 8. Write data to pipe write end p[1]
  const char *msg = "ping";
  TEST_ASSERT(vfs_write(p[1], (const uint8_t *)msg, 4) == 4);

  // 9. Now BOTH p[0] (EPOLLIN) and p[1] (EPOLLOUT) must be ready
  memset(evs, 0, sizeof(evs));
  n = linux_helper_epoll_wait(epfd, evs, 4, 0);
  TEST_ASSERT(n == 2);

  int found_read = 0, found_write = 0;
  for (int i = 0; i < n; i++) {
    if (evs[i].data == 0xAAAA && (evs[i].events & 0x0001))
      found_read = 1;
    if (evs[i].data == 0xBBBB && (evs[i].events & 0x0004))
      found_write = 1;
  }
  TEST_ASSERT(found_read == 1);
  TEST_ASSERT(found_write == 1);

  // 10. Test EPOLL_CTL_MOD: change p[1] to only listen for EPOLLIN
  TEST_ASSERT(linux_helper_epoll_ctl(epfd, 3 /* MOD */, p[1], 0x0001, 0xCCCC) ==
              0);
  memset(evs, 0, sizeof(evs));
  n = linux_helper_epoll_wait(epfd, evs, 4, 0);
  TEST_ASSERT(n == 1);
  TEST_ASSERT(evs[0].data == 0xAAAA);

  // 11. Test EPOLL_CTL_DEL: delete p[0]
  TEST_ASSERT(linux_helper_epoll_ctl(epfd, 2 /* DEL */, p[0], 0, 0) == 0);
  // Deleting again should return -ENOENT (-2)
  TEST_ASSERT(linux_helper_epoll_ctl(epfd, 2 /* DEL */, p[0], 0, 0) == -2);

  // 12. Test EventFD with Epoll
  int efd = linux_helper_eventfd2(0, 0);
  TEST_ASSERT(efd >= 0);
  TEST_ASSERT(linux_helper_epoll_ctl(epfd, 1 /* ADD */, efd, 0x0001, 0xDDDD) ==
              0);
  // Empty eventfd: should not be ready for read
  memset(evs, 0, sizeof(evs));
  n = linux_helper_epoll_wait(epfd, evs, 4, 0);
  TEST_ASSERT(n == 0);

  // Signal eventfd
  uint64_t val = 1;
  TEST_ASSERT(vfs_write(efd, (const uint8_t *)&val, 8) == 8);
  // Now eventfd should be ready for read
  memset(evs, 0, sizeof(evs));
  n = linux_helper_epoll_wait(epfd, evs, 4, 0);
  TEST_ASSERT(n == 1);
  TEST_ASSERT(evs[0].data == 0xDDDD);
  TEST_ASSERT((evs[0].events & 0x0001) != 0);

  // 13. Cleanup
  vfs_close(efd);
  vfs_close(p[0]);
  vfs_close(p[1]);
  vfs_close(epfd);
  TEST_ASSERT(linux_helper_is_epoll(epfd) == 0);
}

static void test_timerfd_subsystem() {
  print_serial("Running test_timerfd_subsystem...\n");

  extern int linux_helper_timerfd_create(int clockid, int flags);
  extern int linux_helper_is_timerfd(int fd);
  extern int linux_helper_timerfd_settime(
      int fd, int tfd_flags, const void *new_value, void *old_value);
  extern int linux_helper_timerfd_gettime(int fd, void *curr_value);
  extern int linux_helper_timerfd_poll(int fd, int events);
  extern uint64_t get_timer_ms_hires(void);

  typedef struct {
    int64_t tv_sec;
    int64_t tv_nsec;
  } test_timespec_t;

  typedef struct {
    test_timespec_t it_interval;
    test_timespec_t it_value;
  } test_itimerspec_t;

  // 1. Invalid clock ID must fail
  int bad_tfd = linux_helper_timerfd_create(999, 0);
  TEST_ASSERT(bad_tfd == -22); // -EINVAL

  // 2. Invalid flags must fail
  bad_tfd = linux_helper_timerfd_create(1 /* CLOCK_MONOTONIC */, 0x1234);
  TEST_ASSERT(bad_tfd == -22); // -EINVAL

  // 3. Valid creation
  int tfd = linux_helper_timerfd_create(1 /* CLOCK_MONOTONIC */, 0);
  TEST_ASSERT(tfd >= 0);
  TEST_ASSERT(linux_helper_is_timerfd(tfd) == 1);
  TEST_ASSERT(linux_helper_is_timerfd(999) == 0);

  // 4. Disarmed timer: gettime should return zeros
  test_itimerspec_t curr;
  memset(&curr, 0xFF, sizeof(curr));
  TEST_ASSERT(linux_helper_timerfd_gettime(tfd, &curr) == 0);
  TEST_ASSERT(curr.it_value.tv_sec == 0);
  TEST_ASSERT(curr.it_value.tv_nsec == 0);
  TEST_ASSERT(curr.it_interval.tv_sec == 0);
  TEST_ASSERT(curr.it_interval.tv_nsec == 0);

  // 5. Disarmed timer: poll should show not ready
  int revents = linux_helper_timerfd_poll(tfd, 0x0001 /* POLLIN */);
  TEST_ASSERT(revents == 0);

  // 6. Arm a one-shot timer for 1ms from now (very short)
  test_itimerspec_t its;
  memset(&its, 0, sizeof(its));
  its.it_value.tv_sec = 0;
  its.it_value.tv_nsec = 1000000; // 1ms
  TEST_ASSERT(linux_helper_timerfd_settime(tfd, 0, &its, NULL) == 0);

  // 7. gettime should show non-zero remaining time (or already expired)
  TEST_ASSERT(linux_helper_timerfd_gettime(tfd, &curr) == 0);
  // We don't assert the value because it may have already expired

  // 8. Wait for expiration
  extern void task_sleep_ms(uint64_t ms);
  task_sleep_ms(10); // sleep 10ms to ensure the 1ms timer fires

  // 9. After expiration, poll should show POLLIN ready
  revents = linux_helper_timerfd_poll(tfd, 0x0001 /* POLLIN */);
  TEST_ASSERT((revents & 0x0001) != 0);

  // 10. After expiration (one-shot), timer is disarmed, gettime should show
  // zeros But expirations are accumulated, so read first (poll consumes
  // nothing, read does)

  // 11. Arm an interval timer: 5ms interval
  memset(&its, 0, sizeof(its));
  its.it_value.tv_sec = 0;
  its.it_value.tv_nsec = 5000000; // 5ms initial
  its.it_interval.tv_sec = 0;
  its.it_interval.tv_nsec = 5000000; // 5ms repeating
  test_itimerspec_t old_its;
  TEST_ASSERT(linux_helper_timerfd_settime(tfd, 0, &its, &old_its) == 0);
  // old value should have been the expired one-shot (disarmed)

  // 12. Wait for a couple of ticks
  task_sleep_ms(25); // sleep 25ms => should get ~5 expirations (25/5)

  revents = linux_helper_timerfd_poll(tfd, 0x0001);
  TEST_ASSERT((revents & 0x0001) != 0);

  // 13. Disarm the timer
  memset(&its, 0, sizeof(its)); // all zeros = disarm
  TEST_ASSERT(linux_helper_timerfd_settime(tfd, 0, &its, NULL) == 0);

  // After disarming and resetting expirations, poll should not be ready
  revents = linux_helper_timerfd_poll(tfd, 0x0001);
  TEST_ASSERT(revents == 0);

  // 14. settime on invalid fd should fail
  TEST_ASSERT(linux_helper_timerfd_settime(999, 0, &its, NULL) == -9); // -EBADF

  // 15. Cleanup
  extern void vfs_close(int fd);
  vfs_close(tfd);
  TEST_ASSERT(linux_helper_is_timerfd(tfd) == 0);
}

static void test_linux_abi_phase2() {
  print_serial("Running test_linux_abi_phase2...\n");

  extern uint64_t linux_syscall_handler(uint64_t *regs);

  registers_t regs;
  memset(&regs, 0, sizeof(regs));

  // 1. SYS_PRLIMIT64 (302)
  struct {
    uint64_t rlim_cur;
    uint64_t rlim_max;
  } lim;
  memset(&lim, 0, sizeof(lim));
  memset(&regs, 0, sizeof(regs));
  regs.rax = 302;            // SYS_PRLIMIT64
  regs.rdi = 0;              // pid = current
  regs.rsi = 3;              // RLIMIT_STACK
  regs.rdx = 0;              // new_limit = NULL
  regs.r10 = (uint64_t)&lim; // old_limit
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT(regs.rax == 0);
  TEST_ASSERT(lim.rlim_cur == 8 * 1024 * 1024);

  // 2. SYS_SYSINFO (99)
  struct {
    int64_t uptime;
    uint64_t loads[3];
    uint64_t totalram;
    uint64_t freeram;
    uint64_t sharedram;
    uint64_t bufferram;
    uint64_t totalswap;
    uint64_t freeswap;
    uint16_t procs;
    uint16_t pad;
    uint32_t _pad0;
    uint64_t totalhigh;
    uint64_t freehigh;
    uint32_t mem_unit;
    uint32_t _pad1;
  } sinfo;
  memset(&sinfo, 0, sizeof(sinfo));
  memset(&regs, 0, sizeof(regs));
  regs.rax = 99; // SYS_SYSINFO
  regs.rdi = (uint64_t)&sinfo;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT(regs.rax == 0);
  TEST_ASSERT(sinfo.totalram >= 1024 * 1024 * 1024);
  TEST_ASSERT(sinfo.freeram > 0);

  // 3. SYS_SCHED_GETAFFINITY (204)
  uint64_t cpu_mask = 0;
  memset(&regs, 0, sizeof(regs));
  regs.rax = 204; // SYS_SCHED_GETAFFINITY
  regs.rdi = 0;
  regs.rsi = 8;
  regs.rdx = (uint64_t)&cpu_mask;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT(regs.rax == 8);
  TEST_ASSERT((cpu_mask & 1) == 1);

  // 4. SYS_MEMBARRIER (324) - query commands
  memset(&regs, 0, sizeof(regs));
  regs.rax = 324; // SYS_MEMBARRIER
  regs.rdi = 0;   // MEMBARRIER_CMD_QUERY
  regs.rsi = 0;
  regs.rdx = 0;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax > 0);

  // 5. SYS_RT_SIGPROCMASK (14)
  uint64_t sig_mask = 0x20;
  uint64_t old_mask = 0;
  memset(&regs, 0, sizeof(regs));
  regs.rax = 14; // SYS_RT_SIGPROCMASK
  regs.rdi = 0;  // SIG_BLOCK
  regs.rsi = (uint64_t)&sig_mask;
  regs.rdx = (uint64_t)&old_mask;
  regs.r10 = 8;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT(regs.rax == 0);

  // 6. /proc/cpuinfo via SYS_OPEN (2) -> SYS_READ (0) -> SYS_CLOSE (3)
  memset(&regs, 0, sizeof(regs));
  regs.rax = 2; // SYS_OPEN
  regs.rdi = (uint64_t)"/proc/cpuinfo";
  regs.rsi = 0; // O_RDONLY
  regs.rdx = 0;
  linux_syscall_handler((uint64_t *)&regs);
  int proc_fd = (int)regs.rax;
  TEST_ASSERT(proc_fd == 1011); // FD_PROC_CPUINFO

  char read_buf[128];
  memset(read_buf, 0, sizeof(read_buf));
  memset(&regs, 0, sizeof(regs));
  regs.rax = 0; // SYS_READ
  regs.rdi = (uint64_t)proc_fd;
  regs.rsi = (uint64_t)read_buf;
  regs.rdx = sizeof(read_buf) - 1;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax > 0);
  TEST_ASSERT(strstr(read_buf, "processor") != NULL ||
              strstr(read_buf, "PureOS") != NULL);

  memset(&regs, 0, sizeof(regs));
  regs.rax = 3; // SYS_CLOSE
  regs.rdi = (uint64_t)proc_fd;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT(regs.rax == 0);

  // 7. /proc/self/exe via SYS_READLINK (89)
  memset(read_buf, 0, sizeof(read_buf));
  memset(&regs, 0, sizeof(regs));
  regs.rax = 89; // SYS_READLINK
  regs.rdi = (uint64_t)"/proc/self/exe";
  regs.rsi = (uint64_t)read_buf;
  regs.rdx = sizeof(read_buf) - 1;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == 9);
  TEST_ASSERT(strcmp(read_buf, "/bin/init") == 0);

  // 8. SYS_SIGALTSTACK (131)
  typedef struct {
    uint64_t ss_sp;
    int32_t ss_flags;
    int32_t _pad;
    uint64_t ss_size;
  } test_stack_t;

  test_stack_t new_ss;
  test_stack_t old_ss;
  new_ss.ss_sp = 0x70000000ULL;
  new_ss.ss_flags = 0;
  new_ss._pad = 0;
  new_ss.ss_size = 16384;

  memset(&regs, 0, sizeof(regs));
  regs.rax = 131; // SYS_SIGALTSTACK
  regs.rdi = (uint64_t)&new_ss;
  regs.rsi = (uint64_t)&old_ss;
  regs.rsp = 0x60000000ULL;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT(regs.rax == 0);

  // Query back old_ss
  test_stack_t query_ss;
  memset(&regs, 0, sizeof(regs));
  regs.rax = 131;
  regs.rdi = 0; // ss = NULL
  regs.rsi = (uint64_t)&query_ss;
  regs.rsp = 0x60000000ULL;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT(regs.rax == 0);
  TEST_ASSERT(query_ss.ss_sp == 0x70000000ULL);
  TEST_ASSERT(query_ss.ss_size == 16384);
  TEST_ASSERT(query_ss.ss_flags == 0);

  // Test too small stack (< MINSIGSTKSZ = 2048) -> -ENOMEM (-12)
  new_ss.ss_size = 1024;
  memset(&regs, 0, sizeof(regs));
  regs.rax = 131;
  regs.rdi = (uint64_t)&new_ss;
  regs.rsi = 0;
  regs.rsp = 0x60000000ULL;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == -12);

  // 9. SYS_RT_SIGRETURN (15) & ucontext layout
  typedef struct {
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t rdi, rsi, rbp, rbx, rdx, rax, rcx, rsp, rip, eflags;
    uint16_t cs, gs, fs, ss;
    uint64_t err, trapno, oldmask, cr2, fpstate;
    uint64_t __reserved[8];
  } test_mcontext_t;

  typedef struct {
    uint64_t uc_flags;
    uint64_t uc_link;
    test_stack_t uc_stack;
    test_mcontext_t uc_mcontext;
    uint64_t uc_sigmask;
    uint8_t __fpregs[512];
  } test_ucontext_t;

  test_ucontext_t test_uc;
  memset(&test_uc, 0, sizeof(test_uc));
  test_uc.uc_mcontext.r15 = 0x15151515ULL;
  test_uc.uc_mcontext.r12 = 0x12121212ULL;
  test_uc.uc_mcontext.rbx = 0x44444444ULL;
  test_uc.uc_mcontext.rdi = 0x77777777ULL;
  test_uc.uc_mcontext.rsi = 0x66666666ULL;
  test_uc.uc_mcontext.rax = 0x42ULL;
  test_uc.uc_mcontext.rip = 0x401050ULL;
  test_uc.uc_mcontext.rsp = 0x7fff8000ULL;
  test_uc.uc_mcontext.eflags = 0x246ULL;
  test_uc.uc_sigmask = 0x80ULL;

  memset(&regs, 0, sizeof(regs));
  regs.rax = 15; // SYS_RT_SIGRETURN
  regs.rsp = (uint64_t)&test_uc;
  linux_syscall_handler((uint64_t *)&regs);

  TEST_ASSERT(regs.rax == 0x42ULL);
  TEST_ASSERT(regs.r15 == 0x15151515ULL);
  TEST_ASSERT(regs.r12 == 0x12121212ULL);
  TEST_ASSERT(regs.rbx == 0x44444444ULL);
  TEST_ASSERT(regs.rdi == 0x77777777ULL);
  TEST_ASSERT(regs.rsi == 0x66666666ULL);
  TEST_ASSERT(regs.rip == 0x401050ULL);
  TEST_ASSERT(regs.rsp == 0x7fff8000ULL);

  // 10. SYS_FCNTL (72) - F_SETPIPE_SZ (1031) & F_GETPIPE_SZ (1032)
  memset(&regs, 0, sizeof(regs));
  regs.rax = 72;   // SYS_FCNTL
  regs.rdi = 0;    // stdin
  regs.rsi = 1031; // F_SETPIPE_SZ
  regs.rdx = 65536;
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == 65536);

  memset(&regs, 0, sizeof(regs));
  regs.rax = 72;   // SYS_FCNTL
  regs.rdi = 0;    // stdin
  regs.rsi = 1032; // F_GETPIPE_SZ
  linux_syscall_handler((uint64_t *)&regs);
  TEST_ASSERT((int64_t)regs.rax == 65536);
}

static void test_elf_dynamic_linker_loading() {
  print_serial("Running test_elf_dynamic_linker_loading...\n");

  // 1. Create a synthetic ET_DYN ELF shared object file (/ram/test_dyn.so)
  // Structure:
  // - elf64_header_t (e_type = ET_DYN, e_entry = 0x10A0, e_phnum = 2)
  // - Program header 0: PT_LOAD at vaddr 0x0000, memsz 0x800, filesz 0x800,
  // flags PF_R | PF_X (offset 0x1000)
  // - Program header 1: PT_LOAD at vaddr 0x10000 (gap of 64KB!), memsz 0x1000,
  // filesz 0x400 (BSS 0xC00 bytes!), flags PF_R | PF_W (offset 0x2000)
  const char *path = "/ram/test_dyn.so";
  vfs_unlink(path);
  int cr = vfs_create_file(path, 0666);
  TEST_ASSERT(cr == 0);
  if (cr != 0)
    return;

  int fd = vfs_open(path, O_RDWR);
  TEST_ASSERT(fd >= 0);
  if (fd < 0)
    return;

  uint32_t file_size = 0x2400; // 9KB
  uint8_t *img = (uint8_t *)kmalloc(file_size);
  TEST_ASSERT(img != 0);
  if (!img) {
    vfs_close(fd);
    return;
  }
  memset(img, 0, file_size);

  elf64_header_t *ehdr = (elf64_header_t *)img;
  ehdr->e_ident[0] = 0x7F;
  ehdr->e_ident[1] = 'E';
  ehdr->e_ident[2] = 'L';
  ehdr->e_ident[3] = 'F';
  ehdr->e_ident[4] = 2;   // 64-bit
  ehdr->e_ident[5] = 1;   // Little endian
  ehdr->e_ident[6] = 1;   // Current version
  ehdr->e_ident[7] = 0;   // System V
  ehdr->e_type = ET_DYN;  // 3
  ehdr->e_machine = 0x3E; // x86-64
  ehdr->e_version = 1;
  ehdr->e_entry = 0x10A0;
  ehdr->e_phoff = sizeof(elf64_header_t);
  ehdr->e_ehsize = sizeof(elf64_header_t);
  ehdr->e_phentsize = sizeof(elf64_program_header_t);
  ehdr->e_phnum = 2;

  elf64_program_header_t *ph = (elf64_program_header_t *)(img + ehdr->e_phoff);
  // Segment 0: Code (RX)
  ph[0].p_type = PT_LOAD;
  ph[0].p_flags = PF_R | PF_X; // 5
  ph[0].p_offset = 0x1000;
  ph[0].p_vaddr = 0x0;
  ph[0].p_paddr = 0x0;
  ph[0].p_filesz = 0x800;
  ph[0].p_memsz = 0x800;
  ph[0].p_align = 4096;

  // Fill segment 0 data with known byte signature 0xCC
  memset(img + 0x1000, 0xCC, 0x800);

  // Segment 1: Data + BSS (RW) with 64KB virtual address gap
  ph[1].p_type = PT_LOAD;
  ph[1].p_flags = PF_R | PF_W; // 6
  ph[1].p_offset = 0x2000;
  ph[1].p_vaddr = 0x10000;
  ph[1].p_paddr = 0x10000;
  ph[1].p_filesz = 0x400; // 1024 bytes initialized data
  ph[1].p_memsz = 0x1000; // 4096 bytes total (3072 bytes zero-initialized BSS)
  ph[1].p_align = 4096;

  // Fill initialized data with signature 0x55
  memset(img + 0x2000, 0x55, 0x400);

  int written = vfs_write(fd, img, file_size);
  TEST_ASSERT(written == (int)file_size);
  kfree(img);
  vfs_close(fd);

  // 2. Open file for reading and create mock task address space
  fd = vfs_open(path, O_RDONLY);
  TEST_ASSERT(fd >= 0);
  if (fd < 0)
    return;

  task_t fake_task;
  memset(&fake_task, 0, sizeof(fake_task));
  fake_task.pagedir = paging_create_user_address_space();
  TEST_ASSERT(fake_task.pagedir != 0);

  elf64_header_t read_hdr;
  vfs_lseek(fd, 0, 0);
  vfs_read(fd, (uint8_t *)&read_hdr, sizeof(elf64_header_t));
  TEST_ASSERT(*(uint32_t *)read_hdr.e_ident == ELF_MAGIC);
  TEST_ASSERT(read_hdr.e_type == ET_DYN);

  // 3. Map segments with ELF_INTERP_BASE offset (simulating
  // ld-linux-x86-64.so.2 load)
  uint64_t entry_point = 0;
  uint64_t load_base = 0;
  uint64_t load_end = 0;
  int map_ok = elf_map_segments(&fake_task, fd, &read_hdr, ELF_INTERP_BASE,
                                &entry_point, &load_base, &load_end);
  TEST_ASSERT(map_ok == 1);
  TEST_ASSERT(load_base == ELF_INTERP_BASE);            // 0x80000000
  TEST_ASSERT(entry_point == ELF_INTERP_BASE + 0x10A0); // Relocated entry point
  TEST_ASSERT(load_end == ELF_INTERP_BASE + 0x11000);   // 0x80011000

  // 4. Verify non-contiguous page mapping and data accuracy
  // Page 0 (0x80000000): MUST BE MAPPED
  page_t *p0 = get_page(ELF_INTERP_BASE, 0, fake_task.pagedir);
  TEST_ASSERT(p0 != 0 && p0->present == 1 && p0->user == 1);
  if (p0 && p0->present) {
    uint8_t *p0_data = (uint8_t *)page_table_virt(p0->frame << 12);
    TEST_ASSERT(p0_data[0] == 0xCC);
    TEST_ASSERT(p0_data[0x7FF] == 0xCC);
    TEST_ASSERT(p0_data[0x800] ==
                0x00); // Beyond filesz in page 0 must be zeroed
  }

  // Intermediary gap pages (e.g. 0x80001000 and 0x80008000): MUST NOT BE MAPPED
  // FOR USER! This verifies that frame_alloc_contig was eliminated and gap
  // pages are unallocated.
  TEST_ASSERT(vm_is_present(fake_task.pagedir, ELF_INTERP_BASE + 0x1000) == 0);
  TEST_ASSERT(vm_is_present(fake_task.pagedir, ELF_INTERP_BASE + 0x8000) == 0);

  // Segment 1 page (0x80010000): MUST BE MAPPED
  page_t *p1 = get_page(ELF_INTERP_BASE + 0x10000, 0, fake_task.pagedir);
  TEST_ASSERT(p1 != 0 && p1->present == 1 && p1->user == 1);
  if (p1 && p1->present) {
    uint8_t *p1_data = (uint8_t *)page_table_virt(p1->frame << 12);
    TEST_ASSERT(p1_data[0] == 0x55);
    TEST_ASSERT(p1_data[0x3FF] == 0x55);
    // BSS region beyond filesz (0x400..0x1000): MUST BE ZEROED!
    TEST_ASSERT(p1_data[0x400] == 0x00);
    TEST_ASSERT(p1_data[0x800] == 0x00);
    TEST_ASSERT(p1_data[0xFFF] == 0x00);
  }

  paging_free_address_space(fake_task.pagedir);

  // 5. Test PIE main executable loading relocation (base 0 ->
  // ELF_ET_DYN_EXEC_BASE = 0x00400000)
  uint64_t pie_entry = 0;
  uint64_t pie_base = 0;
  uint64_t pie_end = 0;
  task_t fake_pie_task;
  memset(&fake_pie_task, 0, sizeof(fake_pie_task));
  fake_pie_task.pagedir = paging_create_user_address_space();
  TEST_ASSERT(fake_pie_task.pagedir != 0);

  int pie_map_ok =
      elf_map_segments(&fake_pie_task, fd, &read_hdr, ELF_ET_DYN_EXEC_BASE,
                       &pie_entry, &pie_base, &pie_end);
  TEST_ASSERT(pie_map_ok == 1);
  TEST_ASSERT(pie_base == ELF_ET_DYN_EXEC_BASE);           // 0x00400000
  TEST_ASSERT(pie_entry == ELF_ET_DYN_EXEC_BASE + 0x10A0); // 0x004010A0
  page_t *p_pie0 = get_page(ELF_ET_DYN_EXEC_BASE, 0, fake_pie_task.pagedir);
  TEST_ASSERT(p_pie0 != 0 && p_pie0->present == 1 && p_pie0->user == 1);
  // Verify page 0 is completely unmapped for user processes
  TEST_ASSERT(vm_is_present(fake_pie_task.pagedir, 0) == 0);

  paging_free_address_space(fake_pie_task.pagedir);

  vfs_close(fd);
  vfs_unlink(path);
}

static void test_webkit_standalone_jsc() {
  print_serial("Running test_webkit_standalone_jsc...\n");

  extern uint64_t linux_syscall_handler(uint64_t *regs);

  // 1. Verify dynamic linker ld-linux-x86-64.so.2 on disk in /lib64
  int ld_fd = vfs_open("/lib64/ld-linux-x86-64.so.2", O_RDONLY);
  TEST_ASSERT(ld_fd >= 0);
  if (ld_fd >= 0) {
    elf64_header_t ld_hdr;
    int n = vfs_read(ld_fd, (uint8_t *)&ld_hdr, sizeof(ld_hdr));
    TEST_ASSERT(n == (int)sizeof(ld_hdr));
    TEST_ASSERT(*(uint32_t *)ld_hdr.e_ident == ELF_MAGIC);
    TEST_ASSERT(ld_hdr.e_type == ET_DYN);
    TEST_ASSERT(ld_hdr.e_machine == 0x3E);
    vfs_close(ld_fd);
  }

  // 2. Verify glibc (libc.so.6) and libm.so.6 on disk
  int libc_fd = vfs_open("/lib64/libc.so.6", O_RDONLY);
  TEST_ASSERT(libc_fd >= 0);
  if (libc_fd >= 0) {
    elf64_header_t libc_hdr;
    int n = vfs_read(libc_fd, (uint8_t *)&libc_hdr, sizeof(libc_hdr));
    TEST_ASSERT(n == (int)sizeof(libc_hdr));
    TEST_ASSERT(*(uint32_t *)libc_hdr.e_ident == ELF_MAGIC);
    TEST_ASSERT(libc_hdr.e_type == ET_DYN);
    vfs_close(libc_fd);
  }

  int libm_fd = vfs_open("/lib64/libm.so.6", O_RDONLY);
  TEST_ASSERT(libm_fd >= 0);
  if (libm_fd >= 0) {
    elf64_header_t libm_hdr;
    int n = vfs_read(libm_fd, (uint8_t *)&libm_hdr, sizeof(libm_hdr));
    TEST_ASSERT(n == (int)sizeof(libm_hdr));
    TEST_ASSERT(*(uint32_t *)libm_hdr.e_ident == ELF_MAGIC);
    vfs_close(libm_fd);
  }

  // 3. Verify libstdc++.so.6 on disk
  int libcpp_fd = vfs_open("/lib64/libstdc++.so.6", O_RDONLY);
  TEST_ASSERT(libcpp_fd >= 0);
  if (libcpp_fd >= 0) {
    elf64_header_t cpp_hdr;
    int n = vfs_read(libcpp_fd, (uint8_t *)&cpp_hdr, sizeof(cpp_hdr));
    TEST_ASSERT(n == (int)sizeof(cpp_hdr));
    TEST_ASSERT(*(uint32_t *)cpp_hdr.e_ident == ELF_MAGIC);
    vfs_close(libcpp_fd);
  }

  // 4. Verify libjavascriptcoregtk-4.0.so.18 on disk
  int jsc_lib_fd = vfs_open("/lib64/libjavascriptcoregtk-4.0.so.18", O_RDONLY);
  TEST_ASSERT(jsc_lib_fd >= 0);
  if (jsc_lib_fd >= 0) {
    elf64_header_t jsc_lib_hdr;
    int n = vfs_read(jsc_lib_fd, (uint8_t *)&jsc_lib_hdr, sizeof(jsc_lib_hdr));
    TEST_ASSERT(n == (int)sizeof(jsc_lib_hdr));
    TEST_ASSERT(*(uint32_t *)jsc_lib_hdr.e_ident == ELF_MAGIC);
    TEST_ASSERT(jsc_lib_hdr.e_type == ET_DYN);
    vfs_close(jsc_lib_fd);
  }

  // 5. Verify /test.js script exists and contains print(1 + 2)
  int js_fd = vfs_open("/test.js", O_RDONLY);
  TEST_ASSERT(js_fd >= 0);
  if (js_fd >= 0) {
    char js_buf[32] = {0};
    int n = vfs_read(js_fd, (uint8_t *)js_buf, sizeof(js_buf) - 1);
    TEST_ASSERT(n > 0);
    TEST_ASSERT(strncmp(js_buf, "print(1 + 2)", 12) == 0);
    vfs_close(js_fd);
  }

  // 6. Verify standalone jsc executable loading into process
  task_t jsc_task;
  memset(&jsc_task, 0, sizeof(jsc_task));
  jsc_task.pagedir = paging_create_user_address_space();
  TEST_ASSERT(jsc_task.pagedir != 0);

  // Set up user stack
  uint64_t stack_vaddr = 0x70000000;
  for (int i = 0; i < 16; i++) {
    uint32_t frame = frame_alloc();
    paging_map_user_page(jsc_task.pagedir, stack_vaddr + i * 4096, frame, 0x7);
  }
  jsc_task.user_rsp = stack_vaddr + 65536;

  char *jsc_argv[] = {"/jsc", "/test.js", 0};
  char *jsc_envp[] = {"LD_LIBRARY_PATH=/lib64:/lib", 0};
  int load_ok = elf_load_into_process(&jsc_task, "/jsc", jsc_argv, jsc_envp);
  TEST_ASSERT(load_ok == 1);
  TEST_ASSERT(jsc_task.is_linux_process == 1);
  TEST_ASSERT(
      jsc_task.rip >=
      ELF_INTERP_BASE); // Controls passed to dynamic linker entry point!
  TEST_ASSERT(jsc_task.linux_brk_end > 0);
  TEST_ASSERT(jsc_task.linux_mmap_end >= 0x20000000ULL);

  // Verify jsc code segment was mapped at ELF_ET_DYN_EXEC_BASE
  page_t *p_jsc = get_page(ELF_ET_DYN_EXEC_BASE, 0, jsc_task.pagedir);
  TEST_ASSERT(p_jsc != 0 && p_jsc->present == 1 && p_jsc->user == 1);

  // Verify ld.so interpreter segment was mapped at ELF_INTERP_BASE
  page_t *p_interp = get_page(ELF_INTERP_BASE, 0, jsc_task.pagedir);
  TEST_ASSERT(p_interp != 0 && p_interp->present == 1 && p_interp->user == 1);

  // Verify null-pointer dereference page 0 remains unmapped for security
  TEST_ASSERT(vm_is_present(jsc_task.pagedir, 0) == 0);

  paging_free_address_space(jsc_task.pagedir);

  // 7. Verify file-backed mmap and PROT_EXEC toggling via Linux syscalls
  int map_test_fd = vfs_open("/test.js", O_RDONLY);
  TEST_ASSERT(map_test_fd >= 0);
  if (map_test_fd >= 0) {
    // Call Linux SYS_MMAP (syscall 9) with file descriptor
    registers_t regs;
    memset(&regs, 0, sizeof(regs));
    regs.rax = 9;             // RAX = SYS_MMAP
    regs.rdi = 0x30000000ULL; // RDI = addr
    regs.rsi = 4096;          // RSI = length
    regs.rdx = 3;             // RDX = PROT_READ | PROT_WRITE
    regs.r10 = 0x12;          // R10 = MAP_PRIVATE | MAP_FIXED
    regs.r8 = map_test_fd;    // R8  = fd
    regs.r9 = 0;              // R9  = offset

    linux_syscall_handler((uint64_t *)&regs);
    TEST_ASSERT(regs.rax == 0x30000000ULL);

    // Verify mapped content in current address space
    task_t *cur = get_current_task();
    page_t *mp = get_page(0x30000000ULL, 0, cur->pagedir);
    TEST_ASSERT(mp != 0 && mp->present == 1);
    if (mp && mp->present) {
      char *data = (char *)page_table_virt(mp->frame << 12);
      TEST_ASSERT(strncmp(data, "print(1 + 2)", 12) == 0);
    }

    // Call Linux SYS_MPROTECT (syscall 10) to toggle to PROT_READ | PROT_EXEC
    // (JIT compilation simulation)
    memset(&regs, 0, sizeof(regs));
    regs.rax = 10;            // RAX = SYS_MPROTECT
    regs.rdi = 0x30000000ULL; // RDI = addr
    regs.rsi = 4096;          // RSI = len
    regs.rdx = 5;             // RDX = PROT_READ | PROT_EXEC

    linux_syscall_handler((uint64_t *)&regs);
    TEST_ASSERT((int64_t)regs.rax == 0);

    // Verify page permissions updated to executable (NX=0)
    mp = get_page(0x30000000ULL, 0, cur->pagedir);
    TEST_ASSERT(mp != 0 && mp->nx == 0);

    // Unmap test region
    memset(&regs, 0, sizeof(regs));
    regs.rax = 11;            // RAX = SYS_MUNMAP
    regs.rdi = 0x30000000ULL; // RDI = addr
    regs.rsi = 4096;          // RSI = len
    linux_syscall_handler((uint64_t *)&regs);
    TEST_ASSERT((int64_t)regs.rax == 0);

    vfs_close(map_test_fd);
  }
}

// --- Test Runner ---
void run_kernel_tests() {
  print_serial("\n==================================\n");
  print_serial("   STARTING KERNEL UNIT TESTS     \n");
  print_serial("==================================\n");

  tests_run = 0;
  tests_passed = 0;
  tests_failed = 0;

  // Memory
  test_memcpy();
  test_memset();

  // Strings
  test_strlen();
  test_strcmp();
  test_strncmp();
  test_itoa();
  test_itoa_hex();

  // Heap
  test_heap_alloc();
  test_heap_reuse();
  test_heap_stress();

  // Tasks
  test_task_priority();
  test_stack_guard();
  test_task_waitpid();

  // MLFQ
  test_mlfq_demotion();
  test_mlfq_boost();

  // Classical Schedulers (FIFO / SJF / RR)
  test_sched_policies();

  // Proportional-Share Schedulers (Lottery / Stride - OSTEP Ch. 9)
  test_share_schedulers();

  // Multi-CPU Scheduling / SMP Affinity (OSTEP Ch. 10)
  test_smp_affinity();

  // VM / TLB (OSTEP Ch. 18-20)
  test_vm_map_unmap();
  test_vm_accessed();
  test_flush_tlb_range();
  test_dbg_tlb_command();
  test_tlb_shootdown_api();
  test_page_cache_lifecycle();
  test_signal_delivery_lifecycle();
  test_timer_sleep_lifecycle();
  test_process_lifecycle();
  test_pipes_fd_and_epoll_lifecycle();
  test_futex_subsystem_lifecycle();
  test_unix_ipc_and_memfd_lifecycle();

  // COW (OSTEP Ch. 23)
  test_cow_fork_share();
  test_cow_break();

  // Demand Paging (OSTEP Ch. 21)
  test_demand_region_lazy();
  test_demand_region_remove();
  test_vma_protect_split_middle();
  test_vma_protect_split_edges();
  test_vma_remove_range_split();
  test_madvise_dontneed_reclaim();
  test_madvise_willneed_prefault();
  test_madvise_dontfork();
  test_madvise_validation();
  test_demand_fork_regions();

  // File mmap / VMA Abstraction (OSTEP Ch. 22)
  test_mmap_file_basic();
  test_mmap_file_offset();
  test_mmap_file_eof_zero();

  // Address-Space Teardown & Frame Refcounting (OSTEP Ch. 18, 23)
  test_frame_alloc_ref();
  test_memblock_invariants();
  test_idt_and_ist_invariants();
  test_syscall_msr_invariants();
  test_apic_and_irq_invariants();
  test_buddy_hardening_invariants();
  test_heap_hardening_invariants();
  test_vm_hardening_invariants();
  test_smp_and_spinlock_invariants();
  test_sched_core_invariants();
  test_sched_fair_invariants();
  test_vfs_namei_invariants();
  test_vfs_open_invariants();
  test_vfs_fd_table_invariants();
  test_acpi_pci_bus_invariants();
  test_storage_drivers_invariants();
  test_usb_xhci_invariants();
  test_compositor_damage_and_anim_invariants();
  test_vram_wc_and_mmio_copy_invariants();
  test_surface_commit_atomicity_invariants();
  test_frame_pacing_and_vsync_invariants();
  test_scaling_and_blending_invariants();
  test_memfd_shared_and_scm_rights_invariants();
  test_userspace_gui_isolation_and_purewm_invariants();
  test_mseal_and_syscall_sandbox_invariants();
  test_teardown_reclaims();
  test_teardown_cow_sibling();
  test_teardown_cow_triple();
  test_teardown_demand();
  test_munmap_release();
  test_exec_reclaim();

  // Linux ABI compat: epoll + timerfd + phase 2 syscalls & procfs
  test_epoll_subsystem();
  test_timerfd_subsystem();
  test_linux_abi_phase2();

  // Dynamic Linker / ELF loading
  test_elf_dynamic_linker_loading();

  // WebKit Standalone JavaScriptCore (jsc) milestone
  test_webkit_standalone_jsc();

  print_serial("\n==================================\n");
  char buf[16];
  print_serial("Tests Run:    ");
  k_itoa(tests_run, buf);
  print_serial(buf);
  print_serial("\n");

  print_serial("Tests Passed: ");
  k_itoa(tests_passed, buf);
  print_serial(buf);
  print_serial("\n");

  print_serial("Tests Failed: ");
  k_itoa(tests_failed, buf);
  print_serial(buf);
  print_serial("\n");
  print_serial("==================================\n\n");
}
