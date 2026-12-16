#include "sched.h"
#include "task.h"
#include "../string.h"
#include "../random.h"
#include "spinlock.h"

sched_policy_t g_sched_policy = SCHED_MLFQ;
sched_stat_t g_sched_stats[SCHED_MAX_STATS];
static spinlock_irq_t sched_stats_lock = {{0}, 0};

sched_policy_t sched_get_policy(void) {
  return (sched_policy_t)__atomic_load_n(&g_sched_policy, __ATOMIC_RELAXED);
}

int sched_set_policy(sched_policy_t policy) {
  if (policy < SCHED_MLFQ || policy > SCHED_STRIDE) {
    return -1;
  }
  __atomic_store_n(&g_sched_policy, policy, __ATOMIC_RELEASE);
  return 0;
}

const char *sched_policy_name(sched_policy_t policy) {
  switch (policy) {
    case SCHED_MLFQ:    return "MLFQ";
    case SCHED_FIFO:    return "FIFO";
    case SCHED_SJF:     return "SJF";
    case SCHED_RR:      return "RR";
    case SCHED_LOTTERY: return "LOTTERY";
    case SCHED_STRIDE:  return "STRIDE";
    default:            return "UNKNOWN";
  }
}

void sched_stats_reset(void) {
  spinlock_irq_acquire(&sched_stats_lock);
  memset(g_sched_stats, 0, sizeof(g_sched_stats));
  spinlock_irq_release(&sched_stats_lock);
}

void sched_stat_record_spawn(int pid, int length, uint64_t arrival_ms) {
  spinlock_irq_acquire(&sched_stats_lock);
  // Check if PID already exists
  for (int i = 0; i < SCHED_MAX_STATS; i++) {
    if (g_sched_stats[i].used && g_sched_stats[i].pid == pid) {
      g_sched_stats[i].sched_length = length;
      g_sched_stats[i].sched_arrival_ms = arrival_ms;
      g_sched_stats[i].sched_start_ms = 0;
      g_sched_stats[i].sched_finish_ms = 0;
      g_sched_stats[i].sched_quanta = 0;
      spinlock_irq_release(&sched_stats_lock);
      return;
    }
  }

  // Find first unused slot
  for (int i = 0; i < SCHED_MAX_STATS; i++) {
    if (!g_sched_stats[i].used) {
      g_sched_stats[i].pid = pid;
      g_sched_stats[i].sched_length = length;
      g_sched_stats[i].sched_arrival_ms = arrival_ms;
      g_sched_stats[i].sched_start_ms = 0;
      g_sched_stats[i].sched_finish_ms = 0;
      g_sched_stats[i].sched_quanta = 0;
      g_sched_stats[i].used = 1;
      spinlock_irq_release(&sched_stats_lock);
      return;
    }
  }
  spinlock_irq_release(&sched_stats_lock);
}

void sched_stat_record_start(int pid, uint64_t start_ms) {
  spinlock_irq_acquire(&sched_stats_lock);
  for (int i = 0; i < SCHED_MAX_STATS; i++) {
    if (g_sched_stats[i].used && g_sched_stats[i].pid == pid) {
      if (g_sched_stats[i].sched_start_ms == 0) {
        g_sched_stats[i].sched_start_ms = start_ms;
      }
      spinlock_irq_release(&sched_stats_lock);
      return;
    }
  }
  spinlock_irq_release(&sched_stats_lock);
}

void sched_stat_record_finish(int pid, uint64_t finish_ms) {
  spinlock_irq_acquire(&sched_stats_lock);
  for (int i = 0; i < SCHED_MAX_STATS; i++) {
    if (g_sched_stats[i].used && g_sched_stats[i].pid == pid) {
      g_sched_stats[i].sched_finish_ms = finish_ms;
      spinlock_irq_release(&sched_stats_lock);
      return;
    }
  }
  spinlock_irq_release(&sched_stats_lock);
}

void sched_stat_record_grant(int pid) {
  spinlock_irq_acquire(&sched_stats_lock);
  for (int i = 0; i < SCHED_MAX_STATS; i++) {
    if (g_sched_stats[i].used && g_sched_stats[i].pid == pid) {
      g_sched_stats[i].sched_quanta++;
      spinlock_irq_release(&sched_stats_lock);
      return;
    }
  }
  spinlock_irq_release(&sched_stats_lock);
}

