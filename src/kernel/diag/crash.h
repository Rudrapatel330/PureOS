#ifndef CRASH_H
#define CRASH_H

#include "../isr.h"
#include <stdint.h>

/*
 * crash.h - App crash isolation.
 *
 * The GUI apps run as ring-0 kernel tasks that share the kernel address
 * space, so a fault inside an app (draw/input callbacks run inside the
 * desktop task, worker threads run as their own tasks) used to kill the
 * whole OS.  This module intercepts such faults and, when possible, kills
 * only the offending app instead of panicking.
 *
 * Two crash classes are handled:
 *  1. A fault inside a guarded app callback running in the desktop task
 *     (draw/on_mouse/on_key/on_scroll/on_close/on_copy/... or an app init
 *     routine).  Handled by longjmp'ing back past the callback, killing the
 *     owner task and closing the crashed window.
 *  2. A fault in a non-system app task (Editor thread, BrowserFetch, ...).
 *     Handled by terminating that task and context-switching away.
 */

// Enter a guarded region around an app callback / app init routine.
// Returns 0 on normal entry; returns 1 if a fault was caught and recovered
// (the callback was aborted, its owner task killed and window closed).
// Every crash_guard_begin() must be paired with a crash_guard_end().
// 'win' may be NULL (e.g. when guarding an app init that has no window yet).
int crash_guard_begin(void *win, int owner_pid, const char *label);
void crash_guard_end(void);

// Called from the exception / page-fault handlers for ring-0 faults.
// - Never returns when the fault happened inside a guarded app callback
//   (it longjmps back into the desktop task).
// - Returns the new task RSP (context switch) when the fault happened in a
//   killable app task.
// - Never returns for genuine kernel faults (panics / halts).
uint64_t crash_handle_fault(registers_t *regs);

// 1 if 't' is a core system task that must never be killed on a fault
// (kernel / desktop / idle).  0 otherwise (safe to kill on a fault).
int crash_task_is_system(void *t);

#endif
