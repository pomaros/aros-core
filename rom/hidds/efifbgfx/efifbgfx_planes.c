/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: The video plane below the EFI framebuffer (hidd/fbplanes.h): the
          display's plane methods and the class of the bitmaps it shows.

    Lock order: the display's compositor, then framebufferlock, then what the
    module behind the planes takes.
*/

#include <proto/exec.h>
#include <proto/oop.h>
#include <proto/utility.h>
#include <exec/memory.h>
#include <hidd/gfx.h>
#include <hidd/fbplanes.h>
#include <oop/oop.h>
#include <aros/symbolsets.h>
#include <string.h>

#define DEBUG 0
#include <aros/debug.h>

#include "efifbgfx_hidd.h"

#include LC_LIBDEFS_FILE

#define MNAME_DISPLAY(x) EFIFBGfxDisplay__Hidd_Display__ ## x
#define MNAME_ROOT(x) EFIFBGfxScanBM__Root__ ## x
#define MNAME_BM(x) EFIFBGfxScanBM__Hidd_BitMap__ ## x

/* The smallest rectangle display hardware is asked for */
#define PLANE_MIN 32

/*
 * The module with the planes, NULL without one. It may come long after this
 * driver: looked for again until it is there.
 */
static struct FBPlanes *planes_get(struct EFIFBGfx_staticdata *xsd)
{
    struct HWData *hw = &xsd->data;
    struct FBPlanes *fp = xsd->planes;

    if (fp)
        return fp;
    if ((hw->bytesperpixel != 4) || hw->present)
        return NULL;
    fp = OpenResource(FBPLANES_NAME);
    if (!fp || (fp->fp_Version != FBPLANES_VERSION) || !fp->fp_Ready(fp))
        return NULL;
    /* Without an alpha plane the pixels need bits to spare for it */
    if (!fp->fp_Alpha && !~(hw->redmask | hw->greenmask | hw->bluemask))
        return NULL;
    xsd->planes = fp;
    return fp;
}

/* An 8 bit component in the framebuffer's bits for it */
static ULONG key_bits(ULONG value, ULONG mask)
{
    ULONG shift = 0;

    if (!mask)
        return 0;
    while (!((mask >> shift) & 1))
        shift++;
    return (ULONG)(((UQUAD)value * (mask >> shift) + 127) / 255) << shift;
}

/* What is on display, once more: from now on with alpha, or no longer */
static void planes_key(struct EFIFBGfx_staticdata *xsd, BOOL on)
{
    struct HWData *hw = &xsd->data;
    OOP_Object *visible;

    LOCK_FRAMEBUFFER(xsd);
    hw->keymask  = hw->redmask | hw->greenmask | hw->bluemask;
    hw->keycolor = key_bits((HIDD_DISPLAY_DEFAULT_COLORKEY >> 16) & 0xff, hw->redmask)
                 | key_bits((HIDD_DISPLAY_DEFAULT_COLORKEY >>  8) & 0xff, hw->greenmask)
                 | key_bits( HIDD_DISPLAY_DEFAULT_COLORKEY        & 0xff, hw->bluemask);
    hw->alpha      = xsd->planes->fp_Alpha;
    hw->alphapitch = xsd->planes->fp_AlphaPitch;
    hw->keyed    = on;
    visible = xsd->visible;
    UNLOCK_FRAMEBUFFER(xsd);

    if (on && visible)
    {
        /* May be a private bitmap forwarding to ours, as for the curtain */
        struct pHidd_BitMap_UpdateRect update =
        {
            .mID    = OOP_GetMethodID(IID_Hidd_BitMap, moHidd_BitMap_UpdateRect),
            .x      = 0,
            .y      = 0,
            .width  = hw->width,
            .height = hw->height
        };

        OOP_DoMethod(visible, (OOP_Msg)&update);
    }
}

/* Take the plane down. planelock held. */
static void planes_hide(struct EFIFBGfx_staticdata *xsd)
{
    if (!xsd->planebm)
        return;
    xsd->planebm = NULL;
    /* The framebuffer opaque first: its alpha means nothing after that */
    xsd->planes->fp_Show(xsd->planes, NULL, 0);
    planes_key(xsd, FALSE);
}

