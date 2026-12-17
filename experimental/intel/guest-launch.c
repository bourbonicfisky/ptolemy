// SPDX-License-Identifier: GPL-2.0-or-later
// Retail 10.6 installer. Time the system Disk Utility's own startup notice.
// Launch Services is unavailable here. The installer Terminal runs as root,
// so only launch this fixed executable on the read-only system volume.
#include <mach/mach_time.h>
#include <poll.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv, char **envp) {
    char *args[] = { "/Applications/Utilities/Disk Utility.app/Contents/MacOS/Disk Utility", NULL };
    int fd[2];
    mach_timebase_info_data_t tb;
    posix_spawn_file_actions_t actions;
    if (mach_timebase_info(&tb) != KERN_SUCCESS || pipe(fd) ||
        posix_spawn_file_actions_init(&actions) ||
        posix_spawn_file_actions_addclose(&actions, fd[0]) ||
        posix_spawn_file_actions_adddup2(&actions, fd[1], STDERR_FILENO) ||
        posix_spawn_file_actions_addclose(&actions, fd[1])) return 1;
    pid_t pid;
    uint64_t start = mach_absolute_time();
    int err = posix_spawn(&pid, args[0], &actions, NULL, args, envp);
    posix_spawn_file_actions_destroy(&actions);
    close(fd[1]);
    if (err) {
        fprintf(stderr, "Launch failed: %s\n", strerror(err));
        return 1;
    }
    struct pollfd input = { fd[0], POLLIN, 0 };
    char line[4096];
    size_t used = 0;
    int ready = 0;
    while (poll(&input, 1, ready ? -1 : 30000) > 0) {
        char c;
        if (read(fd[0], &c, 1) != 1) break;
        if (c != '\n' && used < sizeof(line)-1) {
            line[used++] = c;
            continue;
        }
        line[used] = 0;
        if (!ready && strstr(line, "Disk Utility started.")) {
            double ms = (mach_absolute_time()-start)*(double)tb.numer/tb.denom/1e6;
            printf("Disk Utility startup notice %.1f ms. Quit Disk Utility to finish.\n", ms);
            fflush(stdout);
            ready = 1;
        }
        used = 0;
    }
    close(fd[0]);
    if (!ready) fprintf(stderr, "No Disk Utility startup notice\n");
    return ready ? 0 : 1;
}
