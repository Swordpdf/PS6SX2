/* psbudget.c - ps6sx2 step 4b (2026-12-11): what can a payload process get BESIDE a running the game, for a PS2 core
 * (PS5SX2) in its own process? Run while the owner plays; prints everything to the ELF loader's socket.
 *  1. memory facts: direct memory size / largest free block, flexible memory configured / available;
 *  2. flexible memory: mmap anonymous RW in 16 MiB steps, every page touched, up to min(384 MiB, available - 64 MiB);
 *  3. direct memory: one block of min(256 MiB, largest free - 160 MiB), only when that leaves >= 160 MiB free;
 *  4. executable memory (the recompilers need ~105 MiB): mmap RWX; RW + sceKernelMprotect RX; RW + kernel_mprotect RWX
 *     on our own process; the JIT shared-memory pair. Code is only called where the protection query says executable
 *     (a wrong call could only end this process, never the game);
 *  5. fastmem: a 4 GiB sceKernelReserveVirtualRange at 0x300000000 and two MAP_FIXED aliases of one direct block;
 *  6. CPU: 0, 1, 2, 3, 4 busy threads, 15 s each, their work rate and the cores they ran on (the owner watches the game's
 *     fps meanwhile; the PC samples the frame-gen counters).
 * Everything is freed before it ends. Nothing is written to the game or to /data. */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/user.h>
#include <unistd.h>

#include <ps5/kernel.h>

int32_t sceKernelAllocateDirectMemory(int64_t, int64_t, size_t, size_t, int, int64_t *);
int32_t sceKernelReleaseDirectMemory(int64_t, size_t);
int32_t sceKernelMapDirectMemory(void **, size_t, int, int, int64_t, size_t);
int64_t sceKernelGetDirectMemorySize(void);
int32_t sceKernelAvailableDirectMemorySize(int64_t, int64_t, size_t, int64_t *, size_t *);
int32_t sceKernelMprotect(const void *, size_t, int);
int32_t sceKernelReserveVirtualRange(void **, size_t, int, size_t);
int32_t sceKernelMunmap(void *, size_t);
int32_t sceKernelQueryMemoryProtection(void *, void **, void **, uint32_t *);
int32_t sceKernelAvailableFlexibleMemorySize(size_t *);
int32_t sceKernelConfiguredFlexibleMemorySize(size_t *);
int32_t sceKernelJitCreateSharedMemory(const char *, size_t, int, int *);
int32_t sceKernelJitCreateAliasOfSharedMemory(int, int, int *);
int32_t sceKernelJitMapSharedMemory(int, int, void **);
int32_t sceKernelGetCurrentCpu(void);
uint64_t sceKernelReadTsc(void);
uint64_t sceKernelGetTscFrequency(void);

#define MiB ((size_t)1 << 20)
#define P printf
#define CODE_BYTES ((unsigned long long)104 << 20)

typedef struct app_info {
    uint32_t app_id;
    uint64_t unknown1;
    uint32_t app_type;
    char title_id[10];
    char unknown2[0x3c];
} app_info_t;
int sceKernelGetAppInfo(pid_t pid, app_info_t *info);

static pid_t find_game(void) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
    size_t len = 0;
    if (sysctl(mib, 4, NULL, &len, NULL, 0) != 0 || len == 0)
        return -1;
    len += len / 4;
    uint8_t *buf = malloc(len);
    if (!buf || sysctl(mib, 4, buf, &len, NULL, 0) != 0) {
        free(buf);
        return -1;
    }
    pid_t found = 0;
    for (uint8_t *p = buf; p + sizeof(int) <= buf + len;) {
        const struct kinfo_proc *ki = (const struct kinfo_proc *)p;
        if (ki->ki_structsize <= 0)
            break;
        app_info_t ai;
        memset(&ai, 0, sizeof(ai));
        if (sceKernelGetAppInfo(ki->ki_pid, &ai) == 0 && strstr(ki->ki_comm, "eboot") != NULL)
            for (size_t o = 0; o + 9 <= sizeof(ai); o++)
                if (memcmp((const char *)&ai + o, "PPSA38500", 9) == 0)
                    found = ki->ki_pid;
        p += ki->ki_structsize;
    }
    free(buf);
    return found;
}

static uint32_t prot_of(void *a) {
    void *s = NULL, *e = NULL;
    uint32_t pr = 0;
    return sceKernelQueryMemoryProtection(a, &s, &e, &pr) == 0 ? pr : 0xffffffffu;
}

/* mov eax, 42; ret - called only where the mapping says executable */
static const uint8_t STUB[] = {0xb8, 0x2a, 0x00, 0x00, 0x00, 0xc3};
static const char *try_call(void *code) {
    const uint32_t pr = prot_of(code);
    if (pr == 0xffffffffu || !(pr & 4u))
        return "not executable (not called)";
    int (*fn)(void) = (int (*)(void))code;
    return fn() == 42 ? "RAN (returned 42)" : "ran, WRONG result";
}

