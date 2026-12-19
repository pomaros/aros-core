/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    PTY:, the pseudo-terminal handler. Contract: <dos/tty.h>; the line
    discipline is ptyld.c.

    One dispatcher process is the device's handler (dn_Task): an open of
    "PTY:" creates a pseudo-terminal, a process of its own, and hands it
    the open packet; an open of "PTY:<unit>" is handed to that unit's
    process. From then on the handles talk to the unit's own port, as a
    CON: window's do. A unit serves its master and slave handles, the
    packets the programs on its slave send to their console (Open("*"),
    SetMode(), WaitForChar(), ACTION_POLL) and the terminal packets; it
    does file name completion for its line editor itself, so its DOS calls
    use its process port and its clients another one, as con-handler. It
    ends once its master is closed and no slave handle is left. Units run
    in parallel, on any CPU.
*/

#include <exec/types.h>
#include <exec/memory.h>
#include <exec/semaphores.h>
#include <exec/lists.h>
#include <exec/execbase.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/dostags.h>
#include <dos/filehandler.h>
#include <dos/poll.h>
#include <dos/pipe.h>
#include <dos/tty.h>
#include <devices/timer.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <aros/asmcall.h>
#include <aros/macros.h>
#include <signal.h>

#include "ptyld.h"

#define DEBUG 0
#include <aros/debug.h>

struct ExecBase *SysBase;
struct DosLibrary *DOSBase;

/* No C library here. */
static ULONG c_len(const void *s)
{
    const UBYTE *p = s;
    ULONG n = 0;

    while (p[n])
        n++;
    return n;
}

void *ptyld_alloc(size_t size)
{
    return AllocVec(size, MEMF_ANY);
}

void ptyld_free(void *mem)
{
    FreeVec(mem);
}

/* --- Units ---------------------------------------------------------------- */

struct pty;

/* One per handle (fh_Arg1), and per lock on a slave. */
struct pty_handle {
    struct pty *pty;
    BOOL master;
    BOOL nonblock;
};

struct pty {
    struct MinNode node;            /* in units, under units_lock */
    LONG unit;
    struct Process *proc;
    struct MsgPort *port;           /* the clients' port */
    struct DosPacket *create;       /* the open that created the unit */
    BOOL ready, failed;             /* reported in by the unit's process */
    struct Task *starter;           /* the dispatcher, told with start_mask */

    struct ptyld ld;
    struct ptyld_hooks hooks;
    LONG masters;                   /* master handles open */
    LONG slaves;                    /* slave handles and locks */
    BOOL master_gone;               /* the master was closed: hung up */
    BOOL slave_seen;                /* a slave was opened once */

    struct MinList slave_reads, slave_writes, master_reads, master_writes;
    ULONG slave_write_off, master_write_off;
    struct DosPacket *waitchar;
    struct MinList pollers;         /* armed struct DosPoll, dpl_Key = handle */
    ULONG master_state, slave_state;  /* readiness last reported */

    /* The break target: a task, known by its identity too. */
    struct Task *break_task;
    ULONG break_id;
    SIPTR break_arg;                /* as ACTION_CHANGE_SIGNAL gave it */

    /* The posixc program attached to the terminal (ACTION_TTY_SETPOSIX),
       through one of its slave handles, and the signals kept for it. */
    struct pty_handle *posix_handle;
    struct Task *posix_task;
    ULONG posix_id;
    ULONG posix_sigs;

    struct MsgPort *timer_port;
    struct timerequest *read_timer, *wait_timer;
    BOOL read_timer_on, read_timer_expired, wait_timer_on;
    ULONG input_serial, read_timer_serial;
};

static struct SignalSemaphore units_lock;
static struct MinList units;
/* A unit tells the dispatcher it runs. Not SIGF_SINGLE: a stray one would
   end the dispatcher's next wait for units_lock. */
static ULONG start_mask;

/* --- Packets ------------------------------------------------------------ */

static void replypkt2(struct DosPacket *dp, SIPTR res1, SIPTR res2)
{
    struct MsgPort *mp = dp->dp_Port;
    struct Message *mn = dp->dp_Link;

    mn->mn_Node.ln_Name = (char *)dp;
    dp->dp_Port = &((struct Process *)FindTask(NULL))->pr_MsgPort;
    dp->dp_Res1 = res1;
    dp->dp_Res2 = res2;
    PutMsg(mp, mn);
}

static void replypkt(struct DosPacket *dp, SIPTR res1)
{
    replypkt2(dp, res1, 0);
}

static struct DosPacket *head_packet(struct MinList *list)
{
    struct Node *node = (struct Node *)list->mlh_Head;

    return node->ln_Succ ? (struct DosPacket *)node->ln_Name : NULL;
}

static void queue_packet(struct MinList *list, struct DosPacket *dp)
{
    dp->dp_Link->mn_Node.ln_Name = (char *)dp;
    AddTail((struct List *)list, (struct Node *)dp->dp_Link);
}

static void unqueue_packet(struct DosPacket *dp)
{
    Remove((struct Node *)dp->dp_Link);
}

/* --- Breaks ------------------------------------------------------------- */

/* ACTION_CHANGE_SIGNAL gets a task (SetConsoleTask() users, con-handler's
   reading) or a process's pr_MsgPort (SystemTagList(), as on AmigaOS). */
static struct Task *break_target(SIPTR arg)
{
    struct MsgPort *port = (struct MsgPort *)arg;
    struct Process *pr = (struct Process *)((UBYTE *)arg - offsetof(struct Process, pr_MsgPort));

    if (arg && port->mp_Node.ln_Type == NT_MSGPORT && port->mp_SigTask == (APTR)pr)
        return (struct Task *)pr;
    return (struct Task *)arg;
}

static void set_break(struct pty *pty, struct Task *task)
{
    if (!task || task == pty->break_task)
        return;
    pty->break_task = task;
    pty->break_id = GetETaskID(task);
    pty->break_arg = 0;
}

static void send_break(struct pty *pty, ULONG signals)
{
    struct Task *task;

    if (!pty->break_task || !pty->break_id)
        return;
    D(bug("[PTY%ld] break 0x%lx to %p\n", (long)pty->unit, signals, pty->break_task));
    /* The task may have ended since: signal it only if it is still there. */
    Forbid();
    task = FindTaskByPID(pty->break_id);
    if (task == pty->break_task)
        Signal(task, signals);
    Permit();
}

