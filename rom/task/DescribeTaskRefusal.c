/* Copyright (C) 2026 John KNIPPER <code@jkn.me>.
 * SPDX-License-Identifier: APL-1.1
 */
#include <exec/memory.h>
#include <proto/exec.h>
#include "task_intern.h"

struct describe
{
    STRPTR  buffer;
    ULONG   size;
    ULONG   length;     /* what the whole text needs, without the NUL */
};

static void put(struct describe *d, const char *text)
{
    for (; *text; text++, d->length++)
        if (d->length + 1 < d->size)
            d->buffer[d->length] = *text;
}

static void put_number(struct describe *d, UQUAD value)
{
    char digits[24];
    ULONG i = sizeof(digits);

    digits[--i] = 0;
    do
    {
        digits[--i] = '0' + (char)(value % 10);
        value /= 10;
    } while (value);
    put(d, &digits[i]);
}

static void put_signed(struct describe *d, LONG value)
{
    if (value < 0)
    {
        put(d, "-");
        put_number(d, (UQUAD)(-(QUAD)value));
    }
    else
        put_number(d, (UQUAD)value);
}

static void put_hex(struct describe *d, ULONG value)
{
    static const char hex[] = "0123456789abcdef";
    char digits[11];
    ULONG i = sizeof(digits);

    digits[--i] = 0;
    do
    {
        digits[--i] = hex[value & 15];
        value >>= 4;
    } while (value);
    digits[--i] = 'x';
    digits[--i] = '0';
    put(d, &digits[i]);
}

static void put_name(struct describe *d, const struct TaskRefusal *refusal)
{
    char name[TASK_REFUSAL_NAME + 1];
    ULONG i;

    for (i = 0; i < TASK_REFUSAL_NAME && refusal->tr_Name[i]; i++)
        name[i] = refusal->tr_Name[i];
    name[i] = 0;
    put(d, "\"");
    put(d, name);
    put(d, "\"");
}

/* ELF e_machine values a user is likely to meet. */
static void put_machine(struct describe *d, IPTR machine)
{
    switch (machine)
    {
        case 3:   put(d, "x86, 32-bit"); break;
        case 4:   put(d, "68k"); break;
        case 20:  put(d, "PowerPC"); break;
        case 40:  put(d, "ARM, 32-bit"); break;
        case 62:  put(d, "x86-64"); break;
        case 183: put(d, "AArch64"); break;
        case 243: put(d, "RISC-V"); break;
        default:  put(d, "ELF machine "); put_number(d, machine); break;
    }
}

static void describe_memory(struct describe *d, const struct TaskRefusal *refusal)
{
    ULONG wanted = (ULONG)refusal->tr_Arg2;
    BOOL placed = TRUE;

    /* A size a user can read: the caller's few bytes of bookkeeping on top
       of a round figure say nothing to him. */
    put(d, "it asked for ");
    if (refusal->tr_Arg1 >= 0x100000)
    {
        put_number(d, (refusal->tr_Arg1 + 0x80000) >> 20);
        put(d, " MB");
    }
    else if (refusal->tr_Arg1 >= 0x400)
    {
        put_number(d, (refusal->tr_Arg1 + 0x200) >> 10);
        put(d, " KB");
    }
    else
    {
        put_number(d, refusal->tr_Arg1);
        put(d, " bytes");
    }
    put(d, " of memory");
    if (wanted & MEMF_24BITDMA)
        put(d, " below 16 MB (MEMF_24BITDMA)");
#ifdef MEMF_31BIT
    else if (wanted & MEMF_31BIT)
        put(d, " below 2 GB (MEMF_31BIT)");
#endif
    else if (wanted & MEMF_CHIP)
        put(d, " of the chip kind (MEMF_CHIP)");
    else
        placed = FALSE;

    if (refusal->tr_Flags & TRF_IMPOSSIBLE)
    {
        if (placed)
            put(d, ", and this machine has no memory there");
        else
        {
            put(d, " with the attributes ");
            put_hex(d, wanted);
            put(d, ", and this machine has no such memory");
        }
    }
    else
        put(d, ", and that much was not free");

    if (refusal->tr_Repeat)
    {
        put(d, " (asked ");
        put_number(d, (UQUAD)refusal->tr_Repeat + 1);
        put(d, " times)");
    }
}

