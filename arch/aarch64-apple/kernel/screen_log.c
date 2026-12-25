/*
 * Copyright (C) 2026 John KNIPPER <code@jkn.me>
 *
 * Licensed under the AROS Public License (APL) Version 1.1
 *
 * Desc: The boot log on the panel. Between the loader's last checkpoint
 *       and the desktop the kernel writes to the evidence channel only,
 *       and the screen stays black; this mirrors every character onto the
 *       framebuffer the loader retained, with its own 5x7 font, until the
 *       desktop is about to claim the screen. The text scrolls at a steady
 *       pace: the timer interrupt moves it on by a few lines forty times a
 *       second. Before the timer runs and after a halt each line is drawn
 *       when it is written.
 */

#include <aros/apple/bootinfo.h>
#include <aros/apple/startup.h>
#include <stdint.h>

#include <aros/apple/klog.h>

#include "kernel_intern.h"
#include "boot_font.h"
#include "boot_stage_row.h"
#include "boot_diag.h"

extern intptr_t AROSAppleKernelLogRecord(void);

#define SCALE 2U
#define ADVANCE_X ((GLYPH_W + 1U) * SCALE)
#define ADVANCE_Y ((GLYPH_H + 2U) * SCALE)
#define MARGIN 8U


static struct AROSAppleFramebufferInfo screen;
static int screen_state; /* 0 unknown, 1 drawing, -1 off */
static uint32_t columns;
static uint32_t rows;
static uint32_t cursor_x;
static uint32_t cursor_y;
/* The text and what of it is on the panel; only the difference is drawn. The
 * rows of the text are a ring that starts at text_top. */
#define ROWS_MAX 128U
#define COLUMNS_MAX 256U
static char text[ROWS_MAX][COLUMNS_MAX];
static char shown[ROWS_MAX][COLUMNS_MAX];
static uint32_t text_top;
static uint64_t text_tail;  /* how far the text has come in the log ring */
static int text_paced;      /* the timer interrupt moves the text on */
static int text_halted;     /* a halt report: nobody else draws any more */
static uint32_t pixel_on;
static uint32_t pixel_off;

static uint32_t pixel_value(uint32_t format, uint32_t r8, uint32_t g8, uint32_t b8)
{
    if (format == AROS_BOOTINFO_FB_X2R10G10B10)
        return ((r8 << 2) << 20) | ((g8 << 2) << 10) | (b8 << 2);
    return (r8 << 16) | (g8 << 8) | b8; /* 8-bit-per-channel fallbacks */
}

static void fill(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t value)
{
    uint32_t row;
    uint32_t column;

    for (row = 0; row < h; ++row) {
        volatile uint32_t *line = (volatile uint32_t *)(uintptr_t)(
            screen.physical_address + (uint64_t)(y + row) * screen.pitch) + x;

        for (column = 0; column < w; ++column)
            line[column] = value;
    }
}

/*
 * The kernel argument "quiet" (a word of /chosen bootargs) keeps the boot
 * log off the panel: the firmware's logo stays until the desktop is shown.
 * The log still reaches every evidence channel, and a halt report takes the
 * panel whatever the argument says.
 */
static int quiet_boot(void)
{
    static const char word[] = "quiet";
    const void *fdt;
    uint64_t fdt_size;
    const uint8_t *value;
    uint32_t length;
    uint32_t index = 0;

    if (!AROSAppleKernelRetainedDeviceTree(&fdt, &fdt_size) ||
            !AROSAppleKernelChosenProperty(fdt, fdt_size, "bootargs", &value, &length))
        return 0;
    while (index < length && value[index] != 0) {
        uint32_t start = index;
        uint32_t match = 0;

        while (index < length && value[index] != 0 && value[index] != ' ') {
            if (match == index - start && match < sizeof(word) - 1U &&
                    value[index] == (uint8_t)word[match])
                ++match;
            ++index;
        }
        if (match == sizeof(word) - 1U && index - start == match)
            return 1;
        while (index < length && value[index] == ' ')
            ++index;
    }
    return 0;
}

static int forced; /* a halt report: draw whatever the boot arguments say */

