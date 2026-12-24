#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

int64_t tr_proc_monotonic_ms(void);
int tr_proc_probe_fd_upper_bound(void);
void tr_proc_close_fds_except(int min_fd, int keep_fd, int min_upper_bound);
int tr_proc_open_cloexec_pipe(int fd[2]);
void tr_proc_write_err_fd(int fd, int err);
ssize_t tr_proc_read_err_fd(int fd, int *out_err);
void tr_proc_redirect_devnull(bool redir_stdout, bool redir_stderr);
