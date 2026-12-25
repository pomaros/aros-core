/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License 1.1.

    The line discipline of PTY:. Contract: ptyld.h. The TTYDISC_AMIGA
    translation, line editing, history and completion carry over the
    pseudo console the Rust terminal crate had (aros-pty-sys, now retired),
    which followed con-handler (rom/filesys/console_handler).
*/
#include "ptyld.h"

#define CSI 0x9b
#define ESC 0x1b

/* A control character set to PTYLD_VDISABLE (_POSIX_VDISABLE of the posixc
   <unistd.h>) is off. 0 is off as well: Linux and BSD code disables entries
   with 0, and NUL is never wanted as a control character. */
#define PTYLD_VDISABLE 0xff

/* --- Byte queues ------------------------------------------------------ */

static void mem_move(uint8_t *dst, const uint8_t *src, uint32_t n)
{
    uint32_t i;

    if (dst < src)
        for (i = 0; i < n; i++)
            dst[i] = src[i];
    else
        for (i = n; i-- > 0; )
            dst[i] = src[i];
}

static uint32_t buf_size(const struct ptyld_buf *b)
{
    return b->end - b->start;
}

static uint8_t *buf_data(const struct ptyld_buf *b)
{
    return b->data + b->start;
}

/* Room for len more bytes at the end; 0 when out of memory. */
static int buf_reserve(struct ptyld_buf *b, uint32_t len)
{
    uint32_t used = buf_size(b), cap;
    uint8_t *data;

    if (b->end + len <= b->cap)
        return 1;
    if (used + len <= b->cap) {
        mem_move(b->data, b->data + b->start, used);
    } else {
        cap = b->cap ? b->cap : 256;
        while (cap < used + len)
            cap *= 2;
        data = ptyld_alloc(cap);
        if (!data)
            return 0;
        if (used)
            mem_move(data, b->data + b->start, used);
        ptyld_free(b->data);
        b->data = data;
        b->cap = cap;
    }
    b->start = 0;
    b->end = used;
    return 1;
}

static int buf_append(struct ptyld_buf *b, const uint8_t *src, uint32_t len)
{
    if (len == 0)
        return 1;
    if (!buf_reserve(b, len))
        return 0;
    mem_move(b->data + b->end, src, len);
    b->end += len;
    return 1;
}

static uint32_t buf_take(struct ptyld_buf *b, uint8_t *dst, uint32_t len)
{
    uint32_t n = buf_size(b);

    if (n > len)
        n = len;
    if (n && dst)
        mem_move(dst, b->data + b->start, n);
    b->start += n;
    if (b->start == b->end)
        b->start = b->end = 0;
    return n;
}

static void buf_clear(struct ptyld_buf *b)
{
    b->start = b->end = 0;
}

static void buf_release(struct ptyld_buf *b)
{
    ptyld_free(b->data);
    b->data = 0;
    b->start = b->end = b->cap = 0;
}

static uint32_t str_len(const uint8_t *s)
{
    uint32_t n = 0;

    while (s[n])
        n++;
    return n;
}

/* --- Settings ----------------------------------------------------------- */

void ptyld_default_modes(int disc, struct ptyld_modes *m)
{
    int i;

    m->iflag = ICRNL;
    m->oflag = OPOST | ONLCR;
    m->cflag = CS8 | CREAD;
    m->lflag = ISIG | ICANON | ECHO | ECHOE | ECHOK | IEXTEN;
    for (i = 0; i < NCCS; i++)
        m->cc[i] = PTYLD_VDISABLE;
    m->cc[VINTR] = 0x03;
    m->cc[VERASE] = 0x7f;
    m->cc[VKILL] = 0x15;
    m->cc[VMIN] = 1;
    m->cc[VTIME] = 0;
    m->cc[VSTART] = 0x11;
    m->cc[VSTOP] = 0x13;
    if (disc == PTYLD_DISC_AMIGA) {
        /* The Amiga console: CTRL-\ ends the input, CTRL-Z goes to the end
           of the line and CTRL-D is a break, so no VQUIT nor VSUSP. */
        m->cc[VEOF] = 0x1c;
    } else {
        m->cc[VEOF] = 0x04;
        m->cc[VQUIT] = 0x1c;
        m->cc[VSUSP] = 0x1a;
    }
}

static int canonical(const struct ptyld *ld)
{
    return (ld->cur.lflag & ICANON) != 0;
}

static int is_cc(const struct ptyld *ld, int index, uint8_t c)
{
    uint8_t v = ld->cur.cc[index];

    return v != PTYLD_VDISABLE && v != 0 && v == c;
}

static void bounds_clear(struct ptyld *ld)
{
    buf_clear(&ld->bounds);
}

static void bounds_push(struct ptyld *ld)
{
    uint64_t pos = ld->in_put;

    buf_append(&ld->bounds, (const uint8_t *)&pos, sizeof(pos));
}

static int bounds_first(const struct ptyld *ld, uint64_t *pos)
{
    if (buf_size(&ld->bounds) < sizeof(*pos))
        return 0;
    mem_move((uint8_t *)pos, buf_data(&ld->bounds), sizeof(*pos));
    return 1;
}

static void in_append(struct ptyld *ld, const uint8_t *src, uint32_t len)
{
    if (buf_append(&ld->in, src, len))
        ld->in_put += len;
}

/* The settings in force change from old to ld->cur. */
static void modes_changed(struct ptyld *ld, uint32_t old_lflag)
{
    if ((old_lflag & ICANON) && !canonical(ld)) {
        /* A half-typed line becomes input. */
        in_append(ld, buf_data(&ld->line), buf_size(&ld->line));
        buf_clear(&ld->line);
        ld->line_pos = 0;
        bounds_clear(ld);
    } else if (!(old_lflag & ICANON) && canonical(ld)) {
        /* What raw mode left unread is read as one line. */
        if (buf_size(&ld->in))
            bounds_push(ld);
    }
    if (canonical(ld))
        ld->xterm_seen = 0;
}