/*
 * Boot stages on a quiet panel. A module that reaches a stage writes the log
 * line "[stage] NN" (two decimal digits, at the start of a line); the line is
 * in every evidence channel like any other, and here it lights one cell of a
 * row of small pictures under the firmware's logo, so a boot that stops shows
 * how far it came. The numbers continue stage two's checkpoints 04 to 25:
 *
 *   01-03  firmware, U-Boot, loader      (drawn by the loader itself)
 *   04-05  kernel image loaded           06-11  boot contract and memory
 *   12-15  Exec                          16-21  memory handed to Exec
 *   22-25  resident modules              30-39  interrupts, storage, display
 *   40-49  DOS and the boot volume       50-59  Startup-Sequence done
 *   60     the desktop is ready
 *
 * The cell of the last stage reached is amber, the ones before it blue.
 */
static struct AROSAppleFramebufferInfo stage_screen;
static int stage_state;     /* 0 unknown, 1 drawing, -1 off */
static uint32_t stage_lit;  /* cells lit so far */
static uint32_t stage_last = 25U; /* the last number reported; stage two ends at 25 */

static void stage_reached(uint32_t number)
{
    uint32_t lit;

    /* The log has the panel (a verbose boot or a halt report): no pictures. */
    if (stage_state < 0 || screen_state > 0)
        return;
    if (stage_state == 0) {
        stage_state = -1;
        if (!AROSAppleKernelRetainedFramebuffer(&stage_screen) ||
                stage_screen.physical_address == 0 || stage_screen.depth != 30U)
            return;
        stage_state = 1;
    }
    if (boot_stage_cell(number) <= stage_lit)
        return;
    lit = boot_stage_row((volatile uint32_t *)(uintptr_t)stage_screen.physical_address,
        stage_screen.pitch, stage_screen.width, stage_screen.height,
        stage_screen.format == AROS_BOOTINFO_FB_X2R10G10B10, number);
    if (lit != 0)
        stage_lit = lit;
}

/* Follows the log one character at a time and finds "[stage] NN" lines. */
static void stage_follow(int chr)
{
    static const char mark[] = "[stage] ";
    enum { DIGITS = sizeof(mark) - 1U, COMPLETE = DIGITS + 2U, OTHER = ~0U };
    static uint32_t column;     /* characters of the line that matched so far */
    static uint32_t number;

    if (chr == '\n' || chr == '\r') {
        if (column == COMPLETE) {
            stage_last = number;
            stage_reached(number);
        }
        column = 0;
        number = 0;
    } else if (column < DIGITS) {
        column = chr == mark[column] ? column + 1U : OTHER;
    } else if (column < COMPLETE) {
        if (chr >= '0' && chr <= '9') {
            number = number * 10U + (uint32_t)(chr - '0');
            ++column;
        } else
            column = OTHER;
    }
    /* COMPLETE: the rest of the line is the stage's name, for readers of the log. */
}

static int screen_start(void)
{
    uint32_t row, column;

    if (screen_state != 0)
        return screen_state > 0;
    screen_state = -1;
    if (!forced && quiet_boot())
        return 0;
    if (!AROSAppleKernelRetainedFramebuffer(&screen) ||
            screen.physical_address == 0 || screen.width < 64U ||
            screen.height < 64U || screen.pitch < screen.width * 4U ||
            screen.depth != 30U)
        return 0;
    columns = (screen.width - 2U * MARGIN) / ADVANCE_X;
    rows = (screen.height - 2U * MARGIN) / ADVANCE_Y;
    if (columns > COLUMNS_MAX)
        columns = COLUMNS_MAX;
    if (rows > ROWS_MAX)
        rows = ROWS_MAX;
    if (columns < 16U || rows < 4U)
        return 0;
    pixel_on = pixel_value(screen.format, 220, 220, 220);
    pixel_off = pixel_value(screen.format, 0, 0, 0);
    cursor_x = 0;
    cursor_y = 0;
    text_top = 0;
    for (row = 0; row < rows; ++row)
        for (column = 0; column < columns; ++column)
            text[row][column] = shown[row][column] = ' ';
    fill(0, 0, screen.width, screen.height, pixel_off);
    screen_state = 1;
    return 1;
}

static void draw_glyph(uint32_t column, uint32_t row, int chr)
{
    const uint8_t *bits = font[chr - 0x20];
    uint32_t x = MARGIN + column * ADVANCE_X;
    uint32_t y = MARGIN + row * ADVANCE_Y;
    uint32_t line, gx;

    for (line = 0; line < GLYPH_H * SCALE; ++line) {
        volatile uint32_t *pixel = (volatile uint32_t *)(uintptr_t)(
            screen.physical_address + (uint64_t)(y + line) * screen.pitch) + x;

        for (gx = 0; gx < GLYPH_W * SCALE; ++gx)
            pixel[gx] = (bits[line / SCALE] >> (GLYPH_W - 1U - gx / SCALE)) & 1U ?
                pixel_on : pixel_off;
    }
}

