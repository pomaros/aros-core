/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>

    Several threads use a statically initialised condition, and then a
    statically initialised read-write lock, for the first time at the same
    moment. The object must be set up exactly once: a second set-up clears
    the condition's waiter list, and the waiter that was on it sleeps on, or
    it clears the object's semaphore while a thread holds it.

    Each round takes fresh memory, zero-filled; even rounds then store the
    static initializers in it, odd rounds leave it zero-filled, which is
    what the initializers of other languages' bindings amount to. The
    threads line up, spin on a flag and are let go by one store. Between
    that store and a thread's first call on the object lie only a few turns
    of a loop, another number for each thread: no clock is read and no other
    object is set up there. For the condition, three threads wait, two
    signal and broadcast at once, and one broadcasts again after all three
    are registered: each waiter must then wake. One waiter comes to the line
    holding the mutex, so that the wait itself is its first call; the mutex
    has been used before the threads exist, its own first use is not what
    this program tests. For the lock, each thread takes it with another one
    of the six locking calls, and writers must be alone.

    A last part, in one thread, puts the objects in memory that is not zero:
    initialised by the init functions they must work, and without that they
    must be refused, not set up.

    Every wait on a condition and every timed call has a deadline, and the
    program does not wait for threads that do not come back, so a failure is
    reported and never a hang. A thread that is stuck in a lock call without
    a deadline is left behind when the program ends.

    The first uses fall together only if every thread has a processor of its
    own: THREADS and one more.

    Usage: pthreadstaticinit [rounds]
*/

#include <dos/dos.h>

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define THREADS 6
#define WAITERS 3
#define PASSES 3
#define ROUNDS 500
/* a wake-up or a lock that takes longer is lost */
#define WAIT_SECONDS 5
/* threads that have not come back by then never will */
#define STUCK_SECONDS 20
/* how long a thread at the start line keeps its processor to itself */
#define SPIN_NANOSECONDS 5000000
/* a wait that is expected to time out */
#define SHORT_NANOSECONDS 100000000

struct objects
{
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    pthread_rwlock_t rwlock;
};

struct worker
{
    pthread_t thread;
    int index;
    unsigned int jitter;
};

static const pthread_mutex_t mutex_initializer = PTHREAD_MUTEX_INITIALIZER;
static const pthread_cond_t cond_initializer = PTHREAD_COND_INITIALIZER;
static const pthread_rwlock_t rwlock_initializer = PTHREAD_RWLOCK_INITIALIZER;

/* The test's own objects, initialised by the functions before any thread
   exists. */
static pthread_mutex_t control;
static pthread_cond_t control_changed;
static int done;            /* threads that have finished; under control */
static const char *failure; /* the first one; under control */

/* The start line. */
static int at_line;         /* threads that have come */
static int ready;           /* all have come: spin */
static int spinning;        /* threads that have begun to */
static int go;
static int abandoned;       /* the round is given up: leave */
/* when the waits of the round end; stored before go */
static struct timespec round_deadline;

/* The objects under test and what they protect. */
static struct objects *objects;
static int waiting, flag, woken;    /* under objects->mutex */
static int value;                   /* under objects->rwlock, for writing */
static int writers, readers;        /* under control */

static struct worker workers[THREADS];

static void fail(const char *what)
{
    pthread_mutex_lock(&control);
    if (failure == NULL)
        failure = what;
    pthread_mutex_unlock(&control);
}

static int failed(void)
{
    int result;

    pthread_mutex_lock(&control);
    result = failure != NULL;
    pthread_mutex_unlock(&control);

    return result;
}

static void time_in(clockid_t clock, struct timespec *then, int seconds, long nanoseconds)
{
    clock_gettime(clock, then);
    then->tv_sec += seconds;
    then->tv_nsec += nanoseconds;
    if (then->tv_nsec >= 1000000000)
    {
        then->tv_nsec -= 1000000000;
        then->tv_sec++;
    }
}

static int past(clockid_t clock, const struct timespec *then)
{
    struct timespec now;

    clock_gettime(clock, &now);

    return now.tv_sec > then->tv_sec
        || (now.tv_sec == then->tv_sec && now.tv_nsec >= then->tv_nsec);
}

/* Waits for a number to reach count without giving the processor away, so
   that the store is seen within nanoseconds; after SPIN_NANOSECONDS others
   may run, as there can be fewer processors than threads. The clock is read
   every 4096 turns only. 0 if the round was given up, or if limit, when
   there is one, has passed. */
