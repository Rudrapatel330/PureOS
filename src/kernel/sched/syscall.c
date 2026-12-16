#include "syscall.h"
#include "../../drivers/bus/rtc.h"
#include "../../drivers/video/vga.h"
#include "../hal/paging.h"
#include "../mm/heap.h"
#include "ipc.h"
#include "../isr.h"
#include "../linux_compat.h"

#include "../../drivers/input/keyboard.h"
#include "../../drivers/input/mouse.h"
#include "../../fs/vfs.h"
#include "../../fs/memfd.h"
#include "../../net/core/unix_sock.h"
#include "../hal/cpu.h"
#include "../string.h"
#include "task.h"
#include "../mm/vm.h"

extern void print_serial(const char *);

// lwIP BSD Socket declarations
extern int lwip_socket(int domain, int type, int protocol);
extern int lwip_bind(int s, const void *name, uint32_t namelen);
extern int lwip_connect(int s, const void *name, uint32_t namelen);
extern int lwip_listen(int s, int backlog);
extern int lwip_accept(int s, void *addr, uint32_t *addrlen);
extern int64_t lwip_send(int s, const void *dataptr, size_t size, int flags);
extern int64_t lwip_recv(int s, void *mem, size_t len, int flags);
extern int64_t lwip_sendto(int s, const void *dataptr, size_t size, int flags,
                           const void *to, uint32_t tolen);
extern int64_t lwip_recvfrom(int s, void *mem, size_t len, int flags,
                             void *from, uint32_t *fromlen);
extern int lwip_shutdown(int s, int how);
extern int lwip_close(int s);
extern int lwip_setsockopt(int s, int level, int optname, const void *optval,
                           uint32_t optlen);
extern int lwip_getsockopt(int s, int level, int optname, void *optval,
                           uint32_t *optlen);
extern int lwip_getsockname(int s, void *name, uint32_t *namelen);
extern int lwip_getpeername(int s, void *name, uint32_t *namelen);
extern int64_t lwip_read(int s, void *mem, size_t len);
extern int64_t lwip_write(int s, const void *dataptr, size_t size);
extern int lwip_select(int maxfdp1, void *readset, void *writeset,
                       void *exceptset, void *timeout);
extern uint32_t dns_resolve(const char *hostname);

int syscall_trace_enabled = 0;

// Validate user pointer range (if need_write=1, also verifies page is writable / CoW-breakable)
static int check_user_range_internal(const void *addr, size_t len, int need_write) {
  if (!addr && len > 0)
    return 0;
  if (len == 0)
    return 1;
  uint64_t uaddr = (uint64_t)addr;
  task_t *cur = get_current_task();
  if (cur && !cur->is_user) {
    return (uaddr >= 0x1000 && uaddr + len >= uaddr) ? 1 : 0;
  }
  // User space is below kernel higher half
  if (uaddr + len < uaddr)
    return 0; // overflow
  if (uaddr + len >= 0xC0000000ULL)
    return 0;
  if (uaddr < 0x1000)
    return 0; // NULL page trap

  if (!cur || !cur->pagedir)
    return 0;

  uint64_t start_page = uaddr & ~0xFFFULL;
  uint64_t end_page = (uaddr + len - 1) & ~0xFFFULL;

  for (uint64_t p = start_page; p <= end_page; p += 0x1000) {
    page_t *pt = get_page(p, 0, cur->pagedir);
    if (!pt || !pt->present) {
      if (!vm_demand_fault_resolve(cur, p))
        return 0;
      pt = get_page(p, 0, cur->pagedir);
      if (!pt || !pt->present)
        return 0;
    }
    if (!pt->user)
      return 0; // PROT_NONE (present=1, user=0) must fail
    if (need_write && !pt->rw) {
      if (!pt->cow || !cow_break_page(cur->pagedir, p))
        return 0;
      pt = get_page(p, 0, cur->pagedir);
      if (!pt || !pt->present || !pt->user || !pt->rw)
        return 0;
    }
  }

  return 1;
}

int is_user_range(const void *addr, size_t len) {
  return check_user_range_internal(addr, len, 0);
}

int is_user_write_range(const void *addr, size_t len) {
  return check_user_range_internal(addr, len, 1);
}

int is_user_string(const char *str) {
  if (!str)
    return 0;
  task_t *cur = get_current_task();
  if (cur && !cur->is_user) {
    return ((uint64_t)str >= 0x1000) ? 1 : 0;
  }
  if ((uint64_t)str >= 0xC0000000ULL)
    return 0;
  if ((uint64_t)str < 0x1000)
    return 0;

  if (!cur || !cur->pagedir)
    return 0;

  // Quick length check: ensure the string is within user space
  // (limit scan to prevent infinite loop on bad pointer)
  uint64_t last_page = 0;
  for (int i = 0; i < 4096; i++) {
    uint64_t addr = (uint64_t)&str[i];
    if (addr >= 0xC0000000ULL)
      return 0;

    uint64_t page = addr & ~0xFFFULL;
    if (page != last_page) {
      page_t *pt = get_page(page, 0, cur->pagedir);
      if (!pt || !pt->present || !pt->user)
        return 0; // unmapped or PROT_NONE
      last_page = page;
    }

    if (str[i] == '\0')
      return 1;
  }
  return 0; // string too long - invalid
}

