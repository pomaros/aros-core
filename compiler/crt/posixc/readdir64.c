/*
    Copyright (C) 2020-2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function readdir64().
*/

#include <aros/debug.h>

#include <limits.h>
#include <string.h>
#include <errno.h>

#include "__dirdesc.h"

/*****************************************************************************

    NAME */
#include <dirent.h>

        struct dirent64 *readdir64(

/*  SYNOPSIS */
        DIR *dir)

/*  FUNCTION
         Reads a directory

    INPUTS
        dir - the directory stream pointing to the directory being read

    RESULT
        The  readdir()  function  returns  a  pointer  to a dirent
        structure, or NULL if an error occurs  or  end-of-file  is
        reached.

        The data returned by readdir() is  overwritten  by subsequent
        calls to readdir() for the same directory stream.

        According  to POSIX, the dirent structure contains a field
        char d_name[] of unspecified size, with at  most  NAME_MAX
        characters  preceding the terminating null character.  Use
        of other fields will harm the portability of your programs.

    NOTES
        Entries are read from the filesystem handler in batches of one
        ExAll() packet (see __dirdesc.h), or one ExNext() packet each where
        ExAll() does not serve. An entry created or deleted after opendir()
        or rewinddir() may or may not be returned; every other entry is
        returned once.

        With POSIX paths the stream starts with "." and "..". d_type comes
        from the handler's entry type; links are DT_LNK. d_ino is the same
        for the same name in the same directory and never 0, but it is not
        the st_ino of stat(). d_off is the telldir() value after the entry,
        d_reclen the length of the name. Names longer than NAME_MAX are
        cut. Nothing of stat() is kept: it asks the handler again. An entry
        of the batch in hand costs no packet and no descriptor lookup, so a
        descriptor closed under the stream gives EBADF only once the stream
        needs the handler again.

    EXAMPLE

    BUGS

    SEE ALSO
        read(), opendir(), closedir(), rewinddir(), seekdir(),
        telldir()

    INTERNALS

******************************************************************************/
{
    const char *name;
    unsigned char type;
    unsigned long long ino;
    size_t len;

    if (!__posixc_dir_read(dir, &name, &type, &ino))
    {
        D(bug("[posixc] readdir64(%p) = NULL, errno %d\n", dir, errno));
        return NULL;
    }

    len = strnlen(name, NAME_MAX);
    memcpy(dir->ent64.d_name, name, len);
    dir->ent64.d_name[len] = '\0';
    dir->ent64.d_reclen = len;
    dir->ent64.d_type = type;
    dir->ent64.d_ino = ino;
    dir->ent64.d_off = dir->pos;

    D(bug("[posixc] readdir64(%p) = %s d_type=%d\n", dir, dir->ent64.d_name,
        (int)type));
    return &dir->ent64;
}