void ptyld_init(struct ptyld *ld, const struct ptyld_hooks *hooks)
{
    uint8_t *p = (uint8_t *)ld;
    size_t i;

    for (i = 0; i < sizeof(*ld); i++)
        p[i] = 0;
    ld->hooks = hooks;
    ld->disc = PTYLD_DISC_AMIGA;
    ptyld_default_modes(ld->disc, &ld->base);
    ld->cur = ld->base;
    ld->rows = 24;
    ld->cols = 80;
}

static void cycle_reset(struct ptyld *ld)
{
    struct ptyld_match *m, *next;

    for (m = ld->cycle.head; m; m = next) {
        next = m->next;
        ptyld_free(m);
    }
    ld->cycle.head = 0;
    ld->cycle.count = 0;
    ld->cycling = 0;
}

void ptyld_free_all(struct ptyld *ld)
{
    uint32_t i;

    buf_release(&ld->out);
    buf_release(&ld->in);
    buf_release(&ld->line);
    buf_release(&ld->bounds);
    buf_release(&ld->out_line);
    for (i = 0; i < PTYLD_HISTORY; i++)
        buf_release(&ld->history[i]);
    ld->history_count = ld->history_view = 0;
    cycle_reset(ld);
}

void ptyld_set_disc(struct ptyld *ld, int disc)
{
    struct ptyld_modes m;

    ld->disc = disc == PTYLD_DISC_TTY ? PTYLD_DISC_TTY : PTYLD_DISC_AMIGA;
    ptyld_default_modes(ld->disc, &m);
    ld->out_state = 0;
    ld->out_utf8 = 0;
    ld->out_heldlen = 0;
    ld->esc_len = 0;
    ld->u8_need = 0;
    ld->xterm_seen = 0;
    ptyld_set_modes(ld, &m);
}

void ptyld_set_modes(struct ptyld *ld, const struct ptyld_modes *m)
{
    uint32_t old = ld->cur.lflag;

    ld->base = *m;
    ld->cur = *m;
    ld->conmode = canonical(ld) ? 0 : 1;
    modes_changed(ld, old);
}

void ptyld_set_conmode(struct ptyld *ld, int mode)
{
    uint32_t old = ld->cur.lflag;

    ld->cur = ld->base;
    if (mode) {
        ld->cur.lflag &= ~(ICANON | ECHO);
        ld->cur.cc[VMIN] = 1;
        ld->cur.cc[VTIME] = 0;
    }
    if (mode == 2) {
        ld->cur.lflag &= ~(ISIG | IEXTEN);
        ld->cur.oflag &= ~OPOST;
    }
    ld->conmode = mode == 0 ? 0 : mode == 2 ? 2 : 1;
    modes_changed(ld, old);
}

void ptyld_set_winsize(struct ptyld *ld, uint16_t rows, uint16_t cols,
                       uint16_t xpixel, uint16_t ypixel)
{
    ld->rows = rows;
    ld->cols = cols;
    ld->xpixel = xpixel;
    ld->ypixel = ypixel;
}

/* --- Output: the program to the terminal ------------------------------ */

static void emit(struct ptyld *ld, const char *text)
{
    buf_append(&ld->out, (const uint8_t *)text, str_len((const uint8_t *)text));
}

static void emit_number(struct ptyld_buf *b, uint32_t n)
{
    uint8_t digits[12];
    int i = sizeof(digits);

    do {
        digits[--i] = '0' + n % 10;
        n /= 10;
    } while (n);
    buf_append(b, digits + i, sizeof(digits) - i);
}

/* An xterm program in raw mode: it gets xterm keys and moves the cursor
   itself, as on a Unix tty. The Amiga console never uses DEC private modes
   (CSI ?), so writing one gives such a program away. */
static int xterm_active(const struct ptyld *ld)
{
    return !canonical(ld) && ld->xterm_seen;
}

/* TTYDISC_AMIGA: newlines, form feed and ISO-8859-1. */
static void amiga_char(struct ptyld *ld, uint8_t c)
{
    uint8_t utf8[2];

    if (c == '\n' && (ld->cur.oflag & ONLCR) && !xterm_active(ld))
        /* The Amiga console starts a new line; a terminal only moves down. */
        emit(ld, "\r\n");
    else if (c == '\f' && !xterm_active(ld))
        emit(ld, "\x1b[H\x1b[2J");
    else if (c < 0x80)
        buf_append(&ld->out, &c, 1);
    else {
        utf8[0] = 0xc0 | (c >> 6);
        utf8[1] = 0x80 | (c & 0x3f);
        buf_append(&ld->out, utf8, 2);
    }
}

/* The window bounds report, read by the program like typed input. */
static void bounds_report(struct ptyld *ld)
{
    uint8_t csi = CSI;
    struct ptyld_buf r = { 0, 0, 0, 0 };

    buf_append(&r, &csi, 1);
    buf_append(&r, (const uint8_t *)"1;1;", 4);
    emit_number(&r, ld->rows);
    buf_append(&r, (const uint8_t *)";", 1);
    emit_number(&r, ld->cols);
    buf_append(&r, (const uint8_t *)" r", 2);
    in_append(ld, buf_data(&r), buf_size(&r));
    if (canonical(ld))
        bounds_push(ld);
    buf_release(&r);
}

