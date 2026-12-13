/* memsnap.c - a test tool (2026-12-04, the GAME TAA L3+R3 garbage at Render 720): copy given ranges of the RUNNING
 * game's memory to /data, for offline checks (which heap descriptors overlap an image, what an image holds).
 * Read-only towards the game's data: it only reads (mdbg_copyout). A line marked "force" is GPU-only memory: its
 * mapping gets CPU read added for the copy, then its old protection back.
 * /data/ps5-memsnap.txt, one item per line (numbers hex, '#' starts a comment):
 *   stop                    stop the game (SIGSTOP) while copying, so the ranges are from one moment
 *   shots <n> <ms>          n snapshots, ms apart (default 1)
 *   <name> <addr> <len> [force]
 * <addr>: a hex address, "E+off" (eboot base + off), then any of "@" (read the qword there), "+off", "-off":
 *   E+e7c5590@ = the qword at eboot+0xe7c5590; E+e7c5598@+8@ = *(*(eboot+0xe7c5598) + 8).
 * Writes /data/ps5-memsnap-<shot>.bin (per range: "MSN1", name[24], addr u64, len u64, unreadable bytes u64, then
 * len bytes, unreadable 16 KiB pages as zeros) and prints what it did (send_elf.py keeps stdout). */
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/user.h>
#include <time.h>
#include <unistd.h>

#include <ps5/kernel.h>
#include <ps5/mdbg.h>

#define TITLE_ID "PPSA38500"
#define LIST_FILE "/data/ps5-memsnap.txt"
#define MAX_ITEMS 32
#define MAX_TOTAL (96ull << 20)
#define CHUNK 0x100000u
#define PAGE 0x4000u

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
                if (memcmp((const char *)&ai + o, TITLE_ID, 9) == 0)
                    found = ki->ki_pid;
        p += ki->ki_structsize;
    }
    free(buf);
    return found;
}

struct item {
    char name[24];
    char expr[96];
    uint64_t len;
    int force;
    uint64_t addr; /* resolved per shot */
};

static uint8_t g_buf[CHUNK];

/* the address an expression names now; 0 if a step cannot be read */
static uint64_t resolve(pid_t pid, uint64_t ebase, const char *e) {
    uint64_t v = 0;
    const char *p = e;
    if (p[0] == 'E' && p[1] == '+') {
        v = ebase;
        p += 2;
        v += strtoull(p, (char **)&p, 16);
    } else
        v = strtoull(p, (char **)&p, 16);
    while (*p) {
        if (*p == '@') {
            uint64_t q = 0;
            if (mdbg_copyout(pid, (intptr_t)v, &q, 8) != 0)
                return 0;
            v = q;
            p++;
        } else if (*p == '+' || *p == '-') {
            const int neg = *p == '-';
            p++;
            const uint64_t d = strtoull(p, (char **)&p, 16);
            v = neg ? v - d : v + d;
        } else
            return 0;
    }
    return v;
}

/* copy [a, a + n) into fd; returns the unreadable bytes (written as zeros), or ~0 on a write failure */
static uint64_t copy_range(pid_t pid, uint64_t a, uint64_t n, int fd) {
    uint64_t bad = 0;
    for (uint64_t off = 0; off < n; off += CHUNK) {
        const uint32_t k = n - off < CHUNK ? (uint32_t)(n - off) : CHUNK;
        if (mdbg_copyout(pid, (intptr_t)(a + off), g_buf, k) != 0)
            for (uint32_t p = 0; p < k; p += PAGE) {
                const uint32_t m = k - p < PAGE ? k - p : PAGE;
                if (mdbg_copyout(pid, (intptr_t)(a + off + p), g_buf + p, m) != 0) {
                    memset(g_buf + p, 0, m);
                    bad += m;
                }
            }
        if (write(fd, g_buf, k) != (ssize_t)k)
            return ~0ull;
    }
    return bad;
}

static double now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

