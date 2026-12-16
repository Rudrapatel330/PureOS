#ifndef PIPE_H
#define PIPE_H

#include "../kernel/types.h"

struct vfs_inode;
int pipe(int fds[2]);
int is_pipe_inode(struct vfs_inode *inode);
int pipe_poll(struct vfs_inode *inode, int events);
int pipe_get_counts(struct vfs_inode *inode, uint32_t *readers, uint32_t *writers);

#endif // PIPE_H
