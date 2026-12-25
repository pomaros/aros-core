/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    The line discipline of a pseudo-terminal (PTY:): everything between the
    bytes the terminal side (the master) writes and what the program side
    (the slave) reads, and between what the program writes and what the
    terminal reads. It knows nothing of Exec or DOS, so that it also
    compiles on a development host for its tests; pty-handler.c drives it
    with packets.

    Two disciplines (TTYDISC_* of <dos/tty.h>, TIOCSETD of <sys/ioctl.h>):

    TTYDISC_TTY: the POSIX terminal. termios decides everything: ICANON
    line editing with VERASE, VKILL, VEOF and VEOL, ECHO and its variants,
    ISIG with VINTR, VQUIT and VSUSP, ICRNL, INLCR, IGNCR, ISTRIP, OPOST
    with ONLCR and OCRNL, VMIN and VTIME. No character set is translated.

    TTYDISC_AMIGA (the default): an AmigaDOS console towards the program, a
    UTF-8 xterm towards the terminal. Its "implementation-defined output
    processing" (OPOST) turns ISO-8859-1 into UTF-8, leaves the UTF-8 of
    ported programs as it is (a byte sequence that is valid UTF-8 is
    practically never ISO-8859-1 text), turns the 8-bit CSI and the
    Amiga console's sequences into 7-bit xterm ones, LF into CR LF and FF
    into a clear screen; it answers the window bounds request (CSI 0 SPACE
    q) with the size the master set. Its "extended input processing"
    (IEXTEN) turns UTF-8 into ISO-8859-1 and xterm keys into Amiga console
    keys. In canonical mode it edits lines as con-handler does (cursor
    keys, history, TAB filename completion, CTRL-A/Z/K/U/X), CTRL-C to
    CTRL-F are the four break signals and VEOF (CTRL-\ by default) is the
    end of file. A program that clears OPOST and IEXTEN (cfmakeraw(), or
    SetMode(fh, 2)) gets the bytes untouched both ways; a non-canonical one
    that writes a DEC private sequence (CSI ?) is taken for an xterm
    program: it gets xterm keys, no newline translation and no breaks,
    until the terminal is canonical again.

    SetMode() (ACTION_SCREEN_MODE) works on top of termios: the settings
    last given with tcsetattr() (ACTION_TTY_SETATTR, from either side) are
    the "cooked" ones; mode 0 returns to them, mode 1 is them without
    ICANON and ECHO (VMIN 1, VTIME 0), mode 2 also without ISIG, IEXTEN and
    OPOST.

    Buffers: what the program has to read is bounded by PTYLD_IN_LIMIT and
    what the terminal has to read by PTYLD_OUT_LIMIT. The write functions
    take what fits and return the count; the caller keeps the rest of a
    blocking write pending. Echo may pass PTYLD_OUT_LIMIT up to
    PTYLD_OUT_HARD, beyond which input waits too.
*/
#ifndef PTYLD_H
#define PTYLD_H

#include <stddef.h>
#include <stdint.h>
#include <termios.h>

#define PTYLD_IN_LIMIT  16384
#define PTYLD_OUT_LIMIT 16384
#define PTYLD_OUT_HARD  65536
#define PTYLD_LINE_MAX  4095
#define PTYLD_HISTORY   32      /* as con-handler's CMD_HISTORY_SIZE */
#define PTYLD_MAX_NAME  256
#define PTYLD_MAX_MATCHES 1024

/* Line disciplines; the values of TTYDISC_* in <dos/tty.h>. */
#define PTYLD_DISC_TTY   0
#define PTYLD_DISC_AMIGA 1

/* Events of the input side, for ptyld_hooks.event(). */
#define PTYLD_EV_INTR    1  /* VINTR: SIGINT, the CTRL-C break */
#define PTYLD_EV_QUIT    2  /* VQUIT: SIGQUIT */
#define PTYLD_EV_SUSP    3  /* VSUSP: SIGTSTP */
#define PTYLD_EV_BREAK_D 4  /* TTYDISC_AMIGA: CTRL-D, CTRL-E, CTRL-F */
#define PTYLD_EV_BREAK_E 5
#define PTYLD_EV_BREAK_F 6

/* ptyld_read_state() */
#define PTYLD_READ_WAIT 0
#define PTYLD_READ_NOW  1

/* Memory, provided by whoever links the engine. */
void *ptyld_alloc(size_t size);
void ptyld_free(void *mem);

struct ptyld_buf {
    uint8_t *data;
    uint32_t start, end, cap;
};

struct ptyld_modes {
    uint32_t iflag, oflag, cflag, lflag;
    uint8_t cc[NCCS];
};

struct ptyld_match {
    struct ptyld_match *next;
    uint8_t name[1];
};

/* Sorted without regard to case, no duplicates, at most PTYLD_MAX_MATCHES. */
struct ptyld_matches {
    struct ptyld_match *head;
    uint32_t count;
};

/* Adds name (len bytes) followed by suffix ('/' drawer, ':' volume, 0). */
void ptyld_add_match(struct ptyld_matches *m, const uint8_t *name, uint32_t len,
                     uint8_t suffix);

