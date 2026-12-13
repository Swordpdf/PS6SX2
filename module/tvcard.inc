/* tvcard.inc - ps6sx2 step 3 (2026-12-11): our own picture on the in-game games console's screen (included by
 * dcbprobe.inc; the worker's dcbp_poll starts it). A test switch, OFF unless /data/ps5-fg/switches/tvcard is there.
 *
 * What the console checks on the owner's Pro (runs/ps6sx2/TV-DESIGN.md) found:
 *  - the game's bindless descriptor heap: 0x1004279fa0, 4 MiB, 32-byte entries, CPU-writable;
 *  - while the in-game console is on, its home screen is a 2048x2048 render target (format 130, swizzle 27, DCC on, in
 *    the 0x800... GPU-only region) with exactly one heap entry matching TV_SIG below; none while it is off. Its address
 *    and entry move at each console-on;
 *  - pointing that entry at another image changes what the console's screen shows, and a linear (swizzle 0) image works.
 *  - the CPU must NEVER write the 0x800... GPU-only memory itself: every route was refused, hung, or (direct map) panicked
 *    the console. So the picture lives in memory of our own: a GPU-mapped block from the module's allocator.
 *
 * The thread (every 250 ms): with the switch on, finds the console's entry and points it at our 640x448 RGBA8 picture
 * (the console's own format, linear, DCC off), keeping the game's 8 words; a new console-on gets the same. The picture is
 * /data/ps5-fg/tvcard.rgba when that file is exactly 640*448*4 bytes, else a test card drawn here, whose stripe moves
 * every tick (a CPU update the GPU must see: cache lines flushed after each write). Switch off: each entry that still
 * holds our words gets the game's back. An entry the game rewrote meanwhile is left alone. Nothing runs on the worker.
 *
 * Step 4a (frames from outside): a second thread takes frames over TCP - it listens on port 9130, or, when
 * /data/ps5-fg/tvsrc.txt holds "a.b.c.d port", connects out to that address. A frame = a 16-byte header ("TVF1",
 * u16 width 640, u16 height 448, u32 sequence, u32 bytes = 1146880) + the RGBA8 rows. Two pictures: each frame goes into
 * the one not shown, then the entry's words 0..3 (its address) are swapped to it in one 16-byte store.
 *
 * Step 5 (pad, 2026-12-11): "play" - hold L2 + R2 and click the touchpad while the console's screen shows streamed
 * frames (again to stop; it also stops when the frames stop). While playing, the game gets no buttons, sticks, triggers
 * or touches (menu.inc's pad hook masks them), and the controller goes to the frame source on the same TCP connection:
 * 16 bytes "TVP1", u32 ScePadData buttons, u8 lx ly rx ry l2 r2, 2 zero bytes, at each change and every 100 ms
 * (send with MSG_DONTWAIT: the game's pad read never waits on the network). A zero state is sent when play stops. */

#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/time.h>

#define TV_FLAG "/data/ps5-fg/switches/tvcard"
#define TV_FILE "/data/ps5-fg/tvcard.rgba"
#define TV_LOG "/data/ps5-fg/logs/ps5-worker.txt"
#define TV_HEAP 0x1004279fa0ull
#define TV_HEAP_BYTES (4ull << 20)
#define TV_W 640u
#define TV_H 448u
#define TV_PITCH (TV_W * 4u) /* a linear image's rows are 256-byte aligned: 2560 already is */
#define TV_BYTES (TV_PITCH * TV_H)
/* the stream's pictures: three 2 MiB apart in one block (tvgs13: three, as the GS now puts a frame in at every vsync -
 * the one written next was shown two frames ago); each has room past its rows (a GPU reading the rows wider than we
 * think still reads our own memory) */
#define TV_NSTREAM 3
#define TV_PIC_STRIDE (2u << 20)
#define TV_ALLOC (TV_NSTREAM * TV_PIC_STRIDE)
/* ps6sx2 phase E (tvgs13): the console's Games page. With /data/ps5-fg/switches/tvpage the console screen shows our own
 * page (four 1280x720 RGBA8 pictures drawn on the PC, runs/ps6sx2/page/make_pages.py -> /data/ps5-fg/tvpage/page1..4.rgba:
 * tile 1 PS6SX2, tile 2 PS6SX3, tile 3 PS6SX4 selected, 4 = "Starting PS6SX2"). The game's dashboard keeps the controller
 * (left / right move its own selection, which the page follows - TV_PROMPT); X on tile 1 = PS6SX2: the PS2 (the
 * frame source boots fresh), L2 + R2 + touchpad = back to the page (the PS2 pauses). Pictures 3..6 = the pages. */
#define TV_PAGE_FLAG "/data/ps5-fg/switches/tvpage"
#define TV_PAGE_DIR "/data/ps5-fg/tvpage"
#define TV_PAGES 4
#define TV_PAGE_W 1280u
#define TV_PAGE_H 720u
#define TV_PAGE_BYTES (TV_PAGE_W * 4u * TV_PAGE_H) /* rows of 5120 bytes: 256-byte aligned */
#define TV_PAGE_STRIDE (4u << 20)
#define TV_PAGE_PIC(n) (TV_NSTREAM + (n))
/* the dashboard's prompt line ("Console (DeZombifier)"): the game formats the selected game's name into this static buffer
 * at each selection change (found 12-12, runs/ps6sx2/tools/promptwatch.py); it keeps its last text after the console
 * closes - the screen's on/off comes from the entries (tv_tick) */
#define TV_PROMPT (GAME_BASE + 0xafa7ee8ull)
#define TV_CROSS 0x4000u
#define TV_PORT 9130
#define TV_SRC "/data/ps5-fg/tvsrc.txt"
#define TV_MAGIC 0x31465654u /* "TVF1" */
/* 12-12 00:59 (tvgs1): the core payload stopped with our connection still in its listen queue; the next send() on it
   raised SIGPIPE, whose default action ended the game. Every TV socket gets SO_NOSIGPIPE and every send MSG_NOSIGNAL. */
