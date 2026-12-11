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
/// (Raised from 32 MB: late in a Quiplash 3 game the 32 were full and 132 more pictures were lost. The game's memory
/// had ~180 MB to spare, of its 752 MB.)
const PICTURE_KEEP_MAX: usize = 96 << 20;
/// Pictures are moved out of GPU memory (see evict_step) only while the game's memory stays below this, so it keeps
/// room of its own below the host's 752 MB.
const EVICT_MEMORY_LIMIT: usize = 680 << 20;
/// Most moved out in a frame (copying costs a little time).
const EVICT_BYTES_PER_FRAME: usize = 4 << 20;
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

/// Pictures waiting, by host texture id: their pixels (RGBA, rows w * 4 apart), width and height.
static PICTURES: Mutex<Option<HashMap<u32, (Vec<u8>, u32, u32)>>> = Mutex::new(None);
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
                     brought back so far {sb} shape parts, {pb} pictures; not kept (limit reached) {sl} shape parts, \
                     {pl} pictures; pictures moved out of GPU memory so far {po}",
                    SHAPE_KEPT_BYTES.load(Ordering::Relaxed) >> 10,
                    PICTURE_KEPT_BYTES.load(Ordering::Relaxed) >> 10
                ),
            );
        }
    }
    evict_step();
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
            || PICTURE_KEPT_BYTES.load(Ordering::Relaxed) + bytes > PICTURE_KEEP_MAX
            || game_memory_bytes() + bytes > EVICT_MEMORY_LIMIT
        {
            return;
        }
        let mut pixels = Vec::new();
        if pixels.try_reserve_exact(bytes).is_err() {
            return;
        }
        pixels.resize(bytes, 0);
        if unsafe { host::host_tex_evict(id, pixels.as_mut_ptr()) } == 0 {
            return;
        }
        let mut map = PICTURES.lock().unwrap();
        let old = map.get_or_insert_with(HashMap::new).insert(id, (pixels, w, h));
        PICTURE_KEPT_BYTES.fetch_add(bytes, Ordering::Relaxed);
        match old {
            Some(old) => {
                PICTURE_KEPT_BYTES.fetch_sub(old.0.len(), Ordering::Relaxed);
            }
            None => {
                PICTURES_WAITING.fetch_add(1, Ordering::Relaxed);
            }
        }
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
            if SHAPE_KEPT_BYTES.load(Ordering::Relaxed) + bytes <= SHAPE_KEEP_MAX {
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
    if id == 0 || w == 0 || h == 0 || unsafe { host::host_tex_blank(id) } == 0 {
        return;
    }
    let bytes = (w * h * 4) as usize;
    if rgba.len() < bytes || PICTURE_KEPT_BYTES.load(Ordering::Relaxed) + bytes > PICTURE_KEEP_MAX {
        PICTURES_LOST.fetch_add(1, Ordering::Relaxed);
        return;
    }
    let mut map = PICTURES.lock().unwrap();
    let old = map.get_or_insert_with(HashMap::new).insert(id, (rgba[..bytes].to_vec(), w, h));
    PICTURE_KEPT_BYTES.fetch_add(bytes, Ordering::Relaxed);
    match old {
        Some(old) => {
            PICTURE_KEPT_BYTES.fetch_sub(old.0.len(), Ordering::Relaxed);
        }
        None => {
            PICTURES_WAITING.fetch_add(1, Ordering::Relaxed);
        }
    }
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
    let Some((rgba, w, h)) = map.get(&id) else { return };
    if !may_try(&PICTURE_TRIES, &PICTURE_FAILED, PICTURE_TRIES_PER_FRAME) {
        return;
    }
    // (host_tex_blank asks for the memory again; it's still blank if there isn't any.)
    if unsafe { host::host_tex_blank(id) } != 0 {
        unsafe { host::host_tex_update(id, 0, 0, *w, *h, rgba.as_ptr(), *w * 4) };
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
    let guard = PICTURES.lock().unwrap();
    let Some((rgba, pw, ph)) = guard.as_ref().and_then(|m| m.get(&id)) else { return false };
    if x + w > *pw || y + h > *ph || out.len() < (w * h * 4) as usize {
        return false;
    }
    for row in 0..h as usize {
        let from = ((y as usize + row) * *pw as usize + x as usize) * 4;
        let to = row * w as usize * 4;
        out[to..to + w as usize * 4].copy_from_slice(&rgba[from..from + w as usize * 4]);
    }
    true
}
