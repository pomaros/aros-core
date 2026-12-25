/* Copyright (C) 2026, John KNIPPER <code@jkn.me>.
 * Distributed under the AROS Public License 1.1.
 *
 * Host fixture: the PTY: line discipline (workbench/fs/pty/ptyld.c),
 * compiled unchanged with AROS's <termios.h> values, run with ASan and
 * UBSan. Each case prints "[PTYLD] PASS name" or "[PTYLD] FAIL name: why";
 * the last line is "[PTYLD] result=PASS|FAIL pass=N fail=N".
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ptyld.h"

void *ptyld_alloc(size_t size) { return malloc(size); }
void ptyld_free(void *mem) { free(mem); }

static int passed, failed;
static const char *current;
static int case_failed;

#define CHECK(c) do { if (!(c) && !case_failed) { \
    printf("[PTYLD] FAIL %s: %s (line %d)\n", current, #c, __LINE__); \
    case_failed = 1; } } while (0)

static void begin(const char *name) { current = name; case_failed = 0; }
static void end(void)
{
    if (case_failed)
        failed++;
    else {
        passed++;
        printf("[PTYLD] PASS %s\n", current);
    }
}

/* --- hooks ------------------------------------------------------------- */

static int events[16], nevents;
static void on_event(void *ctx, int ev) { (void)ctx; if (nevents < 16) events[nevents++] = ev; }

static const char *const names[] = { "Assign", "Avail", "Copy", "Delete", "Dir", 0 };
static int on_complete(void *ctx, const uint8_t *word, uint32_t len, int withinfo,
                       struct ptyld_matches *m, uint32_t *typed)
{
    int i;
    (void)ctx; (void)withinfo;
    *typed = len;
    for (i = 0; names[i]; i++)
        if (strncasecmp(names[i], (const char *)word, len) == 0)
            ptyld_add_match(m, (const uint8_t *)names[i], strlen(names[i]), 0);
    return 1;
}
static const struct ptyld_hooks hooks = { 0, on_event, on_complete };

static struct ptyld ld;

static void fresh(int disc)
{
    ptyld_init(&ld, &hooks);
    if (disc != PTYLD_DISC_AMIGA)
        ptyld_set_disc(&ld, disc);
    nevents = 0;
}

static void type(const char *s) { CHECK(ptyld_write_input(&ld, (const uint8_t *)s, strlen(s)) == strlen(s)); }
static void typen(const void *s, uint32_t n) { CHECK(ptyld_write_input(&ld, s, n) == n); }
static void prog(const char *s) { CHECK(ptyld_write_output(&ld, (const uint8_t *)s, strlen(s)) == strlen(s)); }

/* What the terminal reads, as a C string. */
static char term[8192];
static const char *screen(void)
{
    uint32_t n = ptyld_read_output(&ld, (uint8_t *)term, sizeof(term) - 1);
    term[n] = 0;
    return term;
}

/* A read by the program, as a C string; "<WAIT>" when it would wait. */
static char got[8192];
static const char *readp(uint32_t want)
{
    uint32_t t, n;
    if (ptyld_read_state(&ld, want, 0, &t) != PTYLD_READ_NOW)
        return "<WAIT>";
    n = ptyld_read_input(&ld, (uint8_t *)got, want < sizeof(got) - 1 ? want : sizeof(got) - 1);
    got[n] = 0;
    return got;
}

static void cleanup(void) { ptyld_free_all(&ld); }

/* --- TTYDISC_TTY ------------------------------------------------------- */

static void tty_canonical(void)
{
    begin("tty canonical line, erase, kill, echo");
    fresh(PTYLD_DISC_TTY);
    type("lsx\x7f -l");
    CHECK(strcmp(readp(100), "<WAIT>") == 0);
    CHECK(!ptyld_readable(&ld));
    type("\r");
    CHECK(ptyld_readable(&ld));
    CHECK(strcmp(screen(), "lsx\b \b -l\r\n") == 0);
    CHECK(strcmp(readp(100), "ls -l\n") == 0);
    type("junk\x15ok\n");
    CHECK(strcmp(readp(100), "ok\n") == 0);
    type("one\ntwo\n");
    CHECK(strcmp(readp(2), "on") == 0);
    CHECK(strcmp(readp(100), "e\n") == 0);
    CHECK(strcmp(readp(100), "two\n") == 0);
    CHECK(strcmp(readp(100), "<WAIT>") == 0);
    end();
    cleanup();
}

