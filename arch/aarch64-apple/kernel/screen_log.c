/*
 * Copyright (C) 2026 John KNIPPER <code@jkn.me>
 *
 * Licensed under the AROS Public License (APL) Version 1.1
 *
 * Desc: The boot log on the panel. Between the loader's last checkpoint
 *       and the desktop the kernel writes to the evidence channel only,
 *       and the screen stays black; this mirrors every character onto the
 *       framebuffer the loader retained, with its own 5x7 font, until the
 *       desktop is about to claim the screen. A ring of rows, no scrolling:
 *       the row below the cursor is cleared as the log wraps.
 */

#include <aros/apple/bootinfo.h>
#include <aros/apple/startup.h>
#include <stdint.h>

#include "kernel_intern.h"

#define GLYPH_W 5U
#define GLYPH_H 7U
#define SCALE 2U
#define ADVANCE_X ((GLYPH_W + 1U) * SCALE)
#define ADVANCE_Y ((GLYPH_H + 2U) * SCALE)
#define MARGIN 8U

/* Printable ASCII 0x20..0x7e, bit 4 the leftmost pixel of each row. */
static const uint8_t font[95][GLYPH_H] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* space */
    {0x04,0x04,0x04,0x04,0x00,0x00,0x04}, /* ! */
    {0x0a,0x0a,0x0a,0x00,0x00,0x00,0x00}, /* " */
    {0x0a,0x0a,0x1f,0x0a,0x1f,0x0a,0x0a}, /* # */
    {0x04,0x0f,0x14,0x0e,0x05,0x1e,0x04}, /* $ */
    {0x18,0x19,0x02,0x04,0x08,0x13,0x03}, /* % */
    {0x0c,0x12,0x14,0x08,0x15,0x12,0x0d}, /* & */
    {0x0c,0x04,0x08,0x00,0x00,0x00,0x00}, /* ' */
    {0x02,0x04,0x08,0x08,0x08,0x04,0x02}, /* ( */
    {0x08,0x04,0x02,0x02,0x02,0x04,0x08}, /* ) */
    {0x00,0x04,0x15,0x0e,0x15,0x04,0x00}, /* * */
    {0x00,0x04,0x04,0x1f,0x04,0x04,0x00}, /* + */
    {0x00,0x00,0x00,0x00,0x0c,0x04,0x08}, /* , */
    {0x00,0x00,0x00,0x1f,0x00,0x00,0x00}, /* - */
    {0x00,0x00,0x00,0x00,0x00,0x0c,0x0c}, /* . */
    {0x00,0x01,0x02,0x04,0x08,0x10,0x00}, /* / */
    {0x0e,0x11,0x13,0x15,0x19,0x11,0x0e}, /* 0 */
    {0x04,0x0c,0x04,0x04,0x04,0x04,0x0e}, /* 1 */
    {0x0e,0x11,0x01,0x02,0x04,0x08,0x1f}, /* 2 */
    {0x1f,0x02,0x04,0x02,0x01,0x11,0x0e}, /* 3 */
    {0x02,0x06,0x0a,0x12,0x1f,0x02,0x02}, /* 4 */
    {0x1f,0x10,0x1e,0x01,0x01,0x11,0x0e}, /* 5 */
    {0x06,0x08,0x10,0x1e,0x11,0x11,0x0e}, /* 6 */
    {0x1f,0x01,0x02,0x04,0x08,0x08,0x08}, /* 7 */
    {0x0e,0x11,0x11,0x0e,0x11,0x11,0x0e}, /* 8 */
    {0x0e,0x11,0x11,0x0f,0x01,0x02,0x0c}, /* 9 */
    {0x00,0x0c,0x0c,0x00,0x0c,0x0c,0x00}, /* : */
    {0x00,0x0c,0x0c,0x00,0x0c,0x04,0x08}, /* ; */
    {0x02,0x04,0x08,0x10,0x08,0x04,0x02}, /* < */
    {0x00,0x00,0x1f,0x00,0x1f,0x00,0x00}, /* = */
    {0x08,0x04,0x02,0x01,0x02,0x04,0x08}, /* > */
    {0x0e,0x11,0x01,0x02,0x04,0x00,0x04}, /* ? */
    {0x0e,0x11,0x01,0x0d,0x15,0x15,0x0e}, /* @ */
    {0x0e,0x11,0x11,0x1f,0x11,0x11,0x11}, /* A */
    {0x1e,0x11,0x11,0x1e,0x11,0x11,0x1e}, /* B */
    {0x0e,0x11,0x10,0x10,0x10,0x11,0x0e}, /* C */
    {0x1c,0x12,0x11,0x11,0x11,0x12,0x1c}, /* D */
    {0x1f,0x10,0x10,0x1e,0x10,0x10,0x1f}, /* E */
    {0x1f,0x10,0x10,0x1e,0x10,0x10,0x10}, /* F */
    {0x0e,0x11,0x10,0x17,0x11,0x11,0x0f}, /* G */
    {0x11,0x11,0x11,0x1f,0x11,0x11,0x11}, /* H */
    {0x0e,0x04,0x04,0x04,0x04,0x04,0x0e}, /* I */
    {0x07,0x02,0x02,0x02,0x02,0x12,0x0c}, /* J */
    {0x11,0x12,0x14,0x18,0x14,0x12,0x11}, /* K */
    {0x10,0x10,0x10,0x10,0x10,0x10,0x1f}, /* L */
    {0x11,0x1b,0x15,0x15,0x11,0x11,0x11}, /* M */
    {0x11,0x11,0x19,0x15,0x13,0x11,0x11}, /* N */
    {0x0e,0x11,0x11,0x11,0x11,0x11,0x0e}, /* O */
    {0x1e,0x11,0x11,0x1e,0x10,0x10,0x10}, /* P */
    {0x0e,0x11,0x11,0x11,0x15,0x12,0x0d}, /* Q */
    {0x1e,0x11,0x11,0x1e,0x14,0x12,0x11}, /* R */
    {0x0f,0x10,0x10,0x0e,0x01,0x01,0x1e}, /* S */
    {0x1f,0x04,0x04,0x04,0x04,0x04,0x04}, /* T */
    {0x11,0x11,0x11,0x11,0x11,0x11,0x0e}, /* U */
    {0x11,0x11,0x11,0x11,0x11,0x0a,0x04}, /* V */
    {0x11,0x11,0x11,0x15,0x15,0x15,0x0a}, /* W */
    {0x11,0x11,0x0a,0x04,0x0a,0x11,0x11}, /* X */
    {0x11,0x11,0x11,0x0a,0x04,0x04,0x04}, /* Y */
    {0x1f,0x01,0x02,0x04,0x08,0x10,0x1f}, /* Z */
    {0x0e,0x08,0x08,0x08,0x08,0x08,0x0e}, /* [ */
    {0x00,0x10,0x08,0x04,0x02,0x01,0x00}, /* \ */
    {0x0e,0x02,0x02,0x02,0x02,0x02,0x0e}, /* ] */
    {0x04,0x0a,0x11,0x00,0x00,0x00,0x00}, /* ^ */
    {0x00,0x00,0x00,0x00,0x00,0x00,0x1f}, /* _ */
    {0x08,0x04,0x02,0x00,0x00,0x00,0x00}, /* ` */
    {0x00,0x00,0x0e,0x01,0x0f,0x11,0x0f}, /* a */
    {0x10,0x10,0x16,0x19,0x11,0x11,0x1e}, /* b */
    {0x00,0x00,0x0e,0x10,0x10,0x11,0x0e}, /* c */
    {0x01,0x01,0x0d,0x13,0x11,0x11,0x0f}, /* d */
    {0x00,0x00,0x0e,0x11,0x1f,0x10,0x0e}, /* e */
    {0x06,0x09,0x08,0x1c,0x08,0x08,0x08}, /* f */
    {0x00,0x0f,0x11,0x11,0x0f,0x01,0x0e}, /* g */
    {0x10,0x10,0x16,0x19,0x11,0x11,0x11}, /* h */
    {0x04,0x00,0x0c,0x04,0x04,0x04,0x0e}, /* i */
    {0x02,0x00,0x06,0x02,0x02,0x12,0x0c}, /* j */
    {0x10,0x10,0x12,0x14,0x18,0x14,0x12}, /* k */
    {0x0c,0x04,0x04,0x04,0x04,0x04,0x0e}, /* l */
    {0x00,0x00,0x1a,0x15,0x15,0x11,0x11}, /* m */
    {0x00,0x00,0x16,0x19,0x11,0x11,0x11}, /* n */
    {0x00,0x00,0x0e,0x11,0x11,0x11,0x0e}, /* o */
    {0x00,0x00,0x1e,0x11,0x1e,0x10,0x10}, /* p */
    {0x00,0x00,0x0d,0x13,0x0f,0x01,0x01}, /* q */
    {0x00,0x00,0x16,0x19,0x10,0x10,0x10}, /* r */
    {0x00,0x00,0x0e,0x10,0x0e,0x01,0x1e}, /* s */
    {0x08,0x08,0x1c,0x08,0x08,0x09,0x06}, /* t */
    {0x00,0x00,0x11,0x11,0x11,0x13,0x0d}, /* u */
    {0x00,0x00,0x11,0x11,0x11,0x0a,0x04}, /* v */
    {0x00,0x00,0x11,0x11,0x15,0x15,0x0a}, /* w */
    {0x00,0x00,0x11,0x0a,0x04,0x0a,0x11}, /* x */
    {0x00,0x00,0x11,0x11,0x0f,0x01,0x0e}, /* y */
    {0x00,0x00,0x1f,0x02,0x04,0x08,0x1f}, /* z */
    {0x02,0x04,0x04,0x08,0x04,0x04,0x02}, /* { */
    {0x04,0x04,0x04,0x04,0x04,0x04,0x04}, /* | */
    {0x08,0x04,0x04,0x02,0x04,0x04,0x08}, /* } */
    {0x00,0x00,0x08,0x15,0x02,0x00,0x00}, /* ~ */
};

