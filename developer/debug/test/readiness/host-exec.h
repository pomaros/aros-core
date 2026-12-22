/* Copyright (C) 2026, John KNIPPER <code@jkn.me>.
 * Distributed under the AROS Public License 1.1.
 *
 * Exec, as fd.library's readiness wait uses it, modelled on POSIX threads:
 * per-task signal bits with Signal()/Wait()/SetSignal(), signal allocation,
 * semaphores, minimal lists and a timer.device whose requests reply to a
 * port by signalling its task at a real monotonic deadline.
 */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define FD_POLL_HOST_FIXTURE 1
#define timeval fixture_timeval

typedef int8_t BYTE; typedef uint8_t UBYTE; typedef int16_t WORD; typedef uint16_t UWORD;
typedef int32_t LONG; typedef uint32_t ULONG; typedef int64_t QUAD; typedef uint64_t UQUAD;
typedef uintptr_t IPTR; typedef intptr_t SIPTR; typedef void *APTR; typedef const void *CONST_APTR;
typedef const char *CONST_STRPTR; typedef char *STRPTR; typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define MEMF_ANY 0
#define MEMF_PUBLIC 0
#define MEMF_CLEAR 1
#define FIONBIO 0x8004667eUL
#define FIONREAD 0x4004667fUL
#define AROS_LIBFUNC_INIT
#define AROS_LIBFUNC_EXIT
#define AROS_LHA(type,name,reg) type name
#define AROS_LH0(ret,name,bt,base,n,lib) ret name(bt base)
#define AROS_LH1(ret,name,a,bt,base,n,lib) ret name(a,bt base)
#define AROS_LH2(ret,name,a,b,bt,base,n,lib) ret name(a,b,bt base)
#define AROS_LH3(ret,name,a,b,c,bt,base,n,lib) ret name(a,b,c,bt base)
#define AROS_LH4(ret,name,a,b,c,d,bt,base,n,lib) ret name(a,b,c,d,bt base)
#define AROS_LH6(ret,name,a,b,c,d,e,f,bt,base,n,lib) ret name(a,b,c,d,e,f,bt base)

struct timeval { ULONG tv_secs; ULONG tv_micro; };
struct MinNode { struct MinNode *mln_Succ, *mln_Pred; };
struct MinList { struct MinNode *mlh_Head, *mlh_Tail, *mlh_TailPred; };
struct Node { struct Node *ln_Succ, *ln_Pred; UBYTE ln_Type; BYTE ln_Pri; char *ln_Name; };
struct List { struct Node *lh_Head, *lh_Tail, *lh_TailPred; UBYTE lh_Type, l_pad; };
#define NEWLIST(l) do { struct List *l_ = (struct List *)(l); \
    l_->lh_Head = (struct Node *)&l_->lh_Tail; l_->lh_Tail = NULL; \
    l_->lh_TailPred = (struct Node *)&l_->lh_Head; } while (0)
static void AddTail(struct List *list, struct Node *node)
{
    node->ln_Succ = (struct Node *)&list->lh_Tail;
    node->ln_Pred = list->lh_TailPred;
    list->lh_TailPred->ln_Succ = node;
    list->lh_TailPred = node;
}
static void Remove(struct Node *node)
{
    node->ln_Pred->ln_Succ = node->ln_Succ;
    node->ln_Succ->ln_Pred = node->ln_Pred;
}
static int list_empty(struct MinList *list)
{
    return list->mlh_TailPred == (struct MinNode *)list;
}

struct Library { ULONG lib_OpenCnt; ULONG lib_Version; };
struct SignalSemaphore { pthread_mutex_t m; int ready; };
static void InitSemaphore(struct SignalSemaphore *s)
{
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    assert(!pthread_mutex_init(&s->m, &a));
    s->ready = 1;
}
static void ObtainSemaphore(struct SignalSemaphore *s)
{
    if (!s->ready) InitSemaphore(s);
    assert(!pthread_mutex_lock(&s->m));
}
static void ReleaseSemaphore(struct SignalSemaphore *s) { assert(!pthread_mutex_unlock(&s->m)); }