static void tty_eof(void)
{
    begin("tty VEOF: partial line, then end of file");
    fresh(PTYLD_DISC_TTY);
    type("abc\x04");
    CHECK(strcmp(readp(100), "abc") == 0);
    type("\x04");
    CHECK(ptyld_readable(&ld));
    CHECK(ptyld_read_input(&ld, (uint8_t *)got, 100) == 0);
    CHECK(strcmp(readp(100), "<WAIT>") == 0);
    end();
    cleanup();
}

static void tty_isig(void)
{
    begin("tty ISIG: VINTR, VQUIT, VSUSP flush and signal");
    fresh(PTYLD_DISC_TTY);
    type("half\x03");
    type("\x1c\x1a");
    CHECK(nevents == 3 && events[0] == PTYLD_EV_INTR && events[1] == PTYLD_EV_QUIT
          && events[2] == PTYLD_EV_SUSP);
    type("x\n");
    CHECK(strcmp(readp(100), "x\n") == 0);
    end();
    cleanup();
}

static void tty_vdisable(void)
{
    struct ptyld_modes m;

    begin("tty: control characters set to 0 or _POSIX_VDISABLE are off");
    fresh(PTYLD_DISC_TTY);
    CHECK(ld.cur.cc[VEOL] == 0xff);
    m = ld.cur;
    m.cc[VINTR] = 0;
    m.cc[VQUIT] = 0xff;
    m.cc[VKILL] = 0;
    ptyld_set_modes(&ld, &m);
    typen("a\0\x03\x1c\x15\xff\n", 7);
    CHECK(nevents == 0);
    CHECK(memcmp(readp(100), "a\0\x03\x1c\x15\xff\n", 7) == 0);
    end();
    cleanup();
}

static void tty_raw_vmin_vtime(void)
{
    struct ptyld_modes m;
    uint32_t t;

    begin("tty raw: VMIN/VTIME, no echo, no OPOST");
    fresh(PTYLD_DISC_TTY);
    m = ld.cur;
    m.lflag &= ~(ICANON | ECHO | ISIG | IEXTEN);
    m.oflag &= ~OPOST;
    m.iflag = 0;
    m.cc[VMIN] = 3;
    m.cc[VTIME] = 0;
    ptyld_set_modes(&ld, &m);
    type("ab");
    CHECK(strcmp(readp(10), "<WAIT>") == 0);
    CHECK(ptyld_readable(&ld));
    type("\rd");
    CHECK(strcmp(readp(10), "ab\rd") == 0);
    CHECK(strcmp(screen(), "") == 0);
    prog("x\ny");
    CHECK(strcmp(screen(), "x\ny") == 0);
    /* VMIN larger than the read: the read's size is enough */
    type("12");
    CHECK(strcmp(readp(2), "12") == 0);
    /* VMIN 0, VTIME 5: a timer from the start, any byte ends it */
    m.cc[VMIN] = 0; m.cc[VTIME] = 5;
    ptyld_set_modes(&ld, &m);
    CHECK(ptyld_read_state(&ld, 10, 0, &t) == PTYLD_READ_WAIT && t == 5);
    CHECK(ptyld_read_state(&ld, 10, 1, &t) == PTYLD_READ_NOW);
    CHECK(ptyld_read_input(&ld, (uint8_t *)got, 10) == 0);
    /* VMIN 2, VTIME 1: the inter-byte timer starts with the first byte */
    m.cc[VMIN] = 2; m.cc[VTIME] = 1;
    ptyld_set_modes(&ld, &m);
    CHECK(ptyld_read_state(&ld, 10, 0, &t) == PTYLD_READ_WAIT && t == 0);
    type("z");
    CHECK(ptyld_read_state(&ld, 10, 0, &t) == PTYLD_READ_WAIT && t == 1);
    CHECK(ptyld_read_state(&ld, 10, 1, &t) == PTYLD_READ_NOW);
    CHECK(ptyld_read_input(&ld, (uint8_t *)got, 10) == 1 && got[0] == 'z');
    /* VMIN 0, VTIME 0: at once, even empty */
    m.cc[VMIN] = 0; m.cc[VTIME] = 0;
    ptyld_set_modes(&ld, &m);
    CHECK(ptyld_read_state(&ld, 10, 0, &t) == PTYLD_READ_NOW);
    end();
    cleanup();
}