#ifndef SO_NOSIGPIPE
#define SO_NOSIGPIPE 0x0800
#endif
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0x20000
#endif
static void tv_nosigpipe(int fd)
{
    const int one = 1;
    if (fd >= 0)
        (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
}
#define TV_MAX_SLOTS 4
#define TV_STACK_BYTES (64u * 1024u)

struct tv_slot
{
    uint32_t idx;
    uint32_t orig[8] __attribute__((aligned(16)));
    uint32_t ours[8] __attribute__((aligned(16)));
};
static tv_slot g_tv_slot[TV_MAX_SLOTS];
static int g_tv_nslots = 0;
static uint8_t *g_tv_img = nullptr;
static bool g_tv_generated = false;
static uint32_t g_tv_tick = 0;
static volatile int g_tv_started = 0;
static volatile int g_tv_front = 0;     /* the picture the entry shows: 0 (the card), 0..2 the stream, 3..6 the pages */
static volatile int g_tv_sfront = 0;    /* the stream's newest picture (0..2) */
static uint8_t *g_tv_pages = nullptr;   /* the four pages (TV_PAGE_STRIDE apart) */
static volatile int g_tv_page_ok = 0;   /* page mode: the switch is on and the pages are loaded */
static volatile int g_tv_launched = 0;  /* page mode: X on PS6SX2 - the console is the PS2's, not the page's */
static volatile int g_tv_sel = 0;       /* page mode: the dashboard's selected tile 0..2 (TV_PROMPT) */
static volatile uint32_t g_tv_lframes = 0; /* stream pictures since the launch (0: "Starting PS6SX2" still) */
static volatile int g_tv_streaming = 0; /* a frame source is connected and has sent a frame */
static volatile int g_tv_lock = 0;      /* the slots: the card thread (find / restore) and the frame thread (swap) */
static volatile int g_tv_fd = -1;       /* the frame source's connection (step 5: the pad goes back on it) */
static volatile int g_tv_fd_lock = 0;   /* g_tv_fd: the frame thread closing it, the pad hook sending on it */
static volatile int g_tv_play = 0;      /* step 5: the controller goes to the frame source, not to the game */
static volatile int g_tv_gs_drawing = 0; /* GS frames own the picture: the frame thread drops "TVF1" frames */
static inline uint8_t *tv_pic(int k)
{
    return k < TV_NSTREAM ? g_tv_img + (size_t)k * TV_PIC_STRIDE : g_tv_pages + (size_t)(k - TV_NSTREAM) * TV_PAGE_STRIDE;
}
static inline void tv_dims(int k, uint32_t *w, uint32_t *h)
{
    *w = k < TV_NSTREAM ? TV_W : TV_PAGE_W;
    *h = k < TV_NSTREAM ? TV_H : TV_PAGE_H;
}
static void tv_lock(void)
{
    while (__atomic_exchange_n(&g_tv_lock, 1, __ATOMIC_ACQUIRE))
        __asm__ volatile("pause");
}
static void tv_unlock(void) { __atomic_store_n(&g_tv_lock, 0, __ATOMIC_RELEASE); }

/* the console's home-screen render target: 2048x2048, format 130, swizzle 27, DCC on with the metadata right after the
 * 16 MiB image, in the GPU-only region (checked in five heap dumps: one match with the console on, none off) */
static bool tv_sig(const volatile uint32_t *w)
{
    if (w[3] != 0x91b00facu || w[2] != 0x01ffc1ffu || (w[1] & 0xffffff00u) != 0xc8200000u || w[4] != 0u ||
        w[5] != 0x00700000u || w[6] != 0x006b0000u)
        return false;
    const uint64_t base = ((uint64_t)(w[1] & 0xffu) << 32 | w[0]) << 8;
    return base >= 0x80000000000ull && w[7] == (uint32_t)((base + 0x1000000ull) >> 16);
}

/* one aligned 16-byte store (SSE): the GPU never sees half of it */
static inline void tv_st16(volatile uint32_t *dst, const uint32_t *src)
{
    __asm__ volatile("movdqu (%1), %%xmm0\n\tmovdqa %%xmm0, (%0)" : : "r"(dst), "r"(src) : "xmm0", "memory");
}
static bool tv_same(const volatile uint32_t *a, const uint32_t *b)
{
    for (int i = 0; i < 8; i++)
        if (a[i] != b[i])
            return false;
    return true;
}
/* game -> ours: words 4..7 first (DCC off), then 0..3 (our image); ours -> game: 0..3, then 4..7. Between the two
 * stores the entry is the game's image read without DCC for at most a frame: valid memory either way. */
static void tv_apply(volatile uint32_t *e, const uint32_t *ours)
{
    tv_st16(e + 4, ours + 4);
    tv_st16(e, ours);
}
static void tv_restore(volatile uint32_t *e, const uint32_t *orig)
{
    tv_st16(e, orig);
    tv_st16(e + 4, orig + 4);
}

static void tv_flush(const uint8_t *p, size_t n)
{
    for (size_t o = 0; o < n; o += 64)
        __asm__ volatile("clflush (%0)" : : "r"(p + o) : "memory");
    __asm__ volatile("mfence" : : : "memory");
}

static void tv_px(uint32_t x, uint32_t y, uint8_t r, uint8_t g, uint8_t b)
{
    uint8_t *p = g_tv_img + (size_t)y * TV_PITCH + x * 4u;
    p[0] = r, p[1] = g, p[2] = b, p[3] = 255;
}
static void tv_rect(uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, uint8_t r, uint8_t g, uint8_t b)
{
    for (uint32_t y = y0; y < y0 + h && y < TV_H; y++)
        for (uint32_t x = x0; x < x0 + w && x < TV_W; x++)
            tv_px(x, y, r, g, b);
}
#define TV_RAMP_Y 300u
/* colour bars over the top, a grey ramp below with a white stripe that moves each tick, a white border, and corner
 * squares (top left red, top right green, bottom left blue, bottom right white) to tell how the screen maps it */
static void tv_draw_ramp(void)
{
    const uint32_t sx = (g_tv_tick * 8u) % TV_W;
    for (uint32_t y = TV_RAMP_Y; y < TV_H - 60u; y++)
        for (uint32_t x = 4; x < TV_W - 4u; x++)
        {
            const uint8_t v = (uint8_t)(x * 255u / TV_W);
            if (x >= sx && x < sx + 16u)
                tv_px(x, y, 255, 255, 255);
            else
                tv_px(x, y, v, v, v);
        }
}
static void tv_draw_card(void)
{
    static const uint8_t bars[8][3] = {{255, 255, 255}, {255, 255, 0}, {0, 255, 255}, {0, 255, 0},
                                       {255, 0, 255},   {255, 0, 0},   {0, 0, 255},   {0, 0, 0}};
    tv_rect(0, 0, TV_W, TV_H, 16, 16, 16);
    for (uint32_t i = 0; i < 8; i++)
        tv_rect(i * (TV_W / 8u), 0, TV_W / 8u, TV_RAMP_Y, bars[i][0], bars[i][1], bars[i][2]);
    tv_draw_ramp();
    tv_rect(0, 0, TV_W, 4, 255, 255, 255);
    tv_rect(0, TV_H - 4u, TV_W, 4, 255, 255, 255);
    tv_rect(0, 0, 4, TV_H, 255, 255, 255);
    tv_rect(TV_W - 4u, 0, 4, TV_H, 255, 255, 255);
    tv_rect(4, 4, 56, 56, 255, 0, 0);
    tv_rect(TV_W - 60u, 4, 56, 56, 0, 255, 0);
    tv_rect(4, TV_H - 60u, 56, 56, 0, 0, 255);
    tv_rect(TV_W - 60u, TV_H - 60u, 56, 56, 255, 255, 255);
}

/* our picture: the file if it is exactly one image, else the test card */
static bool tv_make_image(void)
{
    if (!g_tv_img)
    {
        void *p = nullptr;
        if (posix_memalign(&p, 0x10000, TV_ALLOC) != 0 || !p)
        {
            flog(TV_LOG, "tvcard: no memory for the picture (%u bytes)\n", TV_ALLOC);
            return false;
        }
        void *s = nullptr, *e = nullptr;
        uint32_t prot = 0;
        if (sceKernelQueryMemoryProtection && sceKernelQueryMemoryProtection(p, &s, &e, &prot) == 0 && !(prot & 0x10u))
        {
            flog(TV_LOG, "tvcard: the picture's memory %p has protection %#x: the GPU cannot read it - not used\n", p, prot);
            free(p);
            return false;
        }
        memset(p, 0, TV_ALLOC);
        g_tv_img = (uint8_t *)p;
        flog(TV_LOG, "tvcard: picture %ux%u RGBA8 at %p (protection %#x)\n", TV_W, TV_H, p, prot);
    }
    g_tv_generated = true;
    const int fd = open(TV_FILE, O_RDONLY);
    if (fd >= 0)
    {
        size_t got = 0;
        while (got < TV_BYTES)
        {
            const ssize_t r = read(fd, g_tv_img + got, TV_BYTES - got);
            if (r <= 0)
                break;
            got += (size_t)r;
        }
        uint8_t extra;
        const bool exact = got == TV_BYTES && read(fd, &extra, 1) == 0;
        close(fd);
        g_tv_generated = !exact;
        flog(TV_LOG, "tvcard: %s %s\n", TV_FILE, exact ? "loaded" : "is not 640x448 RGBA8 (1146880 bytes): the test card instead");
    }
    if (g_tv_generated)
        tv_draw_card();
    tv_flush(g_tv_img, TV_BYTES);
    tv_lock();
    g_tv_front = 0;
    tv_unlock();
    return true;
}

/* the game's entry, with our picture k in it: the console's own format, linear, DCC off */
static void tv_ours(const uint32_t *orig, uint32_t *ours, int k)
{
    const uint64_t b = (uint64_t)(uintptr_t)tv_pic(k);
    uint32_t w, h;
    tv_dims(k, &w, &h);
    ours[0] = (uint32_t)(b >> 8);
    ours[1] = (orig[1] & 0x3fffff00u) | (uint32_t)((b >> 40) & 0xffu) | ((w - 1u) & 3u) << 30;
    ours[2] = (w - 1u) >> 2 | (h - 1u) << 14;
    ours[3] = orig[3] & ~(0x1fu << 20); /* swizzle 0: linear */
    ours[4] = orig[4];
    ours[5] = orig[5];
    ours[6] = 0;
    ours[7] = 0;
}

static void tv_restore_all(const char *why)
{
    volatile uint32_t *heap = (volatile uint32_t *)(uintptr_t)TV_HEAP;
    for (int i = 0; i < g_tv_nslots; i++)
    {
        volatile uint32_t *e = heap + (size_t)g_tv_slot[i].idx * 8u;
        const bool ours = tv_same(e, g_tv_slot[i].ours);
        if (ours)
            tv_restore(e, g_tv_slot[i].orig);
        flog(TV_LOG, "tvcard: %s: entry [%u] %s\n", why, g_tv_slot[i].idx,
             ours ? "has the game's words back" : "was rewritten by the game - left alone");
    }
    g_tv_nslots = 0;
}

static void tv_tick(void)
{
    volatile uint32_t *heap = (volatile uint32_t *)(uintptr_t)TV_HEAP;
    /* entries we hold that the game has changed since (a console-off, or the entry reused): not ours any more */
    for (int i = 0; i < g_tv_nslots;)
    {
        if (tv_same(heap + (size_t)g_tv_slot[i].idx * 8u, g_tv_slot[i].ours))
        {
            i++;
            continue;
        }
        flog(TV_LOG, "tvcard: entry [%u] was rewritten by the game (console off?) - dropped\n", g_tv_slot[i].idx);
        g_tv_slot[i] = g_tv_slot[--g_tv_nslots];
    }
    const uint32_t n = (uint32_t)(TV_HEAP_BYTES / 32u);
    for (uint32_t i = 0; i < n && g_tv_nslots < TV_MAX_SLOTS; i++)
    {
        volatile uint32_t *e = heap + (size_t)i * 8u;
        if (e[3] != 0x91b00facu || !tv_sig(e))
            continue;
        tv_slot *s = &g_tv_slot[g_tv_nslots];
        s->idx = i;
        for (int k = 0; k < 8; k++)
            s->orig[k] = e[k];
        if (!tv_sig(s->orig)) /* changed while we copied it */
            continue;
        tv_ours(s->orig, s->ours, g_tv_front);
        tv_apply(e, s->ours);
        g_tv_nslots++;
        flog(TV_LOG, "tvcard: console screen entry [%u] (image %#llx) -> our picture %p (was %08x %08x %08x %08x %08x %08x "
             "%08x %08x)\n", i, (unsigned long long)(((uint64_t)(s->orig[1] & 0xffu) << 32 | s->orig[0]) << 8), tv_pic(g_tv_front),
             s->orig[0], s->orig[1], s->orig[2], s->orig[3], s->orig[4], s->orig[5], s->orig[6], s->orig[7]);
    }
}

static void *tv_thread(void *)
{
    bool heap_ok = false, heap_said = false, img_failed = false, was_on = false;
    for (;;)
    {
        const bool on = sw_on(TV_FLAG);
        if (on && !heap_said)
        {
            void *s = nullptr, *e = nullptr;
            uint32_t prot = 0;
            heap_ok = sceKernelQueryMemoryProtection &&
                      sceKernelQueryMemoryProtection((void *)(uintptr_t)TV_HEAP, &s, &e, &prot) == 0 && (prot & 3u) == 3u &&
                      (uintptr_t)e >= TV_HEAP + TV_HEAP_BYTES;
            heap_said = true;
            flog(TV_LOG, "tvcard: descriptor heap %#llx: %s (mapping %p..%p, protection %#x)\n",
                 (unsigned long long)TV_HEAP, heap_ok ? "ok" : "NOT where it was found - nothing changed", s, e, prot);
        }
        if (on && heap_ok && !img_failed)
        {
            if (!was_on)
            {
                flog(TV_LOG, "tvcard: on\n");
                if (!tv_make_image())
                    img_failed = true;
            }
            if (g_tv_img)
            {
                tv_lock();
                tv_tick();
                tv_unlock();
                if (g_tv_generated && !g_tv_streaming && g_tv_front == 0)
                {
                    g_tv_tick++;
                    tv_draw_ramp();
                    tv_flush(g_tv_img + (size_t)TV_RAMP_Y * TV_PITCH, (size_t)(TV_H - 60u - TV_RAMP_Y) * TV_PITCH);
                }
            }
        }
        else if (was_on && g_tv_nslots)
        {
            tv_lock();
            tv_restore_all("switch off");
            tv_unlock();
        }
        if (was_on && !on)
            flog(TV_LOG, "tvcard: off\n");
        was_on = on && heap_ok && !img_failed;
        usleep(250000);
    }
    return nullptr;
}

/* ---- step 5b: sound. The frame source sends its sound on the same connection once we say we can play it ("TVH1"
   with flag 1, sent as the connection starts): "TVA1" packets, a 16-byte header like a frame's (w = 2 channels, h = 0,
   bytes) + signed 16-bit stereo at 48 kHz. They go into a ring; a thread here plays the ring on a game audio port
   (libSceAudioOut, resolved by the loader in the game: a payload's own port is not heard while the game is in front).
   It starts playing once 2048 frames (43 ms) are queued, plays silence when the ring runs dry and starts again after
   2048; a packet that would take the queue past 0.25 s is dropped (the source is ahead). ---- */
#define TV_AUDIO_MAGIC 0x31415654u /* "TVA1" */
#define TV_HELLO_MAGIC 0x31485654u /* "TVH1" */
#define TV_AR_FRAMES 16384u        /* the ring: 0.34 s */
#define TV_AR_START 2048u
#define TV_AR_MAX 12000u
static const alloc_shared *g_tv_ash = nullptr; /* lsfg_test.cpp: the loader's struct (the audio functions) */
static int16_t g_tv_ar[TV_AR_FRAMES * 2];
static volatile uint32_t g_tv_ar_w = 0, g_tv_ar_r = 0; /* frames written / read, ever (the ring index is mod TV_AR_FRAMES) */
static volatile int g_tv_audio = 0;                    /* 1 = a port is open and playing the ring, -1 = no port */
static uint64_t g_tv_ar_pkts = 0, g_tv_ar_dropped = 0, g_tv_ar_dry = 0;
static bool tv_audio_possible(void)
{
    return g_tv_ash && g_tv_ash->fn_audio_open && g_tv_ash->fn_audio_output;
}
static void tv_audio_push(const int16_t *pcm, uint32_t frames)
{
    const uint32_t w = g_tv_ar_w, r = __atomic_load_n(&g_tv_ar_r, __ATOMIC_ACQUIRE);
    g_tv_ar_pkts++;
    if (w - r + frames > TV_AR_MAX)
    {
        g_tv_ar_dropped++;
        return;
    }
    for (uint32_t i = 0; i < frames; i++)
    {
        const uint32_t k = (w + i) % TV_AR_FRAMES;
        g_tv_ar[k * 2] = pcm[i * 2], g_tv_ar[k * 2 + 1] = pcm[i * 2 + 1];
    }
    __atomic_store_n(&g_tv_ar_w, w + frames, __ATOMIC_RELEASE);
}
static void *tv_audio_thread(void *)
{
    typedef int32_t (*open_fn)(int32_t, int32_t, int32_t, uint32_t, uint32_t, uint32_t);
    typedef int32_t (*out_fn)(int32_t, const void *);
    const open_fn aopen = (open_fn)(uintptr_t)g_tv_ash->fn_audio_open;
    const out_fn aout = (out_fn)(uintptr_t)g_tv_ash->fn_audio_output;
    int32_t user = 255, h = aopen(255, 0, 0, 256, 48000, 1); /* the system user, main port, 256 frames, S16 stereo */
    if (h < 0 && g_tv_ash->fn_initial_user)
    {
        int32_t u = -1;
        if (((int32_t(*)(int32_t *))(uintptr_t)g_tv_ash->fn_initial_user)(&u) == 0 && u >= 0)
            user = u, h = aopen(u, 0, 0, 256, 48000, 1);
    }
    flog(TV_LOG, "tvcard: sound: game audio port %#x (user %d)%s\n", (unsigned)h, (int)user, h < 0 ? " - no sound on the console" : "");
    if (h < 0)
    {
        g_tv_audio = -1;
        return nullptr;
    }
    g_tv_audio = 1;
    static int16_t buf[256 * 2];
    bool playing = false;
    uint64_t grains = 0;
    for (;;)
    {
        const uint32_t w = __atomic_load_n(&g_tv_ar_w, __ATOMIC_ACQUIRE), r = g_tv_ar_r;
        const uint32_t level = w - r;
        if (!playing && level >= TV_AR_START)
            playing = true;
        if (playing && level >= 256)
        {
            for (uint32_t i = 0; i < 256; i++)
            {
                const uint32_t k = (r + i) % TV_AR_FRAMES;
                buf[i * 2] = g_tv_ar[k * 2], buf[i * 2 + 1] = g_tv_ar[k * 2 + 1];
            }
            __atomic_store_n(&g_tv_ar_r, r + 256, __ATOMIC_RELEASE);
        }
        else
        {
            if (playing)
                g_tv_ar_dry++, playing = false;
            memset(buf, 0, sizeof(buf));
        }
        aout(h, buf); /* blocks until the port takes the grain: 5.3 ms */
        if (++grains % 11250u == 0) /* a minute */
            flog(TV_LOG, "tvcard: sound: %llu packets, %llu dropped (source ahead), ran dry %llu times, queued %u frames\n",
                 (unsigned long long)g_tv_ar_pkts, (unsigned long long)g_tv_ar_dropped, (unsigned long long)g_tv_ar_dry,
                 (unsigned)(w - r));
    }
    return nullptr;
}
/* the connection starts: say what we can do (bit 0 = play sound) */
static void tv_hello(int fd)
{
    for (int i = 0; i < 200 && g_tv_audio == 0 && tv_audio_possible(); i++) /* the sound thread is opening its port */
        usleep(10000);
    struct
    {
        uint32_t magic, flags, zero[2];
    } m = {TV_HELLO_MAGIC, g_tv_audio == 1 ? 1u : 0u, {0, 0}};
    const ssize_t r = send(fd, &m, sizeof(m), MSG_DONTWAIT | MSG_NOSIGNAL);
    flog(TV_LOG, "tvcard: hello sent (sound %s, rc %d)\n", m.flags ? "wanted" : "not possible here", (int)r);
}

/* ---- step 4a: frames from outside ---- */
struct tv_hdr
{
    uint32_t magic;
    uint16_t w, h;
    uint32_t seq, bytes;
};
static_assert(sizeof(tv_hdr) == 16, "the frame header is 16 bytes");

static bool tv_recv_all(int fd, uint8_t *p, size_t n)
{
    while (n)
    {
        const ssize_t r = recv(fd, p, n, 0);
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) && sw_on(TV_FLAG))
            continue; /* the 5 s receive timeout: a quiet source (paused, or frames from the GS stream) is still there */
        if (r <= 0)
            return false;
        p += r;
        n -= (size_t)r;
    }
    return true;
}

/* show picture k: every entry we hold gets its address (words 0..3, one store); words 4..7 stay ours */
static void tv_show(int k)
{
    volatile uint32_t *heap = (volatile uint32_t *)(uintptr_t)TV_HEAP;
    tv_lock();
    g_tv_front = k;
    for (int i = 0; i < g_tv_nslots; i++)
    {
        tv_slot *s = &g_tv_slot[i];
        volatile uint32_t *e = heap + (size_t)s->idx * 8u;
        if (!tv_same(e, s->ours)) /* the game's now: the card thread drops it */
            continue;
        uint32_t n[8] __attribute__((aligned(16)));
        tv_ours(s->orig, n, k);
        tv_st16(e, n);
        memcpy(s->ours, n, sizeof(n));
    }
    tv_unlock();
}

/* the stream's next picture to write: the one shown two pictures ago */
static int tv_stream_back(void) { return (g_tv_sfront + 1) % TV_NSTREAM; }
/* stream picture k is written and flushed: the stream's newest - on the screen unless the Games page is */
static void tv_stream_show(int k)
{
    g_tv_sfront = k;
    if (!g_tv_page_ok)
        tv_show(k);
    else if (g_tv_launched)
    {
        g_tv_lframes++;
        tv_show(k);
    }
}

/* "a.b.c.d port" in TV_SRC: connect out to it; else -1 (listen) */
static bool tv_src(uint32_t *ip, uint16_t *port)
{
    char b[64] = {};
    const int fd = open(TV_SRC, O_RDONLY);
    if (fd < 0)
        return false;
    const ssize_t n = read(fd, b, sizeof(b) - 1);
    close(fd);
    unsigned a[4] = {}, pt = 0;
    int k = 0;
    const char *p = b;
    for (; k < 4 && n > 0; k++)
    {
        if (*p < '0' || *p > '9')
            return false;
        while (*p >= '0' && *p <= '9')
            a[k] = a[k] * 10u + (unsigned)(*p++ - '0');
        if (k < 3 && *p++ != '.')
            return false;
    }
    while (*p == ' ' || *p == ':')
        p++;
    while (*p >= '0' && *p <= '9')
        pt = pt * 10u + (unsigned)(*p++ - '0');
    if (k != 4 || a[0] > 255 || a[1] > 255 || a[2] > 255 || a[3] > 255 || pt == 0 || pt > 65535)
        return false;
    *ip = a[0] | a[1] << 8 | a[2] << 16 | a[3] << 24; /* network order */
    *port = (uint16_t)pt;
    return true;
}

