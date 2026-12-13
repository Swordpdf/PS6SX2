/* pokecopy.c - a test tool (2026-12-04, the GAME TAA L3+R3 garbage): copy small blocks inside the running game's
 * memory, e.g. the effect's new descriptor-heap entries over its stale ones, to see whether that fixes the picture.
 * /data/ps5-poke-copy.txt, one copy per line (hex): <dst> <src> <bytes> <dst word 0 expected> <src word 0 expected>
 * A line whose words do not match what is there now is skipped (nothing written). The game is stopped for the writes
 * (SIGSTOP, as pokepssr.c), each is read back, then the game continues; 2 s later every dst is read again (does the
 * game write it back?). Output on stdout (send_elf.py keeps it). */
#include <signal.h>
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

#define TITLE_ID "PPSA38500"
#define LIST_FILE "/data/ps5-poke-copy.txt"
#define MAX_LINES 16
#define MAX_BYTES 256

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

static int rd(pid_t pid, uintptr_t a, void *dst, size_t n) {
    return mdbg_copyout(pid, (intptr_t)a, dst, n);
}
static int wr(pid_t pid, uintptr_t a, const void *src, size_t n) {
    uint8_t back[MAX_BYTES];
    if (kernel_proc_copyin(pid, src, (intptr_t)a, n) == 0 && rd(pid, a, back, n) == 0 && memcmp(back, src, n) == 0)
        return 0;
    if (mdbg_copyin(pid, src, (intptr_t)a, n) == 0 && rd(pid, a, back, n) == 0 && memcmp(back, src, n) == 0)
        return 0;
    return -1;
}

static void hex(const char *what, const uint8_t *b, size_t n) {
    printf("    %s:", what);
    for (size_t i = 0; i + 4 <= n; i += 4) {
        uint32_t w;
        memcpy(&w, b + i, 4);
        printf(" %08x", w);
    }
    printf("\n");
}

struct line {
    uint64_t dst, src;
    uint32_t n, dw0, sw0;
};

int main(void) {
    FILE *f = fopen(LIST_FILE, "r");
    if (!f) {
        printf("pokecopy: no %s\npokecopy: done\n", LIST_FILE);
        return 1;
    }
    struct line L[MAX_LINES];
    int nl = 0;
    char buf[256];
    while (nl < MAX_LINES && fgets(buf, sizeof(buf), f)) {
        unsigned long long d, s;
        unsigned n, dw, sw;
        if (sscanf(buf, "%llx %llx %x %x %x", &d, &s, &n, &dw, &sw) == 5 && n >= 4 && n <= MAX_BYTES && !(n & 3))
            L[nl++] = (struct line){d, s, n, dw, sw};
    }
    fclose(f);
    const pid_t pid = find_game();
    if (pid <= 0) {
        printf("pokecopy: the game is not running\npokecopy: done\n");
        return 1;
    }
    printf("pokecopy: %d copy line(s), game pid %d\n", nl, (int)pid);
    uint8_t sb[MAX_LINES][MAX_BYTES], db[MAX_BYTES];
    int ok[MAX_LINES] = {0};
    for (int i = 0; i < nl; i++) {
        uint32_t d0 = 0, s0 = 0;
        if (rd(pid, L[i].src, sb[i], L[i].n) != 0 || rd(pid, L[i].dst, db, L[i].n) != 0) {
            printf("  line %d: %#llx <- %#llx: not readable - skipped\n", i, (unsigned long long)L[i].dst,
                   (unsigned long long)L[i].src);
            continue;
        }
        memcpy(&d0, db, 4);
        memcpy(&s0, sb[i], 4);
        printf("  line %d: %#llx <- %#llx (%u bytes)\n", i, (unsigned long long)L[i].dst, (unsigned long long)L[i].src,
               L[i].n);
        hex("dst before", db, L[i].n);
        hex("src       ", sb[i], L[i].n);
        if (d0 != L[i].dw0 || s0 != L[i].sw0) {
            printf("    word 0 not as expected (dst %08x want %08x, src %08x want %08x) - skipped\n", d0, L[i].dw0, s0,
                   L[i].sw0);
            continue;
        }
        ok[i] = 1;
    }
    const int stopped = kill(pid, SIGSTOP) == 0;
    if (stopped)
        for (int i = 0; i < 50; i++) {
            struct timespec ts = {0, 2000000};
            nanosleep(&ts, NULL);
        }
    int written = 0;
    for (int i = 0; i < nl; i++)
        if (ok[i]) {
            ok[i] = wr(pid, L[i].dst, sb[i], L[i].n) == 0 ? 2 : 1;
            written += ok[i] == 2;
        }
    if (stopped)
        kill(pid, SIGCONT);
    printf("pokecopy: %d of %d written (game %s)\n", written, nl, stopped ? "stopped for the writes" : "NOT stopped");
    struct timespec two = {2, 0};
    nanosleep(&two, NULL);
    for (int i = 0; i < nl; i++)
        if (ok[i] == 2 && rd(pid, L[i].dst, db, L[i].n) == 0)
            printf("  line %d after 2 s: %s\n", i, memcmp(db, sb[i], L[i].n) == 0 ? "still the copy" : "CHANGED again"),
                hex("dst now", db, L[i].n);
    printf("pokecopy: done\n");
    return written == nl ? 0 : 1;
}