static struct AROSAppleFramebufferInfo screen;
static int screen_state; /* 0 unknown, 1 drawing, -1 off */
static uint32_t columns;
static uint32_t rows;
static uint32_t cursor_x;
static uint32_t cursor_y;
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
#define STAGE_CELLS 12U
#define STAGE_PIXEL 6U                  /* one sprite pixel on the panel */
#define STAGE_SIZE (8U * STAGE_PIXEL)
#define STAGE_GAP 24U
#define STAGE_BELOW_CENTRE 200U         /* under a 256-pixel logo */

static const uint8_t stage_first[STAGE_CELLS] = { 1, 2, 3, 4, 6, 12, 16, 22, 30, 40, 50, 60 };

static const uint8_t stage_sprite[STAGE_CELLS][8] = {
    { 0x5a, 0xff, 0x66, 0xe7, 0xe7, 0x66, 0xff, 0x5a }, /* chip: firmware */
    { 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x7e, 0x3c }, /* U: U-Boot */
    { 0x18, 0x18, 0x18, 0xdb, 0x7e, 0x3c, 0x18, 0xff }, /* arrow into a tray: loader */
    { 0x3c, 0x7e, 0xdb, 0xff, 0xff, 0xdb, 0x66, 0x3c }, /* face: the kernel is here */
    { 0xff, 0x81, 0xbd, 0x81, 0xbd, 0x81, 0xbd, 0xff }, /* memory map */
    { 0x18, 0x3c, 0x7e, 0xff, 0x18, 0x18, 0x18, 0x18 }, /* up arrow: Exec runs */
    { 0xf0, 0xf0, 0xf0, 0xff, 0x0f, 0x0f, 0x0f, 0x0f }, /* blocks handed over */
    { 0x77, 0x77, 0x77, 0x00, 0x77, 0x77, 0x77, 0x00 }, /* modules */
    { 0x0c, 0x18, 0x30, 0x7e, 0x0c, 0x18, 0x30, 0x60 }, /* lightning: devices */
    { 0xfe, 0x93, 0x93, 0x9f, 0x81, 0xbd, 0xbd, 0xff }, /* floppy: DOS */
    { 0x7e, 0x42, 0x5a, 0x42, 0x5a, 0x42, 0x4e, 0x7c }, /* script: Startup-Sequence */
    { 0xff, 0xff, 0x81, 0x81, 0x81, 0x81, 0x81, 0xff }, /* window: desktop */
};

