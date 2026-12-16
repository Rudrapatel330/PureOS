// hang.c - watchdog-driven hang/deadlock recovery.
//
// The kernel already preempts every 8ms, so a simple infinite loop cannot
// freeze the system.  Freezes come from livelocks on shared state (lwip
// mutexes/mboxes, the AC97 capture device) where every task spins/yields in
// a blocking primitive that never returns.  The timer watchdog in timer.c
// calls hang_recover() when the desktop task has not reported a heartbeat for
// too long.  This picks the longest-stuck non-system task, stops it, and
// releases the shared lwip/audio state it may hold so the remaining tasks
// (including the desktop) can make progress again.

#include "hang.h"
#include "../sched/task.h"
#include "crash.h"
#include <stddef.h>

extern void print_serial(const char *str);

// Reset every registered lwip mutex/mbox lock (sys_arch.c). IRQ-safe.
extern void lwip_recover(void);

// Abandon all lwip sockets owned by `pid` (sockets.c). IRQ-safe.
extern void lwip_close_all_for_pid(int pid);

// Stop/clear the AC97 capture device if owned by `pid` (ac97.c). IRQ-safe.
extern void ac97_release_capture(int pid);

// Pick the longest-stuck task that is (a) in a blocking wait and (b) not a
// system task. Returns NULL if there is no such task.
static task_t *hang_pick_victim(task_t *start) {
  task_t *victim = NULL;
  task_t *t = start->next;

  do {
    if (t->state == TASK_BLOCKED && !crash_task_is_system(t)) {
      if (!victim) {
        victim = t;
      }
    }
    t = t->next;
  } while (t != start->next);

  return victim;
}

void hang_recover(void) {
  task_t *current = get_current_task();
  if (!current)
    return;

  extern spinlock_t task_queue_lock;
  spinlock_acquire(&task_queue_lock);
  task_t *victim = hang_pick_victim(current);
  spinlock_release(&task_queue_lock);

  // No task was found in a blocking wait. If the task that was interrupted by
  // this timer IRQ is a non-system task, it is the most likely IRQs-on
  // spinner holding up core 0 — treat it as the victim so the scheduler
  // stops giving it CPU time.
  if (!victim && !crash_task_is_system(current)) {
    victim = current;
    print_serial("\n[HANG] No waiting victim - blaming running task '");
    print_serial(current->name);
    print_serial("'\n");
  }

  print_serial("\n[HANG] System stall detected - recovering");
  if (victim) {
    print_serial(", stopping task '");
    print_serial(victim->name);
    print_serial("'\n");

    // Only stop a task that is not currently executing on another core.
    // If the victim is the current task, the timer's task_switch() below will
    // switch away from it (it is now STOPPED and the scheduler will not
    // resume it).  The reaper frees it on a later switch.
    if (victim == current) {
      victim->state = TASK_ZOMBIE;
    } else {
      extern int task_is_running_on_any_core_task(task_t *t);
      if (!task_is_running_on_any_core_task(victim)) {
        victim->state = TASK_ZOMBIE;
      }
    }

    lwip_close_all_for_pid(victim->id);
    ac97_release_capture(victim->id);
  } else {
    print_serial(" (no app task to blame)\n");
  }

  // Unblock every lwip waiter immediately so their calls return errors
  // (Layer 1 timeouts) instead of spinning forever.
  lwip_recover();
}
