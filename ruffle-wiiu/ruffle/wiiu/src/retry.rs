//! Shapes and pictures that got no GPU memory, tried again later.
//!
//! A shape is turned into a GPU mesh once and kept; a picture is uploaded once. When GPU memory was full at that
//! moment, the shape drew nothing and the picture stayed blank for the rest of the game, even once memory was
//! freed: in Quiplash 3's final round, animations whose frames are separate shapes showed only the frames that
//! got memory. Now the data of what missed out is kept (up to a limit) and handed to the host again, a few
//! a frame, until it fits.

use crate::host;
use std::collections::HashMap;
use std::sync::atomic::{AtomicU32, AtomicUsize, Ordering};
use std::sync::Mutex;

/// Most kept for shapes and for pictures waiting for memory (they live in the game's memory meanwhile).
const SHAPE_KEEP_MAX: usize = 16 << 20;
/// Counted packed (see pack). GPU memory and the game's memory share one block (the game's grows down from the
/// top, GPU memory up from the bottom), so pictures kept here at full size only moved the space from one side to
/// the other: run #48 moved 838 pictures (98 MB) out, the game's memory grew by as much, and the credits' video
/// still found no GPU memory. Packed, the same pictures take a third or less.
/// 24 MB, the oldest let go first: build #60's log showed the kept pictures were most of what the game's memory grew
/// by (73 MB of 100 MB over a Quiplash 3 game, 528 pictures), and only 5 of them were ever drawn again. The game's
/// memory never shrinks, so every MB kept here was an MB GPU memory couldn't have.
const PICTURE_KEEP_MAX: usize = 24 << 20;
/// Pictures are moved out of GPU memory (see evict_step) only while the game's memory stays below this, so it keeps
/// room of its own below the host's 752 MB.
const EVICT_MEMORY_LIMIT: usize = 680 << 20;
/// The game's memory and GPU memory share one block, and where they meet moves: GPU memory can stay high up for
/// minutes. Quiplash 3 crashed at 622 MB of game memory (below EVICT_MEMORY_LIMIT) on "Play again with the same
/// players", with 52 MB of kept pictures in it. So below this much room nothing new is kept (or moved out)...
/// (Under the host's 48 MB (POOL_WASM_ROOM): GPU memory always stops that far short of the game's, so only the game's own growth gets
/// nearer. 96 here stopped all keeping and moving out, and animations went black.)
const KEEP_ROOM_MB: u32 = 32;
/// ...and below this the kept pictures are let go, giving their space back to the game (they stay blank).
const DROP_ROOM_MB: u32 = 12;
/// Most moved out in a frame, unpacked (copying and packing cost time; at least one picture is moved).
const EVICT_BYTES_PER_FRAME: usize = 1 << 20;
/// Tries a frame: each failed one costs little (the host gives up at once after its first failure in a frame).
const SHAPE_TRIES_PER_FRAME: u32 = 64;
const PICTURE_TRIES_PER_FRAME: u32 = 12;

static FRAME: AtomicU32 = AtomicU32::new(1);
static SHAPE_TRIES: AtomicU32 = AtomicU32::new(0);
static PICTURE_TRIES: AtomicU32 = AtomicU32::new(0);
/// The frame (+ 1) in which a try failed: no more tries of that kind until the next frame.
static SHAPE_FAILED: AtomicU32 = AtomicU32::new(0);
static PICTURE_FAILED: AtomicU32 = AtomicU32::new(0);

static SHAPE_KEPT_BYTES: AtomicUsize = AtomicUsize::new(0);
static SHAPES_WAITING: AtomicU32 = AtomicU32::new(0);
static SHAPES_BACK: AtomicU32 = AtomicU32::new(0);
static SHAPES_LOST: AtomicU32 = AtomicU32::new(0);
static PICTURES_BACK: AtomicU32 = AtomicU32::new(0);
static PICTURES_LOST: AtomicU32 = AtomicU32::new(0);
static PICTURES_MOVED_OUT: AtomicU32 = AtomicU32::new(0);

/// Pictures waiting, by host texture id: their pixels (RGBA, rows w * 4 apart) packed, width and height.
/// The last is the frame it was last wanted (kept, or drawn while it couldn't be uploaded): the oldest go first.
static PICTURES: Mutex<Option<HashMap<u32, (Vec<u8>, u32, u32, u32)>>> = Mutex::new(None);
/// Room to read a picture out of the GPU, or unpack one, kept between uses (so the game's memory doesn't keep
/// growing for buffers that are only needed for a moment).
static SCRATCH: Mutex<Vec<u8>> = Mutex::new(Vec::new());
static PICTURE_KEPT_BYTES: AtomicUsize = AtomicUsize::new(0);
static PICTURES_WAITING: AtomicU32 = AtomicU32::new(0);

