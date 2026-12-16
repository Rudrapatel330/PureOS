#include "shell.h"
#include "../apps/mail/mail.h"
#include "../apps/mail/mail_app.h"
#include "../apps/terminal.h"
#include "../drivers/ata.h"
#include "../drivers/keyboard.h"
#include "../drivers/ports.h"
#include "../drivers/vga.h"
#include "../fs/fs.h"
#include "../fs/vfs.h"
#include "../fs/page_cache.h"
#include "../kernel/heap.h"
#include "../kernel/string.h"
#include "../kernel/task.h"
#include "../kernel/sched.h"
#include "../kernel/hal/smp.h"
#include "../kernel/hal/tlb.h"
#include "../kernel/hal/paging.h"
#include "../kernel/memmap.h"
#include "../kernel/vm.h"
#include "../net/net.h"
#include "../drivers/speaker.h"
#include "../drivers/usb/mtp.h"

#include "../kernel/mail_core.h"
#include "../kernel/string.h"
#include "../kernel/syscall.h"
#include "../kernel/window.h"

#define PROMPT "PureOS> "

// Global Shell Context
static void *current_shell_window = 0;
static int text_color = 0x00FF00;
static char shell_cwd[128] = "/";

void shell_print_wrapper(int x, int y, const char *str, uint32_t color) {
  if (current_shell_window) {
    uint64_t rflags;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags));
    terminal_print((window_t *)current_shell_window, str);
    __asm__ volatile("push %0; popfq" ::"r"(rflags));
  } else {
    vga_puts(x, y, str, color);
  }
}

// Redirect vga_puts to wrapper
#undef vga_puts
#define vga_puts(x, y, str, color) shell_print_wrapper(x, y, str, color)

void shell_print_output(const char *text) {
  if (current_shell_window) {
    uint64_t rflags;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags));
    terminal_print((window_t *)current_shell_window, text);
    __asm__ volatile("push %0; popfq" ::"r"(rflags));
  }
}

void cmd_info() {
  vga_puts(0, -1, "==========================\n", text_color);
  vga_puts(0, -1, "       PureOS Info        \n", text_color);
  vga_puts(0, -1, "==========================\n", text_color);
  vga_puts(0, -1, "Kernel: v0.5 (32-bit)\n", text_color);
  vga_puts(0, -1, "Shell:  v0.2 Enhanced\n", text_color);
  vga_puts(0, -1, "Video:  VBE Graphics (16bpp)\n", text_color);
  vga_puts(0, -1, "Syscalls: Hardware Recovery Fix\n", text_color);
}

void cmd_help() {
  vga_puts(0, -1, "=== File Operations ===\n", text_color);
  vga_puts(0, -1, "  ls [path]     - List directory\n", text_color);
  vga_puts(0, -1, "  cd [path]     - Change directory\n", text_color);
  vga_puts(0, -1, "  pwd           - Print working dir\n", text_color);
  vga_puts(0, -1, "  cat [file]    - Read file content\n", text_color);
  vga_puts(0, -1, "  head [file]   - Show first 10 lines\n", text_color);
  vga_puts(0, -1, "  tail [file]   - Show last 10 lines\n", text_color);
  vga_puts(0, -1, "  touch [file]  - Create empty file\n", text_color);
  vga_puts(0, -1, "  mkdir [dir]   - Create directory\n", text_color);
  vga_puts(0, -1, "  rm [file]     - Delete file/dir\n", text_color);
  vga_puts(0, -1, "  cp [s] [d]    - Copy file\n", text_color);
  vga_puts(0, -1, "  mv [s] [d]    - Move/rename file\n", text_color);
  vga_puts(0, -1, "  ln -s [t] [l] - Create symlink\n", text_color);
  vga_puts(0, -1, "  stat [file]   - File metadata\n", text_color);
  vga_puts(0, -1, "  wc [file]     - Word/line/byte count\n", text_color);
  vga_puts(0, -1, "  find [name]   - Search files recursively\n", text_color);
  vga_puts(0, -1, "=== Permissions ===\n", text_color);
  vga_puts(0, -1, "  chmod [mode] [file]\n", text_color);
  vga_puts(0, -1, "  chown [uid:gid] [file]\n", text_color);
  vga_puts(0, -1, "=== System ===\n", text_color);
  vga_puts(0, -1, "  mount         - Show mount points\n", text_color);
  vga_puts(0, -1, "  df            - Show disk free space\n", text_color);
  vga_puts(0, -1, "  echo [text]   - Print text\n", text_color);
  vga_puts(0, -1, "  echo t > file - Write to file\n", text_color);
  vga_puts(0, -1, "  clear         - Clear terminal\n", text_color);
  vga_puts(0, -1, "  info          - System information\n", text_color);
  vga_puts(0, -1, "  ipconfig      - Show network config\n", text_color);
  vga_puts(0, -1, "  reboot        - Restart PC\n", text_color);
  vga_puts(0, -1, "  exec [file]   - Run ELF program\n", text_color);
  vga_puts(0, -1, "  taskmgr       - Open Task Manager\n", text_color);
  vga_puts(0, -1, "  mail          - Open PureOS Mail\n", text_color);
  vga_puts(0, -1, "  nice [pid][p] - Set priority\n", text_color);
  vga_puts(0, -1, "  dbg tlb       - TLB, COW, demand paging & VM Statistics\n", text_color);
  vga_puts(0, -1, "  dbg frames    - Physical frame allocator & refcount telemetry\n", text_color);
  vga_puts(0, -1, "  dbg pagecache - Unified Inode Page Cache telemetry\n", text_color);
  vga_puts(0, -1, "  dbg signal    - Real Signal Delivery & Sigreturn Telemetry\n", text_color);
  vga_puts(0, -1, "  dmesg [wifi|N|all|save|clear] - Kernel ring buffer log\n", text_color);
  vga_puts(0, -1, "=== Phone (USB MTP) ===\n", text_color);
  vga_puts(0, -1, "  phone status  - Check phone connection\n", text_color);
  vga_puts(0, -1, "  phone ls [id] - List phone files\n", text_color);
  vga_puts(0, -1, "  phone pull <id> [file] - Download from phone\n", text_color);
  vga_puts(0, -1, "  phone push <file> [id] - Upload to phone\n", text_color);
  vga_puts(0, -1, "Keys: Up/Down=History Tab=Complete\n", text_color);
}

// Native User Program (Assembler written in C)
void __attribute__((naked)) user_program_test(void) {
  __asm__ volatile("mov $1, %%eax\n"   // SYS_WRITE
                   "mov $msg, %%ebx\n" // String pointer
                   "int $0x80\n"

                   "mov $0, %%eax\n" // SYS_EXIT
                   "int $0x80\n"

                   "msg: .asciz \"[USER] Hello from Native Ring 3!\\n\"\n"
                   :
                   :
                   : "eax", "ebx");
}

void cmd_writetest(void) {
  const char *data = "Hello, disk!";
  vga_puts(0, -1, "Testing write to /test.txt...\n", 0x00FFFF);
  if (fs_write("/test.txt", (uint8_t *)data, strlen(data))) {
    vga_puts(0, -1, "test.txt written successfully\n", 0x00FF00);
  } else {
    vga_puts(0, -1, "test.txt write FAILED\n", 0xFF0000);
  }
}

// Format an IP (little-endian per octet, see make_ip) as dotted quad
static void ip_to_str(uint32_t ip, char *out) {
  k_itoa(ip & 0xFF, out);
  strcat(out, ".");
  char buf[16];
  k_itoa((ip >> 8) & 0xFF, buf);
  strcat(out, buf);
  strcat(out, ".");
  k_itoa((ip >> 16) & 0xFF, buf);
  strcat(out, buf);
  strcat(out, ".");
  k_itoa((ip >> 24) & 0xFF, buf);
  strcat(out, buf);
}

void cmd_ipconfig() {
  vga_puts(0, -1, "==========================\n", 0x00FFFF);
  vga_puts(0, -1, "        ipconfig          \n", 0x00FFFF);
  vga_puts(0, -1, "==========================\n", 0x00FFFF);

  vga_puts(0, -1, "Ethernet adapter vnic0:\n", 0xFFFFFF);
  vga_puts(0, -1, "  MAC Address:        ", 0xFFFFFF);
  for (int i = 0; i < 6; i++) {
    char buf[8];
    char hex[] = "0123456789ABCDEF";
    buf[0] = hex[(net_cfg.mac[i] >> 4) & 0xF];
    buf[1] = hex[net_cfg.mac[i] & 0xF];
    buf[2] = 0;
    vga_puts(0, -1, buf, 0x00FF00);
    if (i < 5)
      vga_puts(0, -1, "-", 0x00FF00);
  }
  vga_puts(0, -1, "\n", 0xFFFFFF);

  char buf[64];
  vga_puts(0, -1, "  IPv4 Address:       ", 0xFFFFFF);
  ip_to_str(net_cfg.ip, buf);
  vga_puts(0, -1, buf, 0x00FF00);
  vga_puts(0, -1, "\n", 0xFFFFFF);

  vga_puts(0, -1, "  Subnet Mask:        ", 0xFFFFFF);
  ip_to_str(net_cfg.mask, buf);
  vga_puts(0, -1, buf, 0x00FF00);
  vga_puts(0, -1, "\n", 0xFFFFFF);

  vga_puts(0, -1, "  Default Gateway:    ", 0xFFFFFF);
  ip_to_str(net_cfg.gateway, buf);
  vga_puts(0, -1, buf, 0x00FF00);
  vga_puts(0, -1, "\n", 0xFFFFFF);

  vga_puts(0, -1, "  DNS Servers:        ", 0xFFFFFF);
  ip_to_str(net_cfg.dns, buf);
  vga_puts(0, -1, buf, 0x00FF00);
  vga_puts(0, -1, "\n", 0xFFFFFF);
}

