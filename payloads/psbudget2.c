/* psbudget2.c - ps6sx2 step 4b2 (2026-12-11): can a payload process beside the game run code it wrote itself (what a
 * PS2 recompiler needs), and which CPUs may it use? NO busy threads: one thread, about a second, then it ends.
 * Every code call and every write into a new mapping runs under a fault guard (SIGSEGV/SIGBUS/SIGILL/SIGTRAP ->
 * siglongjmp), so a refused mapping only reports FAULT; at worst this process ends, never the game or the system.
 *  C. calibration: what the protection query says for our own code (known executable) and a heap page;
 *  G. the guard itself: a read of address 0x8 must come back as FAULT;
 *  J. JIT shared memory exactly as PS5SX2 maps it (orbismem.cpp: create(0, len, 7) + map(fd, 7)), 16 MiB and the
 *     recompilers' ~104 MiB;
 *  F. sceKernelMapFlexibleMemory prot 7 (PS5SX2's mmap shim);
 *  K. mmap RW + kernel_mprotect RWX on our own pid (what the in-game module loader does to the game);
 *  M. plain mmap RWX;
 *  P. CPUs allowed for this process and for the game (read only), this thread's priority, uid / authid / caps.
 * Everything is unmapped before it ends. Nothing is written to the game or to /data. */
#include <sys/param.h>
#include <sys/types.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/cpuset.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#include <unistd.h>

#include <ps5/kernel.h>

int32_t sceKernelQueryMemoryProtection(void *, void **, void **, uint32_t *);
int32_t sceKernelJitCreateSharedMemory(int flags, unsigned long long size, int protection, int *fd);
int32_t sceKernelJitMapSharedMemory(int fd, int protection, void **address);
int32_t sceKernelMapFlexibleMemory(void **address, size_t length, int protection, int flags);
int32_t sceKernelReleaseFlexibleMemory(void *address, size_t length);

#define MiB ((size_t)1 << 20)
#define P printf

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

static uint32_t prot_of(const void *a) {
    void *s = NULL, *e = NULL;
    uint32_t pr = 0;
    return sceKernelQueryMemoryProtection((void *)a, &s, &e, &pr) == 0 ? pr : 0xffffffffu;
}

/* ---- the fault guard ---- */
static sigjmp_buf g_jb;
static volatile int g_sig;
static void *volatile g_addr;
static void on_fault(int sig, siginfo_t *si, void *uc) {
    (void)uc;
    g_sig = sig;
    g_addr = si ? si->si_addr : NULL;
    siglongjmp(g_jb, 1);
}
static int guard_install(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    const int sigs[] = {SIGSEGV, SIGBUS, SIGILL, SIGTRAP, SIGFPE};
    for (unsigned i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++)
        if (sigaction(sigs[i], &sa, NULL) != 0)
            return -1;
    return 0;
}

static char g_res[96];
static const char *fault_text(void) {
    snprintf(g_res, sizeof(g_res), "FAULT (signal %d at %p)", g_sig, g_addr);
    return g_res;
}

/* mov eax, 42; ret */
static const uint8_t STUB[] = {0xb8, 0x2a, 0x00, 0x00, 0x00, 0xc3};

static const char *guarded_write(void *dst) {
    void *volatile d = dst;
    g_sig = 0;
    if (sigsetjmp(g_jb, 1) == 0) {
        memcpy(d, STUB, sizeof(STUB));
        __asm__ volatile("mfence" ::: "memory");
        return "written";
    }
    return fault_text();
}

static const char *guarded_call(void *code) {
    int (*volatile fn)(void) = (int (*)(void))code;
    g_sig = 0;
    if (sigsetjmp(g_jb, 1) == 0) {
        const int r = fn();
        return r == 42 ? "RAN (returned 42)" : "ran, WRONG result";
    }
    return fault_text();
}

static const char *guarded_read(const void *a) {
    const volatile uint32_t *volatile p = (const volatile uint32_t *)a;
    g_sig = 0;
    if (sigsetjmp(g_jb, 1) == 0) {
        (void)*p;
        return "read OK (guard NOT tested)";
    }
    return fault_text();
}

/* write the stub at a, then call it; both guarded */
static void write_and_call(const char *tag, void *a) {
    P("%s: protection %#x; write: ", tag, prot_of(a));
    const char *w = guarded_write(a);
    P("%s", w);
    if (strcmp(w, "written") != 0) {
        P("\n");
        return;
    }
    P("; call: ");
    P("%s\n", guarded_call(a));
}