static void tty_onlcr_icrnl(void)
{
    struct ptyld_modes m;

    begin("tty OPOST/ONLCR, OCRNL, IGNCR, ISTRIP, ECHONL");
    fresh(PTYLD_DISC_TTY);
    prog("a\nb");
    CHECK(strcmp(screen(), "a\r\nb") == 0);
    m = ld.cur;
    m.oflag |= OCRNL;
    m.iflag |= IGNCR | ISTRIP;
    m.lflag &= ~ECHO;
    m.lflag |= ECHONL;
    ptyld_set_modes(&ld, &m);
    prog("x\ry");
    CHECK(strcmp(screen(), "x\ny") == 0);
    typen("q\r\xe1\n", 4);
    CHECK(strcmp(screen(), "\r\n") == 0);
    CHECK(strcmp(readp(10), "qa\n") == 0);
    end();
    cleanup();
}

/* --- TTYDISC_AMIGA ----------------------------------------------------- */

static void amiga_output_translation(void)
{
    begin("amiga output: ISO-8859-1 to UTF-8, CSI, LF, FF, pens");
    fresh(PTYLD_DISC_AMIGA);
    prog("\xe9t\xe9\n");
    CHECK(strcmp(screen(), "\xc3\xa9t\xc3\xa9\r\n") == 0);
    prog("\x9b" "1;31m\x1b[0m\x9b>1m\f");
    CHECK(strcmp(screen(), "\x1b[1;31m\x1b[0m\x1b[H\x1b[2J") == 0);
    /* split escape across writes */
    prog("\x1b");
    prog("[2");
    prog("J");
    CHECK(strcmp(screen(), "\x1b[2J") == 0);
    end();
    cleanup();
}

static void amiga_utf8_output(void)
{
    begin("amiga output: UTF-8 stays as it is");
    fresh(PTYLD_DISC_AMIGA);
    prog("caf\xc3\xa9 \xe2\x82\xac \xf0\x9f\x98\x80\n");
    CHECK(strcmp(screen(), "caf\xc3\xa9 \xe2\x82\xac \xf0\x9f\x98\x80\r\n") == 0);
    prog("\xc3\x9bn");               /* a U with circumflex, not a CSI */
    CHECK(strcmp(screen(), "\xc3\x9bn") == 0);
    prog("\xe2\x82");                /* cut by the end of a write */
    CHECK(strcmp(screen(), "") == 0);
    prog("\xac!");
    CHECK(strcmp(screen(), "\xe2\x82\xac!") == 0);
    prog("\xe2");
    prog("\x82");
    prog("\xac");
    CHECK(strcmp(screen(), "\xe2\x82\xac") == 0);
    prog("\xe9");                    /* held, then no UTF-8 after all */
    prog("t\xe9");
    CHECK(strcmp(screen(), "\xc3\xa9t\xc3\xa9") == 0);
    prog("\xe9");                    /* ISO-8859-1 again: at once */
    CHECK(strcmp(screen(), "\xc3\xa9") == 0);
    prog("\xc9\x9b" "1mx");          /* a letter, then an 8-bit CSI */
    CHECK(strcmp(screen(), "\xc3\x89\x1b[1mx") == 0);
    prog("\xc0\xaf\xed\xa0\x80");   /* overlong, a surrogate: no UTF-8 */
    CHECK(strcmp(screen(), "\xc3\x80\xc2\xaf\xc3\xad\xc2\xa0\xc2\x80") == 0);
    cleanup();
    end();
}

static void amiga_bounds(void)
{
    begin("amiga window bounds report (CSI 0 SPACE q)");
    fresh(PTYLD_DISC_AMIGA);
    ptyld_set_winsize(&ld, 40, 132, 0, 0);
    ptyld_set_conmode(&ld, 1);
    prog("\x9b" "0 q");
    CHECK(strcmp(screen(), "") == 0);
    CHECK(strcmp(readp(100), "\x9b" "1;1;40;132 r") == 0);
    end();
    cleanup();
}