static int tv_connect_or_accept(int *lfd, char *who, size_t whon)
{
    uint32_t ip = 0;
    uint16_t port = 0;
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_len = sizeof(a);
    a.sin_family = AF_INET;
    if (tv_src(&ip, &port))
    {
        if (*lfd >= 0)
        {
            close(*lfd);
            *lfd = -1;
        }
        const int fd = socket(AF_INET, SOCK_STREAM, 0);
        tv_nosigpipe(fd);
        a.sin_addr.s_addr = ip;
        a.sin_port = htons(port);
        if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof(a)) != 0)
        {
            if (fd >= 0)
                close(fd);
            return -1;
        }
        snprintf(who, whon, "%u.%u.%u.%u:%u (connected out)", ip & 0xff, ip >> 8 & 0xff, ip >> 16 & 0xff, ip >> 24, port);
        return fd;
    }
    if (*lfd < 0)
    {
        const int l = socket(AF_INET, SOCK_STREAM, 0);
        const int one = 1;
        a.sin_addr.s_addr = INADDR_ANY;
        a.sin_port = htons(TV_PORT);
        if (l < 0 || setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) != 0 ||
            bind(l, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(l, 1) != 0)
        {
            if (l >= 0)
                close(l);
            return -2;
        }
        *lfd = l;
        flog(TV_LOG, "tvcard: frames: listening on port %d\n", TV_PORT);
    }
    struct sockaddr_in from;
    socklen_t fl = sizeof(from);
    const int fd = accept(*lfd, (struct sockaddr *)&from, &fl);
    if (fd < 0)
        return -1;
    tv_nosigpipe(fd);
    const uint32_t f = from.sin_addr.s_addr;
    snprintf(who, whon, "%u.%u.%u.%u", f & 0xff, f >> 8 & 0xff, f >> 16 & 0xff, f >> 24);
    return fd;
}

static void *tv_stream_thread(void *)
{
    int lfd = -1;
    bool said_listen_fail = false;
    for (;;)
    {
        if (!sw_on(TV_FLAG) || !g_tv_img)
        {
            usleep(500000);
            continue;
        }
        char who[48] = "?";
        const int fd = tv_connect_or_accept(&lfd, who, sizeof(who));
        if (fd < 0)
        {
            if (fd == -2 && !said_listen_fail)
            {
                said_listen_fail = true;
                flog(TV_LOG, "tvcard: frames: could not listen on port %d\n", TV_PORT);
            }
            usleep(2000000);
            continue;
        }
        if (!sw_on(TV_FLAG) || !g_tv_img)
        {
            close(fd);
            continue;
        }
        struct timeval tv = {5, 0};
        const int rcvbuf = 2 << 20, one = 1;
        (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        (void)setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
        /* tvgs13: the pad messages go out on this connection and the source never sends back - without TCP_NODELAY each
           small message waited for the delayed ACK of the one before (up to ~100 ms of input lag; plugin e set it) */
        flog(TV_LOG, "tvcard: frames: TCP_NODELAY -> %d\n", setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)));
        flog(TV_LOG, "tvcard: frames from %s\n", who);
        g_tv_fd = fd;
        tv_hello(fd);
        uint32_t frames = 0, last_frames = 0;
        const uint64_t t0 = tsc();
        uint64_t t_last = t0;
        const char *why = "the source closed";
        for (;;)
        {
            tv_hdr h;
            if (!tv_recv_all(fd, (uint8_t *)&h, sizeof(h)))
                break;
            if (h.magic == TV_AUDIO_MAGIC) /* step 5b: sound */
            {
                static int16_t pcm[4096 * 2];
                if (h.w != 2 || h.bytes == 0 || h.bytes > sizeof(pcm) || (h.bytes & 3u))
                {
                    flog(TV_LOG, "tvcard: frames: bad sound packet (%u channels, %u bytes)\n", h.w, h.bytes);
                    why = "a bad sound packet";
                    break;
                }
                if (!tv_recv_all(fd, (uint8_t *)pcm, h.bytes))
                {
                    why = "the source stopped mid-sound";
                    break;
                }
                if (g_tv_audio == 1)
                    tv_audio_push(pcm, h.bytes / 4u);
                continue;
            }
            if (h.magic != TV_MAGIC || h.w != TV_W || h.h != TV_H || h.bytes != TV_BYTES)
            {
                flog(TV_LOG, "tvcard: frames: bad header (magic %#x, %ux%u, %u bytes): only 640x448 RGBA8 \"TVF1\"\n",
                     h.magic, h.w, h.h, h.bytes);
                why = "a bad header";
                break;
            }
            if (g_tv_gs_drawing) /* plan D: the GS here owns the picture; a frame from the source is read and dropped */
            {
                static uint8_t sink[64u << 10];
                size_t left = TV_BYTES;
                while (left)
                {
                    const size_t k = left < sizeof(sink) ? left : sizeof(sink);
                    if (!tv_recv_all(fd, sink, k))
                        break;
                    left -= k;
                }
                if (left)
                {
                    why = "the source stopped mid-frame";
                    break;
                }
                continue;
            }
            const int back = tv_stream_back();
            if (!tv_recv_all(fd, tv_pic(back), TV_BYTES))
            {
                why = "the source stopped mid-frame";
                break;
            }
            tv_flush(tv_pic(back), TV_BYTES);
            if (!sw_on(TV_FLAG))
            {
                why = "the switch went off";
                break;
            }
            g_tv_streaming = 1;
            tv_stream_show(back);
            frames++;
            const uint64_t now = tsc();
            if (frames == 1 || TSC_NS(t_last, now) >= 10000000000ull)
            {
                const double s = (double)TSC_NS(t_last, now) / 1e9;
                flog(TV_LOG, "tvcard: frames: %u shown (frame %u%s, %.1f/s)\n", frames, h.seq,
                     frames == 1 ? ", the first" : "", frames == 1 || s <= 0 ? 0.0 : (double)(frames - last_frames) / s);
                t_last = now;
                last_frames = frames;
            }
        }
        while (__atomic_exchange_n(&g_tv_fd_lock, 1, __ATOMIC_ACQUIRE))
            __asm__ volatile("pause");
        g_tv_fd = -1;
        __atomic_store_n(&g_tv_fd_lock, 0, __ATOMIC_RELEASE);
        close(fd);
        g_tv_streaming = 0;
        flog(TV_LOG, "tvcard: frames from %s ended (%s) after %u frames in %.1f s - the last one stays\n", who, why, frames,
             (double)TSC_NS(t0, tsc()) / 1e9);
    }
    return nullptr;
}


/* ---- step 5: the controller to the frame source while playing (called by menu.inc's pad hook, under its lock) ---- */
#define TV_PAD_MAGIC 0x31505654u                    /* "TVP1" */
#define TV_PLAY_COMBO (0x100u | 0x200u | 0x100000u) /* L2 + R2 + touchpad click */
struct tv_pad_msg
{
    uint32_t magic, buttons;
    uint8_t lx, ly, rx, ry, l2, r2, zero[2];
};
static_assert(sizeof(tv_pad_msg) == 16, "the pad message is 16 bytes");
static tv_pad_msg g_tv_pad_last;
static uint64_t g_tv_pad_last_t = 0, g_tv_pad_sent = 0, g_tv_pad_failed = 0;
static bool g_tv_combo_held = false;
static void tv_pad_send(const tv_pad_msg &m, uint64_t now)
{
    if (__atomic_exchange_n(&g_tv_fd_lock, 1, __ATOMIC_ACQUIRE)) /* the frame thread is closing it: skip this one */
        return;
    const int fd = g_tv_fd;
    const ssize_t r = fd >= 0 ? send(fd, &m, sizeof(m), MSG_DONTWAIT | MSG_NOSIGNAL) : -1;
    __atomic_store_n(&g_tv_fd_lock, 0, __ATOMIC_RELEASE);
    if (r == (ssize_t)sizeof(m))
        g_tv_pad_sent++, g_tv_pad_last = m, g_tv_pad_last_t = now;
    else
        g_tv_pad_failed++;
}
static void tv_play_set(bool on, const char *why, uint64_t now)
{
    if ((g_tv_play != 0) == on)
        return;
    g_tv_play = on;
    if (!on)
    {
        tv_pad_msg z = {};
        z.magic = TV_PAD_MAGIC;
        z.lx = z.ly = z.rx = z.ry = 0x80;
        tv_pad_send(z, now);
    }
    flog(TV_LOG, "tvcard: play %s (%s) - pad messages sent %llu, failed %llu\n", on ? "ON: the controller goes to the frame source"
         : "off: the controller is the game's again", why, (unsigned long long)g_tv_pad_sent, (unsigned long long)g_tv_pad_failed);
}
/* The game reads more than one pad handle a frame; the buttons come merged (menu_pad_merge), and the sticks and triggers
   are merged here the same way: of the handles read in the last 0.1 s, each stick axis is the one furthest from the
   centre and each trigger the one pressed most (one handle's centred sticks would otherwise cancel the other's). */
#define TV_PAD_HANDLES 4
static struct
{
    int32_t handle;
    uint8_t a[6]; /* lx ly rx ry l2 r2 */
    uint64_t t;
} g_tv_pad_h[TV_PAD_HANDLES];
static int g_tv_pad_nh = 0;
static void tv_pad_axes(int32_t handle, const uint8_t *d, uint64_t now, uint8_t out[6])
{
    int i = 0;
    while (i < g_tv_pad_nh && g_tv_pad_h[i].handle != handle)
        i++;
    if (i == g_tv_pad_nh)
    {
        i = g_tv_pad_nh < TV_PAD_HANDLES ? g_tv_pad_nh++ : TV_PAD_HANDLES - 1;
        flog(TV_LOG, "tvcard: pad handle %d read by the game (%d handle(s) merged for play)\n", (int)handle, g_tv_pad_nh);
    }
    g_tv_pad_h[i].handle = handle, g_tv_pad_h[i].t = now;
    memcpy(g_tv_pad_h[i].a, d + 4, 6);
    out[0] = out[1] = out[2] = out[3] = 0x80, out[4] = out[5] = 0;
    for (int k = 0; k < g_tv_pad_nh; k++)
    {
        if (g_tv_pad_h[k].t > now || TSC_NS(g_tv_pad_h[k].t, now) >= 100000000ull)
            continue;
        for (int j = 0; j < 4; j++)
        {
            const int v = g_tv_pad_h[k].a[j], o = out[j];
            if ((v > 128 ? v - 128 : 128 - v) > (o > 128 ? o - 128 : 128 - o))
                out[j] = (uint8_t)v;
        }
        for (int j = 4; j < 6; j++)
            if (g_tv_pad_h[k].a[j] > out[j])
                out[j] = g_tv_pad_h[k].a[j];
    }
}
/* step 5c: the in-game console's screen on/off ("TVS1", bit 0 = on: our picture is on at least one screen entry) - the
   frame source boots its game fresh when it turns on and pauses while it is off. Sent at each change and once a second. */
#define TV_STATE_MAGIC 0x31535654u /* "TVS1" */
static int g_tv_state_sent = -1, g_tv_state_fd = -1;
static uint64_t g_tv_state_t = 0;
static void tv_state(uint64_t now)
{
    const int fd = g_tv_fd;
    if (fd < 0)
        return;
    const int on = g_tv_page_ok ? (g_tv_launched ? 1 : 0) : (g_tv_nslots > 0 ? 1 : 0); /* tvgs13: page mode */
    if (on == g_tv_state_sent && fd == g_tv_state_fd && g_tv_state_t && now >= g_tv_state_t &&
        TSC_NS(g_tv_state_t, now) < 1000000000ull)
        return;
    if (__atomic_exchange_n(&g_tv_fd_lock, 1, __ATOMIC_ACQUIRE))
        return;
    const struct
    {
        uint32_t magic, flags, zero[2];
    } m = {TV_STATE_MAGIC, (uint32_t)on, {0, 0}};
    const ssize_t r = g_tv_fd >= 0 ? send(g_tv_fd, &m, sizeof(m), MSG_DONTWAIT | MSG_NOSIGNAL) : -1;
    __atomic_store_n(&g_tv_fd_lock, 0, __ATOMIC_RELEASE);
    if (r == (ssize_t)sizeof(m))
    {
        if (on != g_tv_state_sent || fd != g_tv_state_fd)
            flog(TV_LOG, "tvcard: the console's screen is %s (told the frame source)\n", on ? "on" : "off");
        g_tv_state_sent = on, g_tv_state_fd = fd, g_tv_state_t = now;
    }
}
/* the controller to the frame source: the merged buttons (minus held) and the merged sticks/triggers; combo = the press
   that toggles is not the PS2 game's */
static void tv_pad_forward(int32_t handle, const uint8_t *d, uint32_t b, bool combo, uint64_t now)
{
    tv_pad_msg m = {};
    m.magic = TV_PAD_MAGIC;
    m.lx = m.ly = m.rx = m.ry = 0x80;
    if (!combo)
    {
        m.buttons = b;
        uint8_t ax[6];
        tv_pad_axes(handle, d, now, ax);
        m.lx = ax[0], m.ly = ax[1], m.rx = ax[2], m.ry = ax[3], m.l2 = ax[4], m.r2 = ax[5];
    }
    if (memcmp(&m, &g_tv_pad_last, sizeof(m)) != 0 || !g_tv_pad_last_t || now < g_tv_pad_last_t ||
        TSC_NS(g_tv_pad_last_t, now) >= 100000000ull)
        tv_pad_send(m, now);
}

/* ---- phase E (tvgs13): the Games page's controller. The game's dashboard keeps the pad on the page (left / right move its
   selection) except X, which is ours: X on tile 1 = PS6SX2 starts; then everything is the PS2's until L2 + R2 +
   touchpad, which goes back to the page. Buttons still held across a switch stay with the side they were pressed on
   until they are let go (the X that started PS6SX2 is not the PS2's, the combo that left is not the dashboard's). */
static uint32_t g_tv_launch_mask = 0, g_tv_page_mask = 0;
static bool g_tv_cross_held = false;
static void tv_launch(bool on, uint32_t b, const char *why, uint64_t now)
{
    if ((g_tv_launched != 0) == on)
        return;
    if (on)
        g_tv_lframes = 0, g_tv_launch_mask = b;
    else
    {
        g_tv_page_mask = b;
        tv_play_set(false, why, now);
    }
    g_tv_launched = on;
    flog(TV_LOG, "tvpage: %s (%s)\n", on ? "PS6SX2 started - the console is the PS2's (the frame source boots fresh)"
                                         : "back to the Games page (the PS2 pauses)", why);
}

/* d = the ScePadData the game just read from handle, b = the buttons of all its handles; the result = the buttons the
   game must not see, TVP_ALL = no input at all (sticks centred, triggers and touches off too) */