/* A POSIX signal for the posixc program attached to the terminal: kept for
   it and announced with the break its posixc asks about. FALSE when no
   such program is there: the caller falls back on AmigaDOS breaks. */
static BOOL send_signal(struct pty *pty, int sig)
{
    struct Task *task;
    BOOL sent = FALSE;

    if (!pty->posix_task || sig < 1 || sig > 32)
        return FALSE;
    Forbid();
    task = FindTaskByPID(pty->posix_id);
    if (task == pty->posix_task) {
        pty->posix_sigs |= 1UL << (sig - 1);
        Signal(task, SIGBREAKF_CTRL_C);
        sent = TRUE;
    }
    Permit();
    D(bug("[PTY%ld] signal %d: %s\n", (long)pty->unit, sig, sent ? "kept" : "no program"));
    return sent;
}

/* Whether the break target is the attached posixc program, which takes
   signals rather than breaks. */
static BOOL target_is_posix(struct pty *pty)
{
    return pty->posix_task && pty->break_task == pty->posix_task;
}

static void ld_event(void *ctx, int ev)
{
    struct pty *pty = ctx;

    switch (ev) {
    case PTYLD_EV_INTR:
        if (!send_signal(pty, SIGINT) || !target_is_posix(pty))
            send_break(pty, SIGBREAKF_CTRL_C);
        break;
    case PTYLD_EV_BREAK_D:
        send_break(pty, SIGBREAKF_CTRL_D);
        break;
    case PTYLD_EV_BREAK_E:
        send_break(pty, SIGBREAKF_CTRL_E);
        break;
    case PTYLD_EV_BREAK_F:
        send_break(pty, SIGBREAKF_CTRL_F);
        break;
    case PTYLD_EV_QUIT:
        /* No AmigaDOS break means SIGQUIT or SIGTSTP. */
        send_signal(pty, SIGQUIT);
        break;
    case PTYLD_EV_SUSP:
        send_signal(pty, SIGTSTP);
        break;
    }
}

/* --- File name completion, as con-handler's (completion.c) ---------------- */

static void scan_dir(CONST_STRPTR dir, CONST_STRPTR pattern, struct ptyld_matches *m)
{
    struct FileInfoBlock *fib = AllocDosObject(DOS_FIB, NULL);
    BPTR lock;

    if (!fib)
        return;
    if ((lock = Lock(dir, SHARED_LOCK))) {
        if (Examine(lock, fib))
            while (ExNext(lock, fib))
                if (MatchPatternNoCase(pattern, fib->fib_FileName))
                    ptyld_add_match(m, (const uint8_t *)fib->fib_FileName,
                        c_len(fib->fib_FileName), fib->fib_DirEntryType > 0 ? '/' : 0);
        UnLock(lock);
    }
    FreeDosObject(DOS_FIB, fib);
}

static void scan_volumes(CONST_STRPTR pattern, struct ptyld_matches *m)
{
    ULONG flags = LDF_READ | LDF_VOLUMES | LDF_DEVICES | LDF_ASSIGNS;
    struct DosList *dl = LockDosList(flags);

    while ((dl = NextDosEntry(dl, flags & ~LDF_READ))) {
        CONST_STRPTR name = AROS_BSTR_ADDR(dl->dol_Name);

        if (MatchPatternNoCase(pattern, name))
            ptyld_add_match(m, (const uint8_t *)name, c_len(name), ':');
    }
    UnLockDosList(flags);
}

/* Names are relative to whoever waits for the line: usually the Shell. */
static int ld_complete(void *ctx, const uint8_t *word, uint32_t len, int withinfo,
                       struct ptyld_matches *matches, uint32_t *typed)
{
    struct pty *pty = ctx;
    struct DosPacket *dp = head_packet(&pty->slave_reads);
    UBYTE dirpart[PTYLD_MAX_NAME], filepart[PTYLD_MAX_NAME + 16];
    UBYTE pattern[2 * (PTYLD_MAX_NAME + 16) + 2];
    struct Task *task;
    CONST_STRPTR file;
    BPTR lock, olddir;
    LONG parsed;
    ULONG n, k;

    if (!dp || !dp->dp_Port || len >= PTYLD_MAX_NAME)
        return 0;
    task = dp->dp_Port->mp_SigTask;
    if (!task || task->tc_Node.ln_Type != NT_PROCESS)
        return 0;

    CopyMem((APTR)word, dirpart, len);
    dirpart[len] = 0;
    file = FilePart((STRPTR)dirpart);
    n = c_len(file);
    *typed = n;
    CopyMem((APTR)file, filepart, n + 1);
    *PathPart((STRPTR)dirpart) = 0;

    /* A name without wildcards matches as a prefix; .info files only on
       Shift-Tab. */
    parsed = ParsePatternNoCase((STRPTR)filepart, (STRPTR)pattern, sizeof(pattern));
    if (parsed == 0) {
        const char *suffix = withinfo ? "#?" : "~(#?.info)";

        for (k = 0; suffix[k]; k++)
            filepart[n + k] = suffix[k];
        filepart[n + k] = 0;
        parsed = ParsePatternNoCase((STRPTR)filepart, (STRPTR)pattern, sizeof(pattern));
    }
    if (parsed != 1)
        return 0;

    lock = DupLock(((struct Process *)task)->pr_CurrentDir);
    olddir = CurrentDir(lock);
    if (!dirpart[0])
        scan_volumes(pattern, matches);
    scan_dir(dirpart, pattern, matches);
    CurrentDir(olddir);
    if (lock)
        UnLock(lock);
    return 1;
}

/* --- Serving ---------------------------------------------------------------- */

static BOOL hung_up_for_master(struct pty *pty)
{
    return pty->slave_seen && pty->slaves == 0;
}

static ULONG master_state(struct pty *pty)
{
    ULONG st = 0;

    if (ptyld_output_pending(&pty->ld) || hung_up_for_master(pty))
        st |= DOSPOLL_IN;
    if (hung_up_for_master(pty))
        st |= DOSPOLL_HUP;
    else if (ptyld_input_room(&pty->ld) && !head_packet(&pty->master_writes))
        st |= DOSPOLL_OUT;
    return st;
}

