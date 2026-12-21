/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>. Distributed under the AROS Public License 1.1.

    Desc: List tasks with their CPU and affinity mask, or set the mask of the
          matching tasks (like taskset).

    TaskAffinity LIST
    TaskAffinity NAME pattern | ID n | TREE n  CPUS 4-7 | 0,2 | any
    TaskAffinity ID n CHILDREN CPUS 4-7 | any | own

    TREE n matches task n and its descendants. CHILDREN sets the CPUs the
    tasks that the matching tasks start from now on run on, leaving their
    own (SetTaskChildAffinity); "own" goes back to the task's own mask.
    A changed mask takes effect at the task's next dispatch; a running task
    outside its new mask leaves its CPU at its next system call.
*/
#include <exec/tasks.h>
#include <exec/execbase.h>
#include <dos/dos.h>
#include <resources/task.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/task.h>
#include <proto/kernel.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

const char version[] = "$VER: TaskAffinity 1.1 (21.12.2026)";
APTR KernelBase;
APTR TaskResBase;

#define MAXT 512
struct row { struct Task *t; ULONG id, parent; ULONG mask; IPTR cpu; BYTE pri; UBYTE state; char name[48]; };
static struct row rows[MAXT];
static int nrows;

static ULONG parent_id(struct Task *t)
{
    struct ETask *et = GetETask(t);
    struct Task *p = et ? (struct Task *)et->et_Parent : NULL;
    return p ? GetETaskID(p) : 0;
}

static void snapshot(void)
{
    struct TaskList *tl = LockTaskList(LTF_ALL);
    struct Task *t;
    APTR m = KrnAllocCPUMask();
    int count = KrnGetCPUCount(), i;
    nrows = 0;
    while ((t = NextTaskEntry(tl, LTF_ALL)) != NULL && nrows < MAXT)
    {
        struct row *r = &rows[nrows++];
        struct TagItem tags[] = { { TaskTag_CPUAffinity, (IPTR)m }, { TaskTag_CPUNumber, (IPTR)&r->cpu }, { TAG_DONE, 0 } };
        r->t = t;
        r->id = GetETaskID(t);
        r->parent = parent_id(t);
        r->pri = t->tc_Node.ln_Pri;
        r->state = t->tc_State;
        r->cpu = (IPTR)-1;
        KrnClearCPUMask(m);
        QueryTaskTagList(t, tags);
        r->mask = 0;
        for (i = 0; i < count && i < 32; i++)
            if (KrnCPUInMask(i, m))
                r->mask |= 1U << i;
        strncpy(r->name, t->tc_Node.ln_Name ? t->tc_Node.ln_Name : "?", sizeof(r->name) - 1);
        r->name[sizeof(r->name) - 1] = 0;
    }
    UnLockTaskList(tl, LTF_ALL);
    KrnFreeCPUMask(m);
}

static int in_tree(int i, ULONG root)
{
    ULONG id = rows[i].id;
    int depth;
    for (depth = 0; depth < 64 && id; depth++)
    {
        int j;
        if (id == root)
            return 1;
        for (j = 0; j < nrows && rows[j].id != id; j++)
            ;
        if (j == nrows)
            return 0;
        id = rows[j].parent;
    }
    return 0;
}

static int parse_cpus(const char *s, ULONG *bits, int *any)
{
    *bits = 0; *any = 0;
    if ((s[0]=='a' || s[0]=='A')) { *any = 1; return 1; }
    while (*s)
    {
        char *e;
        long a = strtol(s, &e, 10), b;
        if (e == s || a < 0 || a > 31) return 0;
        b = a;
        if (*e == '-') { s = e + 1; b = strtol(s, &e, 10); if (e == s || b < a || b > 31) return 0; }
        for (; a <= b; a++) *bits |= 1U << a;
        s = e;
        if (*s == ',') s++;
        else if (*s) return 0;
    }
    return *bits != 0;
}

int main(void)
{
    SIPTR args[6] = { 0 };
    struct RDArgs *rda = ReadArgs((CONST_STRPTR)"NAME/K,ID/K/N,TREE/K/N,CPUS/K,LIST/S,CHILDREN/S", args, NULL);
    char pat[256];
    int i, changed = 0, matched = 0;
    if (!rda) { PrintFault(IoErr(), (CONST_STRPTR)"TaskAffinity"); return RETURN_FAIL; }
    KernelBase = OpenResource((CONST_STRPTR)"kernel.resource");
    TaskResBase = OpenResource((CONST_STRPTR)"task.resource");
    if (!KernelBase || !TaskResBase) { FreeArgs(rda); return RETURN_FAIL; }
    if (args[5] && ((struct Library *)TaskResBase)->lib_Version < 4)
    {
        Printf((CONST_STRPTR)"CHILDREN needs task.resource 4\n");
        FreeArgs(rda);
        return RETURN_FAIL;
    }
    if (args[0] && ParsePatternNoCase((CONST_STRPTR)args[0], (STRPTR)pat, sizeof pat) < 0) { FreeArgs(rda); return RETURN_FAIL; }
    snapshot();
    for (i = 0; i < nrows; i++)
    {
        struct row *r = &rows[i];
        int match = (!args[0] || MatchPatternNoCase((CONST_STRPTR)pat, (STRPTR)r->name)) &&
            (!args[1] || r->id == *(ULONG *)args[1]) &&
            (!args[2] || in_tree(i, *(ULONG *)args[2]));
        if (!match)
            continue;
        matched++;
        if (args[3])
        {
            ULONG bits; int any, c, own = args[5] && !strcmp((const char *)args[3], "own");
            APTR m;
            if (!own && !parse_cpus((const char *)args[3], &bits, &any)) { Printf((CONST_STRPTR)"bad CPUS\n"); break; }
            if (own) any = 1;
            m = own ? NULL : any ? (APTR)TASKAFFINITY_ANY : KrnAllocCPUMask();
            if (!any)
            {
                KrnClearCPUMask(m);
                for (c = 0; c < 32; c++) if (bits & (1U << c)) KrnGetCPUMask(c, m);
            }
            /* The task may have gone since the snapshot: look it up again by ID under the lock. */
            {
                struct TaskList *tl = LockTaskList(LTF_ALL);
                struct Task *t;
                BOOL ok = FALSE;
                while ((t = NextTaskEntry(tl, LTF_ALL)) != NULL)
                    if (t == r->t && GetETaskID(t) == r->id) { ok = args[5] ? SetTaskChildAffinity(t, m) : SetTaskAffinity(t, m); break; }
                UnLockTaskList(tl, LTF_ALL);
                if (ok) changed++;
                Printf((CONST_STRPTR)"%s %lu %s\n", (IPTR)(ok ? "set" : "FAILED"), (IPTR)r->id, (IPTR)r->name);
            }
            if (!any) KrnFreeCPUMask(m);
        }
        else
        {
            char line[160];
            snprintf(line, sizeof line, "%-7lu parent %-7lu pri %4d state %u cpu %2ld mask %08lx %s\n",
                (unsigned long)r->id, (unsigned long)r->parent, (int)r->pri, (unsigned)r->state, (long)r->cpu, (unsigned long)r->mask, r->name);
            PutStr((CONST_STRPTR)line);
        }
    }
    if (args[3])
        Printf((CONST_STRPTR)"matched %ld changed %ld\n", (IPTR)matched, (IPTR)changed);
    FreeArgs(rda);
    return RETURN_OK;
}