static atomic_int allocations, fail_alloc_at;
static void *AllocVec(size_t size, int flags)
{
    int failure = atomic_load(&fail_alloc_at);
    void *p;
    (void)flags;
    if (failure > 0 && atomic_fetch_sub(&fail_alloc_at, 1) == 1)
        return NULL;
    p = calloc(1, size);
    if (p) atomic_fetch_add(&allocations, 1);
    return p;
}
static void FreeVec(void *p) { if (p) { atomic_fetch_sub(&allocations, 1); free(p); } }
#define CopyMem(a, b, n) memcpy((b), (a), (n))

/* Task storage: one array per thread. */
static _Thread_local IPTR task_storage[8];
static atomic_int fail_storage;
static IPTR GetTaskStorageSlot(LONG slot) { return task_storage[slot]; }
static BOOL SetTaskStorageSlot(LONG slot, IPTR value)
{
    if (atomic_load(&fail_storage)) return FALSE;
    task_storage[slot] = value;
    return TRUE;
}

/* Tasks: one per thread, signal bits guarded by a mutex. */
struct Task {
    pthread_mutex_t m;
    pthread_cond_t c;
    ULONG received, allocated;
    atomic_int waits;
};
static _Thread_local struct Task *current_task;
static struct Task *FindTask(const char *name)
{
    (void)name;
    if (!current_task) {
        current_task = calloc(1, sizeof(*current_task));
        pthread_mutex_init(&current_task->m, NULL);
        pthread_cond_init(&current_task->c, NULL);
        current_task->allocated = 0xffff; /* system bits */
    }
    return current_task;
}
static atomic_int deny_signals;
static BYTE AllocSignal(BYTE wanted)
{
    struct Task *t = FindTask(NULL);
    int bit;
    assert(wanted == -1);
    if (atomic_load(&deny_signals)) return -1;
    for (bit = 31; bit >= 16; bit--)
        if (!(t->allocated & (1UL << bit))) {
            t->allocated |= 1UL << bit;
            pthread_mutex_lock(&t->m);
            t->received &= ~(1UL << bit);
            pthread_mutex_unlock(&t->m);
            return bit;
        }
    return -1;
}
static void FreeSignal(BYTE bit)
{
    struct Task *t = FindTask(NULL);
    assert(t->allocated & (1UL << bit));
    t->allocated &= ~(1UL << bit);
}
static void Signal(struct Task *t, ULONG mask)
{
    pthread_mutex_lock(&t->m);
    t->received |= mask;
    pthread_cond_broadcast(&t->c);
    pthread_mutex_unlock(&t->m);
}
static ULONG Wait(ULONG mask)
{
    struct Task *t = FindTask(NULL);
    ULONG got;
    atomic_fetch_add(&t->waits, 1);
    pthread_mutex_lock(&t->m);
    while (!(t->received & mask))
        pthread_cond_wait(&t->c, &t->m);
    got = t->received & mask;
    t->received &= ~got;
    pthread_mutex_unlock(&t->m);
    return got;
}
static ULONG SetSignal(ULONG value, ULONG mask)
{
    struct Task *t = FindTask(NULL);
    ULONG old;
    pthread_mutex_lock(&t->m);
    old = t->received;
    t->received = (old & ~mask) | (value & mask);
    pthread_mutex_unlock(&t->m);
    return old;
}