static ULONG slave_state(struct pty *pty)
{
    ULONG st = 0;

    if (ptyld_readable(&pty->ld) || pty->master_gone)
        st |= DOSPOLL_IN;
    if (pty->master_gone)
        st |= DOSPOLL_HUP;
    else if (ptyld_output_room(&pty->ld) && !head_packet(&pty->slave_writes))
        st |= DOSPOLL_OUT;
    return st;
}

static void start_timer(struct timerequest *tr, ULONG micros)
{
    tr->tr_node.io_Command = TR_ADDREQUEST;
    tr->tr_time.tv_secs = micros / 1000000;
    tr->tr_time.tv_micro = micros % 1000000;
    SendIO((struct IORequest *)tr);
}

static void stop_timer(struct timerequest *tr, BOOL *on)
{
    if (*on) {
        AbortIO((struct IORequest *)tr);
        WaitIO((struct IORequest *)tr);
        *on = FALSE;
    }
}

static BOOL serve_slave_reads(struct pty *pty)
{
    struct DosPacket *dp;
    BOOL progress = FALSE;
    uint32_t ds;

    while ((dp = head_packet(&pty->slave_reads))) {
        int state = ptyld_read_state(&pty->ld, dp->dp_Arg3, pty->read_timer_expired, &ds);

        if (state == PTYLD_READ_WAIT && pty->master_gone)
            state = PTYLD_READ_NOW;
        if (state == PTYLD_READ_NOW) {
            unqueue_packet(dp);
            stop_timer(pty->read_timer, &pty->read_timer_on);
            pty->read_timer_expired = FALSE;
            replypkt(dp, ptyld_read_input(&pty->ld, (uint8_t *)dp->dp_Arg2, dp->dp_Arg3));
            progress = TRUE;
            continue;
        }
        /* VTIME: started for the read, or restarted by input that came. */
        if (ds && pty->timer_port
                && (!pty->read_timer_on || pty->read_timer_serial != pty->input_serial)
                && !pty->read_timer_expired) {
            stop_timer(pty->read_timer, &pty->read_timer_on);
            start_timer(pty->read_timer, ds * 100000);
            pty->read_timer_on = TRUE;
            pty->read_timer_serial = pty->input_serial;
        }
        break;
    }
    return progress;
}

static BOOL serve_slave_writes(struct pty *pty)
{
    struct DosPacket *dp;
    BOOL progress = FALSE;

    while ((dp = head_packet(&pty->slave_writes))) {
        ULONG n;

        if (pty->master_gone) {
            unqueue_packet(dp);
            replypkt2(dp, -1, ERROR_TTY_HANGUP);
            pty->slave_write_off = 0;
            progress = TRUE;
            continue;
        }
        n = ptyld_write_output(&pty->ld, (const uint8_t *)dp->dp_Arg2 + pty->slave_write_off,
                               dp->dp_Arg3 - pty->slave_write_off);
        if (n)
            progress = TRUE;
        pty->slave_write_off += n;
        if (pty->slave_write_off < (ULONG)dp->dp_Arg3)
            break;
        unqueue_packet(dp);
        pty->slave_write_off = 0;
        replypkt(dp, dp->dp_Arg3);
    }
    return progress;
}

static BOOL serve_master_reads(struct pty *pty)
{
    struct DosPacket *dp;
    BOOL progress = FALSE;

    while ((dp = head_packet(&pty->master_reads))) {
        if (ptyld_output_pending(&pty->ld)) {
            unqueue_packet(dp);
            replypkt(dp, ptyld_read_output(&pty->ld, (uint8_t *)dp->dp_Arg2, dp->dp_Arg3));
        } else if (hung_up_for_master(pty)) {
            unqueue_packet(dp);
            replypkt(dp, 0);
        } else {
            break;
        }
        progress = TRUE;
    }
    return progress;
}

static BOOL serve_master_writes(struct pty *pty)
{
    struct DosPacket *dp;
    BOOL progress = FALSE;

    while ((dp = head_packet(&pty->master_writes))) {
        ULONG n;

        if (hung_up_for_master(pty)) {
            unqueue_packet(dp);
            replypkt2(dp, -1, ERROR_TTY_HANGUP);
            pty->master_write_off = 0;
            progress = TRUE;
            continue;
        }
        n = ptyld_write_input(&pty->ld, (const uint8_t *)dp->dp_Arg2 + pty->master_write_off,
                              dp->dp_Arg3 - pty->master_write_off);
        if (n) {
            progress = TRUE;
            pty->input_serial++;
        }
        pty->master_write_off += n;
        if (pty->master_write_off < (ULONG)dp->dp_Arg3)
            break;
        unqueue_packet(dp);
        pty->master_write_off = 0;
        replypkt(dp, dp->dp_Arg3);
    }
    return progress;
}

static void serve_waitchar(struct pty *pty)
{
    if (pty->waitchar && (ptyld_input_pending(&pty->ld) || pty->master_gone)) {
        stop_timer(pty->wait_timer, &pty->wait_timer_on);
        replypkt(pty->waitchar, ptyld_input_pending(&pty->ld) ? DOSTRUE : DOSFALSE);
        pty->waitchar = NULL;
    }
}

static void notify_pollers(struct pty *pty)
{
    ULONG ms = master_state(pty), ss = slave_state(pty);
    ULONG mnew = ms & ~pty->master_state, snew = ss & ~pty->slave_state;
    struct DosPoll *poll;

    if (mnew || snew) {
        ForeachNode(&pty->pollers, poll) {
            struct pty_handle *h = poll->dpl_Key;
            ULONG fresh = h->master ? mnew : snew;

            if (fresh & (poll->dpl_Events | DOSPOLL_HUP | DOSPOLL_ERR))
                Signal(poll->dpl_Task, poll->dpl_Signals);
        }
    }
    pty->master_state = ms;
    pty->slave_state = ss;
}

/* Everything that can go on after a change, until nothing more does. */
static void progress(struct pty *pty)
{
    BOOL more;

    do {
        more = serve_master_writes(pty);
        more |= serve_slave_writes(pty);
        more |= serve_slave_reads(pty);
        more |= serve_master_reads(pty);
    } while (more);
    serve_waitchar(pty);
    notify_pollers(pty);
}

