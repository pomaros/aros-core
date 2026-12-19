/* Copyright (C) 2026 John KNIPPER <code@jkn.me>.
 * SPDX-License-Identifier: APL-1.1
 *
 * Host harness for the per-task refusal record: the production helpers of
 * rom/exec/refusal.h and the production text of
 * rom/task/DescribeTaskRefusal.c, compiled against the types below.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef int16_t WORD;
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uint64_t UQUAD;
typedef int64_t QUAD;
typedef uintptr_t IPTR;
typedef int BOOL;
typedef char *STRPTR;
#define TRUE 1
#define FALSE 0
#define TF_ETASK 8

#include "task_refusal.h"

struct IntETask
{
    UBYTE iet_RefusalCount;
    UBYTE iet_RefusalNext;
    struct TaskRefusal iet_Refusal[TASK_REFUSAL_COUNT];
    ULONG guard;                /* nothing may be written past the record */
};
struct Task
{
    UBYTE tc_Flags;
    struct IntETask *etask;
};
#define GetIntETask(task) ((task)->etask)

/* Keep the production file from pulling in system headers. */
#define EXEC_TASKS_H
#define RESOURCES_TASK_REFUSAL_H_INCLUDED
#include "refusal_production.h"

#define AROS_LH3(type, name, a1, a2, a3, basetype, base, offset, library) type name(a1, a2, a3)
#define AROS_LHA(type, name, reg) type name
#define AROS_LIBFUNC_INIT
#define AROS_LIBFUNC_EXIT
#include "describe_production.h"

static struct IntETask record;
static struct Task task = { TF_ETASK, &record };

static void note(UBYTE kind, UWORD code, ULONG flags, IPTR arg1, IPTR arg2, const char *name)
{
    struct TaskRefusal r;

    memset(&r, 0xa5, sizeof(r));
    r.tr_Kind = kind;
    r.tr_Code = code;
    r.tr_Flags = flags;
    r.tr_Arg1 = arg1;
    r.tr_Arg2 = arg2;
    refusal_SetName(&r, name);
    refusal_Note(&task, &r);
}

static const char *text(const struct TaskRefusal *r)
{
    static char buffer[256];
    ULONG length = DescribeTaskRefusal(r, buffer, sizeof(buffer));

    assert(length == strlen(buffer));
    return buffer;
}