/* Brings the panel to the text. */
static void text_paint(void)
{
    uint32_t row, column;

    for (row = 0; row < rows; ++row) {
        const char *line = text[(text_top + row) % rows];

        for (column = 0; column < columns; ++column)
            if (line[column] != shown[row][column]) {
                draw_glyph(column, row, line[column]);
                shown[row][column] = line[column];
            }
    }
}

static void text_newline(void)
{
    uint32_t column;

    cursor_x = 0;
    if (cursor_y + 1U < rows)
        ++cursor_y;
    else
        text_top = (text_top + 1U) % rows;
    for (column = 0; column < columns; ++column)
        text[(text_top + cursor_y) % rows][column] = ' ';
}

/* One character into the text. TRUE when it ended a line. */
static int text_put(int chr)
{
    if (chr == '\n') {
        text_newline();
        return 1;
    }
    if (chr == '\r' || chr == 0x06)
        return 0;
    if (chr < 0x20 || chr > 0x7e)
        chr = '?';
    if (cursor_x >= columns)
        text_newline();
    text[(text_top + cursor_y) % rows][cursor_x++] = (char)chr;
    return 0;
}

/* The log ring's characters from text_tail on, up to that many lines. */
static void text_follow(uint32_t lines)
{
    const struct AROSAppleKernelLog *log =
        (const struct AROSAppleKernelLog *)AROSAppleKernelLogRecord();
    uint64_t end = __atomic_load_n(log->head, __ATOMIC_ACQUIRE);

    if (end - text_tail > 65536U)
        text_tail = end - 65536U;
    while (text_tail < end && lines != 0)
        if (text_put(log->ring[text_tail++ % log->capacity]))
            --lines;
}

/* The timer interrupt: move the text on, faster the further it is behind. */
static void text_tick(uint64_t now, uint64_t frequency)
{
    static uint32_t busy;
    static uint64_t last;
    const struct AROSAppleKernelLog *log;
    uint64_t behind;

    if (screen_state <= 0 || text_halted || now - last < frequency / 40U ||
            __atomic_exchange_n(&busy, 1U, __ATOMIC_ACQUIRE) != 0)
        return;
    last = now;
    log = (const struct AROSAppleKernelLog *)AROSAppleKernelLogRecord();
    if (!text_paced) {
        /* Up to here every character was drawn when it was written. */
        text_tail = __atomic_load_n(log->head, __ATOMIC_ACQUIRE);
        text_paced = 1;
    }
    behind = __atomic_load_n(log->head, __ATOMIC_ACQUIRE) - text_tail;
    if (behind != 0) {
        text_follow(1U + (uint32_t)(behind / 1024U));
        text_paint();
    }
    __atomic_store_n(&busy, 0U, __ATOMIC_RELEASE);
}

/*
 * The diagnostic of a quiet boot that does not reach its desktop. The panel
 * shows a logo until then, so a boot that stops must say so itself: when a
 * CPU halts, and when nothing has happened for DIAG_SILENT_SECONDS or the
 * desktop is not there after DIAG_TOTAL_SECONDS. The machine keeps running
 * in the second case, and a desktop that comes late still replaces the
 * diagnostic: the graphics driver's ownership transfer ends the watch.
 */
#define DIAG_SILENT_SECONDS 60U
#define DIAG_TOTAL_SECONDS 240U
enum { DIAG_WATCHING, DIAG_SHOWN, DIAG_MOVING, DIAG_OFF };
static uint32_t diag_state;

/*
 * Lines the kernel and the drivers write at regular intervals say that the
 * machine runs, not that the boot goes on: they are no progress. Nor is what
 * the USB service writes when the other computer opens its ports.
 */
static uint32_t diag_progress;  /* lines that were progress */
/* Lines of a system update: it may take longer than a boot, so the time for
 * the desktop counts from the last of them. */
static uint32_t diag_update;
/* The desktop launcher gave up (ENQ in the log): it runs at EL0, so the next
 * timer interrupt draws the diagnostic. */
