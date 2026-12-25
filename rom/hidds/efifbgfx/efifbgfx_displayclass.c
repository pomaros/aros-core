/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Display class for the EFI framebuffer.
*/

#include <aros/asmcall.h>
#include <proto/exec.h>
#include <proto/oop.h>
#include <proto/utility.h>
#include <aros/symbolsets.h>
#include <devices/inputevent.h>
#include <exec/alerts.h>
#include <exec/memory.h>
#include <hidd/hidd.h>
#include <hidd/gfx.h>
#include <hidd/compute.h>
#include <hidd/vulkan_hidd.h>
#include <oop/oop.h>
#include <utility/hooks.h>
#include <clib/alib_protos.h>
#include <string.h>

#define DEBUG 0
#include <aros/debug.h>

#ifndef __OOP_NOATTRBASES__
#define __OOP_NOATTRBASES__
#endif

#include "efifbgfx_hidd.h"
#include "efifbgfx_support.h"

#include LC_LIBDEFS_FILE

OOP_Object *EFIFBGfxDisplay__Root__New(OOP_Class *cl, OOP_Object *o, struct pRoot_New *msg)
{
    struct TagItem pftags[] =
    {
        {aHidd_PixFmt_RedShift,     0}, /*  0 */
        {aHidd_PixFmt_GreenShift,   0}, /*  1 */
        {aHidd_PixFmt_BlueShift,    0}, /*  2 */
        {aHidd_PixFmt_AlphaShift,   0}, /*  3 */
        {aHidd_PixFmt_RedMask,      0}, /*  4 */
        {aHidd_PixFmt_GreenMask,    0}, /*  5 */
        {aHidd_PixFmt_BlueMask,     0}, /*  6 */
        {aHidd_PixFmt_AlphaMask,    0}, /*  7 */
        {aHidd_PixFmt_ColorModel,   0}, /*  8 */
        {aHidd_PixFmt_Depth,        0}, /*  9 */
        {aHidd_PixFmt_BytesPerPixel,0}, /* 10 */
        {aHidd_PixFmt_BitsPerPixel, 0}, /* 11 */
        {aHidd_PixFmt_StdPixFmt,    vHidd_StdPixFmt_Native}, /* 12 */
        {aHidd_PixFmt_CLUTShift,    0}, /* 13 */
        {aHidd_PixFmt_CLUTMask,     0}, /* 14 */
        {aHidd_PixFmt_BitMapType,   vHidd_BitMapType_Chunky}, /* 15 */
        {TAG_DONE, 0UL }
    };
    struct TagItem sync_mode[] =
    {
        {aHidd_Sync_PixelClock,         0                       },
        {aHidd_Sync_HTotal,             0                       },
        {aHidd_Sync_HDisp,              0                       },
        {aHidd_Sync_VDisp,              0                       },
        {aHidd_Sync_HMax,               16384                   },
        {aHidd_Sync_VMax,               16384                   },
        {aHidd_Sync_Description,        (IPTR)"EFI:%hx%v"       },
        {TAG_DONE,                      0UL                     }
    };
    struct TagItem modetags[] =
    {
        {aHidd_DMEnum_PixFmtTags, (IPTR)pftags},
        {aHidd_DMEnum_SyncTags,   (IPTR)sync_mode},
        {TAG_DONE, 0UL}
    };
    struct TagItem dispTags[] =
    {
        {aHidd_Display_ModeTags, (IPTR)modetags},
        {TAG_MORE, 0UL}
    };
    struct pRoot_New newdispMsg;

    D(bug("[EFIFBGfx:Display] %s()\n", __func__));

    /* Do not allow more than one object instance to be created */
    if (XSD(cl)->efidisplay)
        return NULL;

    pftags[0].ti_Data = XSD(cl)->data.redshift;
    pftags[1].ti_Data = XSD(cl)->data.greenshift;
    pftags[2].ti_Data = XSD(cl)->data.blueshift;
    pftags[4].ti_Data = XSD(cl)->data.redmask;
    pftags[5].ti_Data = XSD(cl)->data.greenmask;
    pftags[6].ti_Data = XSD(cl)->data.bluemask;
    pftags[8].ti_Data = (XSD(cl)->data.depth > 8) ? vHidd_ColorModel_TrueColor : vHidd_ColorModel_Palette;
    pftags[9].ti_Data = (XSD(cl)->data.depth > 24) ? 24 : XSD(cl)->data.depth;
    pftags[10].ti_Data = XSD(cl)->data.bytesperpixel;
    pftags[11].ti_Data = (XSD(cl)->data.bitsperpixel > 24) ? 24 : XSD(cl)->data.bitsperpixel;
    pftags[14].ti_Data = (1 << XSD(cl)->data.depth) - 1;

    sync_mode[0].ti_Data = 60 * XSD(cl)->data.width * XSD(cl)->data.height;
    sync_mode[1].ti_Data = XSD(cl)->data.width;
    sync_mode[2].ti_Data = XSD(cl)->data.width;
    sync_mode[3].ti_Data = XSD(cl)->data.height;

    if ((dispTags[1].ti_Data = (IPTR)msg->attrList) == 0)
        dispTags[1].ti_Tag = TAG_DONE;

    newdispMsg.mID = msg->mID;
    newdispMsg.attrList = dispTags;

    o = (OOP_Object *)OOP_DoSuperMethod(cl, o, (OOP_Msg)&newdispMsg);

    D(bug("[EFIFBGfx:Display] %s: obj @ 0x%p\n", __func__, o));
    return o;
}