sched_stat_t *sched_stat_get(int pid) {
  spinlock_irq_acquire(&sched_stats_lock);
  for (int i = 0; i < SCHED_MAX_STATS; i++) {
    if (g_sched_stats[i].used && g_sched_stats[i].pid == pid) {
      spinlock_irq_release(&sched_stats_lock);
      return &g_sched_stats[i];
    }
  }
  spinlock_irq_release(&sched_stats_lock);
  return 0;
}

sched_stat_t *sched_stat_get_by_index(int idx) {
  if (idx < 0 || idx >= SCHED_MAX_STATS) return 0;
  spinlock_irq_acquire(&sched_stats_lock);
  sched_stat_t *res = g_sched_stats[idx].used ? &g_sched_stats[idx] : 0;
  spinlock_irq_release(&sched_stats_lock);
  return res;
}

int sched_stat_count(void) {
  spinlock_irq_acquire(&sched_stats_lock);
  int count = 0;
  for (int i = 0; i < SCHED_MAX_STATS; i++) {
    if (g_sched_stats[i].used) count++;
  }
  spinlock_irq_release(&sched_stats_lock);
  return count;
}

struct task *sched_pick_batch(struct task *current_task, int is_yield) {
  extern task_t *task_queue;
  if (!task_queue) return 0;

  if (g_sched_policy == SCHED_FIFO) {
    // Non-preemptive: if current batch task is RUNNING and not yielding, continue
    if (current_task && current_task->is_batch &&
        current_task->state == TASK_RUNNING && !is_yield) {
      return current_task;
    }

    // Otherwise, select READY batch task with earliest arrival time
    task_t *best = 0;
    task_t *t = task_queue;
    do {
      if (t->is_batch && t->state == TASK_READY && !t->on_cpu &&
          !task_is_running_on_any_core_task(t)) {
        if (!best || t->sched_arrival_ms < best->sched_arrival_ms) {
          best = t;
        }
      }
      t = t->next;
    } while (t != task_queue);

    return best;
  }

  if (g_sched_policy == SCHED_SJF) {
    // Non-preemptive: if current batch task is RUNNING and not yielding, continue
    if (current_task && current_task->is_batch &&
        current_task->state == TASK_RUNNING && !is_yield) {
      return current_task;
    }

    // Otherwise, select READY batch task with smallest declared sched_length
    task_t *best = 0;
    task_t *t = task_queue;
    do {
      if (t->is_batch && t->state == TASK_READY && !t->on_cpu &&
          !task_is_running_on_any_core_task(t)) {
        if (!best) {
          best = t;
        } else if (t->sched_length < best->sched_length) {
          best = t;
        } else if (t->sched_length == best->sched_length &&
                   t->sched_arrival_ms < best->sched_arrival_ms) {
          best = t;
        }
      }
      t = t->next;
    } while (t != task_queue);

    return best;
  }

  if (g_sched_policy == SCHED_RR) {
    // Preemptive cyclic round-robin
    if (current_task && current_task->is_batch &&
        current_task->state == TASK_RUNNING &&
        current_task->slice_remaining > 0 && !is_yield) {
      return current_task;
    }

    // Pick next READY batch task with slice_remaining > 0 cyclically
    task_t *start = current_task ? current_task->next : task_queue;
    task_t *t = start;
    task_t *next_batch = 0;

    do {
      if (t->is_batch && t->state == TASK_READY && !t->on_cpu &&
          !task_is_running_on_any_core_task(t) && t->slice_remaining > 0) {
        next_batch = t;
        break;
      }
      t = t->next;
    } while (t != start);

    // If no batch task has remaining slice, refill all READY batch tasks
    if (!next_batch) {
      t = start;
      do {
        if (t->is_batch && t->state == TASK_READY && !t->on_cpu &&
            !task_is_running_on_any_core_task(t)) {
          t->time_slice = RR_QUANTUM_TICKS;
          t->slice_remaining = RR_QUANTUM_TICKS;
          if (!next_batch) {
            next_batch = t;
          }
        }
        t = t->next;
      } while (t != start);

      if (current_task && current_task->is_batch && current_task->state == TASK_RUNNING) {
        current_task->time_slice = RR_QUANTUM_TICKS;
        current_task->slice_remaining = RR_QUANTUM_TICKS;
      }
    }

    return next_batch;
  }

