/* pokewords.c - a test tool (2026-12-04, the GAME TAA L3+R3 garbage at Render 720): set single 32-bit words in the
 * running game's memory, e.g. a descriptor's channel selects to 0 so one input of the effect reads as black.
 * /data/ps5-poke-words.txt, one word per line (hex): <addr> <expected now> <new>
 * A line whose word is not the expected one is skipped. The game is stopped for the writes (SIGSTOP), each is read
 * back, then the game continues; 2 s later every word is read again. Output on stdout (send_elf.py keeps it). */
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
#define LIST_FILE "/data/ps5-poke-words.txt"
#define MAX_LINES 32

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

static int wr(pid_t pid, uintptr_t a, uint32_t v) {
    uint32_t back = 0;
    if (kernel_proc_copyin(pid, &v, (intptr_t)a, 4) == 0 && mdbg_copyout(pid, (intptr_t)a, &back, 4) == 0 && back == v)
        return 0;
    if (mdbg_copyin(pid, &v, (intptr_t)a, 4) == 0 && mdbg_copyout(pid, (intptr_t)a, &back, 4) == 0 && back == v)
        return 0;
    return -1;
}

int main(void) {
    FILE *f = fopen(LIST_FILE, "r");
    if (!f) {
        printf("pokewords: no %s\npokewords: done\n", LIST_FILE);
        return 1;
    }
    uint64_t A[MAX_LINES];
    uint32_t E[MAX_LINES], N[MAX_LINES];
    int nl = 0;
    char buf[256];
    while (nl < MAX_LINES && fgets(buf, sizeof(buf), f)) {
        unsigned long long a;
        unsigned e, n;
        if (sscanf(buf, "%llx %x %x", &a, &e, &n) == 3 && !(a & 3)) {
            A[nl] = a;
            E[nl] = e;
            N[nl] = n;
            nl++;
        }
    }
    fclose(f);
    const pid_t pid = find_game();
    if (pid <= 0) {
        printf("pokewords: the game is not running\npokewords: done\n");
        return 1;
    }
    printf("pokewords: %d word(s), game pid %d\n", nl, (int)pid);
    const int stopped = kill(pid, SIGSTOP) == 0;
    if (stopped)
        for (int i = 0; i < 25; i++) {
            struct timespec ts = {0, 2000000};
            nanosleep(&ts, NULL);
        }
    int ok[MAX_LINES] = {0}, written = 0;
    for (int i = 0; i < nl; i++) {
        uint32_t now = 0;
        if (mdbg_copyout(pid, (intptr_t)A[i], &now, 4) != 0) {
            printf("  %#llx: not readable - skipped\n", (unsigned long long)A[i]);
            continue;
        }
        if (now != E[i]) {
            printf("  %#llx: %08x, expected %08x - skipped\n", (unsigned long long)A[i], now, E[i]);
            continue;
        }
        ok[i] = wr(pid, A[i], N[i]) == 0;
        written += ok[i];
        printf("  %#llx: %08x -> %08x %s\n", (unsigned long long)A[i], now, N[i], ok[i] ? "written" : "WRITE FAILED");
    }
    if (stopped)
        kill(pid, SIGCONT);
    printf("pokewords: %d of %d written (game %s)\n", written, nl, stopped ? "stopped for the writes" : "NOT stopped");
    struct timespec two = {2, 0};
    nanosleep(&two, NULL);
    for (int i = 0; i < nl; i++) {
        uint32_t now = 0;
        if (ok[i] && mdbg_copyout(pid, (intptr_t)A[i], &now, 4) == 0)
            printf("  %#llx after 2 s: %08x%s\n", (unsigned long long)A[i], now, now == N[i] ? "" : " (CHANGED again)");
    }
    printf("pokewords: done\n");
    return written == nl ? 0 : 1;
}