/* Ports and the timer device. */
#define NT_MSGPORT 4
#define NT_REPLYMSG 7
#define PA_SIGNAL 0
#define UNIT_MICROHZ 0
#define TR_ADDREQUEST 9
struct MsgPort {
    struct Node mp_Node; UBYTE mp_Flags; UBYTE mp_SigBit; struct Task *mp_SigTask;
    struct List mp_MsgList;
};
struct Message { struct Node mn_Node; struct MsgPort *mn_ReplyPort; UWORD mn_Length; };
struct IORequest { struct Message io_Message; APTR io_Device; APTR io_Unit; UWORD io_Command; };
struct timerequest { struct IORequest tr_node; struct timeval tr_time; };
struct host_timer {
    struct timerequest *request;
    pthread_t thread;
    pthread_mutex_t m;
    pthread_cond_t c;
    int done, aborted, started;
};
static struct host_timer timers[64];
static pthread_mutex_t timers_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_int open_devices, fail_open_device;
static struct host_timer *timer_of(struct timerequest *r, int create)
{
    struct host_timer *found = NULL;
    int i;
    pthread_mutex_lock(&timers_lock);
    for (i = 0; i < 64 && !found; i++)
        if (timers[i].request == r) found = &timers[i];
    for (i = 0; i < 64 && !found && create; i++)
        if (!timers[i].request) {
            found = &timers[i];
            memset(found, 0, sizeof(*found));
            found->request = r;
            pthread_mutex_init(&found->m, NULL);
            pthread_cond_init(&found->c, NULL);
        }
    pthread_mutex_unlock(&timers_lock);
    assert(found);
    return found;
}
static LONG OpenDevice(CONST_STRPTR name, ULONG unit, struct IORequest *r, ULONG flags)
{
    (void)name; (void)unit; (void)flags;
    if (atomic_exchange(&fail_open_device, 0)) return -1;
    timer_of((struct timerequest *)r, 1);
    atomic_fetch_add(&open_devices, 1);
    return 0;
}
static void CloseDevice(struct IORequest *r)
{
    struct host_timer *t = timer_of((struct timerequest *)r, 0);
    assert(!t->started);
    pthread_mutex_lock(&timers_lock);
    t->request = NULL;
    pthread_mutex_unlock(&timers_lock);
    atomic_fetch_sub(&open_devices, 1);
}
static void *timer_thread(void *arg)
{
    struct host_timer *t = arg;
    struct timerequest *r = t->request;
    struct MsgPort *port = r->tr_node.io_Message.mn_ReplyPort;
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += r->tr_time.tv_secs;
    deadline.tv_nsec += (long)r->tr_time.tv_micro * 1000;
    if (deadline.tv_nsec >= 1000000000) { deadline.tv_sec++; deadline.tv_nsec -= 1000000000; }
    pthread_mutex_lock(&t->m);
    while (!t->aborted && pthread_cond_timedwait(&t->c, &t->m, &deadline) != ETIMEDOUT) {}
    t->done = 1;
    pthread_mutex_unlock(&t->m);
    Signal(port->mp_SigTask, 1UL << port->mp_SigBit);
    return NULL;
}
static void SendIO(struct IORequest *r)
{
    struct host_timer *t = timer_of((struct timerequest *)r, 0);
    assert(r->io_Command == TR_ADDREQUEST && !t->started);
    t->done = t->aborted = 0;
    t->started = 1;
    assert(!pthread_create(&t->thread, NULL, timer_thread, t));
}
static struct IORequest *CheckIO(struct IORequest *r)
{
    struct host_timer *t = timer_of((struct timerequest *)r, 0);
    int done;
    pthread_mutex_lock(&t->m);
    done = t->done;
    pthread_mutex_unlock(&t->m);
    return done ? r : NULL;
}
static void AbortIO(struct IORequest *r)
{
    struct host_timer *t = timer_of((struct timerequest *)r, 0);
    pthread_mutex_lock(&t->m);
    t->aborted = 1;
    pthread_cond_broadcast(&t->c);
    pthread_mutex_unlock(&t->m);
}
static LONG WaitIO(struct IORequest *r)
{
    struct host_timer *t = timer_of((struct timerequest *)r, 0);
    pthread_join(t->thread, NULL);
    t->started = 0;
    return 0;
}

/* Library opens: fd.library opens itself for each event counter. */
static atomic_int library_opens;
static struct Library *fixture_self;
static struct Library *OpenLibrary(CONST_STRPTR name, ULONG version)
{
    (void)name; (void)version;
    atomic_fetch_add(&library_opens, 1);
    return fixture_self;
}
static void CloseLibrary(struct Library *base)
{
    assert(base == fixture_self);
    atomic_fetch_sub(&library_opens, 1);
}

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}