  if (g_sched_policy == SCHED_LOTTERY) {
    // Preemptive lottery scheduling (16ms quantum)
    if (current_task && current_task->is_batch &&
        current_task->state == TASK_RUNNING &&
        current_task->slice_remaining > 0 && !is_yield) {
      return current_task;
    }

    // 1. Sum tickets of all READY batch tasks
    int total_tickets = 0;
    task_t *t = task_queue;
    do {
      if (t->is_batch && t->state == TASK_READY && !t->on_cpu &&
          !task_is_running_on_any_core_task(t)) {
        int tkt = t->tickets > 0 ? t->tickets : 1;
        total_tickets += tkt;
      }
      t = t->next;
    } while (t != task_queue);

    if (total_tickets <= 0) return 0;

    // 2. Draw winning ticket
    uint32_t r = k_rand() % (uint32_t)total_tickets;

    // 3. Walk queue from current_task->next accumulating tickets
    task_t *start = current_task ? current_task->next : task_queue;
    t = start;
    task_t *winner = 0;
    int acc = 0;
    do {
      if (t->is_batch && t->state == TASK_READY && !t->on_cpu &&
          !task_is_running_on_any_core_task(t)) {
        int tkt = t->tickets > 0 ? t->tickets : 1;
        acc += tkt;
        if (acc > (int)r) {
          winner = t;
          break;
        }
      }
      t = t->next;
    } while (t != start);

    if (!winner) {
      // Fallback to first ready batch
      t = start;
      do {
        if (t->is_batch && t->state == TASK_READY && !t->on_cpu &&
            !task_is_running_on_any_core_task(t)) {
          winner = t;
          break;
        }
        t = t->next;
      } while (t != start);
    }

    if (winner) {
      winner->time_slice = RR_QUANTUM_TICKS;
      winner->slice_remaining = RR_QUANTUM_TICKS;
      sched_stat_record_grant(winner->id);
    }

    return winner;
  }

  if (g_sched_policy == SCHED_STRIDE) {
    // Preemptive stride scheduling (16ms quantum)
    if (current_task && current_task->is_batch &&
        current_task->state == TASK_RUNNING &&
        current_task->slice_remaining > 0 && !is_yield) {
      return current_task;
    }

    // Winner = READY batch task with minimum pass (first-found on ties)
    task_t *start = current_task ? current_task->next : task_queue;
    task_t *t = start;
    task_t *winner = 0;

    do {
      if (t->is_batch && t->state == TASK_READY && !t->on_cpu &&
          !task_is_running_on_any_core_task(t)) {
        int tkt = t->tickets > 0 ? t->tickets : 1;
        t->stride = STRIDE_BIG / tkt;
        if (t->stride == 0) t->stride = 1;

        if (!winner || t->pass < winner->pass) {
          winner = t;
        }
      }
      t = t->next;
    } while (t != start);

    if (winner) {
      winner->pass += winner->stride;
      winner->time_slice = RR_QUANTUM_TICKS;
      winner->slice_remaining = RR_QUANTUM_TICKS;
      sched_stat_record_grant(winner->id);
    }

    return winner;
  }

  return 0;
}

uint64_t sched_migrations = 0;

void sched_note_migration(int from_core, int to_core) {
  (void)from_core;
  (void)to_core;
  __atomic_fetch_add(&sched_migrations, 1, __ATOMIC_RELAXED);
}

// Prefer candidates that last ran on `core`; then those homed on `core`;
// ties fall back to first-found round-robin.
// match_level < 0 = accept any level.
struct task *sched_best_ready(int core, struct task *start, int match_level) {
  if (!start) return 0;

  task_t *best_task = 0;
  int best_score = -1;

  task_t *t = start;
  do {
    if (t->state == TASK_READY && !t->on_cpu &&
        !task_is_running_on_any_core_task(t)) {
      if (match_level >= 0 && t->mlfq_level != match_level) {
        t = t->next;
        continue;
      }

      if (g_sched_policy != SCHED_MLFQ && match_level >= 0 && t->is_batch) {
        t = t->next;
        continue;
      }

      int is_non_idle = (t->priority > 0) ? 1 : 0;
      int has_slice = (t->slice_remaining > 0) ? 1 : 0;
      int affinity = 0;
      if (core >= 0 && t->last_cpu == core) {
        affinity = 2;
      } else if (core >= 0 && t->home_cpu == core) {
        affinity = 1;
      }

      int score = (is_non_idle * 100) + (has_slice * 10) + affinity;
      if (score > best_score) {
        best_score = score;
        best_task = t;
      }
    }
    t = t->next;
  } while (t != start);

  return best_task;
}
