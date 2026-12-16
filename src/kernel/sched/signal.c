#include "signal.h"
#include "task.h"
#include "syscall.h"
#include <string.h>

extern void print_serial(const char *);

extern task_t *global_tasks[1024];
extern task_t *task_queue;
extern spinlock_t task_queue_lock;
extern void exit(int status);
extern void linux_helper_save_fpu(void *fpu_state);
extern void linux_helper_restore_fpu(const void *fpu_state);

void signal_init_task(task_t *t) {
  if (!t) return;
  t->sig_pending = 0;
  t->sig_blocked = 0;
  t->default_sigrestorer = 0;
  memset(t->sigactions, 0, sizeof(t->sigactions));
  memset(t->siginfo_pending, 0, sizeof(t->siginfo_pending));
}

int signal_send(task_t *target, int sig, const linux_siginfo_t *info) {
  if (!target) return -3; // -ESRCH
  if (sig < 1 || sig > LINUX_NSIG) return -22; // -EINVAL
  if (sig == 0) return 0; // Null signal test

  // Assert pending signal bit
  target->sig_pending |= (1ULL << (sig - 1));

  // Store metadata
  if (info) {
    memcpy(&target->siginfo_pending[sig - 1], info, sizeof(linux_siginfo_t));
  } else {
    memset(&target->siginfo_pending[sig - 1], 0, sizeof(linux_siginfo_t));
    target->siginfo_pending[sig - 1].si_signo = sig;
    task_t *cur = get_current_task();
    if (cur) {
      target->siginfo_pending[sig - 1].si_pid = (int32_t)cur->id;
      target->siginfo_pending[sig - 1].si_uid = (uint32_t)cur->uid;
    }
  }

  // Wake target if blocked
  if (target->state == TASK_BLOCKED) {
    uint64_t rflags;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags));
    spinlock_acquire(&task_queue_lock);
    sleep_queue_remove_locked(target);
    target->state = TASK_READY;
    target->wakeup_time_ms = 0;
    target->wakeup_time_ns = 0;
    spinlock_release(&task_queue_lock);
    __asm__ volatile("push %0; popfq" ::"r"(rflags));
  } else if (target->state == TASK_STOPPED && sig == SIGCONT) {
    target->state = TASK_READY;
  }

  return 0;
}

int signal_send_pid(int pid, int sig) {
  if (sig < 0 || sig > LINUX_NSIG) return -22; // -EINVAL

  if (pid > 0) {
    if (pid >= 1024) return -3; // -ESRCH
    task_t *t = global_tasks[pid];
    if (!t) return -3; // -ESRCH
    return signal_send(t, sig, NULL);
  } else if (pid == 0) {
    task_t *cur = get_current_task();
    if (!cur) return -3;
    int cur_tgid = cur->tgid ? cur->tgid : (int)cur->id;
    int sent = 0;
    for (int i = 1; i < 1024; i++) {
      task_t *t = global_tasks[i];
      if (t && (t->tgid == cur_tgid || (int)t->id == cur_tgid)) {
        signal_send(t, sig, NULL);
        sent++;
      }
    }
    return sent > 0 ? 0 : -3;
  } else if (pid == -1) {
    task_t *cur = get_current_task();
    int sent = 0;
    for (int i = 1; i < 1024; i++) {
      task_t *t = global_tasks[i];
      if (t && t != cur && t->is_user) {
        signal_send(t, sig, NULL);
        sent++;
      }
    }
    return sent > 0 ? 0 : -3;
  }

  return -22; // -EINVAL
}

int signal_send_group(int pgrp, int sig) {
  if (pgrp <= 0) return signal_send_pid(0, sig);
  int sent = 0;
  for (int i = 1; i < 1024; i++) {
    task_t *t = global_tasks[i];
    if (t && (t->tgid == pgrp || (int)t->id == pgrp)) {
      signal_send(t, sig, NULL);
      sent++;
    }
  }
  return sent > 0 ? 0 : -3;
}

static void handle_default_signal(task_t *cur, int sig) {
  switch (sig) {
  case SIGCHLD:
  case SIGURG:
  case SIGWINCH:
    return; // Ignored by default

  case SIGSTOP:
  case SIGTSTP:
  case SIGTTIN:
  case SIGTTOU:
    cur->state = TASK_STOPPED;
    return;

  case SIGCONT:
    cur->state = TASK_READY;
    return;

  default:
    print_serial("SIGNAL: Process '");
    print_serial(cur->name);
    print_serial("' terminated by signal ");
    char num[8];
    extern void k_itoa(int, char *);
    k_itoa(sig, num);
    print_serial(num);
    print_serial("\n");
    exit(128 + sig);
    break;
  }
}