#define TVP_ALL 0xffffffffu
static uint32_t tv_pad(int32_t handle, const uint8_t *d, uint32_t b, uint64_t now)
{
    tv_state(now);
    const bool combo = (b & TV_PLAY_COMBO) == TV_PLAY_COMBO;
    const bool combo_press = combo && !g_tv_combo_held;
    g_tv_combo_held = combo;
    if (g_tv_page_ok)
    {
        if (!g_tv_launched)
        {
            tv_play_set(false, "the Games page", now);
            if (g_tv_nslots <= 0) /* the console is off: the game's controller */
            {
                g_tv_cross_held = false, g_tv_page_mask = 0;
                return 0;
            }
            g_tv_page_mask &= b;
            const bool cross = (b & TV_CROSS) != 0;
            if (cross && !g_tv_cross_held)
            {
                if (g_tv_sel == 0)
                    tv_launch(true, b, "X on PS6SX2", now);
                else
                    flog(TV_LOG, "tvpage: X on tile %d (a placeholder: nothing starts)\n", g_tv_sel + 1);
            }
            g_tv_cross_held = cross;
            if (g_tv_launched)
                return TVP_ALL;
            return combo ? TVP_ALL : (TV_CROSS | g_tv_page_mask);
        }
        /* PS6SX2 runs: the game gets nothing (even while the console's entry is found again after a churn) */
        g_tv_launch_mask &= b;
        if (combo_press)
        {
            tv_launch(false, b, "L2 + R2 + touchpad", now);
            return TVP_ALL;
        }
        if (g_tv_streaming && g_tv_fd >= 0 && g_tv_nslots > 0)
        {
            tv_play_set(true, "PS6SX2", now);
            tv_pad_forward(handle, d, b & ~g_tv_launch_mask, combo, now);
        }
        else
            tv_play_set(false, "PS6SX2: no frames from the PS2 yet", now);
        return TVP_ALL;
    }
    if (!g_tv_streaming || g_tv_nslots <= 0 || g_tv_fd < 0)
    {
        tv_play_set(false, "the console's screen shows no streamed frames", now);
        return 0;
    }
    if (combo_press)
        tv_play_set(!g_tv_play, "L2 + R2 + touchpad", now);
    if (!g_tv_play)
        return combo ? TVP_ALL : 0; /* the press that toggles is not the game's either */
    tv_pad_forward(handle, d, b, combo, now);
    return TVP_ALL;
}

/* ---- phase E (tvgs13): the Games page's thread - loads the pages when the switch goes on, follows the dashboard's
   selection (TV_PROMPT) every 20 ms and puts the right picture on the console's screen ---- */
static bool tv_page_load(void)
{
    if (!g_tv_pages)
    {
        void *p = nullptr;
        const size_t bytes = (size_t)TV_PAGES * TV_PAGE_STRIDE;
        if (posix_memalign(&p, 0x10000, bytes) != 0 || !p)
        {
            flog(TV_LOG, "tvpage: no memory for the pages (%zu bytes) - page mode off\n", bytes);
            return false;
        }
        void *s = nullptr, *e = nullptr;
        uint32_t prot = 0;
        if (sceKernelQueryMemoryProtection && sceKernelQueryMemoryProtection(p, &s, &e, &prot) == 0 && !(prot & 0x10u))
        {
            flog(TV_LOG, "tvpage: the pages' memory %p has protection %#x: the GPU cannot read it - page mode off\n", p, prot);
            free(p);
            return false;
        }
        memset(p, 0, bytes);
        g_tv_pages = (uint8_t *)p;
        flog(TV_LOG, "tvpage: %d pages %ux%u RGBA8 at %p (protection %#x)\n", TV_PAGES, TV_PAGE_W, TV_PAGE_H, p, prot);
    }
    for (int n = 0; n < TV_PAGES; n++)
    {
        char path[96];
        snprintf(path, sizeof(path), TV_PAGE_DIR "/page%d.rgba", n + 1);
        uint8_t *dst = tv_pic(TV_PAGE_PIC(n));
        size_t got = 0;
        bool exact = false;
        const int fd = open(path, O_RDONLY);
        if (fd >= 0)
        {
            while (got < TV_PAGE_BYTES)
            {
                const ssize_t r = read(fd, dst + got, TV_PAGE_BYTES - got);
                if (r <= 0)
                    break;
                got += (size_t)r;
            }
            uint8_t extra;
            exact = got == TV_PAGE_BYTES && read(fd, &extra, 1) == 0;
            close(fd);
        }
        if (!exact)
        {
            flog(TV_LOG, "tvpage: %s %s - page mode off\n", path,
                 fd < 0 ? "is missing" : "is not 1280x720 RGBA8 (3686400 bytes)");
            return false;
        }
        tv_flush(dst, TV_PAGE_BYTES);
    }
    flog(TV_LOG, "tvpage: pages loaded from " TV_PAGE_DIR "\n");
    return true;
}
/* the dashboard's selected tile from its prompt line; cur if it is not a console prompt */
static int tv_prompt_sel(int cur, char *txt, size_t n)
{
    const volatile char *p = (const volatile char *)(uintptr_t)TV_PROMPT;
    size_t i = 0;
    for (; i + 1 < n; i++)
    {
        const char c = p[i];
        if (!c)
            break;
        txt[i] = c >= 32 && c < 127 ? c : '?';
    }
    txt[i] = 0;
    if (strncmp(txt, "Console (", 9) != 0)
        return cur;
    if (strstr(txt, "Zombi"))
        return 0; /* tile 1: DeZombifier -> PS6SX2 */
    if (strstr(txt, "Jackers"))
        return 1; /* tile 2: Time Jackers -> PS6SX3 */
    return 2;     /* tile 3: Tenebrae Lux -> PS6SX4 */
}
static void *tv_page_thread(void *)
{
    bool want = false, failed = false;
    char last[64] = "";
    unsigned prompt_logs = 0;
    uint64_t next_sw = 0, off_since = 0;
    for (;;)
    {
        const uint64_t now = tsc();
        if (now >= next_sw)
        {
            const bool on = sw_on(TV_FLAG) && sw_on(TV_PAGE_FLAG) && g_tv_img;
            if (on && !want)
                failed = !tv_page_load();
            if (!on && want)
                flog(TV_LOG, "tvpage: switch off - the console shows the stream / the card again\n");
            want = on;
            const int ok = on && !failed;
            if (ok != g_tv_page_ok)
            {
                if (!ok)
                {
                    tv_launch(false, 0, "page mode off", now);
                    g_tv_page_ok = 0;
                    tv_show(g_tv_streaming ? g_tv_sfront : 0);
                }
                else
                    g_tv_page_ok = 1;
                flog(TV_LOG, "tvpage: page mode %s\n", ok ? "ON: the console shows the Games page" : "off");
            }
            next_sw = now + NS_TO_TSC(1000000000ull);
        }
        if (g_tv_page_ok)
        {
            char txt[64];
            const int sel = tv_prompt_sel(g_tv_sel, txt, sizeof(txt));
            if (strcmp(txt, last) != 0)
            {
                if (prompt_logs++ < 200)
                    flog(TV_LOG, "tvpage: prompt \"%s\" -> tile %d\n", txt, sel + 1);
                memcpy(last, txt, sizeof(last));
            }
            g_tv_sel = sel;
            /* the console's screen gone for a second (not a moment while its entry moves): PS6SX2 is closed */
            if (g_tv_nslots > 0)
                off_since = 0;
            else if (!off_since)
                off_since = now;
            else if (g_tv_launched && TSC_NS(off_since, now) >= 1000000000ull)
                tv_launch(false, 0, "the console's screen is off", now);
            const int pic = !g_tv_launched ? TV_PAGE_PIC(sel) : !g_tv_lframes ? TV_PAGE_PIC(3) : -1; /* -1: the stream's */
            if (pic >= 0 && pic != g_tv_front)
                tv_show(pic);
        }
        usleep(20000);
    }
    return nullptr;
}

/* ---- plan D: the PS2's GS here, on the GPU (ps6sx2 12-12) ----
   The frame source (the PS5SX2 core payload, opts gsstream=1) runs the PS2 without drawing and sends what its GS gets
   on port 9132 as a GS stream in PCSX2's GS dump form: 0xFFFFFFFF + header + GS state + privileged registers, then
   packets (0 transfer: path u8, size u32, data; 1 vsync: field u8; 2 FIFO read: qwc u32; 3 registers). PCSX2's GS -
   the hardware renderer on Vulkan, no window, ps2gs.o linked into this module - draws it here; every 2nd vsync its
   frame goes into the console's picture. Switch /data/ps5-fg/switches/tvgs (with tvcard). A new 0xFFFFFFFF header =
   the source started over (a fresh boot): the state is loaded again. */
#define TV_GS_FLAG "/data/ps5-fg/switches/tvgs"
#define TV_GS_HALF_FLAG "/data/ps5-fg/switches/tvgs-half"
#define TV_GS_PORT 9132
#define TV_GS_BUF (5u << 20)       /* the largest transfer / the GS state (4 MiB local memory + a little) */
#define TV_GS_STACK (2u << 20)     /* PCSX2's GS + glslang's parser */
/* TV mode (owner 12-12: "FG off on TV"): tvcard + tvgs both on when the game starts = frame generation is not brought up at
 * all this launch (module_start, lsfg_test.cpp: tv_mode_start) and its memory goes to the GS instead - the pool's tail
 * becomes the module heap's arena + two chunks (the GS thread's CPU memory, never the game's heap), the rest of the pool
 * the GS's GPU slice. The GS runs ONLY in TV mode: beside frame generation there is no room for it (tvgs3: 109 MiB). */
static volatile int g_tv_mode = 0;
static bool tv_mode_wanted(void)
{
    struct stat st;
    return stat(TV_FLAG, &st) == 0 && stat(TV_GS_FLAG, &st) == 0;
}
extern "C" void lsfg_heap_arena_thread(uint64_t tid); /* heap.cpp: this thread's small blocks from the arena */
extern "C" {
int ps2gs_open(void (*logf)(const char *), int upscale) __attribute__((weak));
int ps2gs_load_state(const void *state, unsigned state_bytes, const void *regs, unsigned regs_bytes) __attribute__((weak));
void ps2gs_transfer(int index, const void *data, unsigned bytes) __attribute__((weak));
void ps2gs_regs(const void *regs, unsigned bytes) __attribute__((weak));
unsigned ps2gs_regs_bytes(void) __attribute__((weak));
void ps2gs_vsync(int field) __attribute__((weak));
void ps2gs_readfifo(unsigned qwc, void *out) __attribute__((weak));
int ps2gs_frame(unsigned *rgba, int w, int h) __attribute__((weak));
int ps2gs_open2(void (*logf)(const char *), const char *opts) __attribute__((weak));
void ps2gs_close(void) __attribute__((weak));
int ps2gs_api_version(void) __attribute__((weak));
}
/* the GS in use: the bundle linked into this module, or a plugin loaded from /data while the game runs (tv_gsp_load) */
static struct
{
    int (*open)(void (*)(const char *), int);
    int (*load_state)(const void *, unsigned, const void *, unsigned);
    void (*transfer)(int, const void *, unsigned);
    void (*regs)(const void *, unsigned);
    unsigned (*regs_bytes)(void);
    void (*vsync)(int);
    void (*readfifo)(unsigned, void *);
    int (*frame)(unsigned *, int, int);
    int (*open2)(void (*)(const char *), const char *);
    void (*close)(void);
    int (*api_version)(void);
} g_gs;
static void tv_gs_use_static(void)
{
    g_gs.open = ps2gs_open, g_gs.load_state = ps2gs_load_state, g_gs.transfer = ps2gs_transfer, g_gs.regs = ps2gs_regs;
    g_gs.regs_bytes = ps2gs_regs_bytes, g_gs.vsync = ps2gs_vsync, g_gs.readfifo = ps2gs_readfifo, g_gs.frame = ps2gs_frame;
    g_gs.open2 = ps2gs_open2, g_gs.close = ps2gs_close, g_gs.api_version = ps2gs_api_version;
}
alignas(0x4000) static uint8_t g_tv_gs_stack[2][TV_GS_STACK]; /* tvgs10: the second for a GS thread started after a stuck one */
alignas(64) static uint8_t g_tv_gs_buf[TV_GS_BUF];
static void tv_gs_log(const char *line) { flog(TV_LOG, "%s", line); }

/* a buffered reader on the GS stream's socket */
static struct
{
    int fd;
    uint8_t b[1u << 20];
    size_t pos, end;
    uint64_t total;
} g_tv_gsr;
static bool tv_gs_fill(void)
{
    g_tv_gsr.pos = g_tv_gsr.end = 0;
    const ssize_t r = recv(g_tv_gsr.fd, g_tv_gsr.b, sizeof(g_tv_gsr.b), 0);
    if (r <= 0)
        return false;
    g_tv_gsr.end = (size_t)r;
    g_tv_gsr.total += (uint64_t)r;
    return true;
}
static bool tv_gs_read(void *dst, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    while (n)
    {
        if (g_tv_gsr.pos == g_tv_gsr.end && !tv_gs_fill())
            return false;
        size_t k = g_tv_gsr.end - g_tv_gsr.pos;
        if (k > n)
            k = n;
        memcpy(d, g_tv_gsr.b + g_tv_gsr.pos, k);
        g_tv_gsr.pos += k, d += k, n -= k;
    }
    return true;
}
static bool tv_gs_skip(size_t n)
{
    while (n)
    {
        const size_t k = n < TV_GS_BUF ? n : TV_GS_BUF;
        if (!tv_gs_read(g_tv_gs_buf, k))
            return false;
        n -= k;
    }
    return true;
}

/* ---- the GS thread's calls, watched (ps6sx2 tvgs10, 12-12: tvgs9's GS thread hung in a GPU fence wait and only a game
 * restart could bring the TV back) ----
 * Each call into the GS notes what it is, since when and the thread's stack pointer there; the TV thread's watchdog
 * (tv_gs_watchdog) reports a call stuck too long, with the code addresses on the stuck stack, and starts a NEW GS thread
 * (own stack, the plugin loaded afresh into the other plugin area). The stuck one is an orphan: whenever it comes back
 * (from the call, or from abort) it parks for good - it never touches the TV again. One orphan per launch. */
enum { GSC_TRANSFER = 1, GSC_VSYNC, GSC_FRAME, GSC_LOAD, GSC_OPEN, GSC_CLOSE, GSC_REGS, GSC_FIFO, GSC_REGSB };
static const char *const k_gs_call_names[] = {"nothing", "transfer", "vsync", "frame", "load_state", "open", "close",
                                              "regs", "readfifo", "regs_bytes"};
static volatile uint64_t g_gs_call_t0 = 0;               /* TSC at the GS call the live GS thread is in; 0 = none */
static volatile int g_gs_call_what = 0;
static volatile uint64_t g_gs_call_sp = 0;               /* its stack pointer at that call: the stuck chain is below */
static volatile int g_gs_live_gen = 0;                   /* the GS thread that counts; others park */
static volatile uint64_t g_gs_stack_lo = 0, g_gs_stack_hi = 0; /* the live GS thread's stack */
static volatile uint64_t g_gs_orphan_thread = 0;         /* pthread_self() of the orphaned GS thread, 0 = none */
static volatile bool g_gs_opened = false;                /* the live GS is open */
static volatile bool g_gs_dead = false;                  /* the GS gave up (abort): a fresh one at the next switch-on */
static volatile int g_tv_gs_fd = -1;                     /* the live GS thread's stream socket */
static volatile bool g_gs_static_dead = false;           /* the linked-in GS gave up or hung: never opened again */
static volatile int g_gs_auto_retries = 0;               /* fresh GSs started by themselves since the last switch-on */
static volatile uint64_t g_gs_dead_t = 0;                /* TSC when the GS gave up */
static volatile bool g_gs_gpu_hung = false;              /* tvgs12: the GS's GPU work hung since the last switch-on */
/* tvgs12: a hang report written in the last 60 s (PS5SX2's lost-device report, the driver's completion-marker dump).
 * 12-12 04:23: after a GPU hang the fresh GS hung in vsync at once, the watchdog's second GS too, and the game crashed -
 * a new GS on the stuck GPU only adds to it. */
