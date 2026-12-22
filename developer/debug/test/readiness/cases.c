/* Copyright (C) 2026, John KNIPPER <code@jkn.me>.
 * Distributed under the AROS Public License 1.1.
 *
 * Cases for the production FD_Poll() and event counter code, compiled on
 * the host after host-exec.h, the registry and the readiness sources.
 */

static struct fd_base registry;
#define POLL(s, n, t, sig, r) poll_wait(&registry, (s), (n), (t), (sig), (r))

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static LONG event(ULONG init, ULONG flags)
{
    LONG fd = -1;
    CHECK(event_create(&registry, init, flags, &fd) == 0);
    return fd;
}

/* Through the owner hooks, as posixc's dispatcher does: lease, call, release. */
static SIPTR hook_call(LONG fd, int op, APTR buf, IPTR len, LONG *error)
{
    struct fd_lease lease = {0};
    SIPTR result = -1;
    *error = FD_Acquire(fd, &lease);
    if (*error) return -1;
    *error = 0;
    switch (op) {
    case 'r': result = lease.hooks->fdh_read(lease.data, fd, buf, len, error); break;
    case 'w': result = lease.hooks->fdh_write(lease.data, fd, buf, len, error); break;
    case 'c': result = lease.hooks->fdh_close(lease.data, fd, error); break;
    case 'f': result = lease.hooks->fdh_fcntl(lease.data, fd, (LONG)len, (IPTR)buf, error); break;
    }
    FD_Release(&lease);
    return result;
}
static SIPTR ev_write(LONG fd, UQUAD v, LONG *e) { return hook_call(fd, 'w', &v, sizeof(v), e); }
static SIPTR ev_read(LONG fd, UQUAD *v, LONG *e) { return hook_call(fd, 'r', v, sizeof(*v), e); }
static void ev_close(LONG fd) { LONG e; CHECK(hook_call(fd, 'c', NULL, 0, &e) == 0 && e == 0); }

static LONG poll1(LONG fd, UWORD events, long timeout_ms, UWORD *revents)
{
    struct fd_pollsource s = { .fd_Fd = fd, .fd_Events = events };
    struct timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
    LONG ready = -1, error = POLL(&s, 1, timeout_ms < 0 ? NULL : &tv, NULL, &ready);
    *revents = s.fd_Revents;
    return error ? -error : ready;
}

/* A caller-resolved source: counts scans and arms, signals when told. */
struct probe {
    atomic_int scans, arms, disarms;
    UWORD state;
    struct fd_poll_arm *armed;
    pthread_mutex_t m;
};
static void probe_disarm(struct fd_poll_arm *arm)
{
    struct probe *p = arm->fpa_Private[0];
    pthread_mutex_lock(&p->m);
    p->armed = NULL;
    atomic_fetch_add(&p->disarms, 1);
    pthread_mutex_unlock(&p->m);
}
static UWORD probe_poll(APTR data, LONG fd, UWORD events, struct fd_poll_arm *arm)
{
    struct probe *p = data;
    UWORD state;
    (void)fd; (void)events;
    pthread_mutex_lock(&p->m);
    atomic_fetch_add(&p->scans, 1);
    if (arm) {
        atomic_fetch_add(&p->arms, 1);
        p->armed = arm;
        arm->fpa_Private[0] = p;
        arm->fpa_Disarm = probe_disarm;
    }
    state = p->state;
    pthread_mutex_unlock(&p->m);
    return state;
}
static void probe_set(struct probe *p, UWORD state)
{
    pthread_mutex_lock(&p->m);
    p->state = state;
    if (p->armed) Signal(p->armed->fpa_Task, p->armed->fpa_Signals);
    pthread_mutex_unlock(&p->m);
}

