/* pidkill.c - end the processes whose pids are listed in /data/ps5-kill-pids.txt (one decimal pid a line) with SIGKILL,
 * and write every process (pid, name, what happened) to /data/ps5-kill-out.txt. Never itself, the ELF loader or pid < 20. */
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/user.h>
#include <unistd.h>

int main(void)
{
    int pids[16], npids = 0;
    FILE *f = fopen("/data/ps5-kill-pids.txt", "r");
    if (f)
    {
        char line[64];
        while (npids < 16 && fgets(line, sizeof(line), f))
        {
            const int v = atoi(line);
            if (v > 0)
                pids[npids++] = v;
        }
        fclose(f);
    }
    FILE *o = fopen("/data/ps5-kill-out.txt", "w");
    if (!o)
        return 1;
    fprintf(o, "pidkill: %d pid(s) to end\n", npids);
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
    size_t len = 0;
    if (sysctl(mib, 4, NULL, &len, NULL, 0) != 0 || len == 0)
        return 1;
    len += len / 4;
    unsigned char *buf = malloc(len);
    if (!buf || sysctl(mib, 4, buf, &len, NULL, 0) != 0)
        return 1;
    for (unsigned char *p = buf; p + sizeof(int) <= buf + len;)
    {
        const struct kinfo_proc *ki = (const struct kinfo_proc *)p;
        if (ki->ki_structsize <= 0)
            break;
        int want = 0;
        for (int i = 0; i < npids; i++)
            want |= ki->ki_pid == pids[i];
        const int safe = ki->ki_pid >= 20 && ki->ki_pid != getpid() && strstr(ki->ki_comm, "elfldr") == NULL;
        const char *what = "";
        if (want && safe)
            what = kill(ki->ki_pid, SIGKILL) == 0 ? "  <- SIGKILL sent" : "  <- kill failed";
        else if (want)
            what = "  <- listed, but left alone";
        fprintf(o, "pid %5d  %-20s stat %d%s\n", (int)ki->ki_pid, ki->ki_comm, (int)ki->ki_stat, what);
        p += ki->ki_structsize;
    }
    free(buf);
    fprintf(o, "pidkill: done\n");
    fclose(o);
    return 0;
}