uint64_t syscall_handler(registers_t *regs) {
  // Route Linux-binary processes to the Rust compat dispatcher
  task_t *current = get_current_task();
  if (current && current->is_linux_process && regs->int_no != 128) {
    uint64_t res = linux_syscall_handler((uint64_t *)regs);
    do_signal(regs);
    return res;
  }

  uint64_t syscall_num = regs->rax;
  if (current && current->sandbox_enabled &&
      !task_sandbox_check_native(current, syscall_num)) {
    regs->rax = (uint64_t)-1;
    do_signal(regs);
    return (uint64_t)regs;
  }
  uint64_t ret = 0;

  if (syscall_trace_enabled) {
    char buf[16];
    extern void k_itoa(int, char *);
    print_serial("SYSCALL [");
    k_itoa(syscall_num, buf);
    print_serial(buf);
    print_serial("] args: ");
    k_itoa(regs->rbx, buf);
    print_serial(buf);
    print_serial("\n");
  }

  switch (syscall_num) {
  case SYS_EXIT:
    print_serial("SYSCALL: User process exiting.\n");
    exit((int)regs->rbx);
    break;

  case SYS_PRINT:
    if (is_user_string((const char *)regs->rbx))
      vga_puts(0, -1, (const char *)regs->rbx, 0x07);
    else
      ret = -1;
    break;

  case SYS_SLEEP: {
    uint64_t ms = regs->rbx;
    if (ms > 0) {
      task_sleep_ns(ms * 1000000ULL, 0, 0);
    }
    ret = 0;
    break;
  }

  case SYS_READKEY:
    ret = keyboard_getc();
    break;

  case SYS_MALLOC:
    ret = (uint64_t)kmalloc(regs->rbx);
    break;

  case SYS_FREE:
    kfree((void *)regs->rbx);
    break;

  case SYS_GETTIME:
    if (is_user_range((void *)regs->rbx, sizeof(rtc_time_t)))
      rtc_read((rtc_time_t *)regs->rbx);
    else
      ret = -1;
    break;

  case SYS_OPEN:
    if (is_user_string((const char *)regs->rbx))
      ret = vfs_open((const char *)regs->rbx, (int)regs->rcx);
    else
      ret = -1;
    break;

  case SYS_READ:
    if (is_user_write_range((void *)regs->rcx, (uint32_t)regs->rdx)) {
      if ((int)regs->rbx >= 512)
        ret = lwip_read((int)regs->rbx, (void *)regs->rcx, (size_t)regs->rdx);
      else
        ret =
            vfs_read((int)regs->rbx, (uint8_t *)regs->rcx, (uint32_t)regs->rdx);
    } else {
      ret = -1;
    }
    break;

  case SYS_WRITE:
    if (is_user_range((const void *)regs->rcx, (uint32_t)regs->rdx)) {
      if ((int)regs->rbx >= 512)
        ret = lwip_write((int)regs->rbx, (const void *)regs->rcx,
                         (size_t)regs->rdx);
      else
        ret = vfs_write((int)regs->rbx, (const uint8_t *)regs->rcx,
                        (uint32_t)regs->rdx);
    } else {
      ret = -1;
    }
    break;

  case SYS_CLOSE:
    if ((int)regs->rbx >= 512)
      ret = lwip_close((int)regs->rbx);
    else {
      vfs_close((int)regs->rbx);
      ret = 0;
    }
    break;

  case SYS_LSEEK:
    ret = vfs_lseek((int)regs->rbx, (uint32_t)regs->rcx, (int)regs->rdx);
    break;

  case SYS_GETPID:
    ret = get_current_task()->id;
    break;

  case SYS_FORK:
    ret = task_fork(regs);
    break;

  case SYS_WAITPID: {
    int *st = regs->rcx ? (int *)regs->rcx : 0;
    if (st && !is_user_range(st, sizeof(int))) {
      ret = -1;
      break;
    }
    ret = task_waitpid((int)regs->rbx, st, (int)regs->rdx);
    break;
  }

  case SYS_EXECVE: {
    const char *path = (const char *)regs->rbx;
    char *const *argv = (char *const *)regs->rcx;
    char *const *envp = (char *const *)regs->rdx;

    if (!is_user_string(path)) {
      ret = -1;
      break;
    }

    ret = task_execve(path, argv, envp, regs);
    break;
  }

  case SYS_MMAP: {
    uint64_t addr = regs->rbx;
    uint32_t len = (uint32_t)regs->rcx;
    uint32_t prot = (uint32_t)regs->rdx & (PROT_READ | PROT_WRITE | PROT_EXEC);

    task_t *cur = get_current_task();
    if (!cur) {
      ret = (uint64_t)-1;
      break;
    }

    if (addr == 0) {
      addr = vm_find_free_addr(cur, 0x40000000ULL);
    }

    if (vm_region_add(cur, addr, len, prot) != 0) {
      ret = (uint64_t)-1;
    } else {
      ret = addr;
    }
    break;
  }

  case SYS_MPROTECT: {
    uint64_t addr = regs->rbx;
    uint32_t len = (uint32_t)regs->rcx;
    uint32_t prot = (uint32_t)regs->rdx & (PROT_READ | PROT_WRITE | PROT_EXEC);

    task_t *cur = get_current_task();
    if (!cur || len == 0) {
      ret = (uint64_t)-1;
    } else {
      uint64_t start = addr & ~0xFFFULL;
      uint64_t aligned_len = ((addr + len + 4095ULL) & ~0xFFFULL) - start;
      ret = (vm_region_protect(cur, start, aligned_len, prot) != 0) ? (uint64_t)-1 : 0;
    }
    break;
  }

  case SYS_MMAP_FILE: {
    uint64_t addr = regs->rbx;
    uint32_t len = (uint32_t)regs->rcx;
    int fd = (int)regs->rdx;
    uint64_t foff = regs->rsi;
    uint32_t prot = (uint32_t)regs->rdi & (PROT_READ | PROT_WRITE | PROT_EXEC);
    if (prot == 0)
      prot = (PROT_READ | PROT_WRITE); // W^X safe default (never RWX)

    task_t *cur = get_current_task();
    vfs_stat_t fst;
    if (!cur || len == 0 || ((prot & (PROT_WRITE | PROT_EXEC)) == (PROT_WRITE | PROT_EXEC)) ||
        vfs_fstat(fd, &fst) != 0) {
      ret = (uint64_t)-1;
      break;
    }
    if (addr == 0)
      addr = vm_find_free_addr(cur, 0x40000000ULL);

    if (vm_region_add_file(cur, addr, len, prot, fd, foff) != 0) {
      ret = (uint64_t)-1;
    } else {
      ret = addr;
    }
    break;
  }

  case SYS_MUNMAP: {
    uint64_t addr = regs->rbx;
    uint32_t len = (uint32_t)regs->rcx;
    task_t *cur = get_current_task();
    if (!cur) {
      ret = (uint64_t)-1;
      break;
    }
    int rc = (len > 0) ? vm_region_remove_range(cur, addr, len)
                       : vm_region_remove(cur, addr);
    if (rc != 0) {
      ret = (uint64_t)-1;
      break;
    }
    vm_unmap_range(cur->pagedir, addr, len);
    ret = 0;
    break;
  }

  case SYS_MADVISE: {
    uint64_t addr = regs->rbx;
    uint64_t len = regs->rcx;
    int advice = (int)regs->rdx;
    task_t *cur = get_current_task();
    if (!cur || !cur->pagedir) {
      ret = (uint64_t)-1;
    } else {
      int res = vm_madvise(cur, addr, len, advice);
      ret = (res < 0) ? (uint64_t)res : 0;
    }
    break;
  }

  case SYS_CLONE: {
    uint64_t flags = regs->rbx;
    uint64_t child_stack = regs->rcx;
    uint64_t ptid = regs->rdx;
    uint64_t ctid = regs->rsi;
    uint64_t new_tls = regs->rdi;
    extern int task_clone_thread(registers_t * regs, uint64_t flags,
                                 uint64_t child_stack, uint64_t ptid,
                                 uint64_t ctid, uint64_t new_tls);
    ret = task_clone_thread(regs, flags, child_stack, ptid, ctid, new_tls);
    break;
  }

  case SYS_YIELD:
    __asm__ volatile("int $49");
    ret = 0;
    break;

  case SYS_PIPE: {
    extern int pipe(int fds[2]);
    if (is_user_range((void *)regs->rbx, 2 * sizeof(int)))
      ret = pipe((int *)regs->rbx);
    else
      ret = -1;
    break;
  }

  case SYS_DUP2:
    ret = vfs_dup2((int)regs->rbx, (int)regs->rcx);
    break;

  case SYS_STAT:
    if (is_user_string((const char *)regs->rbx) &&
        is_user_write_range((void *)regs->rcx, sizeof(vfs_stat_t)))
      ret = vfs_stat((const char *)regs->rbx, (vfs_stat_t *)regs->rcx);
    else
      ret = -1;
    break;

  case SYS_MKDIR:
    if (is_user_string((const char *)regs->rbx))
      ret = vfs_mkdir((const char *)regs->rbx);
    else
      ret = -1;
    break;

  case SYS_UNLINK:
    if (is_user_string((const char *)regs->rbx))
      ret = vfs_unlink((const char *)regs->rbx);
    else
      ret = -1;
    break;

  case SYS_CHMOD:
    if (is_user_string((const char *)regs->rbx))
      ret = vfs_chmod((const char *)regs->rbx, (uint32_t)regs->rcx);
    else
      ret = -1;
    break;

  case SYS_CHOWN:
    if (is_user_string((const char *)regs->rbx))
      ret = vfs_chown((const char *)regs->rbx, (uint32_t)regs->rcx,
                      (uint32_t)regs->rdx);
    else
      ret = -1;
    break;

  case SYS_RENAME:
    if (is_user_string((const char *)regs->rbx) &&
        is_user_string((const char *)regs->rcx))
      ret = vfs_rename((const char *)regs->rbx, (const char *)regs->rcx);
    else
      ret = -1;
    break;

  case SYS_FSTAT:
    ret = vfs_fstat((int)regs->rbx, (vfs_stat_t *)regs->rcx);
    break;

  case SYS_CREAT:
    if (is_user_string((const char *)regs->rbx))
      ret = vfs_create_file((const char *)regs->rbx, (uint32_t)regs->rcx);
    else
      ret = -1;
    break;

  case SYS_SYMLINK:
    if (is_user_string((const char *)regs->rbx) &&
        is_user_string((const char *)regs->rcx))
      ret = vfs_symlink((const char *)regs->rbx, (const char *)regs->rcx);
    else
      ret = -1;
    break;

  case SYS_READLINK:
    if (is_user_string((const char *)regs->rbx) &&
        is_user_range((void *)regs->rcx, (uint32_t)regs->rdx))
      ret = vfs_readlink((const char *)regs->rbx, (char *)regs->rcx,
                         (uint32_t)regs->rdx);
    else
      ret = -1;
    break;

  // === Phase 1: Identity & Security ===
  case SYS_GETUID:
    ret = task_get_uid();
    break;

  case SYS_GETGID:
    ret = task_get_gid();
    break;

  case SYS_SETUID: {
    task_t *cur = get_current_task();
    uint32_t new_uid = (uint32_t)regs->rbx;
    if (!cur || (cur->uid != 0 && cur->uid != new_uid) ||
        (cur->sandbox_no_new_privs && new_uid != cur->uid)) {
      ret = (uint64_t)-1;
    } else {
      task_set_uid(new_uid);
      ret = 0;
    }
    break;
  }

  case SYS_SETGID: {
    task_t *cur = get_current_task();
    uint32_t new_gid = (uint32_t)regs->rbx;
    if (!cur || (cur->uid != 0 && cur->gid != new_gid) ||
        (cur->sandbox_no_new_privs && new_gid != cur->gid)) {
      ret = (uint64_t)-1;
    } else {
      task_set_gid(new_gid);
      ret = 0;
    }
    break;
  }

  // === Shared Memory IPC ===
  case SYS_SHM_CREATE: {
    size_t size = (size_t)regs->rbx;
    ret = shm_create(size);
    break;
  }

  case SYS_SHM_ATTACH: {
    int shmid = (int)regs->rbx;
    ret = shm_attach(get_current_task(), shmid);
    break;
  }

  case SYS_SHM_DETACH: {
    uint64_t vaddr = regs->rbx;
    ret = shm_detach(get_current_task(), vaddr);
    break;
  }

  case SYS_SHM_STAT: {
    int shmid = (int)regs->rbx;
    if (is_user_write_range((void *)regs->rcx, sizeof(shm_info_t)))
      ret = shm_stat(shmid, (shm_info_t *)regs->rcx);
    else
      ret = -1;
    break;
  }

  // === Unix Domain Sockets ===
  case SYS_SOCKETPAIR: {
    if (is_user_write_range((void *)regs->rbx, 2 * sizeof(int)))
      ret = ipc_socketpair((int *)regs->rbx);
    else
      ret = -1;
    break;
  }

  case SYS_SENDMSG: {
    int fd = (int)regs->rbx;
    if (linux_helper_is_unix_sock(fd)) {
      ret = (uint64_t)linux_helper_unix_sendmsg(fd, (const void *)regs->rcx,
                                                (uint32_t)regs->rdx);
    } else if (is_user_range((void *)regs->rcx, (size_t)regs->rdx)) {
      ret = ipc_send(fd, (const void *)regs->rcx, (size_t)regs->rdx);
    } else {
      ret = (uint64_t)-1;
    }
    break;
  }

  case SYS_RECVMSG: {
    int fd = (int)regs->rbx;
    if (linux_helper_is_unix_sock(fd)) {
      ret = (uint64_t)linux_helper_unix_recvmsg(fd, (void *)regs->rcx,
                                                (uint32_t)regs->rdx);
    } else if (is_user_write_range((void *)regs->rcx, (size_t)regs->rdx)) {
      ret = ipc_recv(fd, (void *)regs->rcx, (size_t)regs->rdx);
    } else {
      ret = (uint64_t)-1;
    }
    break;
  }

  // === Window Server IPC ===
  case SYS_WM_CONNECT: {
    task_t *t = get_current_task();
    ret = wm_connect(t);
    break;
  }

  case SYS_WM_CREATE_WINDOW: {
    task_t *t = get_current_task();
    int w = (int)regs->rbx;
    int h = (int)regs->rcx;
    ret = wm_create_window(t, w, h);
    break;
  }

  case SYS_WM_SUBMIT_FRAME: {
    task_t *t = get_current_task();
    int win_id = (int)regs->rbx;
    uint64_t fb_addr = regs->rcx;
    ret = wm_submit_frame(t, win_id, (void *)fb_addr);
    break;
  }

  case SYS_WM_GET_EVENT: {
    task_t *t = get_current_task();
    if (is_user_write_range((void *)regs->rbx, sizeof(wm_event_t)))
      ret = wm_get_event(t, (wm_event_t *)regs->rbx);
    else
      ret = -1;
    break;
  }

  case SYS_WM_GET_MOUSE: {
    task_t *t = get_current_task();
    if (is_user_write_range((void *)regs->rbx, 3 * sizeof(int)))
      ret = wm_get_mouse(t, (int *)regs->rbx);
    else
      ret = -1;
    break;
  }

  // === BSD / AF_UNIX Sockets ===
  case SYS_SOCKET:
    if ((int)regs->rbx == AF_UNIX_FAMILY) {
      ret = (uint64_t)(int64_t)linux_helper_unix_socket((int)regs->rcx,
                                                        (int)regs->rdx);
    } else {
      ret = lwip_socket((int)regs->rbx, (int)regs->rcx, (int)regs->rdx);
    }
    break;

  case SYS_BIND:
    if (is_user_range((const void *)regs->rcx, (uint32_t)regs->rdx)) {
      if (linux_helper_is_unix_sock((int)regs->rbx))
        ret = (uint64_t)(int64_t)linux_helper_unix_bind(
            (int)regs->rbx, (const void *)regs->rcx, (uint32_t)regs->rdx);
      else
        ret = lwip_bind((int)regs->rbx, (const void *)regs->rcx,
                        (uint32_t)regs->rdx);
    } else {
      ret = -1;
    }
    break;

  case SYS_CONNECT:
    if (is_user_range((const void *)regs->rcx, (uint32_t)regs->rdx)) {
      if (linux_helper_is_unix_sock((int)regs->rbx))
        ret = (uint64_t)(int64_t)linux_helper_unix_connect(
            (int)regs->rbx, (const void *)regs->rcx, (uint32_t)regs->rdx);
      else
        ret = lwip_connect((int)regs->rbx, (const void *)regs->rcx,
                           (uint32_t)regs->rdx);
    } else {
      ret = -1;
    }
    break;

  case SYS_LISTEN:
    ret = lwip_listen((int)regs->rbx, (int)regs->rcx);
    break;

  case SYS_ACCEPT: {
    void *addr = (void *)regs->rcx;
    uint32_t *addrlen = (uint32_t *)regs->rdx;
    if (addr && addrlen) {
      if (!is_user_range(addrlen, sizeof(uint32_t)) ||
          !is_user_range(addr, *addrlen)) {
        ret = -1;
        break;
      }
    }
    ret = lwip_accept((int)regs->rbx, addr, addrlen);
    break;
  }

  case SYS_SEND:
    if (is_user_range((const void *)regs->rcx, (size_t)regs->rdx))
      ret = lwip_send((int)regs->rbx, (const void *)regs->rcx,
                      (size_t)regs->rdx, (int)regs->rsi);
    else
      ret = -1;
    break;

  case SYS_RECV:
    if (is_user_write_range((void *)regs->rcx, (size_t)regs->rdx))
      ret = lwip_recv((int)regs->rbx, (void *)regs->rcx, (size_t)regs->rdx,
                      (int)regs->rsi);
    else
      ret = -1;
    break;

  case SYS_SENDTO: {
    const void *to = (const void *)regs->rdi;
    uint32_t tolen = (uint32_t)regs->r8;
    if (is_user_range((const void *)regs->rcx, (size_t)regs->rdx) &&
        (!to || is_user_range(to, tolen)))
      ret = lwip_sendto((int)regs->rbx, (const void *)regs->rcx,
                        (size_t)regs->rdx, (int)regs->rsi, to, tolen);
    else
      ret = -1;
    break;
  }

  case SYS_RECVFROM: {
    void *from = (void *)regs->rdi;
    uint32_t *fromlen = (uint32_t *)regs->r8;
    if (is_user_write_range((void *)regs->rcx, (size_t)regs->rdx) &&
        (!from || (is_user_write_range(fromlen, sizeof(uint32_t)) &&
                   is_user_write_range(from, *fromlen))))
      ret = lwip_recvfrom((int)regs->rbx, (void *)regs->rcx, (size_t)regs->rdx,
                          (int)regs->rsi, from, fromlen);
    else
      ret = -1;
    break;
  }

  case SYS_SHUTDOWN:
    ret = lwip_shutdown((int)regs->rbx, (int)regs->rcx);
    break;

  case SYS_SETSOCKOPT: {
    int level = (int)regs->rcx;
    int optname = (int)regs->rdx;
    if (level == 1) { // Linux SOL_SOCKET -> lwIP SOL_SOCKET
      level = 0xFFF;
      switch (optname) {
      case 1:
        optname = 0x0001;
        break; // SO_DEBUG
      case 2:
        optname = 0x0004;
        break; // SO_REUSEADDR
      case 3:
        optname = 0x1008;
        break; // SO_TYPE
      case 4:
        optname = 0x1007;
        break; // SO_ERROR
      case 5:
        optname = 0x0010;
        break; // SO_DONTROUTE
      case 6:
        optname = 0x0020;
        break; // SO_BROADCAST
      case 7:
        optname = 0x1001;
        break; // SO_SNDBUF
      case 8:
        optname = 0x1002;
        break; // SO_RCVBUF
      case 9:
        optname = 0x0008;
        break; // SO_KEEPALIVE
      case 10:
        optname = 0x0100;
        break; // SO_OOBINLINE
      case 11:
        optname = 0x100a;
        break; // SO_NO_CHECK
      case 13:
        optname = 0x0080;
        break; // SO_LINGER
      case 15:
        optname = 0x0200;
        break; // SO_REUSEPORT
      case 20:
        optname = 0x1006;
        break; // SO_RCVTIMEO
      case 21:
        optname = 0x1005;
        break; // SO_SNDTIMEO
      default:
        break;
      }
    }
    if (is_user_range((const void *)regs->rsi, (uint32_t)regs->rdi))
      ret = lwip_setsockopt((int)regs->rbx, level, optname,
                            (const void *)regs->rsi, (uint32_t)regs->rdi);
    else
      ret = -1;
    break;
  }

  case SYS_GETSOCKOPT: {
    int level = (int)regs->rcx;
    int optname = (int)regs->rdx;
    if (level == 1) { // Linux SOL_SOCKET -> lwIP SOL_SOCKET
      level = 0xFFF;
      switch (optname) {
      case 1:
        optname = 0x0001;
        break; // SO_DEBUG
      case 2:
        optname = 0x0004;
        break; // SO_REUSEADDR
      case 3:
        optname = 0x1008;
        break; // SO_TYPE
      case 4:
        optname = 0x1007;
        break; // SO_ERROR
      case 5:
        optname = 0x0010;
        break; // SO_DONTROUTE
      case 6:
        optname = 0x0020;
        break; // SO_BROADCAST
      case 7:
        optname = 0x1001;
        break; // SO_SNDBUF
      case 8:
        optname = 0x1002;
        break; // SO_RCVBUF
      case 9:
        optname = 0x0008;
        break; // SO_KEEPALIVE
      case 10:
        optname = 0x0100;
        break; // SO_OOBINLINE
      case 11:
        optname = 0x100a;
        break; // SO_NO_CHECK
      case 13:
        optname = 0x0080;
        break; // SO_LINGER
      case 15:
        optname = 0x0200;
        break; // SO_REUSEPORT
      case 20:
        optname = 0x1006;
        break; // SO_RCVTIMEO
      case 21:
        optname = 0x1005;
        break; // SO_SNDTIMEO
      default:
        break;
      }
    }
    uint32_t *optlen = (uint32_t *)regs->rdi;
    if (is_user_range(optlen, sizeof(uint32_t)) &&
        is_user_range((void *)regs->rsi, *optlen))
      ret = lwip_getsockopt((int)regs->rbx, level, optname, (void *)regs->rsi,
                            optlen);
    else
      ret = -1;
    break;
  }

  case SYS_GETSOCKNAME: {
    uint32_t *addrlen = (uint32_t *)regs->rdx;
    if (is_user_range(addrlen, sizeof(uint32_t)) &&
        is_user_range((void *)regs->rcx, *addrlen))
      ret = lwip_getsockname((int)regs->rbx, (void *)regs->rcx, addrlen);
    else
      ret = -1;
    break;
  }

  case SYS_GETPEERNAME: {
    uint32_t *addrlen = (uint32_t *)regs->rdx;
    if (is_user_range(addrlen, sizeof(uint32_t)) &&
        is_user_range((void *)regs->rcx, *addrlen))
      ret = lwip_getpeername((int)regs->rbx, (void *)regs->rcx, addrlen);
    else
      ret = -1;
    break;
  }

  case SYS_DNS_RESOLVE:
    if (is_user_string((const char *)regs->rbx))
      ret = (uint64_t)dns_resolve((const char *)regs->rbx);
    else
      ret = 0;
    break;

  case SYS_SELECT: {
    void *rfds = (void *)regs->rcx;
    void *wfds = (void *)regs->rdx;
    void *efds = (void *)regs->rsi;
    void *to = (void *)regs->rdi;
    if ((rfds && !is_user_write_range(rfds, 16)) ||
        (wfds && !is_user_write_range(wfds, 16)) ||
        (efds && !is_user_write_range(efds, 16)) ||
        (to && !is_user_range(to, 16))) {
      ret = -1;
      break;
    }
    ret = lwip_select((int)regs->rbx, rfds, wfds, efds, to);
    break;
  }

  case SYS_MEMFD_CREATE_NATIVE:
    if (is_user_string((const char *)regs->rbx)) {
      ret = (uint64_t)(int64_t)linux_helper_memfd_create(
          (const char *)regs->rbx, (unsigned int)regs->rcx);
    } else {
      ret = (uint64_t)-1;
    }
    break;

  case SYS_FTRUNCATE_NATIVE:
    ret = (uint64_t)(int64_t)linux_helper_memfd_truncate((int)regs->rbx,
                                                          (uint64_t)regs->rcx);
    break;

  case SYS_FCNTL_NATIVE: {
    int fd = (int)regs->rbx;
    int cmd = (int)regs->rcx;
    if (cmd == F_ADD_SEALS) {
      ret = (uint64_t)(int64_t)linux_helper_memfd_add_seals(
          fd, (unsigned int)regs->rdx);
    } else if (cmd == F_GET_SEALS) {
      ret = (uint64_t)(int64_t)linux_helper_memfd_get_seals(fd);
    } else {
      ret = (uint64_t)-22;
    }
    break;
  }

  case SYS_MMAP_MEMFD_NATIVE: {
    int fd = (int)regs->rbx;
    size_t len = (size_t)regs->rcx;
    uint32_t prot = (uint32_t)regs->rdx & (PROT_READ | PROT_WRITE | PROT_EXEC);
    uint64_t foff = regs->rsi;
    task_t *cur = get_current_task();
    if (!cur || !cur->pagedir || len == 0 || (foff & 0xFFFULL) != 0 ||
        !linux_helper_is_memfd(fd) ||
        ((prot & (PROT_WRITE | PROT_EXEC)) == (PROT_WRITE | PROT_EXEC))) {
      ret = (uint64_t)-1;
      break;
    }
    int seals = linux_helper_memfd_get_seals(fd);
    if ((prot & PROT_WRITE) && (seals & (F_SEAL_WRITE | F_SEAL_FUTURE_WRITE))) {
      ret = (uint64_t)-1;
      break;
    }
    size_t pages = (len + 4095U) >> 12;
    uint64_t vaddr = vm_find_free_addr(cur, 0x48000000ULL);
    uint32_t pflags = ((prot & PROT_WRITE) ? 0x2 : 0) |
                      ((prot & PROT_EXEC) ? 0x4 : 0) | PAGING_FLAG_SHARED;
    uint32_t base_pg = (uint32_t)(foff >> 12);
    int fail = 0;
    for (size_t i = 0; i < pages; i++) {
      uint64_t phys = linux_helper_memfd_map_page(fd, base_pg + (uint32_t)i, 1);
      if (!phys) {
        if (i > 0) vm_unmap_range(cur->pagedir, vaddr, i * 4096ULL);
        fail = 1;
        break;
      }
      paging_map_user_page(cur->pagedir, vaddr + i * 4096ULL, phys, pflags);
    }
    if (fail || vm_region_add_shared(cur, vaddr, pages * 4096ULL,
                                     prot & 0x7, fd, foff) != 0) {
      if (!fail) vm_unmap_range(cur->pagedir, vaddr, pages * 4096ULL);
      ret = (uint64_t)-1;
    } else {
      ret = vaddr;
    }
    break;
  }

  default:
    print_serial("SYSCALL: Unknown call.\n");
    ret = -1;
  }

  if (syscall_trace_enabled) {
    char buf[16];
    extern void k_itoa(int, char *);
    print_serial("SYSCALL RET: ");
    k_itoa(ret, buf);
    print_serial(buf);
    print_serial("\n");
  }

  regs->rax = ret;
  do_signal(regs);
  return (uint64_t)regs;
}