static void amiga_cooked_editing(void)
{
    begin("amiga cooked: UTF-8 in, cursor keys, delete, history, echo");
    fresh(PTYLD_DISC_AMIGA);
    type("d\xc3\xa9r");
    CHECK(strcmp(screen(), "d\xc3\xa9r") == 0);
    type("\x1b[D\x1b[D\x7f");     /* left left backspace: "\xe9r" left */
    type("\r");
    CHECK(strcmp(readp(100), "\xe9r\n") == 0);
    type("list\r");
    CHECK(strcmp(readp(100), "list\n") == 0);
    type("\x1b[A\x1b[A\r");        /* up up: the older line */
    CHECK(strcmp(readp(100), "\xe9r\n") == 0);
    type("abc\x01X\x1a" "Y\r");     /* CTRL-A home, CTRL-Z end */
    CHECK(strcmp(readp(100), "XabcY\n") == 0);
    type("gone\x18kept\r");         /* CTRL-X */
    CHECK(strcmp(readp(100), "kept\n") == 0);
    end();
    cleanup();
}

static void amiga_split_escape(void)
{
    begin("amiga: escape and UTF-8 split across writes, lone Escape");
    fresh(PTYLD_DISC_AMIGA);
    type("ab");
    type("\x1b[");                  /* cut after ESC [: the rest follows */
    type("D");                      /* cursor left, not three characters */
    type("\xc3");
    type("\xa9\r");
    CHECK(strcmp(readp(100), "a\xe9" "b\n") == 0);
    ptyld_set_conmode(&ld, 1);
    type("\x1b");                   /* the Escape key alone */
    CHECK(strcmp(readp(100), "\x1b") == 0);
    type("\x1b[A\x1bOP\x1b[17~");   /* raw: Amiga console keys */
    CHECK(strcmp(readp(100), "\x9b" "A\x9b" "0~\x9b" "5~") == 0);
    end();
    cleanup();
}

static void amiga_breaks_eof(void)
{
    begin("amiga: CTRL-C..F breaks, CTRL-\\ end of file, VEOF set to CTRL-D");
    fresh(PTYLD_DISC_AMIGA);
    type("\x03\x04\x05\x06");
    CHECK(nevents == 4 && events[0] == PTYLD_EV_INTR && events[1] == PTYLD_EV_BREAK_D
          && events[2] == PTYLD_EV_BREAK_E && events[3] == PTYLD_EV_BREAK_F);
    CHECK(strcmp(readp(100), "<WAIT>") == 0);
    type("\x1c");
    CHECK(ptyld_readable(&ld) && ptyld_read_input(&ld, (uint8_t *)got, 10) == 0);
    {
        struct ptyld_modes m = ld.cur;
        m.cc[VEOF] = 0x04;
        ptyld_set_modes(&ld, &m);
    }
    nevents = 0;
    type("\x04");
    CHECK(nevents == 0);
    CHECK(ptyld_readable(&ld) && ptyld_read_input(&ld, (uint8_t *)got, 10) == 0);
    end();
    cleanup();
}

static void amiga_xterm_program(void)
{
    begin("amiga: raw program writing CSI ? gets xterm keys and plain LF");
    fresh(PTYLD_DISC_AMIGA);
    ptyld_set_conmode(&ld, 1);
    prog("\x1b[?25l");
    CHECK(strcmp(screen(), "\x1b[?25l") == 0);
    prog("a\nb");
    CHECK(strcmp(screen(), "a\nb") == 0);
    nevents = 0;
    type("\x1b[A\x03");
    CHECK(nevents == 0);
    CHECK(strcmp(readp(100), "\x1b[A\x03") == 0);
    ptyld_set_conmode(&ld, 0);      /* cooked again: an Amiga program */
    prog("c\n");
    CHECK(strcmp(screen(), "c\r\n") == 0);
    end();
    cleanup();
}

