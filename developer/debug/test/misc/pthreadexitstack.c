/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>
    Licensed under the AROS Public License (APL) Version 1.1

    Desc: The program ends while a thread waits for helpers that compute on
          its stack.

    main() returns with a scope's owner blocked in a condition wait and its
    helpers busy, never reaching a cancellation point for BUSY_MS. The
    owner's stack has to stay until they have stopped. churn threads take
    and scribble over freed stacks, so that an early release shows. The
    helpers write FAIL to the shell's output themselves: main() is gone.
    Without the hold of __pthread_Exit_Func() this fails or crashes.

    Argument "join": the owner waits in pthread_join() instead.
    Argument "shared": eight more threads wait on one condition and one
    mutex; the program must still end without the two-second grace.
    Argument "exit": a thread calls exit(7) while main() joins the owner; the
    shell must see 7.
    Argument "busy": the helpers compute for a minute; the program parks them
    and ends after about two seconds.

    A thread that outlives the program faults after main() is gone: check
    C:CrashLog as well as the output and the return code.
*/
#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

#define HELPERS 4
#define WORDS 4096
#define BUSY_MS 400
#define STACK 0x20000

struct scope
{
    pthread_mutex_t lock;
    pthread_cond_t done;
    int left;
    volatile unsigned data[WORDS];
};

static BPTR out;
static volatile int started, failed;
static int busy_ms = BUSY_MS;
static pthread_mutex_t shared_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t shared_cond = PTHREAD_COND_INITIALIZER;

static unsigned long long now_ms(void)
{
    struct timeval t;

    gettimeofday(&t, NULL);
    return t.tv_sec * 1000ULL + t.tv_usec / 1000;
}

/* Exec and memory only: no call that could be a cancellation point. */
static void *helper(void *arg)
{
    struct scope *s = arg;
    unsigned i, rounds;
    unsigned long long end;

    __atomic_add_fetch(&started, 1, __ATOMIC_SEQ_CST);
    end = now_ms() + busy_ms;
    do
    {
        APTR churn = AllocMem(STACK, MEMF_ANY);

        if (churn)
        {
            memset(churn, 0xEE, STACK);
            FreeMem(churn, STACK);
        }
        for (rounds = 0; rounds < 50; rounds++)
            for (i = 0; i < WORDS; i++)
                if (s->data[i] != i * 2654435761u)
                {
                    if (!__atomic_exchange_n(&failed, 1, __ATOMIC_SEQ_CST))
                        FPuts(out, (CONST_STRPTR)"FAIL: the owner's stack went away\n"), Flush(out);
                    return NULL;
                }
    } while (now_ms() < end);

    pthread_mutex_lock(&s->lock);
    s->left--;
    pthread_cond_signal(&s->done);
    pthread_mutex_unlock(&s->lock);
    return NULL;
}

static void *owner(void *arg)
{
    struct scope s;
    pthread_t t[HELPERS];
    int i, join = arg != NULL;

    pthread_mutex_init(&s.lock, NULL);
    pthread_cond_init(&s.done, NULL);
    s.left = HELPERS;
    for (i = 0; i < WORDS; i++)
        s.data[i] = i * 2654435761u;
    for (i = 0; i < HELPERS; i++)
        pthread_create(&t[i], NULL, helper, &s);
    if (join)
        for (i = 0; i < HELPERS; i++)
            pthread_join(t[i], NULL);
    pthread_mutex_lock(&s.lock);
    while (s.left > 0)
        pthread_cond_wait(&s.done, &s.lock);
    pthread_mutex_unlock(&s.lock);
    return NULL;
}

static void *waiter(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&shared_lock);
    __atomic_add_fetch(&started, 1, __ATOMIC_SEQ_CST);
    for (;;)
        pthread_cond_wait(&shared_cond, &shared_lock);
    return NULL;
}

static void *leaver(void *arg)
{
    (void)arg;
    while (started < HELPERS)
        usleep(1000);
    usleep(20000);
    exit(7);
}

int main(int argc, char **argv)
{
    pthread_attr_t attr;
    pthread_t t;
    int i, want = HELPERS;
    void *join = NULL;

    out = Output();
    if (argc > 1 && !strcmp(argv[1], "join"))
        join = argv;
    if (argc > 1 && !strcmp(argv[1], "shared"))
    {
        for (i = 0; i < 8; i++)
            pthread_create(&t, NULL, waiter, NULL);
        want += 8;
    }
    if (argc > 1 && !strcmp(argv[1], "busy"))
        busy_ms = 60000;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, STACK);
    if (pthread_create(&t, &attr, owner, join))
        return 20;
    if (argc > 1 && !strcmp(argv[1], "exit"))
    {
        pthread_t l;

        pthread_create(&l, NULL, leaver, NULL);
        pthread_join(t, NULL);
        for (;;)
            usleep(1000);
    }
    while (started < want)
        usleep(1000);
    usleep(20000);
    printf("main returns\n");
    fflush(stdout);
    return 0;
}
