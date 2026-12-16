// crash.c - App crash isolation for kernel-mode GUI apps.
//
// See crash.h for the design.  In short: guarded app callbacks record a
// setjmp() recovery point; when an exception fires inside such a callback we
// kill the owner task, tear down the crashed window and longjmp() back into
// the desktop loop.  Faults in standalone app worker tasks terminate just
// that task and context-switch away.  Genuine kernel faults still panic.

#include "crash.h"
#include "../mm/heap.h"
#include "../string.h"
#include "../sched/task.h"
#include "../wm/window.h"
#include <setjmp.h>

extern void print_serial(const char *str);

// ---- Recovery context stack ----
#define CRASH_CTX_MAX 16

typedef struct {
  window_t *win;     // Window whose callback was running (may be NULL)
  int owner_pid;     // Task to kill when this callback crashes (0 = none)
  const char *label; // Description for serial logging
  jmp_buf env;       // setjmp recovery point
} crash_ctx_t;

static crash_ctx_t g_ctx[CRASH_CTX_MAX];
static int g_ctx_depth = 0;
static int g_recovering = 0; // Re-entrancy guard for the fault handler

static void crash_panic_kernel(registers_t *regs) {
  print_serial("Kernel fault in a core system task - halting.\n");

  extern uint32_t *framebuffer;
  extern int screen_width;
  extern int screen_height;
  extern int screen_pitch;
  if (framebuffer && screen_width > 0) {
    uint32_t pw = (screen_pitch > 0) ? (screen_pitch / 4) : screen_width;
    for (int y = 380; y < 410 && y < screen_height; y++) {
      for (int x = 0; x < screen_width; x++) {
        framebuffer[y * pw + x] = 0xFF0000; // Bright Red: KERNEL PANIC
      }
    }
    // Draw white tick marks indicating interrupt number
    if (regs) {
      int ticks = (int)regs->int_no;
      if (ticks > 32) ticks = 32;
      for (int t = 0; t <= ticks; t++) {
        uint32_t bx = 20 + t * 20;
        for (uint32_t y = 385; y < 405 && y < screen_height; y++) {
          for (uint32_t x = bx; x < bx + 10 && x < screen_width; x++) {
            framebuffer[y * pw + x] = 0xFFFFFF; // White ticks for int_no
          }
        }
      }
    }
  }

  while (1) {
    __asm__ volatile("hlt");
  }
}

// Does the CPU exception allow a best-effort app kill / longjmp recovery?
// Double fault (8) and machine check (18) are always fatal.
static int crash_recoverable_exception(int int_no) {
  switch (int_no) {
  case 0:  // Divide by zero
  case 3:  // Breakpoint
  case 4:  // Overflow
  case 6:  // Invalid opcode
  case 7:  // Device not available
  case 11: // Segment not present
  case 12: // Stack-segment fault
  case 13: // General protection fault
  case 14: // Page fault
  case 16: // x87 FPU error
  case 17: // Alignment check
  case 19: // SIMD FP exception
    return 1;
  default:
    return 0;
  }
}

int crash_task_is_system(void *t) {
  task_t *task = (task_t *)t;
  if (!task)
    return 1;
  if (strcmp(task->name, "kernel") == 0)
    return 1;
  if (strcmp(task->name, "desktop") == 0)
    return 1;
  if (strcmp(task->name, "idle") == 0)
    return 1;
  if (strcmp(task->name, "idle_boot") == 0)
    return 1;
  if (strcmp(task->name, "tcpip_thread") == 0)
    return 1;
  return 0;
}

int crash_guard_begin(void *win, int owner_pid, const char *label) {
  if (g_ctx_depth >= CRASH_CTX_MAX)
    return 0;

  crash_ctx_t *ctx = &g_ctx[g_ctx_depth];
  ctx->win = (window_t *)win;
  ctx->owner_pid = owner_pid;
  ctx->label = label ? label : "app";
  g_ctx_depth++;

  int rc = setjmp(ctx->env);
  if (rc == 0)
    return 0;

  // We only reach this point via longjmp() after a caught app crash.
  g_recovering = 0;
  __asm__ volatile("sti");
  return 1;
}

void crash_guard_end(void) {
  if (g_ctx_depth > 0)
    g_ctx_depth--;
}