static void amiga_csi(struct ptyld *ld, uint8_t final)
{
    const uint8_t *params = ld->out_params;
    uint32_t len = ld->out_len;

    if (len && params[0] == '?')
        ld->xterm_seen = 1;
    /* CSI > n m sets the window background pen: nothing to map it to.
       Colours otherwise pass as they are: the terminal's palette is the
       Workbench's, colour n being pen n. */
    if (len && params[0] == '>' && !xterm_active(ld))
        return;
    /* CSI 0 SPACE q asks for the console size, answered as a window bounds
       report read like input. In xterm it sets the cursor style. */
    if (final == 'q' && !xterm_active(ld) && len >= 1 && params[len - 1] == ' '
            && (len == 1 || (len == 2 && params[0] == '0'))) {
        bounds_report(ld);
        return;
    }
    emit(ld, "\x1b[");
    buf_append(&ld->out, params, len);
    buf_append(&ld->out, &final, 1);
}

static void amiga_output(struct ptyld *ld, uint8_t c)
{
    enum { NORMAL, ESCAPE, PARAMS };

    switch (ld->out_state) {
    case ESCAPE:
        ld->out_state = NORMAL;
        if (c == '[') {
            ld->out_state = PARAMS;
            ld->out_len = 0;
        } else {
            emit(ld, "\x1b");
            amiga_char(ld, c);
        }
        break;
    case PARAMS:
        if (c >= 0x20 && c <= 0x3f) {
            if (ld->out_len < sizeof(ld->out_params))
                ld->out_params[ld->out_len++] = c;
            break;
        }
        ld->out_state = NORMAL;
        if (c >= 0x40 && c <= 0x7e) {
            amiga_csi(ld, c);
        } else {
            emit(ld, "\x1b[");
            buf_append(&ld->out, ld->out_params, ld->out_len);
            amiga_char(ld, c);
        }
        break;
    default:
        if (c == CSI) {
            ld->out_state = PARAMS;
            ld->out_len = 0;
        } else if (c == ESC) {
            ld->out_state = ESCAPE;
        } else {
            amiga_char(ld, c);
        }
        break;
    }
}

/* One byte of the program's output, or of echo, to the terminal. */
static void output_byte(struct ptyld *ld, uint8_t c)
{
    if (!(ld->cur.oflag & OPOST)) {
        buf_append(&ld->out, &c, 1);
        return;
    }
    if (ld->disc == PTYLD_DISC_AMIGA) {
        amiga_output(ld, c);
        return;
    }
    if (c == '\n' && (ld->cur.oflag & ONLCR))
        emit(ld, "\r\n");
    else if (c == '\r' && (ld->cur.oflag & OCRNL))
        emit(ld, "\n");
    else
        buf_append(&ld->out, &c, 1);
}

static void output_bytes(struct ptyld *ld, const uint8_t *src, uint32_t len)
{
    uint32_t i;

    for (i = 0; i < len; i++)
        output_byte(ld, src[i]);
}

/* The length of the UTF-8 character of two bytes or more that src starts
   with; 0 when it starts with none, -1 when it may be one cut short. */
static int utf8_length(const uint8_t *src, uint32_t len)
{
    int need = src[0] >= 0xc2 && src[0] <= 0xdf ? 2
             : (src[0] & 0xf0) == 0xe0 ? 3
             : src[0] >= 0xf0 && src[0] <= 0xf4 ? 4 : 0;
    int i;

    for (i = 1; i < need; i++) {
        if ((uint32_t)i == len)
            return -1;
        if ((src[i] & 0xc0) != 0x80)
            return 0;
        /* Overlong, a surrogate, or beyond the last character. */
        if (i == 1 && ((src[0] == 0xe0 && src[1] < 0xa0) || (src[0] == 0xed && src[1] > 0x9f)
                || (src[0] == 0xf0 && src[1] < 0x90) || (src[0] == 0xf4 && src[1] > 0x8f)))
            return 0;
    }
    /* An ISO-8859-1 letter and an Amiga control sequence (CSI, a number). */
    if (need == 2 && src[1] == CSI && len > 2 && src[2] >= '0' && src[2] <= '9')
        return 0;
    return need;
}

/* The program's output from src on: one byte, or a whole UTF-8 character.
   Returns how many bytes that was; 0 when the write ends inside a
   character. */
static uint32_t output_character(struct ptyld *ld, const uint8_t *src, uint32_t len)
{
    int n = 0;

    if (src[0] >= 0x80 && ld->out_state == 0 && (ld->cur.oflag & OPOST)
            && ld->disc == PTYLD_DISC_AMIGA) {
        n = utf8_length(src, len);
        /* Cut short: ISO-8859-1 must appear now, UTF-8 can wait for its rest. */
        if (n < 0 && ld->out_utf8)
            return 0;
        ld->out_utf8 = n > 0;
    }
    if (n > 0) {
        buf_append(&ld->out, src, n);
        return n;
    }
    output_byte(ld, src[0]);
    return 1;
}

int ptyld_output_room(const struct ptyld *ld)
{
    return buf_size(&ld->out) < PTYLD_OUT_LIMIT;
}

uint32_t ptyld_write_output(struct ptyld *ld, const uint8_t *src, uint32_t len)
{
    uint32_t i = 0, n, k;

    /* The rest of the character the last write ended in. */
    while (ld->out_heldlen && i < len && ptyld_output_room(ld)) {
        uint8_t all[sizeof(ld->out_held)];
        uint32_t held = ld->out_heldlen, size = held;

        for (k = 0; k < held; k++)
            all[k] = ld->out_held[k];
        while (size < sizeof(all) && i + size - held < len) {
            all[size] = src[i + size - held];
            size++;
        }
        n = output_character(ld, all, size);
        if (n == 0) {
            for (k = held; k < size; k++)
                ld->out_held[k] = all[k];
            ld->out_heldlen = size;
            return len;
        }
        if (n >= held) {
            i += n - held;
            ld->out_heldlen = 0;
        } else {
            for (k = n; k < held; k++)
                ld->out_held[k - n] = all[k];
            ld->out_heldlen = held - n;
        }
    }

    while (i < len && ptyld_output_room(ld)) {
        n = output_character(ld, src + i, len - i);
        if (n == 0) {
            while (i < len)
                ld->out_held[ld->out_heldlen++] = src[i++];
            break;
        }
        /* The prompt, for redrawing it after a completion listing. */
        if (src[i] == '\n')
            buf_clear(&ld->out_line);
        else if (buf_size(&ld->out_line) < 512)
            buf_append(&ld->out_line, src + i, n);
        i += n;
    }
    return i;
}

