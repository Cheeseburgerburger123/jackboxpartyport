//! Where the game's memory goes: every allocation the engine makes is counted (live bytes by block size, and the
//! biggest blocks still in use), and logged every so often. Quiplash 3's memory was 523 MB already in the lobby and
//! grew to 595 MB in a second game, leaving GPU memory too little; this shows whether that's mostly a few big blocks
//! (game files, picture pixels, sounds), many small ones (the game's objects), or memory free inside the block that
//! was used once (while loading) and can't be given back.

use crate::host;
use std::alloc::{GlobalAlloc, Layout, System};
use std::sync::atomic::{AtomicUsize, Ordering};

/// Size classes: under 4 KB, under 64 KB, under 1 MB, 1 MB and up.
const CLASS_LIMITS: [usize; 3] = [4 << 10, 64 << 10, 1 << 20];
/// Blocks this big are listed one by one (most kept at once: the rest are only counted).
const BIG: usize = 256 << 10;
const BIG_MAX: usize = 512;

pub struct Counting;

static LIVE: AtomicUsize = AtomicUsize::new(0);
static PEAK: AtomicUsize = AtomicUsize::new(0);
static CLASS_BYTES: [AtomicUsize; 4] = [const { AtomicUsize::new(0) }; 4];
static CLASS_COUNT: [AtomicUsize; 4] = [const { AtomicUsize::new(0) }; 4];

// The engine runs on one thread (wasm32-wasip1), so the table needs no lock.
static mut BIG_PTR: [usize; BIG_MAX] = [0; BIG_MAX];
static mut BIG_SIZE: [usize; BIG_MAX] = [0; BIG_MAX];

fn class(size: usize) -> usize {
    CLASS_LIMITS.iter().position(|&l| size < l).unwrap_or(3)
}

fn added(p: *mut u8, size: usize) {
    if p.is_null() {
        return;
    }
    let live = LIVE.fetch_add(size, Ordering::Relaxed) + size;
    if live > PEAK.load(Ordering::Relaxed) {
        PEAK.store(live, Ordering::Relaxed);
    }
    let c = class(size);
    CLASS_BYTES[c].fetch_add(size, Ordering::Relaxed);
    CLASS_COUNT[c].fetch_add(1, Ordering::Relaxed);
    if size >= BIG {
        unsafe {
            let ptrs = &mut *std::ptr::addr_of_mut!(BIG_PTR);
            let sizes = &mut *std::ptr::addr_of_mut!(BIG_SIZE);
            if let Some(i) = ptrs.iter().position(|&q| q == 0) {
                ptrs[i] = p as usize;
                sizes[i] = size;
            }
        }
    }
}

fn removed(p: *mut u8, size: usize) {
    LIVE.fetch_sub(size, Ordering::Relaxed);
    let c = class(size);
    CLASS_BYTES[c].fetch_sub(size, Ordering::Relaxed);
    CLASS_COUNT[c].fetch_sub(1, Ordering::Relaxed);
    if size >= BIG {
        unsafe {
            let ptrs = &mut *std::ptr::addr_of_mut!(BIG_PTR);
            if let Some(i) = ptrs.iter().position(|&q| q == p as usize) {
                ptrs[i] = 0;
            }
        }
    }
}

unsafe impl GlobalAlloc for Counting {
    unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
        let p = unsafe { System.alloc(layout) };
        added(p, layout.size());
        p
    }

    unsafe fn alloc_zeroed(&self, layout: Layout) -> *mut u8 {
        let p = unsafe { System.alloc_zeroed(layout) };
        added(p, layout.size());
        p
    }

    unsafe fn dealloc(&self, p: *mut u8, layout: Layout) {
        removed(p, layout.size());
        unsafe { System.dealloc(p, layout) }
    }

    unsafe fn realloc(&self, p: *mut u8, layout: Layout, new_size: usize) -> *mut u8 {
        let q = unsafe { System.realloc(p, layout, new_size) };
        if !q.is_null() {
            removed(p, layout.size());
            added(q, new_size);
        }
        q
    }
}

/// The game's memory (wasm linear memory) in bytes.
fn memory_bytes() -> usize {
    #[cfg(target_arch = "wasm32")]
    {
        core::arch::wasm32::memory_size::<0>() * 65536
    }
    #[cfg(not(target_arch = "wasm32"))]
    {
        0
    }
}

/// One line: what's in use, by block size, and the biggest blocks.
pub fn log_now(why: &str) {
    let mb = |b: usize| b >> 20;
    let live = LIVE.load(Ordering::Relaxed);
    let total = memory_bytes();
    let (cb, cn): (Vec<usize>, Vec<usize>) =
        (0..4).map(|i| (CLASS_BYTES[i].load(Ordering::Relaxed), CLASS_COUNT[i].load(Ordering::Relaxed))).unzip();
    let mut big: Vec<usize> = unsafe {
        let ptrs = &*std::ptr::addr_of!(BIG_PTR);
        let sizes = &*std::ptr::addr_of!(BIG_SIZE);
        ptrs.iter().zip(sizes.iter()).filter(|(p, _)| **p != 0).map(|(_, s)| *s).collect()
    };
    big.sort_unstable_by(|a, b| b.cmp(a));
    let listed: usize = big.iter().sum();
    let top: Vec<String> = big.iter().take(12).map(|s| format!("{}K", s >> 10)).collect();
    // How many of each size among the big ones (game files and pictures often come in the same few sizes).
    let mut sizes: Vec<(usize, usize)> = Vec::new();
    for &s in &big {
        match sizes.iter_mut().find(|(k, _)| *k == s) {
            Some(e) => e.1 += 1,
            None => sizes.push((s, 1)),
        }
    }
    sizes.sort_unstable_by(|a, b| (b.0 * b.1).cmp(&(a.0 * a.1)));
    let common: Vec<String> =
        sizes.iter().filter(|(_, n)| *n > 1).take(6).map(|(s, n)| format!("{n}x{}K", s >> 10)).collect();
    host::log(
        2,
        &format!(
            "game memory ({why}): {} MB, of it in use {} MB (most ever {} MB), free inside {} MB; in use by block size: \
             <4K {} MB in {}, <64K {} MB in {}, <1M {} MB in {}, 1M+ {} MB in {}; blocks of 256K+ {} MB in {}, \
             biggest {}; repeated sizes {}",
            mb(total),
            mb(live),
            mb(PEAK.load(Ordering::Relaxed)),
            mb(total.saturating_sub(live)),
            mb(cb[0]),
            cn[0],
            mb(cb[1]),
            cn[1],
            mb(cb[2]),
            cn[2],
            mb(cb[3]),
            cn[3],
            mb(listed),
            big.len(),
            top.join(" "),
            if common.is_empty() { "none".to_string() } else { common.join(" ") }
        ),
    );
}
