/* memfill.c - a test tool (2026-12-04, the GAME TAA L3+R3 garbage at Render 720): fill ranges of the running game's
 * memory with one byte value, e.g. the effect's colour image's data, to see whether its garbage is leftover memory.
 * /data/ps5-memfill.txt, one range per line (hex): <addr> <len> <byte>
 * The game is stopped (SIGSTOP) for the writes. GPU-only memory gets CPU read + write added for the fill, then its old
 * protection back. Each range is read back after the fill. Output on stdout (send_elf.py keeps it). */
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
#define LIST_FILE "/data/ps5-memfill.txt"
#define MAX_LINES 8
#define MAX_LEN (16ull << 20)
#define CHUNK 0x10000u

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

static uint8_t g_fill[CHUNK], g_back[CHUNK];

int main(void) {
    FILE *f = fopen(LIST_FILE, "r");
    if (!f) {
        printf("memfill: no %s\nmemfill: done\n", LIST_FILE);
        return 1;
    }
    uint64_t A[MAX_LINES], L[MAX_LINES];
    unsigned V[MAX_LINES];
    int nl = 0;
    char buf[256];
    while (nl < MAX_LINES && fgets(buf, sizeof(buf), f)) {
        unsigned long long a, l;
        unsigned v;
        if (sscanf(buf, "%llx %llx %x", &a, &l, &v) == 3 && l && l <= MAX_LEN && !(a & 0xff) && !(l & 0xff)) {
            A[nl] = a;
            L[nl] = l;
            V[nl] = v & 0xff;
            nl++;
        }
    }
    fclose(f);
    const pid_t pid = find_game();
    if (pid <= 0) {
        printf("memfill: the game is not running\nmemfill: done\n");
        return 1;
    }
    printf("memfill: %d range(s), game pid %d\n", nl, (int)pid);
    const int stopped = kill(pid, SIGSTOP) == 0;
    if (stopped)
        for (int i = 0; i < 40; i++) {
            struct timespec ts = {0, 2000000};
            nanosleep(&ts, NULL);
        }
    for (int i = 0; i < nl; i++) {
        memset(g_fill, (int)V[i], CHUNK);
        const int prot = kernel_get_vmem_protection(pid, (intptr_t)A[i], L[i]);
        int changed = 0;
        if (prot >= 0 && (prot & (PROT_READ | PROT_WRITE)) != (PROT_READ | PROT_WRITE)) {
            /* kernel_mprotect goes through the map's own protect call (the page tables too); the vm-entry setter is
             * the fallback */
            if (kernel_mprotect(pid, (intptr_t)A[i], L[i], prot | PROT_READ | PROT_WRITE) == 0)
                changed = 2;
            else if (kernel_set_vmem_protection(pid, (intptr_t)A[i], L[i], prot | PROT_READ | PROT_WRITE) == 0)
                changed = 1;
        }
        uint64_t bad = 0, diff = 0;
        for (uint64_t o = 0; o < L[i]; o += CHUNK) {
            const uint32_t k = L[i] - o < CHUNK ? (uint32_t)(L[i] - o) : CHUNK;
            if (mdbg_copyin(pid, g_fill, (intptr_t)(A[i] + o), k) != 0 &&
                kernel_proc_copyin(pid, g_fill, (intptr_t)(A[i] + o), k) != 0) {
                bad += k;
                continue;
            }
            if (mdbg_copyout(pid, (intptr_t)(A[i] + o), g_back, k) != 0 || memcmp(g_back, g_fill, k) != 0)
                diff += k;
        }
        if (changed == 2)
            kernel_mprotect(pid, (intptr_t)A[i], L[i], prot);
        else if (changed == 1)
            kernel_set_vmem_protection(pid, (intptr_t)A[i], L[i], prot);
        printf("  %#llx +%#llx = %02x: prot %#x%s, %#llx bytes not written, %#llx bytes differ on read-back\n",
               (unsigned long long)A[i], (unsigned long long)L[i], V[i], prot < 0 ? 0 : prot,
               changed == 2 ? " (mprotect: read + write added for the fill)"
                            : changed == 1 ? " (vm entry: read + write added for the fill)" : "",
               (unsigned long long)bad,
               (unsigned long long)diff);
    }
    if (stopped)
        kill(pid, SIGCONT);
    printf("memfill: done (game %s)\n", stopped ? "stopped for the writes" : "NOT stopped");
    return 0;
}
