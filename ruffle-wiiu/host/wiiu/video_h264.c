// H.264 video through the console's own decoder (h264.rpl). Frames come out as NV12 and go into a texture as RGBA.
#include "../rw_core.h"
#include "gfx_gx2.h"
#include <coreinit/cache.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <h264/decode.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_DECODERS 8

typedef struct {
    int used;
    void* mem;
    uint8_t* fb;
    uint32_t fb_size;
    uint8_t* stream;
    uint32_t stream_size;
    uint32_t mem_size;
    uint32_t w, h;
    // the last frame the decoder gave
    uint8_t* out;
    int out_w, out_h, out_line;
} Decoder;

static Decoder g_dec[MAX_DECODERS];

// Decoding runs on a thread of its own, on another core, and the game only waits so long for it: a decoder that
// never comes back must cost the video, not freeze the game. (Cemu 2.6 doesn't return from H264DECExecute.)
static OSThread g_worker __attribute__((aligned(16)));
static uint8_t g_worker_stack[64 * 1024] __attribute__((aligned(16)));
static int g_worker_started;
static volatile Decoder* g_job;
static volatile uint32_t g_job_len;
static volatile int g_job_error, g_job_busy, g_decoder_stuck;

static int worker_main(int argc, const char** argv) {
    (void)argc;
    (void)argv;
    for (;;) {
        Decoder* d = (Decoder*)g_job;
        if (!d) {
            OSSleepTicks(OSMicrosecondsToTicks(200));
            continue;
        }
        H264Error e = H264DECSetBitstream(d->mem, d->stream, g_job_len, 0.0);
        if (e == H264_ERROR_OK) e = H264DECExecute(d->mem, d->fb);
        g_job_error = (int)e;
        g_job = NULL;
        __sync_synchronize();
        g_job_busy = 0;
    }
    return 0;
}

static H264Error run_decode(Decoder* d, uint32_t len) {
    if (g_decoder_stuck) return H264_ERROR_GENERIC;
    if (!g_worker_started) {
        if (!OSCreateThread(&g_worker, worker_main, 0, NULL, g_worker_stack + sizeof(g_worker_stack), sizeof(g_worker_stack), 15,
                            OS_THREAD_ATTRIB_AFFINITY_CPU2 | OS_THREAD_ATTRIB_DETACHED))
            return H264_ERROR_GENERIC;
        OSResumeThread(&g_worker);
        g_worker_started = 1;
    }
    g_job_len = len;
    g_job_busy = 1;
    __sync_synchronize();
    g_job = d;
    for (uint64_t waited = 0; g_job_busy; waited++) {
        OSSleepTicks(OSMicrosecondsToTicks(250));
        if (waited > 8000) { // 2 s
            g_decoder_stuck = 1;
            plat_log(0, "H.264: the decoder isn't responding, so this game's H.264 video won't play");
            return H264_ERROR_GENERIC;
        }
    }
    return (H264Error)g_job_error;
}

static void on_output(H264DecodeOutput* output) {
    Decoder* d = (Decoder*)output->userMemory; // (SetParam took a pointer to this, but the value itself comes back)
    if (output->frameCount <= 0 || !d) return;
    H264DecodeResult* r = output->decodeResults[output->frameCount - 1];
    d->out = (uint8_t*)r->framebuffer;
    d->out_w = r->width;
    d->out_h = r->height;
    d->out_line = r->nextLine;
}

// A closed decoder's memory is kept for the next one: big blocks are hard to get back once the game has
// spread its own allocations over the heap (Jackbox: the second video ran out of memory, every time).
#define KEPT_BLOCKS 2
static void* g_kept[KEPT_BLOCKS];
static uint32_t g_kept_size[KEPT_BLOCKS];

static void keep_memory(void* p, uint32_t size) {
    int smallest = 0;
    for (int i = 0; i < KEPT_BLOCKS; i++) {
        if (!g_kept[i]) {
            g_kept[i] = p;
            g_kept_size[i] = size;
            return;
        }
        if (g_kept_size[i] < g_kept_size[smallest]) smallest = i;
    }
    if (size > g_kept_size[smallest]) {
        free(g_kept[smallest]);
        g_kept[smallest] = p;
        g_kept_size[smallest] = size;
    } else {
        free(p);
    }
}

// The smallest kept block of at least `size` bytes (and its real size), or NULL.
static void* take_kept_memory(uint32_t size, uint32_t* got) {
    int best = -1;
    for (int i = 0; i < KEPT_BLOCKS; i++)
        if (g_kept[i] && g_kept_size[i] >= size && (best < 0 || g_kept_size[i] < g_kept_size[best])) best = i;
    if (best < 0) return NULL;
    void* p = g_kept[best];
    *got = g_kept_size[best];
    g_kept[best] = NULL;
    g_kept_size[best] = 0;
    return p;
}