uint32_t ptyld_read_output(struct ptyld *ld, uint8_t *dst, uint32_t len)
{
    return buf_take(&ld->out, dst, len);
}

uint32_t ptyld_output_pending(const struct ptyld *ld)
{
    return buf_size(&ld->out);
}

/* --- Echo ------------------------------------------------------------- */

static int echoing(const struct ptyld *ld)
{
    return (ld->cur.lflag & ECHO) != 0;
}

static void echo_bytes(struct ptyld *ld, const uint8_t *src, uint32_t len)
{
    if (echoing(ld))
        output_bytes(ld, src, len);
}

static void echo_text(struct ptyld *ld, const char *text)
{
    echo_bytes(ld, (const uint8_t *)text, str_len((const uint8_t *)text));
}

/* --- Input: lines and records for the program ------------------------- */

/* ICANON: the edited line goes to the program as one record; an empty one
   is an end of file. */
static void line_submit(struct ptyld *ld)
{
    in_append(ld, buf_data(&ld->line), buf_size(&ld->line));
    bounds_push(ld);
    buf_clear(&ld->line);
    ld->line_pos = 0;
}

static void flush_input(struct ptyld *ld)
{
    buf_clear(&ld->in);
    buf_clear(&ld->line);
    bounds_clear(ld);
    ld->in_taken = ld->in_put;
    ld->line_pos = 0;
}

void ptyld_flush(struct ptyld *ld, int queue)
{
    if (queue == TCIFLUSH || queue == TCIOFLUSH)
        flush_input(ld);
    if (queue == TCOFLUSH || queue == TCIOFLUSH) {
        buf_clear(&ld->out);
        ld->out_heldlen = 0;
    }
}

static void event(struct ptyld *ld, int ev)
{
    if (ld->hooks && ld->hooks->event)
        ld->hooks->event(ld->hooks->ctx, ev);
}

/* --- TTYDISC_TTY input ------------------------------------------------- */

static void tty_erase_one(struct ptyld *ld)
{
    if (buf_size(&ld->line) == 0)
        return;
    ld->line.end--;
    if (echoing(ld) && (ld->cur.lflag & ECHOE))
        echo_text(ld, "\b \b");
}

static void tty_char(struct ptyld *ld, uint8_t c)
{
    if (ld->cur.iflag & ISTRIP)
        c &= 0x7f;
    if (c == '\r') {
        if (ld->cur.iflag & IGNCR)
            return;
        if (ld->cur.iflag & ICRNL)
            c = '\n';
    } else if (c == '\n' && (ld->cur.iflag & INLCR)) {
        c = '\r';
    }

    if (ld->cur.lflag & ISIG) {
        int ev = is_cc(ld, VINTR, c) ? PTYLD_EV_INTR
               : is_cc(ld, VQUIT, c) ? PTYLD_EV_QUIT
               : is_cc(ld, VSUSP, c) ? PTYLD_EV_SUSP : 0;

        if (ev) {
            if (!(ld->cur.lflag & NOFLSH))
                flush_input(ld);
            event(ld, ev);
            return;
        }
    }

    if (!canonical(ld)) {
        in_append(ld, &c, 1);
        echo_bytes(ld, &c, 1);
        return;
    }

    if (is_cc(ld, VERASE, c)) {
        tty_erase_one(ld);
    } else if (is_cc(ld, VKILL, c)) {
        if (echoing(ld) && (ld->cur.lflag & ECHOE)) {
            while (buf_size(&ld->line))
                tty_erase_one(ld);
        } else {
            buf_clear(&ld->line);
            if (echoing(ld) && (ld->cur.lflag & ECHOK))
                echo_text(ld, "\n");
        }
    } else if (is_cc(ld, VEOF, c)) {
        line_submit(ld);
    } else if (c == '\n' || is_cc(ld, VEOL, c)) {
        buf_append(&ld->line, &c, 1);
        line_submit(ld);
        if (echoing(ld) || (c == '\n' && (ld->cur.lflag & ECHONL)))
            output_byte(ld, c);
    } else if (buf_size(&ld->line) < PTYLD_LINE_MAX) {
        buf_append(&ld->line, &c, 1);
        echo_bytes(ld, &c, 1);
    }
}

/* --- TTYDISC_AMIGA line editing --------------------------------------- */

/* Moves the terminal cursor n columns, left when negative. */
static void cursor_move(struct ptyld *ld, int32_t n)
{
    uint8_t seq[16], digits[10];
    uint32_t len = 0, count = n < 0 ? -n : n, d = 0;

    if (n == 0)
        return;
    seq[len++] = ESC;
    seq[len++] = '[';
    do {
        digits[d++] = '0' + count % 10;
        count /= 10;
    } while (count);
    while (d)
        seq[len++] = digits[--d];
    seq[len++] = n < 0 ? 'D' : 'C';
    echo_bytes(ld, seq, len);
}

static void line_move(struct ptyld *ld, uint32_t pos)
{
    cursor_move(ld, (int32_t)pos - (int32_t)ld->line_pos);
    ld->line_pos = pos;
}

