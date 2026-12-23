/*
    Copyright (C) 1995-2017, The AROS Development Team. All rights reserved.
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.

    Desc: Remove a task
*/

#include <exec/execbase.h>
#include <exec/tasks.h>
#include <aros/libcall.h>
#include <proto/exec.h>
#include <aros/symbolsets.h>

#include "etask.h"
#include "exec_intern.h"
#include "exec_util.h"
#include "exec_debug.h"

/*****************************************************************************

    NAME */

        AROS_LH1(void, RemTask,

/*  SYNOPSIS */
        AROS_LHA(struct Task *, task, A1),

/*  LOCATION */
        struct ExecBase *, SysBase, 48, Exec)

/*  FUNCTION
        Remove a task from the task lists. All memory in the tc_MemEntry list
        is freed and a reschedule is done. It's safe to call RemTask() outside
        Forbid() or Disable().

        This function is one way to get rid of the current task. The other way
        is to fall through the end of the entry point.

    INPUTS
        task - Task to be removed. NULL means current task.

    RESULT

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        AddTask()

    INTERNALS

******************************************************************************/
{
    AROS_LIBFUNC_INIT

    struct MemList *mb, *mbnext;
    struct ETask *et;
    struct Task *suicide = GET_THIS_TASK;

    /* A value of NULL means current task */
    if (task == NULL)
        task = suicide;

    DREMTASK("RemTask (0x%p (\"%s\"))", task, task->tc_Node.ln_Name);

    /* Don't let any other task interfere with us at the moment */
    Forbid();

    /* Dont try to kill a dying task .. */
    if ((task->tc_State != TS_INVALID) &&
        (task->tc_State != TS_TOMBSTONED) &&
        (task->tc_State != TS_REMOVED))
    {
#if defined(__AROSEXEC_SMP__)
        /* Stop publishing the task before its context/ETask can disappear. */
        Exec_RetireTask(task, SysBase);
#endif
        /*
         * The task is being removed.
         * This is an important signal for Alert() which will not attempt to use
         * the context which is being deleted, for example.
         */

        if (suicide == task)
        {
            DREMTASK("Removing itself");
            task->tc_State = TS_REMOVED;
#if defined(EXEC_REMTASK_NEEDSSWITCH)
            // make the scheduler detach us...
            krnSysCallSwitch();
#endif
        }
        else
        {
            /*
             * Remove() here, before freeing the MemEntry list. Because
             * the MemEntry list might contain the task struct itself!
            */
#if !defined(EXEC_REMTASK_NEEDSSWITCH)
            task->tc_State = TS_REMOVED;
            Remove(&task->tc_Node);
#else
            krnSysCallReschedTask(task, TS_REMOVED);
#if defined(__AROSEXEC_SMP__)
            /*
             * If the task was running on another CPU it is still there,
             * marked, and only that CPU can take it off itself. Ask it to
             * reschedule, which is when it drops the task, and wait until
             * it has: it makes the task TS_INVALID once nothing of it is
             * in use there. Nothing of the task is freed before that, here
             * or by our caller.
             */
            if ((task->tc_Flags & TF_ETASK) && IntETask(task->tc_UnionETask.tc_ETask)->iet_Evict)
            {
                ULONG mask[8] = { 0, 0, 0, 0, 0, 0, 0, 0 }; // CPU mask large enough for 256 CPUs...
                ULONG spins = 0;

                DREMTASK("Running on CPU %u, waiting for it to let go",
                         (unsigned)IntETask(task->tc_UnionETask.tc_ETask)->iet_CpuNumber);

                KrnGetCPUMask(IntETask(task->tc_UnionETask.tc_ETask)->iet_CpuNumber, (void *)mask);
                KrnScheduleCPU((void *)mask);

                while (__atomic_load_n(&task->tc_State, __ATOMIC_ACQUIRE) != TS_INVALID)
                {
                    /*
                     * The request is not lost, but the CPU acts on it only
                     * when it returns to the task; ask again now and then
                     * in case it was busy elsewhere.
                     */
                    if ((++spins & 0xFFFFF) == 0)
                        KrnScheduleCPU((void *)mask);
                }
            }
#endif
#endif
        }

#if defined(__AROSEXEC_SMP__)
        /*
         * A CPU that woke this task can still be looking at it, and send a
         * call for it. Wait until it is done, then drop the Signal() calls
         * queued for the task on any CPU, before any of its memory is freed.
         */
        WaitWakers(task);
        CancelSignalIPIs(task);
#if defined(EXEC_EXTERNAL_EXIT_FENCE)
        /*
         * The task is off every run list and no CPU runs it. A CPU that
         * switched it out a moment ago can still be between its switch and
         * its dispatch, with the task's frame in hand; the port waits for
         * that to be over before the context goes.
         */
        if (task != suicide && !EXEC_EXTERNAL_EXIT_FENCE(task))
        {
            bug("[Exec] external task retirement could not quiesce task=%p\n", task);
            for (;;) __asm__ volatile("yield" ::: "memory");
        }
#endif
#endif

        /* Delete context */
        et = GetETask(task);
#if defined(__AROSEXEC_SMP__)
        if (suicide == task)
        {
            /*
             * The task goes on running here until KrnDispatch() below, and
             * its TLS anchor (TPIDRRO_EL0 on AArch64) and the frame the
             * kernel traps into are in this context. Freed now, another CPU
             * reuses the memory at once and the next SVC of this task reads
             * garbage. The service task deletes it once the kernel has
             * marked the task TS_INVALID. A removed task takes no more
             * exceptions, so tc_ExceptData carries the context there.
             */
            task->tc_Flags &= ~TF_EXCEPT;
            task->tc_ExceptCode = NULL;
            task->tc_ExceptData = et != NULL ? et->et_RegFrame : NULL;
        }
#endif
        if (et != NULL)
        {
#if defined(__AROSEXEC_SMP__)
            // We must cache the CPU number here for the Exec Service Task...
            task->tc_UserData = (APTR)IntETask(et)->iet_CpuNumber;
            if (suicide != task)
#endif
            KrnDeleteContext(et->et_RegFrame);
        }

        /* Uninitialize ETask structure */
        DREMTASK("Cleaning up ETask et=%p", et);
        CleanupETask(task);

        /* Freeing itself? */
        if (suicide == task)
        {
            /*
             * Send task to task cleaner to clean up memory. This avoids ripping
             * memory from underneath a running Task. Message is basically a
             * Node, so we use our task's tc_Node as a message. We use
             * InternalPutMsg() because it won't change ln_Type. Just in case...
             */
            DREMTASK("Sending to Exec service task");
            InternalPutMsg(PrivExecBase(SysBase)->ServicePort,
                (struct Message *)task, SysBase);

            DREMTASK("Disabling interrupts");
            /* Changing the task lists always needs a Disable(). */
            Disable();

            DREMTASK("And multitasking..");
            /*
             * We don't know how many levels of Forbid()
             * are already pending, so use a default value.
            */
            TDNESTCOUNT_SET(-1);

            /*
             * Force rescheduling.
             * Note #1: We dont want to preseve the task context so use Dispatch, not Switch.
             * Note #2: We will never return from the dispatch to "ThisTask"
            */

            DREMTASK("Switching away..");
#if defined(__AROSEXEC_SMP__)
            /*
             * It stays TS_TOMBSTONED: the service task frees its stack as
             * soon as it reads TS_INVALID, perhaps on another CPU, and this
             * call still uses that stack. The kernel marks it TS_INVALID once
             * the task has left it (SC_DISPATCH, rom/kernel/kernel_intr.c).
             */
#else
            /* It is  no longer a valid task.. */
            task->tc_State = TS_INVALID;
#endif
            KrnDispatch();
        }
        else
        {
            /*
             * Free all memory in the tc_MemEntry list.
             * We do this here because it's unsafe to send it to the service task:
             * by the time the service task processes it, the task structure may
             * have been freed following the return of this function.
             *
             * The list header may itself live in one of these MemLists, so
             * detach the chain first rather than walking with RemHead.
             */
            task->tc_MemEntry.lh_TailPred->ln_Succ = NULL;
            for (mb = (struct MemList *)task->tc_MemEntry.lh_Head; mb; mb = mbnext)
            {
                mbnext = (struct MemList *)mb->ml_Node.ln_Succ;
                FreeEntry(mb);
            }
        }
    }

    /* All done. */
    Permit();

    DREMTASK("Success");

    AROS_LIBFUNC_EXIT
}
