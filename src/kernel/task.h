#ifndef TASK_H
#define TASK_H

#include "hal/paging.h"
#include "spinlock.h"
#include "vm.h"
#include "signal.h"
#include <stdint.h>

#define TASK_MSG_QUEUE_SIZE 256

// Message types
typedef enum {
  MSG_NONE,
  MSG_KEYBOARD,
  MSG_MOUSE_MOVE,
  MSG_MOUSE_CLICK,
  MSG_MOUSE_SCROLL,
  MSG_WINDOW_EVENT,

  MSG_QUIT,
  MSG_SCREENSHOT,
  MSG_SHOW_SEARCH,
  MSG_USER
} msg_type_t;

// Standard Message Structure
typedef struct {
  msg_type_t type;
  int d1; // Data 1 (e.g., keycode or mouse X)
  int d2; // Data 2 (e.g., char or mouse Y)
  int d3; // Data 3 (e.g., buttons)
  int d4;
  void *ptr; // Optional pointer for complex payloads
} msg_t;

// Message Queue
typedef struct {
  msg_t queue[TASK_MSG_QUEUE_SIZE];
  int head;
  int tail;
  spinlock_irq_t lock;
} msg_queue_t;

// Process states
typedef enum {
  TASK_RUNNING,
  TASK_READY,
  TASK_BLOCKED,
  TASK_STOPPED,
  TASK_ZOMBIE
} task_state_t;

// Wait Queue Structure
struct task;
typedef struct wait_queue {
  struct task *head;
  struct task *tail;
} wait_queue_t;

// Task control block
struct vfs_files;

#define SECCOMP_MAX_BPF_INSNS 64

typedef struct {
  uint16_t code;
  uint8_t jt;
  uint8_t jf;
  uint32_t k;
} __attribute__((packed)) seccomp_bpf_insn_t;

typedef struct task {
  uint8_t fpu_state[512 + 16] __attribute__((aligned(16)));
  int id;                   // Process ID
  char name[32];            // Process Name
  uint64_t rsp;             // Current stack pointer
  uint64_t rbp;             // Base pointer
  uint64_t rip;             // Instruction pointer
  pml4_table_t *pagedir;    // Page directory
  task_state_t state;       // Current state
  uint64_t stack_base;      // Base pointer for stack (to free)
  uint64_t stack_size;      // Kernel stack size in bytes (for exact bounds check)
  int priority;             // Process priority (higher = more important)
  uint32_t time_slice;      // Total ticks per scheduling round
  uint32_t slice_remaining; // Ticks left in current round
  msg_queue_t msg_queue;    // IPC Event Queue
  int is_user;              // 1 if user process
  uint64_t user_stack_base;
  uint64_t user_rsp;
  uint32_t uid;          // Security: User ID
  uint32_t gid;          // Security: Group ID
  uint64_t cpu_ticks;    // Total CPU ticks consumed
  int cpu_usage_percent; // Last calculated CPU percentage
  struct vfs_files *files_tab; // Per-process or CLONE_FILES shared FD table
  int is_linux_process;  // 1 if this is a Linux-binary process
  uint64_t linux_brk_end; // Current program break for Linux compat
  uint64_t linux_mmap_end; // Current mmap base for Linux compat
  vma_t vmas[VM_MAX_REGIONS]; // Demand paging lazy regions (OSTEP Ch. 21)
  uint8_t vma_count;
  uint64_t fs_base;      // FS_BASE for TLS
  char cwd[256];         // Current working directory
  int is_thread;         // 1 if this is a thread sharing VM/files
  int tgid;              // Thread group ID (main process PID)
  uint64_t clear_child_tid; // Address to clear on thread exit
  uint64_t robust_list_head; // User-space robust futex list head
  uint64_t robust_list_len;  // Robust list length
  uint64_t wakeup_time_ms; // Expiration time for msleep/timer wait (0 = no timeout)
  uint64_t wakeup_time_ns; // High-resolution monotonic ns expiration deadline
  struct task *sleep_next; // Link in sorted timer sleep queue
  uint64_t sigaltstack_sp;   // Alternate signal stack base (sigaltstack)
  uint64_t sigaltstack_size; // Alternate signal stack size
  int32_t  sigaltstack_flags;// SS_DISABLE / SS_ONSTACK
  uint64_t sig_pending;      // Bitmask of pending signals (1..64)
  uint64_t sig_blocked;      // Bitmask of blocked signals
  linux_sigaction_t sigactions[LINUX_NSIG]; // Per-task signal action table
  linux_siginfo_t siginfo_pending[LINUX_NSIG]; // Per-signal pending metadata
  uint64_t default_sigrestorer; // Fallback sigreturn restorer stub address
  struct task *wait_next; // Link for the wait queue
  struct task *parent;    // fork's parent (0 = orphaned)
  int exit_code;          // set by exit(), read by parent's waitpid
  int waited;             // 1 = parent has reaped this zombie
  wait_queue_t children_wait; // Wait queue for parent waiting on children
  int mlfq_level;         // MLFQ: dynamic queue level (0..priority)
  int is_batch;           // 1 if batch job (subject to g_sched_policy)
  int sched_length;       // Declared job length (ticks / work units)
  uint64_t sched_arrival_ms; // Timestamp of job spawn/arrival
  uint64_t sched_start_ms;   // Timestamp of first dispatch
  uint64_t sched_finish_ms;  // Timestamp of process exit
  int tickets;            // Lottery/Stride: ticket count (proportional share)
  uint32_t stride;        // Stride: computed stride = STRIDE_BIG / tickets
  uint64_t pass;          // Stride: current pass value
  int8_t home_cpu;        // Core that created/spawned this task (steering hint)
  int8_t last_cpu;        // Core that most recently dispatched this task
  volatile uint8_t on_cpu; // Non-zero while switching away on a core
  uint8_t sandbox_enabled; // 1 = fail-closed syscall allowlist/BPF active (one-way latch)
  uint8_t sandbox_no_new_privs; // 1 = PR_SET_NO_NEW_PRIVS latched
  uint8_t sandbox_mask_active;  // 1 = bitmask allowlist enforced
  uint16_t sandbox_cbpf_len;    // >0 = cBPF filter program active
  uint64_t sandbox_linux_mask[8];  // Allowed Linux x86_64 syscalls (0..511)
  uint64_t sandbox_native_mask[4]; // Allowed PureOS native syscalls (0..255)
  seccomp_bpf_insn_t sandbox_cbpf[SECCOMP_MAX_BPF_INSNS];
  struct task *next;     // Link to next task in global run queue
} task_t;