void syscall_init() {
  register_interrupt_handler(0x80, syscall_handler);
  arch_syscall_init();
}

// MSR-based syscall/sysret setup
#define IA32_STAR 0xC0000081
#define IA32_LSTAR 0xC0000082
#define IA32_CSTAR 0xC0000083
#define IA32_SF_MASK 0xC0000084

extern void syscall_entry_asm(void);

void arch_syscall_init(void) {
  // Enable System Call Enable (SCE) bit in EFER MSR
  uint32_t efer_lo, efer_hi;
  __asm__ volatile("rdmsr" : "=a"(efer_lo), "=d"(efer_hi) : "c"(0xC0000080));
  efer_lo |= 1; // SCE
  __asm__ volatile("wrmsr" : : "a"(efer_lo), "d"(efer_hi), "c"(0xC0000080));

  uint64_t star = 0;
  // STAR[47:32] = sysret CS (must be kernel CS + 0, user CS = kernel CS + 16)
  // STAR[31:0]  = syscall CS (kernel CS) -> This is wrong, it's 32-bit EIP.
  // We MUST leave STAR[31:0] as 0 to avoid #GP on some CPUs/Hypervisors.
  // Kernel CS=0x08, User CS=0x1B (requires STAR[63:48]=0x000B, wait!)
  // In x86_64, SYSRET CS = STAR[63:48] + 16. If User CS=0x1B, STAR[63:48] MUST
  // BE 0x000B. Let's set STAR[63:48] = 0x000B (SYSRET CS), STAR[47:32] = 0x0008
  // (SYSCALL CS).
  star = (0x000B0008ULL << 32);

  __asm__ volatile("wrmsr"
                   :
                   : "c"(IA32_STAR), "a"((uint32_t)star),
                     "d"((uint32_t)(star >> 32)));

  uint64_t lstar = (uint64_t)syscall_entry_asm;
  __asm__ volatile("wrmsr"
                   :
                   : "c"(IA32_LSTAR), "a"((uint32_t)lstar),
                     "d"((uint32_t)(lstar >> 32)));

  // Mask TF (0x100), IF (0x200), DF (0x400), IOPL (0x3000), NT (0x4000), AC (0x40000)
  // on syscall entry (imitate Linux MSR_SYSCALL_MASK).
  uint64_t sf_mask = 0x47700ULL;
  __asm__ volatile("wrmsr"
                   :
                   : "c"(IA32_SF_MASK), "a"((uint32_t)sf_mask),
                     "d"((uint32_t)(sf_mask >> 32)));

  print_serial("SYSCALL: Fast syscall/sysret enabled (MSR).\n");
}