static int spin_until(int *what, int count, const struct timespec *limit)
{
    struct timespec spin_end;
    unsigned int turns = 0;
    int polite = 0;

    time_in(CLOCK_MONOTONIC, &spin_end, 0, SPIN_NANOSECONDS);
    while (__atomic_load_n(what, __ATOMIC_ACQUIRE) < count)
    {
        if (polite)
        {
            if (__atomic_load_n(&abandoned, __ATOMIC_ACQUIRE)
                || (limit != NULL && past(CLOCK_REALTIME, limit)))
                return 0;
            sched_yield();
        }
        else if ((++turns & 0xfff) == 0 && past(CLOCK_MONOTONIC, &spin_end))
            polite = 1;
    }

    return 1;
}

/* Returns when every thread of the round is let go; 0 if the round was
   given up before. The threads gather, letting each other run, until all
   are there. Then each spins on the flag that lets them go and waits a few
   turns of its own after it: the first uses of the object fall within
   nanoseconds of each other, in an order that changes. */
static int start_together(struct worker *worker)
{
    volatile unsigned int turns;

    __atomic_add_fetch(&at_line, 1, __ATOMIC_SEQ_CST);
    while (!__atomic_load_n(&ready, __ATOMIC_ACQUIRE))
    {
        if (__atomic_load_n(&abandoned, __ATOMIC_ACQUIRE))
            return 0;
        sched_yield();
    }

    __atomic_add_fetch(&spinning, 1, __ATOMIC_SEQ_CST);
    if (!spin_until(&go, 1, NULL))
        return 0;

    for (turns = worker->jitter; turns != 0; turns--)
        ;

    return 1;
}

static void finish(void)
{
    pthread_mutex_lock(&control);
    done++;
    pthread_cond_signal(&control_changed);
    pthread_mutex_unlock(&control);
}

/* Takes the mutex and counts the caller as a waiter; 0 if it has no mutex. */
static int become_waiter(void)
{
    if (pthread_mutex_lock(&objects->mutex) != 0)
    {
        fail("pthread_mutex_lock failed");
        return 0;
    }
    waiting++;

    return 1;
}

/* Called with the mutex: waits for the flag and gives the mutex back. */
static void wait_for_flag(void)
{
    int result;

    while (!flag)
    {
        result = pthread_cond_timedwait(&objects->cond, &objects->mutex, &round_deadline);
        if (result == ETIMEDOUT)
        {
            fail(flag ? "a registered waiter missed the broadcast"
                      : "the waiters were not woken in time");
            break;
        }
        if (result != 0)
        {
            fail("pthread_cond_timedwait failed");
            break;
        }
    }
    woken++;
    pthread_mutex_unlock(&objects->mutex);
}

static void *cond_worker(void *arg)
{
    struct worker *worker = arg;
    int waiter = 0;

    /* the wait of this one is its first call after the start line */
    if (worker->index == 0)
        waiter = become_waiter();

    if (!start_together(worker))
    {
        if (waiter)
            pthread_mutex_unlock(&objects->mutex);
        return NULL;
    }

    if (worker->index < WAITERS)
    {
        if (worker->index != 0)
            waiter = become_waiter();
        if (waiter)
            wait_for_flag();
    }
    else if (worker->index == WAITERS)
    {
        if (pthread_cond_signal(&objects->cond) != 0)
            fail("pthread_cond_signal failed");
    }
    else
    {
        if (pthread_cond_broadcast(&objects->cond) != 0)
            fail("pthread_cond_broadcast failed");

        if (worker->index == THREADS - 1)
        {
            /* A waiter counts itself holding the mutex and gives the mutex
               up only inside its wait, registered: once all are counted
               here, with the mutex held, a broadcast reaches each of them. */
            for (;;)
            {
                pthread_mutex_lock(&objects->mutex);
                if (waiting == WAITERS)
                    break;
                if (past(CLOCK_REALTIME, &round_deadline))
                {
                    fail("the waiters did not reach their wait");
                    break;
                }
                pthread_mutex_unlock(&objects->mutex);
                sched_yield();
            }
            flag = 1;
            pthread_mutex_unlock(&objects->mutex);
            if (pthread_cond_broadcast(&objects->cond) != 0)
                fail("pthread_cond_broadcast failed");
        }
    }

    finish();
    return NULL;
}