static uint32_t diag_failed;

static void diag_follow(int chr)
{
    static const char *const heartbeat[] = { "[KI] tick", "[KI] aic ", "[KI] spihid polls",
        "[KI] net ", "[KI] cpu ", "[NVME] io requests", "[UD] " };
    static char start[20];
    static uint32_t length;
    uint32_t index;

    if (chr != '\n' && chr != '\r') {
        if (length < sizeof(start))
            start[length++] = (char)chr;
        return;
    }
    if (length == 0)
        return;
    for (index = 0; index < sizeof(heartbeat) / sizeof(heartbeat[0]); ++index) {
        uint32_t at = 0;

        while (heartbeat[index][at] != 0 && at < length && heartbeat[index][at] == start[at])
            ++at;
        if (heartbeat[index][at] == 0)
            break;
    }
    if (length >= 8U && start[0] == '[' && start[1] == 'u' && start[2] == 'p' && start[3] == 'd' &&
            start[4] == 'a' && start[5] == 't' && start[6] == 'e' && start[7] == ']')
        __atomic_store_n(&diag_update, diag_update + 1U, __ATOMIC_RELAXED);
    length = 0;
    if (index == sizeof(heartbeat) / sizeof(heartbeat[0]))
        __atomic_store_n(&diag_progress, diag_progress + 1U, __ATOMIC_RELAXED);
}

/*
 * A key during a quiet boot (ACK in the log, from the keyboard's driver) asks
 * for the text: what the log holds so far, then every line that follows. It
 * takes the panel from the logo only; the desktop comes over the text as it
 * comes over the logo, and a boot that stops still shows its diagnostic.
 */
static void screen_open(void)
{
    static const char said[] = "\n[KI] boot log opened by a key\n";
    const struct AROSAppleKernelLog *log;
    uint64_t at, floor;
    uint32_t index, lines = 0;

    if (screen_state > 0 || !quiet_boot() ||
            __atomic_load_n(&diag_state, __ATOMIC_ACQUIRE) != DIAG_WATCHING)
        return;
    forced = 1;
    text_halted = 1;    /* the timer interrupt waits until the text is ready */
    screen_state = 0;
    if (!screen_start())
        return;
    stage_state = -1;
    log = (const struct AROSAppleKernelLog *)AROSAppleKernelLogRecord();
    at = __atomic_load_n(log->head, __ATOMIC_ACQUIRE);
    floor = at > 65536U ? at - 65536U : 0;
    while (at > floor && lines < rows)
        if (log->ring[--at % log->capacity] == '\n')
            ++lines;
    text_tail = at;
    text_follow(rows);
    text_paint();
    text_paced = 1;
    text_halted = 0;
    for (index = 0; index < sizeof(said) - 1U; ++index)
        AROSAppleKernelDebugPutDirect(said[index]);
}

/* One character of the evidence channel, mirrored onto the panel. */
void AROSAppleKernelScreenLogPut(int chr)
{
    /* The inherited framebuffer HIDD sends ETX before its first refresh.
     * Honour that ownership transfer even when IPrefs or the Initial CLI
     * opens a screen before the Wanderer launcher reaches its own stop. */
    if (chr == 0x03) {
        AROSAppleKernelScreenLogStop();
        return;
    }
    if (chr == 0x05) {
        __atomic_store_n(&diag_failed, 1U, __ATOMIC_RELEASE);
        return;
    }
    if (chr == 0x06) {
        screen_open();
        return;
    }
    stage_follow(chr);
    diag_follow(chr);
    if (screen_state < 0 || (screen_state == 0 && !screen_start()))
        return;
    if (text_paced)
        return;
    if (text_put(chr))
        text_paint();
}

/* The desktop is about to own the screen: stop drawing for good. */
void AROSAppleKernelScreenLogStop(void)
{
    screen_state = -1;
    __atomic_store_n(&diag_state, DIAG_OFF, __ATOMIC_RELAXED);
    stage_state = -1;
    AROSAppleKernelDebugDefer();
}

/*
 * A CPU is about to halt on an exception nothing recovers from: the log
 * takes the panel back from the desktop, cleared, so the report that
 * follows is what the screen shows instead of a frozen desktop. The
 * loader's framebuffer is still the one scanned out: the graphics driver
 * inherited it and draws into the same memory.
 */