/* --- The packets ------------------------------------------------------------ */

static void do_poll(struct pty *pty, struct pty_handle *h, struct DosPacket *dp)
{
    struct DosPoll *poll = (struct DosPoll *)dp->dp_Arg2;

    switch (dp->dp_Arg3) {
    case DOSPOLL_DISARM:
        if (!poll) {
            replypkt2(dp, 0, ERROR_REQUIRED_ARG_MISSING);
            break;
        }
        if (poll->dpl_Key) {
            Remove((struct Node *)&poll->dpl_Node);
            poll->dpl_Key = NULL;
        }
        replypkt2(dp, DOSPOLL_OK, 0);
        break;
    case DOSPOLL_ARM:
        if (!poll || !poll->dpl_Task) {
            replypkt2(dp, 0, ERROR_REQUIRED_ARG_MISSING);
            break;
        }
        if (poll->dpl_Key) {
            replypkt2(dp, 0, ERROR_OBJECT_IN_USE);
            break;
        }
        poll->dpl_Key = h;
        AddTail((struct List *)&pty->pollers, (struct Node *)&poll->dpl_Node);
        /* fall through: the state, after arming */
    case DOSPOLL_QUERY:
        replypkt2(dp, DOSPOLL_OK | (h->master ? master_state(pty) : slave_state(pty)), 0);
        break;
    default:
        replypkt2(dp, 0, ERROR_BAD_NUMBER);
        break;
    }
}

/* Armed through a handle that goes: let go and wake the waiter. */
static void drop_pollers(struct pty *pty, struct pty_handle *h)
{
    struct DosPoll *poll, *next;

    ForeachNodeSafe(&pty->pollers, poll, next) {
        if (!h || poll->dpl_Key == h) {
            Remove((struct Node *)&poll->dpl_Node);
            poll->dpl_Key = NULL;
            Signal(poll->dpl_Task, poll->dpl_Signals);
        }
    }
}

/* Packets of one handle still queued as it closes (another thread of the
   program closed it): answered as a closed handle's. */
static void drop_packets(struct MinList *list, struct pty_handle *h, SIPTR res1, SIPTR res2)
{
    struct Node *node, *next;

    ForeachNodeSafe(list, node, next) {
        struct DosPacket *dp = (struct DosPacket *)node->ln_Name;

        if ((struct pty_handle *)dp->dp_Arg1 == h) {
            Remove(node);
            replypkt2(dp, res1, res2);
        }
    }
}

static void hang_up(struct pty *pty)
{
    D(bug("[PTY%ld] master closed, %ld slaves\n", (long)pty->unit, (long)pty->slaves));
    pty->master_gone = TRUE;
    ptyld_end_input(&pty->ld);
    /* SIGHUP; to an AmigaDOS program, the breaks of a console window's
       close. */
    if (!send_signal(pty, SIGHUP) || !target_is_posix(pty))
        send_break(pty, SIGBREAKF_CTRL_C | SIGBREAKF_CTRL_D);
}

static void close_handle(struct pty *pty, struct pty_handle *h)
{
    drop_pollers(pty, h);
    if (h == pty->posix_handle) {
        pty->posix_handle = NULL;
        pty->posix_task = NULL;
        pty->posix_sigs = 0;
    }
    if (h->master) {
        drop_packets(&pty->master_reads, h, 0, 0);
        drop_packets(&pty->master_writes, h, -1, ERROR_TTY_HANGUP);
        pty->master_write_off = 0;
        if (--pty->masters == 0)
            hang_up(pty);
    } else {
        drop_packets(&pty->slave_reads, h, 0, 0);
        drop_packets(&pty->slave_writes, h, -1, ERROR_TTY_HANGUP);
        pty->slave_write_off = 0;
        if (--pty->slaves == 0) {
            /* ACTION_WAIT_CHAR names no handle: the last slave answers it. */
            if (pty->waitchar) {
                stop_timer(pty->wait_timer, &pty->wait_timer_on);
                replypkt(pty->waitchar, DOSFALSE);
                pty->waitchar = NULL;
            }
            /* Nobody uses the terminal any more: its hangup or a later
               key breaks no program that once read or wrote it. */
            pty->break_task = NULL;
            pty->break_id = 0;
            pty->break_arg = 0;
        }
    }
    FreeMem(h, sizeof(*h));
}

static struct pty_handle *new_handle(struct pty *pty, BOOL master)
{
    struct pty_handle *h = AllocMem(sizeof(*h), MEMF_PUBLIC | MEMF_CLEAR);

    if (h) {
        h->pty = pty;
        h->master = master;
        if (master)
            pty->masters++;
        else {
            pty->slaves++;
            pty->slave_seen = TRUE;
        }
    }
    return h;
}

static void do_open(struct pty *pty, struct DosPacket *dp)
{
    struct FileHandle *fh = BADDR(dp->dp_Arg1);
    BOOL master = dp == pty->create;
    struct pty_handle *h;

    pty->create = NULL;
    if (!master && pty->master_gone) {
        replypkt2(dp, DOSFALSE, ERROR_OBJECT_NOT_FOUND);
        return;
    }
    h = new_handle(pty, master);
    if (!h) {
        replypkt2(dp, DOSFALSE, ERROR_NO_FREE_STORE);
        return;
    }
    fh->fh_Interactive = DOSTRUE;
    fh->fh_Arg1 = (SIPTR)h;
    /* Talk to the unit from now on, not to the dispatcher. */
    fh->fh_Type = pty->port;
    D(bug("[PTY%ld] open %s\n", (long)pty->unit, master ? "master" : "slave"));
    replypkt(dp, DOSTRUE);
}

static void copy_modes_out(const struct ptyld_modes *m, struct TTYModes *t)
{
    ULONG i;

    t->tm_IFlag = m->iflag;
    t->tm_OFlag = m->oflag;
    t->tm_CFlag = m->cflag;
    t->tm_LFlag = m->lflag;
    for (i = 0; i < TTY_NCCS; i++)
        t->tm_CC[i] = m->cc[i];
}

static void copy_modes_in(const struct TTYModes *t, struct ptyld_modes *m)
{
    ULONG i;

    m->iflag = t->tm_IFlag;
    m->oflag = t->tm_OFlag;
    m->cflag = t->tm_CFlag;
    m->lflag = t->tm_LFlag;
    for (i = 0; i < TTY_NCCS; i++)
        m->cc[i] = t->tm_CC[i];
}