static struct AROSAppleFramebufferInfo stage_screen;
static int stage_state;     /* 0 unknown, 1 drawing, -1 off */
static uint32_t stage_lit;  /* cells lit so far */

static void stage_cell(uint32_t cell, uint32_t value)
{
    uint32_t width = STAGE_CELLS * STAGE_SIZE + (STAGE_CELLS - 1U) * STAGE_GAP;
    uint32_t left = (stage_screen.width - width) / 2U + cell * (STAGE_SIZE + STAGE_GAP);
    uint32_t top = stage_screen.height / 2U + STAGE_BELOW_CENTRE;
    uint32_t sy, sx, py, px;

    for (sy = 0; sy < 8U; ++sy)
        for (sx = 0; sx < 8U; ++sx) {
            if (!((stage_sprite[cell][sy] >> (7U - sx)) & 1U))
                continue;
            for (py = 0; py < STAGE_PIXEL; ++py) {
                volatile uint32_t *line = (volatile uint32_t *)(uintptr_t)(
                    stage_screen.physical_address +
                    (uint64_t)(top + sy * STAGE_PIXEL + py) * stage_screen.pitch) +
                    left + sx * STAGE_PIXEL;

                for (px = 0; px < STAGE_PIXEL; ++px)
                    line[px] = value;
            }
        }
}