VOID EFIFBGfxDisplay__Root__Get(OOP_Class *cl, OOP_Object *o, struct pRoot_Get *msg)
{
    ULONG idx;

    Hidd_Switch (msg->attrID, idx)
    {
    case aoHidd_Name:
        *msg->storage = (IPTR)"EFI Display";
        return;
    }

    /* The plane is there once the module that drives it is */
    if (msg->attrID == aHidd_Display_PlaneCount)
    {
        struct HIDD_PlaneInfo info;

        *msg->storage = HIDD_Display_GetPlaneInfo(o, 1, &info, sizeof(info)) ? 2 : 1;
        return;
    }

    OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);
}

/*
 * Vulkan. A framebuffer the firmware left behind says nothing about the GPU
 * of the machine, and this driver has none to offer. When the GPU's driver
 * has registered a compute device, the driver object of that device draws
 * for the windows of this display too; it puts its pictures into them as any
 * program does. Without one the caller takes the software driver.
 */
AROS_UFH3S(BOOL, EFIFBGfx_VulkanDevice,
    AROS_UFHA(struct Hook *, hook, A0),
    AROS_UFHA(OOP_Object *, device, A2),
    AROS_UFHA(OOP_Object **, found, A1))
{
    AROS_USERFUNC_INIT

    static const char want[] = CLID_Hidd_Vulkan;
    CONST_STRPTR ids[16];
    struct pHidd_Compute_GetObjectClasses msg =
    {
        .mID      = OOP_GetMethodID(IID_Hidd_Compute, moHidd_Compute_GetObjectClasses),
        .classIDs = ids,
        .max      = 16
    };
    ULONG count = (ULONG)OOP_DoMethod(device, (OOP_Msg)&msg), i, c;

    for (i = 0; i < count && i < 16 && !*found; i++)
    {
        /* Not strcmp(): this driver starts before stdc.library */
        for (c = 0; ids[i][c] == want[c]; c++)
        {
            if (!want[c])
            {
                *found = device;
                break;
            }
        }
    }

    return FALSE;

    AROS_USERFUNC_EXIT
}

static OOP_Object *EFIFBGfx_CreateVulkanObject(struct pHidd_Display_CreateObject *msg)
{
    static struct Library *computebase;
    OOP_Object *root, *device = NULL;
    struct Hook hook = { .h_Entry = (HOOKFUNC)EFIFBGfx_VulkanDevice };
    struct pHidd_Compute_CreateObject create;

    /* It is never expunged; a second caller at the same time only opens it twice */
    if (!computebase)
        computebase = OpenLibrary("compute.hidd", 0);
    if (!computebase || !(root = OOP_NewObject(NULL, CLID_HW_Compute, NULL)))
        return NULL;

    HW_EnumDrivers(root, &hook, &device);
    if (!device)
        return NULL;

    /* Asked here and not in the hook: the GPU's driver is loaded for it */
    create.mID      = OOP_GetMethodID(IID_Hidd_Compute, moHidd_Compute_CreateObject);
    create.cl       = msg->cl;
    create.attrList = msg->attrList;
    return (OOP_Object *)OOP_DoMethod(device, (OOP_Msg)&create);
}

