/*
    Copyright (C) 2026, John KNIPPER <code@jkn.me>.
    Copyright (C) 2016-2026, The AROS Development Team. All rights reserved.

    Desc: Private definitions for the graphics Display class.
*/

#ifndef GFX_DISPLAY_H
#define GFX_DISPLAY_H

#include <hidd/preparedcursor.h>

#define DISPLAY_COMPOSITORCURSOR

struct HIDDDisplayData
{
	OOP_Object  *gfxhidd;       /* The gfx driver object this display belongs to */
	OOP_Object  *dmenum;        /* The display mode enumerator object            */
	OOP_Object  *compositor;    /* The display's compositor object (if any)      */

	ULONG        connectortype; /* vHidd_ConnectorType_*, 0 = unknown            */
	ULONG        connectorid;   /* connector instance (per type), 0 = unknown    */

	/* Framebuffer control stuff */
	OOP_Object  *framebuffer;
	OOP_Object  *shownbm;
	BYTE         fbmode;        /* cached copy of the driver framebuffer type     */
	struct SignalSemaphore fbsem;

	/* gc used for stuff like rendering cursor */
	OOP_Object  *gc;

	/*
	 * Composition. The compositor is created by Display::New (from the
	 * driver's aHidd_Display_CompositorClass or the base class) and is the
	 * only thing that decides what the display scans out when the driver
	 * does not compose in hardware (ShowViewPorts not overridden).
	 */
	ULONG        displayid;         /* public display ID base, from graphics.library  */
	OOP_MethodFunc comp_RectChanged; /* cached compositor BitMapRectChanged (hot path) */
	OOP_Class   *comp_RectChanged_cl;

	/*
	 * Software cursor state.
	 *
	 * The base Display class renders the mouse pointer in software for drivers
	 * that have no hardware sprite. The cursor is alpha-composited onto the
	 * bitmap currently scanned out (cursor_bm), preserving the pixels beneath
	 * it in a save-under bitmap (cursor_backup) so they can be restored when the
	 * cursor moves or is hidden.
	 */
	struct HIDD_CursorState cursor;
	/* Where the pointer was lifted off and the display still shows it */
	LONG         liftX, liftY, liftW, liftH;

	/* Hardware decoding: the driver's vectors and the sessions handed out */
	struct HIDD_DecodeInterface *decodevectors;  /* aHidd_Display_DecodeVectors   */
	ULONG        decodedatasize;   /* aHidd_Display_DecodeDataSize               */
	struct MinList decodes;        /* struct DecodeInstance                      */
	struct SignalSemaphore decodesem;
};

/* This has to be a #define, otherwise the HIDD_Gfx_CopyBox()
 * macro won't expand the HiddGfxBase macro to the csd structure.
 */
#define Display__Hidd_Display__UpdateFB(cl, o, bm, srcX, srcY, destX, destY, xSize, ySize) \
do { \
    struct HIDDDisplayData *__data = OOP_INST_DATA(cl, o); \
    HIDD_Gfx_CopyBox(__data->gfxhidd, bm, srcX, srcY, \
                     __data->framebuffer, destX, destY, \
                     xSize, ySize, __data->gc); \
} while (0)

static inline BOOL Display__Hidd_Display__SetFBColors(OOP_Class *cl, OOP_Object *o, struct pHidd_BitMap_SetColors *msg)
{
    struct HIDDDisplayData *data = OOP_INST_DATA(cl, o);

    return OOP_DoMethod(data->framebuffer, &msg->mID);
}

static inline UBYTE Display__Hidd_Display__GetFBModeQuick(OOP_Class *cl, OOP_Object *o)
{
    struct HIDDDisplayData *data = OOP_INST_DATA(cl, o);

    return data->fbmode;
}

#endif /* GFX_DISPLAY_H */