/* The view of 'st' on bitmap 'data'; FALSE when the plane cannot show it */
static BOOL planes_view(struct EFIFBGfx_staticdata *xsd, const struct EFIFBGfxScanBMData *data,
                        const struct HIDD_PlaneState *st, struct FBPlaneView *view)
{
    struct FBPlanes *fp = xsd->planes;
    LONG sw, sh, dw, dh;
    UQUAD sx, sy;

    if ((st->AlphaMode != vHidd_CompAlpha_None)
        || (st->Dest.MinX < 0) || (st->Dest.MinY < 0)
        || (st->Dest.MaxX >= (LONG)xsd->data.width) || (st->Dest.MaxY >= (LONG)xsd->data.height)
        || (st->Src.MinX < 0) || (st->Src.MinY < 0)
        || (st->Src.MaxX >= (LONG)data->width) || (st->Src.MaxY >= (LONG)data->height))
        return FALSE;

    view->Dest = st->Dest;
    /* 4:2:0: whole colour samples */
    view->Src.MinX = st->Src.MinX & ~1;
    view->Src.MinY = st->Src.MinY & ~1;
    view->Src.MaxX = st->Src.MaxX | 1;
    view->Src.MaxY = st->Src.MaxY | 1;
    view->ColorSpace = data->colorspace;
    view->ColorRange = data->colorrange;
    view->Handle     = data->buffer[data->front].Handle;

    sw = view->Src.MaxX - view->Src.MinX + 1;
    sh = view->Src.MaxY - view->Src.MinY + 1;
    dw = view->Dest.MaxX - view->Dest.MinX + 1;
    dh = view->Dest.MaxY - view->Dest.MinY + 1;
    if ((sw < 2) || (sh < 2) || (dw < PLANE_MIN) || (dh < PLANE_MIN))
        return FALSE;
    sx = ((UQUAD)dw << 16) / sw;
    sy = ((UQUAD)dh << 16) / sh;
    return (sx >= fp->fp_ScaleMin) && (sx <= fp->fp_ScaleMax)
        && (sy >= fp->fp_ScaleMin) && (sy <= fp->fp_ScaleMax);
}

/*********  Display  ******************************************/

ULONG MNAME_DISPLAY(GetPlaneInfo)(OOP_Class *cl, OOP_Object *o, struct pHidd_Display_GetPlaneInfo *msg)
{
    struct FBPlanes *fp;
    struct HIDD_PlaneInfo info;
    ULONG len = msg->infoLen;

    if ((msg->index != 1) || !(fp = planes_get(XSD(cl))))
        return (ULONG)OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);

    memset(&info, 0, sizeof(info));
    info.Type         = vHidd_Plane_Overlay;
    info.ZMin         = 1;      /* above the primary's 0, as the key makes it look */
    info.ZMax         = 1;
    info.VideoFmtMask = fp->fp_VideoFmtMask;
    info.ScaleMin     = fp->fp_ScaleMin;
    info.ScaleMax     = fp->fp_ScaleMax;
    info.AlphaModes   = 1 << vHidd_CompAlpha_None;
    info.PosAlignX    = 1;
    info.PosAlignY    = 1;
    info.MaxWidth     = fp->fp_MaxWidth;
    info.MaxHeight    = fp->fp_MaxHeight;
    info.Flags        = PIF_NEEDS_DISPLAYMEM | PIF_COLORKEY;

    if (len > sizeof(info))
        len = sizeof(info);
    CopyMem(&info, msg->info, len);
    return len;
}

ULONG MNAME_DISPLAY(QueryScanout)(OOP_Class *cl, OOP_Object *o, struct pHidd_Display_QueryScanout *msg)
{
    struct FBPlanes *fp;
    ULONG flags = SCF_PLANE | SCF_COLORKEY | SCF_NEEDS_KEY;

    if (msg->caps)
        memset(msg->caps, 0, sizeof(*msg->caps));
    if (!msg->videoFmt || (msg->videoFmt >= 32) || !(fp = planes_get(XSD(cl)))
        || !(fp->fp_VideoFmtMask & (1UL << msg->videoFmt))
        || (msg->width < PLANE_MIN) || (msg->height < PLANE_MIN)
        || (msg->width > fp->fp_MaxWidth) || (msg->height > fp->fp_MaxHeight))
        return 0;

    if (fp->fp_ScaleMax != fp->fp_ScaleMin)
        flags |= SCF_SCALE;
    if (msg->caps)
    {
        msg->caps->Flags      = flags;
        msg->caps->MaxWidth   = fp->fp_MaxWidth;
        msg->caps->MaxHeight  = fp->fp_MaxHeight;
        msg->caps->MaxBuffers = EFIFB_SCAN_BUFFERS;
        msg->caps->ScaleMin   = fp->fp_ScaleMin;
        msg->caps->ScaleMax   = fp->fp_ScaleMax;
        msg->caps->ColorKey   = HIDD_DISPLAY_DEFAULT_COLORKEY;
    }
    return flags;
}

