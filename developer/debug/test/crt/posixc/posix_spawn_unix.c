/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Distributed under the AROS Public License 1.1.
 *
 * The program search of posix_spawnp() in a program started through
 * __posixc_nixmain(), where paths are Unix paths and PATH entries are
 * separated by ':'. A volume is written /RAM, an empty entry and "." are
 * the current directory. One PASS or FAIL line per case; the result is
 * RETURN_FAIL on any failure. */

#include <proto/dos.h>
#include <dos/dos.h>
#include <errno.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

static char self[512];
static int failures;

/* A copy of this program under another name, in the AROS directory dir. */
static int copy_self(const char *dir, const char *name)
{
    char target[512], buffer[4096];
    BPTR in, out, lock;
    LONG n;
    int ok = 1;

    lock = CreateDir(dir);
    if (lock)
        UnLock(lock);
    strcpy(target, dir);
    AddPart(target, name, sizeof(target));
    in = Open(self, MODE_OLDFILE);
    out = Open(target, MODE_NEWFILE);
    if (!in || !out)
        ok = 0;
    while (ok && (n = Read(in, buffer, sizeof(buffer))) > 0)
        ok = Write(out, buffer, n) == n;
    if (in)
        Close(in);
    if (out)
        Close(out);
    if (ok)
        SetProtection(target, 0); /* rwed */
    return ok;
}

/* Runs name through posix_spawnp() with PATH set to path, returns its exit
   code or -1 with the spawn error in *error. */
static int spawnp_code(const char *path, const char *name, int code, int *error)
{
    char number[16];
    char *args[] = { (char *)name, "child-code", number, NULL };
    pid_t pid;
    int status = -1;

    setenv("PATH", path, 1);
    sprintf(number, "%d", code);
    *error = posix_spawnp(&pid, name, NULL, NULL, args, environ);
    if (*error)
        return -1;
    if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status))
        return -2;
    return WEXITSTATUS(status);
}

static void check(const char *name, const char *path, const char *program, int code)
{
    int error, got = spawnp_code(path, program, code, &error);

    printf("%s %s", got == code ? "PASS" : "FAIL", name);
    if (got != code)
        printf(": PATH \"%s\", code %d, error %d (%s)", path, got, error, strerror(error));
    printf("\n");
    fflush(stdout);
    if (got != code)
        failures++;
}

int main(int argc, char **argv)
{
    char previous[512];

    if (argc == 3 && !strcmp(argv[1], "child-code"))
        return atoi(argv[2]);

    if (!NameFromLock(GetProgramDir(), self, sizeof(self)) ||
        !AddPart(self, FilePart(argv[0]), sizeof(self)) ||
        !copy_self("RAM:spawn_unix", "spawnprobe_unix") ||
        !copy_self("RAM:spawn_unix_cwd", "spawnprobe_cwd"))
    {
        printf("FAIL setup: cannot copy this program\n");
        return RETURN_FAIL;
    }

    /* A volume, after an entry that does not exist */
    check("unix-volume", "/NoSuchVolume/bin:/RAM/spawn_unix", "spawnprobe_unix", 41);

    /* The current directory as an empty entry and as "." */
    getcwd(previous, sizeof(previous));
    if (chdir("/RAM/spawn_unix_cwd"))
    {
        printf("FAIL setup: chdir\n");
        return RETURN_FAIL;
    }
    check("unix-empty-entry", ":/NoSuchVolume/bin", "spawnprobe_cwd", 42);
    check("unix-dot-entry", "/NoSuchVolume/bin:.", "spawnprobe_cwd", 43);
    chdir(previous);

    printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? RETURN_FAIL : RETURN_OK;
}
