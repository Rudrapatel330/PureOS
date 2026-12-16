import re

with open("src/kernel/task.c", "r") as f:
    code = f.read()

# Fix the double replacements
code = code.replace("cpu_cores[this_core].cpu_cores[this_core].task_queue_lock", "cpu_cores[this_core].task_queue_lock")

# The problem: inside get_task_by_pid, get_task_by_name, task_kill, update_cpu_stats, get_idle_cpu_usage, etc.
# We need to loop over ALL cores, not just use `cpu_cores[this_core]`, because `this_core` is undefined or we only check one core!

# Let's fix get_task_by_pid
old_get_pid = """task_t *get_task_by_pid(int pid) {
  if (!cpu_cores[this_core].task_queue)
    return 0;
  task_t *t = cpu_cores[this_core].task_queue;
  do {
    if (t->id == pid)
      return t;
    t = t->next;
  } while (t != cpu_cores[this_core].task_queue);
  return 0;
}"""
new_get_pid = """task_t *get_task_by_pid(int pid) {
  for (int c = 0; c < active_cpus; c++) {
    spinlock_acquire(&cpu_cores[c].task_queue_lock);
    if (cpu_cores[c].task_queue) {
      task_t *t = cpu_cores[c].task_queue;
      do {
        if (t->id == pid) {
          spinlock_release(&cpu_cores[c].task_queue_lock);
          return t;
        }
        t = t->next;
      } while (t != cpu_cores[c].task_queue);
    }
    spinlock_release(&cpu_cores[c].task_queue_lock);
  }
  return 0;
}"""
code = code.replace(old_get_pid, new_get_pid)

# get_task_by_name
old_get_name = """task_t *get_task_by_name(const char *name) {
  if (!cpu_cores[this_core].task_queue)
    return 0;
  task_t *t = cpu_cores[this_core].task_queue;
  do {
    if (strcmp(t->name, name) == 0)
      return t;
    t = t->next;
  } while (t != cpu_cores[this_core].task_queue);
  return 0;
}"""
new_get_name = """task_t *get_task_by_name(const char *name) {
  for (int c = 0; c < active_cpus; c++) {
    spinlock_acquire(&cpu_cores[c].task_queue_lock);
    if (cpu_cores[c].task_queue) {
      task_t *t = cpu_cores[c].task_queue;
      do {
        if (strcmp(t->name, name) == 0) {
          spinlock_release(&cpu_cores[c].task_queue_lock);
          return t;
        }
        t = t->next;
      } while (t != cpu_cores[c].task_queue);
    }
    spinlock_release(&cpu_cores[c].task_queue_lock);
  }
  return 0;
}"""
code = code.replace(old_get_name, new_get_name)

# task_set_priority
old_set_prio = """void task_set_priority(int pid, int priority) {
  __asm__ volatile("cli");
  task_t *t = cpu_cores[this_core].task_queue;
  if (!t) {
    __asm__ volatile("sti");
    return;
  }
  do {
    if (t->id == pid) {
      t->priority = priority;
      t->time_slice = (uint32_t)(priority < 1 ? 2 : priority * 2);
      t->slice_remaining = t->time_slice;
      break;
    }
    t = t->next;
  } while (t != cpu_cores[this_core].task_queue);
  __asm__ volatile("sti");
}"""
new_set_prio = """void task_set_priority(int pid, int priority) {
  task_t *t = get_task_by_pid(pid);
  if (t) {
    t->priority = priority;
    t->time_slice = (uint32_t)(priority < 1 ? 2 : priority * 2);
    t->slice_remaining = t->time_slice;
  }
}"""
code = code.replace(old_set_prio, new_set_prio)

