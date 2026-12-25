#ifndef __DIRDESC_H
#define __DIRDESC_H

/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    Directory streams of opendir()/readdir().
*/

#include <exec/types.h>
#include <dos/dos.h>
#include <dos/exall.h>
#include <dirent.h>
#include <limits.h>

#include <aros/types/off_t.h>

/* Bytes one ExAll() call may fill. At ED_DATE an entry costs its name plus a
   40-byte header (32 on 32-bit CPUs), rounded to the pointer size: 4 KiB
   carries about 60 entries with 20-character names in one packet, against
   one ExNext() packet per entry, and always holds a NAME_MAX-character name.
   AFS+ answers at most 32 entries per packet, so a larger buffer would not
   save a packet there, but every open stream holds it. */
#define __DIR_EXALL_BUFSIZE 4096

/* The ExAll() level asked for. readdir() needs ED_TYPE only; ED_DATE is the
   level AFS+ serves fastest, and every handler that knows ExAll() serves up
   to ED_COMMENT. The dates are not kept: stat() asks the handler again. */
#define __DIR_EXALL_DATA ED_DATE

/* Where readdir() takes the next handler entry from */
#define __DIR_START  0  /* nothing read since opendir()/rewinddir() */
#define __DIR_EXALL  1  /* ExAll() batches in buf */
#define __DIR_EXNEXT 2  /* ExNext() on priv */
#define __DIR_END    3  /* the handler has no more entries */

/* How a scan started again in the middle passes over returned entries */
#define __DIR_RESUME_NONE  0
#define __DIR_RESUME_SEEN  1  /* those whose name hash is in sorted */
#define __DIR_RESUME_COUNT 2  /* as many entries as were returned, when
                                 there was no memory for the hashes */

struct __dirdesc
{
   int                  fd;
   void                 *priv;      /* FileInfoBlock of Examine()/ExNext() */
   struct dirent        ent;
   struct dirent64      ent64;
   off_t                pos;        /* entries returned, as telldir() says */
   IPTR                 key;        /* fl_Key of the lock, for d_ino */
   UBYTE                doupath;    /* POSIX paths: "." and ".." first */

   UBYTE                source;     /* __DIR_START ... __DIR_END */
   UBYTE                noexall;    /* ExAll() failed once, use ExNext() */
   UBYTE                batched;    /* buf holds the batch read at base */
   ULONG                taken;      /* handler entries returned */
   ULONG                base;       /* value of taken at the batch start */
   UBYTE                resume;     /* __DIR_RESUME_... while a new scan
                                       passes over returned entries */
   UBYTE                seenlost;   /* seen could not grow */
   ULONG                skip;       /* returned entries left to pass over */
   UQUAD                *seen;      /* name hash of each entry returned */
   ULONG                seenmax;    /* room in seen */
   UQUAD                *sorted;    /* seen, sorted, while resuming */
   ULONG                nsorted;
   BPTR                 ownlock;    /* the stream's own lock, or BNULL */
   BPTR                 scanlock;   /* lock of the ExAll() scan */
   struct ExAllControl  *eac;       /* NULL once the last batch is in buf */
   BOOL                 pending;    /* the handler holds eac state */
   struct ExAllData     *buf;       /* __DIR_EXALL_BUFSIZE bytes, or NULL */
   struct ExAllData     *next;      /* next entry of buf to return */
   UBYTE                utf8;       /* the program's names are in UTF-8 */
   char                 name[2 * NAME_MAX + 1]; /* the entry's, converted */
};

void __posixc_dir_init(struct __dirdesc *dir);
int __posixc_dir_read(struct __dirdesc *dir, const char **name,
    unsigned char *type, unsigned long long *ino);
void __posixc_dir_rewind(struct __dirdesc *dir);
void __posixc_dir_seek(struct __dirdesc *dir, off_t offset);
void __posixc_dir_release(struct __dirdesc *dir);

#endif /* __DIRDESC_H */