static void handle_packet(struct pty *pty, struct DosPacket *dp)
{
    struct pty_handle *h = (struct pty_handle *)dp->dp_Arg1;
    struct FileLock *fl;

    dp->dp_Res2 = 0;
    switch (dp->dp_Type) {
    case ACTION_FINDINPUT:
    case ACTION_FINDOUTPUT:
    case ACTION_FINDUPDATE:
        do_open(pty, dp);
        break;

    case ACTION_FH_FROM_LOCK:
        fl = BADDR(dp->dp_Arg2);
        if (fl->fl_Task != pty->port || !fl->fl_Key) {
            replypkt2(dp, DOSFALSE, ERROR_OBJECT_NOT_FOUND);
            break;
        }
        {
            struct FileHandle *fh = BADDR(dp->dp_Arg1);

            /* The lock's reference becomes the handle's. */
            h = (struct pty_handle *)fl->fl_Key;
            FreeMem(fl, sizeof(*fl));
            fh->fh_Interactive = DOSTRUE;
            fh->fh_Arg1 = (SIPTR)h;
            fh->fh_Type = pty->port;
            replypkt(dp, DOSTRUE);
        }
        break;

    case ACTION_COPY_DIR_FH:
        if (h->master || pty->master_gone) {
            replypkt2(dp, (SIPTR)BNULL, ERROR_ACTION_NOT_KNOWN);
            break;
        }
        fl = AllocMem(sizeof(*fl), MEMF_CLEAR | MEMF_PUBLIC);
        h = new_handle(pty, FALSE);
        if (!fl || !h) {
            if (fl)
                FreeMem(fl, sizeof(*fl));
            if (h) {
                pty->slaves--;
                FreeMem(h, sizeof(*h));
            }
            replypkt2(dp, (SIPTR)BNULL, ERROR_NO_FREE_STORE);
            break;
        }
        fl->fl_Task = pty->port;
        fl->fl_Access = ACCESS_READ;
        fl->fl_Key = (IPTR)h;
        replypkt(dp, (SIPTR)MKBADDR(fl));
        break;

    case ACTION_FREE_LOCK:
        fl = BADDR(dp->dp_Arg1);
        if (fl && fl->fl_Key)
            close_handle(pty, (struct pty_handle *)fl->fl_Key);
        if (fl)
            FreeMem(fl, sizeof(*fl));
        replypkt(dp, DOSTRUE);
        break;

    case ACTION_END:
        close_handle(pty, h);
        replypkt(dp, DOSTRUE);
        break;

    case ACTION_READ:
        if (dp->dp_Arg3 <= 0) {
            replypkt(dp, 0);
            break;
        }
        if (h->master) {
            queue_packet(&pty->master_reads, dp);
            if (h->nonblock && head_packet(&pty->master_reads) == dp
                    && !ptyld_output_pending(&pty->ld) && !hung_up_for_master(pty)) {
                unqueue_packet(dp);
                replypkt2(dp, -1, ERROR_PIPE_WOULD_BLOCK);
            }
        } else {
            uint32_t ds;

            set_break(pty, dp->dp_Port ? dp->dp_Port->mp_SigTask : NULL);
            queue_packet(&pty->slave_reads, dp);
            if (h->nonblock && head_packet(&pty->slave_reads) == dp && !pty->master_gone
                    && ptyld_read_state(&pty->ld, dp->dp_Arg3, 0, &ds) != PTYLD_READ_NOW) {
                unqueue_packet(dp);
                replypkt2(dp, -1, ERROR_PIPE_WOULD_BLOCK);
            }
        }
        break;

    case ACTION_WRITE:
        if (dp->dp_Arg3 <= 0) {
            replypkt(dp, 0);
            break;
        }
        if (h->master) {
            BOOL first = !head_packet(&pty->master_writes);

            queue_packet(&pty->master_writes, dp);
            if (h->nonblock && first && !hung_up_for_master(pty)) {
                ULONG n = ptyld_write_input(&pty->ld, (const uint8_t *)dp->dp_Arg2, dp->dp_Arg3);

                if (n)
                    pty->input_serial++;
                unqueue_packet(dp);
                if (n)
                    replypkt(dp, n);
                else
                    replypkt2(dp, -1, ERROR_PIPE_WOULD_BLOCK);
            }
        } else {
            BOOL first = !head_packet(&pty->slave_writes);

            set_break(pty, dp->dp_Port ? dp->dp_Port->mp_SigTask : NULL);
            queue_packet(&pty->slave_writes, dp);
            if (h->nonblock && first && !pty->master_gone) {
                ULONG n = ptyld_write_output(&pty->ld, (const uint8_t *)dp->dp_Arg2, dp->dp_Arg3);

                unqueue_packet(dp);
                if (n)
                    replypkt(dp, n);
                else
                    replypkt2(dp, -1, ERROR_PIPE_WOULD_BLOCK);
            }
        }
        break;

    /* SetMode() and WaitForChar() name no handle (Arg1 is the mode, the
       timeout): they are the console's, the slave side's. */
    case ACTION_SCREEN_MODE:
        ptyld_set_conmode(&pty->ld, dp->dp_Arg1 == 0 ? 0 : dp->dp_Arg1 == 2 ? 2 : 1);
        D(bug("[PTY%ld] mode %ld\n", (long)pty->unit, (long)dp->dp_Arg1));
        replypkt(dp, DOSTRUE);
        break;

    case ACTION_CHANGE_SIGNAL: {
        SIPTR old = pty->break_arg ? pty->break_arg : (SIPTR)pty->break_task;

        if (dp->dp_Arg2) {
            pty->break_task = NULL;
            set_break(pty, break_target(dp->dp_Arg2));
            pty->break_arg = dp->dp_Arg2;
        }
        replypkt2(dp, DOSTRUE, old);
        break;
    }

    case ACTION_POLL:
        do_poll(pty, h, dp);
        break;

    case ACTION_PIPE_SET_NONBLOCK:
        h->nonblock = dp->dp_Arg2 != 0;
        replypkt(dp, DOSTRUE);
        break;

    case ACTION_WAIT_CHAR:
        if (ptyld_input_pending(&pty->ld))
            replypkt(dp, DOSTRUE);
        else if (dp->dp_Arg1 == 0 || pty->master_gone || pty->waitchar || !pty->timer_port)
            replypkt(dp, DOSFALSE);
        else {
            start_timer(pty->wait_timer, dp->dp_Arg1);
            pty->wait_timer_on = TRUE;
            pty->waitchar = dp;
        }
        break;

    case ACTION_IS_FILESYSTEM:
        replypkt(dp, DOSFALSE);
        break;

    case ACTION_DISK_INFO: {
        struct InfoData *id = BADDR(dp->dp_Arg1);
        ULONG i;

        for (i = 0; i < sizeof(*id); i++)
            ((UBYTE *)id)[i] = 0;
        id->id_DiskType = pty->ld.conmode == 2 ? AROS_MAKE_ID('X', 'T', 'R', 'M')
                        : pty->ld.conmode      ? AROS_MAKE_ID('R', 'A', 'W', 0)
                                               : AROS_MAKE_ID('C', 'O', 'N', 0);
        /* There is no window to hand out. */
        replypkt(dp, DOSTRUE);
        break;
    }

    case ACTION_SEEK:
        /* DOSTRUE, as con-handler and the Guru Book have it. */
        replypkt2(dp, DOSTRUE, ERROR_ACTION_NOT_KNOWN);
        break;

    case ACTION_TTY_GETATTR:
        copy_modes_out(&pty->ld.cur, (struct TTYModes *)dp->dp_Arg2);
        replypkt(dp, DOSTRUE);
        break;

    case ACTION_TTY_SETATTR: {
        struct ptyld_modes m;

        copy_modes_in((const struct TTYModes *)dp->dp_Arg2, &m);
        if (dp->dp_Arg3 == TCSAFLUSH)
            ptyld_flush(&pty->ld, TCIFLUSH);
        ptyld_set_modes(&pty->ld, &m);
        replypkt(dp, DOSTRUE);
        break;
    }

    case ACTION_TTY_GETWINSIZE: {
        struct TTYWinSize *ws = (struct TTYWinSize *)dp->dp_Arg2;

        ws->tw_Rows = pty->ld.rows;
        ws->tw_Cols = pty->ld.cols;
        ws->tw_XPixel = pty->ld.xpixel;
        ws->tw_YPixel = pty->ld.ypixel;
        replypkt(dp, DOSTRUE);
        break;
    }

    case ACTION_TTY_SETWINSIZE: {
        const struct TTYWinSize *ws = (const struct TTYWinSize *)dp->dp_Arg2;
        BOOL changed = ws->tw_Rows != pty->ld.rows || ws->tw_Cols != pty->ld.cols
                    || ws->tw_XPixel != pty->ld.xpixel || ws->tw_YPixel != pty->ld.ypixel;

        ptyld_set_winsize(&pty->ld, ws->tw_Rows, ws->tw_Cols, ws->tw_XPixel, ws->tw_YPixel);
        replypkt(dp, DOSTRUE);
        /* An AmigaDOS program asks for the size (CSI 0 SPACE q). */
#ifdef SIGWINCH
        if (changed)
            send_signal(pty, SIGWINCH);
#else
        (void)changed;
#endif
        break;
    }

    case ACTION_TTY_INFO: {
        struct TTYInfo *ti = (struct TTYInfo *)dp->dp_Arg2;

        ti->ti_Unit = pty->unit;
        ti->ti_Flags = (h->master ? TTYF_MASTER : 0)
                     | ((h->master ? hung_up_for_master(pty) : pty->master_gone) ? TTYF_HANGUP : 0);
        ti->ti_InQueue = ptyld_input_pending(&pty->ld);
        ti->ti_OutQueue = ptyld_output_pending(&pty->ld);
        replypkt(dp, DOSTRUE);
        break;
    }

    case ACTION_TTY_FLUSH:
        if (dp->dp_Arg2 != TCIFLUSH && dp->dp_Arg2 != TCOFLUSH && dp->dp_Arg2 != TCIOFLUSH) {
            replypkt2(dp, DOSFALSE, ERROR_BAD_NUMBER);
            break;
        }
        ptyld_flush(&pty->ld, dp->dp_Arg2);
        replypkt(dp, DOSTRUE);
        break;

    case ACTION_TTY_GETDISC:
        replypkt2(dp, DOSTRUE, pty->ld.disc);
        break;

    case ACTION_TTY_SETDISC:
        if (dp->dp_Arg2 != TTYDISC_TTY && dp->dp_Arg2 != TTYDISC_AMIGA) {
            replypkt2(dp, DOSFALSE, ERROR_BAD_NUMBER);
            break;
        }
        ptyld_set_disc(&pty->ld, dp->dp_Arg2);
        replypkt(dp, DOSTRUE);
        break;

    case ACTION_TTY_SIGNAL:
        if (!h->master) {
            replypkt2(dp, DOSFALSE, ERROR_OBJECT_WRONG_TYPE);
            break;
        }
        /* A POSIX program gets the signal; an AmigaDOS program the break
           that stands for it, if one does. */
        if (dp->dp_Arg2 == SIGINT) {
            if (!send_signal(pty, SIGINT) || !target_is_posix(pty))
                send_break(pty, SIGBREAKF_CTRL_C);
            replypkt(dp, DOSTRUE);
        } else if (dp->dp_Arg2 <= 0 || dp->dp_Arg2 > 32) {
            replypkt2(dp, DOSFALSE, ERROR_BAD_NUMBER);
        } else if (send_signal(pty, dp->dp_Arg2)) {
            replypkt(dp, DOSTRUE);
        } else if (dp->dp_Arg2 == SIGTERM || dp->dp_Arg2 == SIGKILL) {
            send_break(pty, SIGBREAKF_CTRL_C);
            replypkt(dp, DOSTRUE);
        } else if (dp->dp_Arg2 == SIGHUP) {
            send_break(pty, SIGBREAKF_CTRL_C | SIGBREAKF_CTRL_D);
            replypkt(dp, DOSTRUE);
        } else {
            replypkt2(dp, DOSFALSE, ERROR_NOT_IMPLEMENTED);
        }
        break;

    case ACTION_TTY_SETPOSIX: {
        struct Task *task = dp->dp_Port ? dp->dp_Port->mp_SigTask : NULL;

        if (!h || h->master || !task) {
            replypkt2(dp, DOSFALSE, ERROR_OBJECT_WRONG_TYPE);
            break;
        }
        pty->posix_handle = h;
        pty->posix_task = task;
        pty->posix_id = GetETaskID(task);
        pty->posix_sigs = 0;
        replypkt(dp, DOSTRUE);
        break;
    }

    case ACTION_TTY_TAKESIGNALS: {
        struct Task *task = dp->dp_Port ? dp->dp_Port->mp_SigTask : NULL;
        ULONG sigs = 0;

        if (task && task == pty->posix_task) {
            sigs = pty->posix_sigs;
            pty->posix_sigs = 0;
        }
        replypkt2(dp, DOSTRUE, sigs);
        break;
    }

    case ACTION_TTY_ENDINPUT:
        if (!h->master) {
            replypkt2(dp, DOSFALSE, ERROR_OBJECT_WRONG_TYPE);
            break;
        }
        ptyld_end_input(&pty->ld);
        replypkt(dp, DOSTRUE);
        break;

    default:
        D(bug("[PTY%ld] unknown action %ld\n", (long)pty->unit, (long)dp->dp_Type));
        replypkt2(dp, DOSFALSE, ERROR_ACTION_NOT_KNOWN);
        break;
    }
}

