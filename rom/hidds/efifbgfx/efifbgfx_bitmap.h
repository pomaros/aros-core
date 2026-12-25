/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#ifndef EFIFBGFX_BITMAP_H
#define EFIFBGFX_BITMAP_H

#include <hidd/gfx.h>
#include <hidd/fbplanes.h>

#define CLID_Hidd_BitMap_EFIFB        "hidd.bitmap.efifb"
#define IID_Hidd_BitMap_EFIFB         "hidd.bitmap.efifb"

#define IS_BM_ATTR(attr, idx) ( ( (idx) = (attr) - HiddBitMapAttrBase) < num_Hidd_BitMap_Attrs)

/*
   This structure is used as instance data for the bitmap class.
*/
struct EFIFBGfxBitMapData
{
    UBYTE   	    	*VideoData;	/* Pointing to video data */
    LONG		width;		/* Bitmap size */
    LONG   	    	height;
    UBYTE   	    	bytesperpix;
    ULONG   	    	bytesperline;
    UBYTE *   	    	DAC;   		/* Hardware palette registers */
    BYTE    	    	bpp;         	/* Cached bits per pixel */
    BYTE    	    	disp;        	/* !=0 - displayable */
    OOP_Object	    	*pixfmtobj;	/* Cached pixelformat object */
    OOP_Object	    	*displayhidd;	/* display object */
    LONG		disp_width;	/* Display size */
    LONG		disp_height;
    LONG		xoffset;	/* Bitmap offset */
    LONG		yoffset;
};

/* A video bitmap for the plane below the framebuffer (efifbgfx_planes.c) */
#define EFIFB_SCAN_BUFFERS 4

struct EFIFBGfxScanBMData
{
    ULONG                   width;
    ULONG                   height;
    ULONG                   colorspace;     /* vHidd_ColorSpace_* */
    ULONG                   colorrange;     /* vHidd_ColorRange_* */
    ULONG                   count;          /* buffers */
    ULONG                   front;          /* the last one shown or queued */
    ULONG                   shown;          /* the one before it */
    ULONG                   back;           /* valid when backready */
    BOOL                    backready;
    struct FBPlaneBuffer    buffer[EFIFB_SCAN_BUFFERS];
};

#endif /* EFIFBGFX_BITMAP_H */