static void case_event_semantics(void)
{
    LONG fd = event(0, FD_EVENT_NONBLOCK), e;
    UQUAD v = 0;
    UWORD re;
    char small[4];

    CHECK(fd >= 3);
    CHECK(poll1(fd, FD_POLLIN | FD_POLLOUT, 0, &re) == 1 && re == FD_POLLOUT);
    CHECK(ev_read(fd, &v, &e) == -1 && e == EAGAIN);
    CHECK(ev_write(fd, 2, &e) == 8);
    CHECK(ev_write(fd, 3, &e) == 8);
    CHECK(poll1(fd, FD_POLLIN | FD_POLLRDNORM, 0, &re) == 1 && re == (FD_POLLIN | FD_POLLRDNORM));
    CHECK(ev_read(fd, &v, &e) == 8 && v == 5);
    CHECK(ev_read(fd, &v, &e) == -1 && e == EAGAIN);
    CHECK(hook_call(fd, 'r', small, sizeof(small), &e) == -1 && e == EINVAL);
    CHECK(hook_call(fd, 'w', small, sizeof(small), &e) == -1 && e == EINVAL);
    CHECK(ev_write(fd, ~0ULL, &e) == -1 && e == EINVAL);
    CHECK(ev_write(fd, 0xfffffffffffffffeULL, &e) == 8);
    CHECK(ev_write(fd, 1, &e) == -1 && e == EAGAIN);
    CHECK(poll1(fd, FD_POLLIN | FD_POLLOUT | FD_POLLWRNORM, 0, &re) == 1 && re == FD_POLLIN);
    CHECK(ev_write(fd, 0, &e) == 8);
    CHECK(ev_read(fd, &v, &e) == 8 && v == 0xfffffffffffffffeULL);
    /* F_GETFL / F_SETFL change the description, F_SETFD the number */
    CHECK(hook_call(fd, 'f', NULL, F_GETFL, &e) == (O_RDWR | O_NONBLOCK));
    CHECK(hook_call(fd, 'f', (APTR)0, F_SETFL, &e) == 0);
    CHECK(hook_call(fd, 'f', NULL, F_GETFL, &e) == O_RDWR);
    CHECK(hook_call(fd, 'f', (APTR)(IPTR)FD_CLOEXEC, F_SETFD, &e) == 0);
    CHECK(hook_call(fd, 'f', NULL, F_GETFD, &e) == FD_CLOEXEC);
    ev_close(fd);

    fd = event(3, FD_EVENT_SEMAPHORE | FD_EVENT_NONBLOCK | FD_EVENT_CLOEXEC);
    CHECK(hook_call(fd, 'f', NULL, F_GETFD, &e) == FD_CLOEXEC);
    CHECK(ev_read(fd, &v, &e) == 8 && v == 1);
    CHECK(ev_read(fd, &v, &e) == 8 && v == 1);
    CHECK(ev_read(fd, &v, &e) == 8 && v == 1);
    CHECK(ev_read(fd, &v, &e) == -1 && e == EAGAIN);
    ev_close(fd);
    CHECK(event_create(&registry, 0, 0x80, &fd) == EINVAL);
    printf("case event-semantics done\n");
}

struct waker { LONG fd; int delay_ms; double written; struct Task *target; ULONG mask; };
static void *waker_thread(void *arg)
{
    struct waker *w = arg;
    LONG e;
    usleep(w->delay_ms * 1000);
    w->written = now_ms();
    if (w->target) Signal(w->target, w->mask);
    else CHECK(ev_write(w->fd, 1, &e) == 8);
    return NULL;
}

static void case_wake_latency(void)
{
    LONG fd = event(0, 0);
    struct waker w = { fd, 60, 0, NULL, 0 };
    pthread_t t;
    UWORD re;
    double woke, worst = 0, sum = 0;
    int i;

    for (i = 0; i < 20; i++) {
        int waits_before;
        UQUAD v;
        LONG e;
        w.written = 0;
        w.delay_ms = 20 + (i % 3) * 7;
        waits_before = atomic_load(&FindTask(NULL)->waits);
        pthread_create(&t, NULL, waker_thread, &w);
        CHECK(poll1(fd, FD_POLLIN, -1, &re) == 1 && re == FD_POLLIN);
        woke = now_ms();
        pthread_join(t, NULL);
        /* one sleep, no slicing: the wait went to sleep at most twice */
        CHECK(atomic_load(&FindTask(NULL)->waits) - waits_before <= 2);
        sum += woke - w.written;
        if (woke - w.written > worst) worst = woke - w.written;
        CHECK(ev_read(fd, &v, &e) == 8 && v == 1);
    }
    printf("case wake-latency: mean %.3f ms, worst %.3f ms over 20 cross-thread wakes\n",
           sum / 20, worst);
    CHECK(worst < 10.0);
    ev_close(fd);
}

