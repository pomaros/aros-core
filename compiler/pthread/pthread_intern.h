/* Copyright (C) 2026 John KNIPPER <code@jkn.me>.
 * Altered native shared-runtime errno ownership. */
/*
  Copyright (C) 2014 Szilard Biro
  Copyright (C) 2018 Harry Sintonen
  Copyright (C) 2019 Stefan "Bebbo" Franke - AmigaOS 3 port

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely, subject to the following restrictions:

  1. The origin of this software must not be misrepresented; you must not
     claim that you wrote the original software. If you use this software
     in a product, an acknowledgment in the product documentation would be
     appreciated but is not required.
  2. Altered source versions must be plainly marked as such, and must not be
     misrepresented as being the original software.
  3. This notice may not be removed or altered from any source distribution.
*/

#ifdef __MORPHOS__
#include <sys/time.h>
#endif
#include <dos/dostags.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/timer.h>
#ifdef __AROS__
#include <aros/symbolsets.h>
#define    TIMESPEC_TO_TIMEVAL(tv, ts) {    \
    (tv)->tv_sec = (ts)->tv_sec;        \
    (tv)->tv_usec = (ts)->tv_nsec / 1000; }
#elif !defined(__AMIGA__) || defined(__MORPHOS__)
#include <constructor.h>
#define StackSwapArgs PPCStackSwapArgs
#define NewStackSwap NewPPCStackSwap
#endif

#include <setjmp.h>
#include <string.h>
#include <stdio.h>
#include <signal.h>
#include <stdlib.h>

#include "pthread.h"
#ifdef __AROS__
#include <aros/crt_thread_context.h>
#endif
#include "debug.h"

#if defined(__AMIGA__) && !defined(__MORPHOS__)
#include <exec/execbase.h>
#include <inline/alib.h>
#define NEWLIST(a) NewList(a)

#include <stabs.h>

#ifndef IPTR
#define IPTR ULONG
#endif

#   define ForeachNode(l,n) \
    for (n=(void *)(((struct List *)(l))->lh_Head); \
        ((struct Node *)(n))->ln_Succ; \
        n=(void *)(((struct Node *)(n))->ln_Succ))

#define GET_THIS_TASK SysBase->ThisTask;

#else

#define GET_THIS_TASK FindTask(NULL)

#endif


#define SIGB_PARENT SIGBREAKB_CTRL_F
#define SIGF_PARENT (1 << SIGB_PARENT)
#define SIGB_COND_FALLBACK SIGBREAKB_CTRL_E
#define SIGF_COND_FALLBACK (1 << SIGB_COND_FALLBACK)
#define SIGB_TIMER_FALLBACK SIGBREAKB_CTRL_D
#define SIGF_TIMER_FALLBACK (1 << SIGB_TIMER_FALLBACK)

#define NAMELEN 32
#define PTHREAD_FIRST_THREAD_ID (1)
#define PTHREAD_BARRIER_FLAG (1UL << 31)

typedef struct
{
    struct MinNode node;
    struct Task *task;
    UBYTE sigbit;
    BOOL signalled;     /* taken off the list by a signal or broadcast */
} CondWaiter;

typedef struct
{
    void (*destructor)(void *);
    BOOL used;
} TLSKey;

typedef struct
{
    struct MinNode node;
    void (*routine)(void *);
    void *arg;
} CleanupHandler;

// ThreadInfo.ending: running its code, its destructors, or past them
#define THREAD_RUNNING 0
#define THREAD_DESTRUCTORS 1
#define THREAD_DESTRUCTED 2

typedef struct
{
    void *(*start)(void *);
    void *arg;
    struct Task *parent;
    struct Task *waiter;
    int finished;
    struct Task *task;
    void *ret;
    jmp_buf jmp;
    pthread_attr_t attr;
    void *tlsvalues[PTHREAD_KEYS_MAX];
    struct MinList cleanup;
    int cancelstate;
    int canceltype;
    int canceled;
    int detached;
    // how far the worker's end is (THREAD_*), the destructor it runs then
    // (key number plus one) and the pass over the keys
    int ending;
    int tlskey;
    int tlspass;
    // the program ends the worker (__pthread_TaskExit()): no destructors
    BOOL stopped;
    // the mutex of the condition wait that is acting on a cancellation
    pthread_mutex_t *condmutex;
#ifdef __AROS__
    struct CRTThreadContextSet ctxset;
    struct PThreadAdmission *admit;
    // until the worker's process is removed; NULL once the system does not
    // track it
    struct PThreadLife *life;
#endif
    // set by the program's exit when it parks this worker, and by the
    // worker itself once it is parked (ParkHandler)
    BOOL parking;
    ULONG parked;
    // the worker waits in __pthread_ExitHold(), its stack intact
    ULONG held;
} ThreadInfo;

#ifdef __AROS__
/*
 * A worker executes program code after it has told its joiner that it is
 * finished, and on another CPU the joiner runs meanwhile: the program may
 * end and its segment be unloaded before the worker is out of it. The
 * worker therefore holds sem for its whole life and hands the release to
 * task.resource, which performs it when the process is removed, from system
 * code. The program's segment goes only once every life is released.
 */
struct PThreadLife
{
    struct MinNode node;
    struct SignalSemaphore sem;
    BOOL tracked;       /* task.resource releases sem at the removal */
    BOOL leaked;        /* the worker was parked and never ends */
};