BOOL MNAME_DISPLAY(CommitPlanes)(OOP_Class *cl, OOP_Object *o, struct pHidd_Display_CommitPlanes *msg)
{
    struct EFIFBGfx_staticdata *xsd = XSD(cl);
    const struct HIDD_PlaneState *st = NULL;
    struct EFIFBGfxScanBMData *data;
    struct FBPlaneView view;
    BOOL ok = TRUE;
    ULONG i;

    for (i = 0; i < msg->count; i++)
    {
        /* The overlay alone: the primary is Show()'s */
        if (msg->states[i].Plane != 1)
            return (BOOL)OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
        st = &msg->states[i];
    }
    if (!st)
        return TRUE;
    if (st->BitMap && ((OOP_OCLASS(st->BitMap) != xsd->scanbmclass) || !xsd->planes))
        return FALSE;

    ObtainSemaphore(&xsd->planelock);
    if (!st->BitMap)
    {
        if (!(msg->flags & fHidd_Commit_Test))
            planes_hide(xsd);
        ReleaseSemaphore(&xsd->planelock);
        return TRUE;
    }

    data = OOP_INST_DATA(xsd->scanbmclass, st->BitMap);
    if (!planes_view(xsd, data, st, &view))
        ok = FALSE;
    else if (msg->flags & fHidd_Commit_Test)
        ok = xsd->planes->fp_Show(xsd->planes, &view, FBPLANESF_TEST) == FBPLANES_OK;
    else if ((xsd->planebm != st->BitMap) || memcmp(&view, &xsd->planeview, sizeof(view)))
    {
        if (!xsd->planebm)
            planes_key(xsd, TRUE);
        if (xsd->planes->fp_Show(xsd->planes, &view, 0) == FBPLANES_OK)
        {
            xsd->planebm   = st->BitMap;
            xsd->planeview = view;
            if (!(msg->flags & fHidd_Commit_NoWait))
                xsd->planes->fp_Wait(xsd->planes);
        }
        else
        {
            if (!xsd->planebm)
                planes_key(xsd, FALSE);
            ok = FALSE;
        }
    }
    ReleaseSemaphore(&xsd->planelock);
    return ok;
}

VOID MNAME_DISPLAY(WaitLatch)(OOP_Class *cl, OOP_Object *o, struct pHidd_Display_WaitLatch *msg)
{
    struct EFIFBGfx_staticdata *xsd = XSD(cl);

    if (xsd->planes)
        xsd->planes->fp_Wait(xsd->planes);
}

/*********  The bitmaps  **************************************/

static void scan_free(struct FBPlanes *fp, struct FBPlaneBuffer *buffer)
{
    ULONG i;

    for (i = 0; i < EFIFB_SCAN_BUFFERS; i++)
        if (buffer[i].Handle)
            fp->fp_FreeBuffer(fp, buffer[i].Handle);
}

/* Video in memory the plane reads. The superclass refuses scan-out bitmaps,
 * so it is told this is none, and given the first buffer as its own. */