// Waitpid flags and status macros
#define WNOHANG 1
#define WEXITSTATUS(status) (((status) >> 8) & 0xFF)
#define WIFEXITED(status)   (1)

// MLFQ (Multilevel Feedback Queue) constants
#define MLFQ_BOOST_TICKS 250   // R5: boost all tasks every 1s (250Hz tick)

// IPC Functions
task_t *get_task_by_name(const char *name);
int msg_send_to_name(const char *name, msg_t *msg);
int msg_send(int pid, msg_t *msg);
int msg_receive(msg_t *msg); // Pops from current task
int msg_peek(msg_t *msg);    // Peeks without popping

// Global lock protecting the task queue
extern spinlock_t task_queue_lock;
extern task_t *task_queue;

// Multitasking Interface
void init_multitasking();
uint64_t task_switch(uint64_t current_rsp);
uint64_t task_yield(uint64_t current_rsp);
task_t *create_task(void (*entry)(), char *name);
task_t *create_task_with_parent(void (*entry)(), char *name, task_t *parent);
task_t *create_user_process(const char *name, void *entry);
int task_launch_app(void (*entry)(void));
task_t *get_current_task();
void exit(int exit_code);
int task_waitpid(int pid, int *status, int options);
void jump_to_user_mode(uint64_t rip);

// Per-task syscall sandbox (seccomp-lite + cBPF filter)
int task_sandbox_enable(task_t *t, const uint64_t *linux_mask,
                        const uint64_t *native_mask);
int task_sandbox_attach_cbpf(task_t *t, const seccomp_bpf_insn_t *insns,
                             uint16_t len);
int64_t task_sandbox_eval_linux(task_t *t, registers_t *regs);
int task_sandbox_check_linux(task_t *t, uint64_t nr);
int task_sandbox_check_native(task_t *t, uint64_t nr);
void task_set_priority(int pid, int priority);
void task_kill(int pid);
task_t *get_task_by_pid(int pid);
int task_check_stack(task_t *t);
int task_fork(registers_t *regs);
int task_clone_thread(registers_t *regs, uint64_t flags, uint64_t child_stack, uint64_t ptid, uint64_t ctid, uint64_t new_tls);
int task_execve(const char *path, char *const argv[], char *const envp[], registers_t *regs);
int spawn_user_program(const char *path, char *const argv[], char *const envp[]);
int spawn_user_program_batch(const char *path, char *const argv[], char *const envp[], int length);
int spawn_user_program_batch_share(const char *path, char *const argv[], char *const envp[], int length, int tickets);
int get_current_task_id(void);
int task_is_running_on_any_core_task(task_t *t);
int task_stack_contains(task_t *t, uint64_t addr);
task_t *task_from_stack_addr(uint64_t addr);

// Hang / stall tracking
void kernel_heartbeat(void); // Desktop calls this each main-loop iteration
uint64_t get_last_heartbeat_ms(void);

void print_cpu_stats(void);

// Wait Queues & Sleep
void wait_queue_init(wait_queue_t *wq);
void task_sleep(wait_queue_t *wq);
void task_sleep_enqueue(wait_queue_t *wq);
void task_wake(wait_queue_t *wq);
void task_check_sleepers(uint64_t now_ms);
void task_check_sleepers_ns(uint64_t now_ns);
int task_sleep_ns(uint64_t duration_ns, int is_abstime, uint64_t *rem_ns_out);
void sleep_queue_insert_locked(task_t *t);
void sleep_queue_remove_locked(task_t *t);
int task_is_running_on_any_core_task(task_t *t);

// MLFQ
void mlfq_boost_all(void);   // R5: periodic anti-starvation boost

// Security
uint32_t task_get_uid(void);
uint32_t task_get_gid(void);
void task_set_uid(uint32_t uid);
void task_set_gid(uint32_t gid);

#endif