/* Inserts at the cursor and redraws the rest of the line. */
static void line_insert(struct ptyld *ld, const uint8_t *text, uint32_t len)
{
    uint32_t size = buf_size(&ld->line), i;
    uint8_t *line;

    if (size + len > PTYLD_LINE_MAX || !buf_reserve(&ld->line, len))
        return;
    ld->line.end += len;
    line = buf_data(&ld->line);
    for (i = size; i-- > ld->line_pos; )
        line[i + len] = line[i];
    for (i = 0; i < len; i++)
        line[ld->line_pos + i] = text[i];
    size += len;
    echo_bytes(ld, line + ld->line_pos, size - ld->line_pos);
    ld->line_pos += len;
    cursor_move(ld, -(int32_t)(size - ld->line_pos));
}

/* Removes n characters from at on; the cursor ends up at at. */
static void line_delete(struct ptyld *ld, uint32_t at, uint32_t n)
{
    uint8_t *line = buf_data(&ld->line);
    uint32_t size = buf_size(&ld->line), i;

    if (n == 0)
        return;
    line_move(ld, at);
    for (i = at; i + n < size; i++)
        line[i] = line[i + n];
    ld->line.end -= n;
    size -= n;
    echo_bytes(ld, line + at, size - at);
    echo_text(ld, "\x1b[K");
    cursor_move(ld, -(int32_t)(size - at));
}

static void erase_line(struct ptyld *ld)
{
    line_delete(ld, 0, buf_size(&ld->line));
    buf_clear(&ld->line);
    ld->line_pos = 0;
}

static uint8_t to_lower(uint8_t c)
{
    if ((c >= 'A' && c <= 'Z') || (c >= 0xc0 && c <= 0xde && c != 0xd7))
        return c + 0x20;
    return c;
}

static int32_t compare_nocase(const uint8_t *a, const uint8_t *b)
{
    while (*a && to_lower(*a) == to_lower(*b)) {
        a++;
        b++;
    }
    return (int32_t)to_lower(*a) - (int32_t)to_lower(*b);
}

void ptyld_add_match(struct ptyld_matches *list, const uint8_t *name, uint32_t len,
                     uint8_t suffix)
{
    struct ptyld_match *m, **pos;
    uint32_t i;

    if (list->count >= PTYLD_MAX_MATCHES || len >= PTYLD_MAX_NAME)
        return;
    m = ptyld_alloc(sizeof(*m) + len + 1);
    if (!m)
        return;
    for (i = 0; i < len; i++)
        m->name[i] = name[i];
    m->name[len] = suffix;
    m->name[len + (suffix ? 1 : 0)] = 0;

    for (pos = &list->head; *pos; pos = &(*pos)->next) {
        int32_t cmp = compare_nocase(m->name, (*pos)->name);

        if (cmp == 0) {
            ptyld_free(m);
            return;
        }
        if (cmp < 0)
            break;
    }
    m->next = *pos;
    *pos = m;
    list->count++;
}

/* The completed word: the directory as typed and the name, quoted if there
   is a space, and a finished file name gets a space after it. */
static uint32_t completion_text(uint8_t *text, const uint8_t *dir, uint32_t dirlen,
    const uint8_t *name, uint32_t namelen, int quoted, int finished)
{
    int space = 0;
    uint32_t i, n = 0;

    for (i = 0; i < namelen; i++)
        if (name[i] == ' ')
            space = 1;
    for (i = 0; i < dirlen; i++)
        if (dir[i] == ' ')
            space = 1;
    if (space && !quoted)
        text[n++] = '"';
    for (i = 0; i < dirlen; i++)
        text[n++] = dir[i];
    for (i = 0; i < namelen; i++)
        text[n++] = name[i];
    if (finished) {
        if (space || quoted)
            text[n++] = '"';
        text[n++] = ' ';
    }
    return n;
}

static int is_file(const uint8_t *name, uint32_t len)
{
    return len && name[len - 1] != '/' && name[len - 1] != ':';
}

/* Replaces the line from start on with text, on screen too. */
static void replace_word(struct ptyld *ld, uint32_t start, const uint8_t *text, uint32_t len)
{
    line_delete(ld, start, buf_size(&ld->line) - start);
    line_insert(ld, text, len);
}

/* More than one match and nothing in common to add: list them, then put the
   prompt and the line back. */
static void list_matches(struct ptyld *ld, const struct ptyld_matches *list)
{
    const struct ptyld_match *m;
    uint32_t width = 0, cols, column = 0;

    for (m = list->head; m; m = m->next) {
        uint32_t len = str_len(m->name);
        if (len > width)
            width = len;
    }
    width += 2;
    cols = ld->cols > 0 ? ld->cols / width : 1;
    if (cols == 0)
        cols = 1;

    echo_text(ld, "\n");
    for (m = list->head; m; m = m->next) {
        uint32_t len = str_len(m->name);

        echo_bytes(ld, m->name, len);
        if (++column == cols || !m->next) {
            echo_text(ld, "\n");
            column = 0;
        } else {
            while (len++ < width)
                echo_text(ld, " ");
        }
    }
    if (echoing(ld)) {
        const uint8_t *text = buf_data(&ld->out_line);
        uint32_t len = buf_size(&ld->out_line), i, n;

        for (i = 0; i < len; i += n ? n : len)
            n = output_character(ld, text + i, len - i);
    }
    echo_bytes(ld, buf_data(&ld->line), buf_size(&ld->line));
    ld->line_pos = buf_size(&ld->line);
}