// Helper: build full path from CWD + relative/absolute input
static void resolve_path(const char *input, char *out) {
  if (input[0] == '/') {
    strcpy(out, input);
  } else {
    strcpy(out, shell_cwd);
    if (out[strlen(out) - 1] != '/')
      strcat(out, "/");
    strcat(out, input);
  }
}

void shell_execute(void *win, char *input) {
  current_shell_window = win;
  if (strlen(input) == 0)
    return;

  // Make a copy of input because strtok is destructive
  char cmd_line[256];
  strncpy(cmd_line, input, 255);
  cmd_line[255] = 0;

  char *cmd = strtok(cmd_line, " ");
  if (!cmd)
    return;

  if (strcmp(cmd, "help") == 0) {
    cmd_help();
  } else if (strcmp(cmd, "info") == 0) {
    cmd_info();
  } else if (strcmp(cmd, "ipconfig") == 0) {
    cmd_ipconfig();
  } else if (strcmp(cmd, "dmesg") == 0) {
    char *arg = strtok(NULL, " ");
    if (arg && strcmp(arg, "clear") == 0) {
      klog_clear();
      vga_puts(0, -1, "Kernel log cleared.\n", text_color);
      return;
    }
    if (arg && strcmp(arg, "save") == 0) {
      char *path_arg = strtok(NULL, " ");
      char full[128];
      if (path_arg && path_arg[0]) {
        resolve_path(path_arg, full);
      } else {
        extern int fat_mkdir(const char *path);
        fat_mkdir("/Desktop");
        strcpy(full, "/Desktop/KLOG.TXT");
      }
      uint32_t cap = 131072U;
      char *snap = (char *)kmalloc(cap);
      if (!snap) {
        vga_puts(0, -1, "dmesg: OOM\n", 0xFF0000);
        return;
      }
      uint32_t n = klog_copy(snap, cap);
      int ok = fs_write(full, (uint8_t *)snap, n);
      kfree(snap);
      if (ok >= 0) {
        char msg[160];
        snprintf(msg, sizeof(msg), "Saved %u bytes to %s\n", n, full);
        vga_puts(0, -1, msg, text_color);
      } else {
        vga_puts(0, -1, "dmesg: failed to write file\n", 0xFF0000);
      }
      return;
    }

    int max_lines = 60;
    const char *filter = 0;
    if (arg && arg[0]) {
      if (strcmp(arg, "all") == 0) {
        max_lines = 190;
      } else if (arg[0] >= '0' && arg[0] <= '9') {
        max_lines = atoi(arg);
        if (max_lines <= 0)
          max_lines = 60;
      } else {
        filter = arg;
        max_lines = 120;
      }
    }
    uint32_t cap = 32768U;
    char *out = (char *)kmalloc(cap);
    if (!out) {
      vga_puts(0, -1, "dmesg: OOM\n", 0xFF0000);
      return;
    }
    uint32_t n = klog_copy_tail(out, cap, max_lines, filter);
    if (n == 0U) {
      vga_puts(0, -1, "(no matching kernel log lines)\n", text_color);
    } else {
      /* Print in chunks to keep terminal_print fast and complete */
      uint32_t pos = 0;
      while (pos < n) {
        uint32_t chunk = n - pos;
        if (chunk > 1024U)
          chunk = 1024U;
        char saved = out[pos + chunk];
        out[pos + chunk] = '\0';
        vga_puts(0, -1, out + pos, text_color);
        out[pos + chunk] = saved;
        pos += chunk;
      }
    }
    kfree(out);
  } else if (strcmp(cmd, "find") == 0) {
    char *pat = strtok(NULL, " ");
    char start_dir[128];
    strcpy(start_dir, shell_cwd[0] ? shell_cwd : "/");
    if (pat && pat[0] == '/') {
      strcpy(start_dir, pat);
      pat = strtok(NULL, " ");
    }
    /* Recursive BFS/DFS using kmalloc queue so stack stays tiny */
    typedef struct { char path[128]; int depth; } find_node_t;
    find_node_t *q = (find_node_t *)kmalloc(sizeof(find_node_t) * 64);
    FileInfo *entries = (FileInfo *)kmalloc(sizeof(FileInfo) * 48);
    if (!q || !entries) {
      if (q) kfree(q);
      if (entries) kfree(entries);
      vga_puts(0, -1, "find: OOM\n", 0xFF0000);
      return;
    }
    int qh = 0, qt = 0, matches = 0;
    strcpy(q[qt].path, start_dir);
    q[qt].depth = 0;
    qt++;
    while (qh < qt && matches < 100) {
      char cur[128];
      int depth = q[qh].depth;
      strcpy(cur, q[qh].path);
      qh++;
      int cnt = fs_list_files(cur, entries, 48);
      for (int i = 0; i < cnt; i++) {
        if (strcmp(entries[i].name, ".") == 0 || strcmp(entries[i].name, "..") == 0)
          continue;
        char full[128];
        if (strcmp(cur, "/") == 0)
          snprintf(full, sizeof(full), "/%s", entries[i].name);
        else
          snprintf(full, sizeof(full), "%s/%s", cur, entries[i].name);
        if (!pat || !pat[0] || strcasestr(entries[i].name, pat) != 0 || strcasestr(full, pat) != 0) {
          vga_puts(0, -1, full, entries[i].is_dir ? 0x00FFFF : text_color);
          vga_puts(0, -1, entries[i].is_dir ? "/\n" : "\n", text_color);
          matches++;
        }
        if (entries[i].is_dir && depth < 4 && qt < 64 &&
            strcmp(full, "/proc") != 0 && strcmp(full, "/dev") != 0) {
          strcpy(q[qt].path, full);
          q[qt].depth = depth + 1;
          qt++;
        }
      }
    }
    if (matches == 0)
      vga_puts(0, -1, "(no files matched)\n", 0xAAAAAA);
    kfree(entries);
    kfree(q);
  } else if (strcmp(cmd, "clear") == 0) {
    if (win) {
      extern void terminal_clear();
      terminal_clear();
    } else {
      vga_clear_screen(text_color >> 4);
    }
  } else if (strcmp(cmd, "pwd") == 0) {
    vga_puts(0, -1, shell_cwd, text_color);
    vga_puts(0, -1, "\n", text_color);
  } else if (strcmp(cmd, "reboot") == 0) {
    uint8_t good = 0x02;
    while (good & 0x02)
      good = inb(0x64);
    outb(0x64, 0xFE);
  } else if (strcmp(cmd, "shutdown") == 0 || strcmp(cmd, "poweroff") == 0) {
    vga_puts(0, -1, "Shutting down...\n", text_color);
    extern void acpi_shutdown(void);
    acpi_shutdown();
  } else if (strcmp(cmd, "rm") == 0) {
    char *path_arg = strtok(NULL, " ");
    if (!path_arg) {
      vga_puts(0, -1, "Usage: rm [file/dir]\n", 0xFF0000);
      return;
    }
    char full[128];
    resolve_path(path_arg, full);
    if (fs_delete(full)) {
      vga_puts(0, -1, "Deleted: ", 0x00FF00);
      vga_puts(0, -1, full, 0x00FF00);
      vga_puts(0, -1, "\n", 0x00FF00);
    } else {
      vga_puts(0, -1, "Error: Could not delete.\n", 0xFF0000);
    }
  } else if (strcmp(cmd, "touch") == 0) {
    char *path_arg = strtok(NULL, " ");
    if (!path_arg) {
      vga_puts(0, -1, "Usage: touch [file]\n", 0xFF0000);
      return;
    }
    char full[128];
    resolve_path(path_arg, full);
    uint8_t empty = 0;
    if (fs_write(full, &empty, 0)) {
      vga_puts(0, -1, "Created: ", 0x00FF00);
      vga_puts(0, -1, full, 0x00FF00);
      vga_puts(0, -1, "\n", 0x00FF00);
    } else {
      vga_puts(0, -1, "Error: Could not create file.\n", 0xFF0000);
    }
  } else if (strcmp(cmd, "user") == 0) {
    vga_puts(0, -1, "Entering Native User Mode...\n", 0x0E);
    void *code_dest = (void *)0x500000;
    memcpy(code_dest, user_program_test, 1024);
    enter_user_mode(code_dest);
    vga_puts(0, -1, "Returned to Shell.\n", 0x00FF00);
  } else if (strcmp(cmd, "pagefault") == 0) {
    vga_puts(0, -1, "Triggering Page Fault (accessing 0xFFFFFFFF)...\n",
             text_color);
    uint32_t *ptr = (uint32_t *)0xFFFFFFFF;
    volatile uint32_t val = *ptr;
    (void)val;
  } else if (strcmp(cmd, "crash") == 0) {
    // Deliberate null-deref to test crash recovery. Runs inside the terminal's
    // key handler (a guarded app callback), so the terminal task gets killed
    // instead of the whole OS halting.
    vga_puts(0, -1, "Deliberately crashing this app (crash recovery test)...\n",
             text_color);
    *(volatile uint32_t *)0x0 = 0xDEAD;
  } else if (strcmp(cmd, "taskmgr") == 0) {
    extern void taskmgr_init();
    taskmgr_init();
  } else if (strcmp(cmd, "purepoint") == 0 || strcmp(cmd, "ppt") == 0) {
    extern void purepoint_init();
    purepoint_init();
  } else if (strcmp(cmd, "mail") == 0) {
    mail_app_init();
  } else if (strcmp(cmd, "mkdir") == 0) {
    char *path_arg = strtok(NULL, " ");
    if (!path_arg) {
      vga_puts(0, -1, "Usage: mkdir [dir]\n", 0xFF0000);
      return;
    }
    char full[128];
    resolve_path(path_arg, full);
    if (fs_mkdir(full)) {
      vga_puts(0, -1, "Directory created.\n", 0x00FF00);
    } else {
      vga_puts(0, -1, "Error: Could not create directory.\n", 0xFF0000);
    }
  } else if (strcmp(cmd, "exec") == 0) {
    char *path_arg = strtok(NULL, " ");
    if (!path_arg) {
      vga_puts(0, -1, "Usage: exec [file]\n", 0xFF0000);
      return;
    }
    char full[128];
    resolve_path(path_arg, full);
    char *argv[32];
    argv[0] = path_arg;
    int argc = 1;
    char *arg;
    while ((arg = strtok(NULL, " ")) != NULL && argc < 31) {
      argv[argc++] = arg;
    }
    argv[argc] = NULL;
    int pid = spawn_user_program(full, argv, 0);
    if (pid > 0) {
      if (current_shell_window == 0) {
        int status = 0;
        task_waitpid(pid, &status, 0);
      } else {
        char b[16];
        k_itoa(pid, b);
        terminal_print((window_t *)current_shell_window, "[Process started, PID ");
        terminal_print((window_t *)current_shell_window, b);
        terminal_print((window_t *)current_shell_window, "]\n");
      }
    } else {
      vga_puts(0, -1, "Error: Failed to load ELF.\n", 0xFF0000);
    }
  } else if (strcmp(cmd, "nice") == 0) {
    char *pid_str = strtok(NULL, " ");
    char *pri_str = strtok(NULL, " ");
    if (pid_str && pri_str) {
      int pid = atoi(pid_str);
      int pri = atoi(pri_str);
      task_set_priority(pid, pri);
      vga_puts(0, -1, "Priority set.\n", 0x00FF00);
    } else {
      vga_puts(0, -1, "Usage: nice [pid] [priority]\n", 0xFF0000);
    }
  } else if (strcmp(cmd, "dbg") == 0) {
    char *sub = strtok(NULL, " ");
    if (!sub) {
      vga_puts(0, -1, "Usage: dbg [tasks|sched|schedtest|smp|tlb|frames|pagecache|signal]\n", 0xFF0000);
      return;
    }
    if (strcmp(sub, "tasks") == 0) {
      task_t *cur = get_current_task();
      if (!cur) {
        vga_puts(0, -1, "No tasks.\n", text_color);
      } else {
        vga_puts(0, -1, "PID  PRI  POL  LEN  STATE  NAME\n", text_color);
        vga_puts(0, -1, "---- ---- ---- ---- ------ ----\n", text_color);
        task_t *t = cur;
        char buf[64];
        do {
          k_itoa(t->id, buf);
          vga_puts(0, -1, buf, text_color);
          vga_puts(0, -1, "    ", text_color);

          k_itoa(t->priority, buf);
          vga_puts(0, -1, buf, text_color);
          vga_puts(0, -1, "    ", text_color);

          if (!t->is_batch) {
            vga_puts(0, -1, "MLFQ ", text_color);
          } else {
            switch (g_sched_policy) {
              case SCHED_FIFO:    vga_puts(0, -1, "FIFO ", text_color); break;
              case SCHED_SJF:     vga_puts(0, -1, "SJF  ", text_color); break;
              case SCHED_RR:      vga_puts(0, -1, "RR   ", text_color); break;
              case SCHED_LOTTERY: vga_puts(0, -1, "LOT  ", text_color); break;
              case SCHED_STRIDE:  vga_puts(0, -1, "STR  ", text_color); break;
              default:            vga_puts(0, -1, "MLFQ ", text_color); break;
            }
          }

          if (t->is_batch) {
            k_itoa(t->sched_length, buf);
            vga_puts(0, -1, buf, text_color);
          } else {
            vga_puts(0, -1, "-", text_color);
          }
          vga_puts(0, -1, "    ", text_color);

          const char *states[] = {"RUN", "RDY", "BLK", "STP", "ZMB"};
          if (t->state >= 0 && t->state <= 4)
            vga_puts(0, -1, states[t->state], text_color);
          else
            vga_puts(0, -1, "???", text_color);
          vga_puts(0, -1, "    ", text_color);

          vga_puts(0, -1, t->name, text_color);
          vga_puts(0, -1, "\n", text_color);
          t = t->next;
        } while (t && t != cur);
      }
    } else if (strcmp(sub, "smp") == 0) {
      extern int num_cpus;
      extern volatile int active_cpus;
      extern uint64_t sched_migrations;
      char buf[32];
      vga_puts(0, -1, "SMP Status:\n", 0x00FFFF);
      vga_puts(0, -1, "  num_cpus: ", text_color);
      k_itoa(num_cpus, buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, "  active_cpus: ", text_color);
      k_itoa(active_cpus, buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, "  migrations: ", text_color);
      k_itoa((int)sched_migrations, buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, "\n", text_color);

      for (int i = 0; i < num_cpus && i < MAX_CPUS; i++) {
        vga_puts(0, -1, "  CPU", text_color);
        k_itoa(i, buf);
        vga_puts(0, -1, buf, text_color);
        vga_puts(0, -1, ": ", text_color);
        task_t *cur = cpu_cores[i].current_task;
        if (cur) {
          vga_puts(0, -1, cur->name, 0xFFFF00);
          vga_puts(0, -1, " (pid ", text_color);
          k_itoa(cur->id, buf);
          vga_puts(0, -1, buf, text_color);
          vga_puts(0, -1, ")", text_color);
        } else {
          vga_puts(0, -1, "none", text_color);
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
        vga_puts(0, -1, "  [Affinity READY: ", text_color);
        k_itoa(ready_count, buf);
        vga_puts(0, -1, buf, 0x00FF00);
        vga_puts(0, -1, "]\n", text_color);
      }
    } else if (strcmp(sub, "tlb") == 0) {
      char buf[32];
      vga_puts(0, -1, "TLB & VM Statistics:\n", 0x00FFFF);
      vga_puts(0, -1, "  tlb_invlpg_count: ", text_color);
      k_itoa((int)tlb_invlpg_count, buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, "\n  tlb_full_flush_count: ", text_color);
      k_itoa((int)tlb_full_flush_count, buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, "\n  tlb_context_switch_flush_count: ", text_color);
      k_itoa((int)tlb_context_switch_flush_count, buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, "\n  cow_fork_count: ", text_color);
      k_itoa((int)cow_fork_count, buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, "\n  cow_break_count: ", text_color);
      k_itoa((int)cow_break_count, buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, "\n  demand_fault_count: ", text_color);
      k_itoa((int)demand_fault_count, buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, "\n  demand_page_alloc_count: ", text_color);
      k_itoa((int)demand_page_alloc_count, buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, "\n  frame_live: ", text_color);
      k_itoa((int)frame_live, buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, "\n", text_color);

      task_t *cur = get_current_task();
      if (cur && cur->pagedir) {
        int user_pages = vm_count_present(cur->pagedir, 0, 0xC0000000);
        int cow_pages = vm_count_cow(cur->pagedir);
        int lazy_regions = vm_count_regions(cur);
        uint64_t lazy_bytes = vm_region_total_bytes(cur);
        vga_puts(0, -1, "  Current task user pages: ", text_color);
        k_itoa(user_pages, buf);
        vga_puts(0, -1, buf, 0x00FF00);
        vga_puts(0, -1, " (", text_color);
        k_itoa(user_pages * 4, buf);
        vga_puts(0, -1, buf, 0x00FF00);
        vga_puts(0, -1, " KB)\n", text_color);
        vga_puts(0, -1, "  Current task COW pages:  ", text_color);
        k_itoa(cow_pages, buf);
        vga_puts(0, -1, buf, 0x00FF00);
        vga_puts(0, -1, "\n", text_color);
        vga_puts(0, -1, "  Current task lazy regions: ", text_color);
        k_itoa(lazy_regions, buf);
        vga_puts(0, -1, buf, 0x00FF00);
        vga_puts(0, -1, " (", text_color);
        k_itoa((int)(lazy_bytes / 1024), buf);
        vga_puts(0, -1, buf, 0x00FF00);
        vga_puts(0, -1, " KB reserved)\n", text_color);
        int file_regions = vm_count_file_regions(cur);
        vga_puts(0, -1, "  Current task file regions: ", text_color);
        k_itoa(file_regions, buf);
        vga_puts(0, -1, buf, 0x00FF00);
        vga_puts(0, -1, "\n", text_color);
        vm_print_stats(cur->pagedir);
      }
    } else if (strcmp(sub, "frames") == 0) {
      char buf[32];
      vga_puts(0, -1, "Frame Allocator Telemetry:\n", 0x00FFFF);
      vga_puts(0, -1, "  frame_live: ", text_color);
      k_itoa((int)frame_live, buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, " (", text_color);
      k_itoa((int)(frame_live * 4), buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, " KB)\n", text_color);

      vga_puts(0, -1, "  frame_alloc_count: ", text_color);
      k_itoa((int)frame_alloc_count, buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, "\n  frame_free_count:  ", text_color);
      k_itoa((int)frame_free_count, buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, "\n  as_teardown_count: ", text_color);
      k_itoa((int)as_teardown_count, buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, "\n  region_base: 0x", text_color);
      k_itoa_hex(mem_frame_start, buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, "\n  region_size: ", text_color);
      k_itoa((int)(mem_frame_size / 1024 / 1024), buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, " MB (", text_color);
      k_itoa((int)(mem_frame_size >> 12), buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, " frames)\n", text_color);
    } else if (strcmp(sub, "pagecache") == 0) {
      char buf[32];
      vga_puts(0, -1, "Unified Inode Page Cache Telemetry:\n", 0x00FFFF);
      vga_puts(0, -1, "  Cached Pages:        ", text_color);
      k_itoa((int)page_cache_cached_pages, buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, " (", text_color);
      k_itoa((int)(page_cache_cached_pages * 4), buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, " KB RAM)\n", text_color);

      vga_puts(0, -1, "  Cache Hits:          ", text_color);
      k_itoa((int)page_cache_hits, buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, "\n  Cache Misses:        ", text_color);
      k_itoa((int)page_cache_misses, buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, "\n  Dirty Pages:         ", text_color);
      k_itoa((int)page_cache_dirty_pages, buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, "\n  Readahead Prefetch:  ", text_color);
      k_itoa((int)page_cache_readahead_pages, buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, "\n  Evicted Clean Pages: ", text_color);
      k_itoa((int)page_cache_evicted_pages, buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, "\n", text_color);
    } else if (strcmp(sub, "signal") == 0) {
      char buf[32];
      task_t *cur = get_current_task();
      vga_puts(0, -1, "Real Signal Delivery Engine Telemetry:\n", 0x00FFFF);
      vga_puts(0, -1, "  Current Task PID:    ", text_color);
      k_itoa((int)(cur ? cur->id : 0), buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, "\n  Pending Signals:     0x", text_color);
      k_itoa_hex((uint32_t)(cur ? cur->sig_pending : 0), buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, "\n  Blocked Signals:     0x", text_color);
      k_itoa_hex((uint32_t)(cur ? cur->sig_blocked : 0), buf);
      vga_puts(0, -1, buf, 0x00FF00);
      vga_puts(0, -1, "\n  Alternate Stack:     ", text_color);
      if (cur && cur->sigaltstack_sp) {
        vga_puts(0, -1, "Enabled (", 0x00FF00);
        k_itoa((int)cur->sigaltstack_size, buf);
        vga_puts(0, -1, buf, 0x00FF00);
        vga_puts(0, -1, " bytes)\n", 0x00FF00);
      } else {
        vga_puts(0, -1, "Disabled\n", 0xAAAAAA);
      }
    } else if (strcmp(sub, "sched") == 0) {
      char *pol = strtok(NULL, " ");
      if (!pol) {
        vga_puts(0, -1, "Current scheduling policy: ", text_color);
        vga_puts(0, -1, sched_policy_name(sched_get_policy()), 0x00FFFF);
        vga_puts(0, -1, "\n", text_color);
      } else if (strcmp(pol, "mlfq") == 0) {
        sched_set_policy(SCHED_MLFQ);
        vga_puts(0, -1, "Policy set to MLFQ.\n", 0x00FF00);
      } else if (strcmp(pol, "fifo") == 0) {
        sched_set_policy(SCHED_FIFO);
        vga_puts(0, -1, "Policy set to FIFO.\n", 0x00FF00);
      } else if (strcmp(pol, "sjf") == 0) {
        sched_set_policy(SCHED_SJF);
        vga_puts(0, -1, "Policy set to SJF.\n", 0x00FF00);
      } else if (strcmp(pol, "rr") == 0) {
        sched_set_policy(SCHED_RR);
        vga_puts(0, -1, "Policy set to RR.\n", 0x00FF00);
      } else if (strcmp(pol, "lottery") == 0) {
        sched_set_policy(SCHED_LOTTERY);
        vga_puts(0, -1, "Policy set to LOTTERY.\n", 0x00FF00);
      } else if (strcmp(pol, "stride") == 0) {
        sched_set_policy(SCHED_STRIDE);
        vga_puts(0, -1, "Policy set to STRIDE.\n", 0x00FF00);
      } else {
        vga_puts(0, -1, "Usage: dbg sched [mlfq|fifo|sjf|rr|lottery|stride]\n", 0xFF0000);
      }
    } else if (strcmp(sub, "schedtest") == 0) {
      char *pol = strtok(NULL, " ");
      if (!pol) {
        vga_puts(0, -1, "Usage: dbg schedtest <mlfq|fifo|sjf|rr|lottery|stride> <len1[@t1]> [len2[@t2]...]\n", 0xFF0000);
        return;
      }
      sched_policy_t target_pol = SCHED_MLFQ;
      if (strcmp(pol, "mlfq") == 0) target_pol = SCHED_MLFQ;
      else if (strcmp(pol, "fifo") == 0) target_pol = SCHED_FIFO;
      else if (strcmp(pol, "sjf") == 0) target_pol = SCHED_SJF;
      else if (strcmp(pol, "rr") == 0) target_pol = SCHED_RR;
      else if (strcmp(pol, "lottery") == 0) target_pol = SCHED_LOTTERY;
      else if (strcmp(pol, "stride") == 0) target_pol = SCHED_STRIDE;
      else {
        vga_puts(0, -1, "Usage: dbg schedtest <mlfq|fifo|sjf|rr|lottery|stride> <len1[@t1]> [len2[@t2]...]\n", 0xFF0000);
        return;
      }

      int lengths[8];
      int tickets[8];
      int num_jobs = 0;
      char *len_token = NULL;
      while ((len_token = strtok(NULL, " ")) != NULL && num_jobs < 8) {
        int l = atoi(len_token);
        if (l <= 0) l = 1;
        int tkt = 1;
        char *at = strchr(len_token, '@');
        if (at) {
          tkt = atoi(at + 1);
          if (tkt <= 0) tkt = 1;
        }
        lengths[num_jobs] = l;
        tickets[num_jobs] = tkt;
        num_jobs++;
      }

      if (num_jobs == 0) {
        vga_puts(0, -1, "Usage: dbg schedtest <policy> <len1[@t1]> [len2[@t2]...len8]\n", 0xFF0000);
        return;
      }

      sched_policy_t old_pol = sched_get_policy();
      sched_set_policy(target_pol);
      sched_stats_reset();

      char buf[64];
      vga_puts(0, -1, "Running Sched Test: Policy=", text_color);
      vga_puts(0, -1, sched_policy_name(target_pol), 0x00FFFF);
      vga_puts(0, -1, ", Jobs=", text_color);
      k_itoa(num_jobs, buf);
      vga_puts(0, -1, buf, text_color);
      vga_puts(0, -1, "...\n", text_color);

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
          vga_puts(0, -1, "Failed to spawn /job.exe\n", 0xFF0000);
        }
      }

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

      vga_puts(0, -1, "\nPID   LEN   TKT ARR(ms)  START(ms) FIN(ms)  TURN(ms) RESP(ms) WIN%\n", text_color);
      vga_puts(0, -1, "----- ----- --- -------- --------- -------- -------- -------- ----\n", text_color);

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
          k_itoa(st->pid, t_buf);
          vga_puts(0, -1, t_buf, text_color); vga_puts(0, -1, "     ", text_color);
          print_serial(t_buf); print_serial("     ");

          k_itoa(st->sched_length, t_buf);
          vga_puts(0, -1, t_buf, text_color); vga_puts(0, -1, "     ", text_color);
          print_serial(t_buf); print_serial("     ");

          k_itoa(tickets[i], t_buf);
          vga_puts(0, -1, t_buf, text_color); vga_puts(0, -1, "   ", text_color);
          print_serial(t_buf); print_serial("   ");

          k_itoa((uint32_t)st->sched_arrival_ms, t_buf);
          vga_puts(0, -1, t_buf, text_color); vga_puts(0, -1, "    ", text_color);
          print_serial(t_buf); print_serial("    ");

          k_itoa((uint32_t)st->sched_start_ms, t_buf);
          vga_puts(0, -1, t_buf, text_color); vga_puts(0, -1, "    ", text_color);
          print_serial(t_buf); print_serial("    ");

          k_itoa((uint32_t)st->sched_finish_ms, t_buf);
          vga_puts(0, -1, t_buf, text_color); vga_puts(0, -1, "    ", text_color);
          print_serial(t_buf); print_serial("    ");

          k_itoa((uint32_t)turn, t_buf);
          vga_puts(0, -1, t_buf, text_color); vga_puts(0, -1, "     ", text_color);
          print_serial(t_buf); print_serial("     ");

          k_itoa((uint32_t)resp, t_buf);
          vga_puts(0, -1, t_buf, text_color); vga_puts(0, -1, "     ", text_color);
          print_serial(t_buf); print_serial("     ");

          uint32_t win_pct = total_quanta > 0 ? (st->sched_quanta * 100) / total_quanta : 0;
          k_itoa((uint32_t)win_pct, t_buf);
          vga_puts(0, -1, t_buf, text_color); vga_puts(0, -1, "%\n", text_color);
          print_serial(t_buf); print_serial("%\n");
        }
      }

      if (done_cnt > 0) {
        uint64_t avg_turn = total_turn / done_cnt;
        uint64_t avg_resp = total_resp / done_cnt;
        vga_puts(0, -1, "Average Turnaround: ", text_color);
        k_itoa((uint32_t)avg_turn, buf);
        vga_puts(0, -1, buf, 0x00FFFF);
        vga_puts(0, -1, " ms\n", text_color);

        vga_puts(0, -1, "Average Response:   ", text_color);
        k_itoa((uint32_t)avg_resp, buf);
        vga_puts(0, -1, buf, 0x00FFFF);
        vga_puts(0, -1, " ms\n", text_color);

        print_serial("Average Turnaround: ");
        print_serial(buf);
        print_serial(" ms\n");
      }

      sched_set_policy(old_pol);
      vga_puts(0, -1, "Policy reset.\n", 0x00FF00);
      print_serial("Policy reset.\n");
    }
  } else if (strcmp(cmd, "cd") == 0) {
    char *path = strtok(NULL, " ");
    if (!path) {
      vga_puts(0, -1, "Usage: cd [path]\n", 0xFF0000);
      return;
    }
    char new_path[128];
    if (path[0] == '/') {
      strcpy(new_path, path);
    } else {
      strcpy(new_path, shell_cwd);
      if (new_path[strlen(new_path) - 1] != '/')
        strcat(new_path, "/");
      strcat(new_path, path);
    }
    // Canonicalize ... (simplified)
    if (strcmp(new_path, "/") == 0 || fs_list_files(new_path, 0, 0) >= 0) {
      strcpy(shell_cwd, new_path);
      vga_puts(0, -1, "CWD: ", text_color);
      vga_puts(0, -1, shell_cwd, text_color);
      vga_puts(0, -1, "\n", text_color);
    } else {
      vga_puts(0, -1, "Error: Directory not found.\n", 0xFF0000);
    }
  } else if (strcmp(cmd, "ls") == 0) {
    char *path = shell_cwd;
    char req_path[128];
    char *path_arg = strtok(NULL, " ");
    if (path_arg) {
      resolve_path(path_arg, req_path);
      path = req_path;
    }
    FileInfo files[16];
    int count = fs_list_files(path, files, 16);
    if (count < 0) {
      vga_puts(0, -1, "Error: Path not found.\n", 0xFF0000);
    } else {
      for (int i = 0; i < count; i++) {
        char line[64];
        strcpy(line, files[i].name);
        if (files[i].is_dir)
          strcat(line, "/");
        strcat(line, "\n");
        vga_puts(0, -1, line, 0x00FF00);
      }
    }
  } else if (strcmp(cmd, "cat") == 0) {
    char *path_arg = strtok(NULL, " ");
    if (!path_arg) {
      vga_puts(0, -1, "Usage: cat [file]\n", 0xFF0000);
      return;
    }
    char full[128];
    resolve_path(path_arg, full);
    int fd = vfs_open(full, O_RDONLY);
    if (fd < 0 && full[0] == '/') {
      fd = vfs_open(full + 1, O_RDONLY);
    }
    if (fd >= 0) {
      char *fbuf = (char *)kmalloc(4096);
      if (fbuf) {
        int bytes = 0;
        while ((bytes = vfs_read(fd, (uint8_t *)fbuf, 4095)) > 0) {
          fbuf[bytes] = 0;
          vga_puts(0, -1, fbuf, 0x00FF00);
        }
        vga_puts(0, -1, "\n", 0x00FF00);
        kfree(fbuf);
      }
      vfs_close(fd);
    } else {
      vga_puts(0, -1, "File not found.\n", 0xFF0000);
    }
  } else if (strcmp(cmd, "echo") == 0) {
    // Get full remaining text from original input (strtok is destructive)
    char *text = strtok(NULL, "");
    if (!text) {
      vga_puts(0, -1, "\n", text_color);
      return;
    }
    // Check for > redirection
    char *redir = 0;
    int append = 0;
    for (int i = 0; text[i]; i++) {
      if (text[i] == '>' && text[i+1] == '>') {
        text[i] = 0;
        redir = text + i + 2;
        append = 1;
        break;
      } else if (text[i] == '>') {
        text[i] = 0;
        redir = text + i + 1;
        break;
      }
    }
    if (redir) {
      // Strip leading spaces from filename
      while (*redir == ' ') redir++;
      char full[128];
      resolve_path(redir, full);
      // Trim trailing spaces from text
      int tl = strlen(text);
      while (tl > 0 && text[tl-1] == ' ') { text[--tl] = 0; }
      
      if (append) {
        // Append: read existing + append new
        vfs_stat_t st;
        int elen = 0;
        char *existing = 0;
        if (vfs_stat(full, &st) >= 0 && st.size > 0) {
          existing = (char *)kmalloc(st.size + 1);
          if (existing) {
            int fd = vfs_open(full, O_RDONLY);
            if (fd >= 0) {
              elen = vfs_read(fd, (uint8_t *)existing, st.size);
              vfs_close(fd);
            }
          }
        }
        char *combined = (char *)kmalloc(elen + tl + 2);
        if (combined) {
          if (elen > 0 && existing) memcpy(combined, existing, elen);
          memcpy(combined + elen, text, tl);
          combined[elen + tl] = '\n';
          fs_write(full, (uint8_t *)combined, elen + tl + 1);
          kfree(combined);
        }
        if (existing) kfree(existing);
      } else {
        fs_write(full, (uint8_t *)text, tl);
      }
    } else {
      vga_puts(0, -1, text, text_color);
      vga_puts(0, -1, "\n", text_color);
    }
  } else if (strcmp(cmd, "cp") == 0) {
    char *src_arg = strtok(NULL, " ");
    char *dst_arg = strtok(NULL, " ");
    if (!src_arg || !dst_arg) {
      vga_puts(0, -1, "Usage: cp [source] [dest]\n", 0xFF0000);
      return;
    }
    char src[128], dst[128];
    resolve_path(src_arg, src);
    resolve_path(dst_arg, dst);
    if (vfs_copy_file(src, dst) == 0) {
      vga_puts(0, -1, "Copied.\n", 0x00FF00);
    } else {
      vga_puts(0, -1, "Error: Copy failed.\n", 0xFF0000);
    }
  } else if (strcmp(cmd, "mv") == 0) {
    char *src_arg = strtok(NULL, " ");
    char *dst_arg = strtok(NULL, " ");
    if (!src_arg || !dst_arg) {
      vga_puts(0, -1, "Usage: mv [source] [dest]\n", 0xFF0000);
      return;
    }
    char src[128], dst[128];
    resolve_path(src_arg, src);
    resolve_path(dst_arg, dst);
    if (vfs_rename(src, dst) == 0) {
      vga_puts(0, -1, "Moved.\n", 0x00FF00);
    } else {
      vga_puts(0, -1, "Error: Move failed.\n", 0xFF0000);
    }
  } else if (strcmp(cmd, "stat") == 0) {
    char *path_arg = strtok(NULL, " ");
    if (!path_arg) {
      vga_puts(0, -1, "Usage: stat [file]\n", 0xFF0000);
      return;
    }
    char full[128];
    resolve_path(path_arg, full);
    vfs_stat_t st;
    if (vfs_stat(full, &st) == 0) {
      char buf[16];
      vga_puts(0, -1, "  File: ", 0x00FFFF);
      vga_puts(0, -1, full, 0xFFFFFF);
      vga_puts(0, -1, "\n", 0xFFFFFF);
      
      vga_puts(0, -1, "  Size: ", 0x00FFFF);
      k_itoa(st.st_size, buf);
      vga_puts(0, -1, buf, 0xFFFFFF);
      vga_puts(0, -1, " bytes\n", 0xFFFFFF);
      
      vga_puts(0, -1, " Inode: ", 0x00FFFF);
      k_itoa(st.st_ino, buf);
      vga_puts(0, -1, buf, 0xFFFFFF);
      vga_puts(0, -1, "\n", 0xFFFFFF);
      
      vga_puts(0, -1, " Links: ", 0x00FFFF);
      k_itoa(st.st_nlink, buf);
      vga_puts(0, -1, buf, 0xFFFFFF);
      vga_puts(0, -1, "\n", 0xFFFFFF);
      
      // Mode as rwx string
      vga_puts(0, -1, "  Mode: ", 0x00FFFF);
      char mode_str[11] = "----------";
      uint32_t m = st.st_mode;
      if (m & VFS_DIRECTORY) mode_str[0] = 'd';
      else if (m & VFS_SYMLINK) mode_str[0] = 'l';
      if (m & 0400) mode_str[1] = 'r';
      if (m & 0200) mode_str[2] = 'w';
      if (m & 0100) mode_str[3] = 'x';
      if (m & 0040) mode_str[4] = 'r';
      if (m & 0020) mode_str[5] = 'w';
      if (m & 0010) mode_str[6] = 'x';
      if (m & 0004) mode_str[7] = 'r';
      if (m & 0002) mode_str[8] = 'w';
      if (m & 0001) mode_str[9] = 'x';
      vga_puts(0, -1, mode_str, 0xFFFFFF);
      vga_puts(0, -1, "\n", 0xFFFFFF);
      
      vga_puts(0, -1, "   Uid: ", 0x00FFFF);
      k_itoa(st.st_uid, buf);
      vga_puts(0, -1, buf, 0xFFFFFF);
      vga_puts(0, -1, "  Gid: ", 0x00FFFF);
      k_itoa(st.st_gid, buf);
      vga_puts(0, -1, buf, 0xFFFFFF);
      vga_puts(0, -1, "\n", 0xFFFFFF);
      
      vga_puts(0, -1, " Mtime: ", 0x00FFFF);
      k_itoa(st.st_mtime, buf);
      vga_puts(0, -1, buf, 0xFFFFFF);
      vga_puts(0, -1, "s\n", 0xFFFFFF);
    } else {
      vga_puts(0, -1, "Error: File not found.\n", 0xFF0000);
    }
  } else if (strcmp(cmd, "chmod") == 0) {
    char *mode_str = strtok(NULL, " ");
    char *path_arg = strtok(NULL, " ");
    if (!mode_str || !path_arg) {
      vga_puts(0, -1, "Usage: chmod [mode] [file]\n", 0xFF0000);
      return;
    }
    // Parse octal mode (e.g., 755)
    uint32_t mode = 0;
    for (int i = 0; mode_str[i]; i++) {
      mode = mode * 8 + (mode_str[i] - '0');
    }
    char full[128];
    resolve_path(path_arg, full);
    if (vfs_chmod(full, mode) == 0) {
      vga_puts(0, -1, "Permissions changed.\n", 0x00FF00);
    } else {
      vga_puts(0, -1, "Error: chmod failed.\n", 0xFF0000);
    }
  } else if (strcmp(cmd, "chown") == 0) {
    char *ids = strtok(NULL, " ");
    char *path_arg = strtok(NULL, " ");
    if (!ids || !path_arg) {
      vga_puts(0, -1, "Usage: chown [uid:gid] [file]\n", 0xFF0000);
      return;
    }
    // Parse uid:gid
    uint32_t uid = 0, gid = 0;
    int i = 0;
    while (ids[i] && ids[i] != ':') { uid = uid * 10 + (ids[i] - '0'); i++; }
    if (ids[i] == ':') {
      i++;
      while (ids[i]) { gid = gid * 10 + (ids[i] - '0'); i++; }
    }
    char full[128];
    resolve_path(path_arg, full);
    if (vfs_chown(full, uid, gid) == 0) {
      vga_puts(0, -1, "Ownership changed.\n", 0x00FF00);
    } else {
      vga_puts(0, -1, "Error: chown failed.\n", 0xFF0000);
    }
  } else if (strcmp(cmd, "ln") == 0) {
    char *flag = strtok(NULL, " ");
    if (!flag) {
      vga_puts(0, -1, "Usage: ln -s [target] [link]\n", 0xFF0000);
      return;
    }
    if (strcmp(flag, "-s") == 0) {
      char *target = strtok(NULL, " ");
      char *linkpath = strtok(NULL, " ");
      if (!target || !linkpath) {
        vga_puts(0, -1, "Usage: ln -s [target] [link]\n", 0xFF0000);
        return;
      }
      char full_target[128], full_link[128];
      resolve_path(target, full_target);
      resolve_path(linkpath, full_link);
      if (vfs_symlink(full_target, full_link) == 0) {
        vga_puts(0, -1, "Symlink created.\n", 0x00FF00);
      } else {
        vga_puts(0, -1, "Error: symlink failed.\n", 0xFF0000);
      }
    } else {
      vga_puts(0, -1, "Hard links not supported yet. Use: ln -s\n", 0xFF0000);
    }
  } else if (strcmp(cmd, "head") == 0) {
    char *path_arg = strtok(NULL, " ");
    if (!path_arg) {
      vga_puts(0, -1, "Usage: head [file]\n", 0xFF0000);
      return;
    }
    char full[128];
    resolve_path(path_arg, full);
    int fd = vfs_open(full, O_RDONLY);
    if (fd < 0 && full[0] == '/') fd = vfs_open(full + 1, O_RDONLY);
    if (fd >= 0) {
      char *fbuf = (char *)kmalloc(4096);
      if (fbuf) {
        int bytes = 0;
        int lines = 0;
        while (lines < 10 && (bytes = vfs_read(fd, (uint8_t *)fbuf, 4095)) > 0) {
          fbuf[bytes] = 0;
          for (int i = 0; fbuf[i] && lines < 10; i++) {
            char ch[2] = {fbuf[i], 0};
            vga_puts(0, -1, ch, 0x00FF00);
            if (fbuf[i] == '\n') lines++;
          }
        }
        if (lines == 0) vga_puts(0, -1, "\n", 0x00FF00);
        kfree(fbuf);
      }
      vfs_close(fd);
    } else {
      vga_puts(0, -1, "File not found.\n", 0xFF0000);
    }
  } else if (strcmp(cmd, "tail") == 0) {
    char *path_arg = strtok(NULL, " ");
    if (!path_arg) {
      vga_puts(0, -1, "Usage: tail [file]\n", 0xFF0000);
      return;
    }
    char full[128];
    resolve_path(path_arg, full);
    int fd = vfs_open(full, O_RDONLY);
    if (fd < 0 && full[0] == '/') fd = vfs_open(full + 1, O_RDONLY);
    if (fd >= 0) {
      vfs_stat_t st;
      uint32_t fsize = 0;
      if (vfs_fstat(fd, &st) >= 0) fsize = st.size;
      char *fbuf = (char *)kmalloc(4096);
      if (fbuf) {
        uint32_t read_start = (fsize > 4095) ? (fsize - 4095) : 0;
        vfs_lseek(fd, read_start, SEEK_SET);
        int bytes = vfs_read(fd, (uint8_t *)fbuf, 4095);
        if (bytes > 0) {
          fbuf[bytes] = 0;
          int total_lines = 0;
          for (int i = 0; i < bytes; i++) {
            if (fbuf[i] == '\n') total_lines++;
          }
          int skip = total_lines > 10 ? total_lines - 10 : 0;
          int lines = 0;
          for (int i = 0; i < bytes; i++) {
            if (lines >= skip) {
              char ch[2] = {fbuf[i], 0};
              vga_puts(0, -1, ch, 0x00FF00);
            }
            if (fbuf[i] == '\n') lines++;
          }
        }
        kfree(fbuf);
      }
      vfs_close(fd);
    } else {
      vga_puts(0, -1, "File not found.\n", 0xFF0000);
    }
  } else if (strcmp(cmd, "wc") == 0) {
    char *path_arg = strtok(NULL, " ");
    if (!path_arg) {
      vga_puts(0, -1, "Usage: wc [file]\n", 0xFF0000);
      return;
    }
    char full[128];
    resolve_path(path_arg, full);
    int fd = vfs_open(full, O_RDONLY);
    if (fd < 0 && full[0] == '/') fd = vfs_open(full + 1, O_RDONLY);
    if (fd >= 0) {
      char *fbuf = (char *)kmalloc(4096);
      if (fbuf) {
        int bytes = 0;
        int lines = 0, words = 0, total_bytes = 0;
        int in_word = 0;
        while ((bytes = vfs_read(fd, (uint8_t *)fbuf, 4096)) > 0) {
          total_bytes += bytes;
          for (int i = 0; i < bytes; i++) {
            if (fbuf[i] == '\n') lines++;
            if (fbuf[i] == ' ' || fbuf[i] == '\n' || fbuf[i] == '\t') {
              in_word = 0;
            } else if (!in_word) {
              in_word = 1;
              words++;
            }
          }
        }
        char buf[16];
        vga_puts(0, -1, " ", 0x00FF00);
        k_itoa(lines, buf); vga_puts(0, -1, buf, 0x00FF00);
        vga_puts(0, -1, " ", 0x00FF00);
        k_itoa(words, buf); vga_puts(0, -1, buf, 0x00FF00);
        vga_puts(0, -1, " ", 0x00FF00);
        k_itoa(total_bytes, buf); vga_puts(0, -1, buf, 0x00FF00);
        vga_puts(0, -1, " ", 0x00FF00);
        vga_puts(0, -1, path_arg, 0x00FF00);
        vga_puts(0, -1, "\n", 0x00FF00);
        kfree(fbuf);
      }
      vfs_close(fd);
    } else {
      vga_puts(0, -1, "File not found.\n", 0xFF0000);
    }
  } else if (strcmp(cmd, "df") == 0) {
    char buf[16];
    extern uint32_t fs_get_total_size(void);
    extern uint32_t fs_get_used_size(void);
    uint32_t total = fs_get_total_size();
    uint32_t used = fs_get_used_size();
    uint32_t avail = total > used ? total - used : 0;
    
    vga_puts(0, -1, "Filesystem  Size    Used    Avail   Mount\n", 0x00FFFF);
    vga_puts(0, -1, "/dev/hda    ", 0xFFFFFF);
    k_itoa(total / 1024, buf); vga_puts(0, -1, buf, 0xFFFFFF);
    vga_puts(0, -1, "KB   ", 0xFFFFFF);
    k_itoa(used / 1024, buf); vga_puts(0, -1, buf, 0xFFFFFF);
    vga_puts(0, -1, "KB   ", 0xFFFFFF);
    k_itoa(avail / 1024, buf); vga_puts(0, -1, buf, 0xFFFFFF);
    vga_puts(0, -1, "KB   /\n", 0xFFFFFF);
    vga_puts(0, -1, "ramfs       -       -       -       /ram\n", 0xFFFFFF);
    vga_puts(0, -1, "devfs       -       -       -       /dev\n", 0xFFFFFF);
    vga_puts(0, -1, "procfs      -       -       -       /proc\n", 0xFFFFFF);
  } else if (strcmp(cmd, "mount") == 0) {
    vga_puts(0, -1, "Active mount points:\n", 0x00FFFF);
    extern vfs_mount_t *mount_list;
    vfs_mount_t *m = mount_list;
    while (m) {
      vga_puts(0, -1, "  ", 0xFFFFFF);
      vga_puts(0, -1, m->path, 0x00FF00);
      if (m->fstype[0]) {
        vga_puts(0, -1, " type ", 0xFFFFFF);
        vga_puts(0, -1, m->fstype, 0x00FF00);
      }
      vga_puts(0, -1, "\n", 0xFFFFFF);
      m = m->next;
    }
  } else if (strcmp(cmd, "writetest") == 0) {
    cmd_writetest();
  } else if (strcmp(cmd, "beep") == 0) {
    beep();
    vga_puts(0, -1, "Beep!\n", text_color);
  } else if (strcmp(cmd, "mailtest") == 0) {
    char *host = strtok(NULL, " ");
    char *p_port = strtok(NULL, " ");
    char *user = strtok(NULL, " ");
    char *pass = strtok(NULL, " ");

    if (host && p_port && user && pass) {
      int port = atoi(p_port);
      mail_account_t acc;
      strcpy(acc.hostname, host);
      acc.port = port;
      strcpy(acc.username, user);
      strcpy(acc.password, pass);
      acc.use_tls = (port == 995 || port == 465);
      acc.type = MAIL_TYPE_POP3;

      vga_puts(0, -1, "Connecting to ", text_color);
      vga_puts(0, -1, host, text_color);
      vga_puts(0, -1, "...\n", text_color);

      mail_session_t *s = (mail_session_t *)kmalloc(sizeof(mail_session_t));
      if (!s) {
        vga_puts(0, -1, "Error: OOM\n", 0xFF0000);
        return;
      }

      if (mail_open_session(s, &acc) == 0) {
        vga_puts(0, -1, "Connected. Logging in...\n", text_color);
        if (pop3_login(s) == 0) {
          int count, size;
          if (pop3_stat(s, &count, &size) == 0) {
            vga_puts(0, -1, "Logged in! Messages: ", 0x00FF00);
            char b[16];
            k_itoa(count, b);
            vga_puts(0, -1, b, 0x00FF00);
            vga_puts(0, -1, ", Size: ", 0x00FF00);
            k_itoa(size, b);
            vga_puts(0, -1, b, 0x00FF00);
            vga_puts(0, -1, " bytes\n", 0x00FF00);

            if (count > 0) {
              vga_puts(0, -1, "Fetching first message...\n", text_color);
              mail_message_t *msg =
                  (mail_message_t *)kmalloc(sizeof(mail_message_t));
              if (msg) {
                if (pop3_retrieve_message(s, 1, msg) == 0) {
                  vga_puts(0, -1, "Saved to disk.\n", 0x00FF00);
                  mail_storage_init(user);
                  mail_save_message(user, "inbox", msg);
                }
                mail_free_message(msg);
                kfree(msg);
              }
            }
          }
          pop3_quit(s);
        } else {
          vga_puts(0, -1, "Login failed.\n", 0xFF0000);
          mail_close_session(s);
        }
      } else {
        vga_puts(0, -1, "Error: Could not open session.\n", 0xFF0000);
      }
      kfree(s);
    } else {
      vga_puts(0, -1, "Usage: mailtest [host] [port] [user] [pass]\n",
               0xFF0000);
    }
  } else if (strcmp(cmd, "maillist") == 0) {
    char *user = strtok(NULL, " ");
    if (!user) {
      vga_puts(0, -1, "Usage: maillist <user>\n", 0xFFFFFF);
    } else {
      mail_header_t headers[10];
      int count = mail_list_messages(user, headers, 10);
      char b[16];
      k_itoa(count, b);
      vga_puts(0, -1, "Messages: ", 0x00FF00);
      vga_puts(0, -1, b, 0x00FF00);
      vga_puts(0, -1, "\n", 0x00FF00);
      for (int i = 0; i < count; i++) {
        vga_puts(0, -1, " - UID: ", 0xFFFFFF);
        vga_puts(0, -1, headers[i].uid, 0xFFFFFF);
        vga_puts(0, -1, "\n", 0xFFFFFF);
      }
    }
  } else if (strcmp(cmd, "phone") == 0) {
    char *sub = strtok(NULL, " ");
    if (!sub || strcmp(sub, "status") == 0) {
      // phone status
      if (mtp_is_connected()) {
        vga_puts(0, -1, "Phone: CONNECTED (USB MTP)\n", 0x00FF00);
        uint32_t sid = 0;
        char desc[128] = {0};
        if (mtp_get_storage_id(&sid, desc, sizeof(desc)) == 0) {
          vga_puts(0, -1, "Storage: ", 0xFFFFFF);
          vga_puts(0, -1, desc, 0x00FFFF);
          vga_puts(0, -1, "\n", 0xFFFFFF);
          char b[16];
          k_itoa_hex(sid, b);
          vga_puts(0, -1, "Storage ID: 0x", 0xFFFFFF);
          vga_puts(0, -1, b, 0xFFFFFF);
          vga_puts(0, -1, "\n", 0xFFFFFF);
        }
      } else {
        vga_puts(0, -1, "Phone: NOT CONNECTED\n", 0xFF6600);
        vga_puts(0, -1, "Connect phone via USB and select 'File Transfer / MTP' mode\n", 0xAAAAAA);
      }
    } else if (strcmp(sub, "ls") == 0) {
      // phone ls [folder_id]
      char *id_str = strtok(NULL, " ");
      uint32_t parent = 0;
      if (id_str) parent = (uint32_t)atoi(id_str);
      if (!mtp_is_connected()) {
        vga_puts(0, -1, "Error: No phone connected.\n", 0xFF0000);
      } else {
        vga_puts(0, -1, "Reading phone files...\n", 0xAAAAAA);
        mtp_object_entry_t entries[32];
        int n = mtp_list_directory(parent, entries, 32);
        if (n == -1) {
          vga_puts(0, -1, "Error: MTP session not open.\n", 0xFF0000);
          vga_puts(0, -1, "Please unlock your phone screen and tap 'Allow access to phone data'.\n", 0xAAAAAA);
        } else if (n == -2) {
          vga_puts(0, -1, "Error: Could not access phone storage.\n", 0xFF0000);
        } else if (n < 0) {
          vga_puts(0, -1, "Error: Phone returned no files or rejected directory listing.\n", 0xFF0000);
        } else if (n == 0) {
          vga_puts(0, -1, "(empty directory)\n", 0xAAAAAA);
        } else {
          for (int i = 0; i < n; i++) {
            char b[16];
            if (entries[i].is_dir) {
              vga_puts(0, -1, "[DIR]  ", 0x00FFFF);
            } else {
              vga_puts(0, -1, "[FILE] ", 0xFFFF00);
            }
            vga_puts(0, -1, "ID: ", 0xAAAAAA);
            k_itoa((int)entries[i].handle, b);
            vga_puts(0, -1, b, 0xFFFFFF);
            vga_puts(0, -1, "  ", 0xFFFFFF);
            vga_puts(0, -1, entries[i].name, 0x00FF00);
            if (!entries[i].is_dir) {
              vga_puts(0, -1, "  (", 0xAAAAAA);
              if (entries[i].size_bytes >= 1048576) {
                k_itoa((int)(entries[i].size_bytes / 1048576), b);
                vga_puts(0, -1, b, 0xAAAAAA);
                vga_puts(0, -1, " MB", 0xAAAAAA);
              } else if (entries[i].size_bytes >= 1024) {
                k_itoa((int)(entries[i].size_bytes / 1024), b);
                vga_puts(0, -1, b, 0xAAAAAA);
                vga_puts(0, -1, " KB", 0xAAAAAA);
              } else {
                k_itoa((int)entries[i].size_bytes, b);
                vga_puts(0, -1, b, 0xAAAAAA);
                vga_puts(0, -1, " B", 0xAAAAAA);
              }
              vga_puts(0, -1, ")", 0xAAAAAA);
            }
            vga_puts(0, -1, "\n", 0xFFFFFF);
          }
          char b[16];
          k_itoa(n, b);
          vga_puts(0, -1, b, 0x00FF00);
          vga_puts(0, -1, " items listed.\n", 0x00FF00);
        }
      }
    } else if (strcmp(sub, "pull") == 0) {
      // phone pull <object_id> [output_file]
      char *id_str = strtok(NULL, " ");
      char *outfile = strtok(NULL, " ");
      if (!id_str) {
        vga_puts(0, -1, "Usage: phone pull <object_id> [output_file]\n", 0xFFFFFF);
      } else if (!mtp_is_connected()) {
        vga_puts(0, -1, "Error: No phone connected.\n", 0xFF0000);
      } else {
        uint32_t handle = (uint32_t)atoi(id_str);
        vga_puts(0, -1, "Downloading from phone...\n", 0x00FFFF);
        int bytes = mtp_pull_file(handle, outfile);
        if (bytes >= 0) {
          char b[16];
          k_itoa(bytes, b);
          vga_puts(0, -1, "OK! Downloaded ", 0x00FF00);
          vga_puts(0, -1, b, 0x00FF00);
          vga_puts(0, -1, " bytes.\n", 0x00FF00);
        } else {
          vga_puts(0, -1, "Error: Download failed.\n", 0xFF0000);
        }
      }
    } else if (strcmp(sub, "push") == 0) {
      // phone push <local_file> [target_folder_id]
      char *filepath = strtok(NULL, " ");
      char *folder_str = strtok(NULL, " ");
      if (!filepath) {
        vga_puts(0, -1, "Usage: phone push <local_file> [folder_id]\n", 0xFFFFFF);
      } else if (!mtp_is_connected()) {
        vga_puts(0, -1, "Error: No phone connected.\n", 0xFF0000);
      } else {
        uint32_t folder = 0;
        if (folder_str) folder = (uint32_t)atoi(folder_str);
        vga_puts(0, -1, "Uploading to phone...\n", 0x00FFFF);
        int bytes = mtp_push_file(filepath, folder, NULL);
        if (bytes >= 0) {
          char b[16];
          k_itoa(bytes, b);
          vga_puts(0, -1, "OK! Uploaded ", 0x00FF00);
          vga_puts(0, -1, b, 0x00FF00);
          vga_puts(0, -1, " bytes.\n", 0x00FF00);
        } else {
          vga_puts(0, -1, "Error: Upload failed.\n", 0xFF0000);
        }
      }
    } else if (strcmp(sub, "close") == 0) {
      mtp_close_session();
      vga_puts(0, -1, "MTP session closed.\n", 0x00FF00);
    } else {
      vga_puts(0, -1, "Usage: phone [status|ls|pull|push|close]\n", 0xFFFFFF);
    }
  } else {
    // Fallback: try to execute it as a program
    // Search order: 1) CWD-relative, 2) /programs/, 3) root /
    char full[128];
    int found = 0;

    // 1) Try CWD-relative path
    resolve_path(cmd, full);
    vfs_stat_t st;
    if (vfs_stat(full, &st) == 0 && (st.st_mode & (VFS_FILE | 0x8000))) {
      found = 1;
    } else {
      strcat(full, ".exe");
      if (vfs_stat(full, &st) == 0 && (st.st_mode & (VFS_FILE | 0x8000))) found = 1;
    }

    // 2) Try /programs/<cmd>
    if (!found) {
      strcpy(full, "/programs/");
      strcat(full, cmd);
      if (vfs_stat(full, &st) == 0 && (st.st_mode & (VFS_FILE | 0x8000))) {
        found = 1;
      } else {
        strcat(full, ".exe");
        if (vfs_stat(full, &st) == 0 && (st.st_mode & (VFS_FILE | 0x8000))) found = 1;
      }
    }

    // 3) Try root /<cmd>
    if (!found) {
      full[0] = '/';
      strcpy(full + 1, cmd);
      if (vfs_stat(full, &st) == 0 && (st.st_mode & (VFS_FILE | 0x8000))) {
        found = 1;
      } else {
        strcat(full, ".exe");
        if (vfs_stat(full, &st) == 0 && (st.st_mode & (VFS_FILE | 0x8000))) found = 1;
      }
    }

    if (found) {
      char *argv[32];
      argv[0] = cmd;
      int argc = 1;
      char *arg;
      int is_bg = 0;
      while ((arg = strtok(NULL, " ")) != NULL && argc < 31) {
        if (strcmp(arg, "&") == 0) {
          is_bg = 1;
          break;
        }
        argv[argc++] = arg;
      }
      argv[argc] = NULL;

      int pid = spawn_user_program(full, argv, 0);
      if (pid > 0) {
        if (!is_bg && current_shell_window == 0) {
          int status = 0;
          task_waitpid(pid, &status, 0);
        } else {
          char b[16];
          k_itoa(pid, b);
          if (current_shell_window) {
            terminal_print((window_t *)current_shell_window, "[Process started in background]\n");
          } else {
            vga_puts(0, -1, "[PID] ", 0x00FF00);
            vga_puts(0, -1, b, 0x00FF00);
            vga_puts(0, -1, "\n", 0x00FF00);
          }
        }
      } else {
        vga_puts(0, -1, "Error: Failed to load executable.\n", 0xFF0000);
      }
    } else {
      vga_puts(0, -1, "Unknown command: ", 0xFF0000);
      vga_puts(0, -1, cmd, 0xFF0000);
      vga_puts(0, -1, "\n", 0xFF0000);
    }
  }
}

void shell_run() {
  vga_clear_screen(0x01); // Blue background
  vga_puts(0, 0, "PureOS Shell v0.2. Type 'help'.\n", 0x1F);
  vga_puts(0, -1, PROMPT, 0x1F);

  char input[100];
  int len = 0;

  while (1) {
    char c = keyboard_getc();
    if (c == 0)
      continue;

    if (c == '\n') {
      vga_puts(0, -1, "\n", text_color);
      input[len] = 0;
      shell_execute(0, input);
      len = 0;
      vga_puts(0, -1, PROMPT, text_color);
    } else if (c == '\b') {
      if (len > 0) {
        len--;
        input[len] = 0;
        vga_puts(0, -1, "\b \b", text_color);
      }
    } else if (c >= ' ' && c <= '~') {
      if (len < 99) {
        input[len++] = c;
        char temp[2] = {c, 0};
        vga_puts(0, -1, temp, text_color);
      }
    }
  }
}
