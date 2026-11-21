/*
    Copyright (C) 2026 John KNIPPER. Licensed under the AROS Public License, version 1.1.
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Sha256Sum CLI command.
*/

/******************************************************************************


    NAME

        Sha256Sum

    SYNOPSIS

        FILE/M,TEXT/K,QUIET/S,CHECK/K

    LOCATION

        C:

    FUNCTION

        Prints the SHA-256 digest (FIPS 180-4) of each file, of standard input
        when no file is given, or of the text given with TEXT. A line is the
        digest in lowercase hex, two spaces and the name, as GNU sha256sum
        prints it ("-" for standard input), so the output can be compared
        with that of other systems.

    INPUTS

        FILE  -- The files to read. "-" is standard input.
        TEXT  -- A string to take as the data instead: its characters as they
                 are, with no newline added (for example a password, see
                 below). The name printed is "-".
        CHECK -- Verify the named manifest. --check and -c are aliases.
        QUIET -- Print only the digest, with no name.

    RESULT

        RETURN_OK, or RETURN_FAIL when a file could not be read (its line is
        left out and the others are printed).

    NOTES

        TEXT puts the string on the command line, where the shell may keep
        it in its history.

    EXAMPLE

        Sha256Sum SYS:C/List
            b0e1...4f2a  SYS:C/List

        Sha256Sum TEXT "mypassword" QUIET >ENVARC:SSH/password
            sets the password of sshd, which keeps the SHA-256 digest of the
            password in that file.

    BUGS

    SEE ALSO

    INTERNALS

        The digest is computed here, so the command needs nothing but
        dos.library.

    HISTORY

******************************************************************************/

#include <aros/sha256.h>
#include <ctype.h>
#include <stdio.h>
#ifdef __AROS__
#include <proto/exec.h>
#include <dos/dos.h>
#endif
#include <string.h>

/* Keep file size independent of memory use and of the task's stack size. */
static unsigned char buffer[65536];
static char line[8192];

static const char version[] __attribute__((used)) = "$VER: Sha256Sum 1.1 (21.11.2026)";

static void format_hash(const unsigned char *digest, char hex[65])
{
    static const char digits[] = "0123456789abcdef";
    size_t i;
    for (i = 0; i < AROS_SHA256_SIZE; ++i) {
        hex[i * 2] = digits[digest[i] >> 4];
        hex[i * 2 + 1] = digits[digest[i] & 15];
    }
    hex[64] = 0;
}

static int interrupted(void)
{
#ifdef __AROS__
    return (SetSignal(0, 0) & SIGBREAKF_CTRL_C) != 0;
#else
    return 0;
#endif
}

static int hash_file(const char *name, char hex[65], int use_stdin)
{
    struct AROSSHA256Context context;
    unsigned char digest[AROS_SHA256_SIZE];
    FILE *file = use_stdin ? stdin : fopen(name, "rb");
    size_t count;
    int failed;
    if (!file) {
        fprintf(stderr, "SHA256Sum: cannot open %s\n", name);
        return 0;
    }
    AROSSHA256Init(&context);
    while (!interrupted() && (count = fread(buffer, 1, sizeof(buffer), file)) != 0)
        AROSSHA256Update(&context, buffer, count);
    failed = ferror(file) || interrupted();
    if (!use_stdin && fclose(file) != 0) failed = 1;
    if (failed) {
        fprintf(stderr, "SHA256Sum: read failed: %s\n", name);
        return 0;
    }
    AROSSHA256Final(&context, digest);
    format_hash(digest, hex);
    return 1;
}

