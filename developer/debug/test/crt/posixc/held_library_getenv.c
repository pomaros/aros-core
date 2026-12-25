/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>
    Licensed under the AROS Public License (APL) Version 1.1

    A library that stays loaded keeps the posixc base of the program that
    loaded it. That program is over when the next one calls the library,
    and the library's C library calls must still work: a graphics driver
    reads its settings with getenv() for each program that uses it.

    Two processes run one after the other. Each opens randomhold.library,
    which stays loaded, and has it read a variable twice, with a change of
    value between the two: the first string must not move or change.
*/

#define _GNU_SOURCE
#include <proto/exec.h>
#include <aros/libcall.h>

#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>

extern char **environ;

static char *held_getenv(struct Library *base, const char *name)
{
    return AROS_LC1(char *, RandomholdGetEnv,
        AROS_LCA(const char *, name, A0),
        struct Library *, base, 5, Randomhold);
}

static int use(const char *who)
{
    struct Library *lib = OpenLibrary((CONST_STRPTR)"PROGDIR:Libs/randomhold.library", 0);
    char first[64], second[64], *one, *two;
    int good;

    if (!lib)
    {
        printf("held_library_getenv: randomhold.library did not open\n");
        return 20;
    }
    snprintf(first, sizeof(first), "%s, first value", who);
    snprintf(second, sizeof(second), "%s, a second and longer value", who);
    setenv("HELD_LIBRARY_GETENV", first, 1);
    one = held_getenv(lib, "HELD_LIBRARY_GETENV");
    setenv("HELD_LIBRARY_GETENV", second, 1);
    two = held_getenv(lib, "HELD_LIBRARY_GETENV");
    good = one && two && !strcmp(one, first) && !strcmp(two, second)
        && !held_getenv(lib, "HELD_LIBRARY_GETENV_UNSET");
    CloseLibrary(lib);
    if (!good)
        printf("held_library_getenv: %s program got \"%s\" and \"%s\"\n", who,
            one ? one : "(null)", two ? two : "(null)");
    return good ? 0 : 20;
}

int main(int argc, char **argv)
{
    static const char *const turns[] = { "first", "second", "third" };
    int i, bad = 0;

    if (argc > 1)
        return use(argv[1]);

    for (i = 0; i < 3; i++)
    {
        char *args[] = { argv[0], (char *)turns[i], NULL };
        int status = 0;
        pid_t pid;

        if (posix_spawn(&pid, "PROGDIR:held_library_getenv", NULL, NULL, args, environ) != 0
            || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
        {
            printf("held_library_getenv: the %s program failed\n", turns[i]);
            bad = 1;
        }
    }
    printf("held_library_getenv: %s\n", bad ? "FAILED" : "PASSED");
    return bad ? 20 : 0;
}