static void complete(struct ptyld *ld, int withinfo)
{
    const uint8_t *line = buf_data(&ld->line);
    uint32_t linelen = buf_size(&ld->line), start = 0, len, typed = 0, i;
    uint8_t word[PTYLD_MAX_NAME], text[2 * PTYLD_MAX_NAME + 4];
    int quoted = 0;
    struct ptyld_matches matches = { 0, 0 };

    /* Tab after a listing goes through the matches one by one. */
    if (ld->cycling) {
        struct ptyld_match *m = ld->cycle.head;
        int32_t k;

        ld->cycle_index = (ld->cycle_index + 1) % (int32_t)ld->cycle.count;
        for (k = 0; k < ld->cycle_index; k++)
            m = m->next;
        len = str_len(m->name);
        replace_word(ld, ld->cycle_start, text,
            completion_text(text, ld->cycle_dir, ld->cycle_dirlen, m->name, len,
                ld->cycle_quoted, is_file(m->name, len)));
        return;
    }
    if (!ld->hooks || !ld->hooks->complete)
        return;

    for (i = 0; i < linelen; i++) {
        switch (line[i]) {
        case '"':
            quoted = !quoted;
            if (quoted)
                start = i + 1;
            break;
        case ' ':
        case '<':
        case '>':
            if (!quoted)
                start = i + 1;
            break;
        }
    }
    len = linelen - start;
    if (len == 0 || len >= PTYLD_MAX_NAME)
        return;
    for (i = 0; i < len; i++)
        word[i] = line[start + i];
    word[len] = 0;

    if (!ld->hooks->complete(ld->hooks->ctx, word, len, withinfo, &matches, &typed)
            || typed > len) {
        struct ptyld_matches *m = &matches;
        struct ptyld_match *next, *p;

        for (p = m->head; p; p = next) {
            next = p->next;
            ptyld_free(p);
        }
        return;
    }

    if (matches.count > 0) {
        const uint8_t *first = matches.head->name;
        /* The directory as typed, separator included. */
        uint32_t common = str_len(first), dirlen = len - typed;
        struct ptyld_match *m;

        for (m = matches.head->next; m; m = m->next) {
            uint32_t k = 0;
            while (k < common && m->name[k] && to_lower(m->name[k]) == to_lower(first[k]))
                k++;
            common = k;
        }

        if (matches.count == 1 || common > typed) {
            replace_word(ld, start, text,
                completion_text(text, word, dirlen, first, common, quoted,
                    matches.count == 1 && is_file(first, common)));
        } else {
            /* Nothing in common to add: show them, and let Tab go through. */
            list_matches(ld, &matches);
            ld->cycle = matches;
            matches.head = 0;
            matches.count = 0;
            ld->cycle_index = -1;
            ld->cycle_start = start;
            for (i = 0; i < dirlen; i++)
                ld->cycle_dir[i] = word[i];
            ld->cycle_dirlen = dirlen;
            ld->cycle_quoted = quoted;
            ld->cycling = 1;
        }
    }

    {
        struct ptyld_match *p, *next;

        for (p = matches.head; p; p = next) {
            next = p->next;
            ptyld_free(p);
        }
    }
}

static void history_add(struct ptyld *ld, const uint8_t *text, uint32_t len)
{
    struct ptyld_buf *last = ld->history_count ? &ld->history[ld->history_count - 1] : 0;
    uint32_t i;

    if (last && buf_size(last) == len) {
        for (i = 0; i < len && buf_data(last)[i] == text[i]; i++)
            ;
        if (i == len)
            len = 0;    /* the same as the last one */
    }
    if (len) {
        if (ld->history_count == PTYLD_HISTORY) {
            buf_release(&ld->history[0]);
            for (i = 1; i < PTYLD_HISTORY; i++)
                ld->history[i - 1] = ld->history[i];
            ld->history[PTYLD_HISTORY - 1].data = 0;
            ld->history[PTYLD_HISTORY - 1].start = 0;
            ld->history[PTYLD_HISTORY - 1].end = 0;
            ld->history[PTYLD_HISTORY - 1].cap = 0;
            ld->history_count--;
        }
        buf_append(&ld->history[ld->history_count++], text, len);
    }
    ld->history_view = ld->history_count;
}

/* Up for an older line, down for a newer one; past the newest is empty. */
static void history_walk(struct ptyld *ld, int up)
{
    struct ptyld_buf *entry;

    if (up ? ld->history_view == 0 : ld->history_view == ld->history_count)
        return;
    ld->history_view += up ? -1 : 1;
    if (ld->history_view == ld->history_count) {
        erase_line(ld);
        return;
    }
    entry = &ld->history[ld->history_view];
    replace_word(ld, 0, buf_data(entry), buf_size(entry));
}

/* Editing keys in canonical mode, as xterm sends them; con-handler's set. */
static void cooked_escape(struct ptyld *ld, const uint8_t *seq, uint32_t n)
{
    uint32_t size = buf_size(&ld->line), pos = ld->line_pos;
    uint8_t final = seq[n - 1];
    int shift = n == 6 && seq[2] == '1' && seq[3] == ';' && seq[4] == '2';

    if (n < 3 || (seq[1] != '[' && seq[1] != 'O'))
        return;
    if (n == 4 && final == '~') {
        if (seq[2] == '3' && pos < size)        /* Delete */
            line_delete(ld, pos, 1);
        else if (seq[2] == '1' || seq[2] == '7')  /* Home */
            line_move(ld, 0);
        else if (seq[2] == '4' || seq[2] == '8')  /* End */
            line_move(ld, size);
        return;
    }
    if (n != 3 && !shift)
        return;
    switch (final) {
    case 'Z':
        complete(ld, 1);    /* Shift-Tab: with .info files */
        break;
    case 'A':
    case 'B':
        if (!shift)
            history_walk(ld, final == 'A');
        break;
    case 'C':
        line_move(ld, shift ? size : pos < size ? pos + 1 : pos);
        break;
    case 'D':
        line_move(ld, shift ? 0 : pos > 0 ? pos - 1 : pos);
        break;
    case 'H':
        line_move(ld, 0);
        break;
    case 'F':
        line_move(ld, size);
        break;
    }
}