// ========================================================================
// C helper functions called by the Rust linux_compat module via extern "C"
// ========================================================================

uint64_t linux_helper_get_pid(void) {
  task_t *t = get_current_task();
  if (t && t->is_thread && t->tgid > 0)
    return t->tgid;
  return t ? t->id : 0;
}

uint64_t linux_helper_get_tid(void) {
  task_t *t = get_current_task();
  return t ? t->id : 0;
}

uint64_t linux_helper_get_uid(void) { return get_current_task()->uid; }

uint64_t linux_helper_get_gid(void) { return get_current_task()->gid; }

static inline task_t *linux_get_tg_leader(task_t *t) {
  if (!t)
    return NULL;
  if (t->is_thread && t->tgid > 0) {
    task_t *leader = get_task_by_pid(t->tgid);
    if (leader)
      return leader;
  }
  return t;
}

uint64_t linux_helper_get_brk(void) {
  task_t *t = linux_get_tg_leader(get_current_task());
  return t ? t->linux_brk_end : 0;
}

void linux_helper_set_brk(uint64_t brk) {
  task_t *curr = get_current_task();
  if (curr)
    curr->linux_brk_end = brk;
  task_t *leader = linux_get_tg_leader(curr);
  if (leader)
    leader->linux_brk_end = brk;
}

void linux_helper_exit(int status) {
  extern void exit(int exit_code);
  exit(status);
}

void *linux_helper_get_pagedir(void) {
  return (void *)get_current_task()->pagedir;
}

uint64_t linux_helper_get_fs_base(void) {
  task_t *t = get_current_task();
  return t ? t->fs_base : 0;
}

void linux_helper_set_fs_base(uint64_t base) {
  get_current_task()->fs_base = base;
  wrmsr(0xC0000100, base);
}

void linux_helper_set_clear_tid(uint64_t addr) {
  task_t *t = get_current_task();
  if (t)
    t->clear_child_tid = addr;
}

int linux_helper_get_errno(void) {
  extern int errno;
  return errno;
}

void linux_helper_yield(void) { __asm__ volatile("int $49"); }

int64_t linux_helper_clone_thread(void *regs, uint64_t flags,
                                  uint64_t child_stack, uint64_t parent_tid,
                                  uint64_t child_tid, uint64_t child_tls) {
  extern int task_clone_thread(registers_t * regs, uint64_t flags,
                               uint64_t child_stack, uint64_t ptid,
                               uint64_t ctid, uint64_t new_tls);
  return task_clone_thread((registers_t *)regs, flags, child_stack, parent_tid,
                           child_tid, child_tls);
}

int64_t linux_helper_fork(void *regs) {
  return (int64_t)task_fork((registers_t *)regs);
}

int64_t linux_helper_execve(void *regs, const char *path, char *const argv[],
                            char *const envp[]) {
  return (int64_t)task_execve(path, argv, envp, (registers_t *)regs);
}

int64_t linux_helper_wait4(int pid, int *wstatus, int options) {
  int r = task_waitpid(pid, wstatus, options);
  return (r == -1) ? -10 : (int64_t)r; // Translate -1 to -ECHILD (-10)
}

int64_t linux_helper_futex(uint64_t uaddr, int op, uint32_t val,
                           uint64_t timeout, uint64_t uaddr2, uint32_t val3) {
  extern int64_t sys_futex(uint64_t uaddr, int op, uint32_t val,
                           uint64_t timeout, uint64_t uaddr2, uint32_t val3);
  return sys_futex(uaddr, op, val, timeout, uaddr2, val3);
}

int64_t linux_helper_set_robust_list(uint64_t head, uint64_t len) {
  extern int64_t sys_set_robust_list(uint64_t head, uint64_t len);
  return sys_set_robust_list(head, len);
}

int64_t linux_helper_get_robust_list(int pid, uint64_t head_ptr, uint64_t len_ptr) {
  extern int64_t sys_get_robust_list(int pid, uint64_t head_ptr, uint64_t len_ptr);
  return sys_get_robust_list(pid, head_ptr, len_ptr);
}