static void stage_reached(uint32_t number)
{
    uint32_t cell = 0;
    uint32_t index;

    /* The log has the panel (a verbose boot or a halt report): no pictures. */
    if (stage_state < 0 || screen_state > 0)
        return;
    if (stage_state == 0) {
        stage_state = -1;
        if (!AROSAppleKernelRetainedFramebuffer(&stage_screen) ||
                stage_screen.physical_address == 0 || stage_screen.depth != 30U ||
                stage_screen.pitch < stage_screen.width * 4U ||
                stage_screen.width < STAGE_CELLS * (STAGE_SIZE + STAGE_GAP) ||
                stage_screen.height / 2U < STAGE_BELOW_CENTRE + STAGE_SIZE + 8U)
            return;
        stage_state = 1;
    }
    while (cell + 1U < STAGE_CELLS && number >= stage_first[cell + 1U])
        ++cell;
    if (number < stage_first[0] || cell + 1U <= stage_lit)
        return;
    /* Every cell up to this one: the stages before the kernel never report here. */
    for (index = 0; index < cell; ++index)
        stage_cell(index, pixel_value(stage_screen.format, 0x7a, 0xa5, 0xff));
    stage_cell(cell, pixel_value(stage_screen.format, 0xff, 0xb5, 0x47));
    stage_lit = cell + 1U;
}

/* Follows the log one character at a time and finds "[stage] NN" lines. */
static void stage_follow(int chr)
{
    static const char mark[] = "[stage] ";
    enum { DIGITS = sizeof(mark) - 1U, COMPLETE = DIGITS + 2U, OTHER = ~0U };
    static uint32_t column;     /* characters of the line that matched so far */
    static uint32_t number;

    if (chr == '\n' || chr == '\r') {
        if (column == COMPLETE)
            stage_reached(number);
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
    if (columns < 16U || rows < 4U)
        return 0;
    pixel_on = pixel_value(screen.format, 220, 220, 220);
    pixel_off = pixel_value(screen.format, 0, 0, 0);
    cursor_x = 0;
    cursor_y = 0;
    fill(0, 0, screen.width, screen.height, pixel_off);
    screen_state = 1;
    return 1;
}

static void clear_row(uint32_t row)
{
    fill(0, MARGIN + row * ADVANCE_Y, screen.width, ADVANCE_Y, pixel_off);
}

static void draw_glyph(uint32_t column, uint32_t row, int chr)
{
    const uint8_t *bits = font[chr - 0x20];
    uint32_t x = MARGIN + column * ADVANCE_X;
    uint32_t y = MARGIN + row * ADVANCE_Y;
    uint32_t gy;
    uint32_t gx;

    for (gy = 0; gy < GLYPH_H; ++gy)
        for (gx = 0; gx < GLYPH_W; ++gx)
            if ((bits[gy] >> (GLYPH_W - 1U - gx)) & 1U)
                fill(x + gx * SCALE, y + gy * SCALE, SCALE, SCALE, pixel_on);
}

static void newline(void)
{
    cursor_x = 0;
    cursor_y = (cursor_y + 1U) % rows;
    clear_row(cursor_y);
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
    stage_follow(chr);
    if (screen_state < 0 || (screen_state == 0 && !screen_start()))
        return;
    if (chr == '\n') {
        newline();
        return;
    }
    if (chr == '\r')
        return;
    if (chr < 0x20 || chr > 0x7e)
        chr = '?';
    if (cursor_x >= columns)
        newline();
    draw_glyph(cursor_x++, cursor_y, chr);
}

/* The desktop is about to own the screen: stop drawing for good. */
void AROSAppleKernelScreenLogStop(void)
{
    screen_state = -1;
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
    AROSAppleKernelDebugWriteThrough();
}