// Tear down a crashed window without invoking any app callbacks.
static void crash_teardown_window(window_t *win) {
  extern int screen_width, screen_height;
  if (!win || win->id == 0)
    return;

  compositor_invalidate_rect(win->x, win->y, win->width, win->height);

  // Remove from the Z-order
  for (int k = 0; k < window_count; k++) {
    int idx = window_z_order[k];
    if (idx < 0 || idx >= MAX_WINDOWS || &windows[idx] != win)
      continue;
    for (int m = k; m < window_count - 1; m++)
      window_z_order[m] = window_z_order[m + 1];
    window_z_order[window_count - 1] = -1;
    window_count--;
    break;
  }

  // Pick another active window if this one was active
  if (active_window == win) {
    active_window = NULL;
    for (int k = window_count - 1; k >= 0; k--) {
      int idx = window_z_order[k];
      if (idx < 0 || idx >= MAX_WINDOWS)
        continue;
      window_t *cand = &windows[idx];
      if (cand->id != 0 && cand->fading_mode != 2 && !cand->is_minimized) {
        active_window = cand;
        break;
      }
    }
  }

  // Free the surface, but deliberately leak user_data: it may be
  // half-initialized by the crashed app and kfree()ing it could corrupt
  // the heap again.
  if (win->surface) {
    kfree(win->surface);
    win->surface = 0;
  }
  win->surface_w = 0;
  win->surface_h = 0;
  win->id = 0;
  win->fading_mode = 0;
  win->is_animating = 0;
  win->anim_mode = 0;
  win->draw = 0;
  win->on_mouse = 0;
  win->on_key = 0;
  win->on_scroll = 0;
  win->on_copy = 0;
  win->on_cut = 0;
  win->on_paste = 0;
  win->on_drop = 0;
  win->on_close = 0;
  win->exists = 0;
}

// Case 1: fault inside a guarded app callback running in the desktop task.
static void crash_recover_callback(registers_t *regs) {
  (void)regs;
  crash_ctx_t *ctx = &g_ctx[g_ctx_depth - 1];

  print_serial("\n[CRASH] App fault caught in '");
  print_serial(ctx->label);
  print_serial("' - killing app\n");

  if (ctx->owner_pid > 1) {
    task_t *owner = get_task_by_pid(ctx->owner_pid);
    if (owner && !crash_task_is_system(owner)) {
      print_serial("[CRASH] Killing owner task '");
      print_serial(owner->name);
      print_serial("'\n");
      // Release shared devices the app may hold before the reaper runs, so
      // another app (or the desktop) can use them immediately.
      extern void lwip_close_all_for_pid(int pid);
      extern void ac97_release_capture(int pid);
      lwip_close_all_for_pid(ctx->owner_pid);
      ac97_release_capture(ctx->owner_pid);
      // Also kill any child tasks spawned by this owner task
      for (int i = 0; i < 256; i++) {
        task_t *ch = get_task_by_pid(i);
        if (ch && ch != owner && ch->parent == owner && !crash_task_is_system(ch)) {
          lwip_close_all_for_pid(ch->id);
          ac97_release_capture(ch->id);
          task_kill(ch->id);
        }
      }
      task_kill(owner->id);
    }
  }

  if (ctx->win)
    crash_teardown_window(ctx->win);

  // Jump back into the desktop task just past the guarded callback.
  __asm__ volatile("sti");
  g_recovering = 0;
  longjmp(ctx->env, 1);
}

uint64_t crash_handle_fault(registers_t *regs) {
  // A fault while we are already recovering is unrecoverable - do not recurse.
  if (g_recovering)
    crash_panic_kernel(regs);

  if (!crash_recoverable_exception(regs->int_no))
    crash_panic_kernel(regs);

  g_recovering = 1;

  // Case 1: app callback crash (fault inside the desktop task).
  // Only attribute the fault to the guarded callback if the faulting stack
  // belongs to the desktop task. Otherwise, a fault in a child/worker task
  // would erroneously tear down the GUI window.
  task_t *desktop = get_task_by_name("desktop");
  if (g_ctx_depth > 0 && desktop && task_stack_contains(desktop, regs->rsp))
    crash_recover_callback(regs); // never returns (longjmp)

  // Case 2: fault in a standalone app task.
  task_t *cur = get_current_task();
  int is_user_mode = ((regs->cs & 3) == 3);
  // get_current_task() can be stale or mis-attributed during an SMP exception
  // (e.g. a core-id/LAPIC misread), so cross-check it against the faulting
  // stack when in kernel mode. In user mode, regs->rsp is a user address.
  if (cur && !crash_task_is_system(cur) && !is_user_mode && !task_stack_contains(cur, regs->rsp))
    cur = 0;
  if (!cur && !is_user_mode)
    cur = task_from_stack_addr(regs->rsp);

  if (cur && !crash_task_is_system(cur)) {
    print_serial("\n[CRASH] App task '");
    print_serial(cur->name);
    print_serial("' faulted - terminating\n");
    extern void lwip_close_all_for_pid(int pid);
    extern void ac97_release_capture(int pid);
    lwip_close_all_for_pid(cur->id);
    ac97_release_capture(cur->id);
    g_recovering = 0;
    task_kill(cur->id); // self-kill: exit() -> int $49 -> task_switch away
    // Safety net (task_kill on self should not return).
    return task_switch((uint64_t)regs);
  }

  // Case 3: genuine kernel/desktop fault (or the faulting task could not be
  // identified as a non-system task).
  g_recovering = 0;
  crash_panic_kernel(regs);
  return 0; // not reached
}