int main(void) {
    FILE *f = fopen(LIST_FILE, "r");
    if (!f) {
        printf("memsnap: no %s\nmemsnap: done\n", LIST_FILE);
        return 1;
    }
    static struct item it[MAX_ITEMS];
    int ni = 0, stop = 0, shots = 1, gap_ms = 0;
    uint64_t total = 0;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char *h = strchr(line, '#');
        if (h)
            *h = 0;
        char a[96] = {0}, b[96] = {0}, c[32] = {0}, d[16] = {0};
        const int n = sscanf(line, "%95s %95s %31s %15s", a, b, c, d);
        if (n <= 0)
            continue;
        if (!strcmp(a, "stop")) {
            stop = 1;
            continue;
        }
        if (!strcmp(a, "shots") && n >= 3) {
            shots = (int)strtol(b, NULL, 16);
            gap_ms = (int)strtol(c, NULL, 16);
            if (shots < 1 || shots > 8)
                shots = 1;
            continue;
        }
        if (n < 3 || ni >= MAX_ITEMS)
            continue;
        struct item *x = &it[ni];
        memset(x, 0, sizeof(*x));
        snprintf(x->name, sizeof(x->name), "%s", a);
        snprintf(x->expr, sizeof(x->expr), "%s", b);
        x->len = strtoull(c, NULL, 16);
        x->force = n >= 4 && !strcmp(d, "force");
        if (!x->len || total + x->len > MAX_TOTAL) {
            printf("memsnap: %s: length %#llx refused (total cap %#llx)\n", a, (unsigned long long)x->len,
                   (unsigned long long)MAX_TOTAL);
            continue;
        }
        total += x->len;
        ni++;
    }
    fclose(f);
    const pid_t pid = find_game();
    if (pid <= 0) {
        printf("memsnap: the game is not running\nmemsnap: done\n");
        return 1;
    }
    const uint64_t ebase = (uint64_t)kernel_dynlib_mapbase_addr(pid, 0);
    printf("memsnap: %d range(s), %#llx bytes per shot, %d shot(s) %d ms apart, game pid %d, eboot %#llx%s\n", ni,
           (unsigned long long)total, shots, gap_ms, (int)pid, (unsigned long long)ebase,
           stop ? ", game stopped while copying" : "");
    for (int s = 0; s < shots; s++) {
        if (s && gap_ms) {
            struct timespec ts = {gap_ms / 1000, (long)(gap_ms % 1000) * 1000000L};
            nanosleep(&ts, NULL);
        }
        char path[64];
        snprintf(path, sizeof(path), "/data/ps5-memsnap-%d.bin", s);
        const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if (fd < 0) {
            printf("memsnap: cannot write %s\nmemsnap: done\n", path);
            return 1;
        }
        const int stopped = stop && kill(pid, SIGSTOP) == 0;
        if (stopped) /* let the frame in flight finish */
            for (int i = 0; i < 40; i++) {
                struct timespec ts = {0, 2000000};
                nanosleep(&ts, NULL);
            }
        const double t0 = now_ms();
        for (int i = 0; i < ni; i++) {
            struct item *x = &it[i];
            x->addr = resolve(pid, ebase, x->expr);
            int prot = -1, forced = 0;
            if (x->addr)
                prot = kernel_get_vmem_protection(pid, (intptr_t)x->addr, x->len);
            if (x->addr && x->force) {
                if (prot >= 0 && !(prot & PROT_READ) &&
                    kernel_set_vmem_protection(pid, (intptr_t)x->addr, x->len, prot | PROT_READ) == 0)
                    forced = 1;
            }
            uint8_t hdr[56];
            memset(hdr, 0, sizeof(hdr));
            memcpy(hdr, "MSN1", 4);
            memcpy(hdr + 4, x->name, sizeof(x->name));
            memcpy(hdr + 28, &x->addr, 8);
            memcpy(hdr + 36, &x->len, 8);
            uint64_t bad = x->len;
            const off_t at = lseek(fd, 0, SEEK_CUR);
            if (write(fd, hdr, sizeof(hdr)) != (ssize_t)sizeof(hdr)) {
                printf("memsnap: write failed\n");
                break;
            }
            if (x->addr)
                bad = copy_range(pid, x->addr, x->len, fd);
            else {
                memset(g_buf, 0, CHUNK);
                for (uint64_t o = 0; o < x->len; o += CHUNK)
                    if (write(fd, g_buf, x->len - o < CHUNK ? x->len - o : CHUNK) < 0)
                        break;
            }
            if (forced)
                kernel_set_vmem_protection(pid, (intptr_t)x->addr, x->len, prot);
            if (bad == ~0ull) {
                printf("memsnap: write failed in %s\n", x->name);
                break;
            }
            const off_t end = lseek(fd, 0, SEEK_CUR);
            lseek(fd, at + 44, SEEK_SET);
            if (write(fd, &bad, 8) != 8)
                printf("memsnap: header write failed in %s\n", x->name);
            lseek(fd, end, SEEK_SET);
            uint64_t first = 0;
            if (x->addr && x->len >= 8)
                mdbg_copyout(pid, (intptr_t)x->addr, &first, 8);
            printf("  shot %d %-14s %-22s = %#llx  %#llx bytes, %#llx unreadable, prot %#x%s, first qword %#llx\n", s,
                   x->name, x->expr, (unsigned long long)x->addr, (unsigned long long)x->len,
                   (unsigned long long)bad, prot < 0 ? 0 : prot, forced ? " (read added for the copy)" : "",
                   (unsigned long long)first);
        }
        const double t1 = now_ms();
        if (stopped)
            kill(pid, SIGCONT);
        close(fd);
        printf("memsnap: shot %d -> %s in %.0f ms%s\n", s, path, t1 - t0, stopped ? " (game stopped)" : "");
    }
    printf("memsnap: done\n");
    return 0;
}