int main(void)
{
    struct TaskRefusal out[TASK_REFUSAL_COUNT + 2];
    /* Without TF_ETASK the field holds trap data, not a record. */
    static struct IntETask not_a_record;
    struct Task bare = { 0, &not_a_record };
    char small[16];
    ULONG i;

    memset(&record, 0, sizeof(record));
    record.guard = 0x600dcafe;

    /* A task without an ETask has no record and takes none. */
    {
        struct TaskRefusal r = { TRK_MEMORY, 0, 0, 0, 16, 0, "" };

        refusal_Note(&bare, &r);
        refusal_Note(NULL, &r);
        assert(refusal_Read(&bare, out, 4, FALSE) == 0);
        assert(not_a_record.iet_RefusalCount == 0);
    }

    /* A program that retries with smaller sizes is refused once: the first
       size is kept and the retries are counted. */
    note(TRK_MEMORY, 0, TRF_IMPOSSIBLE, 0x800010, MEMF_31BIT, NULL);
    note(TRK_MEMORY, 0, TRF_IMPOSSIBLE, 0x400010, MEMF_31BIT, NULL);
    note(TRK_MEMORY, 0, TRF_IMPOSSIBLE, 0x200010, MEMF_31BIT, NULL);
    assert(refusal_Read(&task, out, 4, FALSE) == 1);
    assert(out[0].tr_Arg1 == 0x800010 && out[0].tr_Repeat == 2);
    assert(!strcmp(text(&out[0]),
        "it asked for 8 MB of memory below 2 GB (MEMF_31BIT), and this machine has no memory there (asked 3 times)"));

    /* Other attributes are another refusal. */
    note(TRK_MEMORY, 0, 0, 300, 0, NULL);
    assert(refusal_Read(&task, out, 4, FALSE) == 2 && out[1].tr_Repeat == 0);
    assert(!strcmp(text(&out[1]), "it asked for 300 bytes of memory, and that much was not free"));

    /* Libraries fold by name and version only. */
    note(TRK_LIBRARY, 0, 0, 19, 0, "muimaster.library");
    note(TRK_LIBRARY, 0, 0, 19, 0, "muimaster.library");
    note(TRK_LIBRARY, 0, 0, 99, 50, "intuition.library");
    assert(refusal_Read(&task, out, 4, FALSE) == 4);
    assert(out[2].tr_Repeat == 1 && out[3].tr_Repeat == 0);
    assert(!strcmp(text(&out[2]), "it asked for \"muimaster.library\" version 19 or later, which could not be opened"));
    assert(!strcmp(text(&out[3]), "it asked for \"intuition.library\" version 99 or later, and version 50 is installed"));

    /* The record keeps the newest four, oldest first, and a short buffer
       still learns how many there are. */
    note(TRK_DEVICE, (UWORD)(WORD)-1, 0, 2, 0, "ahi.device");
    assert(refusal_Read(&task, out, 2, FALSE) == 4);
    assert(refusal_Read(&task, out, 6, FALSE) == 4);
    assert(out[0].tr_Kind == TRK_MEMORY && out[0].tr_Arg1 == 300);
    assert(out[3].tr_Kind == TRK_DEVICE);
    assert(!strcmp(text(&out[3]), "it could not open \"ahi.device\" unit 2 (error -1)"));

    /* Reading with clear empties it; the next refusal starts a new record. */
    assert(refusal_Read(&task, NULL, 0, TRUE) == 4);
    assert(refusal_Read(&task, out, 4, FALSE) == 0);
    note(TRK_LOAD, TRL_MACHINE, 0, 62, 183, NULL);
    note(TRK_LOAD, TRL_SYMBOL, 0, 0, 0, "a_symbol_with_a_name_much_longer_than_the_record_can_hold");
    assert(refusal_Read(&task, out, 4, TRUE) == 2);
    assert(!strcmp(text(&out[0]),
        "the file is a program for another processor (x86-64; this system runs AArch64)"));
    assert(strlen(out[1].tr_Name) == TASK_REFUSAL_NAME - 1);
    assert(!strcmp(text(&out[1]), "the file needs the symbol \"a_symbol_with_a_name_much_longer_than_t\", which nothing provides: it was not linked completely"));

    /* The loader's other reasons. */
    {
        struct TaskRefusal r = { TRK_LOAD, 0, TRL_TYPE, 0, 3, 1, "" };

        assert(!strcmp(text(&r), "the file is not an AROS program (ELF type 3): it was built for another operating system"));
        r.tr_Code = TRL_RELOCATION; r.tr_Arg1 = 311;
        assert(!strcmp(text(&r), "the file uses relocation type 311, which the loader of this system does not know"));
        r.tr_Code = TRL_CLASS; r.tr_Arg1 = 1; r.tr_Arg2 = 2;
        assert(!strcmp(text(&r), "the file is a 32-bit program and this system runs 64-bit programs"));
    }

    /* A buffer that is too small is cut, terminated, and the caller is told. */
    {
        struct TaskRefusal r = { TRK_MEMORY, 0, 0, 0, 2048, MEMF_24BITDMA, "" };
        ULONG length;

        memset(small, 'x', sizeof(small));
        length = DescribeTaskRefusal(&r, small, 8);
        assert(length >= 8 && small[7] == 0 && !strcmp(small, "it aske") && small[8] == 'x');
        assert(DescribeTaskRefusal(&r, NULL, 0) == length);
        assert(!strcmp(text(&r), "it asked for 2 KB of memory below 16 MB (MEMF_24BITDMA), and that much was not free"));
    }

    /* A refusal the task went on without is taken back out: the newest
       record of it goes and the others keep their order. Another version,
       or a name the task does not hold, changes nothing. */
    assert(refusal_Read(&task, NULL, 0, TRUE) <= 4);
    note(TRK_LIBRARY, 0, 0, 50, 0, "dos64.library");
    note(TRK_MEMORY, 0, 0, 300, 0, NULL);
    note(TRK_LIBRARY, 0, 0, 0, 0, "usergroup.library");
    note(TRK_LIBRARY, 0, TRF_HANDLED, 50, 0, "dos64.library");
    assert(refusal_Read(&task, out, 4, FALSE) == 2);
    assert(out[0].tr_Kind == TRK_MEMORY && !strcmp(out[1].tr_Name, "usergroup.library"));
    note(TRK_LIBRARY, 0, TRF_HANDLED, 51, 0, "usergroup.library");
    note(TRK_LIBRARY, 0, TRF_HANDLED, 50, 0, "never.library");
    assert(refusal_Read(&task, out, 4, FALSE) == 2);
    note(TRK_LIBRARY, 0, TRF_HANDLED, 0, 0, "usergroup.library");
    assert(refusal_Read(&task, out, 4, FALSE) == 1 && out[0].tr_Kind == TRK_MEMORY);
    note(TRK_MEMORY, 0, TRF_HANDLED, 1, 0, NULL);
    assert(refusal_Read(&task, out, 4, FALSE) == 0);
    note(TRK_LIBRARY, 0, TRF_HANDLED, 50, 0, "dos64.library");
    assert(refusal_Read(&task, out, 4, FALSE) == 0);

    /* The same in a record that is full and has wrapped round: of six, the
       last four are held; one from the middle goes, and the next refusal
       comes after the three that are left. */
    for (i = 0; i < 6; i++)
        note(TRK_LIBRARY, 0, 0, 10 + i, 0, "ring.library");
    note(TRK_LIBRARY, 0, TRF_HANDLED, 13, 0, "ring.library");
    assert(refusal_Read(&task, out, 4, FALSE) == 3);
    assert(out[0].tr_Arg1 == 12 && out[1].tr_Arg1 == 14 && out[2].tr_Arg1 == 15);
    note(TRK_LIBRARY, 0, 0, 16, 0, "ring.library");
    note(TRK_LIBRARY, 0, 0, 17, 0, "ring.library");
    assert(refusal_Read(&task, out, 4, FALSE) == 4);
    assert(out[0].tr_Arg1 == 14 && out[1].tr_Arg1 == 15 && out[2].tr_Arg1 == 16 && out[3].tr_Arg1 == 17);
    assert(record.guard == 0x600dcafe);

    for (i = 0; i < 40; i++)
        note(TRK_LIBRARY, 0, 0, i, 0, "x.library");
    assert(refusal_Read(&task, out, 4, FALSE) == 4 && out[3].tr_Arg1 == 39 && out[0].tr_Arg1 == 36);
    assert(record.guard == 0x600dcafe);

    puts("PASS");
    return 0;
}