int x64_setup_rt_frame(task_t *task, registers_t *regs, int sig, const linux_sigaction_t *ka, const linux_siginfo_t *info) {
  uint64_t sp = regs->rsp;

  // 1. Skip 128-byte System V AMD64 Red Zone
  sp -= 128;

  // 2. Alternate signal stack switching (sigaltstack)
  if ((ka->sa_flags & SA_ONSTACK) &&
      task->sigaltstack_sp &&
      !(task->sigaltstack_flags & 2 /* SS_ONSTACK */) &&
      !(task->sigaltstack_flags & 1 /* SS_DISABLE */)) {
    sp = task->sigaltstack_sp + task->sigaltstack_size;
    task->sigaltstack_flags |= 2; // Mark SS_ONSTACK active
  }

  // 3. Allocate rt_sigframe and align stack: (sp % 16 == 8)
  sp -= sizeof(rt_sigframe_t);
  sp = (sp & ~15ULL) - 8;

  rt_sigframe_t *frame = (rt_sigframe_t *)sp;

  // 4. Memory boundary check
  if (!is_user_range((const void *)frame, sizeof(rt_sigframe_t))) {
    print_serial("SIGNAL: User stack out of range for sigframe!\n");
    exit(128 + SIGSEGV);
    return -1;
  }

  // 5. Populate return code trampoline
  frame->pretcode = ka->sa_restorer ? ka->sa_restorer : task->default_sigrestorer;

  // 6. Populate siginfo
  if (info) {
    memcpy(&frame->info, info, sizeof(linux_siginfo_t));
  } else {
    memset(&frame->info, 0, sizeof(linux_siginfo_t));
    frame->info.si_signo = sig;
  }

  // 7. Populate ucontext
  memset(&frame->uc, 0, sizeof(linux_ucontext_t));
  frame->uc.uc_stack.ss_sp = task->sigaltstack_sp;
  frame->uc.uc_stack.ss_size = task->sigaltstack_size;
  frame->uc.uc_stack.ss_flags = task->sigaltstack_flags;
  frame->uc.uc_sigmask = task->sig_blocked;

  // Save general CPU registers
  frame->uc.uc_mcontext.r8  = regs->r8;
  frame->uc.uc_mcontext.r9  = regs->r9;
  frame->uc.uc_mcontext.r10 = regs->r10;
  frame->uc.uc_mcontext.r11 = regs->r11;
  frame->uc.uc_mcontext.r12 = regs->r12;
  frame->uc.uc_mcontext.r13 = regs->r13;
  frame->uc.uc_mcontext.r14 = regs->r14;
  frame->uc.uc_mcontext.r15 = regs->r15;
  frame->uc.uc_mcontext.rdi = regs->rdi;
  frame->uc.uc_mcontext.rsi = regs->rsi;
  frame->uc.uc_mcontext.rbp = regs->rbp;
  frame->uc.uc_mcontext.rbx = regs->rbx;
  frame->uc.uc_mcontext.rdx = regs->rdx;
  frame->uc.uc_mcontext.rax = regs->rax;
  frame->uc.uc_mcontext.rcx = regs->rcx;
  frame->uc.uc_mcontext.rsp = regs->rsp;
  frame->uc.uc_mcontext.rip = regs->rip;
  frame->uc.uc_mcontext.eflags = regs->rflags;
  frame->uc.uc_mcontext.cs  = regs->cs;
  frame->uc.uc_mcontext.ss  = regs->ss;

  // Save 512-byte FPU/SSE state
  linux_helper_save_fpu(frame->uc.__fpregs);
  frame->uc.uc_mcontext.fpstate = (uint64_t)&frame->uc.__fpregs;

  // 8. Configure CPU registers to begin handler execution
  regs->rdi = (uint64_t)sig;                    // Arg 1: int signum
  regs->rsi = (uint64_t)&frame->info;           // Arg 2: siginfo_t *info
  regs->rdx = (uint64_t)&frame->uc;             // Arg 3: ucontext_t *uc
  regs->rax = 0;                                // 0 vector registers for varargs
  regs->rip = ka->sa_handler;                   // Handler entry point
  regs->rsp = sp;                               // Stack pointer points to frame

  // 9. Update blocked signal mask during handler execution
  uint64_t mask = ka->sa_mask;
  if (!(ka->sa_flags & SA_NODEFER)) {
    mask |= (1ULL << (sig - 1));
  }
  mask &= ~SIG_UNBLOCKABLE; // Never block SIGKILL or SIGSTOP
  task->sig_blocked |= mask;

  // 10. Handle SA_RESETHAND
  if (ka->sa_flags & SA_RESETHAND) {
    task->sigactions[sig - 1].sa_handler = 0; // Reset to SIG_DFL
  }

  return 0;
}

