import re
import sys

path = r'd:\1os-copy\backup\1os\rust\src\linux_compat\syscalls.rs'
with open(path, 'r', encoding='utf-8') as f:
    code = f.read()

# Add constants
consts = '''const SYS_FCNTL:            u64 = 72;
const FD_TTY: u64 = 1001;
const FD_NULL: u64 = 1002;
const FD_URANDOM: u64 = 1003;
const FD_ZERO: u64 = 1004;
const S_IFCHR: u32 = 0x2000;
const F_DUPFD: u64 = 0;
const F_GETFD: u64 = 1;
const F_SETFD: u64 = 2;
const F_GETFL: u64 = 3;
const F_SETFL: u64 = 4;
'''
code = code.replace('const SYS_RSEQ:             u64 = 334;', 'const SYS_RSEQ:             u64 = 334;\n' + consts)

# Add helpers
helpers = '''
unsafe fn is_pseudo_fd(fd: u64) -> bool {
    fd == FD_TTY || fd == FD_NULL || fd == FD_URANDOM || fd == FD_ZERO
}

unsafe fn path_is_pseudo(s: *const u8) -> Option<u64> {
    if s.is_null() || is_user_string(s) == 0 { return None; }
    let check = |target: &[u8]| -> bool {
        for i in 0..target.len() {
            if *s.offset(i as isize) != target[i] { return false; }
        }
        *s.offset(target.len() as isize) == 0
    };
    if check(b"/dev/tty") { return Some(FD_TTY); }
    if check(b"/dev/null") { return Some(FD_NULL); }
    if check(b"/dev/urandom") { return Some(FD_URANDOM); }
    if check(b"/dev/zero") { return Some(FD_ZERO); }
    None
}

unsafe fn fill_pseudo_stat(st: *mut u8) {
    let linux_st = st as *mut LinuxStat;
    ptr::write_bytes(linux_st, 0, 1);
    (*linux_st).st_mode = S_IFCHR | 0o666;
    (*linux_st).st_nlink = 1;
}
'''
code = code.replace('fn str_to_fixed(dest: &mut [u8], src: &[u8]) {', helpers + '\nfn str_to_fixed(dest: &mut [u8], src: &[u8]) {')

# sys_open
sys_open_new = '''unsafe fn sys_open(path: *const u8, flags: i32, _mode: u32) -> i64 {
    if path.is_null() || is_user_string(path) == 0 {
        return -EFAULT;
    }
    if let Some(pfd) = path_is_pseudo(path) {
        return pfd as i64;
    }
    let pureos_flags = translate_open_flags(flags);
    vfs_open(path, pureos_flags) as i64
}'''
code = re.sub(r'unsafe fn sys_open\(path: \*const u8, flags: i32, _mode: u32\) -> i64 \{.*?vfs_open\(path, pureos_flags\) as i64\n\}', sys_open_new, code, flags=re.DOTALL)

# sys_read
sys_read_new = '''unsafe fn sys_read(fd: u64, buf: *mut u8, count: usize) -> i64 {
    if fd == 0 || fd == FD_TTY {
        if count == 0 || buf.is_null() { return 0; }
        let c = keyboard_getc();
        if c < 0 { return 0; }
        *buf = c as u8;
        return 1;
    }
    if fd == FD_NULL { return 0; }
    if fd == FD_ZERO {
        if !buf.is_null() && is_user_range(buf, count) != 0 {
            ptr::write_bytes(buf, 0, count);
            return count as i64;
        }
        return -EFAULT;
    }
    if fd == FD_URANDOM {
        return sys_getrandom(buf, count as u64, 0);
    }
    if !buf.is_null() && is_user_range(buf, count) == 0 {
        return -EFAULT;
    }
    vfs_read(fd as i32, buf, count as u32) as i64
}'''
code = re.sub(r'unsafe fn sys_read\(fd: u64, buf: \*mut u8, count: usize\) -> i64 \{.*?vfs_read\(fd as i32, buf, count as u32\) as i64\n\}', sys_read_new, code, flags=re.DOTALL)