void linux_helper_get_cwd(char *buf, int max_len) {
  task_t *t = get_current_task();
  int i = 0;
  while (t->cwd[i] && i < max_len - 1) {
    buf[i] = t->cwd[i];
    i++;
  }
  buf[i] = '\0';
}

void linux_helper_set_cwd(const char *buf) {
  task_t *t = get_current_task();
  int i = 0;
  while (buf[i] && i < 255) {
    t->cwd[i] = buf[i];
    i++;
  }
  t->cwd[i] = '\0';
}

uint64_t linux_helper_get_mmap(void) {
  task_t *t = linux_get_tg_leader(get_current_task());
  if (!t)
    return 0x20000000;
  if (t->linux_mmap_end == 0) {
    t->linux_mmap_end = 0x20000000;
  }
  return t->linux_mmap_end;
}

void linux_helper_set_mmap(uint64_t mmap_addr) {
  task_t *curr = get_current_task();
  if (curr)
    curr->linux_mmap_end = mmap_addr;
  task_t *leader = linux_get_tg_leader(curr);
  if (leader)
    leader->linux_mmap_end = mmap_addr;
}

uint32_t linux_helper_frame_alloc(void) { return frame_alloc(); }

void linux_helper_frame_free(uint32_t phys) { frame_free(phys); }

int linux_helper_mprotect(uint64_t addr, uint64_t len, int prot) {
  task_t *t = get_current_task();
  if (!t || !t->pagedir || len == 0)
    return -1;
  uint64_t start = addr & ~0xFFFULL;
  uint64_t aligned_len = ((addr + len + 4095ULL) & ~0xFFFULL) - start;
  // vm_region_protect handles both VMA splitting and page table updates
  return vm_region_protect(t, start, aligned_len, prot);
}

int linux_helper_munmap(uint64_t addr, uint64_t len) {
  task_t *t = get_current_task();
  if (!t || !t->pagedir || len == 0)
    return -1;
  uint64_t start = addr & ~0xFFFULL;
  uint64_t end = (addr + len + 4095ULL) & ~0xFFFULL;
  uint64_t aligned_len = end - start;
  if (vm_region_remove_range(t, start, aligned_len) != 0) {
    return -1;
  }
  vm_unmap_range(t->pagedir, start, aligned_len);
  return 0;
}

int linux_helper_madvise(uint64_t addr, uint64_t len, int advice) {
  task_t *t = get_current_task();
  if (!t || !t->pagedir)
    return -1;
  return vm_madvise(t, addr, len, advice);
}

int linux_helper_vm_region_add(uint64_t start, uint64_t len, uint32_t perms) {
  task_t *t = get_current_task();
  if (!t)
    return -1;
  return vm_region_add(t, start, len, perms);
}

int linux_helper_vm_region_add_shared(uint64_t start, uint64_t len,
                                      uint32_t perms, int fd, uint64_t foff) {
  task_t *t = get_current_task();
  if (!t)
    return -1;
  return vm_region_add_shared(t, start, len, perms, fd, foff);
}

int linux_helper_mseal(uint64_t addr, uint64_t len, uint64_t flags) {
  if (flags != 0) return -22; // -EINVAL
  if ((addr & 0xFFFULL) != 0) return -22;
  if (len == 0) return 0;
  task_t *t = get_current_task();
  if (!t) return -1;
  uint64_t aligned_len = (len + 4095ULL) & ~0xFFFULL;
  if (addr + aligned_len < addr) return -12;
  return vm_region_seal(t, addr, aligned_len);
}

int64_t linux_helper_sandbox_eval_linux(const void *regs_ptr) {
  task_t *t = get_current_task();
  return task_sandbox_eval_linux(t, (registers_t *)regs_ptr);
}

// Linux prctl / seccomp constants
#define PR_GET_SECCOMP       21
#define PR_SET_SECCOMP       22
#define PR_SET_NO_NEW_PRIVS  38
#define PR_GET_NO_NEW_PRIVS  39

#define SECCOMP_SET_MODE_STRICT    0
#define SECCOMP_SET_MODE_FILTER    1 // Linux cBPF sock_fprog argument filter
#define SECCOMP_SET_MODE_ALLOWMASK 2 // Fast 512-bit syscall bitmask profile

typedef struct {
  uint16_t len;
  uint16_t pad[3];
  uint64_t filter;
} __attribute__((packed)) linux_sock_fprog_t;

static void seccomp_enable_strict(task_t *t) {
  uint64_t mask[8];
  memset(mask, 0, sizeof(mask));
  // Strict mode allows read(0), write(1), rt_sigreturn(15), exit(60), exit_group(231)
  mask[0] |= (1ULL << 0) | (1ULL << 1) | (1ULL << 15) | (1ULL << 60);
  mask[231 >> 6] |= (1ULL << (231 & 63U));
  task_sandbox_enable(t, mask, 0);
}

int linux_helper_prctl(int option, uint64_t arg2, uint64_t arg3) {
  (void)arg3;
  task_t *t = get_current_task();
  if (!t) return -1;
  switch (option) {
  case PR_SET_NO_NEW_PRIVS:
    if (arg2 != 1) return -22; // -EINVAL
    t->sandbox_no_new_privs = 1;
    return 0;
  case PR_GET_NO_NEW_PRIVS:
    return t->sandbox_no_new_privs ? 1 : 0;
  case PR_GET_SECCOMP:
    return t->sandbox_enabled ? 2 : 0;
  case PR_SET_SECCOMP:
    if (arg2 == 1 /* SECCOMP_MODE_STRICT */) {
      seccomp_enable_strict(t);
      return 0;
    }
    return -22;
  default:
    return 0; // Benign no-op for unsupported non-security prctl queries
  }
}

int linux_helper_seccomp(uint32_t op, uint32_t flags, const void *args_ptr) {
  if (flags != 0) return -22;
  task_t *t = get_current_task();
  if (!t) return -1;
  if (op == SECCOMP_SET_MODE_STRICT) {
    seccomp_enable_strict(t);
    return 0;
  }
  if (op == SECCOMP_SET_MODE_FILTER) {
    if (!t->sandbox_no_new_privs) return -13; // -EACCES without PR_SET_NO_NEW_PRIVS
    if (!args_ptr || !is_user_range(args_ptr, sizeof(linux_sock_fprog_t))) return -14;
    const linux_sock_fprog_t *fp = (const linux_sock_fprog_t *)args_ptr;
    if (fp->len == 0 || fp->len > SECCOMP_MAX_BPF_INSNS) return -22;
    size_t bytes = (size_t)fp->len * sizeof(seccomp_bpf_insn_t);
    if (!fp->filter || !is_user_range((const void *)fp->filter, bytes)) return -14;
    return task_sandbox_attach_cbpf(t, (const seccomp_bpf_insn_t *)fp->filter, fp->len);
  }
  if (op == SECCOMP_SET_MODE_ALLOWMASK) {
    if (!t->sandbox_no_new_privs) return -13; // -EACCES without PR_SET_NO_NEW_PRIVS
    if (!args_ptr || !is_user_range(args_ptr, sizeof(uint64_t) * 8)) return -14;
    return task_sandbox_enable(t, (const uint64_t *)args_ptr, 0);
  }
  return -22;
}

// ── Eventfd & Pipe2 Helpers ───────────────────────────────────────────────
#define EFD_SEMAPHORE 0x00000001
#define EFD_NONBLOCK 0x00000800
#define EFD_CLOEXEC 0x00080000

typedef struct {
  uint64_t counter;
  uint32_t flags;
  spinlock_irq_t lock;
  wait_queue_t readers;
  wait_queue_t writers;
} eventfd_state_t;

static int eventfd_read(vfs_inode_t *inode, file_handle_t *file,
                        uint32_t offset, uint32_t size, uint8_t *buffer) {
  (void)offset;
  (void)file;
  if (size < 8)
    return -22; // -EINVAL
  eventfd_state_t *s = (eventfd_state_t *)inode->fs_data;
  if (!s)
    return -9; // -EBADF

  while (1) {
    spinlock_irq_acquire(&s->lock);
    if (s->counter > 0) {
      uint64_t val;
      if (s->flags & EFD_SEMAPHORE) {
        val = 1;
        s->counter -= 1;
      } else {
        val = s->counter;
        s->counter = 0;
      }
      task_wake(&s->writers);
      spinlock_irq_release(&s->lock);
      memcpy(buffer, &val, 8);
      return 8;
    }
    if ((s->flags & EFD_NONBLOCK) || (file && (file->flags & EFD_NONBLOCK))) {
      spinlock_irq_release(&s->lock);
      return -11; // -EAGAIN
    }
    task_sleep_enqueue(&s->readers);
    spinlock_irq_release(&s->lock);
    __asm__ volatile("int $49"); // yield
  }
}

static int eventfd_write(vfs_inode_t *inode, file_handle_t *file,
                         uint32_t offset, uint32_t size,
                         const uint8_t *buffer) {
  (void)offset;
  (void)file;
  if (size < 8)
    return -22; // -EINVAL
  uint64_t val;
  memcpy(&val, buffer, 8);
  if (val == 0xFFFFFFFFFFFFFFFFULL)
    return -22; // -EINVAL

  eventfd_state_t *s = (eventfd_state_t *)inode->fs_data;
  if (!s)
    return -9; // -EBADF

  while (1) {
    spinlock_irq_acquire(&s->lock);
    if (0xFFFFFFFFFFFFFFFEULL - s->counter >= val) {
      s->counter += val;
      task_wake(&s->readers);
      spinlock_irq_release(&s->lock);
      return 8;
    }
    if ((s->flags & EFD_NONBLOCK) || (file && (file->flags & EFD_NONBLOCK))) {
      spinlock_irq_release(&s->lock);
      return -11; // -EAGAIN
    }
    task_sleep_enqueue(&s->writers);
    spinlock_irq_release(&s->lock);
    __asm__ volatile("int $49");
  }
}