/// Called once a frame, before it's drawn.
pub fn next_frame() {
    let frame = FRAME.fetch_add(1, Ordering::Relaxed) + 1;
    SHAPE_TRIES.store(0, Ordering::Relaxed);
    PICTURE_TRIES.store(0, Ordering::Relaxed);
    if frame % 300 == 0 {
        let (sw, pw) = (SHAPES_WAITING.load(Ordering::Relaxed), PICTURES_WAITING.load(Ordering::Relaxed));
        let (sb, pb) = (SHAPES_BACK.load(Ordering::Relaxed), PICTURES_BACK.load(Ordering::Relaxed));
        let (sl, pl) = (SHAPES_LOST.load(Ordering::Relaxed), PICTURES_LOST.load(Ordering::Relaxed));
        let po = PICTURES_MOVED_OUT.load(Ordering::Relaxed);
        if sw + pw + sb + pb + sl + pl + po > 0 {
            host::log(
                2,
                &format!(
                    "  waiting for GPU memory: {sw} shape parts ({} KB kept), {pw} pictures ({} KB kept); \
                     brought back so far {sb} shape parts, {pb} pictures; not kept or let go (limit reached) {sl} shape parts, \
                     {pl} pictures; pictures moved out of GPU memory so far {po}",
                    SHAPE_KEPT_BYTES.load(Ordering::Relaxed) >> 10,
                    PICTURE_KEPT_BYTES.load(Ordering::Relaxed) >> 10
                ),
            );
        }
    }
    if frame % 30 == 0 {
        drop_if_short();
    }
    if frame % 900 == 0 {
        crate::memstat::log_now("every 900 frames");
    }
    evict_step();
}

fn room_mb() -> u32 {
    unsafe { host::host_mem_room() }
}

/// The game's memory is about to run into GPU memory: the kept pictures go (their space is reused by the game).
fn drop_if_short() {
    if PICTURES_WAITING.load(Ordering::Relaxed) == 0 || room_mb() >= DROP_ROOM_MB {
        return;
    }
    let dropped = PICTURES.lock().unwrap().take();
    let (n, bytes) = dropped.as_ref().map_or((0, 0), |m| (m.len(), m.values().map(|v| v.0.len()).sum::<usize>()));
    drop(dropped);
    PICTURE_KEPT_BYTES.store(0, Ordering::Relaxed);
    PICTURES_WAITING.store(0, Ordering::Relaxed);
    PICTURES_LOST.fetch_add(n as u32, Ordering::Relaxed);
    *SCRATCH.lock().unwrap() = Vec::new();
    host::log(
        1,
        &format!(
            "game memory nearly out of room ({} MB left): let go of {n} pictures kept for later ({} KB); they stay blank",
            room_mb(),
            bytes >> 10
        ),
    );
}

/// The game's memory (wasm linear memory) in bytes.
fn game_memory_bytes() -> usize {
    #[cfg(target_arch = "wasm32")]
    {
        core::arch::wasm32::memory_size::<0>() * 65536
    }
    #[cfg(not(target_arch = "wasm32"))]
    {
        0
    }
}

/// While GPU memory is short, moves pictures the game hasn't drawn for a while out of it: their pixels are kept
/// here, with those waiting for memory, and uploaded again when the game next draws them (picture_drawn). Late in a
/// Quiplash 3 game the GPU held the pictures of every round so far, and the credits got no memory at all.
fn evict_step() {
    let _tag = swf::alloc_tag::Scope::new(swf::alloc_tag::KEPT);
    let mut moved = 0usize;
    while moved < EVICT_BYTES_PER_FRAME {
        let id = unsafe { host::host_tex_evict_pick() };
        if id == 0 {
            return;
        }
        let size = unsafe { host::host_tex_size(id) };
        let (w, h) = (size >> 16, size & 0xffff);
        let bytes = (w * h * 4) as usize;
        if bytes == 0
            || game_memory_bytes() + bytes > EVICT_MEMORY_LIMIT
            || room_mb() < KEEP_ROOM_MB
        {
            return;
        }
        let packed = {
            let mut scratch = SCRATCH.lock().unwrap();
            scratch.clear();
            if scratch.try_reserve(bytes).is_err() {
                return;
            }
            scratch.resize(bytes, 0);
            if unsafe { host::host_tex_evict(id, scratch.as_mut_ptr()) } == 0 {
                return;
            }
            pack(&scratch, w, h)
        };
        keep(id, packed, w, h);
        PICTURES_MOVED_OUT.fetch_add(1, Ordering::Relaxed);
        moved += bytes;
    }
}

