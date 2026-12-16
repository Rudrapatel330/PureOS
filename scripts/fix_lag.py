import re

with open("src/kernel/task.c", "r") as f:
    code = f.read()

# Add global_tasks array
code = code.replace("static int next_pid = 1;", "static int next_pid = 1;\ntask_t *global_tasks[1024] = {0};")

# Add global_tasks[id] = t in task creations
code = re.sub(r'(init_task->id = next_pid\+\+;)', r'\1\n  global_tasks[init_task->id] = init_task;', code)
code = re.sub(r'(t->id = next_pid\+\+;)', r'\1\n  global_tasks[t->id] = t;', code)
code = re.sub(r'(child->id = next_pid\+\+;)', r'\1\n  global_tasks[child->id] = child;', code)

# In the reaper, remove from global_tasks
# Look for: kfree(t_reap);
code = code.replace("kfree(t_reap);", "global_tasks[t_reap->id] = 0;\n      kfree(t_reap);")

# Rewrite get_task_by_pid
old_get_pid = """task_t *get_task_by_pid(int pid) {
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
new_get_pid = """task_t *get_task_by_pid(int pid) {
  if (pid >= 0 && pid < 1024) return global_tasks[pid];
  return 0;
}"""
code = code.replace(old_get_pid, new_get_pid)

# Rewrite get_task_by_name
old_get_name = """task_t *get_task_by_name(const char *name) {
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
new_get_name = """task_t *get_task_by_name(const char *name) {
  for (int i = 0; i < 1024; i++) {
    if (global_tasks[i] && strcmp(global_tasks[i]->name, name) == 0) {
      return global_tasks[i];
    }
  }
  return 0;
}"""
code = code.replace(old_get_name, new_get_name)

with open("src/kernel/task.c", "w") as f:
    f.write(code)

print("Lag fixed")
