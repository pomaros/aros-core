#ifndef HIDD_FBPLANES_H
#define HIDD_FBPLANES_H

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Video planes for the firmware's framebuffer.

    efifbgfx.hidd knows a framebuffer, not the display hardware behind it. A
    module that does know that hardware publishes a struct FBPlanes with
    AddResource(), at any time, and the driver then offers its display's
    clients one overlay plane for video.

    The plane lies below the framebuffer, which is blended over it by an
    alpha the driver writes: opaque, except where the screen has the display's
    colour key. So the pointer, menus and other windows cover a video without
    anything to clip, whatever the hardware can do. The alpha is a plane of
    its own, fp_Alpha, or without one the bits of a pixel the framebuffer's
    colour masks leave free, all of them set where it is opaque.
*/

#include <exec/nodes.h>
#include <exec/types.h>
#include <graphics/gfx.h>

#define FBPLANES_NAME       "framebuffer.planes"
#define FBPLANES_VERSION    3

/* One video buffer in memory both the CPU and the plane reach */
struct FBPlaneBuffer
{
    ULONG   Width, Height;      /* in: pixels, even                          */
    ULONG   VideoFormat;        /* in: vHidd_VideoFmt_*                      */
    ULONG   Pitch;              /* out: bytes per row, of every plane        */
    ULONG   ChromaOffset;       /* out: from Pixels to the second plane      */
    UBYTE  *Pixels;             /* out                                       */
    IPTR    Handle;             /* out: 0 is none                            */
};

/* What the plane shows and how */
struct FBPlaneView
{
    IPTR                Handle;     /* of the buffer                         */
    struct Rectangle    Src;        /* part of the buffer, even              */
    struct Rectangle    Dest;       /* on the display, another size = scaled */
    ULONG               ColorSpace; /* vHidd_ColorSpace_*                    */
    ULONG               ColorRange; /* vHidd_ColorRange_*                    */
};

#define FBPLANES_OK         0
#define FBPLANES_BUSY       1       /* another client has the plane          */
#define FBPLANES_FAILED     2

/* fp_Show() flags */
#define FBPLANESF_TEST      (1 << 0)    /* would it be shown? Changes nothing    */
#define FBPLANESF_QUEUE     (1 << 1)    /* do not wait for the view before it:
                                         * this one follows it, in place of any
                                         * that waited there                     */

struct FBPlanes
{
    struct Node fp_Node;        /* ln_Name is FBPLANES_NAME                  */
    ULONG       fp_Version;
    ULONG       fp_VideoFmtMask;    /* bit per vHidd_VideoFmt_*              */
    ULONG       fp_MaxWidth, fp_MaxHeight;      /* of a buffer               */
    ULONG       fp_ScaleMin, fp_ScaleMax;       /* 16.16                     */
    APTR        fp_Data;            /* the module's own                      */
    /* Valid once fp_Ready() said TRUE: a byte per pixel of the framebuffer, 255
     * opaque and 0 transparent, taken over by the display as it is written. */
    UBYTE      *fp_Alpha;
    ULONG       fp_AlphaPitch;

    /* Is the plane there? May start the hardware. */
    BOOL      (*fp_Ready)(struct FBPlanes *fp);
    BOOL      (*fp_AllocBuffer)(struct FBPlanes *fp, struct FBPlaneBuffer *buffer);
    /* Returns once the display no longer reads it */
    void      (*fp_FreeBuffer)(struct FBPlanes *fp, IPTR handle);
    /* The view at the next frame, the framebuffer blended over it. NULL: the
     * framebuffer alone, opaque, on the display when the call returns. */
    ULONG     (*fp_Show)(struct FBPlanes *fp, const struct FBPlaneView *view, ULONG flags);
    /* Until the last view is on the display and the one before it is not */
    void      (*fp_Wait)(struct FBPlanes *fp);
    /* TRUE when the display does not read the buffer and will not: a view of it
     * that waits for its turn is taken back. FALSE while it is needed. */
    BOOL      (*fp_Release)(struct FBPlanes *fp, IPTR handle);
};

#endif /* HIDD_FBPLANES_H */