fn may_try(tries: &AtomicU32, failed: &AtomicU32, limit: u32) -> bool {
    let frame = FRAME.load(Ordering::Relaxed);
    failed.load(Ordering::Relaxed) != frame && tries.fetch_add(1, Ordering::Relaxed) < limit
}

/// A shape part's mesh: its host id, or 0 while it waits for memory (with its data kept to try again).
#[derive(Debug, Default)]
pub struct MeshSlot {
    id: AtomicU32,
    kept: Mutex<Option<Box<(Vec<u32>, Vec<u32>)>>>,
}

impl MeshSlot {
    pub fn create(words: &[u32], indices: &[u32]) -> Self {
        let id = unsafe {
            host::host_mesh_create(words.as_ptr(), (words.len() / 3) as u32, indices.as_ptr(), indices.len() as u32)
        };
        let slot = MeshSlot { id: AtomicU32::new(id), kept: Mutex::new(None) };
        if id == 0 && !indices.is_empty() {
            let bytes = (words.len() + indices.len()) * 4;
            if SHAPE_KEPT_BYTES.load(Ordering::Relaxed) + bytes <= SHAPE_KEEP_MAX && room_mb() >= KEEP_ROOM_MB {
                SHAPE_KEPT_BYTES.fetch_add(bytes, Ordering::Relaxed);
                SHAPES_WAITING.fetch_add(1, Ordering::Relaxed);
                *slot.kept.lock().unwrap() = Some(Box::new((words.to_vec(), indices.to_vec())));
            } else {
                SHAPES_LOST.fetch_add(1, Ordering::Relaxed);
            }
        }
        slot
    }

    /// The mesh to draw (0: nothing), trying again for one that's waiting.
    pub fn get(&self) -> u32 {
        let id = self.id.load(Ordering::Relaxed);
        if id != 0 {
            return id;
        }
        let mut kept = self.kept.lock().unwrap();
        let Some(data) = kept.as_ref() else { return 0 };
        if !may_try(&SHAPE_TRIES, &SHAPE_FAILED, SHAPE_TRIES_PER_FRAME) {
            return 0;
        }
        let (words, indices) = &**data;
        let id = unsafe {
            host::host_mesh_create(words.as_ptr(), (words.len() / 3) as u32, indices.as_ptr(), indices.len() as u32)
        };
        if id == 0 {
            SHAPE_FAILED.store(FRAME.load(Ordering::Relaxed), Ordering::Relaxed);
            return 0;
        }
        let bytes = (words.len() + indices.len()) * 4;
        SHAPE_KEPT_BYTES.fetch_sub(bytes, Ordering::Relaxed);
        SHAPES_WAITING.fetch_sub(1, Ordering::Relaxed);
        SHAPES_BACK.fetch_add(1, Ordering::Relaxed);
        *kept = None;
        self.id.store(id, Ordering::Relaxed);
        id
    }
}

impl Drop for MeshSlot {
    fn drop(&mut self) {
        let id = self.id.load(Ordering::Relaxed);
        if id != 0 {
            unsafe { host::host_mesh_free(id) }
        }
        if let Some(data) = self.kept.lock().unwrap().take() {
            SHAPE_KEPT_BYTES.fetch_sub((data.0.len() + data.1.len()) * 4, Ordering::Relaxed);
            SHAPES_WAITING.fetch_sub(1, Ordering::Relaxed);
        }
    }
}

/// After uploading a picture: if the host got no memory for it, keep its pixels to upload again later.
pub fn picture_uploaded(id: u32, rgba: &[u8], w: u32, h: u32) {
    let _tag = swf::alloc_tag::Scope::new(swf::alloc_tag::KEPT);
    if id == 0 || w == 0 || h == 0 || unsafe { host::host_tex_blank(id) } == 0 {
        return;
    }
    let bytes = (w * h * 4) as usize;
    if rgba.len() < bytes || room_mb() < KEEP_ROOM_MB {
        PICTURES_LOST.fetch_add(1, Ordering::Relaxed);
        return;
    }
    let packed = pack(&rgba[..bytes], w, h);
    keep(id, packed, w, h);
}

