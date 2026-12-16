import sys
import re

with open("src/kernel/task.c", "r") as f:
    code = f.read()

# 1. Remove globals
code = code.replace("static task_t *task_queue = 0;\n", "")
code = code.replace("spinlock_t task_queue_lock;\n", "")

# 2. init_multitasking
old_init = """void init_multitasking() {
  print_serial("TASK: Initializing scheduler...\\n");
  spinlock_init(&task_queue_lock);
  create_task(kernel_task, "kernel");
}"""
new_init = """void init_multitasking() {
  print_serial("TASK: Initializing scheduler...\\n");
  for (int i = 0; i < MAX_CPUS; i++) {
    spinlock_init(&cpu_cores[i].task_queue_lock);
    cpu_cores[i].task_queue = 0;
    cpu_cores[i].task_count = 0;
  }
  create_task(kernel_task, "kernel");
}"""
code = code.replace(old_init, new_init)

# 3. enqueue_task helper
code = code.replace('int next_pid = 1;\n', 'int next_pid = 1;\n\nstatic void enqueue_task_to_core(int core_id, task_t *t) {\n  spinlock_acquire(&cpu_cores[core_id].task_queue_lock);\n  if (!cpu_cores[core_id].task_queue) {\n    cpu_cores[core_id].task_queue = t;\n    t->next = t;\n  } else {\n    t->next = cpu_cores[core_id].task_queue->next;\n    cpu_cores[core_id].task_queue->next = t;\n    cpu_cores[core_id].task_queue = t;\n  }\n  cpu_cores[core_id].task_count++;\n  spinlock_release(&cpu_cores[core_id].task_queue_lock);\n}\n')

# 4. create_task appending
old_append = """  spinlock_acquire(&task_queue_lock);
  if (!task_queue) {
    task_queue = t;
    t->next = t;
  } else {
    t->next = task_queue->next;
    task_queue->next = t;
    task_queue = t;
  }
  spinlock_release(&task_queue_lock);"""
new_append = """  t->pinned_cpu = -1;
  int best_core = 0;
  uint32_t min_tasks = 0xFFFFFFFF;
  for (int c = 0; c < active_cpus; c++) {
    if (cpu_cores[c].task_count < min_tasks) {
      min_tasks = cpu_cores[c].task_count;
      best_core = c;
    }
  }
  if (strcmp(name, "kernel") == 0) best_core = 0; // kernel always on BSP
  enqueue_task_to_core(best_core, t);"""
code = code.replace(old_append, new_append)

# 5. task_switch rewriting
# Replace task_queue_lock with cpu_cores[this_core].task_queue_lock inside task_switch
code = re.sub(r'spinlock_acquire\(&task_queue_lock\);', 'spinlock_acquire(&cpu_cores[this_core].task_queue_lock);', code, count=1)
# Replace task_queue with cpu_cores[this_core].task_queue inside task_switch
# We need to do this carefully. task_switch goes from "uint64_t task_switch" to the end of the function.
switch_start = code.find("uint64_t task_switch")
switch_end = code.find("task_t *create_task", switch_start)

switch_body = code[switch_start:switch_end]
switch_body = switch_body.replace("task_queue", "cpu_cores[this_core].task_queue")
switch_body = switch_body.replace("task_queue_lock", "cpu_cores[this_core].task_queue_lock")
# Also implement basic work stealing in task_switch if next_task is 0 or current_task?
# Actually, let's keep it simple first. No work stealing yet, just per-cpu runqueues.
code = code[:switch_start] + switch_body + code[switch_end:]

# 6. task_fork
old_fork_append = """  spinlock_acquire(&task_queue_lock);
  task_t *cur_fork = get_current();
  child->next = cur_fork->next;
  cur_fork->next = child;
  spinlock_release(&task_queue_lock);"""
new_fork_append = """  child->pinned_cpu = -1;
  int this_core = get_core_id();
  enqueue_task_to_core(this_core, child);"""
code = code.replace(old_fork_append, new_fork_append)

with open("src/kernel/task.c", "w") as f:
    f.write(code)
print("task.c updated")