/* --- A unit's process ------------------------------------------------------- */

static BOOL open_timers(struct pty *pty)
{
    pty->timer_port = CreateMsgPort();
    if (!pty->timer_port)
        return FALSE;
    pty->read_timer = (struct timerequest *)CreateIORequest(pty->timer_port,
                                                            sizeof(struct timerequest));
    pty->wait_timer = (struct timerequest *)CreateIORequest(pty->timer_port,
                                                            sizeof(struct timerequest));
    if (pty->read_timer && pty->wait_timer
            && OpenDevice((CONST_STRPTR)TIMERNAME, UNIT_MICROHZ,
                          (struct IORequest *)pty->read_timer, 0) == 0) {
        /* The second request shares the unit the first one opened. */
        pty->wait_timer->tr_node.io_Device = pty->read_timer->tr_node.io_Device;
        pty->wait_timer->tr_node.io_Unit = pty->read_timer->tr_node.io_Unit;
        return TRUE;
    }
    if (pty->read_timer)
        DeleteIORequest((struct IORequest *)pty->read_timer);
    if (pty->wait_timer)
        DeleteIORequest((struct IORequest *)pty->wait_timer);
    DeleteMsgPort(pty->timer_port);
    pty->timer_port = NULL;
    return FALSE;
}

static void close_timers(struct pty *pty)
{
    if (!pty->timer_port)
        return;
    stop_timer(pty->read_timer, &pty->read_timer_on);
    stop_timer(pty->wait_timer, &pty->wait_timer_on);
    CloseDevice((struct IORequest *)pty->read_timer);
    DeleteIORequest((struct IORequest *)pty->read_timer);
    DeleteIORequest((struct IORequest *)pty->wait_timer);
    DeleteMsgPort(pty->timer_port);
}

