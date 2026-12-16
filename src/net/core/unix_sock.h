// unix_sock.h - Linux-compatible AF_UNIX / AF_LOCAL domain sockets for 1OS
#ifndef UNIX_SOCK_H
#define UNIX_SOCK_H

#include <stdint.h>
#include <stddef.h>
#include "../../kernel/sched/spinlock.h"
#include "../../kernel/sched/task.h"
#include "../../fs/vfs.h"

#define AF_UNIX_FAMILY 1
#define UNIX_PATH_MAX  108
#define UNIX_SOCK_BUF_SIZE 4096
#define SCM_MAX_FD_PASS 16
#define UNIX_MAX_INFLIGHT_SCM 16

// Socket types
#define UNIX_SOCK_STREAM    1
#define UNIX_SOCK_DGRAM     2
#define UNIX_SOCK_SEQPACKET 5

// Socket flags (Linux)
#define UNIX_SOCK_NONBLOCK  0x800
#define UNIX_SOCK_CLOEXEC   0x80000

// Control message types
#define SCM_RIGHTS      0x01
#define SCM_CREDENTIALS 0x02

#define MSG_CTRUNC      0x08
#define MSG_DONTWAIT    0x40
#define MSG_CMSG_CLOEXEC 0x40000000

#define SOL_SOCKET      1
#define SO_PEERCRED     17

// Linux struct sockaddr_un
typedef struct sockaddr_un {
  uint16_t sun_family;              // AF_UNIX = 1
  char sun_path[UNIX_PATH_MAX];    // Null-terminated or abstract (\0...)
} __attribute__((packed)) sockaddr_un_t;

// Linux struct ucred
typedef struct ucred {
  uint32_t pid;
  uint32_t uid;
  uint32_t gid;
} ucred_t;

// SCM file descriptor bundle in flight
typedef struct scm_bundle {
  file_handle_t *files[SCM_MAX_FD_PASS];
  int count;
  uint64_t byte_pos; // stream byte offset where this message starts
  struct scm_bundle *next;
} scm_bundle_t;

// Unix Domain Socket control structure
typedef struct unix_sock {
  spinlock_t lock;
  int type;             // UNIX_SOCK_STREAM, DGRAM, SEQPACKET
  int state;            // 0=unconnected, 1=listening, 2=connected, 3=closed
  int flags;            // O_NONBLOCK etc.

  // Circular stream buffer
  uint8_t buf[UNIX_SOCK_BUF_SIZE];
  uint32_t head;        // read index
  uint32_t tail;        // write index
  uint32_t count;       // available bytes
  uint64_t total_written; // total bytes written since creation
  uint64_t total_read;    // total bytes read since creation

  wait_queue_t read_wq;
  wait_queue_t write_wq;

  // Peer socket
  struct unix_sock *peer;
  int shut_rd;
  int shut_wr;
  int refcount;

  // Credentials
  ucred_t cred;
  ucred_t peer_cred;

  // Listener backlog queue
  struct unix_sock *accept_queue[16];
  int accept_head;
  int accept_tail;
  int accept_count;

  // Bound address
  sockaddr_un_t addr;
  int addr_len;
  int is_abstract;
  int is_bound;

  // SCM_RIGHTS queue
  scm_bundle_t *scm_head;
  scm_bundle_t *scm_tail;
  uint32_t scm_count;
} unix_sock_t;

// API functions
int linux_helper_unix_socket(int type, int protocol);
int linux_helper_unix_socketpair(int type, int protocol, int sv[2]);
int linux_helper_unix_bind(int fd, const void *addr, uint32_t addrlen);
int linux_helper_unix_listen(int fd, int backlog);
int linux_helper_unix_connect(int fd, const void *addr, uint32_t addrlen);
int linux_helper_unix_accept4(int fd, void *addr, uint32_t *addrlen, int flags);
int linux_helper_unix_shutdown(int fd, int how);
int linux_helper_unix_getsockname(int fd, void *addr, uint32_t *addrlen);
int linux_helper_unix_getpeername(int fd, void *addr, uint32_t *addrlen);
int linux_helper_unix_getsockopt(int fd, int level, int optname, void *optval, uint32_t *optlen);
int linux_helper_unix_setsockopt(int fd, int level, int optname, const void *optval, uint32_t optlen);
int64_t linux_helper_unix_sendmsg(int fd, const void *msg_ptr, uint32_t flags);
int64_t linux_helper_unix_recvmsg(int fd, void *msg_ptr, uint32_t flags);
int linux_helper_is_unix_sock(int fd);
int linux_helper_unix_sock_poll(int fd, int events);

// Kernel-mode AF_UNIX stream helpers (used by internal servers such as PureWM)
unix_sock_t *unix_sock_listen_kernel(const char *path);
unix_sock_t *unix_sock_accept_kernel(unix_sock_t *listener);
int unix_sock_read_kernel(unix_sock_t *sock, uint8_t *buf, uint32_t size,
                          file_handle_t **out_files, int *out_file_count,
                          int max_files);
int unix_sock_write_kernel(unix_sock_t *sock, const uint8_t *buf, uint32_t size);
void unix_sock_close_kernel(unix_sock_t *sock);

extern file_operations_t unix_sock_file_ops;

#endif // UNIX_SOCK_H