static void describe_load(struct describe *d, const struct TaskRefusal *refusal)
{
    switch (refusal->tr_Code)
    {
        case TRL_CLASS:
            put(d, "the file is a ");
            put(d, refusal->tr_Arg1 == 1 ? "32" : refusal->tr_Arg1 == 2 ? "64" : "?");
            put(d, "-bit program and this system runs ");
            put(d, refusal->tr_Arg2 == 1 ? "32" : "64");
            put(d, "-bit programs");
            break;
        case TRL_ENDIAN:
            put(d, "the file is a program for a processor with the other byte order");
            break;
        case TRL_MACHINE:
            put(d, "the file is a program for another processor (");
            put_machine(d, refusal->tr_Arg1);
            put(d, "; this system runs ");
            put_machine(d, refusal->tr_Arg2);
            put(d, ")");
            break;
        case TRL_TYPE:
            put(d, "the file is not an AROS program (ELF type ");
            put_number(d, refusal->tr_Arg1);
            put(d, "): it was built for another operating system");
            break;
        case TRL_SYMBOL:
            put(d, "the file needs the symbol ");
            put_name(d, refusal);
            put(d, ", which nothing provides: it was not linked completely");
            break;
        case TRL_RELOCATION:
            put(d, "the file uses relocation type ");
            put_number(d, refusal->tr_Arg1);
            put(d, ", which the loader of this system does not know");
            break;
        default:
            put(d, "the file is damaged, or was built in a way the loader of this system does not understand");
            break;
    }
}

/*****************************************************************************

    NAME */
#include <proto/task.h>

        AROS_LH3(ULONG, DescribeTaskRefusal,

/*  SYNOPSIS */
        AROS_LHA(const struct TaskRefusal *, refusal, A0),
        AROS_LHA(STRPTR, buffer, A1),
        AROS_LHA(ULONG, size, D0),

/*  LOCATION */
        struct TaskResBase *, TaskResBase, 27, Task)

/*  FUNCTION
        Writes one refusal as a sentence for the user, without a capital and
        without a final stop, so that a launcher can put the program name and
        its return code in front: "it asked for 8 MB of memory below 2 GB
        (MEMF_31BIT), and this machine has no memory there".

        Every launcher uses this function, so the user reads the same words in
        the Shell, in a requester and in C:Why.

    INPUTS
        refusal - an entry read with ReadTaskRefusals().
        buffer  - receives the text, always NUL-terminated when size is not 0.
        size    - size of the buffer in bytes.

    RESULT
        The length of the whole text. A result of size or more means the text
        in the buffer was cut.

    SEE ALSO
        ReadTaskRefusals()

******************************************************************************/
{
    AROS_LIBFUNC_INIT

    struct describe d = { buffer, buffer ? size : 0, 0 };

    if (!refusal)
        return 0;

    switch (refusal->tr_Kind)
    {
        case TRK_MEMORY:
            describe_memory(&d, refusal);
            break;
        case TRK_LIBRARY:
            put(&d, "it asked for ");
            put_name(&d, refusal);
            if (refusal->tr_Arg1)
            {
                put(&d, " version ");
                put_number(&d, refusal->tr_Arg1);
                put(&d, " or later");
            }
            if (refusal->tr_Arg2)
            {
                put(&d, ", and version ");
                put_number(&d, refusal->tr_Arg2);
                put(&d, " is installed");
            }
            else
                put(&d, ", which could not be opened");
            break;
        case TRK_DEVICE:
            put(&d, "it could not open ");
            put_name(&d, refusal);
            put(&d, " unit ");
            put_number(&d, refusal->tr_Arg1);
            put(&d, " (error ");
            put_signed(&d, (WORD)refusal->tr_Code);
            put(&d, ")");
            break;
        case TRK_LOAD:
            describe_load(&d, refusal);
            break;
        default:
            put(&d, "the system refused a request of an unknown kind");
            break;
    }

    if (d.size)
        d.buffer[d.length < d.size ? d.length : d.size - 1] = 0;

    return d.length;

    AROS_LIBFUNC_EXIT
}