static bool tv_gs_recent_gpu_hang(void)
{
    static const char *const files[] = {"/data/ps5-fg/logs/ps2gs-vkhang.txt", "/data/ps5-fg/logs/ps5-hang.txt",
                                        "/data/ps5-hang.txt"};
    const time_t now = time(NULL);
    for (const char *f : files)
    {
        struct stat st;
        if (stat(f, &st) == 0 && st.st_mtime >= now - 60)
            return true;
    }
    return false;
}
static __attribute__((noreturn)) void tv_gs_park(const char *why)
{
    flog(TV_LOG, "tvgs: the orphaned GS thread %s - it stays parked for good (a newer GS thread has the TV)\n", why);
    for (;;)
        usleep(900000);
}
static inline void tv_gs_enter(int what)
{
    uint64_t sp;
    __asm__ volatile("mov %%rsp, %0" : "=r"(sp));
    g_gs_call_sp = sp;
    g_gs_call_what = what;
    __atomic_store_n(&g_gs_call_t0, tsc(), __ATOMIC_RELEASE);
}
static inline void tv_gs_leave(int gen)
{
    if (gen != __atomic_load_n(&g_gs_live_gen, __ATOMIC_ACQUIRE))
        tv_gs_park("came back from its GS call");
    __atomic_store_n(&g_gs_call_t0, 0, __ATOMIC_RELEASE);
}

/* the header after 0xFF (the first of 0xFFFFFFFF): the GS state + registers to start from */
static bool tv_gs_header(const char **why, int gen)
{
    uint8_t ff[3];
    uint32_t hsize = 0, h[9] = {};
    if (!tv_gs_read(ff, 3) || ff[0] != 0xff || ff[1] != 0xff || ff[2] != 0xff || !tv_gs_read(&hsize, 4) || hsize < sizeof(h))
    {
        *why = "a bad stream header";
        return false;
    }
    if (!tv_gs_read(h, sizeof(h)) || !tv_gs_skip(hsize - sizeof(h)))
    {
        *why = "the source stopped in the header";
        return false;
    }
    tv_gs_enter(GSC_REGSB);
    const uint32_t state_bytes = h[1], rb = g_gs.regs_bytes();
    tv_gs_leave(gen);
    if (state_bytes == 0 || state_bytes + rb > TV_GS_BUF)
    {
        flog(TV_LOG, "tvgs: header: GS state of %u bytes - too big for the %u-byte buffer\n", state_bytes, TV_GS_BUF);
        *why = "a GS state too big";
        return false;
    }
    if (!tv_gs_read(g_tv_gs_buf, state_bytes) || !tv_gs_read(g_tv_gs_buf + ((state_bytes + 63u) & ~63u), rb))
    {
        *why = "the source stopped in the GS state";
        return false;
    }
    tv_gs_enter(GSC_LOAD);
    const int rc = g_gs.load_state(g_tv_gs_buf, state_bytes, g_tv_gs_buf + ((state_bytes + 63u) & ~63u), rb);
    tv_gs_leave(gen);
    flog(TV_LOG, "tvgs: header: state version %u, %u bytes, crc %#x -> loaded (rc %d)\n", h[0], state_bytes, h[4], rc);
    return true;
}

/* ---- plan D: the GS's own slice of GPU memory ----
 * The driver's device-memory pool (ps5vk_ps5_set_pool) only bumps: memory freed there is never used again, and past
 * the pool the driver takes the game's spare direct memory. PCSX2's renderer creates and frees textures, pipelines and
 * command memory all the time, so it would drain both (12-12, tvgs2: its first GSopen took 64 MiB of buffers and failed
 * at the next 64 MiB; the second failed at once). The module is linked with --wrap for the driver's
 * ps5vk_direct_mapping_create / _create_device / _destroy
 * (build_tvgs3.sh: LLD_EXTRA): a mapping the GS thread asks for comes from ONE
 * slice taken from the pool once (first fit, freed ranges merge), and a mapping in the slice goes back to it.
 * Everything else passes straight through. The driver's mapping (ps5vk_direct_memory.c): physical offset (-1 none,
 * -2 a pool mapping), bytes, address, region slots. A slice mapping gets a non-negative offset marker, so
 * vkFreeMemory calls destroy for it (it skips destroy for -2) - only the driver's own release path reads the offset. */
struct tv_dm
{
    int64_t off;
    uint64_t bytes;
    uint64_t addr;
    uint32_t rfirst, rcount;
};
static_assert(sizeof(tv_dm) == 32, "the driver's ps5vk_direct_mapping");
extern "C" {
int32_t __real_ps5vk_direct_mapping_create(tv_dm *m, size_t bytes, size_t alignment) __attribute__((weak));
int32_t __real_ps5vk_direct_mapping_create_device(tv_dm *m, size_t bytes, size_t alignment) __attribute__((weak));
void __real_ps5vk_direct_mapping_destroy(tv_dm *m) __attribute__((weak));
extern uint64_t g_ps5_pool_used __attribute__((weak));  /* the build's driver copy has them global (DRV_OBJCOPY_EXTRA) */
extern uint64_t g_ps5_pool_bytes __attribute__((weak));
}
#define TV_GSR_MARK 0x7e00000000000000ll
#define TV_GSR_MAXFREE 1024u
#define TV_GSR_KEEP (32ull << 20)  /* of the pool's free memory, what stays for anything else */
#define TV_GSR_MIN (64ull << 20)   /* a slice smaller than this: no GS */
#define TV_GSR_MAX (512ull << 20)
static struct
{
    volatile uint64_t base;
    uint64_t bytes;
    volatile uint64_t thread; /* pthread_self() of the GS thread */
    volatile int lock;
    uint32_t nfree, dropped;
    uint64_t fs[TV_GSR_MAXFREE], fe[TV_GSR_MAXFREE]; /* free ranges [fs, fe), by address */
    uint64_t used, peak, allocs, frees, fails, live;
} g_gsr;
static void tv_gsr_lock(void)
{
    while (__atomic_exchange_n(&g_gsr.lock, 1, __ATOMIC_ACQUIRE))
        sched_yield();
}
static void tv_gsr_unlock(void) { __atomic_store_n(&g_gsr.lock, 0, __ATOMIC_RELEASE); }
static uint64_t tv_gsr_round(uint64_t bytes) { return (bytes + 0x3fffull) & ~0x3fffull; }
static uint64_t tv_gsr_take(uint64_t bytes, uint64_t align)
{
    if (align < 0x4000)
        align = 0x4000;
    bytes = tv_gsr_round(bytes);
    tv_gsr_lock();
    for (uint32_t i = 0; i < g_gsr.nfree; i++)
    {
        const uint64_t a0 = g_gsr.fs[i], e0 = g_gsr.fe[i], s = (a0 + align - 1) & ~(align - 1);
        if (s < a0 || s + bytes > e0)
            continue;
        const bool left = s > a0, right = s + bytes < e0;
        if (left && right)
        {
            if (g_gsr.nfree == TV_GSR_MAXFREE)
                continue;
            for (uint32_t k = g_gsr.nfree; k > i + 1; k--)
                g_gsr.fs[k] = g_gsr.fs[k - 1], g_gsr.fe[k] = g_gsr.fe[k - 1];
            g_gsr.fe[i] = s;
            g_gsr.fs[i + 1] = s + bytes, g_gsr.fe[i + 1] = e0;
            g_gsr.nfree++;
        }
        else if (left)
            g_gsr.fe[i] = s;
        else if (right)
            g_gsr.fs[i] = s + bytes;
        else
        {
            for (uint32_t k = i; k + 1 < g_gsr.nfree; k++)
                g_gsr.fs[k] = g_gsr.fs[k + 1], g_gsr.fe[k] = g_gsr.fe[k + 1];
            g_gsr.nfree--;
        }
        g_gsr.used += bytes, g_gsr.allocs++, g_gsr.live++;
        if (g_gsr.used > g_gsr.peak)
            g_gsr.peak = g_gsr.used;
        tv_gsr_unlock();
        return s;
    }
    g_gsr.fails++;
    tv_gsr_unlock();
    return 0;
}
static void tv_gsr_give(uint64_t a, uint64_t bytes)
{
    bytes = tv_gsr_round(bytes);
    const uint64_t e = a + bytes;
    tv_gsr_lock();
    uint32_t j = 0;
    while (j < g_gsr.nfree && g_gsr.fs[j] < a)
        j++;
    const bool prev = j > 0 && g_gsr.fe[j - 1] == a, next = j < g_gsr.nfree && g_gsr.fs[j] == e;
    if (prev && next)
    {
        g_gsr.fe[j - 1] = g_gsr.fe[j];
        for (uint32_t k = j; k + 1 < g_gsr.nfree; k++)
            g_gsr.fs[k] = g_gsr.fs[k + 1], g_gsr.fe[k] = g_gsr.fe[k + 1];
        g_gsr.nfree--;
    }
    else if (prev)
        g_gsr.fe[j - 1] = e;
    else if (next)
        g_gsr.fs[j] = a;
    else if (g_gsr.nfree < TV_GSR_MAXFREE)
    {
        for (uint32_t k = g_gsr.nfree; k > j; k--)
            g_gsr.fs[k] = g_gsr.fs[k - 1], g_gsr.fe[k] = g_gsr.fe[k - 1];
        g_gsr.fs[j] = a, g_gsr.fe[j] = e;
        g_gsr.nfree++;
    }
    else
        g_gsr.dropped++; /* the free list is full: this range is lost (counted) */
    g_gsr.used -= bytes, g_gsr.frees++, g_gsr.live--;
    tv_gsr_unlock();
}
static bool tv_gsr_mine(void) { return g_gsr.base && g_gsr.thread == (uint64_t)(uintptr_t)pthread_self(); }
static int32_t tv_gsr_map(tv_dm *m, size_t bytes, size_t alignment)
{
    const uint64_t a = bytes ? tv_gsr_take(bytes, alignment) : 0;
    m->bytes = bytes, m->rfirst = 0, m->rcount = 0;
    m->off = a ? TV_GSR_MARK : -1;
    m->addr = a;
    return a ? 0 : (int32_t)0x8002000c; /* ENOMEM: the slice is full */
}
/* the driver's two ways in: _create (command memory, pipelines, queries...) and _create_device (VkDeviceMemory) */
extern "C" int32_t __wrap_ps5vk_direct_mapping_create(tv_dm *m, size_t bytes, size_t alignment)
{
    return tv_gsr_mine() ? tv_gsr_map(m, bytes, alignment) : __real_ps5vk_direct_mapping_create(m, bytes, alignment);
}
extern "C" int32_t __wrap_ps5vk_direct_mapping_create_device(tv_dm *m, size_t bytes, size_t alignment)
{
    return tv_gsr_mine() ? tv_gsr_map(m, bytes, alignment) : __real_ps5vk_direct_mapping_create_device(m, bytes, alignment);
}
extern "C" void __wrap_ps5vk_direct_mapping_destroy(tv_dm *m)
{
    const uint64_t b = g_gsr.base;
    if (b && m->addr >= b && m->addr < b + g_gsr.bytes)
    {
        tv_gsr_give(m->addr, m->bytes);
        m->off = -1, m->addr = 0, m->rcount = 0;
        return;
    }
    __real_ps5vk_direct_mapping_destroy(m);
}
/* TV mode: an anonymous mmap the kernel refuses comes from the module's heap instead (its chunks are the pool's direct
 * memory). Inside the game the anonymous (flexible) memory is used up - heap.cpp's note: a 20 MB one fails - and PCSX2 asks
 * for its 16 MiB GS local memory that way (GSAllocateWrappedMemory): tvgs6 12-12 aborted in GSLocalMemory there, right
 * after the whole Vulkan device had been built. Linked with --wrap=mmap --wrap=munmap; outside TV mode, or for a mapping
 * with an address, a file, MAP_FIXED or PROT_EXEC, or when the kernel gives it, nothing changes. */
/* FreeBSD's values (the SDK's sys/mman.h clashes with the module's own mprotect declaration) */
#define TV_MAP_FIXED 0x0010
#define TV_MAP_ANON 0x1000
#define TV_PROT_EXEC 0x04
#define TV_MAP_FAILED ((void *)-1)
extern "C" void *__real_mmap(void *, size_t, int, int, int, off_t);
extern "C" int __real_munmap(void *, size_t);
#define TV_MM_MAX 32
static struct { void *p; size_t n; int gen; } g_tvmm[TV_MM_MAX];
static int g_gsp_gen = 0; /* 0 = the linked-in GS; n = the n-th plugin loaded */
static volatile int g_tvmm_lock = 0;
static void tvmm_lock(void)
{
    while (__atomic_exchange_n(&g_tvmm_lock, 1, __ATOMIC_ACQUIRE))
        __asm__ volatile("pause");
}
extern "C" void *__wrap_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off)
{
    void *const r = __real_mmap(addr, len, prot, flags, fd, off);
    if (r != TV_MAP_FAILED || !g_tv_mode || addr || fd != -1 || !(flags & TV_MAP_ANON) || (flags & TV_MAP_FIXED) ||
        (prot & TV_PROT_EXEC) || !len)
        return r;
    const int e = errno;
    void *p = nullptr;
    if (posix_memalign(&p, len >= (256u << 10) ? 16384 : 4096, len) != 0 || !p)
    {
        flog(TV_LOG, "tv mode: an anonymous mmap of %zu KiB was refused (errno %d) and the module heap has no room either\n",
             len >> 10, e);
        errno = e;
        return TV_MAP_FAILED;
    }
    int slot = -1;
    tvmm_lock();
    for (int i = 0; i < TV_MM_MAX && slot < 0; i++)
        if (!g_tvmm[i].p)
            slot = i, g_tvmm[i].p = p, g_tvmm[i].n = len, g_tvmm[i].gen = g_gsp_gen;
    __atomic_store_n(&g_tvmm_lock, 0, __ATOMIC_RELEASE);
    if (slot < 0)
    {
        free(p);
        errno = e;
        return TV_MAP_FAILED;
    }
    memset(p, 0, len); /* as an anonymous mapping is */
    flog(TV_LOG, "tv mode: an anonymous mmap of %zu KiB was refused (errno %d) -> the module heap at %p instead\n", len >> 10,
         e, p);
    return p;
}
extern "C" int __wrap_munmap(void *addr, size_t len)
{
    if (addr)
    {
        void *mine = nullptr;
        tvmm_lock();
        for (int i = 0; i < TV_MM_MAX; i++)
            if (g_tvmm[i].p == addr)
            {
                mine = addr, g_tvmm[i].p = nullptr, g_tvmm[i].n = 0;
                break;
            }
        __atomic_store_n(&g_tvmm_lock, 0, __ATOMIC_RELEASE);
        if (mine)
        {
            free(mine);
            return 0;
        }
    }
    return __real_munmap(addr, len);
}
/* ---- the GS as a plugin, loaded while the game runs (ps6sx2 12-12; owner: "please do it without restarting the game") ----
 * /data/ps5-fg/tvgs-plugin.bin = the GS bundle linked on its own (a PIE) and turned by runs/ps6sx2/tools/mkgsplugin.py into
 * a flat image + a relocation list resolved against THIS module build (its build string must match). It is copied into
 * g_gsp_area (inside the module's RWX region), relocated, its constructors run, and the GS thread calls it from then on.
 * Checked at every GS open: switching tvgs off closes the GS, on again loads a newer plugin file if there is one (else
 * the one loaded, else the linked-in GS). Reloc kinds: 0 area + val, 1 module + val, 2 the module's GOT slot at val + add
 * (an import of the module's, as the game resolved it), 3 val as it is. */
