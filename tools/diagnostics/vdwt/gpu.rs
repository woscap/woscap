// B5 Linux diagnostic. One codec on the calling thread, one persistent
// 32-bit Vulkan helper. Only command metadata and timestamps cross the pipes.
use crate::dwt::d97::{Dwt97, ForwardJob, InverseJob};
use crate::{codec::BandSlot, pool::Pool};
use std::cell::RefCell;
use std::fs::{File, OpenOptions};
use std::io::{BufRead, BufReader, Write};
use std::os::fd::{AsRawFd, FromRawFd};
use std::process::{Child, ChildStdout, Command, Stdio};
use std::time::Instant;

unsafe extern "C" {
    fn ioctl(fd: i32, request: usize, arg: *mut std::ffi::c_void) -> i32;
    fn mmap(addr: *mut i32, len: usize, prot: i32, flags: i32, fd: i32, off: i64) -> *mut i32;
    fn munmap(addr: *mut i32, len: usize) -> i32;
}
struct Gpu {
    child: Child,
    reply: BufReader<ChildStdout>,
    mem: File,
    ptr: *mut i32,
    bytes: usize,
    planes: Vec<[usize; 4]>,
}
thread_local! {
    static GPU: RefCell<Option<Gpu>> = const { RefCell::new(None) };
    static MODE: String = std::env::var("VDWT_GPU").unwrap_or_default();
}
pub fn enabled(c: char) -> bool {
    MODE.with(|s| s.contains(c))
}

impl Gpu {
    fn new(samples: usize) -> Self {
        // Reserve room for one statistic per 128-wide chunk of each band row.
        let bytes = (samples * 4 + samples / 4 + 262144).next_multiple_of(4096);
        assert!(bytes <= 64 * 1024 * 1024);
        let heap = OpenOptions::new()
            .read(true)
            .write(true)
            .open("/dev/dma_heap/system")
            .unwrap();
        #[repr(C)]
        struct Allocation {
            len: u64,
            fd: i32,
            flags: u32,
            heap: u64,
        }
        let mut a = Allocation {
            len: bytes as u64,
            fd: 0,
            flags: 2,
            heap: 0,
        };
        // Linux DMA_HEAP_IOCTL_ALLOC. Leave CLOEXEC off for the worker only.
        let rc = unsafe { ioctl(heap.as_raw_fd(), 0xc0184800, (&raw mut a).cast()) };
        assert_eq!(rc, 0, "dma heap: {}", std::io::Error::last_os_error());
        // SAFETY: the ioctl returns a new descriptor. Mapping outlives all slices.
        let mem = unsafe { File::from_raw_fd(a.fd) };
        let ptr = unsafe { mmap(std::ptr::null_mut(), bytes, 3, 1, a.fd, 0) };
        assert_ne!(ptr as isize, -1);
        let mut child = Command::new("./worker")
            .arg(a.fd.to_string())
            .arg(bytes.to_string())
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .spawn()
            .unwrap();
        let mut reply = BufReader::new(child.stdout.take().unwrap());
        let mut ready = String::new();
        reply.read_line(&mut ready).unwrap();
        assert_eq!(ready.trim(), "ready");
        Self {
            child,
            reply,
            mem,
            ptr,
            bytes,
            planes: Vec::new(),
        }
    }
    fn sync(&self, mut flags: u64) {
        // Linux DMA_BUF_IOCTL_SYNC. START=0, END=4, READ=1, WRITE=2.
        let rc = unsafe { ioctl(self.mem.as_raw_fd(), 0x40086200, (&raw mut flags).cast()) };
        assert_eq!(rc, 0, "dma sync: {}", std::io::Error::last_os_error());
    }
    fn write(&mut self, f: impl FnOnce(&mut [i32])) {
        self.sync(2);
        // SAFETY: no dispatch in flight. Exclusive CPU ownership until END.
        f(unsafe { std::slice::from_raw_parts_mut(self.ptr, self.bytes / 4) });
        self.sync(6);
    }
    fn read(&mut self, f: impl FnOnce(&[i32])) {
        self.sync(1);
        // SAFETY: wait() received a fence acknowledgement before this read.
        f(unsafe { std::slice::from_raw_parts(self.ptr, self.bytes / 4) });
        self.sync(5);
    }
    fn submit(&mut self, op: usize, cmds: &[[usize; 7]]) {
        use std::fmt::Write;
        let mut s = format!("{op} {}\n", cmds.len());
        for cmd in cmds {
            for x in cmd {
                write!(s, "{x} ").unwrap();
            }
            s.push('\n');
        }
        self.child
            .stdin
            .as_mut()
            .unwrap()
            .write_all(s.as_bytes())
            .unwrap();
    }
    fn wait(&mut self, op: &str) {
        let mut s = String::new();
        self.reply.read_line(&mut s).unwrap();
        let ms: f64 = s.trim().parse().expect("GPU worker failed");
        eprintln!("gpu {op} {ms:.3}");
    }
    fn lift(&mut self, inv: bool) {
        let max = self.planes.iter().map(|p| p[3]).max().unwrap();
        let mut cmds = Vec::new();
        for i in 0..max {
            let level = if inv { max - i - 1 } else { i };
            let scale = 1usize << level;
            for vertical in [!inv, inv] {
                let mut barrier = 1;
                for &[base, w, h, depth] in &self.planes {
                    if level >= depth {
                        continue;
                    }
                    cmds.push([
                        base,
                        w,
                        w.div_ceil(scale),
                        h.div_ceil(scale),
                        vertical as usize,
                        barrier,
                        0,
                    ]);
                    barrier = 0;
                }
            }
        }
        self.submit(inv as usize, &cmds);
    }
}
impl Drop for Gpu {
    fn drop(&mut self) {
        drop(self.child.stdin.take());
        let _ = self.child.wait();
        unsafe {
            munmap(self.ptr, self.bytes);
        }
    }
}

