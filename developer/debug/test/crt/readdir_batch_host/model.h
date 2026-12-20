/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    HOST model of the dos.library and posixc pieces that the directory
    stream code (compiler/crt/posixc/__dirdesc.c) uses. Every AROS header
    that file includes is this one.
*/

#ifndef READDIR_BATCH_MODEL_H
#define READDIR_BATCH_MODEL_H

#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>

typedef int32_t LONG;
typedef uint32_t ULONG;
typedef uint16_t UWORD;
typedef uint8_t UBYTE;
typedef int16_t BOOL;
typedef uint64_t UQUAD;
typedef uintptr_t IPTR;
typedef void *APTR;
typedef intptr_t BPTR;
typedef const char *CONST_STRPTR;

#define TRUE 1
#define FALSE 0
#define BNULL ((BPTR)0)
#define BADDR(x) ((void *)(x))
#define D(x)

struct FileLock
{
    BPTR fl_Link;
    IPTR fl_Key;
};

struct FileInfoBlock
{
    IPTR fib_DiskKey;
    LONG fib_DirEntryType;
    char fib_FileName[108];
};

struct ExAllData
{
    struct ExAllData *ed_Next;
    UBYTE *ed_Name;
    LONG ed_Type;
    ULONG ed_Size;
    ULONG ed_Prot;
    ULONG ed_Days;
    ULONG ed_Mins;
    ULONG ed_Ticks;
    UBYTE *ed_Comment;
};

struct ExAllControl
{
    ULONG eac_Entries;
    IPTR eac_LastKey;
    UBYTE *eac_MatchString;
    void *eac_MatchFunc;
};

#define ED_NAME 1
#define ED_TYPE 2
#define ED_SIZE 3
#define ED_PROTECTION 4
#define ED_DATE 5
#define ED_COMMENT 6

#define ST_ROOT 1
#define ST_USERDIR 2
#define ST_SOFTLINK 3
#define ST_LINKDIR 4
#define ST_FILE -3
#define ST_LINKFILE -4
#define ST_PIPEFILE -5

#define ERROR_NO_FREE_STORE 103
#define ERROR_OBJECT_IN_USE 202
#define ERROR_OBJECT_NOT_FOUND 205
#define ERROR_ACTION_NOT_KNOWN 209
#define ERROR_INVALID_LOCK 211
#define ERROR_OBJECT_WRONG_TYPE 212
#define ERROR_NO_MORE_ENTRIES 232
#define ERROR_BAD_NUMBER 115
#define ERROR_SEEK_ERROR 219

#define DOS_FIB 2
#define DOS_EXALLCONTROL 3

#define NAME_MAX 255
#define DT_UNKNOWN 0
#define DT_FIFO 1
#define DT_DIR 4
#define DT_REG 8
#define DT_LNK 10

struct dirent
{
    unsigned int d_ino;
    off_t d_off;
    unsigned short d_reclen;
    unsigned char d_type;
    char d_name[1025];
};

struct dirent64
{
    unsigned long long d_ino;
    off_t d_off;
    unsigned short d_reclen;
    unsigned char d_type;
    char d_name[256];
};

typedef struct __dirdesc DIR;

/* posixc */
#define _FCB_ISDIR 1
typedef struct { BPTR handle; unsigned int privflags; } fcb;
typedef struct { fcb *fcb; } fdesc;
fdesc *__getfdesc(int fd);
struct PosixCIntBase { int doupath; };
struct PosixCIntBase *__cwd_runtime_base(void);
int __stdc_ioerr2errno(int ioerr);

/* dos.library */
LONG IoErr(void);
BOOL Examine(BPTR lock, struct FileInfoBlock *fib);
BOOL ExNext(BPTR lock, struct FileInfoBlock *fib);
BOOL ExAll(BPTR lock, struct ExAllData *buffer, LONG size, LONG data,
    struct ExAllControl *control);
void ExAllEnd(BPTR lock, struct ExAllData *buffer, LONG size, LONG data,
    struct ExAllControl *control);
APTR AllocDosObject(ULONG type, void *tags);
void FreeDosObject(ULONG type, APTR object);
BPTR DupLock(BPTR lock);
void UnLock(BPTR lock);

#endif
