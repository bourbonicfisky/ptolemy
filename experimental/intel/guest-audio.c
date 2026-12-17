// SPDX-License-Identifier: GPL-2.0-or-later
// Run on Snow Leopard from the disposable diagnostic volume.
#include <spawn.h>
#include <sys/wait.h>

static void marker(unsigned step)
{
    unsigned ax=0x50544750;
    __asm__ volatile("cpuid" : "+a"(ax), "+c"(step) : : "rbx","rdx","memory");
}

int main(int argc,char **argv,char **env)
{
    (void)argc;
    (void)argv;
    char *args[]={"/usr/bin/afplay","/System/Library/Sounds/Glass.aiff",NULL};
    pid_t pid;
    int status;
    marker(1);
    int ok=!posix_spawn(&pid,args[0],NULL,NULL,args,env) &&
        waitpid(pid,&status,0)==pid && WIFEXITED(status) && !WEXITSTATUS(status);
    marker(ok ? 2 : 7);
    return !ok;
}
