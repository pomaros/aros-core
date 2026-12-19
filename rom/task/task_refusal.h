/* Copyright (C) 2026 John KNIPPER <code@jkn.me>.
 * SPDX-License-Identifier: APL-1.1
 */
#ifndef RESOURCES_TASK_REFUSAL_H
#define RESOURCES_TASK_REFUSAL_H
#include <exec/types.h>

/* What the system last refused to a task.
 *
 * Each task keeps its last TASK_REFUSAL_COUNT refusals. Whoever started a
 * program reads them when the program ends in failure and tells the user,
 * so that a program which gives up without a word is still explained.
 * Only refusals that usually decide a start are recorded: memory, libraries,
 * devices and the program loader. A file that is not found is not one.
 *
 * A record belongs to the task that was refused. It is written and read by
 * that task only: NoteTaskRefusal() and ReadTaskRefusals() act on the caller.
 *
 * Code that tries for something optional and has a way on without it says so
 * (TRF_HANDLED), or a program that later fails for a reason of its own is
 * said to have lacked it: the C library does for the libraries it can do
 * without.
 */

enum TaskRefusalKind {
    TRK_MEMORY = 1,     /* the AllocMem family returned NULL                 */
    TRK_LIBRARY,        /* OpenLibrary returned NULL                         */
    TRK_DEVICE,         /* OpenDevice failed                                 */
    TRK_LOAD            /* LoadSeg refused a file it recognised as a program */
};

/* tr_Code of a TRK_LOAD refusal */
enum TaskRefusalLoad {
    TRL_DAMAGED = 1,    /* inconsistent file, no more precise reason         */
    TRL_CLASS,          /* tr_Arg1: ELF class of the file, tr_Arg2: wanted   */
    TRL_ENDIAN,         /* tr_Arg1: ELF data encoding, tr_Arg2: wanted       */
    TRL_MACHINE,        /* tr_Arg1: ELF machine of the file, tr_Arg2: wanted */
    TRL_TYPE,           /* tr_Arg1: ELF type, not a relocatable AROS program */
    TRL_SYMBOL,         /* tr_Name: a symbol nothing defines                 */
    TRL_RELOCATION      /* tr_Arg1: a relocation type the loader lacks       */
};

/* tr_Flags */
#define TRF_IMPOSSIBLE  1UL /* this machine can never grant it, whatever is free */
#define TRF_HANDLED     2UL /* NoteTaskRefusal() only: the caller asked for
                               something it can do without, and went on
                               without it. Nothing is recorded; the same
                               refusal, if the task holds it, is forgotten. */

#define TASK_REFUSAL_NAME   40
#define TASK_REFUSAL_COUNT  4

struct TaskRefusal {
    UBYTE tr_Kind;      /* TRK_*                                             */
    UBYTE tr_Repeat;    /* the same refusal again, this many more times      */
    UWORD tr_Code;      /* TRK_LOAD: TRL_*; TRK_DEVICE: io_Error; else 0     */
    ULONG tr_Flags;     /* TRF_*                                             */
    IPTR  tr_Arg1;      /* MEMORY: bytes asked (the first time);
                           LIBRARY: version asked; DEVICE: unit              */
    IPTR  tr_Arg2;      /* MEMORY: MEMF_ requirements;
                           LIBRARY: version present, 0 when there is none    */
    char  tr_Name[TASK_REFUSAL_NAME]; /* library, device or symbol, cut short */
};

/* ReadTaskRefusals() flags */
#define TRRF_CLEAR      1UL /* forget the record after reading it */

#endif
