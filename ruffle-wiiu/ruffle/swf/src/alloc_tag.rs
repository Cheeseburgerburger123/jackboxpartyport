//! Labels for big memory blocks: which part of the engine made them. Used by the Wii U port's memory log
//! (ruffle/wiiu/src/memstat.rs), which counts every allocation; elsewhere nothing calls `big_added`, so the table
//! stays empty and the labels cost a couple of atomic stores. Lives here because every crate of the engine uses
//! `swf`.

use std::sync::atomic::{AtomicU8, Ordering};

pub const OTHER: u8 = 0;
/// While the game's scripts and timeline run (player tick).
pub const LOGIC: u8 = 1;
/// While a frame is drawn.
pub const DRAWING: u8 = 2;
/// BitmapData pixels: the engine's own copy of a picture the game made or draws into.
pub const BITMAPDATA: u8 = 3;
/// Decoding a picture from the game's files (JPEG / PNG / lossless).
pub const DECODE: u8 = 4;
/// Pictures kept for GPU memory (moved out, or waiting for it).
pub const KEPT: u8 = 5;
/// Copies made to hand a picture to the GPU.
pub const UPLOAD: u8 = 6;
/// Game files (SWF), decompressed.
pub const SWF: u8 = 7;
/// Starting the game.
pub const START: u8 = 8;
pub const COUNT: usize = 9;
pub const NAMES: [&str; COUNT] = [
    "other",
    "game logic",
    "drawing",
    "BitmapData pixels",
    "picture decoding",
    "kept for GPU",
    "GPU upload copies",
    "game files",
    "start",
];

static CURRENT: AtomicU8 = AtomicU8::new(OTHER);

/// Labels big blocks made until it's dropped (then the label before it applies again).
pub struct Scope(u8);

impl Scope {
    pub fn new(tag: u8) -> Self {
        Scope(CURRENT.swap(tag, Ordering::Relaxed))
    }
}

impl Drop for Scope {
    fn drop(&mut self) {
        CURRENT.store(self.0, Ordering::Relaxed);
    }
}

const MAX: usize = 1024;
// One thread only (the Wii U port's engine): no lock.
static mut PTR: [usize; MAX] = [0; MAX];
static mut SIZE: [usize; MAX] = [0; MAX];
static mut TAG: [u8; MAX] = [0; MAX];

pub fn big_added(p: usize, size: usize) {
    unsafe {
        let ptrs = &mut *std::ptr::addr_of_mut!(PTR);
        if let Some(i) = ptrs.iter().position(|&q| q == 0) {
            ptrs[i] = p;
            (*std::ptr::addr_of_mut!(SIZE))[i] = size;
            (*std::ptr::addr_of_mut!(TAG))[i] = CURRENT.load(Ordering::Relaxed);
        }
    }
}

pub fn big_removed(p: usize) {
    unsafe {
        let ptrs = &mut *std::ptr::addr_of_mut!(PTR);
        if let Some(i) = ptrs.iter().position(|&q| q == p) {
            ptrs[i] = 0;
        }
    }
}

/// Relabels the big block at `p` (if it is one).
pub fn mark(p: usize, tag: u8) {
    if p == 0 {
        return;
    }
    unsafe {
        let ptrs = &*std::ptr::addr_of!(PTR);
        if let Some(i) = ptrs.iter().position(|&q| q == p) {
            (*std::ptr::addr_of_mut!(TAG))[i] = tag;
        }
    }
}

/// The label of the big block at `p`, if it is one.
pub fn tag_of(p: usize) -> Option<u8> {
    unsafe {
        let ptrs = &*std::ptr::addr_of!(PTR);
        ptrs.iter().position(|&q| q == p).map(|i| (*std::ptr::addr_of!(TAG))[i])
    }
}

/// Every big block still in use: (size, label).
pub fn each(mut f: impl FnMut(usize, u8)) {
    unsafe {
        let ptrs = &*std::ptr::addr_of!(PTR);
        let sizes = &*std::ptr::addr_of!(SIZE);
        let tags = &*std::ptr::addr_of!(TAG);
        for i in 0..MAX {
            if ptrs[i] != 0 {
                f(sizes[i], tags[i]);
            }
        }
    }
}
