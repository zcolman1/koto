#![cfg(target_arch = "mips")]
//! The R1's glibc 2.22 has no getrandom() (2.25); std references it directly.
use std::os::raw::{c_int, c_uint, c_void};

#[no_mangle]
pub unsafe extern "C" fn getrandom(buf: *mut c_void, len: usize, _flags: c_uint) -> isize {
    let fd: c_int = libc::open(c"/dev/urandom".as_ptr(), libc::O_RDONLY | libc::O_CLOEXEC);
    if fd < 0 {
        return -1;
    }
    let mut done = 0usize;
    while done < len {
        let n = libc::read(fd, (buf as *mut u8).add(done) as *mut c_void, len - done);
        if n <= 0 {
            libc::close(fd);
            return -1;
        }
        done += n as usize;
    }
    libc::close(fd);
    done as isize
}
