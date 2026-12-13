//! SIGPROF stack sampler: writes folded PC stacks (file-relative) so the
//! same offline addr2line aggregation can compare engines.
use std::io::Write;
use std::os::raw::c_void;
use std::sync::atomic::{AtomicUsize, Ordering};

const MAX_FRAMES: usize = 48;
const MAX_SAMPLES: usize = 200_000;

static mut SAMPLES: [[*mut c_void; MAX_FRAMES]; MAX_SAMPLES] =
    [[std::ptr::null_mut(); MAX_FRAMES]; MAX_SAMPLES];
static mut DEPTH: [i32; MAX_SAMPLES] = [0; MAX_SAMPLES];
static N: AtomicUsize = AtomicUsize::new(0);

extern "C" {
    fn backtrace(buf: *mut *mut c_void, size: i32) -> i32;
    fn sigaction(sig: i32, act: *const SigAction, old: *mut SigAction) -> i32;
    fn setitimer(which: i32, new: *const ITimerVal, old: *mut ITimerVal) -> i32;
}

#[repr(C)]
struct SigAction {
    sa_sigaction: usize,
    sa_mask: [u64; 16],
    sa_flags: i32,
    sa_restorer: usize,
}

#[repr(C)]
struct TimeVal {
    tv_sec: i64,
    tv_usec: i64,
}

#[repr(C)]
struct ITimerVal {
    it_interval: TimeVal,
    it_value: TimeVal,
}

extern "C" fn on_prof(_sig: i32, _info: *mut c_void, _uc: *mut c_void) {
    let i = N.load(Ordering::Relaxed);
    if i >= MAX_SAMPLES {
        return;
    }
    let mut buf = [std::ptr::null_mut::<c_void>(); MAX_FRAMES];
    let n = unsafe { backtrace(buf.as_mut_ptr(), MAX_FRAMES as i32) };
    if n <= 0 {
        return;
    }
    unsafe {
        for k in 0..n as usize {
            SAMPLES[i][k] = buf[k];
        }
        DEPTH[i] = n;
    }
    N.store(i + 1, Ordering::Relaxed);
}

pub fn start(hz: i64) {
    unsafe {
        let act = SigAction {
            sa_sigaction: on_prof as usize,
            sa_mask: [0; 16],
            sa_flags: 4 | 0x1000_0000, // SA_SIGINFO | SA_RESTART
            sa_restorer: 0,
        };
        sigaction(27, &act, std::ptr::null_mut()); // SIGPROF
        let it = ITimerVal {
            it_interval: TimeVal { tv_sec: 0, tv_usec: 1_000_000 / hz },
            it_value: TimeVal { tv_sec: 0, tv_usec: 1_000_000 / hz },
        };
        setitimer(2, &it, std::ptr::null_mut()); // ITIMER_PROF
    }
}

pub fn stop() {
    unsafe {
        let it = ITimerVal {
            it_interval: TimeVal { tv_sec: 0, tv_usec: 0 },
            it_value: TimeVal { tv_sec: 0, tv_usec: 0 },
        };
        setitimer(2, &it, std::ptr::null_mut());
    }
}

pub fn dump(path: &str) {
    let (lo, hi) = exe_range();
    let n = N.load(Ordering::Relaxed);
    let mut f = match std::fs::File::create(path) {
        Ok(f) => f,
        Err(_) => return,
    };
    for i in 0..n {
        let d = unsafe { DEPTH[i] };
        let mut line = String::with_capacity(64 * d as usize);
        for k in (0..d as usize).rev() {
            let pc = unsafe { SAMPLES[i][k] } as usize;
            if lo != 0 && pc >= lo && pc < hi {
                line.push_str(&format!("{:#x};", pc - lo));
            } else {
                line.push_str("0x0;");
            }
        }
        line.push_str("1\n");
        let _ = f.write_all(line.as_bytes());
    }
}

fn exe_range() -> (usize, usize) {
    let exe = match std::fs::read_link("/proc/self/exe") {
        Ok(p) => p.to_string_lossy().to_string(),
        Err(_) => return (0, 0),
    };
    let maps = match std::fs::read_to_string("/proc/self/maps") {
        Ok(m) => m,
        Err(_) => return (0, 0),
    };
    let (mut lo, mut hi) = (0usize, 0usize);
    for line in maps.lines() {
        if !line.contains(&exe) {
            continue;
        }
        let mut it = line.split_whitespace();
        let range = it.next().unwrap_or("");
        let perms = it.next().unwrap_or("");
        let off = it.next().unwrap_or("0");
        let mut r = range.split('-');
        let a = usize::from_str_radix(r.next().unwrap_or("0"), 16).unwrap_or(0);
        let b = usize::from_str_radix(r.next().unwrap_or("0"), 16).unwrap_or(0);
        if off == "00000000" && perms.contains('r') {
            lo = a;
        }
        if a >= lo && b > hi {
            hi = b;
        }
    }
    (lo, hi)
}
