/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: EFI framebuffer Gfx hardware support. The firmware (GOP) set the
          mode and handed over a linear framebuffer; the boot code passed
          its description through the KRN_VBEModeInfo/KRN_FBAddr tags and
          bootloader.resource republishes it as BL_Video. There is no
          hardware to program - everything here is reading that record
          and copying pixels.
*/

#define DEBUG 0
#include <aros/debug.h>
#include <aros/bootloader.h>
#include <proto/bootloader.h>
#include <proto/exec.h>
#include <proto/utility.h>

#include <string.h>

#include "efifbgfx_intern.h"
#include "efifbgfx_hidd.h"

/* Transfer the inherited framebuffer from the kernel console before writing
 * pixels. This is the same RawPutChar ownership protocol used by vesagfx. */
static void OwnFramebuffer(struct HWData *data)
{
    if (!data->owned)
    {
        RawPutChar(0x03);
        data->owned = TRUE;
    }
}

/* TRUE when the kernel was started with this argument. */
BOOL efifbBootArgument(const char *name)
{
    struct BootLoaderBase *BootLoaderBase = OpenResource("bootloader.resource");
    struct List *args = BootLoaderBase ? (struct List *)GetBootInfo(BL_Args) : NULL;
    struct Node *node;

    /* Compared by hand: strcmp() would make this driver open stdc.library,
     * which is not there yet when the boot display driver starts. */
    if (args)
        ForeachNode(args, node)
        {
            const char *have = node->ln_Name, *want = name;

            if (!have)
                continue;
            while (*have && *have == *want)
                have++, want++;
            if (*have == *want)
                return TRUE;
        }
    return FALSE;
}

#ifndef EFIFBGFX_EXTERNAL_HW
BOOL initEFIFBGfxHW(struct HWData *data)
{
    struct BootLoaderBase *BootLoaderBase;
    struct VesaInfo *vi;

    if (!(BootLoaderBase = OpenResource("bootloader.resource")))
        return FALSE;

    if (!(vi = (struct VesaInfo *)GetBootInfo(BL_Video)))
    {
        D(bug("[EFIFBGfx] HwInit: no video information from the bootloader\n"));
        return FALSE;
    }

    if (!vi->FrameBuffer)
        return FALSE;

    data->width = vi->XSize;
    data->height = vi->YSize;
    data->bitsperpixel = data->depth = vi->BitsPerPixel;
    data->bytesperline = vi->BytesPerLine;
    if (data->depth > 8)
    {
        data->redmask = vi->Masks[VI_Red];
        data->greenmask = vi->Masks[VI_Green];
        data->bluemask = vi->Masks[VI_Blue];
        data->redshift = vi->Shifts[VI_Red];
        data->greenshift = vi->Shifts[VI_Green];
        data->blueshift = vi->Shifts[VI_Blue];
    }
    else
    {
        /* Fake masks to allow this mode to be displayed */
        data->redmask = 0xff0000;
        data->greenmask = 0xff00;
        data->bluemask = 0xff;
        data->redshift = 16;
        data->greenshift = 8;
        data->blueshift = 0;
    }
    data->framebuffer = vi->FrameBuffer;
    data->palettewidth = vi->PaletteWidth;
    if (data->palettewidth > 8)
        data->palettewidth = 8;

    if (data->depth > 24)
        data->bytesperpixel = 4;
    else if (data->depth > 16)
        data->bytesperpixel = 3;
    else if (data->depth > 8)
        data->bytesperpixel = 2;
    else
        data->bytesperpixel = 1;

    data->fbsize = data->height * data->bytesperline;

    D(bug("[EFIFBGfx] HwInit: %ux%ux%u linear FB @ 0x%p, pitch %u\n",
          data->width, data->height, data->depth,
          data->framebuffer, data->bytesperline));
    D(bug("[EFIFBGfx] HwInit: Masks R %08x<<%2d G %08x<<%2d B %08x<<%2d\n",
          data->redmask, data->redshift,
          data->greenmask, data->greenshift,
          data->bluemask, data->blueshift));

    /* Behind a closed curtain the display keeps what the firmware drew. */
    data->curtain = efifbBootArgument("curtain");
    ClearBuffer(data);
    return TRUE;
}