/* abort() in the module is __wrap_abort (--wrap=abort): on the GS thread, while it runs the GS, it jumps back into the GS
 * thread's loop - the GS is given up, the game goes on (tvgs7 12-12: a lost GPU device made PS5SX2's hang exit end the game).
 * Elsewhere, or outside the GS, it is the real abort. __builtin_setjmp/longjmp: no libc jmp_buf needed. */
extern "C" __attribute__((noreturn)) void __real_abort(void);
static void *g_tv_gs_jmp[5];
static volatile int g_tv_gs_jmp_ok = 0;
static volatile uint64_t g_tv_gs_aborts = 0;
extern "C" __attribute__((noreturn)) void __wrap_abort(void)
{
    if (g_gs_orphan_thread && g_gs_orphan_thread == (uint64_t)(uintptr_t)pthread_self())
        tv_gs_park("aborted"); /* tvgs10: an orphaned GS thread that wakes up and gives up stays out of the way */
    if (g_tv_gs_jmp_ok && g_gsr.thread == (uint64_t)(uintptr_t)pthread_self())
    {
        g_tv_gs_jmp_ok = 0;
        g_tv_gs_aborts++;
        __builtin_longjmp(g_tv_gs_jmp, 1);
    }
    __real_abort();
}
#define TV_GSP_FILE "/data/ps5-fg/tvgs-plugin.bin"
#define TV_GSP_OPTS "/data/ps5-fg/tvgs-opts.txt"
#define TV_GSP_AREA (12u << 20) /* x2 (tvgs10); the tvgs9 GS image is 10.0 MiB with its .bss */
#define TV_GSP_API 11
alignas(0x4000) static uint8_t g_gsp_area[2][TV_GSP_AREA]; /* tvgs10: two - an orphaned GS keeps running in its own */
static int g_gsp_slot = 0;                                   /* the area the loaded plugin is in */
static int g_gsp_pinned = -1;                                /* the area an orphaned GS still has: never loaded over */
static int g_gsp_orphan_gen = -1;                            /* its plugin generation: its memory blocks are kept */
extern "C" __attribute__((used)) const char g_tvgsp_build[32] = "tvgsp " __DATE__ " " __TIME__;
extern "C" __attribute__((used, noinline)) void tvgsp_anchor(void) { __asm__ volatile(""); }
struct tv_gsp_hdr
{
    char magic[8]; /* "TVGSP01" */
    uint32_t hdr_bytes, n_relocs;
    uint64_t image_bytes, file_bytes, anchor_off;
    char build[32];
    uint64_t ctors_off;
    uint32_t ctors_n, pad;
    uint64_t api[TV_GSP_API]; /* open load_state transfer regs regs_bytes vsync readfifo frame open2 close api_version */
};
struct tv_gsp_rel
{
    uint64_t off, val;
    int64_t add; /* kind 2 only: added to the GOT slot's value */
    uint32_t kind, pad;
};
static_assert(sizeof(tv_gsp_rel) == 32, "plugin relocation record");
static int64_t g_gsp_mtime = -1, g_gsp_size = -1;
/* true = g_gs is the plugin (newly loaded or the one loaded before); false = the linked-in GS */
static bool tv_gsp_load(void)
{
    struct stat st;
    if (stat(TV_GSP_FILE, &st) != 0)
    {
        if (g_gsp_gen)
            flog(TV_LOG, "tvgsp: %s is gone - the linked-in GS from now on\n", TV_GSP_FILE);
        tv_gs_use_static();
        g_gsp_gen = 0, g_gsp_mtime = g_gsp_size = -1;
        return false;
    }
    if (g_gsp_gen && (int64_t)st.st_mtime == g_gsp_mtime && (int64_t)st.st_size == g_gsp_size)
        return true; /* the plugin loaded before, unchanged */
    const uint64_t t0 = tsc();
    const size_t bytes = (size_t)st.st_size;
    uint8_t *const buf = bytes > sizeof(tv_gsp_hdr) && bytes < (64u << 20) ? (uint8_t *)malloc(bytes) : nullptr;
    const char *why = buf ? nullptr : "bad size / no memory";
    if (buf)
    {
        const int fd = open(TV_GSP_FILE, O_RDONLY);
        size_t got = 0;
        while (fd >= 0 && got < bytes)
        {
            const ssize_t r = read(fd, buf + got, bytes - got);
            if (r <= 0)
                break;
            got += (size_t)r;
        }
        if (fd >= 0)
            close(fd);
        if (got != bytes)
            why = "short read";
    }
    const tv_gsp_hdr *const h = (const tv_gsp_hdr *)buf;
    if (!why && (memcmp(h->magic, "TVGSP01", 8) != 0 || h->hdr_bytes != sizeof(tv_gsp_hdr)))
        why = "not a plugin file (magic / header size)";
    if (!why && memcmp(h->build, g_tvgsp_build, sizeof(h->build)) != 0)
        why = "made for another module build";
    if (!why && (h->image_bytes > TV_GSP_AREA || h->file_bytes > h->image_bytes ||
                 sizeof(tv_gsp_hdr) + h->file_bytes + (uint64_t)h->n_relocs * sizeof(tv_gsp_rel) != bytes))
        why = "sizes do not add up";
    const uintptr_t mod = (uintptr_t)&tvgsp_anchor - (uintptr_t)(h ? h->anchor_off : 0);
    const tv_gsp_rel *const rl = h ? (const tv_gsp_rel *)(buf + sizeof(tv_gsp_hdr) + h->file_bytes) : nullptr;
    for (uint32_t i = 0; !why && i < h->n_relocs; i++)
        if (rl[i].off + 8 > h->image_bytes || rl[i].kind > 3 || (rl[i].kind == 0 && rl[i].val >= h->image_bytes))
            why = "a relocation out of range";
    for (int i = 0; !why && i < TV_GSP_API; i++)
        if (h->api[i] && h->api[i] >= h->image_bytes)
            why = "an entry point out of range";
    if (!why && (!h->api[0] || !h->api[1] || !h->api[2] || !h->api[3] || !h->api[4] || !h->api[5] || !h->api[6] || !h->api[7]))
        why = "an entry point missing";
    if (why)
    {
        flog(TV_LOG, "tvgsp: %s NOT loaded: %s - %s GS\n", TV_GSP_FILE, why, g_gsp_gen ? "keeping the plugin" : "the linked-in");
        if (buf)
            free(buf);
        if (!g_gsp_gen)
            tv_gs_use_static();
        g_gsp_mtime = (int64_t)st.st_mtime, g_gsp_size = (int64_t)st.st_size; /* not tried again until the file changes */
        return g_gsp_gen != 0;
    }
    /* the GS that was loaded before is closed (the caller); its 16 MiB GS memory block (and any other anonymous mmap
     * it fell back for) goes back to the heap - the linked-in GS's never does, it may be opened again */
    tvmm_lock();
    void *old[TV_MM_MAX];
    int nold = 0;
    for (int i = 0; i < TV_MM_MAX; i++)
        if (g_tvmm[i].p && g_tvmm[i].gen > 0 && g_tvmm[i].gen != g_gsp_orphan_gen)
            old[nold++] = g_tvmm[i].p, g_tvmm[i].p = nullptr, g_tvmm[i].n = 0;
    __atomic_store_n(&g_tvmm_lock, 0, __ATOMIC_RELEASE);
    for (int i = 0; i < nold; i++)
        free(old[i]);
    const int slot = g_gsp_pinned == g_gsp_slot ? 1 - g_gsp_slot : g_gsp_slot;
    uint8_t *const a = g_gsp_area[slot];
    memset(a, 0, (size_t)h->image_bytes);
    memcpy(a, buf + sizeof(tv_gsp_hdr), (size_t)h->file_bytes);
    for (uint32_t i = 0; i < h->n_relocs; i++)
    {
        uint64_t v = rl[i].val;
        switch (rl[i].kind)
        {
        case 0: v = (uint64_t)(uintptr_t)a + v; break;
        case 1: v = (uint64_t)mod + v; break;
        case 2: v = *(const volatile uint64_t *)(mod + (uintptr_t)v) + (uint64_t)rl[i].add; break;
        default: break;
        }
        memcpy(a + rl[i].off, &v, 8);
    }
    const uint32_t nrel = h->n_relocs, nct = h->ctors_n;
    const uint64_t cto = h->ctors_off;
    uint64_t api[TV_GSP_API];
    memcpy(api, h->api, sizeof(api));
    free(buf);
    g_gsp_gen++;
    for (uint32_t i = nct; i-- > 0;) /* .ctors: last to first */
    {
        uint64_t f;
        memcpy(&f, a + cto + 8ull * i, 8);
        if (f && f != ~0ull)
            ((void (*)(void))(uintptr_t)f)();
    }
#define TV_GSP_FN(i) (api[i] ? (void *)(a + api[i]) : nullptr)
    g_gs.open = (int (*)(void (*)(const char *), int))TV_GSP_FN(0);
    g_gs.load_state = (int (*)(const void *, unsigned, const void *, unsigned))TV_GSP_FN(1);
    g_gs.transfer = (void (*)(int, const void *, unsigned))TV_GSP_FN(2);
    g_gs.regs = (void (*)(const void *, unsigned))TV_GSP_FN(3);
    g_gs.regs_bytes = (unsigned (*)(void))TV_GSP_FN(4);
    g_gs.vsync = (void (*)(int))TV_GSP_FN(5);
    g_gs.readfifo = (void (*)(unsigned, void *))TV_GSP_FN(6);
    g_gs.frame = (int (*)(unsigned *, int, int))TV_GSP_FN(7);
    g_gs.open2 = (int (*)(void (*)(const char *), const char *))TV_GSP_FN(8);
    g_gs.close = (void (*)(void))TV_GSP_FN(9);
    g_gs.api_version = (int (*)(void))TV_GSP_FN(10);
#undef TV_GSP_FN
    g_gsp_mtime = (int64_t)st.st_mtime, g_gsp_size = (int64_t)st.st_size;
    g_gsp_slot = slot;
    flog(TV_LOG, "tvgsp: plugin #%d loaded from %s (area %d): %llu KiB image at %p, %u relocations, %u constructors, API %d, %.0f ms "
                 "(%d old GS memory blocks given back)\n",
         g_gsp_gen, TV_GSP_FILE, slot, (unsigned long long)(bytes >> 10),
         (void *)a, nrel, nct, g_gs.api_version ? g_gs.api_version() : -1, (double)TSC_NS(t0, tsc()) / 1e6, nold);
    return true;
}
/* the options for the next GS open (PCSX2 GS settings, ps2gs_api.cpp parse_opts); empty = defaults */
static void tv_gsp_opts(char *out, size_t cap)
{
    out[0] = 0;
    const int fd = open(TV_GSP_OPTS, O_RDONLY);
    if (fd < 0)
        return;
    const ssize_t r = read(fd, out, cap - 1);
    close(fd);
    out[r > 0 ? r : 0] = 0;
}
/* the slice, once: the pool's free memory less what frame generation keeps, at most 256 MiB; false = no GS */
static bool tv_gsr_carve(void)
{
    if (g_gsr.base)
        return true;
    if (!__real_ps5vk_direct_mapping_create || !__real_ps5vk_direct_mapping_create_device || !&g_ps5_pool_bytes || !&g_ps5_pool_used)
    {
        flog(TV_LOG, "tvgs: this build cannot give the GS its own GPU memory (no --wrap / pool counters) - no GS\n");
        return false;
    }
    const uint64_t pool = g_ps5_pool_bytes, used = g_ps5_pool_used, fr = pool > used ? pool - used : 0;
    uint64_t want = fr > TV_GSR_KEEP ? (fr - TV_GSR_KEEP) & ~((2ull << 20) - 1) : 0;
    if (want > TV_GSR_MAX)
        want = TV_GSR_MAX;
    flog(TV_LOG, "tvgs: GPU memory: the driver's pool %llu MiB, %llu MiB used, %llu MiB free -> a %llu MiB slice for the GS "
         "(%llu MiB stay free)\n", (unsigned long long)(pool >> 20), (unsigned long long)(used >> 20),
         (unsigned long long)(fr >> 20), (unsigned long long)(want >> 20), (unsigned long long)((fr - want) >> 20));
    if (want < TV_GSR_MIN)
    {
        flog(TV_LOG, "tvgs: too little GPU memory for the GS (it needs %llu MiB) - no GS\n", (unsigned long long)(TV_GSR_MIN >> 20));
        return false;
    }
    tv_dm m;
    memset(&m, 0, sizeof(m));
    const int32_t rc = __real_ps5vk_direct_mapping_create(&m, (size_t)want, 2u << 20); /* never destroyed */
    if (rc != 0 || !m.addr)
    {
        flog(TV_LOG, "tvgs: the %llu MiB slice could not be had (rc %#x) - no GS\n", (unsigned long long)(want >> 20), (unsigned)rc);
        return false;
    }
    g_gsr.nfree = 1, g_gsr.fs[0] = m.addr, g_gsr.fe[0] = m.addr + want;
    g_gsr.bytes = want;
    __atomic_store_n(&g_gsr.base, m.addr, __ATOMIC_RELEASE);
    flog(TV_LOG, "tvgs: GS slice %llu MiB at %#llx (%s)\n", (unsigned long long)(want >> 20), (unsigned long long)m.addr,
         m.off == -2 ? "from the pool" : "NOT from the pool: the driver's fallback");
    return true;
}

extern "C" void lsfg_heap_large_stats(int *records, size_t *live, size_t *freed, size_t *chunk_size, size_t *chunk_used,
                                      size_t *boot_used);
