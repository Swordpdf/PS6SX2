/* pskill.c - list the running processes, and end the ones named in /data/ps5-kill-names.txt (one exact process name
 * a line). Without that file it only lists. A tool for the owner's console (e.g. stopping the PS Patch System's
 * processes or another payload before starting frame generation); it never ends itself, the ELF loader or the kernel's
 * own processes (pid < 20). */
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/user.h>
#include <unistd.h>

#define NAMES "/data/ps5-kill-names.txt"

int main(void) {
    char names[32][MAXCOMLEN + 2];
    int nnames = 0;
    FILE *f = fopen(NAMES, "r");
    if (f) {
        char line[128];
        while (nnames < 32 && fgets(line, sizeof(line), f)) {
            line[strcspn(line, "\r\n")] = 0;
            if (line[0]) {
                snprintf(names[nnames], sizeof(names[0]), "%s", line);
                nnames++;
            }
        }
        fclose(f);
    }
    printf("pskill: %d name(s) to end%s\n", nnames, f ? "" : " (no " NAMES ": listing only)");
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
    size_t len = 0;
    if (sysctl(mib, 4, NULL, &len, NULL, 0) != 0 || len == 0)
        return 1;
    len += len / 4;
    unsigned char *buf = malloc(len);
    if (!buf || sysctl(mib, 4, buf, &len, NULL, 0) != 0)
        return 1;
    int ended = 0;
    for (unsigned char *p = buf; p + sizeof(int) <= buf + len;) {
        const struct kinfo_proc *ki = (const struct kinfo_proc *)p;
        if (ki->ki_structsize <= 0)
            break;
        int want = 0;
        for (int i = 0; i < nnames; i++)
            want |= strncmp(ki->ki_comm, names[i], MAXCOMLEN) == 0;
        const int safe = ki->ki_pid >= 20 && ki->ki_pid != getpid() && strstr(ki->ki_comm, "elfldr") == NULL;
        const char *what = "";
        if (want && safe)
            what = kill(ki->ki_pid, SIGKILL) == 0 ? (ended++, "  <- ENDED") : "  <- kill failed";
        else if (want)
            what = "  <- named, but left alone";
        printf("pid %5d  %s%s\n", (int)ki->ki_pid, ki->ki_comm, what);
        p += ki->ki_structsize;
    }
    free(buf);
    printf("pskill: ended %d\npskill: done\n", ended);
    return 0;
}