OOP_Object *MNAME_ROOT(New)(OOP_Class *cl, OOP_Object *o, struct pRoot_New *msg)
{
    struct EFIFBGfx_staticdata *xsd = XSD(cl);
    struct FBPlanes *fp = planes_get(xsd);
    struct FBPlaneBuffer buffer[EFIFB_SCAN_BUFFERS];
    struct TagItem *tags, *tag;
    OOP_Object *bm = NULL;
    ULONG format, width, height, count, i;

    format = GetTagData(aHidd_BitMap_VideoFormat, vHidd_VideoFmt_None, msg->attrList);
    width  = GetTagData(aHidd_BitMap_Width,  0, msg->attrList);
    height = GetTagData(aHidd_BitMap_Height, 0, msg->attrList);
    count  = GetTagData(aHidd_BitMap_Buffers, 1, msg->attrList);
    if (count < 1)
        count = 1;
    if (count > EFIFB_SCAN_BUFFERS)
        count = EFIFB_SCAN_BUFFERS;
    if (!fp || !format || (format >= 32) || !(fp->fp_VideoFmtMask & (1UL << format))
        || !width || !height || ((width | height) & 1))
        return NULL;

    memset(buffer, 0, sizeof(buffer));
    for (i = 0; i < count; i++)
    {
        buffer[i].Width       = width;
        buffer[i].Height      = height;
        buffer[i].VideoFormat = format;
        if (!fp->fp_AllocBuffer(fp, &buffer[i]))
        {
            scan_free(fp, buffer);
            return NULL;
        }
    }

    if ((tags = CloneTagItems(msg->attrList)))
    {
        struct TagItem extra[] =
        {
            { aHidd_ChunkyBM_Buffer,    (IPTR)buffer[0].Pixels },
            { aHidd_BitMap_BytesPerRow, buffer[0].Pitch        },
            { TAG_MORE,                 (IPTR)tags             }
        };
        struct pRoot_New supmsg = { msg->mID, extra };

        if ((tag = FindTagItem(aHidd_BitMap_Scanout, tags)))
            tag->ti_Tag = TAG_IGNORE;
        if ((tag = FindTagItem(aHidd_BitMap_Buffers, tags)))
            tag->ti_Tag = TAG_IGNORE;
        bm = (OOP_Object *)OOP_DoSuperMethod(cl, o, (OOP_Msg)&supmsg);
        FreeTagItems(tags);
    }
    if (bm)
    {
        struct EFIFBGfxScanBMData *data = OOP_INST_DATA(cl, bm);

        memset(data, 0, sizeof(*data));
        data->width      = width;
        data->height     = height;
        data->count      = count;
        data->back       = (count > 1) ? 1 : 0;
        data->colorspace = GetTagData(aHidd_BitMap_ColorSpace, vHidd_ColorSpace_BT601, msg->attrList);
        data->colorrange = GetTagData(aHidd_BitMap_ColorRange, vHidd_ColorRange_Limited, msg->attrList);
        CopyMem(buffer, data->buffer, sizeof(buffer));
    }
    else
        scan_free(fp, buffer);
    return bm;
}

VOID MNAME_ROOT(Dispose)(OOP_Class *cl, OOP_Object *o, OOP_Msg msg)
{
    struct EFIFBGfx_staticdata *xsd = XSD(cl);
    struct EFIFBGfxScanBMData *data = OOP_INST_DATA(cl, o);
    struct FBPlaneBuffer buffer[EFIFB_SCAN_BUFFERS];

    ObtainSemaphore(&xsd->planelock);
    if (xsd->planebm == o)
        planes_hide(xsd);
    ReleaseSemaphore(&xsd->planelock);

    CopyMem(data->buffer, buffer, sizeof(buffer));
    OOP_DoSuperMethod(cl, o, msg);
    scan_free(xsd->planes, buffer);
}

/*
 * The buffer to render next, chosen when it is asked for: one the display is
 * done with or, for a client faster than the display, the one that waits for
 * its turn, which is then not shown. It stays the same until the next swap.
 */
static ULONG scan_back(struct EFIFBGfx_staticdata *xsd, OOP_Object *o, struct EFIFBGfxScanBMData *data)
{
    ULONG i, back;

    if (data->count < 3)
        return data->back;
    ObtainSemaphore(&xsd->planelock);
    while (!data->backready)
    {
        for (i = 1; i <= data->count; i++)
        {
            /* The front buffer last */
            back = (data->front + i) % data->count;
            if ((xsd->planebm != o) ? (back != data->front)
                                    : xsd->planes->fp_Release(xsd->planes, data->buffer[back].Handle))
            {
                if (back == data->front)
                {
                    data->front = data->shown;
                    xsd->planeview.Handle = data->buffer[data->front].Handle;
                }
                data->back = back;
                data->backready = TRUE;
                break;
            }
        }
        if (!data->backready)
            xsd->planes->fp_Wait(xsd->planes);
    }
    back = data->back;
    ReleaseSemaphore(&xsd->planelock);
    return back;
}

VOID MNAME_ROOT(Get)(OOP_Class *cl, OOP_Object *o, struct pRoot_Get *msg)
{
    struct EFIFBGfxScanBMData *data = OOP_INST_DATA(cl, o);
    ULONG idx;

    if (IS_BM_ATTR(msg->attrID, idx))
    {
        switch (idx)
        {
        case aoHidd_BitMap_Scanout:
            /* FALSE while New() runs: ChunkyBM asks and makes no scan-out bitmap */
            *msg->storage = data->count != 0;
            return;
        case aoHidd_BitMap_Buffers:
            *msg->storage = data->count;
            return;
        case aoHidd_BitMap_FrontBuffer:
            *msg->storage = data->front;
            return;
        case aoHidd_BitMap_BackBuffer:
            *msg->storage = scan_back(XSD(cl), o, data);
            return;
        case aoHidd_BitMap_BufferHandle:
            *msg->storage = data->buffer[scan_back(XSD(cl), o, data)].Handle;
            return;
        }
    }
    OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
}