# sys_write
sys_write_new = '''unsafe fn sys_write(fd: u64, buf: *const u8, count: usize) -> i64 {
    if fd == FD_NULL || fd == FD_ZERO || fd == FD_URANDOM { return count as i64; }
    if fd == 1 || fd == 2 || fd == FD_TTY {
        if buf.is_null() { return 0; }
        if is_user_range(buf as *const u8, count) == 0 { return -EFAULT; }
        return vfs_write(1, buf, count as u32) as i64;
    }
    if !buf.is_null() && is_user_range(buf as *const u8, count) == 0 {
        return -EFAULT;
    }
    vfs_write(fd as i32, buf, count as u32) as i64
}'''
code = re.sub(r'unsafe fn sys_write\(fd: u64, buf: \*const u8, count: usize\) -> i64 \{.*?vfs_write\(fd as i32, buf, count as u32\) as i64\n\}', sys_write_new, code, flags=re.DOTALL)

# sys_close
sys_close_new = '''unsafe fn sys_close(fd: u64) -> i64 {
    if is_pseudo_fd(fd) { return 0; }
    vfs_close(fd as i32);
    0
}'''
code = re.sub(r'unsafe fn sys_close\(fd: u64\) -> i64 \{.*?vfs_close\(fd as i32\);\n    0\n\}', sys_close_new, code, flags=re.DOTALL)

# sys_lseek
sys_lseek_new = '''unsafe fn sys_lseek(fd: u64, offset: i64, whence: u64) -> i64 {
    if is_pseudo_fd(fd) { return -ESPIPE; }
    if offset < 0 || offset > 0xFFFFFFFFu64 as i64 { return -ESPIPE; }
    vfs_lseek(fd as i32, offset as u32, whence as i32) as i64
}'''
code = re.sub(r'unsafe fn sys_lseek\(fd: u64, offset: i64, whence: u64\) -> i64 \{.*?vfs_lseek\(fd as i32, offset as u32, whence as i32\) as i64\n\}', sys_lseek_new, code, flags=re.DOTALL)

# sys_ioctl
sys_ioctl_new = '''unsafe fn sys_ioctl(fd: u64, _request: u64, _arg: u64) -> i64 {
    if fd <= 2 || is_pseudo_fd(fd) {
        return -ENOTTY;
    }
    -ENOTTY
}'''
code = re.sub(r'unsafe fn sys_ioctl\(fd: u64, request: u64, _arg: u64\) -> i64 \{.*?if fd <= 2 \{.*?return -ENOTTY;\n    \}\n    -ENOTTY\n\}', sys_ioctl_new, code, flags=re.DOTALL)

# sys_stat
sys_stat_new = '''unsafe fn sys_stat(path: *const u8, statbuf: *mut u8) -> i64 {
    if path.is_null() || is_user_string(path) == 0 { return -EFAULT; }
    if statbuf.is_null() || is_user_range(statbuf, core::mem::size_of::<LinuxStat>()) == 0 {
        return -EFAULT;
    }
    if let Some(_pfd) = path_is_pseudo(path) {
        fill_pseudo_stat(statbuf);
        return 0;
    }
    let mut pureos: PureOSStat = core::mem::zeroed();
    let ret = vfs_stat(path, &mut pureos as *mut _ as *mut u8);
    if ret < 0 { return ret as i64; }

    let mut linux_st: LinuxStat = core::mem::zeroed();
    translate_stat(&pureos, &mut linux_st);
    ptr::copy_nonoverlapping(&linux_st as *const _ as *const u8, statbuf, core::mem::size_of::<LinuxStat>());
    0
}'''
code = re.sub(r'unsafe fn sys_stat\(path: \*const u8, statbuf: \*mut u8\) -> i64 \{.*?ptr::copy_nonoverlapping.*?0\n\}', sys_stat_new, code, flags=re.DOTALL)