/* One of the six calls that take the lock; EBUSY or ETIMEDOUT if it was not
   to be had by the end of the round. No clock is read before the call. */
static int take(pthread_rwlock_t *lock, int writer, int call)
{
    int result;

    switch (call)
    {
    case 0:
        return writer ? pthread_rwlock_wrlock(lock) : pthread_rwlock_rdlock(lock);

    case 1:
        return writer ? pthread_rwlock_timedwrlock(lock, &round_deadline)
                      : pthread_rwlock_timedrdlock(lock, &round_deadline);

    default:
        for (;;)
        {
            result = writer ? pthread_rwlock_trywrlock(lock) : pthread_rwlock_tryrdlock(lock);
            if (result != EBUSY || past(CLOCK_REALTIME, &round_deadline))
                return result;
            sched_yield();
        }
    }
}

static void *rwlock_worker(void *arg)
{
    struct worker *worker = arg;
    int writer = (worker->index & 1) == 0;
    int pass, result, alone;

    if (!start_together(worker))
        return NULL;

    for (pass = 0; pass < PASSES; pass++)
    {
        /* the first pass, the one that meets the fresh lock, makes another
           call in each pair of threads */
        result = take(&objects->rwlock, writer, (worker->index / 2 + pass) % 3);
        if (result != 0)
        {
            fail(result == EBUSY || result == ETIMEDOUT ? "the lock was not obtained in time"
                                                        : "taking the lock failed");
            break;
        }

        pthread_mutex_lock(&control);
        if (writer)
            alone = ++writers == 1 && readers == 0;
        else
            alone = ++readers > 0 && writers == 0;
        pthread_mutex_unlock(&control);
        if (!alone)
            fail(writer ? "a writer held the lock with another thread"
                        : "a reader held the lock with a writer");

        if (writer)
            value++;

        pthread_mutex_lock(&control);
        if (writer)
            writers--;
        else
            readers--;
        pthread_mutex_unlock(&control);

        if (pthread_rwlock_unlock(&objects->rwlock) != 0)
        {
            fail("pthread_rwlock_unlock failed");
            break;
        }
    }

    finish();
    return NULL;
}

/* Tells the threads at the start line to leave. */
static int give_up(const char *what)
{
    fail(what);
    __atomic_store_n(&abandoned, 1, __ATOMIC_RELEASE);

    return 0;
}

/* Runs one function in THREADS threads let go together. 0 if threads are
   left behind: they may still use the objects, so the caller must end the
   program without touching them. */
static int run(void *(*function)(void *), unsigned int *seed)
{
    struct timespec limit;
    int i, count, result = 0;

    done = 0;
    __atomic_store_n(&at_line, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&spinning, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&ready, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&go, 0, __ATOMIC_RELEASE);

    for (i = 0; i < THREADS; i++)
    {
        *seed = *seed * 1103515245 + 12345;
        workers[i].index = i;
        workers[i].jitter = (*seed >> 16) & 0x3f;
        if (pthread_create(&workers[i].thread, NULL, function, &workers[i]) != 0)
            return give_up("pthread_create failed");
    }

    time_in(CLOCK_REALTIME, &limit, STUCK_SECONDS, 0);

    /* all at the line, then all spinning; this thread spins with them, to
       let them go while they do */
    while (__atomic_load_n(&at_line, __ATOMIC_SEQ_CST) < THREADS)
    {
        if (past(CLOCK_REALTIME, &limit))
            return give_up("threads did not reach the start line");
        sched_yield();
    }
    __atomic_store_n(&ready, 1, __ATOMIC_RELEASE);
    if (!spin_until(&spinning, THREADS, &limit))
        return give_up("threads did not reach the start line");

    time_in(CLOCK_REALTIME, &round_deadline, WAIT_SECONDS, 0);
    __atomic_store_n(&go, 1, __ATOMIC_RELEASE);

    pthread_mutex_lock(&control);
    while (done < THREADS && result == 0)
        result = pthread_cond_timedwait(&control_changed, &control, &limit);
    count = done;
    pthread_mutex_unlock(&control);

    if (count < THREADS)
        return give_up(result == ETIMEDOUT ? "threads did not come back"
                                           : "pthread_cond_timedwait failed");

    for (i = 0; i < THREADS; i++)
        pthread_join(workers[i].thread, NULL);

    return 1;
}