extern struct MinList thread_lives;
// free the lives whose processes are gone; returns how many are left that
// are not leaked. Call with thread_sem held.
ULONG ReapThreadLives(void);
// called by the worker: hold life->sem and register its release
BOOL TrackThreadLife(struct PThreadLife *life);
#endif

#ifdef __AROS__
/* Two references: worker publishes its result and drops its reference before
   signalling. Creator never reads a worker slot after creation is released. */
struct PThreadAdmission
{
    LONG refs;
    struct Task *creator;
    ULONG mask;
    LONG result;
};
#endif

extern ThreadInfo *threads[PTHREAD_THREADS_MAX];
extern pthread_t threads_used;
extern struct SignalSemaphore thread_sem;
extern TLSKey tlskeys[PTHREAD_KEYS_MAX];
extern struct SignalSemaphore tls_sem;
extern volatile BOOL __pthread_exiting;
#ifdef __AROS__
// how a worker ends outside its start function (__stdc_set_taskexit())
void __pthread_TaskExit(int returncode);
#endif
// a cancellation point: the program's exit holds the calling worker here
// and ends it later. Call it holding nothing another thread waits for.
void __pthread_ExitPoint(void);

/*
 * A condition or a read-write lock that its first user finds as the static
 * initializer or zero-filled memory left it is set up by that user. Its
 * state is kept in its own semaphore's ss_Link, in fields that are zero in
 * such an object and that Exec neither writes nor needs for a semaphore on
 * no list, as these are. The public types keep their size and layout that
 * way. The name of such a semaphore is not a string.
 *
 * ln_Name holds the state word of Exec's InitSemaphoreOnce(): 1 once the
 * semaphore is initialised. Exec's gate serialises the first users of every
 * copy of this static library, and is valid before __pthread_Init_Func().
 * Exec accepts the word wherever a ULONG may lie.
 *
 * ln_Succ, of a condition only, is PTHREAD_COND_READY once the waiter list
 * and the clock are valid as well. Only this mark makes a condition usable:
 * Exec publishes the state word before the list exists.
 *
 * Every copy of this library that can meet one of these objects has to keep
 * these marks. One that sets an object up without storing them, or that
 * judges a semaphore by its type instead, does not exclude a copy that reads
 * them, and the object is set up twice: binaries that share such objects are
 * linked with the same generation of this library.
 */
#define PTHREAD_COND_READY ((struct Node *)1)

// The state word is a ULONG that lies in a pointer: every access to it goes
// through a type that may alias the pointer, so that no compiler reorders
// the accesses.
typedef ULONG __mayalias _pthread_sem_state_t;

static inline _pthread_sem_state_t *_pthread_sem_state(struct SignalSemaphore *sem)
{
    return (_pthread_sem_state_t *)&sem->ss_Link.ln_Name;
}

static inline BOOL _pthread_sem_published(struct SignalSemaphore *sem)
{
    return __atomic_load_n(_pthread_sem_state(sem), __ATOMIC_ACQUIRE) == 1;
}

// The last step of an explicit initialisation, which no other task may see
// in progress: everything stored before is visible to whoever reads the 1.
// The memory may hold anything, and the word may be shorter than the pointer:
// the whole pointer is cleared first, as bytes.
static inline void _pthread_sem_publish(struct SignalSemaphore *sem)
{
    memset(&sem->ss_Link.ln_Name, 0, sizeof(sem->ss_Link.ln_Name));
    __atomic_store_n(_pthread_sem_state(sem), 1, __ATOMIC_RELEASE);
}

static inline BOOL _pthread_cond_ready(pthread_cond_t *cond)
{
    return __atomic_load_n(&cond->semaphore.ss_Link.ln_Succ, __ATOMIC_ACQUIRE) == PTHREAD_COND_READY;
}

/* .c */
extern int SemaphoreIsMine(struct SignalSemaphore *sem);
extern ThreadInfo *GetThreadInfo(pthread_t thread);
extern pthread_t GetThreadId(struct Task *task);
extern ThreadInfo *GetSelfInfo(void);
extern CleanupHandler *PopCleanup(void);
extern pthread_t GetForeignThreadId(void);
extern void PrepareSelfSlot(void);
extern void SetSelfSlot(pthread_t thread);
extern void **GetTLSValues(BOOL create);

/* .c */
extern int _pthread_cond_timedwait(pthread_cond_t *cond, pthread_mutex_t *mutex, const struct timespec *abstime, BOOL relative);

/* .c */
extern int _pthread_cond_broadcast(pthread_cond_t *cond, BOOL onlyfirst);

/* .c */
extern int _pthread_cond_ensure_init(pthread_cond_t *cond);

/* .c */
extern int _pthread_mutex_ensure_init(pthread_mutex_t *mutex, BOOL nonblocking);
extern int _pthread_mutex_init(pthread_mutex_t *mutex, const pthread_mutexattr_t *attr, BOOL staticinit);

/* pthread_affinity.c */
extern int _pthread_cpuset_to_mask(size_t setsize, const cpu_set_t *set, APTR *maskptr);
extern int _pthread_task_to_cpuset(struct Task *task, size_t setsize, cpu_set_t *set);
extern void _pthread_free_affinity(APTR mask);

/* .c */
extern BOOL OpenTimerDevice(struct IORequest *io, struct MsgPort *mp, struct Task *task);
extern void CloseTimerDevice(struct IORequest *io);
