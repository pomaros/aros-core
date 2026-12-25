#ifndef EFIFBGFX_SUPPORT_H
#define EFIFBGFX_SUPPORT_H

#include <exec/types.h>
#include <oop/oop.h>

/*
 * The boot curtain. With the kernel argument "curtain" the driver leaves on
 * the display what the firmware put there (a logo) and draws into its
 * bitmaps only: the desktop is complete before it is seen. While the curtain
 * is closed the driver owns the public message port EFIFB_CURTAIN_PORT. Any
 * task opens the curtain by sending a plain struct Message there (found
 * with FindPort() under Forbid()) and waiting for the reply: the visible
 * bitmap is on the display when the reply arrives, the port is gone, and
 * the driver draws as usual from then on. A program that reveals the desktop
 * by its own means (a hardware layer sliding over the logo) covers the
 * display first and opens the curtain under its cover.
 */
#define EFIFB_CURTAIN_PORT "boot.curtain"

struct HWData
{
    /* Optional task-context presentation after copying into the surface. */
    void (*present)(APTR, ULONG, ULONG, ULONG, ULONG);
    APTR present_data;
    APTR	 framebuffer;
    ULONG	 fbsize;
    ULONG	 width;
    ULONG	 height;
    ULONG	 depth;
    ULONG	 bytesperpixel;
    ULONG	 bitsperpixel;
    ULONG	 redmask;
    ULONG	 greenmask;
    ULONG	 bluemask;
    ULONG	 redshift;
    ULONG	 greenshift;
    ULONG	 blueshift;
    ULONG	 bytesperline;
    UBYTE	 palettewidth;
    BOOL     owned;
    BOOL     curtain;    /* closed: the firmware's picture stays on the display */
    BOOL     keyed;      /* a plane below shows where the screen has keycolor */
    ULONG    keymask;    /* the bits with colour; the others are the alpha */
    ULONG    keycolor;
    UBYTE    *alpha;     /* or here, a byte per pixel, if not NULL */
    ULONG    alphapitch;
};

struct EFIFBGfx_staticdata;
struct EFIFBGfxBitMapData;

BOOL initEFIFBGfxHW(struct HWData *);
void DACLoad(struct EFIFBGfx_staticdata *, UBYTE *, unsigned char, int);
void ClearBuffer(struct HWData *data);
BOOL efifbBootArgument(const char *name);
void efifbDoRefreshArea(struct HWData *hwdata, struct EFIFBGfxBitMapData *data,
		      LONG x1, LONG y1, LONG x2, LONG y2);

#endif /* EFIFBGFX_SUPPORT_H */
