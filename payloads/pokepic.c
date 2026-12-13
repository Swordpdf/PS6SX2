/* pokepic.c - a test tool (ps6sx2, 2026-12-11): copy a picture file into the RUNNING game's memory, for showing our
 * own image on an in-game screen (the screen's heap T# is pointed at it with pokewords).
 * /data/ps5-pokepic.txt: one line, the target address (hex, 256-aligned). /data/ps5-pokepic.bin: the bytes (16 MiB
 * at most). The game is NOT stopped and no protection is changed: memfill's mprotect on GPU-only memory hung with the
 * game stopped (2026-12-11); the debug write (mdbg_copyin) goes past the mapping's protection, as mdbg_copyout does for
 * memsnap (for reads; writes to GPU-only memory are refused there, so kernel_proc_copyin is tried next). Each 64 KiB
 * is read back. Output on stdout. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/user.h>
#include <unistd.h>

#include <ps5/kernel.h>
#include <ps5/mdbg.h>

#define TITLE_ID "PPSA38500"
#define ADDR_FILE "/data/ps5-pokepic.txt"
#define DATA_FILE "/data/ps5-pokepic.bin"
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

static uint8_t g_back[CHUNK];

int main(void) {
    FILE *f = fopen(ADDR_FILE, "r");
    unsigned long long addr = 0;
    if (!f || fscanf(f, "%llx", &addr) != 1 || (addr & 0xff) || !addr) {
        printf("pokepic: no valid address in %s\npokepic: done\n", ADDR_FILE);
        if (f)
            fclose(f);
        return 1;
    }
    fclose(f);
    f = fopen(DATA_FILE, "rb");
    if (!f) {
        printf("pokepic: no %s\npokepic: done\n", DATA_FILE);
        return 1;
    }
    uint8_t *data = malloc(MAX_LEN);
    const size_t len = data ? fread(data, 1, MAX_LEN, f) : 0;
    fclose(f);
    if (!len) {
        printf("pokepic: %s empty or no memory\npokepic: done\n", DATA_FILE);
        free(data);
        return 1;
    }
    const pid_t pid = find_game();
    if (pid <= 0) {
        printf("pokepic: the game is not running\npokepic: done\n");
        free(data);
        return 1;
    }
    printf("pokepic: %#zx bytes -> %#llx, game pid %d (not stopped, protection unchanged)\n", len, addr, (int)pid);
    uint64_t bad = 0, diff = 0, via_kernel = 0;
    for (size_t o = 0; o < len; o += CHUNK) {
        const uint32_t k = len - o < CHUNK ? (uint32_t)(len - o) : CHUNK;
        if (mdbg_copyin(pid, data + o, (intptr_t)(addr + o), k) != 0) {
            if (kernel_proc_copyin(pid, data + o, (intptr_t)(addr + o), k) != 0) { /* the kernel's own copy */
                bad += k;
                continue;
            }
            via_kernel += k;
        }
        if (mdbg_copyout(pid, (intptr_t)(addr + o), g_back, k) != 0 || memcmp(g_back, data + o, k) != 0)
            diff += k;
    }
    printf("pokepic: %#llx bytes not written, %#llx bytes differ on read-back, %#llx written by kernel_proc_copyin\n"
           "pokepic: done\n",
           (unsigned long long)bad, (unsigned long long)diff, (unsigned long long)via_kernel);
    free(data);
    return 0;
}
