/* ptpic.c - a test tool (ps6sx2, 2026-12-11): read or write the RUNNING game's memory through its own page tables:
 * the game's CR3 (vmspace -> pmap), a 4-level walk with kernel reads, then the physical pages through the kernel's
 * direct map. For GPU-side memory that mdbg_copyin refuses and kernel_proc_copyin blocks on (pokepic.c), and that
 * memfill's mprotect hung on. The idea of writing through the game's page tables comes from FruitBasket's phoned
 * (hadobedo/FruitBasket, its code writes); this file is our own code.
 * /data/ps5-ptpic.txt: "<addr-hex> <len-hex>". With /data/ps5-ptpic.bin present: its bytes are written at addr (len
 * ignored), each piece read back. Without it: walk only - every level's entry for addr, then how many 4 KiB pages of
 * [addr, addr+len) have a CPU mapping, and their physical runs. The game is not stopped; nothing else is changed. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/user.h>
#include <unistd.h>

#include <ps5/kernel.h>

#define TITLE_ID "PPSA38500"
#define ADDR_FILE "/data/ps5-ptpic.txt"
#define DATA_FILE "/data/ps5-ptpic.bin"
#define MAX_LEN (16ull << 20)
#define PA_MASK 0x000ffffffffff000ull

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

static uint64_t g_dmap, g_cr3;

/* the game's page-table root: pmap + 32 holds {the root's direct-map address, its physical address} */
static int game_cr3(pid_t pid) {
    const intptr_t proc = kernel_get_proc(pid);
    if (!proc)
        return -1;
    const uint64_t vms = kernel_getlong(proc + KERNEL_OFFSET_PROC_P_VMSPACE);
    uint64_t d[2] = {0, 0};
    if (!vms || kernel_copyout((intptr_t)(vms + KERNEL_OFFSET_VMSPACE_VM_PMAP + 32), d, sizeof d) != 0 || !d[1] ||
        d[0] <= d[1])
        return -1;
    g_dmap = d[0] - d[1];
    g_cr3 = d[1];
    return 0;
}

/* va -> pa; *end = the end of that page (4 KiB, 2 MiB or 1 GiB); ents[4] = each level's entry (verbose) */
static uint64_t v2p(uint64_t va, uint64_t *end, uint64_t ents[4]) {
    uint64_t t = g_cr3 & PA_MASK;
    int lvl = 0;
    for (int sh = 39; sh >= 12; sh -= 9, lvl++) {
        const uint64_t e = kernel_getlong((intptr_t)(g_dmap + t + ((va >> sh) & 0x1ff) * 8));
        if (ents)
            ents[lvl] = e;
        if (!(e & 1))
            return UINT64_MAX;
        if (sh == 12 || (e & 0x80)) {
            const uint64_t size = 1ull << sh;
            const uint64_t pa = (e & PA_MASK & ~(size - 1)) | (va & (size - 1));
            if (end)
                *end = (pa | (size - 1)) + 1;
            return pa;
        }
        t = e & PA_MASK;
    }
    return UINT64_MAX;
}

int main(void) {
    FILE *f = fopen(ADDR_FILE, "r");
    unsigned long long addr = 0, len = 0x1000;
    if (!f || fscanf(f, "%llx %llx", &addr, &len) < 1 || !addr || len > MAX_LEN) {
        printf("ptpic: no valid \"<addr> <len>\" in %s\nptpic: done\n", ADDR_FILE);
        if (f)
            fclose(f);
        return 1;
    }
    fclose(f);
    const pid_t pid = find_game();
    if (pid <= 0 || game_cr3(pid) != 0) {
        printf("ptpic: game %s\nptpic: done\n", pid <= 0 ? "not running" : "found, but no page-table root");
        return 1;
    }
    printf("ptpic: game pid %d, cr3 %#llx, direct map %#llx\n", (int)pid, (unsigned long long)g_cr3,
           (unsigned long long)g_dmap);
    uint64_t ents[4] = {0, 0, 0, 0}, end = 0;
    const uint64_t pa0 = v2p(addr, &end, ents);
    printf("ptpic: %#llx: pml4e %#llx pdpe %#llx pde %#llx pte %#llx -> pa %#llx (page end %#llx)\n", addr,
           (unsigned long long)ents[0], (unsigned long long)ents[1], (unsigned long long)ents[2],
           (unsigned long long)ents[3], (unsigned long long)pa0, (unsigned long long)end);

    f = fopen(DATA_FILE, "rb");
    if (!f) { /* walk only */
        uint64_t mapped = 0, runs = 0, last_end = 0;
        for (uint64_t o = 0; o < len; o += 0x1000) {
            uint64_t e2 = 0;
            const uint64_t pa = v2p(addr + o, &e2, NULL);
            if (pa == UINT64_MAX)
                continue;
            mapped++;
            if (pa != last_end) {
                if (runs < 8)
                    printf("  run at +%#llx: pa %#llx\n", (unsigned long long)o, (unsigned long long)pa);
                runs++;
            }
            last_end = pa + 0x1000;
        }
        printf("ptpic: walk only: %llu of %llu pages mapped for the CPU, %llu physical runs\nptpic: done\n",
               (unsigned long long)mapped, (unsigned long long)(len / 0x1000), (unsigned long long)runs);
        return 0;
    }
    uint8_t *data = malloc(MAX_LEN), *back = malloc(1u << 21);
    const size_t n = data && back ? fread(data, 1, MAX_LEN, f) : 0;
    fclose(f);
    if (!n) {
        printf("ptpic: %s empty or no memory\nptpic: done\n", DATA_FILE);
        return 1;
    }
    uint64_t bad = 0, diff = 0, done = 0;
    for (uint64_t o = 0; o < n;) {
        uint64_t pend = 0;
        const uint64_t pa = v2p(addr + o, &pend, NULL);
        uint64_t c = 0x1000 - ((addr + o) & 0xfff);
        if (pa != UINT64_MAX)
            c = pend - pa;
        if (c > n - o)
            c = n - o;
        if (c > (1u << 21))
            c = 1u << 21;
        if (pa == UINT64_MAX || kernel_copyin(data + o, (intptr_t)(g_dmap + pa), c) != 0) {
            bad += c;
        } else {
            done += c;
            if (kernel_copyout((intptr_t)(g_dmap + pa), back, c) != 0 || memcmp(back, data + o, c) != 0)
                diff += c;
        }
        o += c;
    }
    printf("ptpic: wrote %#llx of %#zx bytes, %#llx not mapped / failed, %#llx differ on read-back\nptpic: done\n",
           (unsigned long long)done, n, (unsigned long long)bad, (unsigned long long)diff);
    return 0;
}
