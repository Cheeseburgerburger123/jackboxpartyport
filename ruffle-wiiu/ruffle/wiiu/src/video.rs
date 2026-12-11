//! Video: the engine's software decoders, and H.264 through the console's own decoder.

use crate::host;
use crate::render::{Texture, as_texture};
use ruffle_render::backend::RenderBackend;
use ruffle_render::bitmap::{BitmapHandle, BitmapInfo};
use ruffle_video::VideoStreamHandle;
use ruffle_video::backend::VideoBackend;
use ruffle_video::error::Error;
use ruffle_video::frame::{EncodedFrame, FrameDependency};
use ruffle_video_software::backend::SoftwareVideoBackend;
use slotmap::SlotMap;
use std::sync::Arc;
use swf::{VideoCodec, VideoDeblocking};

struct H264Stream {
    decoder: u32,
    /// The picture (a GPU texture). Let go when the stream looks finished, so its memory comes back once the
    /// game lets go of it too; made again if the stream is decoded after all.
    bitmap: Option<BitmapHandle>,
    size: (u32, u32),
    /// The H.264 level the stream says it needs (10 = 1.0, 31 = 3.1), 0 until its configuration comes; the decoder
    /// is opened for at least that.
    level: u32,
    /// How many bytes hold each unit's length (set by the configuration data).
    length_size: usize,
    /// The stream's parameter sets, to send again if the decoder has to be opened again.
    sets: Vec<u8>,
    /// What to send ahead of the next frame.
    parameters: Vec<u8>,
    last_used: u64,
}

impl Drop for H264Stream {
    fn drop(&mut self) {
        unsafe { host::host_h264_close(self.decoder) }
    }
}

enum Stream {
    Software(VideoStreamHandle),
    H264(H264Stream),
}

/// The engine never says a stream has ended, so a video that replays would keep adding decoders of about 40 MB each.
const MAX_LIVE_DECODERS: usize = 2;
/// Streams that keep their picture. Every replay of a video (a looping background) registers a new stream,
/// and each kept a texture forever: GPU memory filled up over a game (garbage in Quiplash 3's final round)
/// until new videos couldn't start. Older streams give their picture back; the game's own reference to
/// the last frame keeps it alive while it's still on screen.
const MAX_STREAMS_WITH_PICTURES: usize = 4;

pub struct HostVideoBackend {
    software: SoftwareVideoBackend,
    streams: SlotMap<VideoStreamHandle, Stream>,
    clock: u64,
}

/// The level the host opens a decoder for from the picture size alone (as level_for in host/wiiu/video_h264.c).
fn level_for(w: u32, h: u32) -> u32 {
    let mbs = w.div_ceil(16) * h.div_ceil(16);
    match mbs {
        0..=1620 => 30,
        1621..=3600 => 31,
        3601..=5120 => 32,
        _ => 42,
    }
}

impl HostVideoBackend {
    pub fn new() -> Self {
        Self { software: SoftwareVideoBackend::new(), streams: SlotMap::with_key(), clock: 0 }
    }

    fn live_decoders(&mut self) -> impl Iterator<Item = &mut H264Stream> {
        self.streams.values_mut().filter_map(|s| match s {
            Stream::H264(h) if h.decoder != 0 => Some(h),
            _ => None,
        })
    }

    fn close_oldest_decoder(&mut self) -> bool {
        let Some(s) = self.live_decoders().min_by_key(|s| s.last_used) else { return false };
        unsafe { host::host_h264_close(s.decoder) }
        s.decoder = 0;
        s.parameters = s.sets.clone();
        true
    }

    fn open_decoder(&mut self, w: u32, h: u32, level: u32) -> u32 {
        while self.live_decoders().count() >= MAX_LIVE_DECODERS {
            self.close_oldest_decoder();
        }
        loop {
            let decoder = unsafe { host::host_h264_open(w & 0xffff | level.min(0xffff) << 16, h) };
            if decoder != 0 || !self.close_oldest_decoder() {
                return decoder;
            }
        }
    }

    /// Releases the decoders and pictures of all but the most recently used streams.
    fn release_old_streams(&mut self) {
        let mut used: Vec<u64> = self
            .streams
            .values()
            .filter_map(|s| match s {
                Stream::H264(h) if h.bitmap.is_some() || h.decoder != 0 => Some(h.last_used),
                _ => None,
            })
            .collect();
        if used.len() <= MAX_STREAMS_WITH_PICTURES {
            return;
        }
        used.sort_unstable_by(|a, b| b.cmp(a));
        let cutoff = used[MAX_STREAMS_WITH_PICTURES - 1];
        let mut released = 0;
        for s in self.streams.values_mut() {
            if let Stream::H264(h) = s
                && h.last_used < cutoff
                && (h.bitmap.is_some() || h.decoder != 0)
            {
                if h.decoder != 0 {
                    unsafe { host::host_h264_close(h.decoder) }
                    h.decoder = 0;
                }
                h.bitmap = None;
                h.parameters = h.sets.clone();
                released += 1;
            }
        }
        if released > 0 {
            host::log(2, &format!("video: released {released} finished stream(s)"));
        }
    }
}