static void jit_test(const char *tag, size_t len) {
    int fd = -1;
    void *a = NULL;
    const int r1 = sceKernelJitCreateSharedMemory(0, len, 7, &fd);
    const int r2 = r1 == 0 ? sceKernelJitMapSharedMemory(fd, 7, &a) : -1;
    P("%s JIT %zu MiB as PS5SX2 maps it: create %#x (fd %d), map RWX %#x at %p\n", tag, len / MiB, r1, fd, r2, a);
    if (r2 == 0 && a) {
        char t[64];
        snprintf(t, sizeof(t), "%s   start", tag);
        write_and_call(t, a);
        snprintf(t, sizeof(t), "%s   end", tag);
        write_and_call(t, (uint8_t *)a + len - 4096);
        munmap(a, len);
    }
    if (fd >= 0)
        close(fd);
}

static void print_cpus(const char *tag, id_t pid) {
    cpuset_t m;
    CPU_ZERO(&m);
    const int r = cpuset_getaffinity(CPU_LEVEL_WHICH, CPU_WHICH_PID, pid, sizeof(m), &m);
    if (r != 0) {
        P("P. %s: cpuset_getaffinity rc %d\n", tag, r);
        return;
    }
    P("P. %s: CPUs", tag);
    int n = 0;
    for (int c = 0; c < 64; c++)
        if (CPU_ISSET(c, &m))
            P(" %d", c), n++;
    P(" (%d)\n", n);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    const pid_t game = find_game();
    P("psbudget2: pid %d uid %d, game %s (pid %d)\n", (int)getpid(), (int)getuid(),
      game > 0 ? "running" : "NOT running", (int)game);

    /* C. calibration */
    void *own = (void *)(uintptr_t)&main;
    void *heap = malloc(4096);
    P("C. query on our own code %p: %#x, kernel_get_vmem_protection %#x | on a heap page: %#x\n", own, prot_of(own),
      kernel_get_vmem_protection(getpid(), (intptr_t)own & ~(intptr_t)0xfff, 4096), prot_of(heap));
    free(heap);

    /* G. guard */
    if (guard_install() != 0) {
        P("G. sigaction failed: no guarded tests\npsbudget2: done\n");
        return 0;
    }
    P("G. guard self-test, read of 0x8: ");
    P("%s\n", guarded_read((const void *)8));
    if (g_sig == 0) {
        P("G. the guard did not catch it: stopping here\npsbudget2: done\n");
        return 0;
    }

    /* J. JIT shared memory */
    jit_test("J1.", 16 * MiB);
    jit_test("J2.", 104 * MiB);

    /* F. flexible prot 7 */
    {
        void *a = NULL;
        const int r = sceKernelMapFlexibleMemory(&a, MiB, 7, 0);
        P("F. sceKernelMapFlexibleMemory 1 MiB prot 7: rc %#x at %p\n", r, a);
        if (r == 0 && a) {
            write_and_call("F.   ", a);
            sceKernelReleaseFlexibleMemory(a, MiB);
        }
    }

    /* K. kernel_mprotect RWX on our own pid */
    {
        void *a = mmap(NULL, MiB, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        if (a == MAP_FAILED)
            P("K. mmap RW: refused\n");
        else {
            const int r = kernel_mprotect(getpid(), (intptr_t)a, MiB, PROT_READ | PROT_WRITE | PROT_EXEC);
            P("K. mmap RW + kernel_mprotect RWX: rc %d, kernel_get_vmem_protection %#x\n", r,
              kernel_get_vmem_protection(getpid(), (intptr_t)a, MiB));
            write_and_call("K.   ", a);
            munmap(a, MiB);
        }
    }

    /* M. plain mmap RWX */
    {
        void *a = mmap(NULL, MiB, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE, -1, 0);
        if (a == MAP_FAILED)
            P("M. mmap RWX: refused\n");
        else {
            write_and_call("M. mmap RWX", a);
            munmap(a, MiB);
        }
    }

    /* P. CPUs, priority, identity */
    print_cpus("this process", (id_t)-1);
    if (game > 0)
        print_cpus("the game", (id_t)game);
    {
        int pol = -1;
        struct sched_param sp;
        memset(&sp, 0, sizeof(sp));
        const int r = pthread_getschedparam(pthread_self(), &pol, &sp);
        uint8_t caps[16];
        memset(caps, 0, sizeof(caps));
        const int rc = kernel_get_ucred_caps(getpid(), caps);
        P("P. main thread: policy %d priority %d (rc %d) | authid %#lx | caps (rc %d)", pol, sp.sched_priority, r,
          (unsigned long)kernel_get_ucred_authid(getpid()), rc);
        for (int i = 0; i < 16; i++)
            P(" %02x", caps[i]);
        P("\n");
    }
    P("psbudget2: done\n");
    return 0;
}