/* ---- 6. CPU ---- */
static volatile int g_stop = 0;
struct worker {
    pthread_t th;
    uint8_t *buf;
    volatile uint64_t loops;
    volatile uint64_t cpus; /* bit per core seen */
};
static void *busy(void *arg) {
    struct worker *w = arg;
    uint64_t x = 0x9e3779b97f4a7c15ull ^ (uintptr_t)w;
    uint32_t n = 0;
    while (!g_stop) {
        for (size_t i = 0; i < (4u << 20); i += 64) { /* a pass over 4 MiB: memory + ALU, like an emulator thread */
            x ^= x << 13, x ^= x >> 7, x ^= x << 17;
            w->buf[i] = (uint8_t)(w->buf[i] + (uint8_t)x);
        }
        w->loops++;
        if ((++n & 3) == 0) {
            const int c = sceKernelGetCurrentCpu();
            if (c >= 0 && c < 64)
                w->cpus |= 1ull << c;
        }
    }
    return NULL;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    const pid_t game = find_game();
    P("psbudget: pid %d, game %s (pid %d)\n", (int)getpid(), game > 0 ? "running" : "NOT running", (int)game);

    /* 1. facts */
    const int64_t dsize = sceKernelGetDirectMemorySize();
    int64_t dstart = 0;
    size_t davail = 0, fconf = 0, favail = 0;
    const int rd = sceKernelAvailableDirectMemorySize(0, dsize, 0x10000, &dstart, &davail);
    const int rc = sceKernelConfiguredFlexibleMemorySize(&fconf);
    const int rf = sceKernelAvailableFlexibleMemorySize(&favail);
    P("1. direct memory %lld MiB, largest free block %zu MiB at %#llx (rc %#x); flexible configured %zu MiB (rc %#x), "
      "available %zu MiB (rc %#x)\n", (long long)(dsize / (int64_t)MiB), davail / MiB, (long long)dstart, rd,
      fconf / MiB, rc, favail / MiB, rf);

    /* 2. flexible */
    enum { NFLEX = 24 };
    void *flex[NFLEX];
    int nflex = 0;
    size_t cap = 384 * MiB;
    if (rf == 0 && favail < cap + 64 * MiB)
        cap = favail > 64 * MiB ? favail - 64 * MiB : 0;
    while (nflex < NFLEX && (size_t)(nflex + 1) * 16 * MiB <= cap) {
        void *p = mmap(NULL, 16 * MiB, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        if (p == MAP_FAILED)
            break;
        memset(p, 0x5a, 16 * MiB);
        flex[nflex++] = p;
    }
    P("2. flexible RW mmap: got %d MiB of the %zu MiB cap (16 MiB steps, all touched)\n", nflex * 16, cap / MiB);

    /* 3. direct */
    int64_t dphys = -1;
    void *dmap = NULL;
    size_t dlen = 0;
    if (rd == 0 && davail >= (64 + 160) * MiB) {
        dlen = davail - 160 * MiB;
        if (dlen > 256 * MiB)
            dlen = 256 * MiB;
        dlen &= ~(size_t)(MiB - 1);
        const int ra = sceKernelAllocateDirectMemory(0, dsize, dlen, 0x10000, 12, &dphys);
        const int rm = ra == 0 ? sceKernelMapDirectMemory(&dmap, dlen, 0x3, 0, dphys, 0x10000) : -1;
        if (rm == 0)
            memset(dmap, 0xa5, dlen);
        P("3. direct type 12: %zu MiB -> allocate rc %#x, map rc %#x at %p%s\n", dlen / MiB, ra, rm, dmap,
          rm == 0 ? ", all touched" : "");
        if (rm != 0) {
            if (ra == 0)
                sceKernelReleaseDirectMemory(dphys, dlen);
            dphys = -1, dmap = NULL;
        }
    } else
        P("3. direct: skipped (largest free %zu MiB: taking any would leave the game under 160 MiB)\n", davail / MiB);

    /* 4. executable memory */
    {
        void *a = mmap(NULL, MiB, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE, -1, 0);
        if (a == MAP_FAILED)
            P("4a. mmap RWX: refused\n");
        else {
            memcpy(a, STUB, sizeof(STUB));
            P("4a. mmap RWX: mapped, protection %#x, call: %s\n", prot_of(a), try_call(a));
            munmap(a, MiB);
        }
        void *b = mmap(NULL, MiB, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        if (b != MAP_FAILED) {
            memcpy(b, STUB, sizeof(STUB));
            const int r = sceKernelMprotect(b, MiB, PROT_READ | PROT_EXEC);
            P("4b. RW then sceKernelMprotect RX: rc %#x, protection %#x, call: %s\n", r, prot_of(b), try_call(b));
            munmap(b, MiB);
        }
        void *c = mmap(NULL, CODE_BYTES, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        if (c == MAP_FAILED)
            P("4c. %llu MiB RW for code: no memory\n", CODE_BYTES / MiB);
        else {
            const int r = kernel_mprotect(getpid(), (intptr_t)c, CODE_BYTES, PROT_READ | PROT_WRITE | PROT_EXEC);
            const uint32_t pr = prot_of(c);
            const char *res = "not tried";
            if (pr != 0xffffffffu && (pr & 2u)) {
                uint8_t *last = (uint8_t *)c + CODE_BYTES - 4096;
                memcpy(last, STUB, sizeof(STUB)); /* write while executable: what a recompiler does */
                res = try_call(last);
            }
            P("4c. %llu MiB RW then kernel_mprotect RWX (own process): rc %d, protection %#x, write + call at the end: %s\n",
              CODE_BYTES / MiB, r, pr, res);
            munmap(c, CODE_BYTES);
        }
        int fd = -1, afd = -1;
        void *x = NULL, *w = NULL;
        const int r1 = sceKernelJitCreateSharedMemory(NULL, 16 * MiB, PROT_READ | PROT_WRITE | PROT_EXEC, &fd);
        const int r2 = r1 == 0 ? sceKernelJitCreateAliasOfSharedMemory(fd, PROT_READ | PROT_WRITE, &afd) : -1;
        const int r3 = r1 == 0 ? sceKernelJitMapSharedMemory(fd, PROT_READ | PROT_EXEC, &x) : -1;
        const int r4 = r2 == 0 ? sceKernelJitMapSharedMemory(afd, PROT_READ | PROT_WRITE, &w) : -1;
        const char *res = "not tried";
        if (r3 == 0 && r4 == 0 && x && w) {
            memcpy(w, STUB, sizeof(STUB));
            res = try_call(x);
        }
        P("4d. JIT shared memory 16 MiB: create %#x, alias %#x, map RX %#x (%p), map RW %#x (%p): %s\n", r1, r2, r3, x,
          r4, w, res);
        if (x)
            munmap(x, 16 * MiB);
        if (w)
            munmap(w, 16 * MiB);
        if (afd >= 0)
            close(afd);
        if (fd >= 0)
            close(fd);
    }

    /* 5. fastmem: a 4 GiB reserve and two fixed aliases of one direct block */
    {
        void *r = (void *)0x300000000ull;
        const int rr = sceKernelReserveVirtualRange(&r, 4096 * MiB, 0, 0x10000);
        P("5. reserve 4 GiB at 0x300000000: rc %#x at %p\n", rr, r);
        int64_t ph = -1;
        if (rr == 0 && sceKernelAllocateDirectMemory(0, dsize, 0x10000, 0x10000, 12, &ph) == 0) {
            void *a1 = (uint8_t *)r + 0x10000000ull, *a2 = (uint8_t *)r + 0x20000000ull;
            const int m1 = sceKernelMapDirectMemory(&a1, 0x10000, 0x3, 0x10 /* MAP_FIXED */, ph, 0x10000);
            const int m2 = sceKernelMapDirectMemory(&a2, 0x10000, 0x3, 0x10, ph, 0x10000);
            const char *alias = "not tried";
            if (m1 == 0 && m2 == 0) {
                *(volatile uint32_t *)a1 = 0x12345678u;
                alias = *(volatile uint32_t *)a2 == 0x12345678u ? "the same memory at both (aliases work)" : "DIFFERENT";
            }
            P("5. two MAP_FIXED aliases of one 64 KiB direct block: map %#x at %p, %#x at %p: %s\n", m1, a1, m2, a2, alias);
            sceKernelReleaseDirectMemory(ph, 0x10000);
        } else if (rr == 0)
            P("5. alias test skipped (no 64 KiB of direct memory)\n");
        if (rr == 0)
            sceKernelMunmap(r, 4096 * MiB);
    }

    /* 6. CPU */
    {
        static struct worker w[4];
        const uint64_t hz = sceKernelGetTscFrequency();
        P("6. CPU: 15 s phases with 0..4 busy threads (memory + ALU over 4 MiB each); watch the game's fps\n");
        for (int i = 0; i < 4; i++) {
            w[i].buf = nflex > i ? (uint8_t *)flex[i] : malloc(4u << 20);
            if (!w[i].buf) {
                P("6. no buffer for thread %d\n", i);
                goto cpu_done;
            }
        }
        for (int n = 0; n <= 4; n++) {
            g_stop = 0;
            for (int i = 0; i < n; i++) {
                w[i].loops = 0, w[i].cpus = 0;
                pthread_create(&w[i].th, NULL, busy, &w[i]);
            }
            const uint64_t t0 = sceKernelReadTsc();
            P("   phase %d threads: start (tsc %llu)\n", n, (unsigned long long)t0);
            sleep(15);
            g_stop = 1;
            for (int i = 0; i < n; i++)
                pthread_join(w[i].th, NULL);
            const double s = (double)(sceKernelReadTsc() - t0) / (double)hz;
            P("   phase %d threads: %.1f s", n, s);
            for (int i = 0; i < n; i++)
                P(" | t%d %.1f passes/s cores %#llx", i, (double)w[i].loops / s, (unsigned long long)w[i].cpus);
            P("\n");
        }
    cpu_done:;
    }

    for (int i = 0; i < nflex; i++)
        munmap(flex[i], 16 * MiB);
    if (dmap) {
        munmap(dmap, dlen);
        sceKernelReleaseDirectMemory(dphys, dlen);
    }
    P("psbudget: all freed\npsbudget: done\n");
    return 0;
}