/* the module heap's large blocks, for the GS's open/close lines: a GS that does not give everything back shows here */
static const char *tv_heap_large(char *b, size_t n)
{
    int r = 0;
    size_t l = 0, f = 0, cs = 0, cu = 0, bu = 0;
    lsfg_heap_large_stats(&r, &l, &f, &cs, &cu, &bu);
    snprintf(b, n, "large blocks: %d records (of 4096), live %zu MiB, free %zu MiB, chunks %zu of %zu MiB used, boot area %zu KiB",
             r, l >> 20, f >> 20, cu >> 20, cs >> 20, bu >> 10);
    return b;
}
#define TV_DUMP_FLAG "/data/ps5-fg/switches/tvdump"
/* this thread's CPU time (FreeBSD CLOCK_THREAD_CPUTIME_ID 14): how much of "busy" is the GS really running */
static uint64_t tv_thread_cpu_ns(void)
{
    struct timespec ts;
    if (clock_gettime((clockid_t)14, &ts) != 0)
        return 0;
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
static void *tv_gs_thread(void *arg)
{
    const int gen = (int)(intptr_t)arg; /* 0 = the first GS thread, 1 = the one started after a stuck GS */
    g_gsr.thread = (uint64_t)(uintptr_t)pthread_self(); /* every GPU mapping this thread makes comes from the slice */
    if (g_tv_mode)
        lsfg_heap_arena_thread(g_gsr.thread); /* and every small block its malloc/new asks for from the module's arena */
    /* the state lives in globals (g_gs_opened, g_gs_dead, g_tv_gs_fd, g_gs_static_dead): read again after a jump back
     * from __wrap_abort, and reset by the watchdog when it gives the TV to a new GS thread */
    bool said_off = false, said_mode = false;
    int open_fails = 0;
    if (gen == 0)
        tv_gs_use_static();
    else
        flog(TV_LOG, "tvgs: GS thread #%d started (the old one is stuck) - opens a fresh plugin GS in the other area\n", gen + 1);
    for (;;)
    {
        if (gen != __atomic_load_n(&g_gs_live_gen, __ATOMIC_ACQUIRE))
            tv_gs_park("woke up");
        if (!sw_on(TV_FLAG) || !sw_on(TV_GS_FLAG) || !g_tv_img)
        {
            g_tv_gs_drawing = 0;
            open_fails = 0; /* switched off: the next switch-on tries again */
            g_gs_auto_retries = 0;
            g_gs_gpu_hung = false;
            if (g_gs_dead)
            {
                g_gs_dead = false;
                flog(TV_LOG, "tvgs: switched off after the GS gave up - the next switch-on starts a new one%s\n",
                     g_gs_static_dead ? " (the linked-in GS cannot start twice: put a plugin in place)" : " (the plugin is loaded afresh)");
            }
            if (g_gs_opened && g_gs.close)
            {
                /* closed, so the next switch-on opens it again - with a newer plugin / other options if there are */
                const uint64_t tc = tsc();
                tv_gs_enter(GSC_CLOSE);
                g_gs.close();
                tv_gs_leave(gen);
                g_gs_opened = false;
                char hb[200];
                flog(TV_LOG, "tvgs: switched off - GS closed in %.0f ms | GS memory %llu of %llu MiB used, %llu mappings | %s\n",
                     (double)TSC_NS(tc, tsc()) / 1e6, (unsigned long long)(g_gsr.used >> 20),
                     (unsigned long long)(g_gsr.bytes >> 20), (unsigned long long)g_gsr.live, tv_heap_large(hb, sizeof(hb)));
            }
            usleep(500000);
            continue;
        }
        if (g_gs_dead)
        {
            /* tvgs10: with a plugin in place a fresh GS starts by itself 3 s after a fatal error (3 times per switch-on;
             * the core sends a new header to the new connection) - no switch toggle, no game restart */
            if (!g_gs_static_dead && !g_gs_gpu_hung && g_gs_auto_retries < 3 && TSC_NS(g_gs_dead_t, tsc()) > 3000000000ull)
            {
                g_gs_dead = false;
                g_gs_auto_retries = g_gs_auto_retries + 1;
                flog(TV_LOG, "tvgs: starting a fresh GS by itself (%d of 3 until the next switch-on)\n", g_gs_auto_retries);
                continue;
            }
            usleep(500000);
            continue;
        }
        if (!g_gs_opened && open_fails >= 3)
        {
            if (open_fails++ == 3)
                flog(TV_LOG, "tvgs: the GS did not open 3 times - switch tvgs off and on to try again\n");
            usleep(2000000);
            continue;
        }
        if (!g_tv_mode)
        {
            if (!said_mode)
                flog(TV_LOG, "tvgs: the GS runs only in TV mode - have /data/ps5-fg/switches/tvgs on when the game starts (frame "
                             "generation is then off for that launch)\n");
            said_mode = true;
            usleep(5000000);
            continue;
        }
        if (!ps2gs_open || !ps2gs_frame)
        {
            if (!said_off)
                flog(TV_LOG, "tvgs: this build has no GS (ps2gs.o not linked)\n");
            said_off = true;
            usleep(5000000);
            continue;
        }
        uint32_t ip = 0;
        uint16_t port = 0;
        if (!tv_src(&ip, &port))
        {
            usleep(2000000);
            continue;
        }
        struct sockaddr_in a;
        memset(&a, 0, sizeof(a));
        a.sin_len = sizeof(a);
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = ip;
        a.sin_port = htons(TV_GS_PORT);
        const int fd = socket(AF_INET, SOCK_STREAM, 0);
        tv_nosigpipe(fd);
        if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof(a)) != 0)
        {
            if (fd >= 0)
                close(fd);
            usleep(2000000);
            continue;
        }
        const int rcvbuf = 1 << 20; /* tvgs13: was 4 MiB - up to 25 ms of a 165 MB/s stream queued in front of the GS */
        (void)setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
        g_tv_gs_fd = fd;
        if (__builtin_setjmp(g_tv_gs_jmp) != 0)
        {
            /* back from __wrap_abort: the GS called abort (PS5SX2's lost-device exit, a failed assert) */
            g_tv_gs_jmp_ok = 0;
            __atomic_store_n(&g_gs_call_t0, 0, __ATOMIC_RELEASE); /* out of the GS call it aborted in */
            if (g_tv_gs_fd >= 0)
                close(g_tv_gs_fd);
            g_tv_gs_fd = -1;
            g_tv_gs_drawing = 0;
            g_gs_opened = false;
            g_gs_dead = true;
            g_gs_dead_t = tsc();
            if (tv_gs_recent_gpu_hang())
                g_gs_gpu_hung = true;
            if (g_gsp_gen)
                g_gsp_mtime = -1; /* the plugin file is loaded afresh next time (its statics start clean) */
            else
                g_gs_static_dead = true;
            char hb[200];
            flog(TV_LOG, "tvgs: the GS stopped on a fatal error (abort #%llu: a lost GPU device - see ps2gs-vkhang.txt - or a "
                         "failed check: ps2gs lines above) - the game goes on; %s | GS memory %llu of %llu "
                         "MiB stays used | %s\n",
                 (unsigned long long)g_tv_gs_aborts,
                 g_gs_static_dead ? "the linked-in GS cannot start twice: put a plugin in place and switch tvgs off and on"
                 : g_gs_gpu_hung ? "a GPU HANG (hang report just written): no fresh GS by itself - the TV keeps its last "
                                   "picture; switch tvgs off and on to try again"
                 : g_gs_auto_retries < 3 ? "a fresh GS starts by itself in 3 s"
                                         : "3 fresh GSs gave up: switch tvgs off and on for another",
                 (unsigned long long)(g_gsr.used >> 20), (unsigned long long)(g_gsr.bytes >> 20), tv_heap_large(hb, sizeof(hb)));
            continue;
        }
        g_tv_gs_jmp_ok = 1;
        if (!g_gs_opened)
        {
            if (!tv_gsr_carve())
            {
                close(fd);
                open_fails = 4; /* no slice (logged): no GS until the switch goes off and on */
                continue;
            }
            const bool plug = tv_gsp_load();
            if (!plug && g_gs_static_dead)
            {
                flog(TV_LOG, "tvgs: the linked-in GS gave up before and cannot start again - put %s in place, then switch "
                             "tvgs off and on\n", TV_GSP_FILE);
                close(fd);
                open_fails = 4;
                continue;
            }
            char opts[1024];
            tv_gsp_opts(opts, sizeof(opts));
            char hb[200];
            flog(TV_LOG, "tvgs: opening the GS (%s, options \"%s\") | %s\n", plug ? "plugin" : "linked-in", opts,
                 tv_heap_large(hb, sizeof(hb)));
            const uint64_t t = tsc();
            tv_gs_enter(GSC_OPEN);
            const int rc = g_gs.open2 ? g_gs.open2(tv_gs_log, opts) : g_gs.open(tv_gs_log, 1);
            tv_gs_leave(gen);
            size_t a_size = 0, a_used = 0, a_live = 0, a_peak = 0;
            unsigned long long a_allocs = 0, a_full = 0;
            lsfg_heap_arena_stats(&a_size, &a_used, &a_live, &a_peak, &a_allocs, &a_full);
            flog(TV_LOG, "tvgs: GS open -> %d after %.0f ms | GS memory %llu of %llu MiB used (peak %llu), %llu mappings, "
                 "%llu refused | CPU arena %zu of %zu MiB (peak %zu), %llu blocks, %llu small blocks to the game's heap\n", rc,
                 (double)TSC_NS(t, tsc()) / 1e6, (unsigned long long)(g_gsr.used >> 20),
                 (unsigned long long)(g_gsr.bytes >> 20), (unsigned long long)(g_gsr.peak >> 20),
                 (unsigned long long)g_gsr.live, (unsigned long long)g_gsr.fails, a_live >> 20, a_size >> 20, a_peak >> 20,
                 a_allocs, a_full);
            if (rc != 0)
            {
                close(fd);
                open_fails++;
                usleep(10000000);
                continue;
            }
            g_gs_opened = true;
        }
        flog(TV_LOG, "tvgs: GS stream from %u.%u.%u.%u:%d\n", ip & 0xff, ip >> 8 & 0xff, ip >> 16 & 0xff, ip >> 24, TV_GS_PORT);
        g_tv_gsr.fd = fd, g_tv_gsr.pos = g_tv_gsr.end = 0, g_tv_gsr.total = 0;
        g_tv_gs_drawing = 1;
        const char *why = "the source closed";
        uint64_t n[4] = {}, frames = 0, bad_frames = 0, gs_ns = 0, frame_ns = 0, headers = 0;
        uint64_t p_total = 0, p_n1 = 0, p_frames = 0, p_gs = 0, p_frame = 0;
        uint64_t xf_ns = 0, vs_ns = 0, p_xf = 0, p_vs = 0, p_cpu = tv_thread_cpu_ns();
        bool have_state = false;
        const uint64_t t0 = tsc();
        uint64_t t_last = t0;
        for (;;)
        {
            uint8_t id;
            if (!tv_gs_read(&id, 1))
                break;
            if (id == 0xff)
            {
                if (!tv_gs_header(&why, gen))
                    break;
                have_state = true;
                headers++;
                continue;
            }
            if (!have_state)
            {
                why = "packets before a header";
                break;
            }
            const uint64_t t1 = tsc();
            if (id == 0)
            {
                uint8_t path;
                uint32_t size;
                if (!tv_gs_read(&path, 1) || !tv_gs_read(&size, 4))
                    break;
                if (size > TV_GS_BUF)
                {
                    flog(TV_LOG, "tvgs: a %u-byte transfer (path %u) - too big\n", size, path);
                    why = "a transfer too big";
                    break;
                }
                if (!tv_gs_read(g_tv_gs_buf, size))
                    break;
                const uint64_t x0 = tsc();
                tv_gs_enter(GSC_TRANSFER);
                g_gs.transfer(path, g_tv_gs_buf, size);
                tv_gs_leave(gen);
                xf_ns += TSC_NS(x0, tsc());
            }
            else if (id == 1)
            {
                uint8_t field;
                if (!tv_gs_read(&field, 1))
                    break;
                const uint64_t v0 = tsc();
                tv_gs_enter(GSC_VSYNC);
                g_gs.vsync(field);
                tv_gs_leave(gen);
                vs_ns += TSC_NS(v0, tsc());
                if (!sw_on(TV_FLAG) || !sw_on(TV_GS_FLAG))
                {
                    why = "switched off";
                    break;
                }
                /* tvgs13: every vsync the newest frame into the picture the console shows next (the TV takes ~8 ms
                   newer frames on average); switch tvgs-half = every 2nd vsync, as up to tvgs12 */
                if (!sw_on(TV_GS_HALF_FLAG) || (n[1] & 1u) == 1u)
                {
                    const uint64_t f0 = tsc();
                    const int back = tv_stream_back();
                    tv_gs_enter(GSC_FRAME);
                    const int frc = g_gs.frame((unsigned *)tv_pic(back), (int)TV_W, (int)TV_H);
                    tv_gs_leave(gen);
                    if (frc == 0)
                    {
                        tv_flush(tv_pic(back), TV_BYTES);
                        g_tv_streaming = 1;
                        tv_stream_show(back);
                        frames++;
                        if (sw_on(TV_DUMP_FLAG)) /* one frame as raw RGBA 640 x 448 for the PC (tools: tvgs-frame.rgba) */
                        {
                            const int df = open("/data/ps5-fg/logs/tvgs-frame.rgba", O_WRONLY | O_CREAT | O_TRUNC, 0777);
                            if (df >= 0)
                            {
                                (void)!write(df, tv_pic(back), TV_BYTES);
                                close(df);
                            }
                            sw_set(TV_DUMP_FLAG, false); /* one frame per switch-on (the cache too, at once) */
                            flog(TV_LOG, "tvgs: frame %llu written to /data/ps5-fg/logs/tvgs-frame.rgba (%u x %u RGBA)\n",
                                 (unsigned long long)frames, (unsigned)TV_W, (unsigned)TV_H);
                        }
                    }
                    else
                        bad_frames++;
                    frame_ns += TSC_NS(f0, tsc());
                }
            }
            else if (id == 2)
            {
                uint32_t qwc;
                if (!tv_gs_read(&qwc, 4))
                    break;
                if ((qwc + 1ull) * 16ull > TV_GS_BUF)
                {
                    why = "a FIFO read too big";
                    break;
                }
                tv_gs_enter(GSC_FIFO);
                g_gs.readfifo(qwc, g_tv_gs_buf);
                tv_gs_leave(gen);
            }
            else if (id == 3)
            {
                tv_gs_enter(GSC_REGSB);
                const uint32_t rb = g_gs.regs_bytes();
                tv_gs_leave(gen);
                if (!tv_gs_read(g_tv_gs_buf, rb))
                    break;
                tv_gs_enter(GSC_REGS);
                g_gs.regs(g_tv_gs_buf, rb);
                tv_gs_leave(gen);
            }
            else
            {
                flog(TV_LOG, "tvgs: unknown packet %u\n", id);
                why = "an unknown packet";
                break;
            }
            n[id & 3]++;
            gs_ns += TSC_NS(t1, tsc());
            const uint64_t now = tsc();
            if (TSC_NS(t_last, now) >= 10000000000ull)
            {
                const double s = (double)TSC_NS(t_last, now) / 1e9;
                size_t a_size = 0, a_used = 0, a_live = 0, a_peak = 0;
                unsigned long long a_allocs = 0, a_full = 0;
                lsfg_heap_arena_stats(&a_size, &a_used, &a_live, &a_peak, &a_allocs, &a_full);
                const uint64_t cpu = tv_thread_cpu_ns();
                flog(TV_LOG, "tvgs: GS thread CPU %.0f ms per s | in transfers %.0f, in vsyncs %.0f, in frame copies %.0f ms per s\n",
                     (double)(cpu - p_cpu) / 1e6 / s, (double)(xf_ns - p_xf) / 1e6 / s, (double)(vs_ns - p_vs) / 1e6 / s,
                     (double)(frame_ns - p_frame) / 1e6 / s);
                p_cpu = cpu, p_xf = xf_ns, p_vs = vs_ns;
                flog(TV_LOG, "tvgs: %.1f MB/s in, %.1f vsyncs/s, %.1f frames/s shown (%llu failed) | GS thread busy %.0f ms per s "
                     "(frame copies %.0f) | transfers %llu, FIFO reads %llu, headers %llu | GS memory %llu of %llu MiB "
                     "(peak %llu, %llu mappings, %llu refused, %u free ranges, %u lost) | CPU arena %zu of %zu MiB (peak %zu), "
                     "%llu small blocks to the game's heap\n",
                     (double)(g_tv_gsr.total - p_total) / 1e6 / s, (double)(n[1] - p_n1) / s, (double)(frames - p_frames) / s,
                     (unsigned long long)bad_frames, (double)(gs_ns - p_gs) / 1e6 / s, (double)(frame_ns - p_frame) / 1e6 / s,
                     (unsigned long long)n[0], (unsigned long long)n[2], (unsigned long long)headers,
                     (unsigned long long)(g_gsr.used >> 20), (unsigned long long)(g_gsr.bytes >> 20),
                     (unsigned long long)(g_gsr.peak >> 20), (unsigned long long)g_gsr.live, (unsigned long long)g_gsr.fails,
                     g_gsr.nfree, g_gsr.dropped, a_live >> 20, a_size >> 20, a_peak >> 20, a_full);
                p_total = g_tv_gsr.total, p_n1 = n[1], p_frames = frames, p_gs = gs_ns, p_frame = frame_ns, t_last = now;
            }
        }
        g_tv_gs_jmp_ok = 0;
        close(fd);
        g_tv_gs_fd = -1;
        g_tv_gs_drawing = 0;
        flog(TV_LOG, "tvgs: GS stream ended (%s) after %.1f s: %llu vsyncs, %llu frames shown - the last one stays\n", why,
             (double)TSC_NS(t0, tsc()) / 1e9, (unsigned long long)n[1], (unsigned long long)frames);
        usleep(1000000);
    }
    return nullptr;
}