static void case_timeouts(void)
{
    struct probe p = { .m = PTHREAD_MUTEX_INITIALIZER };
    struct fd_pollsource s = { .fd_Fd = -1, .fd_Events = FD_POLLIN, .fd_Poll = probe_poll, .fd_Object = &p };
    struct timeval tv = { 0, 150000 };
    LONG ready = -1;
    double t0, el;

    t0 = now_ms();
    CHECK(POLL(&s, 1, &tv, NULL, &ready) == 0 && ready == 0);
    el = now_ms() - t0;
    printf("case timeout: 150 ms wait took %.3f ms, %d scans, %d arms\n", el,
           atomic_load(&p.scans), atomic_load(&p.arms));
    CHECK(el >= 149.0 && el < 200.0);
    CHECK(atomic_load(&p.scans) <= 3 && atomic_load(&p.arms) == 1 && atomic_load(&p.disarms) == 1);

    /* zero entries is a real timed sleep */
    t0 = now_ms();
    tv.tv_secs = 0; tv.tv_micro = 50000;
    CHECK(POLL(NULL, 0, &tv, NULL, &ready) == 0 && ready == 0);
    el = now_ms() - t0;
    printf("case empty: 50 ms wait took %.3f ms\n", el);
    CHECK(el >= 49.0 && el < 100.0);

    /* zero timeout scans once and never arms */
    tv.tv_micro = 0;
    atomic_store(&p.arms, 0);
    CHECK(POLL(&s, 1, &tv, NULL, &ready) == 0 && ready == 0 && atomic_load(&p.arms) == 0);
    tv.tv_micro = 1000000;
    CHECK(POLL(&s, 1, &tv, NULL, &ready) == EINVAL);
    CHECK(atomic_load(&open_devices) == 0);
}

static void case_probe_wake_and_spurious(void)
{
    struct probe p = { .m = PTHREAD_MUTEX_INITIALIZER };
    struct fd_pollsource s = { .fd_Fd = 7, .fd_Events = FD_POLLOUT | FD_POLLWRNORM,
                               .fd_Poll = probe_poll, .fd_Object = &p };
    struct timeval tv = { 2, 0 };
    LONG ready;
    int i;
    /* spurious notifications: the wait scans again and keeps its deadline */
    for (i = 0; i < 3; i++) {
        usleep(1000);
        probe_set(&p, 0);
    }
    probe_set(&p, FD_POLLOUT);
    CHECK(POLL(&s, 1, &tv, NULL, &ready) == 0 && ready == 1 &&
          s.fd_Revents == (FD_POLLOUT | FD_POLLWRNORM));
    probe_set(&p, FD_POLLHUP);
    s.fd_Events = 0;
    CHECK(POLL(&s, 1, &tv, NULL, &ready) == 0 && ready == 1 && s.fd_Revents == FD_POLLHUP);
    CHECK(atomic_load(&p.arms) == atomic_load(&p.disarms));
}

static int buffer_payload, buffer_released;
static void buffer_release(APTR payload) { (void)payload; buffer_released++; }
static void case_invalid_and_mixed(void)
{
    LONG ev = event(1, 0), empty = event(0, 0), buf = -1, ready2 = -1;
    struct fd_buffer desc = { &buffer_payload, &buffer_payload, 64, FALSE, buffer_release };
    struct probe p = { .m = PTHREAD_MUTEX_INITIALIZER };
    struct fd_pollsource m[3];
    struct waker w;
    pthread_t t;
    struct fd_pollsource s[5] = {
        { .fd_Fd = ev, .fd_Events = FD_POLLIN },
        { .fd_Fd = 4000, .fd_Events = FD_POLLIN },
        { .fd_Fd = -5, .fd_Events = FD_POLLIN },
        { .fd_Fd = ev, .fd_Events = FD_POLLIN | FD_POLLOUT },
        { .fd_Fd = empty, .fd_Events = FD_POLLIN },
    };
    LONG ready = -1;
    double t0 = now_ms();
    /* an invalid number makes an indefinite wait a single scan */
    CHECK(POLL(s, 5, NULL, NULL, &ready) == 0 && ready == 3);
    CHECK(now_ms() - t0 < 50);
    CHECK(s[0].fd_Revents == FD_POLLIN && s[1].fd_Revents == FD_POLLNVAL &&
          s[2].fd_Revents == 0 && s[3].fd_Revents == (FD_POLLIN | FD_POLLOUT) &&
          s[4].fd_Revents == 0);
    /* owners mixed in one call: buffer (always ready), event, caller source */
    CHECK(export_buffer(&registry, &desc, NULL, 0, &buf) == 0);
    m[0] = (struct fd_pollsource){ .fd_Fd = buf, .fd_Events = FD_POLLIN | FD_POLLOUT };
    m[1] = (struct fd_pollsource){ .fd_Fd = empty, .fd_Events = FD_POLLIN };
    m[2] = (struct fd_pollsource){ .fd_Fd = 9, .fd_Events = FD_POLLIN, .fd_Poll = probe_poll, .fd_Object = &p };
    CHECK(POLL(m, 3, NULL, NULL, &ready2) == 0 && ready2 == 1 && m[0].fd_Revents == FD_POLLIN &&
          m[1].fd_Revents == 0 && m[2].fd_Revents == 0);
    /* without the buffer, the event wakes the wait and the probe stays quiet */
    w = (struct waker){ empty, 25, 0, NULL, 0 };
    pthread_create(&t, NULL, waker_thread, &w);
    CHECK(POLL(m + 1, 2, NULL, NULL, &ready2) == 0 && ready2 == 1 && m[1].fd_Revents == FD_POLLIN);
    pthread_join(t, NULL);
    CHECK(atomic_load(&p.arms) == atomic_load(&p.disarms));
    {
        LONG e;
        CHECK(hook_call(buf, 'c', NULL, 0, &e) == 0);
        CHECK(buffer_released == 1);
    }
    ev_close(ev);
    ev_close(empty);
}