# task_kill
old_kill = """void task_kill(int pid) {
  __asm__ volatile("cli");
  task_t *cur_kill = get_current();
  task_t *t = cpu_cores[this_core].task_queue;
  if (!t) {
    __asm__ volatile("sti");
    return;
  }

  do {
    if (t->id == pid) {
      if (t == cur_kill) {
        __asm__ volatile("sti");
        exit(0);
        return;
      }
      extern void vfs_close_all_fds(void **files);
      vfs_close_all_fds(t->files);
      t->state = TASK_STOPPED;
      print_serial(" [TASK KILLED: ");
      print_serial(t->name);
      print_serial("] ");
      break;
    }
    t = t->next;
  } while (t != cpu_cores[this_core].task_queue);
  __asm__ volatile("sti");
}"""
new_kill = """void task_kill(int pid) {
  task_t *cur_kill = get_current();
  if (cur_kill && cur_kill->id == pid) {
    exit(0);
    return;
  }
  task_t *t = get_task_by_pid(pid);
  if (t) {
    extern void vfs_close_all_fds(void **files);
    vfs_close_all_fds(t->files);
    t->state = TASK_STOPPED;
    print_serial(" [TASK KILLED: ");
    print_serial(t->name);
    print_serial("] ");
  }
}"""
code = code.replace(old_kill, new_kill)

# update_cpu_stats
old_stats = """void update_cpu_stats(void) {
  spinlock_acquire(&cpu_cores[this_core].task_queue_lock);
  if (!cpu_cores[this_core].task_queue) {
    spinlock_release(&cpu_cores[this_core].task_queue_lock);
    return;
  }
  uint64_t total_ticks = 0;
  task_t *t = cpu_cores[this_core].task_queue;
  do {
    total_ticks += t->cpu_ticks;
    t = t->next;
  } while (t != cpu_cores[this_core].task_queue);

  if (total_ticks == 0) {
    spinlock_release(&cpu_cores[this_core].task_queue_lock);
    return;
  }

  t = cpu_cores[this_core].task_queue;
  do {
    int pct = (t->cpu_ticks * 100) / total_ticks;
    t->cpu_usage_percent = pct;
    t->cpu_ticks = 0; // reset for next window
    t = t->next;
  } while (t != cpu_cores[this_core].task_queue);
  
  spinlock_release(&cpu_cores[this_core].task_queue_lock);
}"""
new_stats = """void update_cpu_stats(void) {
  for (int c = 0; c < active_cpus; c++) {
    spinlock_acquire(&cpu_cores[c].task_queue_lock);
    if (!cpu_cores[c].task_queue) {
      spinlock_release(&cpu_cores[c].task_queue_lock);
      continue;
    }
    uint64_t total_ticks = 0;
    task_t *t = cpu_cores[c].task_queue;
    do {
      total_ticks += t->cpu_ticks;
      t = t->next;
    } while (t != cpu_cores[c].task_queue);

    if (total_ticks > 0) {
      t = cpu_cores[c].task_queue;
      do {
        int pct = (t->cpu_ticks * 100) / total_ticks;
        t->cpu_usage_percent = pct;
        t->cpu_ticks = 0;
        t = t->next;
      } while (t != cpu_cores[c].task_queue);
    }
    spinlock_release(&cpu_cores[c].task_queue_lock);
  }
}"""
code = code.replace(old_stats, new_stats)

# get_idle_cpu_usage
old_idle = """uint32_t get_idle_cpu_usage(void) {
  spinlock_acquire(&cpu_cores[this_core].task_queue_lock);
  if (!cpu_cores[this_core].task_queue) {
    spinlock_release(&cpu_cores[this_core].task_queue_lock);
    return 0;
  }
  uint32_t idle_sum = 0;
  task_t *t = cpu_cores[this_core].task_queue;
  do {
    if (strcmp(t->name, "idle") == 0) {
      idle_sum += t->cpu_usage_percent;
    }
    t = t->next;
  } while (t != cpu_cores[this_core].task_queue);
  spinlock_release(&cpu_cores[this_core].task_queue_lock);
  return idle_sum;
}"""
new_idle = """uint32_t get_idle_cpu_usage(void) {
  uint32_t idle_sum = 0;
  for (int c = 0; c < active_cpus; c++) {
    spinlock_acquire(&cpu_cores[c].task_queue_lock);
    if (cpu_cores[c].task_queue) {
      task_t *t = cpu_cores[c].task_queue;
      do {
        if (strcmp(t->name, "idle") == 0) {
          idle_sum += t->cpu_usage_percent;
        }
        t = t->next;
      } while (t != cpu_cores[c].task_queue);
    }
    spinlock_release(&cpu_cores[c].task_queue_lock);
  }
  return idle_sum / (active_cpus > 0 ? active_cpus : 1);
}"""
code = code.replace(old_idle, new_idle)

with open("src/kernel/task.c", "w") as f:
    f.write(code)

print("Fixed task.c global searches")