/*********  Display::CreateObject()  ***************************/

OOP_Object *EFIFBGfxDisplay__Hidd_Display__CreateObject(OOP_Class *cl, OOP_Object *o, struct pHidd_Display_CreateObject *msg)
{
    OOP_Object      *object = NULL;

    D(bug("[EFIFBGfx:Display] %s()\n", __func__));

    if (msg->cl == XSD(cl)->basebm)
    {
        BOOL displayable;
        struct TagItem tags[2] =
        {
            {TAG_IGNORE, 0                  },
            {TAG_MORE  , (IPTR)msg->attrList}
        };
        struct pHidd_Display_CreateObject p;

        displayable = GetTagData(aHidd_BitMap_Displayable, FALSE, msg->attrList);
        if (GetTagData(aHidd_BitMap_Scanout, FALSE, msg->attrList) && XSD(cl)->scanbmclass)
        {
            /* Video for the plane below the framebuffer */
            tags[0].ti_Tag  = aHidd_BitMap_ClassPtr;
            tags[0].ti_Data = (IPTR)XSD(cl)->scanbmclass;
        }
        else if (displayable)
        {
            /* Only displayable bitmaps are bitmaps of our class */
            tags[0].ti_Tag  = aHidd_BitMap_ClassPtr;
            tags[0].ti_Data = (IPTR)XSD(cl)->bmclass;
        }
        else
        {
            /* Non-displayable friends of our bitmaps are plain chunky bitmaps */
            OOP_Object *friend = (OOP_Object *)GetTagData(aHidd_BitMap_Friend, 0, msg->attrList);

            if (friend && (OOP_OCLASS(friend) == XSD(cl)->bmclass))
            {
                tags[0].ti_Tag  = aHidd_BitMap_ClassID;
                tags[0].ti_Data = (IPTR)CLID_Hidd_ChunkyBM;
            }
        }

        p.mID = msg->mID;
        p.cl = msg->cl;
        p.attrList = tags;

        object = (OOP_Object *)OOP_DoSuperMethod(cl, o, (OOP_Msg)&p);
    }
    else if (msg->cl && msg->cl == OOP_FindClass(CLID_Hidd_Vulkan))
        object = EFIFBGfx_CreateVulkanObject(msg);
    else
        object = (OOP_Object *)OOP_DoSuperMethod(cl, o, (OOP_Msg)msg);

    ReturnPtr("EFIFBGfx.Display::CreateObject", OOP_Object *, object);
}

/*********  Display::Show()  ***************************/

OOP_Object *EFIFBGfxDisplay__Hidd_Display__Show(OOP_Class *cl, OOP_Object *o, struct pHidd_Display_Show *msg)
{
    struct EFIFBGfx_staticdata *data = XSD(cl);
    struct TagItem tags[] = {
        {aHidd_BitMap_Visible, FALSE},
        {TAG_DONE            , 0    }
    };

    D(bug("[EFIFBGfx:Display] Show(0x%p), old visible 0x%p\n", msg->bitMap, data->visible));

    LOCK_FRAMEBUFFER(data);

    /* Remove old bitmap from the screen */
    if (data->visible)
    {
        OOP_SetAttrs(data->visible, tags);
    }

    if (msg->bitMap)
    {
        /* If we have a bitmap to show, set it as visible */
        tags[0].ti_Data = TRUE;
        OOP_SetAttrs(msg->bitMap, tags);
    }
    else
    {
        /* Otherwise simply clear the framebuffer */
        ClearBuffer(&data->data);
        if (data->data.present)
            data->data.present(data->data.present_data, 0, 0,
                               data->data.width, data->data.height);
    }

    data->visible = msg->bitMap;
    UNLOCK_FRAMEBUFFER(data);

    D(bug("[EFIFBGfx:Display] Show() done\n"));
    return msg->bitMap;
}

/* This driver keeps the generic Display software cursor: it overrides none of
 * the Display cursor methods (SetCursorShape/Pos/Visible), so the inherited
 * prepared-cursor contract (detached shape preparation, allocation-free state
 * swap, typed release) applies unchanged and is declared here. */
BOOL EFIFBGfxDisplay__Hidd_Display__SupportsPreparedCursor(OOP_Class *cl, OOP_Object *o,
    struct pHidd_Display_SupportsPreparedCursor *msg)
{
    (void)cl; (void)o; (void)msg;
    return TRUE;
}
