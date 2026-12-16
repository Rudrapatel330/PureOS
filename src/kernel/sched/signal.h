#ifndef KERNEL_SIGNAL_H
#define KERNEL_SIGNAL_H

#include <stdint.h>
#include <stddef.h>
#include "../isr.h"

// ── POSIX / Linux standard signal numbers ──
#define SIGHUP     1
#define SIGINT     2
#define SIGQUIT    3
#define SIGILL     4
#define SIGTRAP    5
#define SIGABRT    6
#define SIGBUS     7
#define SIGFPE     8
#define SIGKILL    9
#define SIGUSR1   10
#define SIGSEGV   11
#define SIGUSR2   12
#define SIGPIPE   13
#define SIGALRM   14
#define SIGTERM   15
#define SIGSTKFLT 16
#define SIGCHLD   17
#define SIGCONT   18
#define SIGSTOP   19
#define SIGTSTP   20
#define SIGTTIN   21
#define SIGTTOU   22
#define SIGURG    23
#define SIGXCPU   24
#define SIGXFSZ   25
#define SIGVTALRM 26
#define SIGPROF   27
#define SIGWINCH  28
#define SIGIO     29
#define SIGPWR    30
#define SIGSYS    31

#define LINUX_NSIG 64

// ── Signal handler special pointers ──
#define SIG_DFL ((void *)0)
#define SIG_IGN ((void *)1)
#define SIG_ERR ((void *)-1)

// ── sigaction flags (sa_flags) ──
#define SA_NOCLDSTOP 0x00000001
#define SA_NOCLDWAIT 0x00000002
#define SA_SIGINFO   0x00000004
#define SA_ONSTACK   0x08000000
#define SA_RESTART   0x10000000
#define SA_NODEFER   0x40000000
#define SA_RESETHAND 0x80000000
#define SA_RESTORER  0x04000000

// ── sigprocmask "how" values ──
#define SIG_BLOCK   0
#define SIG_UNBLOCK 1
#define SIG_SETMASK 2

// ── Unblockable signals bitmask (SIGKILL=9, SIGSTOP=19) ──
#define SIG_UNBLOCKABLE ((1ULL << (SIGKILL - 1)) | (1ULL << (SIGSTOP - 1)))

#pragma pack(push, 1)
typedef struct linux_sigaction {
  uint64_t sa_handler;   // Handler address or SIG_DFL / SIG_IGN
  uint64_t sa_flags;     // SA_* flags
  uint64_t sa_restorer;  // Restorer trampoline address
  uint64_t sa_mask;      // Signals blocked during handler execution
} linux_sigaction_t;

typedef struct linux_siginfo {
  int32_t  si_signo;
  int32_t  si_errno;
  int32_t  si_code;
  int32_t  _pad0;
  int32_t  si_pid;
  uint32_t si_uid;
  uint64_t si_addr;
  uint64_t _sifields[13];
} linux_siginfo_t;

typedef struct linux_stack {
  uint64_t ss_sp;
  int32_t  ss_flags;
  int32_t  _pad;
  uint64_t ss_size;
} linux_stack_t;

typedef struct linux_mcontext {
  uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
  uint64_t rdi, rsi, rbp, rbx, rdx, rax, rcx, rsp, rip, eflags;
  uint16_t cs, gs, fs, ss;
  uint64_t err, trapno, oldmask, cr2, fpstate;
  uint64_t __reserved[8];
} linux_mcontext_t;

typedef struct linux_ucontext {
  uint64_t uc_flags;
  uint64_t uc_link;
  linux_stack_t uc_stack;
  linux_mcontext_t uc_mcontext;
  uint64_t uc_sigmask;
  uint8_t  __fpregs[512];
} linux_ucontext_t;

// Standard System V AMD64 RT Signal Frame placed on user stack
typedef struct rt_sigframe {
  uint64_t         pretcode; // Return address pointing to sa_restorer stub
  linux_ucontext_t uc;       // Full user execution context
  linux_siginfo_t  info;     // Signal metadata
} rt_sigframe_t;
#pragma pack(pop)

// Forward declaration
struct task;

void signal_init_task(struct task *t);
int signal_send(struct task *target, int sig, const linux_siginfo_t *info);
int signal_send_pid(int pid, int sig);
int signal_send_group(int pgrp, int sig);
int x64_setup_rt_frame(struct task *task, registers_t *regs, int sig, const linux_sigaction_t *ka, const linux_siginfo_t *info);
void do_signal(registers_t *regs);
int signal_has_interrupting_pending(struct task *t);

#endif // KERNEL_SIGNAL_H