static void case_caller_signal(void)
{
    LONG fd = event(0, 0);
    struct fd_pollsource s = { .fd_Fd = fd, .fd_Events = FD_POLLIN };
    struct waker w = { fd, 30, 0, FindTask(NULL), 1UL << 12 };
    ULONG sigs = 1UL << 12;
    LONG ready = -1;
    pthread_t t;
    pthread_create(&t, NULL, waker_thread, &w);
    CHECK(POLL(&s, 1, NULL, &sigs, &ready) == 0 && ready == 0 && sigs == (1UL << 12));
    pthread_join(t, NULL);
    CHECK(!(SetSignal(0, 0) & (1UL << 12)));
    /* a caller signal already pending ends the wait at once */
    Signal(FindTask(NULL), 1UL << 13);
    sigs = 1UL << 13;
    CHECK(POLL(&s, 1, NULL, &sigs, &ready) == 0 && ready == 0 && sigs == (1UL << 13));
    ev_close(fd);
}

static void *closer_thread(void *arg)
{
    LONG fd = *(LONG *)arg;
    usleep(30000);
    ev_close(fd);
    return NULL;
}
static void case_close_during_wait(void)
{
    int before = atomic_load(&allocations);
    LONG fd = event(0, 0), ready = -1;
    struct fd_pollsource s = { .fd_Fd = fd, .fd_Events = FD_POLLIN };
    struct timeval tv = { 0, 120000 };
    pthread_t t;
    pthread_create(&t, NULL, closer_thread, &fd);
    /* the lease keeps the old counter; close does not cancel the wait */
    CHECK(POLL(&s, 1, &tv, NULL, &ready) == 0 && ready == 0);
    pthread_join(t, NULL);
    CHECK(FD_GetOwner(fd) == FD_OWNER_NONE);
    CHECK(atomic_load(&allocations) == before);
    CHECK(atomic_load(&library_opens) == 0);
}

static void case_blocking_read(void)
{
    LONG fd = event(0, 0), e;
    struct waker w = { fd, 40, 0, NULL, 0 };
    pthread_t t;
    UQUAD v = 0;
    pthread_create(&t, NULL, waker_thread, &w);
    CHECK(ev_read(fd, &v, &e) == 8 && v == 1);
    pthread_join(t, NULL);
    ev_close(fd);
}

static LONG legacy_close(APTR data, LONG fd, LONG *error) { (void)data; *error = FD_Free(fd, 4) ; return *error ? -1 : 0; }
static void case_owner_without_poll(void)
{
    static const struct fd_hooks hooks = { .fdh_Version = FD_HOOKS_VERSION, .fdh_close = legacy_close };
    static int object;
    struct fd_pollsource s = { .fd_Events = FD_POLLIN };
    LONG fd, ready;
    CHECK(FD_SetOwnerHooks(4, &hooks) == 0);
    CHECK(FD_Alloc(3, 4, &object, &fd) == 0);
    s.fd_Fd = fd;
    CHECK(POLL(&s, 1, NULL, NULL, &ready) == EOPNOTSUPP && s.fd_Revents == 0);
    CHECK(FD_Free(fd, 4) == 0);
    CHECK(FD_SetOwnerHooks(4, NULL) == 0);
    /* a number reserved by an owner with no hooks at all is not invalid */
    CHECK(FD_Alloc(3, 4, &object, &fd) == 0);
    s.fd_Fd = fd;
    CHECK(POLL(&s, 1, NULL, NULL, &ready) == EOPNOTSUPP && s.fd_Revents == 0);
    CHECK(FD_Free(fd, 4) == 0);
}

