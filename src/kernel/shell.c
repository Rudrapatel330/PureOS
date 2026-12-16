#include "../drivers/vga.h"
#include "../fs/fat12.h"
#include "../gui/window.h"
#include "string.h"
#include "task.h"
#include "sched.h"
#include "hal/smp.h"
#include "hal/tlb.h"
#include "hal/paging.h"
#include "memmap.h"
#include "vm.h"
#include <stddef.h>
#include <stdint.h>

extern void terminal_clear();

void shell_execute(Window *win, char *cmd) {
  if (!win)
    return;

  // Trim
  int len = strlen(cmd);
  while (len > 0 && (cmd[len - 1] == '\n' || cmd[len - 1] == ' ')) {
    cmd[--len] = 0;
  }
  if (len == 0)
    return;

  if (strcmp(cmd, "help") == 0) {
    terminal_print(win, "Available commands:\n");
    terminal_print(win, "  ls       - List files\n");
    terminal_print(win, "  cat [f]  - View file\n");
    terminal_print(win, "  del [f]  - Delete file\n");
    terminal_print(win, "  ren [a] [b] - Rename a to b\n");
    terminal_print(win, "  copy [a] [b] - Copy a to b\n");
    terminal_print(win, "  write [f] [t] - Write text to file\n");
    terminal_print(win, "  exec [f] - Run binary\n");
    terminal_print(win, "  clear    - Clear screen\n");
    terminal_print(win, "  memtest  - Test Heap\n");
    terminal_print(win, "  rect     - Draw Demo\n");
    terminal_print(win, "  reboot   - Restart\n");
    terminal_print(win, "  dbg tasks  - List tasks\n");
    terminal_print(win, "  dbg heap   - Heap stats\n");
    terminal_print(win, "  dbg mem [addr] - Memory dump\n");
    terminal_print(win, "  dbg kill [pid] - Kill task\n");
    terminal_print(win, "  dbg sched [pol] - Get/set scheduling policy (mlfq|fifo|sjf|rr|lottery|stride)\n");
    terminal_print(win, "  dbg schedtest <pol> <len[@tkt]...> - Run scheduling test\n");
    terminal_print(win, "  dbg smp    - SMP CPU status and migrations\n");
    terminal_print(win, "  dbg tlb    - TLB invalidation stats, COW, demand paging and VM info\n");
    terminal_print(win, "  dbg frames - Physical frame allocator & refcount telemetry\n");
  } else if (strcmp(cmd, "ls") == 0) {
    // We need a version of fs_list that outputs to string or prints to
    // terminal fs_list() currently calls print_str() which maps to
    // serial/debug or raw VGA. We should redirect print_str or rewrite
    // fs_list to use terminal_print. For now, let's just use the FileInfo
    // list.
    FileInfo files[16];
    int count = fs_list_files("/", files, 16);
    if (count == 0)
      terminal_print(win, "(No files)\n");
    for (int i = 0; i < count; i++) {
      terminal_print(win, files[i].name);
      if (files[i].is_dir)
        terminal_print(win, " <DIR>");
      else {
        terminal_print(win, " ");
        // char num[16]; // Unused
        // manual itoa for size
        int sz = files[i].size;
        if (sz == 0)
          terminal_print(win, "0");
        else {
          // Lazy way
          int d = 1;
          while (sz / d >= 10)
            d *= 10;
          while (d > 0) {
            char c[2] = {(sz / d) + '0', 0};
            terminal_print(win, c);
            sz %= d;
            d /= 10;
          }
        }
        terminal_print(win, "b");
      }
      terminal_print(win, "\n");
    }
  } else if (strcmp(cmd, "clear") == 0) {
    terminal_clear();
  } else if (strncmp(cmd, "cd ", 3) == 0) {
    char *path = cmd + 3;
    if (fs_cd(path)) {
      // Success
    } else {
      terminal_print(win, "Directory not found.\n");
    }
  } else if (strncmp(cmd, "mkdir ", 6) == 0) {
    char *name = cmd + 6;
    fs_mkdir(name); // Prints TODO
  } else if (strcmp(cmd, "pwd") == 0) {
    char buffer[256];
    fs_pwd(buffer);
    terminal_print(win, buffer);
    terminal_print(win, "\n");
  } else if (strncmp(cmd, "cat ", 4) == 0) {
    char *filename = cmd + 4;
    static uint8_t file_buffer[512];
    memset(file_buffer, 0, 512);
    if (fs_read(filename, file_buffer)) {
      terminal_print(win, (char *)file_buffer);
      terminal_print(win, "\n");
    } else {
      terminal_print(win, "File not found.\n");
    }
  }
  // DELETE
  else if (strncmp(cmd, "del ", 4) == 0) {
    char *filename = cmd + 4;
    if (fs_delete(filename))
      terminal_print(win, "Deleted.\n");
    else
      terminal_print(win, "File not found.\n");
  }
  // RENAME
  else if (strncmp(cmd, "ren ", 4) == 0) {
    char *args = cmd + 4;
    char *space = strchr(args, ' ');
    if (space) {
      *space = 0;
      char *oldn = args;
      char *newn = space + 1;
      if (fs_rename(oldn, newn))
        terminal_print(win, "Renamed.\n");
      else
        terminal_print(win, "Failed.\n");
    } else
      terminal_print(win, "Usage: ren old new\n");
  }
  // COPY
  else if (strncmp(cmd, "copy ", 5) == 0) {
    char *args = cmd + 5;
    char *space = strchr(args, ' ');
    if (space) {
      *space = 0;
      char *src = args;
      char *dst = space + 1;

      static uint8_t copy_buf[512];
      memset(copy_buf, 0, 512);

      // Need size... fs_read doesn't return size easily with current API.
      // But we can check file list? Or update fs_read to return size?
      // fs_read return 1/0.
      // For now, assume <512 bytes and just write what we read (string?
      // binary?). FAT12 blocks are 512.

      if (fs_read(src, copy_buf)) {
        // How much to write? strlen if text...
        // If binary, we don't know size without lookup.
        // Hack: Write 512? Or strlen.
        // Let's assume text for now.
        int sz = strlen((char *)copy_buf);
        if (fs_write(dst, copy_buf, sz))
          terminal_print(win, "Copied.\n");
        else
          terminal_print(win, "Write failed.\n");
      } else
        terminal_print(win, "Source not found.\n");
    } else
      terminal_print(win, "Usage: copy src dst\n");
  }
  // WRITE
  else if (strncmp(cmd, "write ", 6) == 0) {
    char *args = cmd + 6;
    char *space = strchr(args, ' ');
    if (space) {
      *space = 0;
      if (fs_write(args, (uint8_t *)(space + 1), strlen(space + 1)))
        terminal_print(win, "File written.\n");
      else
        terminal_print(win, "Write failed.\n");
    }
  }
  // ===================== KERNEL DEBUGGER =====================
  else if (strcmp(cmd, "dbg tasks") == 0) {
    extern task_t *get_current_task();
    task_t *cur = get_current_task();
    if (!cur) {
      terminal_print(win, "No tasks.\n");
    } else {
      terminal_print(win, "PID  PRI  POL  LEN  STATE  NAME\n");
      terminal_print(win, "---- ---- ---- ---- ------ ----\n");
      task_t *t = cur;
      char buf[64];
      do {
        // Format: PID
        k_itoa(t->id, buf);
        terminal_print(win, buf);
        terminal_print(win, "    ");
        // Priority
        k_itoa(t->priority, buf);
        terminal_print(win, buf);
        terminal_print(win, "    ");
        // Policy
        if (!t->is_batch) {
          terminal_print(win, "MLFQ ");
        } else {
          switch (g_sched_policy) {
            case SCHED_FIFO:    terminal_print(win, "FIFO "); break;
            case SCHED_SJF:     terminal_print(win, "SJF  "); break;
            case SCHED_RR:      terminal_print(win, "RR   "); break;
            case SCHED_LOTTERY: terminal_print(win, "LOT  "); break;
            case SCHED_STRIDE:  terminal_print(win, "STR  "); break;
            default:            terminal_print(win, "MLFQ "); break;
          }
        }
        // Length
        if (t->is_batch) {
          k_itoa(t->sched_length, buf);
          terminal_print(win, buf);
        } else {
          terminal_print(win, "-");
        }
        terminal_print(win, "    ");
        // State
        const char *states[] = {"RUN", "RDY", "BLK", "STP", "ZMB"};
        if (t->state >= 0 && t->state <= 4)
          terminal_print(win, states[t->state]);
        else
          terminal_print(win, "???");
        terminal_print(win, "    ");
        // Name
        terminal_print(win, t->name);
        terminal_print(win, "\n");
        t = t->next;
      } while (t && t != cur);
    }
  } else if (strcmp(cmd, "dbg heap") == 0) {
    extern uint32_t heap_get_used_bytes();
    extern uint32_t heap_get_total_bytes();
    extern void heap_stats();
    heap_stats(); // Prints to serial

    char buf[32];
    terminal_print(win, "Heap Total: ");
    k_itoa(heap_get_total_bytes() / 1024, buf);
    terminal_print(win, buf);
    terminal_print(win, " KB\n");

    terminal_print(win, "Heap Used:  ");
    k_itoa(heap_get_used_bytes() / 1024, buf);
    terminal_print(win, buf);
    terminal_print(win, " KB\n");

    terminal_print(win, "Heap Free:  ");
    k_itoa((heap_get_total_bytes() - heap_get_used_bytes()) / 1024, buf);
    terminal_print(win, buf);
    terminal_print(win, " KB\n");
  } else if (strncmp(cmd, "dbg mem ", 8) == 0) {
    // Parse hex address
    char *addr_str = cmd + 8;
    uint32_t addr = 0;
    for (int i = 0; addr_str[i]; i++) {
      char c = addr_str[i];
      addr <<= 4;
      if (c >= '0' && c <= '9')
        addr |= (c - '0');
      else if (c >= 'a' && c <= 'f')
        addr |= (c - 'a' + 10);
      else if (c >= 'A' && c <= 'F')
        addr |= (c - 'A' + 10);
    }

    // Dump 64 bytes at addr
    char buf[8];
    terminal_print(win, "Memory @ 0x");
    k_itoa_hex(addr, buf);
    terminal_print(win, buf);
    terminal_print(win, ":\n");

    uint8_t *ptr = (uint8_t *)(uintptr_t)addr;
    for (int row = 0; row < 4; row++) {
      // Address prefix
      k_itoa_hex(addr + row * 16, buf);
      terminal_print(win, buf);
      terminal_print(win, ": ");
      for (int col = 0; col < 16; col++) {
        uint8_t b = ptr[row * 16 + col];
        // Print hex byte
        char hex[4];
        hex[0] = "0123456789ABCDEF"[b >> 4];
        hex[1] = "0123456789ABCDEF"[b & 0xF];
        hex[2] = ' ';
        hex[3] = 0;
        terminal_print(win, hex);
      }
      terminal_print(win, "\n");
    }
  } else if (strcmp(cmd, "dbg trace") == 0) {
    extern int syscall_trace_enabled;
    syscall_trace_enabled = !syscall_trace_enabled;
    if (syscall_trace_enabled)
      terminal_print(win, "Syscall Tracing: ENABLED (logging to serial).\n");
    else
      terminal_print(win, "Syscall Tracing: DISABLED.\n");
  } else if (strcmp(cmd, "dbg tests") == 0) {
    terminal_print(win, "Running kernel test suite. Check serial log...\n");
    extern void run_kernel_tests();
    run_kernel_tests();
  } else if (strncmp(cmd, "dbg kill ", 9) == 0) {
    int pid = atoi(cmd + 9);
    if (pid <= 1) { // PID 1 is usually the idle task or kernel init
      terminal_print(win, "Cannot kill kernel or idle task.\n");
    } else {
      task_kill(pid);
      terminal_print(win, "Killed PID ");
      char buf[16];
      k_itoa(pid, buf);
      terminal_print(win, buf);
      terminal_print(win, "\n");
    }
  } else if (strcmp(cmd, "dbg smp") == 0) {
    terminal_print(win, "SMP Status:\n");
    char buf[32];
    terminal_print(win, "  num_cpus: ");
    k_itoa(num_cpus, buf);
    terminal_print(win, buf);
    terminal_print(win, "  active_cpus: ");
    k_itoa(active_cpus, buf);
    terminal_print(win, buf);
    terminal_print(win, "  migrations: ");
    k_itoa((int)sched_migrations, buf);
    terminal_print(win, buf);
    terminal_print(win, "\n");

    for (int i = 0; i < num_cpus && i < MAX_CPUS; i++) {
      terminal_print(win, "  CPU");
      k_itoa(i, buf);
      terminal_print(win, buf);
      terminal_print(win, ": ");
      task_t *cur = cpu_cores[i].current_task;
      if (cur) {
        terminal_print(win, cur->name);
        terminal_print(win, " (pid ");
        k_itoa(cur->id, buf);
        terminal_print(win, buf);
        terminal_print(win, ")");
      } else {
        terminal_print(win, "none");
      }

      int ready_count = 0;
      if (task_queue) {
        task_t *t = task_queue;
        do {
          if (t->state == TASK_READY && (t->last_cpu == i || (t->last_cpu < 0 && t->home_cpu == i))) {
            ready_count++;
          }
          t = t->next;
        } while (t != task_queue);
      }
      terminal_print(win, "  [Affinity READY: ");
      k_itoa(ready_count, buf);
      terminal_print(win, buf);
      terminal_print(win, "]\n");
    }
  } else if (strcmp(cmd, "dbg tlb") == 0) {
    terminal_print(win, "TLB & VM Statistics:\n");
    char buf[32];
    terminal_print(win, "  tlb_invlpg_count: ");
    k_itoa((int)tlb_invlpg_count, buf);
    terminal_print(win, buf);
    terminal_print(win, "\n  tlb_full_flush_count: ");
    k_itoa((int)tlb_full_flush_count, buf);
    terminal_print(win, buf);
    terminal_print(win, "\n  tlb_context_switch_flush_count: ");
    k_itoa((int)tlb_context_switch_flush_count, buf);
    terminal_print(win, buf);
    terminal_print(win, "\n  tlb_remote_ipi_sent: ");
    k_itoa((int)tlb_remote_ipi_sent, buf);
    terminal_print(win, buf);
    terminal_print(win, "\n  tlb_remote_ipi_received: ");
    k_itoa((int)tlb_remote_ipi_received, buf);
    terminal_print(win, buf);
    terminal_print(win, "\n  cow_fork_count: ");
    k_itoa((int)cow_fork_count, buf);
    terminal_print(win, buf);
    terminal_print(win, "\n  cow_break_count: ");
    k_itoa((int)cow_break_count, buf);
    terminal_print(win, buf);
    terminal_print(win, "\n  demand_fault_count: ");
    k_itoa((int)demand_fault_count, buf);
    terminal_print(win, buf);
    terminal_print(win, "\n  demand_page_alloc_count: ");
    k_itoa((int)demand_page_alloc_count, buf);
    terminal_print(win, buf);
    terminal_print(win, "\n  frame_live: ");
    k_itoa((int)frame_live, buf);
    terminal_print(win, buf);
    terminal_print(win, "\n");

    task_t *cur = get_current_task();
    if (cur && cur->pagedir) {
      int user_pages = vm_count_present(cur->pagedir, 0, 0xC0000000);
      int cow_pages = vm_count_cow(cur->pagedir);
      int lazy_regions = vm_count_regions(cur);
      uint64_t lazy_bytes = vm_region_total_bytes(cur);
      terminal_print(win, "  Current task user pages: ");
      k_itoa(user_pages, buf);
      terminal_print(win, buf);
      terminal_print(win, " (");
      k_itoa(user_pages * 4, buf);
      terminal_print(win, buf);
      terminal_print(win, " KB)\n");
      terminal_print(win, "  Current task COW pages:  ");
      k_itoa(cow_pages, buf);
      terminal_print(win, buf);
      terminal_print(win, "\n");
      terminal_print(win, "  Current task lazy regions: ");
      k_itoa(lazy_regions, buf);
      terminal_print(win, buf);
      terminal_print(win, " (");
      k_itoa((int)(lazy_bytes / 1024), buf);
      terminal_print(win, buf);
      terminal_print(win, " KB reserved)\n");
      int file_regions = vm_count_file_regions(cur);
      terminal_print(win, "  Current task file regions: ");
      k_itoa(file_regions, buf);
      terminal_print(win, buf);
      terminal_print(win, "\n");
      vm_print_stats(cur->pagedir);
    }
  } else if (strcmp(cmd, "dbg frames") == 0) {
    terminal_print(win, "Frame Allocator Telemetry:\n");
    char buf[32];
    terminal_print(win, "  frame_live: ");
    k_itoa((int)frame_live, buf);
    terminal_print(win, buf);
    terminal_print(win, " (");
    k_itoa((int)(frame_live * 4), buf);
    terminal_print(win, buf);
    terminal_print(win, " KB)\n");

    terminal_print(win, "  frame_alloc_count: ");
    k_itoa((int)frame_alloc_count, buf);
    terminal_print(win, buf);
    terminal_print(win, "\n  frame_free_count:  ");
    k_itoa((int)frame_free_count, buf);
    terminal_print(win, buf);
    terminal_print(win, "\n  as_teardown_count: ");
    k_itoa((int)as_teardown_count, buf);
    terminal_print(win, buf);
    terminal_print(win, "\n  region_base: 0x");
    k_itoa_hex(mem_frame_start, buf);
    terminal_print(win, buf);
    terminal_print(win, "\n  region_size: ");
    k_itoa((int)(mem_frame_size / 1024 / 1024), buf);
    terminal_print(win, buf);
    terminal_print(win, " MB (");
    k_itoa((int)(mem_frame_size >> 12), buf);
    terminal_print(win, buf);
    terminal_print(win, " frames)\n");
  } else if (strcmp(cmd, "dbg sched") == 0) {
    terminal_print(win, "Current scheduling policy: ");
    terminal_print(win, sched_policy_name(sched_get_policy()));
    terminal_print(win, "\n");
  } else if (strncmp(cmd, "dbg sched ", 10) == 0) {
    char *p = cmd + 10;
    while (*p == ' ') p++;
    if (strcmp(p, "mlfq") == 0) {
      sched_set_policy(SCHED_MLFQ);
      terminal_print(win, "Policy set to MLFQ.\n");
    } else if (strcmp(p, "fifo") == 0) {
      sched_set_policy(SCHED_FIFO);
      terminal_print(win, "Policy set to FIFO.\n");
    } else if (strcmp(p, "sjf") == 0) {
      sched_set_policy(SCHED_SJF);
      terminal_print(win, "Policy set to SJF.\n");
    } else if (strcmp(p, "rr") == 0) {
      sched_set_policy(SCHED_RR);
      terminal_print(win, "Policy set to RR.\n");
    } else if (strcmp(p, "lottery") == 0) {
      sched_set_policy(SCHED_LOTTERY);
      terminal_print(win, "Policy set to LOTTERY.\n");
    } else if (strcmp(p, "stride") == 0) {
      sched_set_policy(SCHED_STRIDE);
      terminal_print(win, "Policy set to STRIDE.\n");
    } else {
      terminal_print(win, "Usage: dbg sched [mlfq|fifo|sjf|rr|lottery|stride]\n");
    }
  } else if (strncmp(cmd, "dbg schedtest ", 14) == 0) {
    char *args = cmd + 14;
    while (*args == ' ') args++;

    char pol_name[16];
    int pidx = 0;
    while (*args && *args != ' ' && pidx < 15) {
      pol_name[pidx++] = *args++;
    }
    pol_name[pidx] = '\0';
    while (*args == ' ') args++;

    sched_policy_t target_pol = SCHED_MLFQ;
    if (strcmp(pol_name, "mlfq") == 0) target_pol = SCHED_MLFQ;
    else if (strcmp(pol_name, "fifo") == 0) target_pol = SCHED_FIFO;
    else if (strcmp(pol_name, "sjf") == 0) target_pol = SCHED_SJF;
    else if (strcmp(pol_name, "rr") == 0) target_pol = SCHED_RR;
    else if (strcmp(pol_name, "lottery") == 0) target_pol = SCHED_LOTTERY;
    else if (strcmp(pol_name, "stride") == 0) target_pol = SCHED_STRIDE;
    else {
      terminal_print(win, "Usage: dbg schedtest <mlfq|fifo|sjf|rr|lottery|stride> <len1[@t1]> [len2[@t2]...]\n");
      return;
    }

    int lengths[8];
    int tickets[8];
    int num_jobs = 0;
    while (*args && num_jobs < 8) {
      while (*args == ' ') args++;
      if (!*args) break;
      int len = atoi(args);
      if (len <= 0) len = 1;
      int tkt = 1;
      char *at = args;
      while (*at && *at != ' ') {
        if (*at == '@') {
          tkt = atoi(at + 1);
          if (tkt <= 0) tkt = 1;
          break;
        }
        at++;
      }
      lengths[num_jobs] = len;
      tickets[num_jobs] = tkt;
      num_jobs++;
      while (*args && *args != ' ') args++;
    }

    if (num_jobs == 0) {
      terminal_print(win, "Usage: dbg schedtest <policy> <len1[@t1]> [len2[@t2]...len8]\n");
      return;
    }

    sched_policy_t old_pol = sched_get_policy();
    sched_set_policy(target_pol);
    sched_stats_reset();

    char buf[64];
    terminal_print(win, "Running Sched Test: Policy=");
    terminal_print(win, sched_policy_name(target_pol));
    terminal_print(win, ", Jobs=");
    k_itoa(num_jobs, buf);
    terminal_print(win, buf);
    terminal_print(win, "...\n");

    extern void print_serial(const char *str);
    print_serial("\n--- dbg schedtest: Policy=");
    print_serial(sched_policy_name(target_pol));
    print_serial(", Jobs=");
    print_serial(buf);
    print_serial(" ---\n");

    int pids[8];
    for (int i = 0; i < num_jobs; i++) {
      char len_str[16];
      k_itoa(lengths[i], len_str);
      char *job_argv[3] = {"/job.exe", len_str, 0};
      pids[i] = spawn_user_program_batch_share("/job.exe", job_argv, 0, lengths[i], tickets[i]);
      if (pids[i] <= 0) {
        terminal_print(win, "Failed to spawn /job.exe\n");
      }
    }

    // Wait for all jobs to complete
    for (int i = 0; i < num_jobs; i++) {
      if (pids[i] > 0) {
        int st = 0;
        task_waitpid(pids[i], &st, 0);
      }
    }

    // Calculate total quanta grants for WIN% calculation
    uint32_t total_quanta = 0;
    for (int i = 0; i < num_jobs; i++) {
      sched_stat_t *st = sched_stat_get(pids[i]);
      if (st) {
        total_quanta += st->sched_quanta;
      }
    }

    // Print summary table
    terminal_print(win, "\nPID   LEN   TKT ARR(ms)  START(ms) FIN(ms)  TURN(ms) RESP(ms) WIN%\n");
    terminal_print(win, "----- ----- --- -------- --------- -------- -------- -------- ----\n");

    print_serial("\nPID   LEN   TKT ARR(ms)  START(ms) FIN(ms)  TURN(ms) RESP(ms) WIN%\n");
    print_serial("----- ----- --- -------- --------- -------- -------- -------- ----\n");

    uint64_t total_turn = 0;
    uint64_t total_resp = 0;
    int done_cnt = 0;

    for (int i = 0; i < num_jobs; i++) {
      sched_stat_t *st = sched_stat_get(pids[i]);
      if (st && st->sched_finish_ms > 0) {
        uint64_t turn = st->sched_finish_ms - st->sched_arrival_ms;
        uint64_t resp = (st->sched_start_ms >= st->sched_arrival_ms) ?
                        (st->sched_start_ms - st->sched_arrival_ms) : 0;
        total_turn += turn;
        total_resp += resp;
        done_cnt++;

        char t_buf[32];
        // PID
        k_itoa(st->pid, t_buf);
        terminal_print(win, t_buf); terminal_print(win, "     ");
        print_serial(t_buf); print_serial("     ");
        // LEN
        k_itoa(st->sched_length, t_buf);
        terminal_print(win, t_buf); terminal_print(win, "     ");
        print_serial(t_buf); print_serial("     ");
        // TKT
        k_itoa(tickets[i], t_buf);
        terminal_print(win, t_buf); terminal_print(win, "   ");
        print_serial(t_buf); print_serial("   ");
        // ARR
        k_itoa((uint32_t)st->sched_arrival_ms, t_buf);
        terminal_print(win, t_buf); terminal_print(win, "    ");
        print_serial(t_buf); print_serial("    ");
        // START
        k_itoa((uint32_t)st->sched_start_ms, t_buf);
        terminal_print(win, t_buf); terminal_print(win, "    ");
        print_serial(t_buf); print_serial("    ");
        // FIN
        k_itoa((uint32_t)st->sched_finish_ms, t_buf);
        terminal_print(win, t_buf); terminal_print(win, "    ");
        print_serial(t_buf); print_serial("    ");
        // TURN
        k_itoa((uint32_t)turn, t_buf);
        terminal_print(win, t_buf); terminal_print(win, "     ");
        print_serial(t_buf); print_serial("     ");
        // RESP
        k_itoa((uint32_t)resp, t_buf);
        terminal_print(win, t_buf); terminal_print(win, "     ");
        print_serial(t_buf); print_serial("     ");
        // WIN%
        uint32_t win_pct = total_quanta > 0 ? (st->sched_quanta * 100) / total_quanta : 0;
        k_itoa((uint32_t)win_pct, t_buf);
        terminal_print(win, t_buf); terminal_print(win, "%\n");
        print_serial(t_buf); print_serial("%\n");
      }
    }

    if (done_cnt > 0) {
      uint64_t avg_turn = total_turn / done_cnt;
      uint64_t avg_resp = total_resp / done_cnt;
      terminal_print(win, "Average Turnaround: ");
      k_itoa((uint32_t)avg_turn, buf);
      terminal_print(win, buf);
      terminal_print(win, " ms\n");

      terminal_print(win, "Average Response:   ");
      k_itoa((uint32_t)avg_resp, buf);
      terminal_print(win, buf);
      terminal_print(win, " ms\n");

      print_serial("Average Turnaround: ");
      print_serial(buf);
      print_serial(" ms\n");
    }

    // Restore policy
    sched_set_policy(old_pol);
    terminal_print(win, "Policy reset.\n");
    print_serial("Policy reset.\n");
  }
  // REBOOT
  else if (strcmp(cmd, "reboot") == 0) {
    struct {
      uint16_t limit;
      uint32_t base;
    } __attribute__((packed)) idtr = {0, 0};
    __asm__ volatile("lidt %0" : : "m"(idtr));
    __asm__ volatile("int3");
  } else if (strcmp(cmd, "calc") == 0) {
    launch_calculator();
  } else if (strcmp(cmd, "rect") == 0) {
    terminal_print(win, "Drawing Demo Rects...\n");
    vga_draw_rect(100, 50, 50, 50, 4);
    vga_draw_rect(160, 50, 50, 50, 2);
  } else {
    terminal_print(win, "Unknown command: ");
    terminal_print(win, cmd);
    terminal_print(win, "\n");
  }
}
