/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.
*/
#ifndef DOS_TTY_H
#define DOS_TTY_H

#include <exec/types.h>

/*
    Terminals: the packets of PTY:, the pseudo-terminal handler (L:pty-handler,
    DEVS:DOSDrivers/PTY), which a console handler may also answer.

    A pseudo-terminal is a pair. Open("PTY:", MODE_READWRITE) creates one and
    returns its master: what the master writes is the terminal's input
    (keys), what it reads is the terminal's output (the screen). The slave is
    Open("PTY:<unit>") (any mode; ACTION_TTY_INFO gives the unit) and is a
    console to the programs that use it: interactive, cooked or raw with
    SetMode(), WaitForChar(), the break signals, the readiness packet of
    <dos/poll.h>, and Open("*") from a process whose pr_ConsoleTask is the
    handle's fh_Type. Both ends are plain DOS file handles; posixc gives them
    descriptors (posix_openpt(), openpty(), /dev/ptmx and /dev/pts/<unit> in
    Unix path mode).

    Reads: the slave reads a line at a time in canonical mode, as termios
    VMIN and VTIME say otherwise; Read() returns 0 at an end of file (VEOF
    typed on an empty line, ACTION_TTY_ENDINPUT, or the master closed after
    what was left). The master's Read() returns what the programs wrote,
    blocking until there is some, and 0 once every slave handle that was
    opened is closed again and everything was read (a hangup: POLLHUP).
    Writes block while the other side's buffer is full; ACTION_PIPE_SET_NONBLOCK
    of <dos/pipe.h> makes reads and writes of one handle fail with
    ERROR_PIPE_WOULD_BLOCK instead (a write that partly fits returns the
    count). A slave write after the master is closed, and a master write
    after the hangup, fail with ERROR_TTY_HANGUP (EIO).

    The break target is the task that last read or wrote the slave, or the
    one ACTION_CHANGE_SIGNAL named (Arg2: a task, or a process's
    pr_MsgPort). VINTR sends it SIGBREAKF_CTRL_C, which a posixc program
    takes as SIGINT; TTYDISC_AMIGA also sends CTRL_D, CTRL_E and CTRL_F for
    those keys. Closing the master hangs the terminal up: slave reads
    return what is left then 0, and the break target gets
    SIGBREAKF_CTRL_C|CTRL_D.

    POSIX signals: a posixc program attached to the terminal (posix_spawn()
    with POSIX_SPAWN_SETSID, login_tty(), TIOCSCTTY) registers its task with
    ACTION_TTY_SETPOSIX through a slave handle, for as long as that handle
    is open. The terminal then keeps the signals for it (VINTR SIGINT, VQUIT
    SIGQUIT, VSUSP SIGTSTP, a window size change SIGWINCH, the hangup
    SIGHUP, ACTION_TTY_SIGNAL) and wakes it with SIGBREAKF_CTRL_C; its
    posixc takes them with ACTION_TTY_TAKESIGNALS and delivers them. The
    handler calls no C library: the signals stay in the target's own
    runtime.

    SetMode() and WaitForChar() carry no handle (Arg1 is the mode, the
    timeout): they act on the slave side.

    Every packet below goes to fh_Type with fh_Arg1 in Arg1, on either end
    unless it says master; Res1 is DOSTRUE, or DOSFALSE with Res2 set.
*/

/* termios: Arg2 = struct TTYModes * filled in (GETATTR) or applied
   (SETATTR, Arg3 = TCSANOW, TCSADRAIN or TCSAFLUSH of <termios.h>). The
   structure is the start of struct termios and the flag and c_cc values
   are those of <termios.h>. SETATTR also defines what SetMode(fh, 0)
   returns to. */
#define ACTION_TTY_GETATTR    0x54544741L /* 'TTGA' */
#define ACTION_TTY_SETATTR    0x54545341L /* 'TTSA' */

/* The window size: Arg2 = struct TTYWinSize *. Programs on the slave also
   get it as the Amiga console's window bounds report (CSI 0 SPACE q). */
#define ACTION_TTY_GETWINSIZE 0x54544757L /* 'TTGW' */
#define ACTION_TTY_SETWINSIZE 0x54545357L /* 'TTSW' */

/* Arg2 = struct TTYInfo * filled in. */
#define ACTION_TTY_INFO       0x5454494eL /* 'TTIN' */

/* Discards input (Arg2 = TCIFLUSH), output (TCOFLUSH) or both (TCIOFLUSH). */
#define ACTION_TTY_FLUSH      0x5454464cL /* 'TTFL' */

/* The line discipline: Arg2 = TTYDISC_*; GETDISC returns it in Res2 with
   Res1 DOSTRUE. SETDISC loads the discipline's default termios. */
#define ACTION_TTY_GETDISC    0x54544744L /* 'TTGD' */
#define ACTION_TTY_SETDISC    0x54545344L /* 'TTSD' */

/* Master: a signal (Arg2, a number of <signal.h>, 1 to 32), as TIOCSIG.
   To a registered posixc program, that signal; otherwise SIGINT, SIGTERM
   and SIGKILL are SIGBREAKF_CTRL_C, SIGHUP is CTRL_C|CTRL_D, and the rest
   is refused (ERROR_NOT_IMPLEMENTED). */
#define ACTION_TTY_SIGNAL     0x54545347L /* 'TTSG' */

/* Slave: the sending task takes the terminal's POSIX signals, until the
   handle in Arg1 is closed (see above). */
#define ACTION_TTY_SETPOSIX   0x54545058L /* 'TTPX' */

/* The signals kept for the sending task, as a mask (bit sig - 1) in Res2
   with Res1 DOSTRUE, then cleared; 0 when it is not the registered task.
   Needs no handle (Arg1 0): posixc sends it to pr_ConsoleTask. */
#define ACTION_TTY_TAKESIGNALS 0x5454544bL /* 'TTTK' */

/* Master: no more input; slave reads return what is left, then 0, for
   good (a half-typed canonical line is read as it is). Output goes on. */
#define ACTION_TTY_ENDINPUT   0x54544549L /* 'TTEI' */

#define ERROR_TTY_HANGUP      0x54544855L /* 'TTHU' */

/* Line disciplines */
#define TTYDISC_TTY   0   /* POSIX termios, bytes untranslated */
#define TTYDISC_AMIGA 1   /* AmigaDOS console towards the program, UTF-8
                             xterm towards the terminal (the default) */

#define TTY_NCCS 32

struct TTYModes
{
    ULONG tm_IFlag;
    ULONG tm_OFlag;
    ULONG tm_CFlag;
    ULONG tm_LFlag;
    UBYTE tm_CC[TTY_NCCS];
};

struct TTYWinSize
{
    UWORD tw_Rows;
    UWORD tw_Cols;
    UWORD tw_XPixel;
    UWORD tw_YPixel;
};

struct TTYInfo
{
    LONG  ti_Unit;      /* the slave is PTY:<ti_Unit> */
    ULONG ti_Flags;     /* TTYF_* */
    ULONG ti_InQueue;   /* bytes the slave could read now */
    ULONG ti_OutQueue;  /* bytes the master could read now */
};

#define TTYF_MASTER   (1 << 0)  /* this handle is the master */
#define TTYF_HANGUP   (1 << 1)  /* the other end is gone */

#endif /* DOS_TTY_H */