impl VideoBackend for HostVideoBackend {
    fn register_video_stream(
        &mut self,
        num_frames: u32,
        size: (u16, u16),
        codec: VideoCodec,
        filter: VideoDeblocking,
    ) -> Result<VideoStreamHandle, Error> {
        let stream = if codec == VideoCodec::H264 {
            let (w, h) = (size.0.max(1) as u32, size.1.max(1) as u32);
            let decoder = self.open_decoder(w, h, 0);
            if decoder == 0 {
                return Err(Error::UnsupportedCodec(codec));
            }
            self.clock += 1;
            Stream::H264(H264Stream {
                decoder,
                bitmap: Some(BitmapHandle(Arc::new(Texture::new_empty(w, h)))),
                size: (w, h),
                level: 0,
                length_size: 0,
                sets: Vec::new(),
                parameters: Vec::new(),
                last_used: self.clock,
            })
        } else {
            Stream::Software(self.software.register_video_stream(num_frames, size, codec, filter)?)
        };
        let handle = self.streams.insert(stream);
        self.release_old_streams();
        Ok(handle)
    }

    fn configure_video_stream_decoder(
        &mut self,
        stream: VideoStreamHandle,
        configuration_data: &[u8],
    ) -> Result<(), Error> {
        match self.streams.get_mut(stream).ok_or(Error::VideoStreamIsNotRegistered)? {
            Stream::Software(inner) => self.software.configure_video_stream_decoder(*inner, configuration_data),
            Stream::H264(s) => {
                // AVC configuration: lengths' size at 4, then the sets, each with a 2-byte length.
                let c = configuration_data;
                if c.len() < 7 {
                    return Ok(());
                }
                s.length_size = (c[4] & 3) as usize + 1;
                // The level the stream asks for: a decoder opened for less gives no pictures, so it's opened again
                // (when the next frame is decoded).
                let level = c[3] as u32;
                if level > s.level {
                    let had = s.level.max(level_for(s.size.0, s.size.1));
                    s.level = level;
                    if s.decoder != 0 && level > had {
                        unsafe { host::host_h264_close(s.decoder) }
                        s.decoder = 0;
                    }
                }
                s.sets.clear();
                s.parameters.clear();
                let mut at = 5;
                for _ in 0..2 {
                    let Some(&count) = c.get(at) else { break };
                    let count = if at == 5 { count & 0x1f } else { count };
                    at += 1;
                    for _ in 0..count {
                        if at + 2 > c.len() {
                            return Ok(());
                        }
                        let len = c[at] as usize * 256 + c[at + 1] as usize;
                        at += 2;
                        if at + len > c.len() {
                            return Ok(());
                        }
                        s.sets.extend_from_slice(&[0, 0, 0, 1]);
                        s.sets.extend_from_slice(&c[at..at + len]);
                        at += len;
                    }
                }
                s.parameters = s.sets.clone();
                Ok(())
            }
        }
    }

    fn preload_video_stream_frame(
        &mut self,
        stream: VideoStreamHandle,
        encoded_frame: EncodedFrame<'_>,
    ) -> Result<FrameDependency, Error> {
        match self.streams.get(stream).ok_or(Error::VideoStreamIsNotRegistered)? {
            Stream::Software(inner) => self.software.preload_video_stream_frame(*inner, encoded_frame),
            Stream::H264(s) => {
                let nal = encoded_frame.data.get(s.length_size).map_or(0, |b| b & 0x1f);
                Ok(if nal == 5 { FrameDependency::None } else { FrameDependency::Past })
            }
        }
    }

    fn decode_video_stream_frame(
        &mut self,
        stream: VideoStreamHandle,
        encoded_frame: EncodedFrame<'_>,
        renderer: &mut dyn RenderBackend,
    ) -> Result<BitmapInfo, Error> {
        // A stream whose decoder was given up for another one gets one back (a clean picture needs the next key frame).
        if let Some(Stream::H264(s)) = self.streams.get(stream)
            && s.decoder == 0
        {
            let (w, h) = s.size;
            let level = s.level;
            let decoder = self.open_decoder(w, h, level);
            if let Some(Stream::H264(s)) = self.streams.get_mut(stream) {
                s.decoder = decoder;
            }
        }
        self.clock += 1;
        let clock = self.clock;
        match self.streams.get_mut(stream).ok_or(Error::VideoStreamIsNotRegistered)? {
            Stream::Software(inner) => self.software.decode_video_stream_frame(*inner, encoded_frame, renderer),
            Stream::H264(s) => {
                s.last_used = clock;
                // Length-prefixed units to start-code-prefixed ones, as the decoder wants.
                let data = encoded_frame.data;
                let mut annex = std::mem::take(&mut s.parameters);
                annex.reserve(data.len() + 16);
                let mut at = 0;
                while s.length_size > 0 && at + s.length_size <= data.len() {
                    let len = data[at..at + s.length_size].iter().fold(0usize, |v, b| v << 8 | *b as usize);
                    at += s.length_size;
                    let end = (at + len).min(data.len());
                    annex.extend_from_slice(&[0, 0, 0, 1]);
                    annex.extend_from_slice(&data[at..end]);
                    at = end;
                }
                let bitmap = s
                    .bitmap
                    .get_or_insert_with(|| BitmapHandle(Arc::new(Texture::new_empty(s.size.0, s.size.1))))
                    .clone();
                let tex = as_texture(&bitmap).id;
                // (No new picture yet, the decoder holding it back to reorder: the last one stays up.)
                unsafe { host::host_h264_decode(s.decoder, tex, annex.as_ptr(), annex.len() as u32) };
                Ok(BitmapInfo { handle: bitmap, width: s.size.0, height: s.size.1 })
            }
        }
    }
}