#endif

/* A row with its alpha: transparent where the colour is the key's. */
static void CopyKeyed(const struct HWData *hwdata, const ULONG *src, ULONG *dst, UBYTE *alpha, ULONG count)
{
    ULONG mask = hwdata->keymask, key = hwdata->keycolor;

    if (alpha)
    {
        while (count--)
        {
            ULONG pixel = *src++ & mask;

            *alpha++ = (pixel == key) ? 0 : 255;
            *dst++   = (pixel == key) ? 0 : pixel;
        }
        return;
    }
    while (count--)
    {
        ULONG pixel = *src++ & mask;

        *dst++ = (pixel == key) ? 0 : (pixel | ~mask);
    }
}

/* Copy the (possibly partial) bitmap buffer to the visible framebuffer. */
void efifbDoRefreshArea(struct HWData *hwdata, struct EFIFBGfxBitMapData *data,
                      LONG x1, LONG y1, LONG x2, LONG y2)
{
    UBYTE *src, *dst;
    ULONG srcmod, dstmod;
    LONG y, w, h, sx, sy;

    /* Hardware released to a native driver: nothing to copy to. Behind
     * the closed curtain the bitmap alone holds the picture. */
    if (!hwdata->framebuffer || hwdata->curtain)
        return;

    x1 += data->xoffset; y1 += data->yoffset;
    x2 += data->xoffset; y2 += data->yoffset;

    /* Clip the rectangle against physical display borders */
    if ((x1 >= data->disp_width) || (x2 < 1) ||
        (y1 >= data->disp_height) || (y2 < 1))
        return;
    if (x1 < 0) x1 = 0;
    if (y1 < 0) y1 = 0;
    if (x2 > data->disp_width)  x2 = data->disp_width;
    if (y2 > data->disp_height) y2 = data->disp_height;

    w = x2 - x1;
    h = y2 - y1;
    if (w <= 0 || h <= 0)
        return;
    sx = x1 - data->xoffset;
    sy = y1 - data->yoffset;
    w *= data->bytesperpix;

    srcmod = data->bytesperline;
    dstmod = hwdata->bytesperline;
    src = data->VideoData + sy * data->bytesperline + sx * data->bytesperpix;
    dst = (UBYTE *)hwdata->framebuffer + y1 * hwdata->bytesperline + x1 * hwdata->bytesperpixel;

    OwnFramebuffer(hwdata);

    if (hwdata->keyed)
    {
        UBYTE *alpha = hwdata->alpha;

        if (alpha)
            alpha += y1 * hwdata->alphapitch + x1;
        for (y = 0; y < h; y++)
        {
            CopyKeyed(hwdata, (const ULONG *)src, (ULONG *)dst, alpha, w / 4);
            src += srcmod;
            dst += dstmod;
            if (alpha)
                alpha += hwdata->alphapitch;
        }
    }
    else if ((srcmod != dstmod) || (srcmod != (ULONG)w))
    {
        for (y = 0; y < h; y++)
        {
            CopyMem(src, dst, w);
            src += srcmod;
            dst += dstmod;
        }
    }
    else
    {
        CopyMem(src, dst, w * h);
    }
    if (hwdata->present)
        hwdata->present(hwdata->present_data, x1, y1, x2-x1, y2-y1);
}

/* The GOP framebuffer is truecolor: no hardware palette to load. */
void DACLoad(struct EFIFBGfx_staticdata *xsd, UBYTE *DAC, unsigned char first, int num)
{
    (void)xsd; (void)DAC; (void)first; (void)num;
}

void ClearBuffer(struct HWData *data)
{
    if (data->framebuffer && !data->curtain)
    {
        OwnFramebuffer(data);
        SetMem(data->framebuffer, 0, data->height * data->bytesperline);
    }
}