static void case_many_and_failures(void)
{
    struct fd_pollsource s[20];
    LONG fds[20], ready;
    struct timeval zero = { 0, 0 };
    int i, before = atomic_load(&allocations);
    for (i = 0; i < 20; i++) {
        fds[i] = event(i & 1, FD_EVENT_NONBLOCK);
        s[i].fd_Fd = fds[i]; s[i].fd_Events = FD_POLLIN; s[i].fd_Poll = NULL;
    }
    CHECK(POLL(s, 20, &zero, NULL, &ready) == 0 && ready == 10);
    atomic_store(&fail_alloc_at, 1);
    CHECK(POLL(s, 20, &zero, NULL, &ready) == ENOMEM);
    atomic_store(&fail_alloc_at, 0);
    /* no free signal */
    for (i = 0; i < 20; i++) s[i].fd_Fd = (i & 1) ? -1 : fds[i];
    atomic_store(&deny_signals, 1);
    CHECK(POLL(s, 20, NULL, NULL, &ready) == EAGAIN);
    atomic_store(&deny_signals, 0);
    /* timer cannot be opened */
    atomic_store(&fail_open_device, 1);
    zero.tv_micro = 1000;
    CHECK(POLL(s, 20, &zero, NULL, &ready) == ENOMEM);
    CHECK(POLL(s, FD_POLL_MAX + 1, NULL, NULL, &ready) == EINVAL);
    CHECK(POLL(NULL, 1, NULL, NULL, &ready) == EINVAL);
    for (i = 0; i < 20; i++) ev_close(fds[i]);
    CHECK(atomic_load(&allocations) == before);
}

static void case_all_disarmed(void)
{
    LONG fd = event(0, 0), ready;
    struct fd_lease lease = {0};
    struct event_file *file;
    struct fd_pollsource s[3] = { { .fd_Fd = fd, .fd_Events = FD_POLLIN },
                                  { .fd_Fd = fd, .fd_Events = FD_POLLIN },
                                  { .fd_Fd = fd, .fd_Events = FD_POLLIN } };
    struct timeval tv = { 0, 20000 };
    CHECK(POLL(s, 3, &tv, NULL, &ready) == 0 && ready == 0);
    CHECK(FD_Acquire(fd, &lease) == 0);
    file = ((struct event_binding *)lease.data)->file;
    CHECK(list_empty(&file->waiters));
    FD_Release(&lease);
    ev_close(fd);
}

/* The end of a program closes what it left, and nothing else. */
static ULONG program_other;
static LONG program_fds[4];
static void *program_thread(void *arg)
{
    ULONG before = 7;
    /* a task starts out working for no program */
    program_fds[0] = event(0, 0);
    CHECK(FD_EnterProgram(*(ULONG *)arg, &before) && before == 0);
    program_fds[1] = event(0, 0);
    /* a program run inside this task, and back */
    CHECK(FD_EnterProgram(program_other, &before) && before == *(ULONG *)arg);
    program_fds[2] = event(0, 0);
    CHECK(FD_EnterProgram(before, NULL));
    program_fds[3] = event(0, 0);
    return NULL;
}
static LONG refusing_closes;
static LONG refusing_close(APTR data, LONG fd, LONG *error)
{
    (void)data; (void)fd;
    refusing_closes++;
    *error = EIO;
    return -1;
}
/* Someone else closes the number between the moment the end of the program
   found it and its close. */