static int eventfd_close(vfs_inode_t *inode, file_handle_t *file) {
  (void)file;
  eventfd_state_t *s = (eventfd_state_t *)inode->fs_data;
  if (s) {
    kfree(s);
    inode->fs_data = NULL;
  }
  kfree(inode);
  return 0;
}

static file_operations_t eventfd_file_ops = {eventfd_read, eventfd_write, 0,
                                             eventfd_close, 0};

int linux_helper_eventfd2(uint32_t initval, int flags) {
  eventfd_state_t *state = (eventfd_state_t *)kmalloc(sizeof(eventfd_state_t));
  if (!state)
    return -12; // -ENOMEM
  memset(state, 0, sizeof(eventfd_state_t));
  state->counter = initval;
  state->flags = flags;
  spinlock_irq_init(&state->lock);
  wait_queue_init(&state->readers);
  wait_queue_init(&state->writers);

  vfs_inode_t *inode = (vfs_inode_t *)kmalloc(sizeof(vfs_inode_t));
  if (!inode) {
    kfree(state);
    return -12;
  }
  memset(inode, 0, sizeof(vfs_inode_t));
  inode->mode = VFS_FILE | 0666;
  inode->refcount = 1;
  inode->fs_data = state;
  inode->f_ops = &eventfd_file_ops;

  vfs_dentry_t *dentry = (vfs_dentry_t *)kmalloc(sizeof(vfs_dentry_t));
  if (!dentry) {
    kfree(inode);
    kfree(state);
    return -12;
  }
  memset(dentry, 0, sizeof(vfs_dentry_t));
  strcpy(dentry->name, "eventfd");
  dentry->inode = inode;

  extern int vfs_open_node(vfs_dentry_t * node, int flags);
  int open_flags = 2; // O_RDWR
  if (flags & EFD_NONBLOCK)
    open_flags |= EFD_NONBLOCK;
  if (flags & 0x80000)
    open_flags |= 0x80000;
  int fd = vfs_open_node(dentry, open_flags);
  if (fd < 0) {
    kfree(dentry);
    kfree(inode);
    kfree(state);
    return -24; // -EMFILE
  }
  return fd;
}

int linux_helper_is_eventfd(int fd) {
  file_handle_t **table = get_current_fd_table();
  if (!table || fd < 0 || fd >= MAX_FD || !table[fd])
    return 0;
  vfs_dentry_t *d = table[fd]->dentry;
  if (!d || !d->inode || d->inode->f_ops != &eventfd_file_ops)
    return 0;
  return 1;
}

int linux_helper_eventfd_poll(int fd, int events) {
  file_handle_t **table = get_current_fd_table();
  if (!table || fd < 0 || fd >= MAX_FD || !table[fd])
    return 0;
  vfs_dentry_t *d = table[fd]->dentry;
  if (!d || !d->inode || d->inode->f_ops != &eventfd_file_ops)
    return 0;
  eventfd_state_t *s = (eventfd_state_t *)d->inode->fs_data;
  if (!s)
    return 0;

  int revents = 0;
  spinlock_irq_acquire(&s->lock);
  if ((events & 0x0001 /* POLLIN */) && s->counter > 0) {
    revents |= 0x0001;
  }
  if ((events & 0x0004 /* POLLOUT */) && s->counter < 0xFFFFFFFFFFFFFFFEULL) {
    revents |= 0x0004;
  }
  spinlock_irq_release(&s->lock);
  return revents;
}

int linux_helper_pipe2(int fds[2], int flags) {
  if (flags & ~(0x80000 | 0x800)) {
    return -22; // -EINVAL
  }
  extern int pipe(int fds[2]);
  int ret = pipe(fds);
  if (ret < 0)
    return ret;
  if (flags & 0x800) { // O_NONBLOCK
    vfs_set_file_flags(fds[0], 0x800);
    vfs_set_file_flags(fds[1], 0x800);
  }
  if (flags & 0x80000) { // O_CLOEXEC
    vfs_set_fd_flags(fds[0], 1);
    vfs_set_fd_flags(fds[1], 1);
  }
  return 0;
}

void task_sleep_ms(uint64_t ms) {
  if (ms == 0) {
    linux_helper_yield();
    return;
  }
  task_sleep_ns(ms * 1000000ULL, 0, 0);
}

int linux_helper_nanosleep(uint64_t duration_ns, int is_abstime,
                           uint64_t *rem_ns_out) {
  return task_sleep_ns(duration_ns, is_abstime, rem_ns_out);
}

// ======================== TIMERFD SUBSYSTEM ========================

#define TFD_CLOEXEC 0x00080000
#define TFD_NONBLOCK 0x00000800
#define TFD_TIMER_ABSTIME 1

// Clock IDs (Linux)
#define CLOCK_REALTIME 0
#define CLOCK_MONOTONIC 1
#define CLOCK_BOOTTIME 7
#define CLOCK_REALTIME_ALARM 8
#define CLOCK_BOOTTIME_ALARM 9

typedef struct {
  int64_t tv_sec;
  int64_t tv_nsec;
} linux_timespec_t;

typedef struct {
  linux_timespec_t it_interval; // Timer interval (0 = one-shot)
  linux_timespec_t it_value;    // Initial expiration
} linux_itimerspec_t;

typedef struct {
  spinlock_irq_t lock;
  int clockid;
  uint32_t flags;
  uint64_t
      expire_ms; // Absolute monotonic time of next expiration (0 = disarmed)
  uint64_t interval_ms; // Interval for repeating timer (0 = one-shot)
  uint64_t expirations; // Number of accumulated expirations not yet read
  wait_queue_t readers;
} timerfd_state_t;

// Convert a linux_timespec_t to milliseconds
static uint64_t timespec_to_ms(const linux_timespec_t *ts) {
  if (ts->tv_sec < 0)
    return 0;
  uint64_t ms = (uint64_t)ts->tv_sec * 1000;
  ms += (uint64_t)ts->tv_nsec / 1000000;
  return ms;
}

// Convert milliseconds to a linux_timespec_t
static void ms_to_timespec(uint64_t ms, linux_timespec_t *ts) {
  ts->tv_sec = (int64_t)(ms / 1000);
  ts->tv_nsec = (int64_t)((ms % 1000) * 1000000);
}

// Update expiration counter based on current time
static void timerfd_update_expirations(timerfd_state_t *s) {
  if (s->expire_ms == 0)
    return; // disarmed
  extern uint64_t get_timer_ms_hires(void);
  uint64_t now = get_timer_ms_hires();
  if (now < s->expire_ms)
    return; // not expired yet

  if (s->interval_ms > 0) {
    // Repeating timer: count how many intervals have elapsed
    uint64_t elapsed = now - s->expire_ms;
    uint64_t extra = elapsed / s->interval_ms;
    s->expirations += 1 + extra;
    s->expire_ms += (1 + extra) * s->interval_ms;
  } else {
    // One-shot timer
    s->expirations += 1;
    s->expire_ms = 0; // disarm
  }
}

static int timerfd_read(vfs_inode_t *inode, file_handle_t *file,
                        uint32_t offset, uint32_t size, uint8_t *buffer) {
  (void)offset;
  (void)file;
  if (size < 8)
    return -22; // -EINVAL
  timerfd_state_t *s = (timerfd_state_t *)inode->fs_data;
  if (!s)
    return -9; // -EBADF

  while (1) {
    spinlock_irq_acquire(&s->lock);
    timerfd_update_expirations(s);
    if (s->expirations > 0) {
      uint64_t val = s->expirations;
      s->expirations = 0;
      spinlock_irq_release(&s->lock);
      memcpy(buffer, &val, 8);
      return 8;
    }
    if ((s->flags & TFD_NONBLOCK) || (file && (file->flags & TFD_NONBLOCK))) {
      spinlock_irq_release(&s->lock);
      return -11; // -EAGAIN
    }
    // If timer is disarmed, block indefinitely until armed + expired
    task_sleep_enqueue(&s->readers);
    spinlock_irq_release(&s->lock);
    __asm__ volatile("int $49"); // yield
  }
}

static int timerfd_close(vfs_inode_t *inode, file_handle_t *file) {
  (void)file;
  timerfd_state_t *s = (timerfd_state_t *)inode->fs_data;
  if (s) {
    kfree(s);
    inode->fs_data = NULL;
  }
  kfree(inode);
  return 0;
}

static file_operations_t timerfd_file_ops = {
    timerfd_read,
    0, // no write
    0, // no open
    timerfd_close,
    0 // no readdir
};

int linux_helper_timerfd_create(int clockid, int flags) {
  // Validate clock ID
  if (clockid != CLOCK_REALTIME && clockid != CLOCK_MONOTONIC &&
      clockid != CLOCK_BOOTTIME && clockid != CLOCK_REALTIME_ALARM &&
      clockid != CLOCK_BOOTTIME_ALARM) {
    return -22; // -EINVAL
  }
  // Validate flags
  if (flags & ~(TFD_CLOEXEC | TFD_NONBLOCK)) {
    return -22; // -EINVAL
  }

  timerfd_state_t *state = (timerfd_state_t *)kmalloc(sizeof(timerfd_state_t));
  if (!state)
    return -12; // -ENOMEM
  memset(state, 0, sizeof(timerfd_state_t));
  state->clockid = clockid;
  state->flags = flags;
  spinlock_irq_init(&state->lock);
  wait_queue_init(&state->readers);

  vfs_inode_t *inode = (vfs_inode_t *)kmalloc(sizeof(vfs_inode_t));
  if (!inode) {
    kfree(state);
    return -12;
  }
  memset(inode, 0, sizeof(vfs_inode_t));
  inode->mode = VFS_FILE | 0666;
  inode->refcount = 1;
  inode->fs_data = state;
  inode->f_ops = &timerfd_file_ops;

  vfs_dentry_t *dentry = (vfs_dentry_t *)kmalloc(sizeof(vfs_dentry_t));
  if (!dentry) {
    kfree(inode);
    kfree(state);
    return -12;
  }
  memset(dentry, 0, sizeof(vfs_dentry_t));
  strcpy(dentry->name, "timerfd");
  dentry->inode = inode;

  extern int vfs_open_node(vfs_dentry_t * node, int flags);
  int open_flags = 0; // read only
  if (flags & TFD_NONBLOCK)
    open_flags |= TFD_NONBLOCK;
  if (flags & TFD_CLOEXEC)
    open_flags |= TFD_CLOEXEC;
  int fd = vfs_open_node(dentry, open_flags);
  if (fd < 0) {
    kfree(dentry);
    kfree(inode);
    kfree(state);
    return -24; // -EMFILE
  }
  return fd;
}