/* A stream may change its encoding: at once, for what is shown too */
VOID MNAME_ROOT(Set)(OOP_Class *cl, OOP_Object *o, struct pRoot_Set *msg)
{
    struct EFIFBGfx_staticdata *xsd = XSD(cl);
    struct EFIFBGfxScanBMData *data = OOP_INST_DATA(cl, o);
    struct TagItem *tag, *tstate = msg->attrList;
    ULONG idx;

    ObtainSemaphore(&xsd->planelock);
    while ((tag = NextTagItem(&tstate)))
    {
        if (!IS_BM_ATTR(tag->ti_Tag, idx))
            continue;
        if (idx == aoHidd_BitMap_ColorSpace)
            data->colorspace = tag->ti_Data;
        else if (idx == aoHidd_BitMap_ColorRange)
            data->colorrange = tag->ti_Data;
    }
    if ((xsd->planebm == o) && ((xsd->planeview.ColorSpace != data->colorspace)
                             || (xsd->planeview.ColorRange != data->colorrange)))
    {
        xsd->planeview.ColorSpace = data->colorspace;
        xsd->planeview.ColorRange = data->colorrange;
        xsd->planes->fp_Show(xsd->planes, &xsd->planeview, 0);
    }
    ReleaseSemaphore(&xsd->planelock);

    OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
}

BOOL MNAME_BM(LockBuffer)(OOP_Class *cl, OOP_Object *o, struct pHidd_BitMap_LockBuffer *msg)
{
    struct EFIFBGfxScanBMData *data = OOP_INST_DATA(cl, o);

    if ((msg->buffer >= data->count) || !msg->addressReturn || !msg->pitchReturn)
        return FALSE;
    *msg->addressReturn = data->buffer[msg->buffer].Pixels;
    *msg->pitchReturn   = data->buffer[msg->buffer].Pitch;
    if (msg->planeOffsets)
    {
        msg->planeOffsets[0] = data->buffer[msg->buffer].ChromaOffset;
        msg->planeOffsets[1] = 0;
    }
    return TRUE;
}

/* The CPU's writes reach the plane when the buffer is shown: a single
 * buffered bitmap has to be shown again for that. */
VOID MNAME_BM(UnlockBuffer)(OOP_Class *cl, OOP_Object *o, struct pHidd_BitMap_UnlockBuffer *msg)
{
    struct EFIFBGfx_staticdata *xsd = XSD(cl);
    struct EFIFBGfxScanBMData *data = OOP_INST_DATA(cl, o);

    if (msg->buffer != data->front)
        return;
    ObtainSemaphore(&xsd->planelock);
    if (xsd->planebm == o)
        xsd->planes->fp_Show(xsd->planes, &xsd->planeview, 0);
    ReleaseSemaphore(&xsd->planelock);
}

IPTR MNAME_BM(GetBufferHandle)(OOP_Class *cl, OOP_Object *o, struct pHidd_BitMap_GetBufferHandle *msg)
{
    struct EFIFBGfxScanBMData *data = OOP_INST_DATA(cl, o);

    return (msg->buffer < data->count) ? data->buffer[msg->buffer].Handle : 0;
}

/*
 * NoWait while the display has not taken the last buffer: this one waits and
 * goes up at the refresh after it. The buffer to render next is chosen when
 * the client asks for it, scan_back().
 */
BOOL MNAME_BM(SwapBuffers)(OOP_Class *cl, OOP_Object *o, struct pHidd_BitMap_SwapBuffers *msg)
{
    struct EFIFBGfx_staticdata *xsd = XSD(cl);
    struct EFIFBGfxScanBMData *data = OOP_INST_DATA(cl, o);
    BOOL nowait = (msg->flags & fHidd_Swap_NoWait) != 0;
    BOOL ok = TRUE;

    if (msg->newFront >= data->count)
        return FALSE;

    ObtainSemaphore(&xsd->planelock);
    if (xsd->planebm == o)
    {
        struct FBPlaneView view = xsd->planeview;

        view.Handle = data->buffer[msg->newFront].Handle;
        ok = xsd->planes->fp_Show(xsd->planes, &view, nowait ? FBPLANESF_QUEUE : 0) == FBPLANES_OK;
        if (ok)
            xsd->planeview = view;
        if (ok && !nowait)
            xsd->planes->fp_Wait(xsd->planes);
    }
    if (ok)
    {
        data->shown = data->front;
        data->front = msg->newFront;
        data->back  = (msg->newFront + 1) % data->count;
        data->backready = FALSE;
    }
    ReleaseSemaphore(&xsd->planelock);
    return ok;
}
