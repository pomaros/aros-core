/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function mkstemp().
*/
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

/*****************************************************************************

    NAME */
#include <stdlib.h>

        int mkstemp(

/*  SYNOPSIS */
        char *template)

/*  FUNCTION

    INPUTS
    A template that must end with 'XXXXXX'
        
    RESULT
    A file descriptor of opened temporary file or -1 on error.

    NOTES
        The names come from getentropy(), so two programs do not go through
        the same sequence of names.

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

******************************************************************************/
{
    static const char letters[] =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-";
    unsigned char noise[32];
    size_t length, count = 0;
    char *tail;
    int attempt;

    if (template == NULL)
    {
        errno = EINVAL;
        return -1;
    }
    length = strlen(template);
    while (count < length && template[length - 1 - count] == 'X')
        count++;
    if (count < 6)
    {
        errno = EINVAL;
        return -1;
    }
    if (count > sizeof(noise))
        count = sizeof(noise);
    tail = template + length - count;

    for (attempt = 0; attempt < 1000; attempt++)
    {
        size_t i;
        int fd;

        if (getentropy(noise, count) != 0)
            return -1;
        for (i = 0; i < count; i++)
            tail[i] = letters[noise[i] & 63];
        fd = open(template, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd != -1)
            return fd;
        if (errno != EEXIST)
            return -1;
    }
    errno = EEXIST;
    return -1;
} /* mkstemp() */
