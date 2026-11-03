// SPDX-License-Identifier: MIT. used claude
#include <stdio.h>  // printf, fprintf, perror, the FILE type
#include <unistd.h>  // fork, execvp, sleep, write.
#include <sys/wait.h>  // waitpid, wife exited

#include "runcmd.h"  //  private library

int run_command(char *argv[]) {
    pid_t pid = fork();  // we hate system(). parent&child run together now

    if (pid == -1) {
        perror("fork");  // table full?
        return -1;
    }

    if (pid == 0) {
        // Childs requested command. execvp() searches PATH for argv[0].
        execvp(argv[0], argv);

        // execvp() only returns if it failed to start the program.
        perror("execvp");
        _exit(127);
    }

    // Parent process: wait for the child we just created to finish.
    int status;
    if (waitpid(pid, &status, 0) == -1) {  // no zombies on my watch
        perror("waitpid");
        return -1;
    }

    if (WIFEXITED(status)) {  // nice exit
        return WEXITSTATUS(status);
    }

    if (WIFSIGNALED(status)) {  // signal killed my child 
        fprintf(stderr, "Command was killed by signal %d\n", WTERMSIG(status));
    }
// printf buffers first
    return -1;
}