static void amiga_transparent(void)
{
    begin("amiga: SetMode 2 and cfmakeraw pass bytes untouched");
    fresh(PTYLD_DISC_AMIGA);
    ptyld_set_conmode(&ld, 2);
    prog("\xc3\xa9\n\x9b");
    CHECK(memcmp(screen(), "\xc3\xa9\n\x9b", 4) == 0);
    type("\xc3\xa9\x03\x1b[A");
    CHECK(nevents == 0);
    CHECK(strcmp(readp(100), "\xc3\xa9\x03\x1b[A") == 0);
    ptyld_set_conmode(&ld, 0);
    {
        struct ptyld_modes m = ld.cur;
        m.lflag &= ~(ECHO | ICANON | ISIG | IEXTEN);
        m.oflag &= ~OPOST;
        ptyld_set_modes(&ld, &m);
    }
    prog("\xe9\n");
    CHECK(strcmp(screen(), "\xe9\n") == 0);
    end();
    cleanup();
}

static void amiga_halfline_to_raw(void)
{
    begin("amiga: a half-typed line becomes raw input; raw leftovers are one line");
    fresh(PTYLD_DISC_AMIGA);
    type("half");
    ptyld_set_conmode(&ld, 1);
    CHECK(strcmp(readp(2), "ha") == 0);
    ptyld_set_conmode(&ld, 0);
    CHECK(strcmp(readp(100), "lf") == 0);
    CHECK(strcmp(readp(100), "<WAIT>") == 0);
    end();
    cleanup();
}

static void amiga_noecho(void)
{
    struct ptyld_modes m;

    begin("amiga cooked without ECHO: nothing reaches the terminal");
    fresh(PTYLD_DISC_AMIGA);
    m = ld.cur;
    m.lflag &= ~ECHO;
    ptyld_set_modes(&ld, &m);
    type("secret\x7f\x1b[D\r");
    CHECK(strcmp(screen(), "") == 0);
    CHECK(strcmp(readp(100), "secre\n") == 0);
    end();
    cleanup();
}

static void amiga_completion(void)
{
    begin("amiga TAB completion: common prefix, listing, cycling");
    fresh(PTYLD_DISC_AMIGA);
    prog("1.SYS:> ");
    (void)screen();
    type("Di\t");
    CHECK(strstr(screen(), "Dir") != NULL);
    type("\r");
    CHECK(strcmp(readp(100), "Dir \n") == 0);
    type("A\t");                     /* Assign, Avail: listed */
    CHECK(strstr(screen(), "Assign") && strstr(term, "Avail"));
    type("\t\r");                    /* first of the cycle */
    CHECK(strcmp(readp(100), "Assign \n") == 0);
    end();
    cleanup();
}

/* --- Flow control, end, flush ----------------------------------------- */

static void flow_control(void)
{
    static uint8_t data[1 << 20], back[1 << 20];
    uint32_t sent = 0, recvd = 0, n, rounds = 0, t;
    struct ptyld_modes m;
    int ok = 1;

    begin("1 MiB each way through bounded buffers with a slow reader");
    fresh(PTYLD_DISC_TTY);
    m = ld.cur;
    m.lflag &= ~(ICANON | ECHO | ISIG | IEXTEN);
    m.oflag &= ~OPOST;
    m.iflag = 0;
    ptyld_set_modes(&ld, &m);
    for (n = 0; n < sizeof(data); n++)
        data[n] = (uint8_t)(n * 7 + (n >> 9));
    /* terminal to program, the program reading 100 bytes at a time */
    while (recvd < sizeof(data) && rounds++ < 1000000) {
        if (sent < sizeof(data)) {
            n = ptyld_write_input(&ld, data + sent, sizeof(data) - sent);
            sent += n;
            if (ptyld_input_pending(&ld) > PTYLD_IN_LIMIT)
                ok = 0;
        }
        if (ptyld_read_state(&ld, 100, 0, &t) == PTYLD_READ_NOW)
            recvd += ptyld_read_input(&ld, back + recvd, 100);
    }
    CHECK(ok);
    CHECK(recvd == sizeof(data) && memcmp(data, back, sizeof(data)) == 0);
    /* program to terminal */
    sent = recvd = 0;
    rounds = 0;
    while (recvd < sizeof(data) && rounds++ < 1000000) {
        if (sent < sizeof(data))
            sent += ptyld_write_output(&ld, data + sent, sizeof(data) - sent);
        if (ptyld_output_pending(&ld) > PTYLD_OUT_LIMIT)
            ok = 0;
        recvd += ptyld_read_output(&ld, back + recvd, 77);
    }
    CHECK(ok);
    CHECK(recvd == sizeof(data) && memcmp(data, back, sizeof(data)) == 0);
    end();
    cleanup();
}