// The lowest H.264 level whose frame size limit fits w x h: the decoder's memory is sized for the level's
// largest pictures, so 4.2 for every video asked ~39 MB even for 640x360 (level 3.0 covers that).
static int level_for(uint32_t w, uint32_t h) {
    uint32_t mbs = ((w + 15) / 16) * ((h + 15) / 16);
    if (mbs <= 1620) return 30;
    if (mbs <= 3600) return 31;
    if (mbs <= 5120) return 32;
    return 42;
}

static void close_decoder(Decoder* d) {
    if (!d->used) return;
    if (g_decoder_stuck) { // it may still be using its memory
        memset(d, 0, sizeof(*d));
        return;
    }
    H264DECFlush(d->mem);
    H264DECEnd(d->mem);
    H264DECClose(d->mem);
    keep_memory(d->mem, d->mem_size); // (the picture buffer is part of it)
    free(d->stream);
    memset(d, 0, sizeof(*d));
}

// The decoder's own memory has to pass the system's check, so a block that fails is held while the next one is taken.
static void* alloc_decoder_memory(uint32_t size) {
    void* refused[4];
    int nrefused = 0;
    void* p = memalign(0x100, size);
    while (p && H264DECCheckMemSegmentation(p, size) != H264_ERROR_OK) {
        if (nrefused == 4) {
            free(p);
            p = NULL;
            break;
        }
        refused[nrefused++] = p;
        p = memalign(0x100, size);
    }
    while (nrefused) free(refused[--nrefused]);
    return p;
}

void gfx_h264_close(uint32_t id) {
    if (id && id <= MAX_DECODERS) close_decoder(&g_dec[id - 1]);
}

// The app is closing (HOME > Close Software, power): the system has already shut the decoder down, so
// decoders are only forgotten from now on, never called (as when one stops answering).
void gfx_h264_abandon(void) {
    g_decoder_stuck = 1;
}

void gfx_h264_reset(void) {
    for (int i = 0; i < MAX_DECODERS; i++) close_decoder(&g_dec[i]);
}

// w's top 16 bits: the level the stream itself asks for (0: none given), when it's above what its size needs.
uint32_t gfx_h264_open(uint32_t w, uint32_t h) {
    int asked = (int)(w >> 16);
    w &= 0xffffu;
    uint32_t id = 0;
    if (g_decoder_stuck) return 0;
    for (uint32_t i = 0; i < MAX_DECODERS; i++)
        if (!g_dec[i].used) {
            id = i + 1;
            break;
        }
    if (!id) return 0;
    Decoder* d = &g_dec[id - 1];
    uint32_t aw = (w + 15) & ~15u, ah = (h + 15) & ~15u, size = 0;
    // (Level 4.2 covers 1080p. The memory comes from malloc: the system heap has little left, and the console
    // ran out there on a 256x192 video.)
    int level = level_for(w, h);
    // A stream marked with a higher level than its size needs gave no pictures at all on a decoder opened for the
    // lower one (a 640x360 video marked 3.1 stayed black). (Capped at 4.2: above that the memory asked is too much.)
    if (asked > level) level = asked > 42 ? 42 : asked;
    H264Error e = H264DECMemoryRequirement(100, level, (int32_t)aw, (int32_t)ah, &size);
    char m[120];
    if (e != H264_ERROR_OK || !size) {
        snprintf(m, sizeof(m), "H.264: no decoder for %ux%u (error %x)", (unsigned)w, (unsigned)h, (unsigned)e);
        plat_log(1, m);
        return 0;
    }
    uint32_t pitch = (aw + 255) & ~255u;
    d->fb_size = pitch * ah * 3 / 2;
    // The picture buffer goes at the end of the decoder's own block, so a kept block brings both back. It used to be
    // a separate allocation: with the heap nearly full that small one failed, and from then on every new video (each
    // loop of a background, the credits) stayed black (Quiplash 3's last round).
    uint32_t fb_at = (size + 0xff) & ~0xffu, total = fb_at + d->fb_size;
    uint32_t mem_size = total;
    d->mem = take_kept_memory(total, &mem_size);
    if (!d->mem) {
        d->mem = alloc_decoder_memory(total);
        mem_size = total;
    }
    if (!d->mem) { // the kept blocks were all too small: give them back and try once more
        for (int i = 0; i < KEPT_BLOCKS; i++) {
            free(g_kept[i]);
            g_kept[i] = NULL;
            g_kept_size[i] = 0;
        }
        d->mem = alloc_decoder_memory(total);
    }
    d->mem_size = mem_size;
    if (!d->mem) {
        snprintf(m, sizeof(m), "H.264: out of memory for %ux%u (decoder %u KB + picture %u KB)", (unsigned)w, (unsigned)h,
                 (unsigned)(size >> 10), (unsigned)(d->fb_size >> 10));
        plat_log(1, m);
        memset(d, 0, sizeof(*d));
        return 0;
    }
    d->fb = (uint8_t*)d->mem + fb_at;
    snprintf(m, sizeof(m), "H.264: decoder for %ux%u (level %d.%d), %u KB", (unsigned)w, (unsigned)h, level / 10, level % 10,
             (unsigned)(size >> 10));
    plat_log(2, m);
    OSSleepTicks(OSMillisecondsToTicks(100)); // lets the log thread save that, in case the decoder never comes back
    d->w = w;
    d->h = h;
    static Decoder* user[MAX_DECODERS];
    user[id - 1] = d;
    e = H264DECInitParam((int32_t)size, d->mem);
    if (e == H264_ERROR_OK) e = H264DECSetParam_FPTR_OUTPUT(d->mem, on_output);
    if (e == H264_ERROR_OK) e = H264DECSetParam_OUTPUT_PER_FRAME(d->mem, 1);
    if (e == H264_ERROR_OK) e = H264DECSetParam_USER_MEMORY(d->mem, (void**)&user[id - 1]);
    if (e == H264_ERROR_OK) e = H264DECOpen(d->mem);
    if (e == H264_ERROR_OK) e = H264DECBegin(d->mem);
    d->used = 1;
    if (e != H264_ERROR_OK) {
        snprintf(m, sizeof(m), "H.264: decoder didn't start (error %x)", (unsigned)e);
        plat_log(1, m);
        close_decoder(d);
        return 0;
    }
    return id;
}

