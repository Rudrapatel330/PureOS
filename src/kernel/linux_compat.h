#ifndef LINUX_COMPAT_H
#define LINUX_COMPAT_H

#include <stdint.h>

// Rust-side Linux syscall dispatcher
// Called from syscall_handler when current task is a Linux process.
// Returns the (possibly updated) registers pointer.
uint64_t linux_syscall_handler(uint64_t *regs);

// C helper functions called by the Rust compat module via FFI
uint64_t linux_helper_get_pid(void);
uint64_t linux_helper_get_uid(void);
uint64_t linux_helper_get_gid(void);
uint64_t linux_helper_get_brk(void);
void     linux_helper_set_brk(uint64_t brk);
void     linux_helper_exit(int status);
uint64_t linux_helper_get_mmap(void);
void     linux_helper_set_mmap(uint64_t mmap_addr);
int      linux_helper_mprotect(uint64_t addr, uint64_t len, int prot);
int      linux_helper_munmap(uint64_t addr, uint64_t len);
int      linux_helper_madvise(uint64_t addr, uint64_t len, int advice);
int      linux_helper_vm_region_add(uint64_t start, uint64_t len, uint32_t perms);
uint32_t linux_helper_frame_alloc(void);
void     linux_helper_frame_free(uint32_t phys);
int      linux_helper_eventfd2(uint32_t initval, int flags);
int      linux_helper_is_eventfd(int fd);
int      linux_helper_eventfd_poll(int fd, int events);
int      linux_helper_pipe2(int fds[2], int flags);
int      linux_helper_epoll_create1(int flags);
int      linux_helper_epoll_ctl(int epfd, int op, int fd, uint32_t events, uint64_t data);
int      linux_helper_epoll_wait(int epfd, void *events_buf, int maxevents, int timeout);
int      linux_helper_is_epoll(int fd);
void     task_sleep_ms(uint64_t ms);
int64_t  linux_helper_clone_thread(void *regs, uint64_t flags, uint64_t child_stack, uint64_t parent_tid, uint64_t child_tid, uint64_t child_tls);
uint64_t linux_helper_get_tid(void);
uint64_t linux_helper_get_fs_base(void);
void     linux_helper_set_clear_tid(uint64_t addr);
int64_t  linux_helper_futex(uint64_t uaddr, int op, uint32_t val, uint64_t timeout, uint64_t uaddr2, uint32_t val3);
int64_t  linux_helper_set_robust_list(uint64_t head, uint64_t len);
int64_t  linux_helper_get_robust_list(int pid, uint64_t head_ptr, uint64_t len_ptr);
int      linux_helper_get_errno(void);
void     linux_helper_yield(void);
int      linux_helper_timerfd_create(int clockid, int flags);
int      linux_helper_is_timerfd(int fd);
int      linux_helper_timerfd_settime(int fd, int tfd_flags, const void *new_value, void *old_value);
int      linux_helper_timerfd_gettime(int fd, void *curr_value);
int      linux_helper_timerfd_poll(int fd, int events);
int      linux_helper_sigaltstack(const void *ss_ptr, void *oss_ptr, uint64_t user_rsp);
void     linux_helper_restore_fpu(const void *fpu_state);
void     linux_helper_save_fpu(void *fpu_state);

// AF_UNIX Domain Sockets
int     linux_helper_unix_socket(int type, int protocol);
int     linux_helper_unix_socketpair(int type, int protocol, int sv[2]);
int     linux_helper_unix_bind(int fd, const void *addr, uint32_t addrlen);
int     linux_helper_unix_listen(int fd, int backlog);
int     linux_helper_unix_connect(int fd, const void *addr, uint32_t addrlen);
int     linux_helper_unix_accept4(int fd, void *addr, uint32_t *addrlen, int flags);
int     linux_helper_unix_shutdown(int fd, int how);
int     linux_helper_unix_getsockname(int fd, void *addr, uint32_t *addrlen);
int     linux_helper_unix_getpeername(int fd, void *addr, uint32_t *addrlen);
int     linux_helper_unix_getsockopt(int fd, int level, int optname, void *optval, uint32_t *optlen);
int     linux_helper_unix_setsockopt(int fd, int level, int optname, const void *optval, uint32_t optlen);
int64_t linux_helper_unix_sendmsg(int fd, const void *msg_ptr, uint32_t flags);
int64_t linux_helper_unix_recvmsg(int fd, void *msg_ptr, uint32_t flags);
int     linux_helper_is_unix_sock(int fd);
int     linux_helper_unix_sock_poll(int fd, int events);

// memfd_create and File Sealing
int     linux_helper_memfd_create(const char *name, unsigned int flags);
int     linux_helper_is_memfd(int fd);
int     linux_helper_memfd_add_seals(int fd, unsigned int seals);
int     linux_helper_memfd_get_seals(int fd);

#endif