/// Keeps a picture's packed pixels, letting go of the ones wanted longest ago while over PICTURE_KEEP_MAX.
fn keep(id: u32, mut packed: Vec<u8>, w: u32, h: u32) {
    packed.shrink_to_fit(); // (packing reserves room as it goes: up to twice what it needs)
    let kept = packed.len();
    let mut guard = PICTURES.lock().unwrap();
    let map = guard.get_or_insert_with(HashMap::new);
    if let Some(old) = map.remove(&id) {
        PICTURE_KEPT_BYTES.fetch_sub(old.0.len(), Ordering::Relaxed);
        PICTURES_WAITING.fetch_sub(1, Ordering::Relaxed);
    }
    while PICTURE_KEPT_BYTES.load(Ordering::Relaxed) + kept > PICTURE_KEEP_MAX {
        let Some(oldest) = map.iter().min_by_key(|(_, v)| v.3).map(|(k, _)| *k) else { break };
        if let Some(old) = map.remove(&oldest) {
            PICTURE_KEPT_BYTES.fetch_sub(old.0.len(), Ordering::Relaxed);
            PICTURES_WAITING.fetch_sub(1, Ordering::Relaxed);
            PICTURES_LOST.fetch_add(1, Ordering::Relaxed);
        }
    }
    if kept > PICTURE_KEEP_MAX {
        PICTURES_LOST.fetch_add(1, Ordering::Relaxed);
        return;
    }
    map.insert(id, (packed, w, h, FRAME.load(Ordering::Relaxed)));
    PICTURE_KEPT_BYTES.fetch_add(kept, Ordering::Relaxed);
    PICTURES_WAITING.fetch_add(1, Ordering::Relaxed);
}

/// The picture was freed, or the game changed it (the kept pixels are out of date): stop waiting for it.
pub fn picture_forget(id: u32) {
    if PICTURES_WAITING.load(Ordering::Relaxed) == 0 {
        return;
    }
    let mut map = PICTURES.lock().unwrap();
    if let Some(old) = map.as_mut().and_then(|m| m.remove(&id)) {
        PICTURE_KEPT_BYTES.fetch_sub(old.0.len(), Ordering::Relaxed);
        PICTURES_WAITING.fetch_sub(1, Ordering::Relaxed);
    }
}

/// Before a picture is drawn: if it's waiting and the host has memory for it now, upload it again.
pub fn picture_drawn(id: u32) {
    if PICTURES_WAITING.load(Ordering::Relaxed) == 0 {
        return;
    }
    let mut guard = PICTURES.lock().unwrap();
    let Some(map) = guard.as_mut() else { return };
    let Some((packed, w, h, wanted)) = map.get_mut(&id) else { return };
    *wanted = FRAME.load(Ordering::Relaxed); // (the game still draws it: let go of others first)
    if !may_try(&PICTURE_TRIES, &PICTURE_FAILED, PICTURE_TRIES_PER_FRAME) {
        return;
    }
    // (host_tex_blank asks for the memory again; it's still blank if there isn't any.)
    if unsafe { host::host_tex_blank(id) } != 0 {
        let mut scratch = SCRATCH.lock().unwrap();
        if !unpack(packed, *w, *h, &mut scratch) {
            return;
        }
        unsafe { host::host_tex_update(id, 0, 0, *w, *h, scratch.as_ptr(), *w * 4) };
        if unsafe { host::host_tex_blank(id) } != 0 {
            PICTURE_FAILED.store(FRAME.load(Ordering::Relaxed), Ordering::Relaxed);
            return;
        }
        PICTURES_BACK.fetch_add(1, Ordering::Relaxed);
    }
    if let Some(old) = map.remove(&id) {
        PICTURE_KEPT_BYTES.fetch_sub(old.0.len(), Ordering::Relaxed);
        PICTURES_WAITING.fetch_sub(1, Ordering::Relaxed);
    }
}