/* xterm function key numbers (CSI n ~) for F5 to F10. */
static const uint8_t fkeys[] = { 15, 17, 18, 19, 20, 21 };

/* Raw mode wants Amiga console sequences: CSI for ESC [, and function keys
   as CSI 0~ to CSI 9~. */
static void raw_escape(struct ptyld *ld, const uint8_t *seq, uint32_t len)
{
    uint8_t out[24];
    uint32_t n = 0, i, k;

    if (len == 3 && seq[1] == 'O' && seq[2] >= 'P' && seq[2] <= 'S') {
        out[n++] = CSI;
        out[n++] = '0' + (seq[2] - 'P');
        out[n++] = '~';
    } else if (len >= 3 && seq[1] == '[') {
        uint32_t num = 0;
        int digits = len >= 4 && seq[len - 1] == '~';

        for (k = 2; digits && k < len - 1; k++) {
            if (seq[k] < '0' || seq[k] > '9')
                digits = 0;
            else
                num = num * 10 + (seq[k] - '0');
        }
        out[n++] = CSI;
        for (i = 0; digits && i < sizeof(fkeys); i++)
            if (fkeys[i] == num)
                break;
        if (digits && i < sizeof(fkeys)) {
            out[n++] = '4' + i;
            out[n++] = '~';
        } else {
            for (k = 2; k < len && n < sizeof(out); k++)
                out[n++] = seq[k];
        }
    } else {
        for (k = 0; k < len && n < sizeof(out); k++)
            out[n++] = seq[k];
    }
    in_append(ld, out, n);
}

/* A complete escape sequence the terminal sent (TTYDISC_AMIGA, IEXTEN). */
static void amiga_escape(struct ptyld *ld, const uint8_t *seq, uint32_t n)
{
    if (!(n == 3 && seq[1] == '[' && seq[2] == 'Z'))
        cycle_reset(ld);
    if (xterm_active(ld))
        in_append(ld, seq, n);
    else if (!canonical(ld))
        raw_escape(ld, seq, n);
    else
        cooked_escape(ld, seq, n);
}

/* One character (ISO-8859-1 after IEXTEN) through TTYDISC_AMIGA. */
static void amiga_char_in(struct ptyld *ld, uint8_t c)
{
    if (c != '\t')
        cycle_reset(ld);

    if ((ld->cur.lflag & ISIG) && !xterm_active(ld) && !is_cc(ld, VEOF, c)) {
        if (is_cc(ld, VINTR, c))
            event(ld, PTYLD_EV_INTR);
        else if (is_cc(ld, VQUIT, c))
            event(ld, PTYLD_EV_QUIT);
        else if (is_cc(ld, VSUSP, c))
            event(ld, PTYLD_EV_SUSP);
        else if (c >= 0x04 && c <= 0x06)
            event(ld, PTYLD_EV_BREAK_D + (c - 0x04));
    }

    if (!canonical(ld)) {
        /* As con-handler's raw mode: break keys are input too. */
        in_append(ld, &c, 1);
        echo_bytes(ld, &c, 1);
        return;
    }

    if (is_cc(ld, VEOF, c)) {
        /* The line as it is, without a newline; on an empty line, the end
           of file. */
        line_submit(ld);
        return;
    }

    switch (c) {
    case '\r':
    case '\n':
        history_add(ld, buf_data(&ld->line), buf_size(&ld->line));
        line_move(ld, buf_size(&ld->line));
        buf_append(&ld->line, (const uint8_t *)"\n", 1);
        line_submit(ld);
        /* A new command: whatever ran before is no hint for it. */
        ld->xterm_seen = 0;
        echo_text(ld, "\n");
        break;
    case 0x08:
    case 0x7f:
        if (ld->line_pos)
            line_delete(ld, ld->line_pos - 1, 1);
        break;
    case 0x01:  /* CTRL-A: start of line */
        line_move(ld, 0);
        break;
    case 0x1a:  /* CTRL-Z: end of line */
        line_move(ld, buf_size(&ld->line));
        break;
    case 0x0b:  /* CTRL-K: delete to the end */
        line_delete(ld, ld->line_pos, buf_size(&ld->line) - ld->line_pos);
        break;
    case 0x15:  /* CTRL-U: delete to the start */
        line_delete(ld, 0, ld->line_pos);
        break;
    case 0x18:  /* CTRL-X: the whole line */
        erase_line(ld);
        break;
    case '\t':
        complete(ld, 0);
        break;
    default:
        if (c >= 0x20)
            line_insert(ld, &c, 1);
        break;
    }
}

/* Length of the escape sequence at seq[0] (ESC), or 0 if it is cut off. */
static uint32_t escape_length(const uint8_t *seq, uint32_t len)
{
    uint32_t i;

    if (len < 2)
        return 0;
    if (seq[1] == 'O')
        return len >= 3 ? 3 : 0;
    if (seq[1] != '[')
        return 2;
    for (i = 2; i < len; i++)
        if (seq[i] >= 0x40 && seq[i] <= 0x7e)
            return i + 1;
    return 0;
}

/* UTF-8 to ISO-8859-1; anything outside it becomes '?'. Returns 1 and sets
   *c when a character is complete. */
