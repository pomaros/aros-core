/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    Cases for socket-select.py: AROSTCP's selection chain (selenter,
    unselect, selwakeup, sbselqueue, sowakeup, socket_poll_arm and
    socket_poll_disarm, extracted from the production sources) with several
    waiters on one socket: readiness arms beside legacy WaitSelect() style
    waiters, disarms racing wakeups. Compiled after the extracted code.
*/

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

/* WaitSelect()'s waiter: a select buffer of its own, woken through
   wakeup(sb) rather than signalled. The same unselect() takes it off. */
static struct newselbuf *legacy_arm(struct socket *so)
{
    struct newselbuf *sb = AllocVec(sizeof(*sb) + 2 * sizeof(struct newselitem), MEMF_CLEAR);
    struct SocketWaiter w;

    sb->s_state = SB_WAITING;
    w.sb = sb;
    sbselqueue(&so->so_rcv, &w);
    sbselqueue(&so->so_snd, &w);
    return sb;
}

static void legacy_disarm(struct newselbuf *sb)
{
    ObtainSemaphore(&select_semaphore);
    unselect(sb);
    ReleaseSemaphore(&select_semaphore);
    FreeVec(sb);
}

static struct newselbuf *poll_arm(struct socket *so, UWORD events, ULONG mask)
{
#if ARM_TAKES_EVENTS
    return socket_poll_arm(so, events, FindTask(NULL), mask);
#else
    (void)events;
    return socket_poll_arm(so, FindTask(NULL), mask);
#endif
}

static void socket_init(struct socket *so)
{
    memset(so, 0, sizeof(*so));
    InitSemaphore(&so->so_rcv.sb_sem);
    InitSemaphore(&so->so_snd.sb_sem);
}

/* The review's sequence: two arms on one socket, the later one disarmed
   first, then the earlier one, then a wakeup and a new arm. */
static void case_two_waiters_lifo(void)
{
    struct socket so;
    struct newselbuf *a, *b, *c;

    socket_init(&so);
    a = poll_arm(&so, AROS_POLL_IN, 1UL << 20);
    b = poll_arm(&so, AROS_POLL_IN, 1UL << 21);
    socket_poll_disarm(b);
    socket_poll_disarm(a);
    CHECK(so.so_rcv.sb_sel == NULL);
    sowakeup(&so, &so.so_rcv);
    c = poll_arm(&so, AROS_POLL_IN, 1UL << 20);
    sowakeup(&so, &so.so_rcv);
    CHECK(SetSignal(0, 1UL << 20) & (1UL << 20));
    socket_poll_disarm(c);
    printf("case two-waiters-lifo done\n");
}

/* Three waiters, the middle one leaves, then a wakeup reaches the others,
   who then leave after it. */
static void case_middle_and_after_wakeup(void)
{
    struct socket so;
    struct newselbuf *a, *b, *l;

    socket_init(&so);
    SetSignal(0, ~0UL);
    a = poll_arm(&so, AROS_POLL_IN, 1UL << 20);
    l = legacy_arm(&so);
    b = poll_arm(&so, AROS_POLL_IN | AROS_POLL_OUT, 1UL << 21);
    legacy_disarm(l);
    sowakeup(&so, &so.so_rcv);
    CHECK((SetSignal(0, 3UL << 20) & (3UL << 20)) == (3UL << 20));
    socket_poll_disarm(a);
    socket_poll_disarm(b);
    CHECK(so.so_rcv.sb_sel == NULL);
    CHECK(so.so_snd.sb_sel == NULL);
    printf("case middle-and-after-wakeup done\n");
}

/* A reader is not queued on the send buffer: send space does not wake it. */
static void case_reader_not_on_send_buffer(void)
{
    struct socket so;
    struct newselbuf *a;

    socket_init(&so);
    SetSignal(0, ~0UL);
    a = poll_arm(&so, AROS_POLL_IN, 1UL << 20);
    sowakeup(&so, &so.so_snd);
#if ARM_TAKES_EVENTS
    CHECK(!(SetSignal(0, 1UL << 20) & (1UL << 20)));
#endif
    sowakeup(&so, &so.so_rcv);
    CHECK(SetSignal(0, 1UL << 20) & (1UL << 20));
    socket_poll_disarm(a);
    printf("case reader-not-on-send-buffer done\n");
}

/* Many tasks arm and disarm on one socket while another wakes it, legacy
   waiters among them. */
static struct socket shared;
static atomic_int stop, woken;

static void *poller(void *arg)
{
    long id = (long)arg;
    unsigned seed = (unsigned)id * 7919u + 1;
    int i;

    for (i = 0; i < 4000; i++) {
        struct newselbuf *sb;
        UWORD events = (rand_r(&seed) & 1) ? AROS_POLL_IN : (AROS_POLL_IN | AROS_POLL_OUT);
        if (id == 0)
            sb = legacy_arm(&shared);
        else
            sb = poll_arm(&shared, events, 1UL << 20);
        if (rand_r(&seed) % 3 == 0)
            usleep(rand_r(&seed) % 40);
        if (SetSignal(0, 1UL << 20) & (1UL << 20))
            atomic_fetch_add(&woken, 1);
        if (id == 0)
            legacy_disarm(sb);
        else
            socket_poll_disarm(sb);
    }
    return NULL;
}

static void *waker(void *arg)
{
    unsigned seed = 99;
    (void)arg;
    while (!atomic_load(&stop)) {
        sowakeup(&shared, (rand_r(&seed) & 1) ? &shared.so_rcv : &shared.so_snd);
        if (rand_r(&seed) % 4 == 0)
            usleep(1);
    }
    return NULL;
}

static void case_stress(void)
{
    pthread_t p[6], w;
    long i;

    socket_init(&shared);
    pthread_create(&w, NULL, waker, NULL);
    for (i = 0; i < 6; i++)
        pthread_create(&p[i], NULL, poller, (void *)i);
    for (i = 0; i < 6; i++)
        pthread_join(p[i], NULL);
    atomic_store(&stop, 1);
    pthread_join(w, NULL);
    CHECK(shared.so_rcv.sb_sel == NULL);
    CHECK(shared.so_snd.sb_sel == NULL);
    printf("case stress: 6 tasks x 4000 arm/disarm (one legacy), %d saw a wake\n",
           atomic_load(&woken));
}

int main(void)
{
    InitSemaphore(&select_semaphore);
    case_two_waiters_lifo();
    case_middle_and_after_wakeup();
    case_reader_not_on_send_buffer();
    case_stress();
    CHECK(atomic_load(&allocations) == 0);
    printf("SOCKET_SELECT_HOST result=%s failures=%d\n", failures ? "FAIL" : "PASS", failures);
    return failures != 0;
}