struct clockcheck
{
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    int released;   /* under mutex */
    int over;
};

/* Lets the waiter go if its own deadline does not. A broadcast may be what
   gets lost, so it is repeated until the waiter has come back. */
static void *clock_guard(void *arg)
{
    struct clockcheck *check = arg;
    struct timespec nap = { 0, 20000000 };
    int naps;

    for (naps = 0; !__atomic_load_n(&check->over, __ATOMIC_ACQUIRE); naps++)
    {
        if (naps >= WAIT_SECONDS * 50)
        {
            pthread_mutex_lock(&check->mutex);
            check->released = 1;
            pthread_mutex_unlock(&check->mutex);
            pthread_cond_broadcast(&check->cond);
        }
        nanosleep(&nap, NULL);
    }

    return NULL;
}

/* A zero-filled condition names clock 0, which is not CLOCK_REALTIME on
   every system: its first use has to choose CLOCK_REALTIME, the clock of
   the deadlines of a condition that was given no attributes. Read against
   another clock, a deadline a moment ahead is years away. */
static void clock_check(void)
{
    static struct clockcheck check;
    struct timespec deadline;
    pthread_t guard;
    int result = 0;

    memset(&check, 0, sizeof(check));
    if (pthread_create(&guard, NULL, clock_guard, &check) != 0)
    {
        fail("pthread_create failed");
        return;
    }

    time_in(CLOCK_REALTIME, &deadline, 0, SHORT_NANOSECONDS);

    pthread_mutex_lock(&check.mutex);
    while (!check.released && result == 0)
        result = pthread_cond_timedwait(&check.cond, &check.mutex, &deadline);
    pthread_mutex_unlock(&check.mutex);
    __atomic_store_n(&check.over, 1, __ATOMIC_RELEASE);
    pthread_join(guard, NULL);

    if (result != ETIMEDOUT)
        fail("a zero-filled condition did not time out against CLOCK_REALTIME");
}

/* A wait nobody ends: ETIMEDOUT is the result that is right. The mutex is
   initialised. */
static int timed_out_wait(struct objects *these)
{
    struct timespec deadline;
    int result;

    time_in(CLOCK_REALTIME, &deadline, 0, SHORT_NANOSECONDS);

    pthread_mutex_lock(&these->mutex);
    do
        result = pthread_cond_timedwait(&these->cond, &these->mutex, &deadline);
    while (result == 0 && !past(CLOCK_REALTIME, &deadline));
    pthread_mutex_unlock(&these->mutex);

    return result;
}

/* A call on a lock that was never initialised has to be refused. 0 if it
   was not; the lock is given back if the call took it. */
static int refused(int result, pthread_rwlock_t *lock)
{
    if (result == 0)
        pthread_rwlock_unlock(lock);

    return result == EINVAL;
}

/* Memory that is not zero holds no static initializer. Objects that the
   init functions set up there work like any other. Objects that nothing
   set up are refused by every call, and destroying them changes nothing:
   they are not taken for static ones and set up. */
