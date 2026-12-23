/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL) Version 1.1.
 *
 * taskstorm SECONDS WORKERS [MESSAGE|FAMILY]: short tasks that wait once, are woken by
 * another CPU and end at once. The CPU a task was switched away from can still be in
 * its dispatcher when the task ends elsewhere; a kernel that then goes on with
 * the task runs it twice and stops (core_Dispatch, kernel_scheduler.c). The CPU
 * that woke the task can still be in Signal(), looking at a task that is gone
 * (RemTask, rom/exec/signal.c). With MESSAGE the task is sent a message, takes
 * it without waiting and ends, which can be before PutMsg() signals it. With
 * FAMILY the task that wakes it is its parent and ends at the same time: each
 * of the two changes the list the other one is on (Exec_CleanupETask).
 *
 * Run it with fewer workers than CPUs too: a CPU goes on with its last task
 * only when it has nothing else to run. */
#include <dos/dos.h>
#include <exec/tasks.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <proto/alib.h>
#include <stdlib.h>
#include <string.h>

#define MAX_WORKERS 64
struct Call { struct Task *worker, *child; ULONG ready, done; struct MsgPort port; struct Message message; };
static volatile LONG stop, running;
static LONG messages, family;
static volatile ULONG counts[MAX_WORKERS], failed;

static void port_init(struct MsgPort *port, struct Task *owner)
{
    memset(port, 0, sizeof(*port));
    port->mp_Node.ln_Type = NT_MSGPORT;
    port->mp_Flags = PA_SIGNAL;
    port->mp_SigBit = SIGB_SINGLE;
    port->mp_SigTask = owner;
    NewList(&port->mp_MsgList);
}

static void child(struct Call *call)
{
    call->child = FindTask(NULL);
    SetSignal(0, SIGF_SINGLE);
    if (messages) {
        port_init(&call->port, call->child);
        Signal(call->worker, call->ready);
        while (!GetMsg(&call->port)) ;
    } else {
        Signal(call->worker, call->ready);
        Wait(SIGF_SINGLE);
    }
    /* The last use of the call, then straight to RemTask() */
    if (!family)
        Signal(call->worker, call->done);
}

/* Starts the child, wakes it and ends with it */
static void parent(struct Call *call)
{
    struct Task *worker = call->worker, *mine;
    ULONG done = call->done;

    call->worker = FindTask(NULL);
    SetSignal(0, call->ready);
    if (NewCreateTask(TASKTAG_NAME, "storm child", TASKTAG_PC, child, TASKTAG_ARG1, call,
            TASKTAG_STACKSIZE, 32768, TASKTAG_AFFINITY, TASKAFFINITY_ANY, TAG_DONE)) {
        Wait(call->ready);
        mine = call->child;
        call->worker = worker;
        Signal(mine, SIGF_SINGLE);
    } else {
        __atomic_add_fetch(&failed, 1, __ATOMIC_RELAXED);
        call->worker = worker;
    }
    Signal(worker, done);
}

static void worker(IPTR index)
{
    struct Call call;
    call.worker = FindTask(NULL);
    call.ready = 1UL << AllocSignal(-1);
    call.done = 1UL << AllocSignal(-1);
    while (!stop) {
        SetSignal(0, call.ready | call.done);
        if (!NewCreateTask(TASKTAG_NAME, family ? "storm parent" : "storm child",
                TASKTAG_PC, family ? parent : child, TASKTAG_ARG1, &call,
                TASKTAG_STACKSIZE, 32768, TASKTAG_AFFINITY, TASKAFFINITY_ANY, TAG_DONE)) {
            __atomic_add_fetch(&failed, 1, __ATOMIC_RELAXED);
            break;
        }
        if (!family)
            Wait(call.ready);
        if (family)
            ;
        else if (messages) {
            memset(&call.message, 0, sizeof(call.message));
            call.message.mn_Length = sizeof(call.message);
            PutMsg(&call.port, &call.message);
        } else
            Signal(call.child, SIGF_SINGLE);
        Wait(call.done);
        counts[index]++;
    }
    __atomic_sub_fetch(&running, 1, __ATOMIC_ACQ_REL);
}

int main(int argc, char **argv)
{
    ULONG seconds = argc > 1 ? atoi(argv[1]) : 10, workers = argc > 2 ? atoi(argv[2]) : 8, total = 0, last = 0;
    ULONG i, s;

    if (!seconds || !workers || workers > MAX_WORKERS)
        return RETURN_ERROR;
    messages = argc > 3 && (argv[3][0] | 32) == 'm';
    family = argc > 3 && (argv[3][0] | 32) == 'f';
    running = workers;
    for (i = 0; i < workers; i++)
        if (!NewCreateTask(TASKTAG_NAME, "storm worker", TASKTAG_PC, worker, TASKTAG_ARG1, i,
                TASKTAG_STACKSIZE, 65536, TASKTAG_AFFINITY, TASKAFFINITY_ANY, TAG_DONE)) {
            Printf("no worker\n");
            __atomic_sub_fetch(&running, 1, __ATOMIC_ACQ_REL);
        }
    for (s = 0; s < seconds; s++) {
        Delay(50);
        for (total = 0, i = 0; i < workers; i++) total += counts[i];
        Printf("%lu s: %lu tasks (+%lu)\n", (IPTR)(s + 1), (IPTR)total, (IPTR)(total - last));
        Flush(Output());
        last = total;
    }
    stop = 1;
    /* The workers run this program's code: it stays until they are gone */
    for (i = 0; i < 100 && running; i++) Delay(5);
    Delay(10);
    Printf("storm %s: %lu tasks, %lu not created, %ld workers left\n",
        (IPTR)(running || failed ? "FAIL" : "PASS"), (IPTR)total, (IPTR)failed, (IPTR)running);
    while (running) Delay(50);
    return failed ? RETURN_FAIL : RETURN_OK;
}