int linux_helper_is_timerfd(int fd) {
  file_handle_t **table = get_current_fd_table();
  if (!table || fd < 0 || fd >= MAX_FD || !table[fd])
    return 0;
  vfs_dentry_t *d = table[fd]->dentry;
  if (!d || !d->inode || d->inode->f_ops != &timerfd_file_ops)
    return 0;
  return 1;
}

int linux_helper_timerfd_settime(int fd, int tfd_flags,
                                 const void *new_value_ptr,
                                 void *old_value_ptr) {
  file_handle_t **table = get_current_fd_table();
  if (!table || fd < 0 || fd >= MAX_FD || !table[fd])
    return -9; // -EBADF
  vfs_dentry_t *d = table[fd]->dentry;
  if (!d || !d->inode || d->inode->f_ops != &timerfd_file_ops)
    return -22;
  timerfd_state_t *s = (timerfd_state_t *)d->inode->fs_data;
  if (!s)
    return -22;

  const linux_itimerspec_t *new_value =
      (const linux_itimerspec_t *)new_value_ptr;
  linux_itimerspec_t *old_value = (linux_itimerspec_t *)old_value_ptr;

  spinlock_irq_acquire(&s->lock);

  // Save old value if requested
  if (old_value) {
    extern uint64_t get_timer_ms_hires(void);
    uint64_t now = get_timer_ms_hires();
    if (s->expire_ms > 0 && s->expire_ms > now) {
      ms_to_timespec(s->expire_ms - now, &old_value->it_value);
    } else {
      old_value->it_value.tv_sec = 0;
      old_value->it_value.tv_nsec = 0;
    }
    ms_to_timespec(s->interval_ms, &old_value->it_interval);
  }

  // Set new timer value
  uint64_t value_ms = timespec_to_ms(&new_value->it_value);
  uint64_t interval_ms = timespec_to_ms(&new_value->it_interval);

  s->interval_ms = interval_ms;
  s->expirations = 0; // reset expiration counter on re-arm

  if (value_ms == 0) {
    // Disarm the timer
    s->expire_ms = 0;
  } else {
    extern uint64_t get_timer_ms_hires(void);
    uint64_t now = get_timer_ms_hires();
    if (tfd_flags & TFD_TIMER_ABSTIME) {
      // Absolute time — but we only have monotonic, so treat as monotonic
      // offset
      s->expire_ms = value_ms;
      if (s->expire_ms <= now) {
        // Already expired
        s->expirations = 1;
        if (interval_ms > 0) {
          s->expire_ms = now + interval_ms;
        } else {
          s->expire_ms = 0;
        }
      }
    } else {
      // Relative time
      s->expire_ms = now + value_ms;
    }
  }

  // Wake any blocked readers since the timer state changed
  task_wake(&s->readers);

  spinlock_irq_release(&s->lock);
  return 0;
}

int linux_helper_timerfd_gettime(int fd, void *curr_value_ptr) {
  file_handle_t **table = get_current_fd_table();
  if (!table || fd < 0 || fd >= MAX_FD || !table[fd])
    return -9; // -EBADF
  vfs_dentry_t *d = table[fd]->dentry;
  if (!d || !d->inode || d->inode->f_ops != &timerfd_file_ops)
    return -22;
  timerfd_state_t *s = (timerfd_state_t *)d->inode->fs_data;
  if (!s)
    return -22;

  linux_itimerspec_t *curr_value = (linux_itimerspec_t *)curr_value_ptr;

  spinlock_irq_acquire(&s->lock);
  extern uint64_t get_timer_ms_hires(void);
  uint64_t now = get_timer_ms_hires();
  if (s->expire_ms > 0 && s->expire_ms > now) {
    ms_to_timespec(s->expire_ms - now, &curr_value->it_value);
  } else {
    curr_value->it_value.tv_sec = 0;
    curr_value->it_value.tv_nsec = 0;
  }
  ms_to_timespec(s->interval_ms, &curr_value->it_interval);
  spinlock_irq_release(&s->lock);
  return 0;
}

int linux_helper_timerfd_poll(int fd, int events) {
  file_handle_t **table = get_current_fd_table();
  if (!table || fd < 0 || fd >= MAX_FD || !table[fd])
    return 0;
  vfs_dentry_t *d = table[fd]->dentry;
  if (!d || !d->inode || d->inode->f_ops != &timerfd_file_ops)
    return 0;
  timerfd_state_t *s = (timerfd_state_t *)d->inode->fs_data;
  if (!s)
    return 0;

  int revents = 0;
  spinlock_irq_acquire(&s->lock);
  timerfd_update_expirations(s);
  if ((events & 0x0001 /* POLLIN */) && s->expirations > 0) {
    revents |= 0x0001; // POLLIN
  }
  spinlock_irq_release(&s->lock);
  return revents;
}

// ======================== EPOLL SUBSYSTEM ========================

#define MAX_EPOLL_ITEMS 128

typedef struct {
  int fd;
  uint32_t events;
  uint64_t data;
  int active;
  int oneshot_triggered;
} epoll_item_t;

typedef struct {
  spinlock_irq_t lock;
  int count;
  epoll_item_t items[MAX_EPOLL_ITEMS];
} epoll_state_t;

static int epoll_close(vfs_inode_t *inode, file_handle_t *file) {
  (void)file;
  if (!inode)
    return -1;
  epoll_state_t *s = (epoll_state_t *)inode->fs_data;
  if (s) {
    kfree(s);
    inode->fs_data = NULL;
  }
  kfree(inode);
  return 0;
}

static file_operations_t epoll_file_ops = {0, 0, 0, epoll_close, 0};

int linux_helper_is_epoll(int fd) {
  file_handle_t **table = get_current_fd_table();
  if (!table || fd < 0 || fd >= MAX_FD || !table[fd])
    return 0;
  vfs_dentry_t *d = table[fd]->dentry;
  if (!d || !d->inode || d->inode->f_ops != &epoll_file_ops)
    return 0;
  return 1;
}

int linux_helper_epoll_create1(int flags) {
  if (flags & ~0x80000) {
    return -22; // -EINVAL
  }
  epoll_state_t *state = (epoll_state_t *)kmalloc(sizeof(epoll_state_t));
  if (!state)
    return -12; // -ENOMEM
  memset(state, 0, sizeof(epoll_state_t));
  spinlock_irq_init(&state->lock);

  vfs_inode_t *inode = (vfs_inode_t *)kmalloc(sizeof(vfs_inode_t));
  if (!inode) {
    kfree(state);
    return -12;
  }
  memset(inode, 0, sizeof(vfs_inode_t));
  inode->mode = VFS_FILE | 0666;
  inode->refcount = 1;
  inode->fs_data = state;
  inode->f_ops = &epoll_file_ops;

  vfs_dentry_t *dentry = (vfs_dentry_t *)kmalloc(sizeof(vfs_dentry_t));
  if (!dentry) {
    kfree(inode);
    kfree(state);
    return -12;
  }
  memset(dentry, 0, sizeof(vfs_dentry_t));
  strcpy(dentry->name, "epoll");
  dentry->inode = inode;

  extern int vfs_open_node(vfs_dentry_t * node, int flags);
  int open_flags = 2; // O_RDWR
  if (flags & 0x80000)
    open_flags |= 0x80000;
  int fd = vfs_open_node(dentry, open_flags);
  if (fd < 0) {
    kfree(dentry);
    kfree(inode);
    kfree(state);
    return -24; // -EMFILE
  }
  return fd;
}

int linux_helper_epoll_ctl(int epfd, int op, int fd, uint32_t events,
                           uint64_t data) {
  if (epfd == fd)
    return -22; // -EINVAL
  file_handle_t **table = get_current_fd_table();
  if (!table || epfd < 0 || epfd >= MAX_FD || !table[epfd])
    return -9; // -EBADF
  vfs_dentry_t *d = table[epfd]->dentry;
  if (!d || !d->inode || d->inode->f_ops != &epoll_file_ops)
    return -22; // -EINVAL
  epoll_state_t *s = (epoll_state_t *)d->inode->fs_data;
  if (!s)
    return -22;

  if (fd < 0)
    return -9;
  if (fd < 512 && (fd >= MAX_FD || !table[fd]))
    return -9;

  spinlock_irq_acquire(&s->lock);

  int existing_idx = -1;
  int free_idx = -1;
  for (int i = 0; i < MAX_EPOLL_ITEMS; i++) {
    if (s->items[i].active) {
      if (s->items[i].fd == fd) {
        existing_idx = i;
        break;
      }
    } else if (free_idx == -1) {
      free_idx = i;
    }
  }

  int ret = 0;
  if (op == 1 /* EPOLL_CTL_ADD */) {
    if (existing_idx != -1) {
      ret = -17; // -EEXIST
    } else if (free_idx == -1) {
      ret = -12; // -ENOMEM
    } else {
      s->items[free_idx].fd = fd;
      s->items[free_idx].events = events;
      s->items[free_idx].data = data;
      s->items[free_idx].active = 1;
      s->items[free_idx].oneshot_triggered = 0;
      s->count++;
      ret = 0;
    }
  } else if (op == 2 /* EPOLL_CTL_DEL */) {
    if (existing_idx == -1) {
      ret = -2; // -ENOENT
    } else {
      s->items[existing_idx].active = 0;
      s->items[existing_idx].fd = -1;
      s->count--;
      ret = 0;
    }
  } else if (op == 3 /* EPOLL_CTL_MOD */) {
    if (existing_idx == -1) {
      ret = -2; // -ENOENT
    } else {
      s->items[existing_idx].events = events;
      s->items[existing_idx].data = data;
      s->items[existing_idx].oneshot_triggered = 0;
      ret = 0;
    }
  } else {
    ret = -22; // -EINVAL
  }

  spinlock_irq_release(&s->lock);
  return ret;
}