static void unit_run(struct pty *pty)
{
    ULONG port_mask, timer_mask;
    struct Task *starter = pty->starter;

    NEWLIST((struct List *)&pty->slave_reads);
    NEWLIST((struct List *)&pty->slave_writes);
    NEWLIST((struct List *)&pty->master_reads);
    NEWLIST((struct List *)&pty->master_writes);
    NEWLIST((struct List *)&pty->pollers);
    pty->hooks.ctx = pty;
    pty->hooks.event = ld_event;
    pty->hooks.complete = ld_complete;
    ptyld_init(&pty->ld, &pty->hooks);

    pty->port = CreateMsgPort();
    if (!pty->port || !open_timers(pty)) {
        if (pty->port)
            DeleteMsgPort(pty->port);
        pty->port = NULL;
        pty->failed = TRUE;
        /* The dispatcher frees the unit once it runs again. */
        Forbid();
        Signal(starter, start_mask);
        return;
    }
    port_mask = 1UL << pty->port->mp_SigBit;
    timer_mask = 1UL << pty->timer_port->mp_SigBit;
    pty->ready = TRUE;
    Signal(starter, start_mask);

    for (;;) {
        struct Message *mn;
        ULONG sigs = Wait(port_mask | timer_mask);

        if (sigs & timer_mask) {
            while ((mn = GetMsg(pty->timer_port))) {
                if (mn == &pty->read_timer->tr_node.io_Message) {
                    pty->read_timer_on = FALSE;
                    pty->read_timer_expired = TRUE;
                } else if (mn == &pty->wait_timer->tr_node.io_Message) {
                    pty->wait_timer_on = FALSE;
                    if (pty->waitchar) {
                        replypkt(pty->waitchar, DOSFALSE);
                        pty->waitchar = NULL;
                    }
                }
            }
        }
        while ((mn = GetMsg(pty->port)))
            handle_packet(pty, (struct DosPacket *)mn->mn_Node.ln_Name);
        progress(pty);

        if (pty->masters == 0 && pty->slaves == 0) {
            /* Leave the registry, unless an open is on its way. */
            BOOL done = FALSE;

            ObtainSemaphore(&units_lock);
            if (IsListEmpty(&pty->port->mp_MsgList)) {
                Remove((struct Node *)&pty->node);
                done = TRUE;
            }
            ReleaseSemaphore(&units_lock);
            if (done)
                break;
        }
    }

    D(bug("[PTY%ld] gone\n", (long)pty->unit));
    drop_pollers(pty, NULL);
    close_timers(pty);
    ptyld_free_all(&pty->ld);
    DeleteMsgPort(pty->port);
    FreeMem(pty, sizeof(*pty));
}

static AROS_PROCH(unit_entry, argstr, argsize, sysBase)
{
    AROS_PROCFUNC_INIT

    (void)argstr;
    (void)argsize;
    (void)sysBase;
    unit_run((struct pty *)FindTask(NULL)->tc_UserData);
    return 0;

    AROS_PROCFUNC_EXIT
}

/* --- The dispatcher ------------------------------------------------------- */