// 0..255 by table lookup: the compare-and-branch version was about a third of the conversion's time, and the
// conversion of background videos (10 ms a picture) a good part of each frame in Quiplash 3. Sums >> 8 stay
// within -300..560.
#define CLIP_OFFSET 384
static uint8_t g_clip[1024];

static void init_clip(void) {
    if (g_clip[1023]) return;
    for (int i = 0; i < 1024; i++) {
        int v = i - CLIP_OFFSET;
        g_clip[i] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
    }
}

#define CLIP(v) ((uint32_t)g_clip[((v) >> 8) + CLIP_OFFSET])

// Returns 1 if a new picture went into the texture. half: the texture is half the video's size (the GamePad's
// background: a quarter of the conversion work); tex 0: decoded but not converted (pictures skipped to save time).
int gfx_h264_decode_ex(uint32_t id, uint32_t tex, const uint8_t* data, uint32_t len, int half) {
    if (!id || id > MAX_DECODERS || !g_dec[id - 1].used || g_decoder_stuck) return 0;
    Decoder* d = &g_dec[id - 1];
    if (len + 16 > d->stream_size) {
        free(d->stream);
        d->stream_size = (len + 16 + 65535) & ~65535u;
        d->stream = (uint8_t*)memalign(0x100, d->stream_size);
        if (!d->stream) {
            d->stream_size = 0;
            return 0;
        }
    }
    memcpy(d->stream, data, len);
    memset(d->stream + len, 0, 16);
    DCFlushRange(d->stream, len + 16);
    d->out = NULL;
    OSTime t0 = OSGetSystemTime();
    H264Error e = run_decode(d, len);
    if (e != H264_ERROR_OK) { // (any error: a stream the decoder refuses otherwise only shows as black)
        static int reported;
        if (reported++ < 5) {
            char m[80];
            snprintf(m, sizeof(m), "H.264: decoding failed (error %x)", (unsigned)e);
            plat_log(1, m);
        }
    }
    if (!d->out) return 0;
    static int first_picture;
    if (!first_picture++) {
        char m[80];
        snprintf(m, sizeof(m), "H.264: first picture decoded, %dx%d", d->out_w, d->out_h);
        plat_log(2, m);
    }
    if (!tex) return 1;
    DCInvalidateRange(d->fb, d->fb_size);
    int w = d->out_w < (int)d->w ? d->out_w : (int)d->w;
    int h = d->out_h < (int)d->h ? d->out_h : (int)d->h;
    OSTime t1 = OSGetSystemTime();
    if (half) {
        uint32_t pitch = 0;
        uint8_t* dst = gfx_tex_update_begin(tex, 0, 0, &pitch);
        if (!dst) return 0;
        init_clip();
        const uint8_t* yp = d->out;
        const uint8_t* uvp = d->out + (size_t)d->out_line * ((d->out_h + 15) & ~15);
        for (int y = 0; y < h / 2; y++) {
            const uint8_t* yl = yp + (size_t)(y * 2) * d->out_line;
            const uint8_t* uvl = uvp + (size_t)y * d->out_line;
            uint32_t* o = (uint32_t*)(dst + (size_t)y * pitch);
            for (int x = 0; x < w / 2; x++) {
                int u = (int)uvl[x * 2] - 128, v = (int)uvl[x * 2 + 1] - 128;
                int c = 298 * ((int)yl[x * 2] - 16) + 128;
                o[x] = CLIP(c + 409 * v) << 24 | CLIP(c - 100 * u - 208 * v) << 16 | CLIP(c + 516 * u) << 8 | 255u;
            }
        }
        gfx_tex_update_end(tex, 0, (uint32_t)(h / 2));
        return 1;
    }
    // Straight into the texture (no copy in between), two pixels per step sharing one U/V pair.
    uint32_t pitch = 0;
    uint8_t* dst = gfx_tex_update_begin(tex, 0, 0, &pitch);
    if (!dst) return 0;
    init_clip();
    const uint8_t* yp = d->out;
    const uint8_t* uvp = d->out + (size_t)d->out_line * ((d->out_h + 15) & ~15);
    for (int y = 0; y < h; y++) {
        const uint8_t* yl = yp + (size_t)y * d->out_line;
        const uint8_t* uvl = uvp + (size_t)(y / 2) * d->out_line;
        uint32_t* o = (uint32_t*)(dst + (size_t)y * pitch);
        int x = 0;
        for (; x + 1 < w; x += 2) {
            int u = (int)uvl[x] - 128, v = (int)uvl[x + 1] - 128;
            int rv = 409 * v + 128, gv = 128 - 100 * u - 208 * v, bu = 516 * u + 128;
            int c0 = 298 * ((int)yl[x] - 16), c1 = 298 * ((int)yl[x + 1] - 16);
            o[x] = CLIP(c0 + rv) << 24 | CLIP(c0 + gv) << 16 | CLIP(c0 + bu) << 8 | 255u;
            o[x + 1] = CLIP(c1 + rv) << 24 | CLIP(c1 + gv) << 16 | CLIP(c1 + bu) << 8 | 255u;
        }
        if (x < w) {
            int u = (int)uvl[x & ~1] - 128, v = (int)uvl[x | 1] - 128;
            int c = 298 * ((int)yl[x] - 16) + 128;
            o[x] = CLIP(c + 409 * v) << 24 | CLIP(c - 100 * u - 208 * v) << 16 | CLIP(c + 516 * u) << 8 | 255u;
        }
    }
    gfx_tex_update_end(tex, 0, (uint32_t)h);
    OSTime t2 = OSGetSystemTime();
    static uint32_t frames;
    static uint64_t decode_us, convert_us;
    decode_us += (uint64_t)OSTicksToMicroseconds(t1 - t0);
    convert_us += (uint64_t)OSTicksToMicroseconds(t2 - t1);
    if (++frames == 120) {
        char m[120];
        snprintf(m, sizeof(m), "H.264: %dx%d, decode %u.%u ms, convert %u.%u ms per picture", w, h,
                 (unsigned)(decode_us / 120000), (unsigned)(decode_us / 12000 % 10), (unsigned)(convert_us / 120000),
                 (unsigned)(convert_us / 12000 % 10));
        plat_log(2, m);
        frames = 0;
        decode_us = convert_us = 0;
    }
    return 1;
}

// The texture the game's videos last drew into, and when (the GamePad shows it when it has no video of its own).
static uint32_t g_game_tex, g_game_tex_serial;
static OSTime g_game_tex_time;

int gfx_h264_decode(uint32_t id, uint32_t tex, const uint8_t* data, uint32_t len) {
    int r = gfx_h264_decode_ex(id, tex, data, len, 0);
    if (r && tex) {
        g_game_tex = tex;
        g_game_tex_serial = gfx_tex_serial(tex);
        g_game_tex_time = OSGetSystemTime();
    }
    return r;
}

uint32_t gfx_h264_game_tex(uint32_t max_ms, uint32_t* serial) {
    if (!g_game_tex || (uint32_t)OSTicksToMilliseconds(OSGetSystemTime() - g_game_tex_time) > max_ms) return 0;
    *serial = g_game_tex_serial;
    return g_game_tex;
}