struct ptyld_hooks {
    void *ctx;
    /* PTYLD_EV_*. Called while input is processed. */
    void (*event)(void *ctx, int ev);
    /* TAB completion of word (len bytes, ISO-8859-1): the names that match
       its last component in the directory of the program waiting for the
       line, given to ptyld_add_match(); *typed is the length of that last
       component in word. withinfo: .info files too. 0 when nothing can be
       completed now (no program waits for a line). */
    int (*complete)(void *ctx, const uint8_t *word, uint32_t len, int withinfo,
                    struct ptyld_matches *matches, uint32_t *typed);
};

struct ptyld {
    const struct ptyld_hooks *hooks;
    int disc;
    int conmode;                    /* the last SetMode(): 0, 1 or 2 */
    struct ptyld_modes cur;         /* in force */
    struct ptyld_modes base;        /* the last tcsetattr(): "cooked" */
    uint16_t rows, cols, xpixel, ypixel;

    struct ptyld_buf out;           /* for the terminal, processed */
    struct ptyld_buf in;            /* for the program */
    struct ptyld_buf line;          /* ICANON: the line being edited */
    uint32_t line_pos;              /* the cursor in it (TTYDISC_AMIGA) */
    /* ICANON: where the lines in `in` end, as positions in the stream of
       bytes ever put into `in` (in_put); a boundary equal to the one
       before it (or to in_taken) is an end of file. */
    struct ptyld_buf bounds;        /* uint64_t each */
    uint64_t in_put, in_taken;
    int ended;                      /* no more input will come */

    /* TTYDISC_AMIGA input: a UTF-8 sequence and an escape sequence that
       a write ended in the middle of. */
    uint32_t u8_cp;
    uint8_t u8_need;
    uint8_t esc[16];
    uint8_t esc_len;

    /* TTYDISC_AMIGA output: the escape parser. */
    uint8_t out_state;
    uint8_t out_params[32];
    uint8_t out_len;
    int xterm_seen;                 /* the program wrote CSI ? */
    struct ptyld_buf out_line;      /* program output since its last LF */
    int out_utf8;                   /* its last other character was UTF-8 */
    uint8_t out_held[4];            /* the start of one its write cut */
    uint8_t out_heldlen;

    /* TTYDISC_AMIGA line editing: TAB going through the matches. */
    struct ptyld_matches cycle;
    int32_t cycle_index;
    uint32_t cycle_start;
    uint8_t cycle_dir[PTYLD_MAX_NAME];
    uint32_t cycle_dirlen;
    int cycle_quoted;
    int cycling;
    /* Entered lines, oldest first; history_view == history_count on a
       new line. */
    struct ptyld_buf history[PTYLD_HISTORY];
    uint32_t history_count;
    uint32_t history_view;
};

void ptyld_init(struct ptyld *ld, const struct ptyld_hooks *hooks);
void ptyld_free_all(struct ptyld *ld);

/* The defaults of a discipline, for ptyld_set_disc() and the master. */
void ptyld_default_modes(int disc, struct ptyld_modes *m);
/* Switches the discipline; termios becomes its defaults. */
void ptyld_set_disc(struct ptyld *ld, int disc);
/* tcsetattr(): becomes both the settings in force and the cooked ones. */
void ptyld_set_modes(struct ptyld *ld, const struct ptyld_modes *m);
/* SetMode(): 0 cooked, 1 raw, 2 transparent. */
void ptyld_set_conmode(struct ptyld *ld, int mode);

/* The terminal writes: returns how many of the len bytes were taken. */
uint32_t ptyld_write_input(struct ptyld *ld, const uint8_t *src, uint32_t len);
/* Whether ptyld_write_input() can take anything now. */
int ptyld_input_room(const struct ptyld *ld);
/* The end of what the terminal writes: an escape it began is a key now. */
void ptyld_input_flush_pending(struct ptyld *ld);
/* No more input: reads return what is left, then the end of file. */
void ptyld_end_input(struct ptyld *ld);

/* The program writes: returns how many of the len bytes were taken. */
uint32_t ptyld_write_output(struct ptyld *ld, const uint8_t *src, uint32_t len);
int ptyld_output_room(const struct ptyld *ld);

/* The terminal reads what is ready for it. */
uint32_t ptyld_read_output(struct ptyld *ld, uint8_t *dst, uint32_t len);
uint32_t ptyld_output_pending(const struct ptyld *ld);

/* Whether a program read of want bytes completes now (VMIN, VTIME and
   ICANON); timer_expired tells that the VTIME timer the last WAIT asked
   for ran out. On WAIT, *timer_ds is the VTIME timer to (re)start, in
   tenths of a second, 0 for none: for VMIN > 0 it only counts once a
   byte is there, so it is asked for again after every input. */
int ptyld_read_state(const struct ptyld *ld, uint32_t want, int timer_expired,
                     uint32_t *timer_ds);
/* The read itself, once it is due: the bytes, 0 for an end of file. */
uint32_t ptyld_read_input(struct ptyld *ld, uint8_t *dst, uint32_t len);
/* poll(): a read would return at once. */
int ptyld_readable(const struct ptyld *ld);
/* Bytes a read could take now (FIONREAD). */
uint32_t ptyld_input_pending(const struct ptyld *ld);

/* tcflush(): input (TCIFLUSH), output (TCOFLUSH) or both. */
void ptyld_flush(struct ptyld *ld, int queue);

void ptyld_set_winsize(struct ptyld *ld, uint16_t rows, uint16_t cols,
                       uint16_t xpixel, uint16_t ypixel);

#endif /* PTYLD_H */