static int check_manifest(const char *name, int quiet)
{
    FILE *manifest = fopen(name, "rb");
    unsigned long checked = 0, failed = 0, number = 0;
    char hex[65];
    size_t length, i;
    int malformed;
    if (!manifest) {
        fprintf(stderr, "SHA256Sum: cannot open manifest %s\n", name);
        return 20;
    }
    while (fgets(line, sizeof(line), manifest)) {
        ++number;
        length = strlen(line);
        /* Require complete records, including the final newline. */
        malformed = length < 68 || line[length - 1] != '\n';
        if (!malformed) {
            line[--length] = 0;
            if (length && line[length - 1] == '\r') line[--length] = 0;
            malformed = length < 67 || line[64] != ' ' || line[65] != ' ';
            for (i = 0; i < 64 && !malformed; ++i)
                malformed = !((line[i] >= '0' && line[i] <= '9') ||
                              (line[i] >= 'a' && line[i] <= 'f'));
        }
        if (malformed) {
            fprintf(stderr, "SHA256Sum: malformed manifest line %lu\n", number);
            ++failed;
            break;
        }
        ++checked;
        if (!hash_file(line + 66, hex, 0) || memcmp(hex, line, 64) != 0) {
            fprintf(stderr, "SHA256Sum: FAILED: %s\n", line + 66);
            ++failed;
            if (interrupted()) break;
        }
    }
    if (ferror(manifest)) ++failed;
    if (fclose(manifest) != 0) ++failed;
    if (!checked || failed) {
        fprintf(stderr, "SHA256Sum: checked=%lu failed=%lu\n", checked, failed);
        return 20;
    }
    if (!quiet) printf("SHA256Sum: verified %lu files\n", checked);
    return 0;
}

/* Keywords may be followed by a space or '=' as in an AmigaDOS template. */
static int keyword(const char *arg, const char *name)
{
    while (*name && toupper((unsigned char)*arg) == *name) {
        ++arg;
        ++name;
    }
    return !*name && (!*arg || *arg == '=');
}

static void print_hash(const char *hex, const char *name, int quiet)
{
    if (quiet) puts(hex);
    else printf("%s  %s\n", hex, name);
}

int main(int argc, char **argv)
{
    const char *text = NULL, *manifest = NULL;
    int i, files = 0, quiet = 0, result = 0;
    char hex[65];
    for (i = 1; i < argc; ++i) {
        char *arg = argv[i];
        if (keyword(arg, "QUIET") && !strchr(arg, '=')) {
            quiet = 1;
        } else if (keyword(arg, "TEXT") || keyword(arg, "CHECK") ||
                   keyword(arg, "--CHECK") || keyword(arg, "-C") || keyword(arg, "FILE")) {
            char *value = strchr(arg, '=');
            if (value) ++value;
            else if (++i < argc) value = argv[i];
            else goto usage;
            if (keyword(arg, "FILE"))
                argv[++files] = value;
            else if (keyword(arg, "TEXT")) {
                if (text) goto usage;
                text = value;
            } else {
                if (manifest) goto usage;
                manifest = value;
            }
        } else {
            argv[++files] = arg;
        }
    }
    if (manifest) {
        if (text || files) goto usage;
        result = check_manifest(manifest, quiet);
    } else if (text) {
        unsigned char digest[AROS_SHA256_SIZE];
        AROSSHA256(text, strlen(text), digest);
        format_hash(digest, hex);
        print_hash(hex, "-", quiet);
    } else {
        for (i = 0; i < (files ? files : 1); ++i) {
            const char *name = files ? argv[i + 1] : "-";
            if (strchr(name, '\n') || strchr(name, '\r')) {
                fprintf(stderr, "SHA256Sum: filename contains a newline\n");
                result = 20;
            } else if (hash_file(name, hex, strcmp(name, "-") == 0))
                print_hash(hex, name, quiet);
            else result = 20;
            if (interrupted()) break;
        }
    }
    if (fflush(stdout) != 0 || ferror(stdout)) result = 20;
    return result;
usage:
    fprintf(stderr, "Usage: SHA256Sum [FILE...] [TEXT string] [QUIET] | SHA256Sum CHECK manifest\n");
    return 20;
}