pub fn forward(pool: &Pool, jobs: &mut [ForwardJob<'_>]) {
    let start = Instant::now();
    assert!(matches!(jobs.len(), 3 | 6));
    let guide = jobs.len() == 6;
    let mut planes = Vec::new();
    let mut samples = 0;
    for j in jobs.iter().step_by(if guide { 2 } else { 1 }) {
        let (w, h) = (j.coeffs.width(), j.coeffs.height());
        planes.push([samples, w, h, j.levels]);
        samples += w * h;
    }
    GPU.with_borrow_mut(|slot| {
        let g = slot.get_or_insert_with(|| Gpu::new(samples));
        g.planes = planes;
        let layout = g.planes.clone();
        let (mut residual, mut pred): (Vec<_>, Vec<_>) = jobs
            .iter_mut()
            .enumerate()
            .partition(|(i, _)| !guide || i % 2 == 0);
        g.write(|data| {
            for ((_, j), &[base, w, h, _]) in residual.iter().zip(&layout) {
                let mut row = vec![0i16; w];
                for y in 0..h {
                    (j.input)(y, &mut row);
                    for (v, &s) in data[base + y * w..][..w].iter_mut().zip(&row) {
                        *v = i32::from(s) << 3;
                    }
                }
            }
        });
        g.lift(false);
        // The optional guide has no dependency on the residual transform.
        if guide {
            let mut cpu: Vec<_> = pred
                .iter_mut()
                .map(|(_, j)| ForwardJob {
                    dwt: &mut *j.dwt,
                    input: j.input,
                    levels: j.levels,
                    coeffs: &mut *j.coeffs,
                })
                .collect();
            Dwt97::forward_many(Some(pool), &mut cpu);
        }
        g.wait("forward");
        let planes = g.planes.clone();
        g.read(|data| {
            for ((_, j), &[base, w, h, _]) in residual.iter_mut().zip(&planes) {
                for y in 0..h {
                    for (v, &s) in j
                        .coeffs
                        .row_mut(y)
                        .iter_mut()
                        .zip(&data[base + y * w..][..w])
                    {
                        *v = s as i16;
                    }
                }
            }
        });
    });
    eprintln!("wall forward {:.3}", start.elapsed().as_secs_f64() * 1000.);
}

pub struct Levels<'a> {
    data: &'a [i32],
    bands: Vec<[usize; 7]>,
}
impl Levels<'_> {
    pub fn row(&self, i: usize, y: usize, out: &mut [i32]) -> (u32, u64) {
        let [base, pitch, w, _, _, _, stats] = self.bands[i];
        out.copy_from_slice(&self.data[base + y * pitch..][..w]);
        let n = w.div_ceil(128);
        let sum: i32 = self.data[stats + y * n..][..n].iter().sum();
        ((sum & 65535) as u32, (sum >> 16) as u64)
    }
}

pub fn quantize(
    slots: &[BandSlot],
    params: impl Fn(usize) -> (u32, u32),
    run: impl FnOnce(Option<Levels<'_>>),
) {
    if !enabled('q') {
        run(None);
        return;
    }
    GPU.with_borrow_mut(|slot| {
        let g = slot.as_mut().unwrap();
        let mut stats = g.planes.iter().map(|p| p[1] * p[2]).sum::<usize>();
        let mut bands = Vec::new();
        for (i, slot) in slots.iter().enumerate() {
            let [base, pitch, _, _] = g.planes[slot.comp];
            let r = slot.rect();
            let (inv, bias) = params(i);
            bands.push([
                base + r.y0 * pitch + r.x0,
                pitch,
                r.w,
                r.h,
                inv as usize,
                bias as usize,
                stats,
            ]);
            stats += r.h * r.w.div_ceil(128);
        }
        assert!(stats <= g.bytes / 4);
        g.submit(2, &bands);
        g.wait("quant");
        g.read(|data| run(Some(Levels { data, bands })));
    });
}

pub fn inverse(jobs: &mut [InverseJob<'_>]) {
    GPU.with_borrow_mut(|slot| {
        let g = slot.as_mut().unwrap();
        let planes = g.planes.clone();
        g.write(|data| {
            for (j, &[base, w, h, depth]) in jobs.iter().zip(&planes) {
                for y in 0..h {
                    for (v, &s) in data[base + y * w..][..w].iter_mut().zip(j.coeffs.row(y)) {
                        *v = i32::from(s);
                    }
                }
                // Upstream leaves uncoded rows uninitialized for the sparse CPU path.
                for level in 1..=depth {
                    let scale = 1usize << (level - 1);
                    let (width, height) = (w.div_ceil(scale), h.div_ceil(scale));
                    let low = width.div_ceil(2);
                    for y in 0..height {
                        let row = &mut data[base + y * w..][..width];
                        if let Some(zero) = j.zero {
                            if (level == depth || y >= height.div_ceil(2)) && zero(level, y, false)
                            {
                                row[..low].fill(0);
                            }
                            if zero(level, y, true) {
                                row[low..].fill(0);
                            }
                        }
                    }
                }
            }
        });
        g.lift(true);
        g.wait("inverse");
        g.read(|data| {
            for (j, &[base, w, h, _]) in jobs.iter().zip(&planes) {
                let mut row = vec![0i16; w];
                for y in 0..h {
                    for (v, &s) in row.iter_mut().zip(&data[base + y * w..][..w]) {
                        *v = (s as i16).wrapping_add(4) >> 3;
                    }
                    (j.output)(y, &row);
                }
            }
        });
    });
}
