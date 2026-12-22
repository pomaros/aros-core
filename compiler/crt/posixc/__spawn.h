/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Distributed under the AROS Public License 1.1. */
#ifndef POSIXC_SPAWN_H
#define POSIXC_SPAWN_H
#include <spawn.h>
#include <dos/bptr.h>

/* One posix_spawn_file_actions_t entry, applied in order by the child. */
enum {
    __SPAWN_CLOSE,
    __SPAWN_DUP2,
    __SPAWN_OPEN,
    __SPAWN_CHDIR,
    __SPAWN_FCHDIR
};

struct __posix_spawn_action {
    struct __posix_spawn_action *next;
    int kind;
    int fd;      /* the descriptor acted upon (CLOSE, DUP2 target, OPEN, FCHDIR) */
    int source;  /* DUP2 */
    int oflag;   /* OPEN */
    mode_t mode; /* OPEN */
    char path[]; /* OPEN, CHDIR */
};

/* The flags posix_spawn() honours; setflags() accepts all POSIX ones. */
#define __SPAWN_HONOURED (POSIX_SPAWN_RESETIDS | POSIX_SPAWN_SETSIGDEF | \
                          POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSID)
#define __SPAWN_KNOWN    (__SPAWN_HONOURED | POSIX_SPAWN_SETPGROUP | \
                          POSIX_SPAWN_SETSCHEDPARAM | POSIX_SPAWN_SETSCHEDULER | \
                          POSIX_SPAWN_SETSID)

/* Program search of execvp(), execlp() and posix_spawnp() (__exec.c): 0 and
   an AllocVec'd absolute path in the caller's convention, or an error. */
int __exec_search(const char *name, char **result);
/* TRUE when name is the AmigaDOS user shell ("Shell") and it is available:
   exec*() and posix_spawn*() of that bare name, when no file has it, run
   the user shell in the new process. See __exec.c. */
int __exec_user_shell(const char *name);
/* A copy of the program's command path for NP_Path, or BNULL: that of its
   Shell, of the Workbench for a program started from the desktop. */
BPTR __exec_program_path(void);
/* Frees such a copy. */
void __exec_free_path(BPTR path);

int __posix_spawn(pid_t *pid, const char *path, int search,
    const posix_spawn_file_actions_t *actions, const posix_spawnattr_t *attr,
    char *const argv[], char *const envp[]);
#endif