# sys_fstat
sys_fstat_new = '''unsafe fn sys_fstat(fd: u64, statbuf: *mut u8) -> i64 {
    if statbuf.is_null() || is_user_range(statbuf, core::mem::size_of::<LinuxStat>()) == 0 {
        return -EFAULT;
    }
    if is_pseudo_fd(fd) {
        fill_pseudo_stat(statbuf);
        return 0;
    }
    let mut pureos: PureOSStat = core::mem::zeroed();
    let ret = vfs_fstat(fd as i32, &mut pureos as *mut _ as *mut u8);
    if ret < 0 { return ret as i64; }

    let mut linux_st: LinuxStat = core::mem::zeroed();
    translate_stat(&pureos, &mut linux_st);
    ptr::copy_nonoverlapping(&linux_st as *const _ as *const u8, statbuf, core::mem::size_of::<LinuxStat>());
    0
}'''
code = re.sub(r'unsafe fn sys_fstat\(fd: u64, statbuf: \*mut u8\) -> i64 \{.*?ptr::copy_nonoverlapping.*?0\n\}', sys_fstat_new, code, flags=re.DOTALL)

# sys_access
sys_access_new = '''unsafe fn sys_access(pathname: *const u8, _mode: u32) -> i64 {
    if pathname.is_null() || is_user_string(pathname) == 0 { return -EFAULT; }
    if path_is_pseudo(pathname).is_some() { return 0; }
    let mut st: PureOSStat = core::mem::zeroed();
    let ret = vfs_stat(pathname, &mut st as *mut _ as *mut u8);
    if ret < 0 { -ENOENT } else { 0 }
}'''
code = re.sub(r'unsafe fn sys_access\(pathname: \*const u8, _mode: u32\) -> i64 \{.*?if ret < 0 \{ -ENOENT \} else \{ 0 \}\n\}', sys_access_new, code, flags=re.DOTALL)

# sys_faccessat
sys_faccessat_new = '''unsafe fn sys_faccessat(dfd: u64, pathname: *const u8, _mode: u32, _flags: u32) -> i64 {
    let _ = dfd;
    if pathname.is_null() || is_user_string(pathname) == 0 { return -EFAULT; }
    if path_is_pseudo(pathname).is_some() { return 0; }
    let mut st: PureOSStat = core::mem::zeroed();
    let ret = vfs_stat(pathname, &mut st as *mut _ as *mut u8);
    if ret < 0 { -ENOENT } else { 0 }
}'''
code = re.sub(r'unsafe fn sys_faccessat\(dfd: u64, pathname: \*const u8, _mode: u32, _flags: u32\) -> i64 \{.*?if ret < 0 \{ -ENOENT \} else \{ 0 \}\n\}', sys_faccessat_new, code, flags=re.DOTALL)

# sys_writev / sys_readv
code = code.replace('vfs_write(fd as i32, entry.iov_base, entry.iov_len as u32) as i64', 'sys_write(fd, entry.iov_base, entry.iov_len)')
code = code.replace('let n = vfs_read(fd as i32, entry.iov_base, entry.iov_len as u32);', 'let n = sys_read(fd, entry.iov_base, entry.iov_len);')

# sys_fcntl
sys_fcntl = '''unsafe fn sys_fcntl(fd: u64, cmd: u64, arg: u64) -> i64 {
    match cmd {
        F_DUPFD => sys_dup2(fd, arg),
        F_GETFD => 0,
        F_SETFD => 0,
        F_GETFL => (O_RDWR | O_APPEND) as i64,
        F_SETFL => 0,
        _ => -EINVAL,
    }
}'''
code = code.replace('// ── Helper: validate a null-terminated user string ──────────────────────', sys_fcntl + '\n\n// ── Helper: validate a null-terminated user string ──────────────────────')

# Add SYS_FCNTL to handler
code = code.replace('SYS_GETCWD      => sys_getcwd(regs.rdi as *mut u8, regs.rsi),', 'SYS_GETCWD      => sys_getcwd(regs.rdi as *mut u8, regs.rsi),\n        SYS_FCNTL       => sys_fcntl(regs.rdi, regs.rsi, regs.rdx),')

with open(path, 'w', encoding='utf-8') as f:
    f.write(code)

print("Done")