void AROSAppleKernelScreenLogResume(void)
{
    forced = 1;
    if (screen_state < 0)
        screen_state = 0;
    else if (text_paced)
        text_follow(~0U);
    text_halted = 1;
    text_paced = 0;
    AROSAppleKernelDebugWriteThrough();
}

/* TRUE when a line of the log may be photographed and posted: the kernel's and
 * the storage driver's own lines, without the drive's serial number and
 * without anything about the network. */
static int diag_line_public(const char *line)
{
    static const char *const from[] = { "[KI] ", "[stage] ", "[NVME] ", "[PMGR] ", "[DART] ", "[curtain] " };
    static const char *const never[] = { "erial", "ERIAL", "net ", "ssid", "SSID", "192.", "wl0", "[KI] tick",
        "[KI] resident ", "[KI] aic ", "[KI] spihid polls", "[KI] cpu ", "[NVME] io requests",
        /* Of a crash: who, why and where, not the registers and the stack. */
        "crash x", "[KI] x", "crash sp", "crash esr", "crash frame1", "crash frame2", "crash frame3",
        "crash frame4", "crash frame5", "crash frame6", "crash frame7", "crash frame8", "crash frame9" };
    uint32_t index, at, length;
    int known = 0;

    for (index = 0; index < sizeof(from) / sizeof(from[0]); ++index) {
        for (length = 0; from[index][length] != 0 && line[length] == from[index][length]; ++length)
            ;
        known |= from[index][length] == 0;
    }
    if (!known)
        return 0;
    for (index = 0; index < sizeof(never) / sizeof(never[0]); ++index)
        for (at = 0; line[at] != 0; ++at) {
            for (length = 0; never[index][length] != 0 &&
                    line[at + length] == never[index][length]; ++length)
                ;
            if (never[index][length] == 0)
                return 0;
        }
    return 1;
}

/* The newest public lines of the log ring, oldest first. */
static void diag_collect(struct BootDiagReport *report)
{
    const struct AROSAppleKernelLog *log =
        (const struct AROSAppleKernelLog *)AROSAppleKernelLogRecord();
    uint64_t end = __atomic_load_n(log->head, __ATOMIC_ACQUIRE);
    uint64_t floor = end > 65536U ? end - 65536U : 0;
    uint32_t taken = 0, index, moved;

    while (end > floor && taken < BOOT_DIAG_LINES) {
        char *line = report->line[BOOT_DIAG_LINES - 1U - taken];
        uint64_t start = end;
        uint64_t at;
        uint32_t length = 0;

        while (start > floor && log->ring[(start - 1U) % log->capacity] != '\n')
            --start;
        for (at = start; at < end && length + 1U < BOOT_DIAG_LINE; ++at) {
            char chr = log->ring[at % log->capacity];

            if (chr != '\r')
                line[length++] = chr >= 0x20 && chr <= 0x7e ? chr : '?';
        }
        line[length] = 0;
        if (diag_line_public(line))
            ++taken;
        end = start > floor ? start - 1U : floor;
    }
    /* Close the gap in front when the log holds fewer lines. */
    moved = BOOT_DIAG_LINES - taken;
    if (moved != 0)
        for (index = 0; index < taken; ++index) {
            uint32_t at = 0;

            while ((report->line[index][at] = report->line[index + moved][at]) != 0)
                ++at;
        }
    report->lines = taken;
}

static struct BootDiagPanel diag_panel;
static uint64_t diag_shown_at;

static uint64_t diag_now(void)
{
    uint64_t now;

    __asm__ volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(now));
    return now;
}

/* Milliseconds since the screen went up; it saturates after some weeks. */
static uint32_t diag_elapsed(void)
{
    uint64_t frequency, ms;

    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    ms = (diag_now() - diag_shown_at) / (frequency / 1000U);
    return ms > UINT32_MAX ? UINT32_MAX : (uint32_t)ms;
}

/* Several CPUs take the timer interrupt: one of them draws. */
static void diag_animate(void)
{
    static uint32_t busy;

    if (__atomic_exchange_n(&busy, 1U, __ATOMIC_ACQUIRE) != 0)
        return;
    BootDiagStep(&diag_panel, diag_elapsed());
    __atomic_store_n(&busy, 0U, __ATOMIC_RELEASE);
}

/* One line in the log from interrupt context: the panel may be photographed by
 * nobody, the log says that the screen was there. */