static bool tv_start_thread_on(void *(*fn)(void *), void *stk, size_t bytes)
{
    pthread_attr_t attr;
    pthread_t th = {};
    bool ok = false;
    if (pthread_attr_init(&attr) == 0)
    {
        if (pthread_attr_setstack(&attr, stk, bytes) == 0)
            ok = pthread_create(&th, &attr, fn, nullptr) == 0;
        pthread_attr_destroy(&attr);
    }
    return ok;
}

static bool tv_start_thread(void *(*fn)(void *))
{
    void *stk = nullptr;
    pthread_attr_t attr;
    pthread_t th = {};
    bool ok = false;
    if (posix_memalign(&stk, 0x4000, TV_STACK_BYTES) == 0 && stk && pthread_attr_init(&attr) == 0)
    {
        if (pthread_attr_setstack(&attr, stk, TV_STACK_BYTES) == 0)
            ok = pthread_create(&th, &attr, fn, nullptr) == 0;
        pthread_attr_destroy(&attr);
    }
    return ok;
}

/* ---- tvgs10: GS thread start, the watchdog, the driver's stderr ---- */
static bool tv_gs_start_thread(int gen)
{
    g_gs_stack_lo = (uint64_t)(uintptr_t)g_tv_gs_stack[gen];
    g_gs_stack_hi = g_gs_stack_lo + TV_GS_STACK;
    pthread_attr_t attr;
    pthread_t th = {};
    bool ok = false;
    if (pthread_attr_init(&attr) == 0)
    {
        if (pthread_attr_setstack(&attr, g_tv_gs_stack[gen], TV_GS_STACK) == 0)
            ok = pthread_create(&th, &attr, tv_gs_thread, (void *)(intptr_t)gen) == 0;
        pthread_attr_destroy(&attr);
    }
    return ok;
}

#define TV_GS_STUCK_S 15 /* the plugin's own fence waits give up after 10 s (abort -> back to the loop): this is for the rest */
#define TV_GS_STACKFILE "/data/ps5-fg/logs/tvgs-stuck-stack.bin"
/* what the stuck GS thread is doing: the code addresses on its stack below the GS call (live frames and older ones
 * mixed - tools resolve them against the module + plugin), and the stack itself to a file */
static void tv_gs_stuck_report(void)
{
    const uint64_t sp = g_gs_call_sp, lo = g_gs_stack_lo, hi = g_gs_stack_hi;
    if (sp <= lo || sp > hi)
    {
        flog(TV_LOG, "tvgs: watchdog: the stuck call's stack pointer %#llx is outside the GS stack %#llx..%#llx\n",
             (unsigned long long)sp, (unsigned long long)lo, (unsigned long long)hi);
        return;
    }
    const uint64_t from = sp - lo > (256u << 10) ? sp - (256u << 10) : lo, to = hi - sp > 4096 ? sp + 4096 : hi;
    const uint64_t anchor = (uint64_t)(uintptr_t)&tvgsp_anchor, area = (uint64_t)(uintptr_t)g_gsp_area[g_gsp_slot];
    const int fd = open(TV_GS_STACKFILE, O_WRONLY | O_CREAT | O_TRUNC, 0777);
    if (fd >= 0)
    {
        uint64_t h[8] = {0x314b545347535654ull /* "TVGSSTK1" */, anchor, area, (uint64_t)g_gsp_gen, sp, from, to - from,
                         (uint64_t)g_gs_call_what};
        (void)!write(fd, h, sizeof(h));
        (void)!write(fd, (const void *)(uintptr_t)from, (size_t)(to - from));
        close(fd);
    }
    char line[1200];
    int n = 0, k = 0;
    for (uint64_t q = sp & ~7ull; q >= from + 8 && k < 48; q -= 8)
    {
        const uint64_t v = *(const volatile uint64_t *)(uintptr_t)(q - 8);
        const bool in_mod = v > anchor - (96ull << 20) && v < anchor + (96ull << 20);
        const bool in_plug = v >= area && v < area + TV_GSP_AREA;
        if (!in_mod && !in_plug)
            continue;
        if (n < (int)sizeof(line) - 32)
            n += snprintf(line + n, sizeof(line) - (size_t)n, " %c%+llx@-%llx", in_plug ? 'p' : 'a',
                          (long long)(in_plug ? v - area : v - anchor), (unsigned long long)(sp - (q - 8)));
        k++;
    }
    line[n < (int)sizeof(line) ? n : (int)sizeof(line) - 1] = 0;
    flog(TV_LOG, "tvgs: watchdog: stack below the call (a = anchor %#llx +, p = plugin area %#llx +, @-depth):%s | %llu bytes "
                 "to %s\n", (unsigned long long)anchor, (unsigned long long)area, line, (unsigned long long)(to - from),
         TV_GS_STACKFILE);
}

/* the TV thread, every 200 ms: a GS call that does not come back */
static void tv_gs_watchdog(void)
{
    static uint64_t said_t0 = 0;
    static int said_s = 0;
    static bool said_second = false;
    const uint64_t t0 = __atomic_load_n(&g_gs_call_t0, __ATOMIC_ACQUIRE);
    if (!t0)
        return;
    const int secs = (int)(TSC_NS(t0, tsc()) / 1000000000ull);
    if (secs < 5)
        return;
    if (t0 != said_t0)
        said_t0 = t0, said_s = 0;
    const int what = g_gs_call_what;
    const char *name = what > 0 && what < (int)(sizeof(k_gs_call_names) / sizeof(k_gs_call_names[0])) ? k_gs_call_names[what] : "?";
    /* tvgs11: open / close / load_state compile shaders - slow but not stuck (tvgs10: a 15 s open was taken over and
     * the two opens then crawled for 10+ minutes): logged every 30 s, never taken over */
    const bool slow_ok = what == GSC_OPEN || what == GSC_CLOSE || what == GSC_LOAD;
    if (secs >= said_s + (slow_ok ? 30 : 5))
    {
        flog(TV_LOG, "tvgs: watchdog: the GS thread is in the GS's %s for %d s%s\n", name, secs,
             slow_ok ? " (shader compiles - waiting)" : "");
        said_s = secs;
    }
    if (secs < TV_GS_STUCK_S || slow_ok)
        return;
    if (g_gs_gpu_hung || tv_gs_recent_gpu_hang())
    {
        /* tvgs12: stuck because the GPU hung - a second GS would hang on it too (12-12 04:23) */
        static bool said_hang = false;
        if (!said_hang)
            flog(TV_LOG, "tvgs: watchdog: the GS is stuck after a GPU hang (hang report just written) - left alone, no "
                         "second GS\n");
        said_hang = true;
        g_gs_gpu_hung = true;
        return;
    }
    if (g_gs_orphan_thread)
    {
        if (!said_second)
            flog(TV_LOG, "tvgs: watchdog: a SECOND stuck GS thread - no third one this launch (the TV needs a game restart)\n");
        said_second = true;
        return;
    }
    tv_gs_stuck_report();
    /* the stuck thread becomes the orphan: its plugin area and memory blocks are kept, it parks when it comes back */
    g_gs_orphan_thread = g_gsr.thread;
    if (g_gsp_gen)
        g_gsp_pinned = g_gsp_slot, g_gsp_orphan_gen = g_gsp_gen;
    else
        g_gs_static_dead = true;
    g_gsp_mtime = -1; /* the new thread loads the plugin afresh (into the other area) */
    const int fd = g_tv_gs_fd;
    __atomic_store_n(&g_gs_live_gen, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_gs_call_t0, 0, __ATOMIC_RELEASE);
    g_tv_gs_jmp_ok = 0;
    g_tv_gs_fd = -1;
    g_gs_opened = false, g_gs_dead = false;
    g_gs_auto_retries = 0;
    g_tv_gs_drawing = 0;
    if (fd >= 0)
        close(fd); /* the core sees the GS client leave and sends the new one a fresh header */
    const bool ok = tv_gs_start_thread(1);
    flog(TV_LOG, "tvgs: watchdog: the GS stuck in %s for %d s is left behind (%s, GS memory %llu of %llu MiB stays with it) - "
                 "a new GS thread %s\n", name, secs, g_gsp_gen ? "its plugin area is kept" : "the linked-in GS: a plugin is needed now",
         (unsigned long long)(g_gsr.used >> 20), (unsigned long long)(g_gsr.bytes >> 20),
         ok ? "takes the TV (a fresh plugin GS)" : "could NOT be started");
}

/* the driver's stderr/stdout (Mesa/ps5vk messages): dup2 onto fd 1/2 is refused inside the game, so libc's FILE pointers
 * themselves go to a file - only after the page they are in is shown writable */
#define TV_STDERR_FILE "/data/ps5-fg/logs/tv-stderr.txt"
static FILE *g_tv_err = nullptr;
static void tv_stdio_capture(void)
{
    void *st = nullptr, *en = nullptr;
    uint32_t p1 = 0, p2 = 0; /* sceKernelQueryMemoryProtection: declared weak in dcbprobe.inc */
    if (!sceKernelQueryMemoryProtection)
    {
        flog(TV_LOG, "tv mode: driver stderr NOT captured: no sceKernelQueryMemoryProtection\n");
        return;
    }
    const int r1 = sceKernelQueryMemoryProtection((void *)&__stderrp, &st, &en, &p1);
    const int r2 = sceKernelQueryMemoryProtection((void *)&__stdoutp, &st, &en, &p2);
    if (r1 != 0 || r2 != 0 || !(p1 & 2) || !(p2 & 2))
    {
        flog(TV_LOG, "tv mode: driver stderr NOT captured: libc's FILE pointers are not shown writable (rc %d/%d, prot %#x/%#x)\n",
             r1, r2, p1, p2);
        return;
    }
    FILE *f = fopen(TV_STDERR_FILE, "w");
    if (!f)
    {
        flog(TV_LOG, "tv mode: driver stderr NOT captured: %s could not be opened\n", TV_STDERR_FILE);
        return;
    }
    (void)setvbuf(f, nullptr, _IONBF, 0);
    fprintf(f, "tv-stderr: the driver's stderr + stdout from here (tvgs10)\n");
    g_tv_err = f;
    __stderrp = f;
    __stdoutp = f;
    flog(TV_LOG, "tv mode: the driver's stderr + stdout go to %s\n", TV_STDERR_FILE);
}
/* every 10 s from the TV thread: the file never grows past 16 MiB */
static void tv_stdio_trim(void)
{
    FILE *f = g_tv_err;
    if (!f)
        return;
    flockfile(f);
    if (ftell(f) > (16l << 20))
    {
        (void)!ftruncate(fileno(f), 0);
        (void)fseek(f, 0, SEEK_SET);
        fprintf(f, "tv-stderr: cut at 16 MiB\n");
    }
    funlockfile(f);
}

/* the worker (dcbp_poll): the threads start the first time the switch is seen; no other work here */
static void tvcard_poll(void)
{
    if (__atomic_load_n(&g_tv_started, __ATOMIC_ACQUIRE) || !sw_on(TV_FLAG))
        return;
    __atomic_store_n(&g_tv_started, 1, __ATOMIC_RELEASE);
    const bool a = tv_start_thread(tv_thread), b = a && tv_start_thread(tv_stream_thread);
    if (a) /* phase E: the Games page (switch tvpage) */
        flog(TV_LOG, "tvpage: thread %s\n", tv_start_thread(tv_page_thread) ? "started (switch tvpage)" : "could NOT be started");
    if (b && ps2gs_open) /* plan D: the GS thread (waits for /data/ps5-fg/switches/tvgs) */
        flog(TV_LOG, "tvcard: GS thread %s\n", tv_gs_start_thread(0) ? "started (switch tvgs, port 9132)"
                                                                                                 : "could not be started");
    if (b && tv_audio_possible()) /* step 5b: the console's sound (before the first connection says hello) */
        (void)tv_start_thread(tv_audio_thread);
    else if (b)
        flog(TV_LOG, "tvcard: sound: no audio functions from the loader - the console stays silent\n");
    flog(TV_LOG, "tvcard: %s\n", b   ? "threads started (/data/ps5-fg/switches/tvcard; frames on port 9130)"
                                 : a ? "the frame thread could not be started (the card works)"
                                     : "the thread could not be started");
}
