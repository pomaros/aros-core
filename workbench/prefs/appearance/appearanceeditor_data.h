#ifndef APPEARANCEEDITOR_DATA_H
#define APPEARANCEEDITOR_DATA_H
/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>.
    Distributed under the AROS Public License, version 1.1.

    AppearanceEditor's instance data, shared by the program's class and AppearanceEditor.mcc.
*/
#ifndef APPEARANCEEDITOR_DATA_H_IN_SOURCE
/* The module dispatcher needs these; the class source has them. */
#include <aros/debug.h>
#include <zune/customclasses.h>
#include <zune/prefseditor.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/utility.h>
#include <proto/timer.h>
#include <proto/muimaster.h>
#include <proto/alib.h>
#include <libraries/mui.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "locale.h"
#include "appearanceeditor.h"
#include "themepreview.h"
#endif

#include <libraries/decortheme.h>

#ifndef THEMESIZES_MAX
/* most image sizes of a theme offered for selection */
#define THEMESIZES_MAX  DECORTHEME_MAXSIZES
#endif

struct AppearanceEditor_DATA
{
    APTR *ae_readBuff;

    Object *ae_ThemePreview;
    Object *ae_ThemeEnable;
    Object *ae_ThemeCycle;      /* the theme ... */
    Object *ae_StyleGrp;
    Object *ae_StyleCycle;      /* ... its style, for themes that have styles ... */
    Object *ae_SizeGrp;
    Object *ae_SizeCycle;       /* ... and the size of its images */
    Object *ae_ThemePalette;
    Object *ae_OptionPalette;
    Object *ae_ThemeFont;
    Object *ae_OptionFont;
    Object *ae_ThemePointer;
    Object *ae_OptionPointer;
    Object *ae_ThemeZune;
    Object *ae_OptionZune;
    Object *ae_ThemeWand;
    Object *ae_OptionWand;

    Object *ae_ThemeDescGrp;
    Object *ae_ThemeDescA;
    Object *ae_ThemeDescB;
    
    Object *ae_CompEnable;
    Object *ae_CompBelow;
    Object *ae_CompLeft;
    Object *ae_CompRight;
    Object *ae_CompAlpha;
    Object *ae_CompScale;
    Object *ae_CompNative;

    IPTR   *ae_ThemeArray;      /* every selectable theme, as its path in THEMES: */
    IPTR    ae_ThemeActive;     /* the one selected */
    STRPTR *ae_ThemeNames;      /* themes offered by the theme cycle */
    STRPTR *ae_StyleLabels;     /* styles of the selected theme */
    STRPTR  ae_SizeLabels[THEMESIZES_MAX + 1];
    TEXT    ae_SizeText[THEMESIZES_MAX][12];
    ULONG   ae_Sizes[THEMESIZES_MAX];
    ULONG   ae_SizeCount;
    struct Hook ae_PreviewHook;
    struct Hook ae_SelectHook;
};

#endif
