/*
 * Copyright (C) 2026 John KNIPPER <code@jkn.me>
 *
 * Licensed under the AROS Public License (APL) Version 1.1
 *
 * Desc: The row of boot stage pictures under the firmware's logo. One
 *       freestanding function, shared by everything that draws on the
 *       boot framebuffer before the desktop: the loader, stage two and the
 *       kernel's panel mirror (screen_log.c explains the stage numbers).
 */

#ifndef AROS_APPLE_BOOT_STAGE_ROW_H
#define AROS_APPLE_BOOT_STAGE_ROW_H

#include <stdint.h>

#define STAGE_CELLS 12U
#define STAGE_PIXEL 6U                  /* one sprite pixel on the panel */
#define STAGE_SIZE (8U * STAGE_PIXEL)
#define STAGE_GAP 24U
#define STAGE_BELOW_CENTRE 200U         /* under a 256-pixel logo */

static const uint8_t boot_stage_first[STAGE_CELLS] = { 1, 2, 3, 4, 6, 12, 16, 22, 30, 40, 50, 60 };

static const uint8_t boot_stage_sprite[STAGE_CELLS][8] = {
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

/* The cell a stage number lights, counted from 1; 0 for a number before the first stage. */
static inline uint32_t boot_stage_cell(uint32_t number)
{
    uint32_t cell = 0;

    if (number < boot_stage_first[0])
        return 0;
    while (cell + 1U < STAGE_CELLS && number >= boot_stage_first[cell + 1U])
        ++cell;
    return cell + 1U;
}

/*
 * Lights the row up to a stage: its own cell in amber, the ones before it in
 * blue. pixels is the framebuffer of 32-bit pixels, pitch its row length in
 * bytes; ten_bit says X2R10G10B10, anything else is drawn as 8 bits a channel
 * with red in the high byte. A panel too small for the row is left alone.
 * Returns the number of cells lit.
 */
static inline uint32_t boot_stage_row(volatile uint32_t *pixels, uint64_t pitch,
    uint32_t width, uint32_t height, int ten_bit, uint32_t number)
{
    uint32_t lit = boot_stage_cell(number);
    uint32_t row_width = STAGE_CELLS * STAGE_SIZE + (STAGE_CELLS - 1U) * STAGE_GAP;
    uint32_t top = height / 2U + STAGE_BELOW_CENTRE;
    uint32_t cell, sy, sx, py, px;

    if (pixels == 0 || lit == 0 || pitch < (uint64_t)width * 4U || width < row_width ||
            height / 2U < STAGE_BELOW_CENTRE + STAGE_SIZE + 8U)
        return 0;
    for (cell = 0; cell < lit; ++cell) {
        uint32_t left = (width - row_width) / 2U + cell * (STAGE_SIZE + STAGE_GAP);
        uint32_t r = cell + 1U == lit ? 0xffU : 0x7aU;
        uint32_t g = cell + 1U == lit ? 0xb5U : 0xa5U;
        uint32_t b = cell + 1U == lit ? 0x47U : 0xffU;
        uint32_t value = ten_bit ? (r << 22) | (g << 12) | (b << 2) : (r << 16) | (g << 8) | b;

        for (sy = 0; sy < 8U; ++sy)
            for (sx = 0; sx < 8U; ++sx) {
                if (!((boot_stage_sprite[cell][sy] >> (7U - sx)) & 1U))
                    continue;
                for (py = 0; py < STAGE_PIXEL; ++py) {
                    volatile uint32_t *line = (volatile uint32_t *)((uintptr_t)pixels +
                        (uint64_t)(top + sy * STAGE_PIXEL + py) * pitch) +
                        left + sx * STAGE_PIXEL;

                    for (px = 0; px < STAGE_PIXEL; ++px)
                        line[px] = value;
                }
            }
    }
    return lit;
}

#endif /* AROS_APPLE_BOOT_STAGE_ROW_H */