void do_signal(registers_t *regs) {
  task_t *cur = get_current_task();
  if (!cur) return;

  // Only deliver signals when returning to user space!
  if ((regs->cs & 3) != 3) return;

  // Find unblocked pending signals
  uint64_t deliverable = cur->sig_pending & ~cur->sig_blocked;
  if (!deliverable) return;

  // Pick lowest set signal (highest priority)
  int sig = 0;
  for (int i = 0; i < LINUX_NSIG; i++) {
    if (deliverable & (1ULL << i)) {
      sig = i + 1;
      break;
    }
  }
  if (!sig) return;

  // Clear pending bit
  cur->sig_pending &= ~(1ULL << (sig - 1));

  linux_sigaction_t *ka = &cur->sigactions[sig - 1];

  if (ka->sa_handler == (uint64_t)SIG_IGN) {
    return; // Ignored
  }

  if (ka->sa_handler == (uint64_t)SIG_DFL) {
    handle_default_signal(cur, sig);
    return;
  }

  // Custom user handler
  x64_setup_rt_frame(cur, regs, sig, ka, &cur->siginfo_pending[sig - 1]);
}

int signal_has_interrupting_pending(task_t *t) {
  if (!t) return 0;
  uint64_t deliverable = t->sig_pending & ~t->sig_blocked;
  if (!deliverable) return 0;
  for (int i = 0; i < LINUX_NSIG; i++) {
    if (deliverable & (1ULL << i)) {
      int sig = i + 1;
      uint64_t h = t->sigactions[i].sa_handler;
      if (h == (uint64_t)SIG_IGN) continue;
      if (h == (uint64_t)SIG_DFL && (sig == SIGCHLD || sig == SIGURG || sig == SIGWINCH)) continue;
      return 1;
    }
  }
  return 0;
}

// ── Bridge helpers for Linux compat syscall layer ──

int linux_helper_get_sigaction(int signum, void *oact_ptr) {
  if (signum < 1 || signum > LINUX_NSIG) return -22; // -EINVAL
  task_t *cur = get_current_task();
  if (!cur || !oact_ptr) return -14; // -EFAULT
  memcpy(oact_ptr, &cur->sigactions[signum - 1], sizeof(linux_sigaction_t));
  return 0;
}

int linux_helper_set_sigaction(int signum, const void *act_ptr) {
  if (signum < 1 || signum > LINUX_NSIG) return -22; // -EINVAL
  if (signum == SIGKILL || signum == SIGSTOP) return -22; // -EINVAL: unmodifiable
  task_t *cur = get_current_task();
  if (!cur || !act_ptr) return -14; // -EFAULT
  memcpy(&cur->sigactions[signum - 1], act_ptr, sizeof(linux_sigaction_t));
  return 0;
}

int linux_helper_get_sigprocmask(uint64_t *omask) {
  task_t *cur = get_current_task();
  if (!cur || !omask) return -14; // -EFAULT
  *omask = cur->sig_blocked;
  return 0;
}

int linux_helper_set_sigprocmask(int how, uint64_t mask, uint64_t *omask) {
  task_t *cur = get_current_task();
  if (!cur) return -14;
  if (omask) {
    *omask = cur->sig_blocked;
  }

  uint64_t masked_in = mask & ~SIG_UNBLOCKABLE;

  switch (how) {
  case SIG_BLOCK:
    cur->sig_blocked |= masked_in;
    break;
  case SIG_UNBLOCK:
    cur->sig_blocked &= ~mask;
    break;
  case SIG_SETMASK:
    cur->sig_blocked = masked_in;
    break;
  default:
    return -22; // -EINVAL
  }
  return 0;
}

int linux_helper_send_signal(int pid, int sig) {
  return signal_send_pid(pid, sig);
}

int linux_helper_send_tkill(int tid, int sig) {
  if (tid <= 0 || tid >= 1024) return -3; // -ESRCH
  task_t *t = global_tasks[tid];
  if (!t) return -3;
  return signal_send(t, sig, NULL);
}