uint32_t linux_helper_fd_poll_events(int fd, uint32_t req_events) {
  if (fd < 0)
    return 0x0020; // POLLNVAL

  // 1. lwIP socket (fd >= 512)
  if (fd >= 512) {
    extern int lwip_poll(void *fds, uint32_t nfds, int timeout);
    struct {
      int32_t fd;
      int16_t events;
      int16_t revents;
    } pfd;
    pfd.fd = fd;
    pfd.events = 0;
    if (req_events & 0x0001)
      pfd.events |= 0x0001; // POLLIN
    if (req_events & 0x0004)
      pfd.events |= 0x0002; // LWIP_POLLOUT
    if (req_events & 0x0002)
      pfd.events |= 0x0040; // POLLPRI
    pfd.revents = 0;

    lwip_poll(&pfd, 1, 0); // Non-blocking check

    uint32_t rev = 0;
    if (pfd.revents & 0x0001)
      rev |= 0x0001; // POLLIN
    if (pfd.revents & 0x0002)
      rev |= 0x0004; // POLLOUT
    if (pfd.revents & 0x0004)
      rev |= 0x0008; // POLLERR
    if (pfd.revents & 0x0200)
      rev |= 0x0010; // POLLHUP
    if (pfd.revents & 0x0008)
      rev |= 0x0020; // POLLNVAL
    return rev;
  }

  // 2. eventfd
  if (linux_helper_is_eventfd(fd)) {
    return (uint32_t)linux_helper_eventfd_poll(fd, req_events);
  }

  // 2b. timerfd
  if (linux_helper_is_timerfd(fd)) {
    return (uint32_t)linux_helper_timerfd_poll(fd, req_events);
  }

  // 2c. unix socket (AF_UNIX)
  extern int linux_helper_is_unix_sock(int fd);
  extern int linux_helper_unix_sock_poll(int fd, int events);
  if (linux_helper_is_unix_sock(fd)) {
    return (uint32_t)linux_helper_unix_sock_poll(fd, req_events);
  }

  file_handle_t **table = get_current_fd_table();
  if (!table || fd >= MAX_FD || !table[fd]) {
    // Pseudo FDs
    if (fd == 1000 /* FD_TTY */) {
      extern int keyboard_has_char(void);
      uint32_t r = 0x0004; // POLLOUT
      if (keyboard_has_char())
        r |= 0x0001; // POLLIN
      return r & (req_events | 0x0008 | 0x0010);
    }
    if (fd == 1001 /* FD_NULL */ || fd == 1002 /* FD_URANDOM */ ||
        fd == 1003 /* FD_ZERO */) {
      return (0x0001 | 0x0004) & req_events;
    }
    return 0x0020; // POLLNVAL
  }

  vfs_dentry_t *d = table[fd]->dentry;
  if (!d || !d->inode)
    return 0x0020;

  // 3. Pipe
  extern int is_pipe_inode(vfs_inode_t * inode);
  extern int pipe_poll(vfs_inode_t * inode, int events);
  if (is_pipe_inode(d->inode)) {
    return (uint32_t)pipe_poll(d->inode, req_events);
  }

  // 4. Regular file / vfs node: always ready
  return (0x0001 | 0x0004 | 0x0040 | 0x0100) & req_events;
}

typedef struct __attribute__((packed)) {
  uint32_t events;
  uint64_t data;
} linux_epoll_event_t;

static wait_queue_t epoll_global_wq = {0, 0};

void epoll_wake_waiters(void) {
  task_wake(&epoll_global_wq);
}

int linux_helper_epoll_wait(int epfd, void *events_buf, int maxevents,
                            int timeout) {
  if (maxevents <= 0 || !events_buf)
    return -22; // -EINVAL

  file_handle_t **table = get_current_fd_table();
  if (!table || epfd < 0 || epfd >= MAX_FD || !table[epfd])
    return -9; // -EBADF
  vfs_dentry_t *d = table[epfd]->dentry;
  if (!d || !d->inode || d->inode->f_ops != &epoll_file_ops)
    return -22; // -EINVAL
  epoll_state_t *s = (epoll_state_t *)d->inode->fs_data;
  if (!s)
    return -22;

  linux_epoll_event_t *out = (linux_epoll_event_t *)events_buf;
  extern uint64_t get_timer_ms_hires(void);
  uint64_t start_ms = get_timer_ms_hires();

  while (1) {
    int ready_count = 0;
    spinlock_irq_acquire(&s->lock);

    for (int i = 0; i < MAX_EPOLL_ITEMS && ready_count < maxevents; i++) {
      if (!s->items[i].active || s->items[i].oneshot_triggered)
        continue;

      uint32_t rev =
          linux_helper_fd_poll_events(s->items[i].fd, s->items[i].events);
      if (rev != 0) {
        out[ready_count].events = rev;
        out[ready_count].data = s->items[i].data;
        ready_count++;

        if (s->items[i].events & 0x40000000 /* EPOLLONESHOT */) {
          s->items[i].oneshot_triggered = 1;
        }
      }
    }

    spinlock_irq_release(&s->lock);

    if (ready_count > 0) {
      return ready_count;
    }

    if (timeout == 0) {
      return 0; // Immediate non-blocking check
    }

    task_t *cur = get_current_task();
    if (cur) {
      extern int signal_has_interrupting_pending(task_t *t);
      if (signal_has_interrupting_pending(cur)) {
        return -4; // -EINTR
      }
    }

    uint64_t now_ms = get_timer_ms_hires();
    if (timeout > 0 && (int)(now_ms - start_ms) >= timeout) {
      return 0; // Timed out
    }

    // Sleep for a short slice
    uint64_t sleep_slice = 5;
    if (timeout > 0) {
      int remaining = timeout - (int)(now_ms - start_ms);
      if (remaining < 5)
        sleep_slice = (remaining > 0) ? (uint64_t)remaining : 1;
    }

    int has_lwip = 0;
    spinlock_irq_acquire(&s->lock);
    for (int i = 0; i < MAX_EPOLL_ITEMS; i++) {
      if (s->items[i].active && s->items[i].fd >= 512) {
        has_lwip = 1;
        break;
      }
    }
    spinlock_irq_release(&s->lock);

    if (has_lwip) {
      extern int lwip_poll(void *fds, uint32_t nfds, int timeout);
      lwip_poll(0, 0, (int)sleep_slice);
    } else {
      task_sleep_enqueue(&epoll_global_wq);
      task_sleep_ms(sleep_slice);
    }
  }
}

// ── Linux sigaltstack helper (Syscall 131) ──────────────────────────────────
int linux_helper_sigaltstack(const void *ss_ptr, void *oss_ptr,
                             uint64_t user_rsp) {
  task_t *cur = get_current_task();
  static linux_stack_t fallback_stack = {0, 2 /* SS_DISABLE */, 0, 0};

  uint64_t cur_sp = cur ? cur->sigaltstack_sp : fallback_stack.ss_sp;
  uint64_t cur_sz = cur ? cur->sigaltstack_size : fallback_stack.ss_size;
  int32_t cur_fl = cur ? cur->sigaltstack_flags : fallback_stack.ss_flags;

  if (oss_ptr) {
    if (!is_user_range(oss_ptr, sizeof(linux_stack_t))) {
      return -14; // -EFAULT
    }
    linux_stack_t oss;
    oss.ss_sp = cur_sp;
    oss.ss_size = cur_sz;
    oss.ss_flags = cur_fl;
    oss._pad = 0;
    if (cur_sp != 0 && user_rsp >= cur_sp && user_rsp < cur_sp + cur_sz) {
      oss.ss_flags |= 1; // SS_ONSTACK
    }
    memcpy(oss_ptr, &oss, sizeof(linux_stack_t));
  }

  if (ss_ptr) {
    if (!is_user_range(ss_ptr, sizeof(linux_stack_t))) {
      return -14; // -EFAULT
    }
    linux_stack_t ss;
    memcpy(&ss, ss_ptr, sizeof(linux_stack_t));

    // If currently executing on alternate stack, cannot disable or modify it
    if (cur_sp != 0 && user_rsp >= cur_sp && user_rsp < cur_sp + cur_sz) {
      return -1; // -EPERM
    }

    if (ss.ss_flags & 2) { // SS_DISABLE
      if (cur) {
        cur->sigaltstack_flags = 2; // SS_DISABLE
        cur->sigaltstack_sp = 0;
        cur->sigaltstack_size = 0;
      } else {
        fallback_stack.ss_flags = 2;
        fallback_stack.ss_sp = 0;
        fallback_stack.ss_size = 0;
      }
    } else {
      if (ss.ss_size < 2048) { // MINSIGSTKSZ
        return -12;            // -ENOMEM
      }
      if (cur) {
        cur->sigaltstack_sp = ss.ss_sp;
        cur->sigaltstack_size = ss.ss_size;
        cur->sigaltstack_flags = ss.ss_flags & ~1; // Clear SS_ONSTACK bit
      } else {
        fallback_stack.ss_sp = ss.ss_sp;
        fallback_stack.ss_size = ss.ss_size;
        fallback_stack.ss_flags = ss.ss_flags & ~1;
      }
    }
  }

  return 0;
}

void linux_helper_restore_fpu(const void *fpu_state) {
  if (!fpu_state)
    return;
  __asm__ volatile("fxrstor (%0)" : : "r"(fpu_state) : "memory");
}

void linux_helper_save_fpu(void *fpu_state) {
  if (!fpu_state)
    return;
  __asm__ volatile("fxsave (%0)" : : "r"(fpu_state) : "memory");
}
