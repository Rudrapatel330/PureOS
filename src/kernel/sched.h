#ifndef SCHED_H
#define SCHED_H

#include <stdint.h>

// Scheduling policies
typedef enum {
  SCHED_MLFQ = 0,
  SCHED_FIFO,
  SCHED_SJF,
  SCHED_RR,
  SCHED_LOTTERY,
  SCHED_STRIDE
} sched_policy_t;

// Round-Robin / Lottery / Stride quantum for batch tasks (4 ticks @ 250Hz = 16ms)
#define RR_QUANTUM_TICKS 4

// Stride scheduling constant: large integer divided by tickets
#define STRIDE_BIG 10000

// Batch job execution statistics
typedef struct {
  int pid;
  int sched_length;
  uint64_t sched_arrival_ms;
  uint64_t sched_start_ms;
  uint64_t sched_finish_ms;
  uint32_t sched_quanta;
  int used;
} sched_stat_t;

#define SCHED_MAX_STATS 16

extern sched_stat_t g_sched_stats[SCHED_MAX_STATS];
extern sched_policy_t g_sched_policy;

// Policy control
sched_policy_t sched_get_policy(void);
int sched_set_policy(sched_policy_t policy);
const char *sched_policy_name(sched_policy_t policy);

// Stats management
void sched_stats_reset(void);
void sched_stat_record_spawn(int pid, int length, uint64_t arrival_ms);
void sched_stat_record_start(int pid, uint64_t start_ms);
void sched_stat_record_finish(int pid, uint64_t finish_ms);
void sched_stat_record_grant(int pid);
sched_stat_t *sched_stat_get(int pid);
sched_stat_t *sched_stat_get_by_index(int idx);
int sched_stat_count(void);

// Core batch selector
struct task;
struct task *sched_pick_batch(struct task *current_task, int is_yield);

// SMP / Cache Affinity selector & stats
extern uint64_t sched_migrations;
void sched_note_migration(int from_core, int to_core);
struct task *sched_best_ready(int core, struct task *start, int match_level);

#endif // SCHED_H