static void end_and_flush(void)
{
    begin("end of input: the half line, then EOF for good; tcflush");
    fresh(PTYLD_DISC_TTY);
    type("done\nhalf");
    ptyld_end_input(&ld);
    CHECK(!ptyld_input_room(&ld));
    CHECK(strcmp(readp(100), "done\n") == 0);
    CHECK(strcmp(readp(100), "half") == 0);
    CHECK(ptyld_readable(&ld) && ptyld_read_input(&ld, (uint8_t *)got, 10) == 0);
    CHECK(ptyld_readable(&ld) && ptyld_read_input(&ld, (uint8_t *)got, 10) == 0);
    cleanup();
    fresh(PTYLD_DISC_TTY);
    type("lost\nlost too");
    prog("out");
    ptyld_flush(&ld, TCIOFLUSH);
    CHECK(strcmp(readp(100), "<WAIT>") == 0 && ptyld_output_pending(&ld) == 0);
    type("new\n");
    CHECK(strcmp(readp(100), "new\n") == 0);
    end();
    cleanup();
}

static void disc_switch(void)
{
    begin("switching discipline loads its defaults");
    fresh(PTYLD_DISC_AMIGA);
    CHECK(ld.cur.cc[VEOF] == 0x1c);
    ptyld_set_disc(&ld, PTYLD_DISC_TTY);
    CHECK(ld.cur.cc[VEOF] == 0x04 && ld.cur.cc[VSUSP] == 0x1a);
    prog("\xe9");
    CHECK(strcmp(screen(), "\xe9") == 0);
    ptyld_set_disc(&ld, PTYLD_DISC_AMIGA);
    prog("\xe9");
    CHECK(strcmp(screen(), "\xc3\xa9") == 0);
    end();
    cleanup();
}

static void hostile_input(void)
{
    static uint8_t junk[200000];
    uint32_t i, t;
    int disc, mode;

    begin("random bytes in every discipline and mode stay in bounds");
    srand(1);
    for (i = 0; i < sizeof(junk); i++)
        junk[i] = (uint8_t)rand();
    for (disc = 0; disc < 2; disc++)
        for (mode = 0; mode < 3; mode++) {
            uint32_t off = 0;
            fresh(disc);
            ptyld_set_conmode(&ld, mode);
            while (off < sizeof(junk)) {
                uint32_t chunk = 1 + rand() % 300;
                if (chunk > sizeof(junk) - off)
                    chunk = sizeof(junk) - off;
                off += ptyld_write_input(&ld, junk + off, chunk);
                ptyld_write_output(&ld, junk + (off * 31) % (sizeof(junk) - 400), 1 + rand() % 400);
                (void)screen();
                if (ptyld_read_state(&ld, 512, 1, &t) == PTYLD_READ_NOW)
                    ptyld_read_input(&ld, (uint8_t *)got, 512);
                if (!ptyld_input_room(&ld) && !ptyld_readable(&ld)) {
                    /* a full canonical line with no end: the terminal ends it */
                    ptyld_flush(&ld, TCIFLUSH);
                }
            }
            CHECK(ptyld_output_pending(&ld) <= PTYLD_OUT_HARD + 4096);
            cleanup();
        }
    end();
}

int main(void)
{
    tty_canonical();
    tty_eof();
    tty_isig();
    tty_vdisable();
    tty_raw_vmin_vtime();
    tty_onlcr_icrnl();
    amiga_output_translation();
    amiga_utf8_output();
    amiga_bounds();
    amiga_cooked_editing();
    amiga_split_escape();
    amiga_breaks_eof();
    amiga_xterm_program();
    amiga_transparent();
    amiga_halfline_to_raw();
    amiga_noecho();
    amiga_completion();
    flow_control();
    end_and_flush();
    disc_switch();
    hostile_input();
    printf("[PTYLD] result=%s pass=%d fail=%d\n", failed ? "FAIL" : "PASS", passed, failed);
    return failed ? 1 : 0;
}