static int amiga_decode(struct ptyld *ld, uint8_t b, uint8_t *c)
{
    if (ld->u8_need) {
        if ((b & 0xc0) == 0x80) {
            ld->u8_cp = (ld->u8_cp << 6) | (b & 0x3f);
            if (--ld->u8_need)
                return 0;
            *c = ld->u8_cp < 0x100 ? (uint8_t)ld->u8_cp : '?';
            return 1;
        }
        /* Cut short: what came so far was no character. */
        ld->u8_need = 0;
        amiga_char_in(ld, '?');
    }
    if (b < 0x80) {
        *c = b;
        return 1;
    }
    if ((b & 0xe0) == 0xc0) {
        ld->u8_cp = b & 0x1f;
        ld->u8_need = 1;
    } else if ((b & 0xf0) == 0xe0) {
        ld->u8_cp = b & 0x0f;
        ld->u8_need = 2;
    } else if ((b & 0xf8) == 0xf0) {
        ld->u8_cp = b & 0x07;
        ld->u8_need = 3;
    } else {
        *c = '?';
        return 1;
    }
    return 0;
}

static void amiga_byte(struct ptyld *ld, uint8_t b)
{
    uint8_t c;

    if (!(ld->cur.lflag & IEXTEN)) {
        amiga_char_in(ld, b);
        return;
    }
    if (ld->esc_len || b == ESC) {
        uint32_t n;

        if (ld->u8_need) {
            ld->u8_need = 0;
            amiga_char_in(ld, '?');
        }
        if (ld->esc_len && b == ESC) {
            /* A new escape: the one before was a key of its own. */
            amiga_escape(ld, ld->esc, ld->esc_len);
            ld->esc_len = 0;
        }
        ld->esc[ld->esc_len++] = b;
        n = escape_length(ld->esc, ld->esc_len);
        if (n || ld->esc_len == sizeof(ld->esc)) {
            amiga_escape(ld, ld->esc, ld->esc_len);
            ld->esc_len = 0;
        }
        return;
    }
    if (amiga_decode(ld, b, &c))
        amiga_char_in(ld, c);
}

void ptyld_input_flush_pending(struct ptyld *ld)
{
    /* A lone Escape at the end of what the terminal sent is the Escape key;
       a longer sequence cut off waits for the rest. */
    if (ld->esc_len == 1) {
        ld->esc_len = 0;
        cycle_reset(ld);
        if (xterm_active(ld) || !canonical(ld)) {
            uint8_t esc = ESC;
            in_append(ld, &esc, 1);
        }
    }
}

int ptyld_input_room(const struct ptyld *ld)
{
    return !ld->ended
        && buf_size(&ld->in) + buf_size(&ld->line) < PTYLD_IN_LIMIT
        && buf_size(&ld->out) < PTYLD_OUT_HARD;
}

uint32_t ptyld_write_input(struct ptyld *ld, const uint8_t *src, uint32_t len)
{
    uint32_t i;

    for (i = 0; i < len && ptyld_input_room(ld); i++) {
        if (ld->disc == PTYLD_DISC_AMIGA)
            amiga_byte(ld, src[i]);
        else
            tty_char(ld, src[i]);
    }
    if (i == len)
        ptyld_input_flush_pending(ld);
    return i;
}

void ptyld_end_input(struct ptyld *ld)
{
    /* A half-typed line is read as it is, then the end of file. */
    if (canonical(ld) && buf_size(&ld->line))
        line_submit(ld);
    ld->ended = 1;
}

/* --- Reads by the program ---------------------------------------------- */

int ptyld_readable(const struct ptyld *ld)
{
    uint64_t pos;

    if (ld->ended)
        return 1;
    if (canonical(ld))
        return bounds_first(ld, &pos);
    return buf_size(&ld->in) > 0;
}

uint32_t ptyld_input_pending(const struct ptyld *ld)
{
    uint64_t pos;

    if (canonical(ld) && !ld->ended)
        return bounds_first(ld, &pos) ? (uint32_t)(pos - ld->in_taken) : 0;
    return buf_size(&ld->in);
}

int ptyld_read_state(const struct ptyld *ld, uint32_t want, int timer_expired,
                     uint32_t *timer_ds)
{
    uint32_t avail = buf_size(&ld->in), vmin, vtime;

    *timer_ds = 0;
    if (ld->ended || want == 0)
        return PTYLD_READ_NOW;
    if (canonical(ld))
        return ptyld_readable(ld) ? PTYLD_READ_NOW : PTYLD_READ_WAIT;

    vmin = ld->cur.cc[VMIN];
    vtime = ld->cur.cc[VTIME];
    if (vmin > want)
        vmin = want;
    if (vmin == 0 && vtime == 0)
        return PTYLD_READ_NOW;
    if (vmin == 0) {
        /* A timer from the start of the read; any byte ends it. */
        if (avail || timer_expired)
            return PTYLD_READ_NOW;
        *timer_ds = vtime;
        return PTYLD_READ_WAIT;
    }
    if (avail >= vmin)
        return PTYLD_READ_NOW;
    if (vtime && avail) {
        /* An inter-byte timer, from the last byte that came. */
        if (timer_expired)
            return PTYLD_READ_NOW;
        *timer_ds = vtime;
    }
    return PTYLD_READ_WAIT;
}

uint32_t ptyld_read_input(struct ptyld *ld, uint8_t *dst, uint32_t len)
{
    uint64_t pos;
    uint32_t n;

    if (!canonical(ld)) {
        n = buf_take(&ld->in, dst, len);
        ld->in_taken += n;
        return n;
    }
    if (!bounds_first(ld, &pos)) {
        /* The end of input: what is left, then the end of file. */
        n = buf_take(&ld->in, dst, len);
        ld->in_taken += n;
        return n;
    }
    if (pos - ld->in_taken < len)
        len = (uint32_t)(pos - ld->in_taken);
    n = buf_take(&ld->in, dst, len);
    ld->in_taken += n;
    if (ld->in_taken == pos)
        buf_take(&ld->bounds, 0, sizeof(pos));
    return n;
}