static LONG free_unit_number(void)
{
    LONG n = 0;
    struct pty *pty;
    BOOL taken;

    do {
        taken = FALSE;
        ForeachNode(&units, pty)
            if (pty->unit == n) {
                taken = TRUE;
                n++;
                break;
            }
    } while (taken);
    return n;
}

static void create_unit(struct DosPacket *dp)
{
    struct pty *pty = AllocMem(sizeof(*pty), MEMF_PUBLIC | MEMF_CLEAR);
    struct Process *me = (struct Process *)FindTask(NULL);
    UBYTE name[24] = "PTY unit ";
    LONG n, i, k;

    if (!pty) {
        replypkt2(dp, DOSFALSE, ERROR_NO_FREE_STORE);
        return;
    }
    ObtainSemaphore(&units_lock);
    pty->unit = free_unit_number();
    ReleaseSemaphore(&units_lock);
    pty->create = dp;
    pty->starter = &me->pr_Task;

    /* "PTY unit <n>" */
    {
        UBYTE digits[12];

        n = pty->unit;
        k = 0;
        do {
            digits[k++] = '0' + n % 10;
            n /= 10;
        } while (n);
        for (i = 9; k; )
            name[i++] = digits[--k];
        name[i] = 0;
    }

    SetSignal(0, start_mask);
    pty->proc = CreateNewProcTags(
        NP_Entry,       (IPTR)unit_entry,
        NP_Name,        (IPTR)name,
        NP_UserData,    (IPTR)pty,
        NP_Priority,    me->pr_Task.tc_Node.ln_Pri,
        NP_StackSize,   16384,
        NP_WindowPtr,   (IPTR)-1,
        NP_ConsoleTask, (IPTR)NULL,
        NP_Input,       BNULL,
        NP_Output,      BNULL,
        NP_CloseInput,  FALSE,
        NP_CloseOutput, FALSE,
        TAG_DONE);
    if (pty->proc)
        while (!pty->ready && !pty->failed)
            Wait(start_mask);
    if (!pty->proc || pty->failed) {
        FreeMem(pty, sizeof(*pty));
        replypkt2(dp, DOSFALSE, ERROR_NO_FREE_STORE);
        return;
    }
    ObtainSemaphore(&units_lock);
    AddTail((struct List *)&units, (struct Node *)&pty->node);
    /* The unit opens its master from this packet. */
    PutMsg(pty->port, dp->dp_Link);
    ReleaseSemaphore(&units_lock);
}

static void open_unit(struct DosPacket *dp, CONST_STRPTR digits)
{
    struct pty *pty;
    LONG unit = 0;
    BOOL found = FALSE;

    for (; *digits; digits++) {
        if (*digits < '0' || *digits > '9' || unit > 99999) {
            replypkt2(dp, DOSFALSE, ERROR_OBJECT_NOT_FOUND);
            return;
        }
        unit = unit * 10 + (*digits - '0');
    }
    ObtainSemaphore(&units_lock);
    ForeachNode(&units, pty)
        if (pty->unit == unit) {
            dp->dp_Link->mn_Node.ln_Name = (char *)dp;
            PutMsg(pty->port, dp->dp_Link);
            found = TRUE;
            break;
        }
    ReleaseSemaphore(&units_lock);
    if (!found)
        replypkt2(dp, DOSFALSE, ERROR_OBJECT_NOT_FOUND);
}

static void dispatch(struct DosPacket *dp)
{
    switch (dp->dp_Type) {
    case ACTION_FINDINPUT:
    case ACTION_FINDOUTPUT:
    case ACTION_FINDUPDATE: {
        UBYTE name[64];
        CONST_STRPTR unit;
        BSTR bname = (BSTR)dp->dp_Arg3;
        ULONG len = c_len(AROS_BSTR_ADDR(bname)), i;

        if (len >= sizeof(name)) {
            replypkt2(dp, DOSFALSE, ERROR_OBJECT_NOT_FOUND);
            break;
        }
        CopyMem(AROS_BSTR_ADDR(bname), name, len);
        name[len] = 0;
        /* After the device name: nothing for a new terminal, or a unit. */
        unit = name;
        for (i = 0; i < len; i++)
            if (name[i] == ':')
                unit = name + i + 1;
        if (*unit == 0)
            create_unit(dp);
        else
            open_unit(dp, unit);
        break;
    }
    case ACTION_IS_FILESYSTEM:
        replypkt(dp, DOSFALSE);
        break;
    default:
        replypkt2(dp, DOSFALSE, ERROR_ACTION_NOT_KNOWN);
        break;
    }
}

__startup static AROS_PROCH(pty_main, argstr, argsize, sysBase)
{
    AROS_PROCFUNC_INIT

    struct Process *me;
    struct DosPacket *dp;
    struct DeviceNode *dn;

    (void)argstr;
    (void)argsize;
    SysBase = sysBase;
    me = (struct Process *)FindTask(NULL);
    WaitPort(&me->pr_MsgPort);
    dp = (struct DosPacket *)GetMsg(&me->pr_MsgPort)->mn_Node.ln_Name;

    DOSBase = (struct DosLibrary *)OpenLibrary((CONST_STRPTR)"dos.library", 0);
    if (!DOSBase) {
        replypkt2(dp, DOSFALSE, ERROR_INVALID_RESIDENT_LIBRARY);
        return RETURN_FAIL;
    }
    InitSemaphore(&units_lock);
    NEWLIST((struct List *)&units);
    {
        BYTE sig = AllocSignal(-1);

        if (sig == -1) {
            CloseLibrary((struct Library *)DOSBase);
            replypkt2(dp, DOSFALSE, ERROR_NO_FREE_STORE);
            return RETURN_FAIL;
        }
        start_mask = 1UL << sig;
    }

    /* Every open of PTY: comes here from now on. */
    dn = BADDR(dp->dp_Arg3);
    dn->dn_Task = &me->pr_MsgPort;
    replypkt(dp, DOSTRUE);

    for (;;) {
        struct Message *mn;

        WaitPort(&me->pr_MsgPort);
        while ((mn = GetMsg(&me->pr_MsgPort)))
            dispatch((struct DosPacket *)mn->mn_Node.ln_Name);
    }

    return RETURN_OK;

    AROS_PROCFUNC_EXIT
}
