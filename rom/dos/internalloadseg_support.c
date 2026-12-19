/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
*/

#include <aros/config.h>
#include <libraries/debug.h>
#include <proto/debug.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/kernel.h>
#include <resources/kernel.h>
#include <proto/task.h>
#include <resources/task_refusal.h>

#include "dos_intern.h"
#include "internalloadseg.h"

void ils_Refuse(UWORD code, IPTR arg1, IPTR arg2, CONST_STRPTR name)
{
    APTR TaskResBase = OpenResource("task.resource");
    struct TaskRefusal refusal;
    ULONG i = 0;

    if (!TaskResBase || ((struct Library *)TaskResBase)->lib_Version < 3)
        return;

    refusal.tr_Kind = TRK_LOAD;
    refusal.tr_Repeat = 0;
    refusal.tr_Code = code;
    refusal.tr_Flags = 0;
    refusal.tr_Arg1 = arg1;
    refusal.tr_Arg2 = arg2;
    if (name)
        for (; i < TASK_REFUSAL_NAME - 1 && name[i]; i++)
            refusal.tr_Name[i] = name[i];
    for (; i < TASK_REFUSAL_NAME; i++)
        refusal.tr_Name[i] = 0;
    NoteTaskRefusal(&refusal);
}

static char *getname(BPTR file, char **bufferp, struct DosLibrary *DOSBase)
{
    /* Some applications pass a non-filehandle to
     * Dos/InternalLoadSeg, so don't try to register
     * the hunks if this is not a real FileHandle
     *
     * A real-life example of this is C:AddDataTypes
     * from AmigaOS 3.9
     */
    if (DOSBase && ISFILEHANDLE(file)) {
        char *buffer = AllocMem(512, MEMF_ANY);
        if (buffer) {
            *bufferp = buffer;
            if (NameFromFH(file, buffer, 512)) {
                char *nameptr = buffer;
                /* gdb support needs full paths */
#if !AROS_MODULES_DEBUG
                /* First, go through the name, till end of the string */
                while(*nameptr++);
                /* Now, go back until either ":" or "/" is found */
                while(nameptr > buffer && nameptr[-1] != ':' && nameptr[-1] != '/')
                    nameptr--;
#endif
                return nameptr;
            }
        }
    }
    return "unknown";
}

void register_elf(BPTR file, BPTR hunks, struct elfheader *eh, struct sheader *sh, struct DosLibrary *DOSBase)
{
    if (DOSBase)
    {
        struct KernelBase *KernelBase = OpenResource("kernel.resource");
        BOOL issuper = (KernelBase && KrnIsSuper());
        struct Node *segnode = AllocVec(sizeof(struct Node), MEMF_CLEAR);
        if (segnode)
        {
            segnode->ln_Name = (char *)hunks;
            segnode->ln_Type = SEGTYPE_ELF;

            if (issuper)
                Forbid();
            else
                ObtainSemaphore(&IDosBase(DOSBase)->segsem);
            AddTail(&IDosBase(DOSBase)->segdata, segnode);
            if (issuper)
                Permit();
            else
                ReleaseSemaphore(&IDosBase(DOSBase)->segsem);

            if (DebugBase && !issuper)
            {
                char *buffer = NULL;
                char *nameptr = getname(file, &buffer, DOSBase);
                struct ELF_DebugInfo dbg = {eh, sh};
                RegisterModule(nameptr, hunks, DEBUG_ELF, &dbg);
                FreeMem(buffer, 512);
            }
        }
    }
}

#undef DebugBase
/* DOSBase is NULL if called by m68k RDB filesystem loader.
 * No DosBase = Open debug.library manually, this enables
 * us to have RDB segments in debug.library list.
 */
void register_hunk(BPTR file, BPTR hunks, APTR header, const struct HunkRelocList *relocs,
                   struct DosLibrary *DOSBase, APTR image, ULONG imagesize)
{
    struct Library *DebugBase;
    struct KernelBase *KernelBase = OpenResource("kernel.resource");
    BOOL issuper = (KernelBase && KrnIsSuper());
    if (DOSBase)
    {
#ifndef __mc68000
        BOOL kept = relocs && !relocs->lost;
        ULONG ng = kept ? relocs->ngroups : 0, no = kept ? relocs->noffsets : 0;
        ULONG nm = relocs ? relocs->nmem : 0;
        UQUAD bytes = sizeof(struct HunkSegNode) + (UQUAD)ng * sizeof(struct HunkRelocGroup)
                    + ((UQUAD)no + nm) * sizeof(ULONG);
        struct HunkSegNode *hsn = bytes <= (~(IPTR)0 >> 1) ? AllocVec((IPTR)bytes, MEMF_CLEAR) : NULL;
#else
        struct HunkSegNode *hsn = AllocVec(sizeof(struct HunkSegNode), MEMF_CLEAR);
#endif
        struct Node *segnode = hsn ? &hsn->hsn_Node : NULL;
        if (segnode)
        {
            segnode->ln_Name = (char *)hunks;
            segnode->ln_Type = SEGTYPE_HUNK;
            hsn->hsn_Image     = image;
            hsn->hsn_ImageSize = imagesize;
            image = NULL;                    /* ownership transferred          */
#ifndef __mc68000
            {
                struct HunkRelocGroup *g = (struct HunkRelocGroup *)(hsn + 1);
                ULONG *off = (ULONG *)(g + ng), k = 0, i;

                hsn->hsn_Relocs.hrt_Groups = kept ? ng : ~(ULONG)0;
                hsn->hsn_Relocs.hrt_Group  = g;
                for (i = 0; i < ng; i++)
                {
                    g[i] = relocs->groups[i];
                    g[i].hrg_Offsets = off + k;
                    CopyMem(relocs->offsets + k, off + k, g[i].hrg_Count * sizeof(ULONG));
                    k += g[i].hrg_Count;
                }
                if (nm)
                {
                    CopyMem(relocs->memreq, off + no, nm * sizeof(ULONG));
                    hsn->hsn_Memory.hmt_Count = nm;
                    hsn->hsn_Memory.hmt_Requirements = off + no;
                }
            }
#endif

            if (issuper)
                Forbid();
            else
                ObtainSemaphore(&IDosBase(DOSBase)->segsem);
            AddTail(&IDosBase(DOSBase)->segdata, segnode);
            if (issuper)
                Permit();
            else
                ReleaseSemaphore(&IDosBase(DOSBase)->segsem);
        }
        DebugBase = IDosBase(DOSBase)->debugBase;
    }
    else
        DebugBase = OpenLibrary("debug.library", 0);
    if (DebugBase && !issuper)
    {
        char *buffer = NULL;
        char *nameptr = getname(file, &buffer, DOSBase);
        struct HUNK_DebugInfo dbg = { header };
        RegisterModule(nameptr, hunks, DEBUG_HUNK, &dbg);
        FreeMem(buffer, 512);
    }
    if (!DOSBase)
        CloseLibrary(DebugBase);
    if (image)
        FreeVec(image);          /* not registered: nothing took ownership */
}

#if defined(DOCACHECLEAR)
void ils_ClearCache(APTR address, IPTR length, ULONG caches)
{
    CacheClearE(address, length, caches);
}
#endif
