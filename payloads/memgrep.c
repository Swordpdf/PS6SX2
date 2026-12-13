/* memgrep.c - a test tool (ps6sx2, 2026-12-12): find strings in the RUNNING game's CPU memory (the console's text
 * labels: their texts sit next to the text table that holds their hashes). Read-only towards the game: it only reads
 * (mdbg_copyout), region by region from the game's VM map (KERN_PROC_VMMAP); a region the CPU may not read is skipped.
 * /data/ps5-memgrep.txt: one pattern a line (bytes as typed; "u:" first = also searched as UTF-16LE). Hits (at most
 * 24 per pattern) go to stdout and /data/ps5-memgrep-out.txt: address, the region, 96 bytes before and 64 after.
 * Stops after 150 s or 64 GiB read. */
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/user.h>
#include <time.h>
#include <unistd.h>
#include <ps5/kernel.h>
#include <ps5/mdbg.h>

typedef struct app_info {
    uint32_t app_id;
    uint64_t unknown1;
    uint32_t app_type;
    char title_id[10];
    char unknown2[0x3c];
} app_info_t;
int sceKernelGetAppInfo(pid_t pid, app_info_t *info);

#define CHUNK (1u << 20)
#define OVER 256u
#define MAXPAT 16
#define MAXHIT 24

static uint8_t g_buf[CHUNK + OVER];
static FILE *g_out;

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    if (g_out) {
        va_start(ap, fmt);
        vfprintf(g_out, fmt, ap);
        va_end(ap);
        fflush(g_out);
    }
}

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

static double now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

struct pat {
    uint8_t b[128];
    int n;
    int hits;
    char name[64];
};
static struct pat g_pat[MAXPAT * 2];
static int g_np;

static void dump(pid_t pid, uint64_t at, uint64_t lo, uint64_t hi) {
    uint8_t ctx[160];
    const uint64_t a = at - 96 >= lo && at >= 96 ? at - 96 : lo;
    uint64_t n = 160;
    if (a + n > hi)
        n = hi - a;
    if (mdbg_copyout(pid, (intptr_t)a, ctx, n) != 0)
        return;
    for (uint64_t r = 0; r < n; r += 32) {
        say("    %011llx ", (unsigned long long)(a + r));
        for (uint64_t i = r; i < r + 32 && i < n; i++)
            say("%02x", ctx[i]);
        say("  ");
        for (uint64_t i = r; i < r + 32 && i < n; i++)
            say("%c", ctx[i] >= 32 && ctx[i] < 127 ? ctx[i] : '.');
        say("\n");
    }
}

int main(void) {
    g_out = fopen("/data/ps5-memgrep-out.txt", "w");
    FILE *f = fopen("/data/ps5-memgrep.txt", "r");
    if (!f) {
        say("memgrep: no /data/ps5-memgrep.txt\n");
        return 1;
    }
    char line[200];
    while (fgets(line, sizeof(line), f) && g_np < MAXPAT * 2 - 1) {
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r'))
            line[--n] = 0;
        if (!n)
            continue;
        int u = 0;
        const char *s = line;
        if (!strncmp(s, "u:", 2))
            u = 1, s += 2, n -= 2;
        if (n > 60)
            n = 60;
        struct pat *p = &g_pat[g_np++];
        memcpy(p->b, s, n), p->n = (int)n;
        snprintf(p->name, sizeof(p->name), "'%.*s'", (int)n, s);
        if (u) {
            struct pat *q = &g_pat[g_np++];
            for (size_t i = 0; i < n; i++)
                q->b[2 * i] = (uint8_t)s[i], q->b[2 * i + 1] = 0;
            q->n = (int)(2 * n);
            snprintf(q->name, sizeof(q->name), "'%.*s' utf16", (int)n, s);
        }
    }
    fclose(f);
    const pid_t pid = find_game();
    if (pid <= 0) {
        say("memgrep: the game is not running\n");
        return 1;
    }
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, pid};
    size_t len = 0;
    if (sysctl(mib, 4, NULL, &len, NULL, 0) != 0 || len == 0) {
        say("memgrep: KERN_PROC_VMMAP refused\n");
        return 1;
    }
    len += len / 2;
    uint8_t *map = malloc(len);
    if (!map || sysctl(mib, 4, map, &len, NULL, 0) != 0) {
        say("memgrep: KERN_PROC_VMMAP (2) refused\n");
        return 1;
    }
    const double t0 = now_s();
    uint64_t total = 0, skipped = 0;
    int nreg = 0, nread = 0;
    say("memgrep: game pid %d, %d patterns\n", (int)pid, g_np);
    for (uint8_t *p = map; p + sizeof(int) <= map + len;) {
        const struct kinfo_vmentry *e = (const struct kinfo_vmentry *)p;
        if (e->kve_structsize <= 0)
            break;
        p += e->kve_structsize;
        nreg++;
        const uint64_t lo = e->kve_start, hi = e->kve_end;
        if (!(e->kve_protection & 1) || hi <= lo) {
            skipped += hi - lo;
            continue;
        }
        if (now_s() - t0 > 150 || total > (64ull << 30)) {
            say("memgrep: time / size limit reached\n");
            break;
        }
        nread++;
        int fails = 0;
        for (uint64_t a = lo; a < hi; a += CHUNK) {
            const uint64_t k = hi - a < CHUNK + OVER ? hi - a : CHUNK + OVER;
            if (mdbg_copyout(pid, (intptr_t)a, g_buf, k) != 0) {
                if (++fails > 4) {
                    skipped += hi - a;
                    break;
                }
                continue;
            }
            total += k < CHUNK ? k : CHUNK;
            for (int i = 0; i < g_np; i++) {
                struct pat *q = &g_pat[i];
                if (q->hits >= MAXHIT)
                    continue;
                const uint64_t lim = (k < CHUNK ? k : CHUNK);
                for (uint64_t o = 0; o < lim && o + q->n <= k; o++) {
                    if (g_buf[o] != q->b[0] || memcmp(g_buf + o, q->b, q->n))
                        continue;
                    q->hits++;
                    say("HIT %s at %011llx (region %011llx-%011llx prot %x)\n", q->name, (unsigned long long)(a + o),
                        (unsigned long long)lo, (unsigned long long)hi, e->kve_protection);
                    dump(pid, a + o, lo, hi);
                    if (q->hits >= MAXHIT)
                        break;
                }
            }
        }
    }
    say("memgrep: %d regions, %d read, %llu MiB searched, %llu MiB skipped, %.1f s\n", nreg, nread,
        (unsigned long long)(total >> 20), (unsigned long long)(skipped >> 20), now_s() - t0);
    for (int i = 0; i < g_np; i++)
        say("  %s: %d hits\n", g_pat[i].name, g_pat[i].hits);
    if (g_out)
        fclose(g_out);
    return 0;
}