/// Reads a picture whose pixels are kept here (moved out of GPU memory, or waiting for it) from the kept copy:
/// the GPU has none. `out` gets w * h * 4 bytes, rows w * 4 apart. false if it isn't kept.
pub fn read_kept(id: u32, x: u32, y: u32, w: u32, h: u32, out: &mut [u8]) -> bool {
    if PICTURES_WAITING.load(Ordering::Relaxed) == 0 {
        return false;
    }
    let mut guard = PICTURES.lock().unwrap();
    let Some((packed, pw, ph, wanted)) = guard.as_mut().and_then(|m| m.get_mut(&id)) else { return false };
    *wanted = FRAME.load(Ordering::Relaxed);
    if x + w > *pw || y + h > *ph || out.len() < (w * h * 4) as usize {
        return false;
    }
    let mut rgba = SCRATCH.lock().unwrap();
    if !unpack(packed, *pw, *ph, &mut rgba) {
        return false;
    }
    for row in 0..h as usize {
        let from = ((y as usize + row) * *pw as usize + x as usize) * 4;
        let to = row * w as usize * 4;
        out[to..to + w as usize * 4].copy_from_slice(&rgba[from..from + w as usize * 4]);
    }
    true
}

/// Kept pictures are stored packed: cartoon art has long runs of one colour (most of all, transparent areas) and
/// rows that repeat the one above. Each op is a byte: its top 2 bits say which, its low 6 bits the count - 1
/// (1 to 64 pixels). 0: that many pixels follow; 1: the next pixel, that many times; 2: copied from the row above;
/// 3: the last pixel again, that many times.
pub fn pack(rgba: &[u8], w: u32, h: u32) -> Vec<u8> {
    let n = (w * h) as usize;
    let w = w as usize;
    let px = |i: usize| -> [u8; 4] { [rgba[i * 4], rgba[i * 4 + 1], rgba[i * 4 + 2], rgba[i * 4 + 3]] };
    let mut out = Vec::with_capacity(n / 4 + 16);
    let mut i = 0;
    let mut lit_start = usize::MAX; // where a literal op's byte is, while one is open
    while i < n {
        let p = px(i);
        let max = (n - i).min(64);
        let mut up = 0;
        if i >= w {
            while up < max && px(i + up) == px(i + up - w) {
                up += 1;
            }
        }
        let mut prev = 0;
        if i > 0 && p == px(i - 1) {
            while prev < max && px(i + prev) == p {
                prev += 1;
            }
        }
        let mut run = 1;
        while run < max && px(i + run) == p {
            run += 1;
        }
        let best = up.max(prev);
        if best >= 2 || (best == 1 && run < 3) && best > 0 {
            lit_start = usize::MAX;
            if prev >= up {
                out.push(0xC0 | (prev - 1) as u8);
                i += prev;
            } else {
                out.push(0x80 | (up - 1) as u8);
                i += up;
            }
        } else if run >= 3 {
            lit_start = usize::MAX;
            out.push(0x40 | (run - 1) as u8);
            out.extend_from_slice(&p);
            i += run;
        } else {
            if lit_start == usize::MAX || out[lit_start] & 0x3f == 63 {
                lit_start = out.len();
                out.push(0x00);
            } else {
                out[lit_start] += 1;
            }
            out.extend_from_slice(&p);
            i += 1;
        }
    }
    out
}

/// Unpacks into `out` (w * h * 4 bytes). false if the data doesn't fit (it never should).
pub fn unpack(data: &[u8], w: u32, h: u32, out: &mut Vec<u8>) -> bool {
    let n = (w * h) as usize * 4;
    let row = w as usize * 4;
    out.clear();
    out.reserve(n);
    let mut at = 0;
    while at < data.len() {
        let op = data[at];
        at += 1;
        let count = (op & 0x3f) as usize + 1;
        match op >> 6 {
            0 => {
                if at + count * 4 > data.len() {
                    return false;
                }
                out.extend_from_slice(&data[at..at + count * 4]);
                at += count * 4;
            }
            1 => {
                if at + 4 > data.len() {
                    return false;
                }
                for _ in 0..count {
                    out.extend_from_slice(&data[at..at + 4]);
                }
                at += 4;
            }
            2 => {
                if out.len() < row {
                    return false;
                }
                for _ in 0..count {
                    let from = out.len() - row;
                    out.extend_from_within(from..from + 4);
                }
            }
            _ => {
                if out.len() < 4 {
                    return false;
                }
                for _ in 0..count {
                    let from = out.len() - 4;
                    out.extend_from_within(from..from + 4);
                }
            }
        }
        if out.len() > n {
            return false;
        }
    }
    out.len() == n
}