static void diag_say(const char *text, uint64_t code)
{
    int shift;

    while (*text != 0)
        AROSAppleKernelDebugPutDirect(*text++);
    for (shift = 28; shift >= 0; shift -= 4)
        AROSAppleKernelDebugPutDirect("0123456789abcdef"[(code >> shift) & 0xfU]);
    AROSAppleKernelDebugPutDirect('\n');
}

static int diag_show(const char *stopped, uint64_t code)
{
    static struct BootDiagReport report;
    struct AROSAppleFramebufferInfo info;
    static struct AROSApplePayloadIdentity identity;
    uint32_t expected = DIAG_WATCHING;
    intptr_t model = 0;

    if (!quiet_boot() || !AROSAppleKernelRetainedFramebuffer(&info) ||
            info.physical_address == 0 || info.depth != 30U ||
            !__atomic_compare_exchange_n(&diag_state, &expected, DIAG_SHOWN, 0,
                __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
        return 0;
    stage_state = -1;
    screen_state = -1;
    diag_collect(&report);
    report.stopped = stopped;
    report.stage = stage_last;
    report.code = code;
    report.model = AROSAppleKernelIdentity(AROS_APPLE_KATTR_BOARD_MODEL, &model) ?
        (const char *)model : NULL;
    report.generation = 0;
    report.build = 0;
    if (AROSAppleKernelRetainedPayloadIdentity(&identity)) {
        report.generation = identity.generation_sequence;
        report.build = ((uint32_t)identity.sha256[0] << 24) |
            ((uint32_t)identity.sha256[1] << 16) | ((uint32_t)identity.sha256[2] << 8) |
            identity.sha256[3];
    }
    diag_panel.pixels = (volatile uint32_t *)(uintptr_t)info.physical_address;
    diag_panel.pitch = info.pitch;
    diag_panel.width = info.width;
    diag_panel.height = info.height;
    diag_panel.ten_bit = info.format == AROS_BOOTINFO_FB_X2R10G10B10;
    (void)BootDiagDraw(&diag_panel, &report);
    diag_shown_at = diag_now();
    diag_say("[KI] boot diagnostic shown, code 0x", code);
    /* Not when the desktop took the panel meanwhile. */
    expected = DIAG_SHOWN;
    return __atomic_compare_exchange_n(&diag_state, &expected, DIAG_MOVING, 0,
        __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}

/* A CPU halts before the desktop: called after its report is in the log. */
void AROSAppleKernelBootDiagHalt(uint64_t code)
{
    /* This CPU never comes back, and it may be the last one that draws. */
    if (diag_show("The system stopped on a fatal error.", code))
        while (diag_elapsed() < 1000U)
            diag_animate();
}

/* The timer interrupt: is this boot still going somewhere? */
void AROSAppleKernelBootDiagTick(void)
{
    static uint64_t started, moved;
    static uint32_t seen, seen_update;
    uint64_t now, frequency;
    uint32_t progress, update;

    if (screen_state > 0) {
        __asm__ volatile("mrs %0, cntvct_el0" : "=r"(now));
        __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
        text_tick(now, frequency);
    }
    progress = __atomic_load_n(&diag_state, __ATOMIC_ACQUIRE);
    if (progress == DIAG_MOVING)
        diag_animate();
    if (progress != DIAG_WATCHING)
        return;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(now));
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    progress = __atomic_load_n(&diag_progress, __ATOMIC_RELAXED);
    if (started == 0) {
        if (!quiet_boot()) {
            __atomic_store_n(&diag_state, DIAG_OFF, __ATOMIC_RELAXED);
            return;
        }
        started = moved = now;
        seen = progress;
        return;
    }
    if (progress != seen) {
        seen = progress;
        moved = now;
    }
    update = __atomic_load_n(&diag_update, __ATOMIC_RELAXED);
    if (update != seen_update) {
        seen_update = update;
        started = now;
    }
    if (__atomic_load_n(&diag_failed, __ATOMIC_ACQUIRE))
        (void)diag_show("The desktop did not start.", UINT64_C(0xb0070004));
    else if (now - started > frequency * DIAG_TOTAL_SECONDS)
        (void)diag_show("The desktop did not appear within 4 minutes.", UINT64_C(0xb0070002));
    else if (now - moved > frequency * DIAG_SILENT_SECONDS)
        (void)diag_show("The boot made no progress for 60 seconds.", UINT64_C(0xb0070001));
}