static void nonzero_check(void)
{
    struct objects *these = malloc(sizeof(*these));
    struct timespec deadline;

    if (these == NULL)
    {
        fail("no memory");
        return;
    }

    memset(these, 0xa5, sizeof(*these));
    if (pthread_mutex_init(&these->mutex, NULL) != 0
        || pthread_cond_init(&these->cond, NULL) != 0
        || pthread_rwlock_init(&these->rwlock, NULL) != 0)
        fail("initialising objects in used memory failed");
    else
    {
        if (timed_out_wait(these) != ETIMEDOUT)
            fail("a condition initialised in used memory did not time out");
        if (pthread_cond_signal(&these->cond) != 0
            || pthread_cond_broadcast(&these->cond) != 0)
            fail("signalling a condition initialised in used memory failed");
        if (pthread_cond_destroy(&these->cond) != 0)
            fail("destroying a condition initialised in used memory failed");

        if (pthread_rwlock_rdlock(&these->rwlock) != 0
            || pthread_rwlock_unlock(&these->rwlock) != 0
            || pthread_rwlock_wrlock(&these->rwlock) != 0
            || pthread_rwlock_unlock(&these->rwlock) != 0
            || pthread_rwlock_tryrdlock(&these->rwlock) != 0
            || pthread_rwlock_unlock(&these->rwlock) != 0
            || pthread_rwlock_trywrlock(&these->rwlock) != 0
            || pthread_rwlock_unlock(&these->rwlock) != 0)
            fail("a lock initialised in used memory could not be taken");
        if (pthread_rwlock_destroy(&these->rwlock) != 0)
            fail("destroying a lock initialised in used memory failed");
        pthread_mutex_destroy(&these->mutex);
    }

    memset(these, 0xa5, sizeof(*these));
    if (pthread_mutex_init(&these->mutex, NULL) != 0)
        fail("pthread_mutex_init failed");
    else
    {
        if (timed_out_wait(these) != EINVAL)
            fail("a wait on a condition that was never initialised was not refused");
        if (pthread_cond_signal(&these->cond) != EINVAL
            || pthread_cond_broadcast(&these->cond) != EINVAL)
            fail("signalling a condition that was never initialised was not refused");
        if (pthread_cond_destroy(&these->cond) != 0)
            fail("destroying a condition that was never initialised failed");

        time_in(CLOCK_REALTIME, &deadline, 0, SHORT_NANOSECONDS);
        /* the first call that is not refused ends the series */
        if (!refused(pthread_rwlock_tryrdlock(&these->rwlock), &these->rwlock)
            || !refused(pthread_rwlock_trywrlock(&these->rwlock), &these->rwlock)
            || !refused(pthread_rwlock_timedrdlock(&these->rwlock, &deadline), &these->rwlock)
            || !refused(pthread_rwlock_timedwrlock(&these->rwlock, &deadline), &these->rwlock)
            || !refused(pthread_rwlock_rdlock(&these->rwlock), &these->rwlock)
            || !refused(pthread_rwlock_wrlock(&these->rwlock), &these->rwlock)
            || pthread_rwlock_unlock(&these->rwlock) != EINVAL)
            fail("a call on a lock that was never initialised was not refused");
        if (pthread_rwlock_destroy(&these->rwlock) != 0)
            fail("destroying a lock that was never initialised failed");
        pthread_mutex_destroy(&these->mutex);
    }

    free(these);
}

int main(int argc, char **argv)
{
    int rounds = argc > 1 ? atoi(argv[1]) : ROUNDS;
    unsigned int seed = 1;
    const char *what;
    int round = 0;

    pthread_mutex_init(&control, NULL);
    pthread_cond_init(&control_changed, NULL);

    clock_check();

    while (!failed() && round < rounds)
    {
        round++;

        objects = malloc(sizeof(*objects));
        if (objects == NULL)
        {
            fail("no memory");
            break;
        }
        memset(objects, 0, sizeof(*objects));
        if ((round & 1) == 0)
        {
            objects->mutex = mutex_initializer;
            objects->cond = cond_initializer;
            objects->rwlock = rwlock_initializer;
        }
        waiting = flag = woken = value = writers = readers = 0;

        /* the mutex's own first use, with no other thread about */
        if (pthread_mutex_lock(&objects->mutex) != 0
            || pthread_mutex_unlock(&objects->mutex) != 0)
        {
            fail("the first use of a static mutex failed");
            break;
        }

        /* threads left behind are ended by the program's exit */
        if (!run(cond_worker, &seed))
            break;
        if (woken != WAITERS)
            fail("not every waiter came back");
        if (pthread_cond_destroy(&objects->cond) != 0)
            fail("pthread_cond_destroy failed on a condition nobody waits on");
        if (pthread_mutex_destroy(&objects->mutex) != 0)
            fail("pthread_mutex_destroy failed on a free mutex");
        if (failed())
            break;

        if (!run(rwlock_worker, &seed))
            break;
        if (value != (THREADS / 2) * PASSES)
            fail("writers lost updates");
        if (pthread_rwlock_destroy(&objects->rwlock) != 0)
            fail("pthread_rwlock_destroy failed on a free lock");

        free(objects);
    }

    /* last: a library that sets up whatever it is given fails here every
       time, and must have met the rounds first */
    if (!failed())
        nonzero_check();

    pthread_mutex_lock(&control);
    what = failure;
    pthread_mutex_unlock(&control);

    if (what != NULL)
        printf("pthreadstaticinit: FAILED round %d: %s\n", round, what);
    else
        printf("pthreadstaticinit: passed\n");

    return what != NULL ? RETURN_FAIL : RETURN_OK;
}