struct raced { int retired; };
static LONG raced_retire(APTR data, APTR cookie)
{
    (void)cookie;
    ((struct raced *)data)->retired++;
    return 0;
}
static int raced_by_other;
static LONG raced_close(APTR data, LONG fd, LONG *error)
{
    LONG late;

    /* being closed: it cannot be kept by another program any more */
    CHECK(FD_Adopt(fd) == EBADF);
    if (raced_by_other)
    {
        CHECK(FD_RetireOwner(fd, 4, data, raced_retire, NULL, &late) == 0);
        CHECK(FD_GetOwner(fd) == FD_OWNER_NONE);
    }
    /* what this close was given still exists */
    CHECK(((struct raced *)data)->retired == 0);
    *error = FD_RetireOwner(fd, 4, data, raced_retire, NULL, &late);
    return *error ? -1 : 0;
}
static LONG shared_fd;
static atomic_int shared_start;
/* two threads leave together */
static void meet(void)
{
    atomic_fetch_add(&shared_start, 1);
    while (atomic_load(&shared_start) < 2)
        ;
}
static void *other_closer(void *arg)
{
    struct fd_lease lease = {0};
    LONG error;

    (void)arg;
    meet();
    if (FD_Acquire(shared_fd, &lease) == 0)
    {
        lease.hooks->fdh_close(lease.data, shared_fd, &error);
        FD_Release(&lease);
    }
    return NULL;
}
static void case_program_end_raced(void)
{
    static const struct fd_hooks racing = { .fdh_Version = FD_HOOKS_VERSION,
        .fdh_close = raced_close, .fdh_Flags = FDHF_PROGRAM };
    int before = atomic_load(&allocations), i;
    ULONG program = FD_NewProgram(), next = FD_NewProgram();
    struct raced object;
    pthread_t thread;
    LONG fd, kept;

    CHECK(FD_SetOwnerHooks(4, &racing) == 0);
    for (raced_by_other = 0; raced_by_other < 2; raced_by_other++)
    {
        object.retired = 0;
        CHECK(FD_EnterProgram(program, NULL));
        CHECK(FD_Alloc(3, 4, &object, &fd) == 0);
        CHECK(FD_EnterProgram(0, NULL));
        CHECK(FD_EndProgram(program) == (raced_by_other ? 0 : 1));
        CHECK(object.retired == 1 && FD_GetOwner(fd) == FD_OWNER_NONE);
    }
    CHECK(FD_SetOwnerHooks(4, NULL) == 0);

    /* no memory to close it safely: left for the next program that ends,
       unless one takes it */
    CHECK(FD_EnterProgram(program, NULL));
    fd = event(0, 0);
    kept = event(0, 0);
    CHECK(FD_EnterProgram(0, NULL));
    atomic_store(&fail_alloc_at, 1);
    CHECK(FD_EndProgram(program) == 1);
    atomic_store(&fail_alloc_at, 0);
    CHECK(FD_GetOwner(fd) == FD_OWNER_EVENT && FD_GetOwner(kept) == FD_OWNER_NONE);
    CHECK(FD_EndProgram(next) == 1 && FD_GetOwner(fd) == FD_OWNER_NONE);
    CHECK(FD_EnterProgram(program, NULL));
    kept = event(0, 0);
    atomic_store(&fail_alloc_at, 1);
    CHECK(FD_EndProgram(program) == 0);
    atomic_store(&fail_alloc_at, 0);
    CHECK(FD_EnterProgram(0, NULL));
    CHECK(FD_Adopt(kept) == 0);
    CHECK(FD_EndProgram(next) == 0 && FD_GetOwner(kept) == FD_OWNER_EVENT);
    ev_close(kept);

    /* and for real, on two threads */
    for (i = 0; i < 3000; i++)
    {
        CHECK(FD_EnterProgram(program, NULL));
        shared_fd = event(0, 0);
        CHECK(FD_EnterProgram(0, NULL));
        atomic_store(&shared_start, 0);
        CHECK(!pthread_create(&thread, NULL, other_closer, NULL));
        meet();
        FD_EndProgram(program);
        pthread_join(thread, NULL);
        CHECK(FD_GetOwner(shared_fd) == FD_OWNER_NONE);
    }
    CHECK(atomic_load(&allocations) == before);
    printf("case program-end-raced done\n");
}
static void case_program_end(void)
{
    static const struct fd_hooks refusing = { .fdh_Version = FD_HOOKS_VERSION,
        .fdh_close = refusing_close, .fdh_Flags = FDHF_PROGRAM };
    static const struct fd_hooks plain = { .fdh_Version = FD_HOOKS_VERSION,
        .fdh_close = refusing_close };
    static const struct fd_hooks old = { .fdh_Version = 2,
        .fdh_close = refusing_close, .fdh_Flags = FDHF_PROGRAM };
    int opens = atomic_load(&library_opens), object, i;
    ULONG program = FD_NewProgram(), before;
    struct fd_lease lease = {0};
    LONG fd, dup, adopted, refused, error, ready;
    pthread_t thread;

    program_other = FD_NewProgram();
    CHECK(program && program_other && program != program_other);
    CHECK(!pthread_create(&thread, NULL, program_thread, &program));
    pthread_join(thread, NULL);
    CHECK(FD_EnterProgram(program, &before) && before == 0);
    fd = event(1, 0);
    CHECK(hook_call(fd, 'f', (APTR)(IPTR)40, F_DUPFD, &error) == 40);
    dup = 40;
    /* an operation in progress outlives the number, not the counter */
    CHECK(FD_Acquire(fd, &lease) == 0);
    CHECK(FD_SetOwnerHooks(4, &refusing) == 0);
    CHECK(FD_Alloc(3, 4, &object, &refused) == 0);
    CHECK(FD_EnterProgram(program_other, NULL));
    adopted = program_fds[3];
    CHECK(FD_Adopt(adopted) == 0 && FD_Adopt(39) == EBADF && FD_Adopt(-1) == EBADF);
    CHECK(FD_EnterProgram(0, NULL));

    CHECK(FD_EndProgram(0) == 0);
    CHECK(FD_EndProgram(program) == 3);
    CHECK(refusing_closes == 1 && FD_GetOwner(refused) == 4);
    CHECK(FD_GetOwner(fd) == FD_OWNER_NONE && FD_GetOwner(dup) == FD_OWNER_NONE);
    CHECK(FD_GetOwner(program_fds[1]) == FD_OWNER_NONE);
    CHECK(FD_GetOwner(program_fds[0]) == FD_OWNER_EVENT);
    CHECK(FD_GetOwner(program_fds[2]) == FD_OWNER_EVENT);
    CHECK(FD_GetOwner(adopted) == FD_OWNER_EVENT);
    CHECK(FD_EndProgram(program) == 0 && refusing_closes == 1);
    FD_Release(&lease);
    CHECK(FD_EndProgram(program_other) == 2);
    CHECK(FD_GetOwner(adopted) == FD_OWNER_NONE);
    ev_close(program_fds[0]);
    CHECK(FD_Free(refused, 4) == 0);

    /* an owner that does not ask for it, by flag or by version, is left alone */
    for (i = 0; i < 2; i++)
    {
        CHECK(FD_SetOwnerHooks(4, i ? &old : &plain) == 0);
        CHECK(FD_EnterProgram(program, NULL));
        CHECK(FD_Reserve(50, 4, &object) == 0);
        CHECK(FD_EnterProgram(0, NULL));
        CHECK(FD_EndProgram(program) == 0 && refusing_closes == 1);
        CHECK(FD_Free(50, 4) == 0);
    }
    CHECK(FD_SetOwnerHooks(4, NULL) == 0);

    /* without memory for the task's storage nothing changes */
    atomic_store(&fail_storage, 1);
    before = 9;
    CHECK(!FD_EnterProgram(program, &before) && before == 9);
    atomic_store(&fail_storage, 0);
    fd = event(0, 0);
    CHECK(FD_EndProgram(program) == 0 && FD_GetOwner(fd) == FD_OWNER_EVENT);
    ev_close(fd);

    /* identities never repeat 0 */
    registry.fd_LastProgram = ~0U;
    CHECK(FD_NewProgram() == 1);
    CHECK(atomic_load(&library_opens) == opens);
    printf("case program-end done\n");
}

int main(void)
{
    InitSemaphore(&registry.fd_Lock);
    registry.fd_LibNode.lib_Version = 55;
    registry.fd_ProgramSlot = 3;
    registry.fd_OwnerHooks[FD_OWNER_BUFFER] = &fd_buffer_hooks;
    registry.fd_OwnerHooks[FD_OWNER_EVENT] = &fd_event_hooks;
    fixture_self = &registry.fd_LibNode;
    case_event_semantics();
    case_wake_latency();
    case_timeouts();
    case_probe_wake_and_spurious();
    case_invalid_and_mixed();
    case_caller_signal();
    case_close_during_wait();
    case_blocking_read();
    case_owner_without_poll();
    case_many_and_failures();
    case_all_disarmed();
    case_program_end();
    case_program_end_raced();
    CHECK(atomic_load(&library_opens) == 0);
    printf("READINESS_HOST result=%s failures=%d\n", failures ? "FAIL" : "PASS", failures);
    return failures != 0;
}
