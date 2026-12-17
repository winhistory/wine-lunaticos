/*
 * Win32 5.1 msstyles theme format
 *
 * Copyright (C) 2003 Kevin Koltzau
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#define COBJMACROS

#include <stdarg.h>
#include <stdlib.h>

#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winuser.h"
#include "winnls.h"
#include "vfwmsgs.h"
#include "uxtheme.h"
#include "vssym32.h"
#include "wincodec.h"

#include "msstyles.h"

#include "wine/exception.h"
#include "wine/debug.h"
#include "wine/win4wine.h"

WINE_DEFAULT_DEBUG_CHANNEL(uxtheme);

/***********************************************************************
 * Defines and global variables
 */

static BOOL MSSTYLES_GetNextInteger(LPCWSTR lpStringStart, LPCWSTR lpStringEnd, LPCWSTR *lpValEnd, int *value);
static BOOL MSSTYLES_GetNextLong(LPCWSTR lpStringStart, LPCWSTR lpStringEnd, LPCWSTR *lpValEnd, LONG *value);
static BOOL MSSTYLES_GetNextToken(LPCWSTR lpStringStart, LPCWSTR lpStringEnd, LPCWSTR *lpValEnd, LPWSTR lpBuff, DWORD buffSize);
static void MSSTYLES_ParseThemeIni(PTHEME_FILE tf, BOOL setMetrics);
static void MSSTYLES_ParseThemeV4(PTHEME_FILE tf, BOOL setMetrics);
static HRESULT open_theme_v4(HMODULE module, LPCWSTR file, LPCWSTR color, LPCWSTR size, PTHEME_FILE *tf);
static HBITMAP load_png_image(HMODULE module, LPCWSTR name);
static HRESULT MSSTYLES_GetFont (LPCWSTR lpStringStart, LPCWSTR lpStringEnd, LPCWSTR *lpValEnd, LOGFONTW* logfont);

#define MSSTYLES_VERSION 0x0003

#define THEME_CLASS_SIGNATURE 0x12bc6d83

static PTHEME_FILE tfActiveTheme;
static void free_localized_values(PTHEME_FILE tf);

/***********************************************************************/

/**********************************************************************
 *      MSSTYLES_OpenThemeFile
 *
 * Load and validate a theme
 *
 * PARAMS
 *     lpThemeFile         Path to theme file to load
 *     pszColorName        Color name wanted, can be NULL
 *     pszSizeName         Size name wanted, can be NULL
 *
 * NOTES
 * If pszColorName or pszSizeName are NULL, the default color/size will be used.
 * If one/both are provided, they are validated against valid color/sizes and if
 * a match is not found, the function fails.
 */
HRESULT MSSTYLES_OpenThemeFile(LPCWSTR lpThemeFile, LPCWSTR pszColorName, LPCWSTR pszSizeName, PTHEME_FILE *tf)
{
    HMODULE hTheme;
    HRSRC hrsc;
    HRESULT hr = S_OK;

    WORD version;
    DWORD versize;
    LPWSTR pszColors;
    LPWSTR pszSelectedColor = NULL;
    LPWSTR pszSizes;
    LPWSTR pszSelectedSize = NULL;
    LPWSTR tmp;

    TRACE("Opening %s\n", debugstr_w(lpThemeFile));

    hTheme = LoadLibraryExW(lpThemeFile, NULL, LOAD_LIBRARY_AS_DATAFILE);

    /* Validate that this is really a theme */
    if(!hTheme) {
        hr = HRESULT_FROM_WIN32(GetLastError());
        goto invalid_theme;
    }
    if(!(hrsc = FindResourceW(hTheme, MAKEINTRESOURCEW(1), L"PACKTHEM_VERSION"))) {
        TRACE("No version resource found\n");
        hr = HRESULT_FROM_WIN32(ERROR_BAD_FORMAT);
        goto invalid_theme;
    }
    if((versize = SizeofResource(hTheme, hrsc)) != 2)
    {
        TRACE("Version resource found, but wrong size: %ld\n", versize);
        hr = HRESULT_FROM_WIN32(ERROR_BAD_FORMAT);
        goto invalid_theme;
    }
    version = *(WORD*)LoadResource(hTheme, hrsc);
    if(version == MSSTYLES_VERSION_V4)
    {
        hr = open_theme_v4(hTheme, lpThemeFile, pszColorName, pszSizeName, tf);
        if (FAILED(hr)) goto invalid_theme;
        return hr;
    }
    if(version != MSSTYLES_VERSION)
    {
        TRACE("Version of theme file is unsupported: 0x%04x\n", version);
        hr = HRESULT_FROM_WIN32(ERROR_BAD_FORMAT);
        goto invalid_theme;
    }

    if(!(hrsc = FindResourceW(hTheme, MAKEINTRESOURCEW(1), L"COLORNAMES"))) {
        TRACE("Color names resource not found\n");
        hr = HRESULT_FROM_WIN32(ERROR_BAD_FORMAT);
        goto invalid_theme;
    }
    pszColors = LoadResource(hTheme, hrsc);

    if(!(hrsc = FindResourceW(hTheme, MAKEINTRESOURCEW(1), L"SIZENAMES"))) {
        TRACE("Size names resource not found\n");
        hr = HRESULT_FROM_WIN32(ERROR_BAD_FORMAT);
        goto invalid_theme;
    }
    pszSizes = LoadResource(hTheme, hrsc);

    /* Validate requested color against what's available from the theme */
    if(pszColorName) {
        tmp = pszColors;
        while(*tmp) {
            if(!lstrcmpiW(pszColorName, tmp)) {
                pszSelectedColor = tmp;
                break;
            }
            tmp += lstrlenW(tmp)+1;
        }
    }
    else
        pszSelectedColor = pszColors; /* Use the default color */

    /* Validate requested size against what's available from the theme */
    if(pszSizeName) {
        tmp = pszSizes;
        while(*tmp) {
            if(!lstrcmpiW(pszSizeName, tmp)) {
                pszSelectedSize = tmp;
                break;
            }
            tmp += lstrlenW(tmp)+1;
        }
    }
    else
        pszSelectedSize = pszSizes; /* Use the default size */

    if(!pszSelectedColor || !pszSelectedSize) {
        TRACE("Requested color/size (%s/%s) not found in theme\n",
              debugstr_w(pszColorName), debugstr_w(pszSizeName));
        hr = E_PROP_ID_UNSUPPORTED;
        goto invalid_theme;
    }

    *tf = calloc(1, sizeof(THEME_FILE));
    (*tf)->hTheme = hTheme;
    
    GetFullPathNameW(lpThemeFile, MAX_PATH, (*tf)->szThemeFile, NULL);
    
    (*tf)->pszAvailColors = pszColors;
    (*tf)->pszAvailSizes = pszSizes;
    (*tf)->pszSelectedColor = pszSelectedColor;
    (*tf)->pszSelectedSize = pszSelectedSize;
    (*tf)->refcount = 1;
    return S_OK;

invalid_theme:
    *tf = NULL;
    if(hTheme) FreeLibrary(hTheme);
    return hr;
}

/***********************************************************************
 *      MSSTYLES_CloseThemeFile
 *
 * Close theme file and free resources
 */
void MSSTYLES_CloseThemeFile(PTHEME_FILE tf)
{
    LONG refcount;

    if(tf) {
        refcount = InterlockedDecrement(&tf->refcount);
        if (!refcount)
        {
            if(tf->hTheme) FreeLibrary(tf->hTheme);
            if(tf->classes) {
                while(tf->classes) {
                    PTHEME_CLASS pcls = tf->classes;
                    tf->classes = pcls->next;
                    while(pcls->partstate) {
                        PTHEME_PARTSTATE ps = pcls->partstate;

                        while(ps->properties) {
                            PTHEME_PROPERTY prop = ps->properties;
                            ps->properties = prop->next;
                            free(prop);
                        }

                        pcls->partstate = ps->next;
                        free(ps);
                    }
                    pcls->signature = 0;
                    free(pcls);
                }
            }
            while (tf->images)
            {
                PTHEME_IMAGE img = tf->images;
                tf->images = img->next;
                DeleteObject (img->image);
                free(img);
            }
            free_localized_values(tf);
            while (tf->texts)
            {
                struct v4_text *text = tf->texts;
                tf->texts = text->next;
                free(text);
            }
            if (tf->version == MSSTYLES_VERSION_V4)
            {
                free(tf->pszAvailColors);
                free(tf->pszAvailSizes);
                if (tf->strings) FreeLibrary(tf->strings);
            }
            free(tf);
        }
    }
}

/* The padded border that the active visual style set, or -1 */
static int applied_padded_border = -1;

int MSSTYLES_AppliedPaddedBorder(void)
{
    return applied_padded_border;
}

/* Whether the active visual style is Vista's and Windows 7's (format 4) */
BOOL MSSTYLES_ActiveThemeFormat4(void)
{
    return tfActiveTheme && tfActiveTheme->version == MSSTYLES_VERSION_V4;
}

/***********************************************************************
 *      MSSTYLES_SetActiveTheme
 *
 * Set the current active theme
 */
HRESULT MSSTYLES_SetActiveTheme(PTHEME_FILE tf, BOOL setMetrics)
{
    if(tfActiveTheme)
        MSSTYLES_CloseThemeFile(tfActiveTheme);
    tfActiveTheme = tf;
    if (tfActiveTheme)
    {
        InterlockedIncrement(&tfActiveTheme->refcount);
	if(!tfActiveTheme->classes)
	{
	    if (tfActiveTheme->version == MSSTYLES_VERSION_V4)
	        MSSTYLES_ParseThemeV4(tfActiveTheme, setMetrics);
	    else
	        MSSTYLES_ParseThemeIni(tfActiveTheme, setMetrics);
	}
    }
    return S_OK;
}

/***********************************************************************
 *      MSSTYLES_GetThemeIni
 *
 * Retrieves themes.ini from a theme
 */
PUXINI_FILE MSSTYLES_GetThemeIni(PTHEME_FILE tf)
{
    if (tf->version == MSSTYLES_VERSION_V4) return NULL;
    return UXINI_LoadINI(tf->hTheme, L"themes_ini");
}

/***********************************************************************
 *      MSSTYLES_GetThemeDPI
 *
 * Retrieves the DPI from a theme handle when it was opened
 */
UINT MSSTYLES_GetThemeDPI(PTHEME_CLASS tc)
{
    return tc->dpi;
}

/* Compare identities before dereferencing a caller-supplied handle. Old theme
 * handles and already closed classes must not activate the external profile. */
PTHEME_CLASS MSSTYLES_GetActiveThemeClass(HTHEME theme)
{
    PTHEME_CLASS cls;
    if (!tfActiveTheme || !theme) return NULL;
    for (cls = tfActiveTheme->classes; cls; cls = cls->next)
        if (cls == theme && cls->refcount > 0) return cls;
    return NULL;
}

/***********************************************************************
 *      MSSTYLES_GetActiveThemeIni
 *
 * Retrieve the ini file for the selected color/style
 */
static PUXINI_FILE MSSTYLES_GetActiveThemeIni(PTHEME_FILE tf, LPCWSTR *name)
{
    DWORD dwColorCount = 0;
    DWORD dwSizeCount = 0;
    DWORD dwColorNum = 0;
    DWORD dwSizeNum = 0;
    DWORD i;
    DWORD dwResourceIndex;
    LPWSTR tmp;
    HRSRC hrsc;

    /* Count the number of available colors & styles, and determine the index number
       of the color/style we are interested in
    */
    tmp = tf->pszAvailColors;
    while(*tmp) {
        if(!lstrcmpiW(tf->pszSelectedColor, tmp))
            dwColorNum = dwColorCount;
        tmp += lstrlenW(tmp)+1;
        dwColorCount++;
    }
    tmp = tf->pszAvailSizes;
    while(*tmp) {
        if(!lstrcmpiW(tf->pszSelectedSize, tmp))
            dwSizeNum = dwSizeCount;
        tmp += lstrlenW(tmp)+1;
        dwSizeCount++;
    }

    if(!(hrsc = FindResourceW(tf->hTheme, MAKEINTRESOURCEW(1), L"FILERESNAMES"))) {
        TRACE("FILERESNAMES map not found\n");
        return NULL;
    }
    tmp = LoadResource(tf->hTheme, hrsc);
    dwResourceIndex = (dwSizeCount * dwColorNum) + dwSizeNum;
    for(i=0; i < dwResourceIndex; i++) {
        tmp += lstrlenW(tmp)+1;
    }
    if (name) *name = tmp;
    return UXINI_LoadINI(tf->hTheme, tmp);
}


/***********************************************************************
 *      MSSTYLES_ParseIniSectionName
 *
 * Parse an ini section name into its component parts
 * Valid formats are:
 * [classname]
 * [classname(state)]
 * [classname.part]
 * [classname.part(state)]
 * [application::classname]
 * [application::classname(state)]
 * [application::classname.part]
 * [application::classname.part(state)]
 *
 * PARAMS
 *     lpSection           Section name
 *     dwLen               Length of section name
 *     szAppName           Location to store application name
 *     szClassName         Location to store class name
 *     iPartId             Location to store part id
 *     iStateId            Location to store state id
 */
static BOOL MSSTYLES_ParseIniSectionName(LPCWSTR lpSection, DWORD dwLen, LPWSTR szAppName, LPWSTR szClassName, int *iPartId, int *iStateId)
{
    WCHAR sec[255];
    WCHAR part[60] = {'\0'};
    WCHAR state[60] = {'\0'};
    LPWSTR tmp;
    LPWSTR comp;
    lstrcpynW(sec, lpSection, min(dwLen+1, ARRAY_SIZE(sec)));

    *szAppName = 0;
    *szClassName = 0;
    *iPartId = 0;
    *iStateId = 0;
    comp = sec;
    /* Get the application name */
    tmp = wcschr(comp, ':');
    if(tmp) {
        *tmp++ = 0;
        tmp++;
        lstrcpynW(szAppName, comp, MAX_THEME_APP_NAME);
        comp = tmp;
    }

    tmp = wcschr(comp, '.');
    if(tmp) {
        *tmp++ = 0;
        lstrcpynW(szClassName, comp, MAX_THEME_CLASS_NAME);
        comp = tmp;
        /* now get the part & state */
        tmp = wcschr(comp, '(');
        if(tmp) {
            *tmp++ = 0;
            lstrcpynW(part, comp, ARRAY_SIZE(part));
            comp = tmp;
            /* now get the state */
            tmp = wcschr(comp, ')');
            if (!tmp)
                return FALSE;
            *tmp = 0;
            lstrcpynW(state, comp, ARRAY_SIZE(state));
        }
        else {
            lstrcpynW(part, comp, ARRAY_SIZE(part));
        }
    }
    else {
        tmp = wcschr(comp, '(');
        if(tmp) {
            *tmp++ = 0;
            lstrcpynW(szClassName, comp, MAX_THEME_CLASS_NAME);
            comp = tmp;
            /* now get the state */
            tmp = wcschr(comp, ')');
            if (!tmp)
                return FALSE;
            *tmp = 0;
            lstrcpynW(state, comp, ARRAY_SIZE(state));
        }
        else {
            lstrcpynW(szClassName, comp, MAX_THEME_CLASS_NAME);
        }
    }
    if(!*szClassName) return FALSE;
    return MSSTYLES_LookupPartState(szClassName, part[0]?part:NULL, state[0]?state:NULL, iPartId, iStateId);
}

/***********************************************************************
 *      MSSTYLES_FindClass
 *
 * Find a class
 *
 * PARAMS
 *     tf                  Theme file
 *     pszAppName          App name to find
 *     pszClassName        Class name to find
 *
 * RETURNS
 *  The class found, or NULL
 */
static PTHEME_CLASS MSSTYLES_FindClass(PTHEME_FILE tf, LPCWSTR pszAppName, LPCWSTR pszClassName)
{
    PTHEME_CLASS cur = tf->classes;
    while(cur) {
        if(!pszAppName) {
            if(!*cur->szAppName && !lstrcmpiW(pszClassName, cur->szClassName))
                return cur;
        }
        else {
            if(!lstrcmpiW(pszAppName, cur->szAppName) && !lstrcmpiW(pszClassName, cur->szClassName))
                return cur;
        }
        cur = cur->next;
    }
    return NULL;
}

/***********************************************************************
 *      MSSTYLES_AddClass
 *
 * Add a class to a theme file
 *
 * PARAMS
 *     tf                  Theme file
 *     pszAppName          App name to add
 *     pszClassName        Class name to add
 *
 * RETURNS
 *  The class added, or a class previously added with the same name
 */
static PTHEME_CLASS MSSTYLES_AddClass(PTHEME_FILE tf, LPCWSTR pszAppName, LPCWSTR pszClassName)
{
    PTHEME_CLASS cur = MSSTYLES_FindClass(tf, pszAppName, pszClassName);
    if(cur) return cur;

    cur = malloc(sizeof(*cur));
    cur->signature = THEME_CLASS_SIGNATURE;
    cur->refcount = 0;
    cur->hTheme = tf->hTheme;
    lstrcpyW(cur->szAppName, pszAppName);
    lstrcpyW(cur->szClassName, pszClassName);
    cur->next = tf->classes;
    cur->partstate = NULL;
    cur->overrides = NULL;
    tf->classes = cur;
    return cur;
}

/***********************************************************************
 *      MSSTYLES_FindPart
 *
 * Find a part
 *
 * PARAMS
 *     tc                  Class to search
 *     iPartId             Part ID to find
 *
 * RETURNS
 *  The part found, or NULL
 */
PTHEME_PARTSTATE MSSTYLES_FindPart(PTHEME_CLASS tc, int iPartId)
{
    PTHEME_PARTSTATE cur = tc->partstate;

    while (cur)
    {
        if (cur->iPartId == iPartId)
            return cur;

        cur = cur->next;
    }

    if (tc->overrides)
        return MSSTYLES_FindPart(tc->overrides, iPartId);

    return NULL;
}

/***********************************************************************
 *      MSSTYLES_FindPartState
 *
 * Find a part/state
 *
 * PARAMS
 *     tc                  Class to search
 *     iPartId             Part ID to find
 *     iStateId            State ID to find
 *     tcNext              Receives the next class in the override chain
 *
 * RETURNS
 *  The part/state found, or NULL
 */
PTHEME_PARTSTATE MSSTYLES_FindPartState(PTHEME_CLASS tc, int iPartId, int iStateId, PTHEME_CLASS *tcNext)
{
    PTHEME_PARTSTATE cur = tc->partstate;
    while(cur) {
        if(cur->iPartId == iPartId && cur->iStateId == iStateId) {
            if(tcNext) *tcNext = tc->overrides;
            return cur;
        }
        cur = cur->next;
    }
    if(tc->overrides) return MSSTYLES_FindPartState(tc->overrides, iPartId, iStateId, tcNext);
    return NULL;
}

/***********************************************************************
 *      MSSTYLES_AddPartState
 *
 * Add a part/state to a class
 *
 * PARAMS
 *     tc                  Theme class
 *     iPartId             Part ID to add
 *     iStateId            State ID to add
 *
 * RETURNS
 *  The part/state added, or a part/state previously added with the same IDs
 */
static PTHEME_PARTSTATE MSSTYLES_AddPartState(PTHEME_CLASS tc, int iPartId, int iStateId)
{
    PTHEME_PARTSTATE cur = MSSTYLES_FindPartState(tc, iPartId, iStateId, NULL);
    if(cur) return cur;

    cur = malloc(sizeof(*cur));
    cur->iPartId = iPartId;
    cur->iStateId = iStateId;
    cur->properties = NULL;
    cur->next = tc->partstate;
    tc->partstate = cur;
    return cur;
}

/***********************************************************************
 *      MSSTYLES_LFindProperty
 *
 * Find a property within a property list
 *
 * PARAMS
 *     tp                  property list to scan
 *     iPropertyPrimitive  Type of value expected
 *     iPropertyId         ID of the required value
 *
 * RETURNS
 *  The property found, or NULL
 */
static PTHEME_PROPERTY MSSTYLES_LFindProperty(PTHEME_PROPERTY tp, int iPropertyPrimitive, int iPropertyId)
{
    PTHEME_PROPERTY cur = tp;
    while(cur) {
        if(cur->iPropertyId == iPropertyId) {
            if(cur->iPrimitiveType == iPropertyPrimitive) {
                return cur;
            }
            else {
                if(!iPropertyPrimitive)
                    return cur;
                return NULL;
            }
        }
        cur = cur->next;
    }
    return NULL;
}

/***********************************************************************
 *      MSSTYLES_PSFindProperty
 *
 * Find a value within a part/state
 *
 * PARAMS
 *     ps                  Part/state to search
 *     iPropertyPrimitive  Type of value expected
 *     iPropertyId         ID of the required value
 *
 * RETURNS
 *  The property found, or NULL
 */
static inline PTHEME_PROPERTY MSSTYLES_PSFindProperty(PTHEME_PARTSTATE ps, int iPropertyPrimitive, int iPropertyId)
{
    return MSSTYLES_LFindProperty(ps->properties, iPropertyPrimitive, iPropertyId);
}

/***********************************************************************
 *      MSSTYLES_FFindMetric
 *
 * Find a metric property for a theme file
 *
 * PARAMS
 *     tf                  Theme file
 *     iPropertyPrimitive  Type of value expected
 *     iPropertyId         ID of the required value
 *
 * RETURNS
 *  The property found, or NULL
 */
static inline PTHEME_PROPERTY MSSTYLES_FFindMetric(PTHEME_FILE tf, int iPropertyPrimitive, int iPropertyId)
{
    return MSSTYLES_LFindProperty(tf->metrics, iPropertyPrimitive, iPropertyId);
}

/***********************************************************************
 *      MSSTYLES_FindMetric
 *
 * Find a metric property for the current installed theme
 *
 * PARAMS
 *     tf                  Theme file
 *     iPropertyPrimitive  Type of value expected
 *     iPropertyId         ID of the required value
 *
 * RETURNS
 *  The property found, or NULL
 */
PTHEME_PROPERTY MSSTYLES_FindMetric(int iPropertyPrimitive, int iPropertyId)
{
    if(!tfActiveTheme) return NULL;
    return MSSTYLES_FFindMetric(tfActiveTheme, iPropertyPrimitive, iPropertyId);
}

/***********************************************************************
 *      MSSTYLES_FindThemeMetric
 *
 * Find a metric property of the theme file a theme handle belongs to. On
 * Windows the GetThemeSys* functions read the metrics of the handle's theme:
 * XP's Display Properties opens a visual style that is not applied yet
 * (OpenThemeDataFromFile) and reads its colours from it to apply them.
 * Handles of the active theme read the active theme's metrics, as before.
 */
PTHEME_PROPERTY MSSTYLES_FindThemeMetric(HTHEME theme, int iPropertyPrimitive, int iPropertyId)
{
    PTHEME_CLASS tc = theme;
    PTHEME_FILE tf = NULL;

    __TRY
    {
        if (tc->signature == THEME_CLASS_SIGNATURE && tc->refcount > 0)
            tf = tc->tf;
    }
    __EXCEPT_PAGE_FAULT
    {
        tf = NULL;
    }
    __ENDTRY

    if (!tf || tf == tfActiveTheme)
        return MSSTYLES_FindMetric(iPropertyPrimitive, iPropertyId);
    return MSSTYLES_FFindMetric(tf, iPropertyPrimitive, iPropertyId);
}

/***********************************************************************
 *      MSSTYLES_AddProperty
 *
 * Add a property to a part/state
 *
 * PARAMS
 *     ps                  Part/state
 *     iPropertyPrimitive  Primitive type of the property
 *     iPropertyId         ID of the property
 *     lpValue             Raw value (non-NULL terminated)
 *     dwValueLen          Length of the value
 *
 * RETURNS
 *  The property added, or a property previously added with the same IDs
 */
static PTHEME_PROPERTY MSSTYLES_AddProperty(PTHEME_PARTSTATE ps, int iPropertyPrimitive, int iPropertyId, LPCWSTR lpValue, DWORD dwValueLen, BOOL isGlobal)
{
    PTHEME_PROPERTY cur = MSSTYLES_PSFindProperty(ps, iPropertyPrimitive, iPropertyId);
    /* Should duplicate properties overwrite the original, or be ignored? */
    if(cur) return cur;

    cur = malloc(sizeof(*cur));
    cur->iPrimitiveType = iPropertyPrimitive;
    cur->iPropertyId = iPropertyId;
    cur->lpValue = lpValue;
    cur->dwValueLen = dwValueLen;

    if(ps->iStateId)
        cur->origin = PO_STATE;
    else if(ps->iPartId)
        cur->origin = PO_PART;
    else if(isGlobal)
        cur->origin = PO_GLOBAL;
    else
        cur->origin = PO_CLASS;

    cur->next = ps->properties;
    ps->properties = cur;
    return cur;
}

/***********************************************************************
 *      MSSTYLES_AddMetric
 *
 * Add a property to a part/state
 *
 * PARAMS
 *     tf                  Theme file
 *     iPropertyPrimitive  Primitive type of the property
 *     iPropertyId         ID of the property
 *     lpValue             Raw value (non-NULL terminated)
 *     dwValueLen          Length of the value
 *
 * RETURNS
 *  The property added, or a property previously added with the same IDs
 */
static PTHEME_PROPERTY MSSTYLES_AddMetric(PTHEME_FILE tf, int iPropertyPrimitive, int iPropertyId, LPCWSTR lpValue, DWORD dwValueLen)
{
    PTHEME_PROPERTY cur = MSSTYLES_FFindMetric(tf, iPropertyPrimitive, iPropertyId);
    /* Should duplicate properties overwrite the original, or be ignored? */
    if(cur) return cur;

    cur = malloc(sizeof(*cur));
    cur->iPrimitiveType = iPropertyPrimitive;
    cur->iPropertyId = iPropertyId;
    cur->lpValue = lpValue;
    cur->dwValueLen = dwValueLen;

    cur->origin = PO_GLOBAL;

    cur->next = tf->metrics;
    tf->metrics = cur;
    return cur;
}

/* XP's sizes for a style's [SysMetrics] that do not give them, whatever the
 * system's are: Luna's sizing border, caption button width and menu bar
 * buttons are 1, 18, 18 and 19 at 96 DPI (GetThemeSysSize96 on the reference
 * XP machine, also with other NONCLIENTMETRICS set). Its Display Properties
 * apply these; without them the menu bars lost a row. */
static void add_xp_default_sizes(PTHEME_FILE tf)
{
    static const struct { int id; const WCHAR *value; } sizes[] =
    {
        {TMT_SIZINGBORDERWIDTH, L"1"}, {TMT_CAPTIONBARWIDTH, L"18"},
        {TMT_MENUBARWIDTH, L"18"}, {TMT_MENUBARHEIGHT, L"19"},
    };
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(sizes); i++)
        MSSTYLES_AddMetric(tf, TMT_SIZE, sizes[i].id, sizes[i].value, lstrlenW(sizes[i].value));
}

/* Color-related state for theme ini parsing */
struct PARSECOLORSTATE
{
    int colorCount;
    int colorElements[TMT_LASTCOLOR-TMT_FIRSTCOLOR+1];
    COLORREF colorRgb[TMT_LASTCOLOR-TMT_FIRSTCOLOR+1];
    int captionColors;
};

static inline void parse_init_color (struct PARSECOLORSTATE* state)
{
    memset (state, 0, sizeof (*state));
}

static BOOL parse_handle_color_property (struct PARSECOLORSTATE* state, 
                                         int iPropertyId, LPCWSTR lpValue,
                                         DWORD dwValueLen)
{
    int r,g,b;
    LPCWSTR lpValueEnd = lpValue + dwValueLen;
    if(MSSTYLES_GetNextInteger(lpValue, lpValueEnd, &lpValue, &r) &&
    MSSTYLES_GetNextInteger(lpValue, lpValueEnd, &lpValue, &g) &&
    MSSTYLES_GetNextInteger(lpValue, lpValueEnd, &lpValue, &b)) {
	state->colorElements[state->colorCount] = iPropertyId - TMT_FIRSTCOLOR;
	state->colorRgb[state->colorCount++] = RGB(r,g,b);
	switch (iPropertyId)
	{
	  case TMT_ACTIVECAPTION: 
	    state->captionColors |= 0x1; 
	    break;
	  case TMT_INACTIVECAPTION: 
	    state->captionColors |= 0x2; 
	    break;
	  case TMT_GRADIENTACTIVECAPTION: 
	    state->captionColors |= 0x4; 
	    break;
	  case TMT_GRADIENTINACTIVECAPTION: 
	    state->captionColors |= 0x8; 
	    break;
	}
	return TRUE;
    }
    else {
	return FALSE;
    }
}

static void parse_apply_color (struct PARSECOLORSTATE* state)
{
    if (state->colorCount > 0)
	SetSysColors(state->colorCount, state->colorElements, state->colorRgb);
    if (state->captionColors == 0xf)
	SystemParametersInfoW (SPI_SETGRADIENTCAPTIONS, 0, (PVOID)TRUE, 0);
}

/* Non-client-metrics-related state for theme ini parsing */
struct PARSENONCLIENTSTATE
{
    NONCLIENTMETRICSW metrics;
    BOOL metricsDirty;
    LOGFONTW iconTitleFont;
    SIZE captionButton, smallCaptionButton;   /* format 4: the close buttons' image sizes */
};

static inline void parse_init_nonclient (struct PARSENONCLIENTSTATE* state)
{
    DPI_AWARENESS_CONTEXT old_context;

    old_context = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_UNAWARE);

    memset (state, 0, sizeof (*state));
    state->metrics.cbSize = sizeof (NONCLIENTMETRICSW);
    SystemParametersInfoW (SPI_GETNONCLIENTMETRICS, sizeof (NONCLIENTMETRICSW),
        &state->metrics, 0);
    SystemParametersInfoW (SPI_GETICONTITLELOGFONT, sizeof (LOGFONTW),
        &state->iconTitleFont, 0);
    /* XP gives a visual style's menu bars 19 pixels at 96 DPI unless the
     * theme sets MenuBarHeight (Luna does not); a taller menu font still
     * raises it, as SPI_SETNONCLIENTMETRICS does for the classic height. */
    if (win4wine_external_shell())
        state->metrics.iMenuHeight = 19;

    SetThreadDpiAwarenessContext(old_context);
}

static BOOL parse_handle_nonclient_font (struct PARSENONCLIENTSTATE* state, 
                                         int iPropertyId, LPCWSTR lpValue,
                                         DWORD dwValueLen)
{
    LOGFONTW font;
    
    memset (&font, 0, sizeof (font));
    if (SUCCEEDED (MSSTYLES_GetFont (lpValue, lpValue + dwValueLen, &lpValue,
        &font)))
    {
        /* MSSTYLES_GetFont returns points; parse_apply_nonclient applies these
         * fonts in a DPI-unaware (96 DPI) context. Use character pixel height,
         * as MSSTYLES_GetPropertyFont does for explicitly requested fonts. */
        font.lfHeight = -MulDiv(font.lfHeight, 96, 72);
        switch (iPropertyId)
        {
	  case TMT_CAPTIONFONT:
	      state->metrics.lfCaptionFont = font;
	      state->metricsDirty = TRUE;
	      break;
	  case TMT_SMALLCAPTIONFONT:
	      state->metrics.lfSmCaptionFont = font;
	      state->metricsDirty = TRUE;
	      break;
	  case TMT_MENUFONT:
	      state->metrics.lfMenuFont = font;
	      state->metricsDirty = TRUE;
	      break;
	  case TMT_STATUSFONT:
	      state->metrics.lfStatusFont = font;
	      state->metricsDirty = TRUE;
	      break;
	  case TMT_MSGBOXFONT:
	      state->metrics.lfMessageFont = font;
	      state->metricsDirty = TRUE;
	      break;
	  case TMT_ICONTITLEFONT:
	      state->iconTitleFont = font;
	      state->metricsDirty = TRUE;
	      break;
        }
        return TRUE;
    }
    else
        return FALSE;
}

static BOOL parse_handle_nonclient_size (struct PARSENONCLIENTSTATE* state, 
                                         int iPropertyId, LPCWSTR lpValue,
                                         DWORD dwValueLen)
{
    int size;
    LPCWSTR lpValueEnd = lpValue + dwValueLen;
    if(MSSTYLES_GetNextInteger(lpValue, lpValueEnd, &lpValue, &size)) {
        switch (iPropertyId)
        {
            case TMT_SIZINGBORDERWIDTH:
                state->metrics.iBorderWidth = size;
                state->metricsDirty = TRUE;
                break;
            case TMT_SCROLLBARWIDTH:
                state->metrics.iScrollWidth = size;
                state->metricsDirty = TRUE;
                break;
            case TMT_SCROLLBARHEIGHT:
                state->metrics.iScrollHeight = size;
                state->metricsDirty = TRUE;
                break;
            case TMT_CAPTIONBARWIDTH:
                state->metrics.iCaptionWidth = size;
                state->metricsDirty = TRUE;
                break;
            case TMT_CAPTIONBARHEIGHT:
                state->metrics.iCaptionHeight = size;
                state->metricsDirty = TRUE;
                break;
            case TMT_SMCAPTIONBARWIDTH:
                state->metrics.iSmCaptionWidth = size;
                state->metricsDirty = TRUE;
                break;
            case TMT_SMCAPTIONBARHEIGHT:
                state->metrics.iSmCaptionHeight = size;
                state->metricsDirty = TRUE;
                break;
            case TMT_MENUBARWIDTH:
                state->metrics.iMenuWidth = size;
                state->metricsDirty = TRUE;
                break;
            case TMT_MENUBARHEIGHT:
                state->metrics.iMenuHeight = size;
                state->metricsDirty = TRUE;
                break;
            case TMT_PADDEDBORDERWIDTH:
                state->metrics.iPaddedBorderWidth = size;
                state->metricsDirty = TRUE;
                break;
        }
        return TRUE;
    }
    else
        return FALSE;
}

/* Windows 7 sizes the caption buttons by its visual style: a button is as
 * high as the caption and as wide as the close button's image is for that
 * height (Aero's 28x17 gives 35 for the 21 pixel caption, its small close
 * button 13x13 a square), whatever width the metrics give (measured with
 * SPI_SETNONCLIENTMETRICS and GetSystemMetrics on Windows 7 SP1). */
static void caption_button_widths(struct PARSENONCLIENTSTATE *state)
{
    PTHEME_CLASS window;
    SIZE size;

    if (!(window = MSSTYLES_OpenThemeClass(NULL, L"Window", 96))) return;
    if (SUCCEEDED(GetThemePartSize((HTHEME)window, NULL, WP_CLOSEBUTTON, CBS_NORMAL, NULL, TS_TRUE, &size)) &&
        size.cy > 0)
        state->captionButton = size;
    if (SUCCEEDED(GetThemePartSize((HTHEME)window, NULL, WP_SMALLCLOSEBUTTON, CBS_NORMAL, NULL, TS_TRUE, &size)) &&
        size.cy > 0)
        state->smallCaptionButton = size;
    if (state->captionButton.cy || state->smallCaptionButton.cy) state->metricsDirty = TRUE;
    MSSTYLES_CloseThemeClass(window);
}

static void parse_apply_nonclient (struct PARSENONCLIENTSTATE* state)
{
    DPI_AWARENESS_CONTEXT old_context;

    if (state->metricsDirty)
    {
        old_context = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_UNAWARE);
        SystemParametersInfoW (SPI_SETNONCLIENTMETRICS, sizeof (state->metrics),
            &state->metrics, 0);
        applied_padded_border = state->metrics.iPaddedBorderWidth;
        if (state->captionButton.cy || state->smallCaptionButton.cy)
        {
            /* the caption heights as the fonts raised them (Meiryo's small caption is 20, not 17) */
            NONCLIENTMETRICSW metrics = {sizeof(metrics)};
            SystemParametersInfoW (SPI_GETNONCLIENTMETRICS, sizeof (metrics), &metrics, 0);
            if (state->captionButton.cy)
                state->metrics.iCaptionWidth = MulDiv (metrics.iCaptionHeight, state->captionButton.cx,
                                                       state->captionButton.cy);
            if (state->smallCaptionButton.cy)
                state->metrics.iSmCaptionWidth = MulDiv (metrics.iSmCaptionHeight, state->smallCaptionButton.cx,
                                                         state->smallCaptionButton.cy);
            SystemParametersInfoW (SPI_SETNONCLIENTMETRICS, sizeof (state->metrics), &state->metrics, 0);
        }
        SystemParametersInfoW (SPI_SETICONTITLELOGFONT, sizeof (state->iconTitleFont),
            &state->iconTitleFont, 0);
        SetThreadDpiAwarenessContext(old_context);
    }
}

/* Localized theme values. A localized msstyles keeps per-language
 * overrides in its string table, written as "NormalBlue@[Section]Name=Value"
 * for the color/size variant whose ini is NORMALBLUE_INI. The Japanese Luna
 * uses them for its MS UI Gothic fonts. XP applies them over the ini; the
 * public GetThemeFont results on the reference machine match these values. */
struct localized_value
{
    struct localized_value *next;
    WCHAR *section;
    WCHAR *property;
    WCHAR *value;
    BOOL used;
};

struct localized_context
{
    PTHEME_FILE tf;
    LPCWSTR prefix;
    int prefix_len;
};

static WCHAR *dup_trimmed(LPCWSTR start, LPCWSTR end)
{
    WCHAR *copy;
    while (start < end && (*start == ' ' || *start == '\t')) start++;
    while (end > start && (end[-1] == ' ' || end[-1] == '\t')) end--;
    if (!(copy = malloc((end - start + 1) * sizeof(WCHAR)))) return NULL;
    memcpy(copy, start, (end - start) * sizeof(WCHAR));
    copy[end - start] = 0;
    return copy;
}

static void free_localized_values(PTHEME_FILE tf)
{
    while (tf->localized)
    {
        struct localized_value *value = tf->localized;
        tf->localized = value->next;
        free(value->section);
        free(value->property);
        free(value->value);
        free(value);
    }
}

static BOOL CALLBACK collect_localized_block(HMODULE module, LPCWSTR type, LPWSTR name, LONG_PTR param)
{
    struct localized_context *ctx = (struct localized_context *)param;
    WCHAR buffer[512];
    UINT i;

    if (!IS_INTRESOURCE(name) || !LOWORD(name)) return TRUE;
    for (i = 0; i < 16; i++)
    {
        UINT id = (LOWORD(name) - 1) * 16 + i;
        int len = LoadStringW(module, id, buffer, ARRAY_SIZE(buffer));
        WCHAR *at, *close, *equal;
        struct localized_value *value;

        if (len <= 0 || len >= ARRAY_SIZE(buffer) - 1) continue;
        if (!(at = wcschr(buffer, '@')) || at - buffer != ctx->prefix_len || at[1] != '[') continue;
        if (CompareStringW(LOCALE_SYSTEM_DEFAULT, NORM_IGNORECASE, buffer, ctx->prefix_len,
                           ctx->prefix, ctx->prefix_len) != CSTR_EQUAL) continue;
        if (!(close = wcschr(at + 2, ']')) || !(equal = wcschr(close + 1, '='))) continue;
        if (!(value = calloc(1, sizeof(*value)))) break;
        value->section = dup_trimmed(at + 2, close);
        value->property = dup_trimmed(close + 1, equal);
        value->value = dup_trimmed(equal + 1, buffer + len);
        if (!value->section || !value->property || !value->value)
        {
            free(value->section);
            free(value->property);
            free(value->value);
            free(value);
            continue;
        }
        value->next = ctx->tf->localized;
        ctx->tf->localized = value;
    }
    return TRUE;
}

static void load_localized_values(PTHEME_FILE tf, LPCWSTR ini_name)
{
    struct localized_context ctx = {tf, ini_name, 0};
    int len;

    if (tf->localized_loaded) return;
    tf->localized_loaded = TRUE;
    if (!ini_name || !win4wine_external_shell()) return;
    len = lstrlenW(ini_name);
    if (len > 4 && !lstrcmpiW(ini_name + len - 4, L"_INI")) len -= 4;
    ctx.prefix_len = len;
    EnumResourceNamesW(tf->hTheme, (LPCWSTR)RT_STRING, collect_localized_block, (LONG_PTR)&ctx);
}

static struct localized_value *find_localized(PTHEME_FILE tf, LPCWSTR section, DWORD section_len, LPCWSTR property)
{
    struct localized_value *value;
    for (value = tf->localized; value; value = value->next)
        if (CompareStringW(LOCALE_SYSTEM_DEFAULT, NORM_IGNORECASE, value->section, -1, section, section_len) == CSTR_EQUAL &&
            !lstrcmpiW(value->property, property))
            return value;
    return NULL;
}

/***********************************************************************
 *      MSSTYLES_ParseThemeIni
 *
 * Parse the theme ini for the selected color/style
 *
 * PARAMS
 *     tf                  Theme to parse
 */
static void MSSTYLES_ParseThemeIni(PTHEME_FILE tf, BOOL setMetrics)
{
    PTHEME_CLASS cls;
    PTHEME_CLASS globals;
    PTHEME_PARTSTATE ps;
    PUXINI_FILE ini;
    WCHAR szAppName[MAX_THEME_APP_NAME];
    WCHAR szClassName[MAX_THEME_CLASS_NAME];
    WCHAR szPropertyName[MAX_THEME_VALUE_NAME];
    int iPartId;
    int iStateId;
    int iPropertyPrimitive;
    int iPropertyId;
    DWORD dwLen;
    LPCWSTR lpName;
    DWORD dwValueLen;
    LPCWSTR lpValue;
    LPCWSTR ini_name = NULL, section;
    DWORD section_len;
    struct localized_value *localized;

    ini = MSSTYLES_GetActiveThemeIni(tf, &ini_name);
    load_localized_values(tf, ini_name);
    for (localized = tf->localized; localized; localized = localized->next) localized->used = FALSE;

    while((lpName=UXINI_GetNextSection(ini, &dwLen))) {
        section = lpName;
        section_len = dwLen;
        if(CompareStringW(LOCALE_SYSTEM_DEFAULT, NORM_IGNORECASE, lpName, dwLen, L"SysMetrics", -1) == CSTR_EQUAL) {
            struct PARSECOLORSTATE colorState;
            struct PARSENONCLIENTSTATE nonClientState;
            
            parse_init_color (&colorState);
            parse_init_nonclient (&nonClientState);

            while((lpName=UXINI_GetNextValue(ini, &dwLen, &lpValue, &dwValueLen))) {
                lstrcpynW(szPropertyName, lpName, min(dwLen+1, ARRAY_SIZE(szPropertyName)));
                if ((localized = find_localized(tf, section, section_len, szPropertyName)))
                {
                    lpValue = localized->value;
                    dwValueLen = lstrlenW(localized->value);
                    localized->used = TRUE;
                }
                if(MSSTYLES_LookupProperty(szPropertyName, &iPropertyPrimitive, &iPropertyId)) {
                    if(iPropertyId >= TMT_FIRSTCOLOR && iPropertyId <= TMT_LASTCOLOR) {
                        if (!parse_handle_color_property (&colorState, iPropertyId, 
                            lpValue, dwValueLen))
                            FIXME("Invalid color value for %s\n", 
                                debugstr_w(szPropertyName)); 
                    }
		    else if (setMetrics && (iPropertyId == TMT_FLATMENUS)) {
			BOOL flatMenus = (*lpValue == 'T') || (*lpValue == 't');
			SystemParametersInfoW (SPI_SETFLATMENU, 0, (PVOID)(INT_PTR)flatMenus, 0);
		    }
		    else if ((iPropertyId >= TMT_FIRSTFONT) 
			&& (iPropertyId <= TMT_LASTFONT))
		    {
		        if (!parse_handle_nonclient_font (&nonClientState,
		            iPropertyId, lpValue, dwValueLen))
                            FIXME("Invalid font value for %s\n", 
                                debugstr_w(szPropertyName)); 
		    }
		    else if ((iPropertyId >= TMT_FIRSTSIZE)
			&& (iPropertyId <= TMT_LASTSIZE))
		    {
		        if (!parse_handle_nonclient_size (&nonClientState,
		            iPropertyId, lpValue, dwValueLen))
                            FIXME("Invalid size value for %s\n", 
                                debugstr_w(szPropertyName)); 
		    }
                    /* Catch all metrics, including colors */
                    MSSTYLES_AddMetric(tf, iPropertyPrimitive, iPropertyId, lpValue, dwValueLen);
                }
                else {
                    TRACE("Unknown system metric %s\n", debugstr_w(szPropertyName));
                }
            }
            if (win4wine_shell() == WIN4WINE_SHELL_XP) add_xp_default_sizes(tf);
            if (setMetrics) 
            {
                parse_apply_color (&colorState);
		parse_apply_nonclient (&nonClientState);
	    }
            continue;
        }
        if(MSSTYLES_ParseIniSectionName(lpName, dwLen, szAppName, szClassName, &iPartId, &iStateId)) {
            BOOL isGlobal = FALSE;
            if(!lstrcmpiW(szClassName, L"globals")) {
                isGlobal = TRUE;
            }
            cls = MSSTYLES_AddClass(tf, szAppName, szClassName);
            ps = MSSTYLES_AddPartState(cls, iPartId, iStateId);

            while((lpName=UXINI_GetNextValue(ini, &dwLen, &lpValue, &dwValueLen))) {
                lstrcpynW(szPropertyName, lpName, min(dwLen+1, ARRAY_SIZE(szPropertyName)));
                if ((localized = find_localized(tf, section, section_len, szPropertyName)))
                {
                    lpValue = localized->value;
                    dwValueLen = lstrlenW(localized->value);
                    localized->used = TRUE;
                }
                if(MSSTYLES_LookupProperty(szPropertyName, &iPropertyPrimitive, &iPropertyId)) {
                    MSSTYLES_AddProperty(ps, iPropertyPrimitive, iPropertyId, lpValue, dwValueLen, isGlobal);
                }
                else {
                    TRACE("Unknown property %s\n", debugstr_w(szPropertyName));
                }
            }
        }
    }

    /* Localized values for properties or sections that the ini omits. */
    for (localized = tf->localized; localized; localized = localized->next)
    {
        if (localized->used || !lstrcmpiW(localized->section, L"SysMetrics")) continue;
        if (!MSSTYLES_ParseIniSectionName(localized->section, lstrlenW(localized->section),
                                          szAppName, szClassName, &iPartId, &iStateId)) continue;
        if (!MSSTYLES_LookupProperty(localized->property, &iPropertyPrimitive, &iPropertyId)) continue;
        cls = MSSTYLES_AddClass(tf, szAppName, szClassName);
        ps = MSSTYLES_AddPartState(cls, iPartId, iStateId);
        MSSTYLES_AddProperty(ps, iPropertyPrimitive, iPropertyId, localized->value,
                             lstrlenW(localized->value), !lstrcmpiW(szClassName, L"globals"));
    }

    /* App/Class combos override values defined by the base class, map these overrides */
    globals = MSSTYLES_FindClass(tf, NULL, L"globals");
    cls = tf->classes;
    while(cls) {
        if(*cls->szAppName) {
            cls->overrides = MSSTYLES_FindClass(tf, NULL, cls->szClassName);
            if(!cls->overrides) {
                TRACE("No overrides found for app %s class %s\n", debugstr_w(cls->szAppName), debugstr_w(cls->szClassName));
            }
            else {
                cls->overrides = globals;
            }
        }
        else {
            /* Everything overrides globals..except globals */
            if(cls != globals) cls->overrides = globals;
        }
        cls = cls->next;
    }
    UXINI_CloseINI(ini);

    if(!tf->classes) {
        ERR("Failed to parse theme ini\n");
    }
}

static void parse_app_class_name(LPCWSTR name, LPWSTR app_name, LPWSTR class_name)
{
    LPCWSTR p;

    app_name[0] = class_name[0] = 0;

    p = wcsstr(name, L"::");
    if (p)
    {
        lstrcpynW(app_name, name, min(p - name + 1, MAX_THEME_APP_NAME));
        p += 2;
        lstrcpynW(class_name, p, min(wcslen(p) + 1, MAX_THEME_CLASS_NAME));
    }
    else
        lstrcpynW(class_name, name, MAX_THEME_CLASS_NAME);
}

/***********************************************************************
 *      MSSTYLES_OpenThemeClass
 *
 * Open a theme class, uses the current active theme
 *
 * PARAMS
 *     pszAppName          Application name, for theme styles specific
 *                         to a particular application
 *     pszClassList        List of requested classes, semicolon delimited
 *     dpi                 DPI for theme parts
 */
PTHEME_CLASS MSSTYLES_OpenThemeClass(LPCWSTR pszAppName, LPCWSTR pszClassList, UINT dpi)
{
    if(!tfActiveTheme) {
        TRACE("there is no active theme\n");
        return NULL;
    }
    return MSSTYLES_OpenThemeClassFromFile(tfActiveTheme, pszAppName, pszClassList, dpi);
}

/***********************************************************************
 *      MSSTYLES_OpenThemeClassFromFile
 *
 * Open a theme class of a theme file that need not be the active theme (the
 * previews of XP's Display Properties). Its classes are read without
 * changing the system metrics.
 */
PTHEME_CLASS MSSTYLES_OpenThemeClassFromFile(PTHEME_FILE theme, LPCWSTR pszAppName, LPCWSTR pszClassList, UINT dpi)
{
    PTHEME_CLASS cls = NULL;
    WCHAR buf[MAX_THEME_APP_NAME + MAX_THEME_CLASS_NAME];
    WCHAR szAppName[MAX_THEME_APP_NAME];
    WCHAR szClassName[MAX_THEME_CLASS_NAME];
    LPCWSTR start;
    LPCWSTR end;
    DWORD len;

    if(!theme) return NULL;
    if(!theme->classes && theme != tfActiveTheme)
        MSSTYLES_ParseThemeIni(theme, FALSE);
    if(!theme->classes) {
	return NULL;
    }

    start = pszClassList;
    while((end = wcschr(start, ';'))) {
        len = end-start;
        lstrcpynW(buf, start, min(len+1, ARRAY_SIZE(buf)));
        start = end+1;

        parse_app_class_name(buf, szAppName, szClassName);

        /* If the window application name is set then fail */
        if (szAppName[0] && pszAppName)
            return NULL;

        cls = MSSTYLES_FindClass(theme, szAppName[0] ? szAppName : pszAppName, szClassName);
        /* Fall back to default class if the specified subclass is not found */
        if (!cls) cls = MSSTYLES_FindClass(theme, NULL, szClassName);

        if(cls) break;
    }
    if(!cls && *start) {
        parse_app_class_name(start, szAppName, szClassName);

        /* If the window application name is set then fail */
        if (szAppName[0] && pszAppName)
            return NULL;

        cls = MSSTYLES_FindClass(theme, szAppName[0] ? szAppName : pszAppName, szClassName);
        /* Fall back to default class if the specified subclass is not found */
        if (!cls) cls = MSSTYLES_FindClass(theme, NULL, szClassName);
    }
    if(cls) {
        TRACE("Opened app %s, class %s from list %s\n", debugstr_w(cls->szAppName), debugstr_w(cls->szClassName), debugstr_w(pszClassList));
	cls->tf = theme;
        InterlockedIncrement(&cls->tf->refcount);
        InterlockedIncrement(&cls->refcount);
        cls->dpi = dpi;
    }
    return cls;
}

/***********************************************************************
 *      MSSTYLES_CloseThemeClass
 *
 * Close a theme class
 *
 * PARAMS
 *     tc                  Theme class to close
 *
 * NOTES
 *  The MSSTYLES_CloseThemeFile decreases the refcount of the owning
 *  theme file and cleans it up, if needed.
 */
HRESULT MSSTYLES_CloseThemeClass(PTHEME_CLASS tc)
{
    LONG refcount;

    __TRY
    {
        if (tc->signature != THEME_CLASS_SIGNATURE)
            tc = NULL;
    }
    __EXCEPT_PAGE_FAULT
    {
        tc = NULL;
    }
    __ENDTRY

    if (!tc)
    {
        WARN("Invalid theme class handle\n");
        return E_HANDLE;
    }

    refcount = InterlockedDecrement(&tc->refcount);
    /* Some buggy apps may double free HTHEME handles */
    if (refcount >= 0)
        MSSTYLES_CloseThemeFile(tc->tf);
    return S_OK;
}

/***********************************************************************
 *      MSSTYLES_FindProperty
 *
 * Locate a property in a class. Part and state IDs will be used as a
 * preference, but may be ignored in the attempt to locate the property.
 * Will scan the entire chain of overrides for this class.
 */
PTHEME_PROPERTY MSSTYLES_FindProperty(PTHEME_CLASS tc, int iPartId, int iStateId, int iPropertyPrimitive, int iPropertyId)
{
    PTHEME_CLASS next = tc;
    PTHEME_PARTSTATE ps;
    PTHEME_PROPERTY tp;

    TRACE("(%p, %d, %d, %d)\n", tc, iPartId, iStateId, iPropertyId);
     /* Try and find an exact match on part & state */
    while(next && (ps = MSSTYLES_FindPartState(next, iPartId, iStateId, &next))) {
        if((tp = MSSTYLES_PSFindProperty(ps, iPropertyPrimitive, iPropertyId))) {
            return tp;
        }
    }
    /* If that fails, and we didn't already try it, search for just part */
    if(iStateId != 0)
        iStateId = 0;
    /* As a last ditch attempt..go for just class */
    else if(iPartId != 0)
        iPartId = 0;
    else
        return NULL;

    if((tp = MSSTYLES_FindProperty(tc, iPartId, iStateId, iPropertyPrimitive, iPropertyId)))
        return tp;
    return NULL;
}

/* Prepare a bitmap to be used for alpha blending */
/* PREMULTIPLIED: the image's colours are already multiplied by its alpha (the
 * PNG images of format 4 themes, Vista's and Windows 7's: no colour of theirs
 * exceeds its alpha). */
static BOOL prepare_alpha (HBITMAP bmp, BOOL* hasAlpha, BOOL *hasDefaultTransparentColour, BOOL premultiplied)
{
    DIBSECTION dib;
    int n, stride;
    BYTE* p;

    *hasAlpha = FALSE;
    *hasDefaultTransparentColour = FALSE;

    if (!bmp || GetObjectW( bmp, sizeof(dib), &dib ) != sizeof(dib))
        return FALSE;

    if (dib.dsBm.bmBitsPixel <= 8)
    {
        RGBQUAD p[256];
        HDC hdc = CreateCompatibleDC(NULL);
        HBITMAP prev = SelectObject(hdc, bmp);
        UINT count = GetDIBColorTable(hdc, 0, 256, p);

        SelectObject(hdc, prev);
        DeleteDC(hdc);

        for (n = 0; n < count; ++n)
        {
            if (RGB(p[n].rgbRed, p[n].rgbGreen, p[n].rgbBlue) == DEFAULT_TRANSPARENT_COLOR)
            {
                *hasDefaultTransparentColour = TRUE;
                return TRUE;
            }
        }
        return TRUE;
    }

    if (dib.dsBm.bmBitsPixel == 16)
    {
        unsigned short transparent_color;
        int y;

        if (dib.dsBmih.biCompression == BI_RGB)
        {
            transparent_color = 0x7c00 | 0x001f;
        }
        else if (dib.dsBmih.biCompression == BI_BITFIELDS && dib.dsBitfields[0])
        {
            transparent_color = dib.dsBitfields[0] | dib.dsBitfields[2];
        }
        else
        {
            WARN("biCompression %ld, bpp %d not checked for default transparent colour.\n", dib.dsBmih.biCompression, dib.dsBm.bmBitsPixel);
            return TRUE;
        }
        stride = (dib.dsBmih.biWidth * 2 + 3) & ~3;
        p = dib.dsBm.bmBits;
        for (y = 0; y < dib.dsBmih.biHeight; ++y)
        {
            p = (BYTE *)dib.dsBm.bmBits + stride * y;
            for (n = 0; n < dib.dsBmih.biWidth; ++n, p += 2)
            {
                if ((p[0] | (p[1] << 8)) == transparent_color)
                {
                    *hasDefaultTransparentColour = TRUE;
                    return TRUE;
                }
            }
        }
        return TRUE;
    }

    if (dib.dsBmih.biCompression != BI_RGB)
    {
        WARN("biCompression %ld, bpp %d not checked for default transparent colour.\n", dib.dsBmih.biCompression, dib.dsBm.bmBitsPixel);
        return TRUE;
    }

    if (dib.dsBm.bmBitsPixel == 24)
    {
        int y;

        stride = (dib.dsBmih.biWidth * 3 + 3) & ~3;
        p = dib.dsBm.bmBits;
        for (y = 0; y < dib.dsBmih.biHeight; ++y)
        {
            p = (BYTE *)dib.dsBm.bmBits + stride * y;
            for (n = 0; n < dib.dsBmih.biWidth; ++n, p += 3)
            {
                if (RGB(p[0], p[1], p[2]) == DEFAULT_TRANSPARENT_COLOR)
                {
                    *hasDefaultTransparentColour = TRUE;
                    return TRUE;
                }
            }
        }
        return TRUE;
    }

    if (dib.dsBm.bmBitsPixel != 32)
        return TRUE;

    /* If all alpha values are 0xff, don't use alpha blending */
    for (n = 0, p = dib.dsBm.bmBits; n < dib.dsBmih.biWidth * dib.dsBmih.biHeight; n++, p += 4)
    {
        if ((*hasAlpha = (p[3] != 0xff)))
            break;
        if (RGB(p[0], p[1], p[2]) == DEFAULT_TRANSPARENT_COLOR)
            *hasDefaultTransparentColour = TRUE;
    }

    if (!*hasAlpha || premultiplied)
        return TRUE;

    p = dib.dsBm.bmBits;
    n = dib.dsBmih.biHeight * dib.dsBmih.biWidth;
    /* AlphaBlend() wants premultiplied alpha, so do that now. XP truncates
     * colour * alpha / 255; the external shell matches its pixels. */
    if (win4wine_external_shell())
    {
        while (n-- > 0)
        {
            p[0] = p[0] * p[3] / 255;
            p[1] = p[1] * p[3] / 255;
            p[2] = p[2] * p[3] / 255;
            p += 4;
        }
        return TRUE;
    }
    while (n-- > 0)
    {
        int a = p[3]+1;
        p[0] = (p[0] * a) >> 8;
        p[1] = (p[1] * a) >> 8;
        p[2] = (p[2] * a) >> 8;
        p += 4;
    }

    return TRUE;
}

static CRITICAL_SECTION images_section;
static CRITICAL_SECTION_DEBUG images_section_debug =
{
    0, 0, &images_section,
    { &images_section_debug.ProcessLocksList, &images_section_debug.ProcessLocksList },
      0, 0, { (DWORD_PTR)(__FILE__ ": images_section") }
};
static CRITICAL_SECTION images_section = { &images_section_debug, -1, 0, 0, 0, 0 };

/* A theme image of fewer bits per pixel as a 32-bpp one, with the bytes that
 * every blit of it to a 32-bpp target converted it to (the fourth byte zero).
 * The windows and the screen are 32 bpp; blitting the copy needs no
 * conversion. Its default transparent colour was found before. */
static HBITMAP screen_format_image(HBITMAP bmp)
{
    BITMAPINFO info = {{sizeof(info.bmiHeader)}};
    DIBSECTION dib;
    HBITMAP copy;
    void *bits;
    HDC hdc;
    int lines;

    if (!win4wine_external_shell() || !bmp || GetObjectW(bmp, sizeof(dib), &dib) != sizeof(dib) ||
        dib.dsBm.bmBitsPixel >= 32 || dib.dsBmih.biCompression != BI_RGB)
        return bmp;
    info.bmiHeader.biWidth = dib.dsBmih.biWidth;
    info.bmiHeader.biHeight = dib.dsBmih.biHeight;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    if (!(copy = CreateDIBSection(NULL, &info, DIB_RGB_COLORS, &bits, NULL, 0))) return bmp;
    hdc = CreateCompatibleDC(NULL);
    lines = GetDIBits(hdc, bmp, 0, abs(dib.dsBmih.biHeight), bits, &info, DIB_RGB_COLORS);
    DeleteDC(hdc);
    if (lines != abs(dib.dsBmih.biHeight))
    {
        DeleteObject(copy);
        return bmp;
    }
    DeleteObject(bmp);
    return copy;
}

HBITMAP MSSTYLES_LoadBitmap (PTHEME_CLASS tc, LPCWSTR lpFilename, BOOL* hasAlpha, BOOL *hasDefaultTransparentColour)
{
    WCHAR szFile[MAX_PATH];
    LPWSTR tmp;
    PTHEME_IMAGE img;
    BOOL has_default;

    lstrcpynW(szFile, lpFilename, ARRAY_SIZE(szFile));
    tmp = szFile;
    do {
        if(*tmp == '\\') *tmp = '_';
        if(*tmp == '/') *tmp = '_';
        if(*tmp == '.') *tmp = '_';
    } while(*tmp++);

    /* Try to locate in list of loaded images. Every thread of the process
     * shares the list; two threads loading the same image at once would load
     * it twice and could lose one of the entries. */
    EnterCriticalSection(&images_section);
    img = tc->tf->images;
    while (img)
    {
        if (lstrcmpiW (szFile, img->name) == 0)
        {
            TRACE ("found %p %s: %p\n", img, debugstr_w (img->name), img->image);
            *hasAlpha = img->hasAlpha;
            if (hasDefaultTransparentColour)
                *hasDefaultTransparentColour = img->hasDefaultTransparentColour;
            LeaveCriticalSection(&images_section);
            return img->image;
        }
        img = img->next;
    }
    /* Not found? Load from resources */
    img = malloc(sizeof(*img));
    if (tc->tf->version == MSSTYLES_VERSION_V4)
        img->image = load_png_image(tc->hTheme, szFile);
    else
        img->image = LoadImageW(tc->hTheme, szFile, IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION);
    prepare_alpha (img->image, hasAlpha, &has_default, tc->tf->version == MSSTYLES_VERSION_V4);
    img->image = screen_format_image(img->image);
    img->hasAlpha = *hasAlpha;
    img->hasDefaultTransparentColour = has_default;
    if (hasDefaultTransparentColour)
        *hasDefaultTransparentColour = has_default;
    /* ...and stow away for later reuse. */
    lstrcpyW (img->name, szFile);
    img->next = tc->tf->images;
    tc->tf->images = img;
    LeaveCriticalSection(&images_section);
    TRACE ("new %p %s: %p\n", img, debugstr_w (img->name), img->image);
    return img->image;
}

static BOOL MSSTYLES_GetNextLong(LPCWSTR lpStringStart, LPCWSTR lpStringEnd, LPCWSTR *lpValEnd, LONG *value)
{
    LPCWSTR cur = lpStringStart;
    LONG total = 0;
    BOOL gotNeg = FALSE;

    while(cur < lpStringEnd && !(*cur >= '0' && *cur <= '9'))
    {
        if (*cur == '-')
            gotNeg = TRUE;
        cur++;
    }
    if(cur >= lpStringEnd) {
        return FALSE;
    }
    while(cur < lpStringEnd && (*cur >= '0' && *cur <= '9')) {
        total = total * 10 + (*cur - '0');
        cur++;
    }
    if(gotNeg) total = -total;
    *value = total;
    if(lpValEnd) *lpValEnd = cur;
    return TRUE;
}

static BOOL MSSTYLES_GetNextInteger(LPCWSTR lpStringStart, LPCWSTR lpStringEnd, LPCWSTR *lpValEnd, int *value)
{
    return MSSTYLES_GetNextLong(lpStringStart, lpStringEnd, lpValEnd, (LONG *)value);
}

static inline BOOL isSpace(WCHAR c)
{
    return c == ' ' || c == '\f' || c == '\n' || c == '\r' || c == '\t' || c == '\v';
}

static BOOL MSSTYLES_GetNextToken(LPCWSTR lpStringStart, LPCWSTR lpStringEnd, LPCWSTR *lpValEnd, LPWSTR lpBuff, DWORD buffSize) {
    LPCWSTR cur = lpStringStart;
    LPCWSTR start;
    LPCWSTR end;

    while(cur < lpStringEnd && (isSpace(*cur) || *cur == ',')) cur++;
    if(cur >= lpStringEnd) {
        return FALSE;
    }
    start = cur;
    while(cur < lpStringEnd && *cur != ',') cur++;
    end = cur;
    while(end > start && isSpace(end[-1])) end--;

    lstrcpynW(lpBuff, start, min(buffSize, end-start+1));

    if(lpValEnd) *lpValEnd = cur;
    return TRUE;
}

/***********************************************************************
 *      MSSTYLES_GetPropertyBool
 *
 * Retrieve a color value for a property 
 */
HRESULT MSSTYLES_GetPropertyBool(PTHEME_PROPERTY tp, BOOL *pfVal)
{
    *pfVal = FALSE;
    if(*tp->lpValue == 't' || *tp->lpValue == 'T')
        *pfVal = TRUE;
    return S_OK;
}

/***********************************************************************
 *      MSSTYLES_GetPropertyColor
 *
 * Retrieve a color value for a property 
 */
HRESULT MSSTYLES_GetPropertyColor(PTHEME_PROPERTY tp, COLORREF *pColor)
{
    LPCWSTR lpEnd;
    LPCWSTR lpCur;
    int red, green, blue;

    lpCur = tp->lpValue;
    lpEnd = tp->lpValue + tp->dwValueLen;

    if(!MSSTYLES_GetNextInteger(lpCur, lpEnd, &lpCur, &red)) {
        TRACE("Could not parse color property\n");
        return E_PROP_ID_UNSUPPORTED;
    }
    if(!MSSTYLES_GetNextInteger(lpCur, lpEnd, &lpCur, &green)) {
        TRACE("Could not parse color property\n");
        return E_PROP_ID_UNSUPPORTED;
    }
    if(!MSSTYLES_GetNextInteger(lpCur, lpEnd, &lpCur, &blue)) {
        TRACE("Could not parse color property\n");
        return E_PROP_ID_UNSUPPORTED;
    }
    *pColor = RGB(red,green,blue);
    return S_OK;
}

/***********************************************************************
 *      MSSTYLES_GetPropertyColor
 *
 * Retrieve a color value for a property 
 */
static HRESULT MSSTYLES_GetFont (LPCWSTR lpCur, LPCWSTR lpEnd,
                                 LPCWSTR *lpValEnd, LOGFONTW* pFont)
{
    int pointSize;
    WCHAR attr[32];

    if(!MSSTYLES_GetNextToken(lpCur, lpEnd, &lpCur, pFont->lfFaceName, LF_FACESIZE)) {
        TRACE("Property is there, but failed to get face name\n");
        *lpValEnd = lpCur;
        return E_PROP_ID_UNSUPPORTED;
    }
    if(!MSSTYLES_GetNextInteger(lpCur, lpEnd, &lpCur, &pointSize)) {
        TRACE("Property is there, but failed to get point size\n");
        *lpValEnd = lpCur;
        return E_PROP_ID_UNSUPPORTED;
    }
    pFont->lfHeight = pointSize;
    pFont->lfWeight = FW_REGULAR;
    pFont->lfCharSet = DEFAULT_CHARSET;
    /* Font attributes may share a comma-delimited field ("Bold Italic").
     * Keep the face-name tokenizer separate, since names contain spaces. */
    while(lpCur < lpEnd) {
        LPCWSTR start;
        unsigned int length;
        while(lpCur < lpEnd && (isSpace(*lpCur) || *lpCur == ',')) lpCur++;
        start = lpCur;
        while(lpCur < lpEnd && !isSpace(*lpCur) && *lpCur != ',') lpCur++;
        length = min(lpCur - start, ARRAY_SIZE(attr) - 1);
        memcpy(attr, start, length * sizeof(WCHAR));
        attr[length] = 0;
        if(!lstrcmpiW(L"bold", attr)) pFont->lfWeight = FW_BOLD;
        else if(!lstrcmpiW(L"italic", attr)) pFont->lfItalic = TRUE;
        else if(!lstrcmpiW(L"underline", attr)) pFont->lfUnderline = TRUE;
        else if(!lstrcmpiW(L"strikeout", attr)) pFont->lfStrikeOut = TRUE;
    }
    *lpValEnd = lpCur;
    return S_OK;
}

HRESULT MSSTYLES_GetPropertyFont(PTHEME_PROPERTY tp, HDC hdc, LOGFONTW *pFont)
{
    LPCWSTR lpCur = tp->lpValue;
    LPCWSTR lpEnd = tp->lpValue + tp->dwValueLen;
    HRESULT hr; 

    ZeroMemory(pFont, sizeof(LOGFONTW));
    hr = MSSTYLES_GetFont (lpCur, lpEnd, &lpCur, pFont);
    /* XP takes a style's font in pixels at 96 DPI and scales those: Luna's
     * 10 point caption font is -13, and -16 at 120 DPI (GetThemeSysFont
     * on the reference XP machine), where 10 points are 16.7 pixels */
    if (SUCCEEDED (hr) && win4wine_shell() == WIN4WINE_SHELL_XP)
        pFont->lfHeight = -MulDiv(MulDiv(pFont->lfHeight, 96, 72), GetDeviceCaps(hdc, LOGPIXELSY), 96);
    else if (SUCCEEDED (hr))
        pFont->lfHeight = -MulDiv(pFont->lfHeight, GetDeviceCaps(hdc, LOGPIXELSY), 72);

    return hr;
}

/***********************************************************************
 *      MSSTYLES_GetPropertyInt
 *
 * Retrieve an int value for a property 
 */
HRESULT MSSTYLES_GetPropertyInt(PTHEME_PROPERTY tp, int *piVal)
{
    if(!MSSTYLES_GetNextInteger(tp->lpValue, (tp->lpValue + tp->dwValueLen), NULL, piVal)) {
        TRACE("Could not parse int property\n");
        return E_PROP_ID_UNSUPPORTED;
    }
    return S_OK;
}

/***********************************************************************
 *      MSSTYLES_GetPropertyIntList
 *
 * Retrieve an int list value for a property 
 */
HRESULT MSSTYLES_GetPropertyIntList(PTHEME_PROPERTY tp, INTLIST *pIntList)
{
    int i;
    LPCWSTR lpCur = tp->lpValue;
    LPCWSTR lpEnd = tp->lpValue + tp->dwValueLen;

    for(i=0; i < MAX_INTLIST_COUNT; i++) {
        if(!MSSTYLES_GetNextInteger(lpCur, lpEnd, &lpCur, &pIntList->iValues[i]))
            break;
    }
    pIntList->iValueCount = i;
    return S_OK;
}

/***********************************************************************
 *      MSSTYLES_GetPropertyPosition
 *
 * Retrieve a position value for a property 
 */
HRESULT MSSTYLES_GetPropertyPosition(PTHEME_PROPERTY tp, POINT *pPoint)
{
    int x,y;
    LPCWSTR lpCur = tp->lpValue;
    LPCWSTR lpEnd = tp->lpValue + tp->dwValueLen;

    if(!MSSTYLES_GetNextInteger(lpCur, lpEnd, &lpCur, &x)) {
        TRACE("Could not parse position property\n");
        return E_PROP_ID_UNSUPPORTED;
    }
    if(!MSSTYLES_GetNextInteger(lpCur, lpEnd, &lpCur, &y)) {
        TRACE("Could not parse position property\n");
        return E_PROP_ID_UNSUPPORTED;
    }
    pPoint->x = x;
    pPoint->y = y;
    return S_OK;
}

/***********************************************************************
 *      MSSTYLES_GetPropertyString
 *
 * Retrieve a string value for a property 
 */
HRESULT MSSTYLES_GetPropertyString(PTHEME_PROPERTY tp, LPWSTR pszBuff, int cchMaxBuffChars)
{
    lstrcpynW(pszBuff, tp->lpValue, min(tp->dwValueLen+1, cchMaxBuffChars));
    return S_OK;
}

/***********************************************************************
 *      MSSTYLES_GetPropertyRect
 *
 * Retrieve a rect value for a property 
 */
HRESULT MSSTYLES_GetPropertyRect(PTHEME_PROPERTY tp, RECT *pRect)
{
    LPCWSTR lpCur = tp->lpValue;
    LPCWSTR lpEnd = tp->lpValue + tp->dwValueLen;

    MSSTYLES_GetNextLong(lpCur, lpEnd, &lpCur, &pRect->left);
    MSSTYLES_GetNextLong(lpCur, lpEnd, &lpCur, &pRect->top);
    MSSTYLES_GetNextLong(lpCur, lpEnd, &lpCur, &pRect->right);
    if(!MSSTYLES_GetNextLong(lpCur, lpEnd, &lpCur, &pRect->bottom)) {
        TRACE("Could not parse rect property\n");
        return E_PROP_ID_UNSUPPORTED;
    }
    return S_OK;
}

/* Like MSSTYLES_GetNextInteger, but keeps a minus sign: margins may be
 * negative (ReactOS's Lautus, Lunar and Mizu use negative content margins). */
static BOOL MSSTYLES_GetNextSignedInteger(LPCWSTR lpStringStart, LPCWSTR lpStringEnd, LPCWSTR *lpValEnd, int *value)
{
    LPCWSTR cur = lpStringStart;
    BOOL negative = FALSE;
    int total = 0;

    while(cur < lpStringEnd && (*cur < '0' || *cur > '9') && *cur != '-') cur++;
    if(cur < lpStringEnd && *cur == '-') {
        negative = TRUE;
        cur++;
    }
    if(cur >= lpStringEnd || *cur < '0' || *cur > '9') return FALSE;
    while(cur < lpStringEnd && *cur >= '0' && *cur <= '9') total = total * 10 + (*cur++ - '0');
    *value = negative ? -total : total;
    if(lpValEnd) *lpValEnd = cur;
    return TRUE;
}

/***********************************************************************
 *      MSSTYLES_GetPropertyMargins
 *
 * Retrieve a margins value for a property 
 */
HRESULT MSSTYLES_GetPropertyMargins(PTHEME_PROPERTY tp, RECT *prc, MARGINS *pMargins)
{
    LPCWSTR lpCur = tp->lpValue;
    LPCWSTR lpEnd = tp->lpValue + tp->dwValueLen;

    MSSTYLES_GetNextSignedInteger(lpCur, lpEnd, &lpCur, &pMargins->cxLeftWidth);
    MSSTYLES_GetNextSignedInteger(lpCur, lpEnd, &lpCur, &pMargins->cxRightWidth);
    MSSTYLES_GetNextSignedInteger(lpCur, lpEnd, &lpCur, &pMargins->cyTopHeight);
    if(!MSSTYLES_GetNextSignedInteger(lpCur, lpEnd, &lpCur, &pMargins->cyBottomHeight)) {
        TRACE("Could not parse margins property\n");
        return E_PROP_ID_UNSUPPORTED;
    }
    return S_OK;
}

/***********************************************************************
 * Format 4 themes (Windows Vista and 7)
 *
 * VMAP names the variants (resource name, size name, color name). A VARIANT
 * resource holds the properties of a variant as records: property id,
 * primitive type, class (index into the class names of CMAP), part, state,
 * a resource id and the size of the data that follows, padded to eight
 * bytes. With a resource id, nothing follows: the value is a string of the
 * theme's string table (fonts, some rectangles) or, for file names, an
 * IMAGE resource (PNG). Values are kept as the text a format 3 theme's ini
 * would have, so the property getters read both formats.
 */
struct v4_record
{
    int id;
    int type;
    int class;
    int part;
    int state;
    int resource;
    int reserved;
    int size;
};

static const void *find_v4_resource(HMODULE module, LPCWSTR type, LPCWSTR name, DWORD *size)
{
    HRSRC res = FindResourceW(module, name, type);
    if (!res) return NULL;
    *size = SizeofResource(module, res);
    return LoadResource(module, res);
}

/* The theme's strings are in its MUI file: <dir>\<language>\<name>.mui. */
static HMODULE load_v4_strings(LPCWSTR file)
{
    WCHAR path[MAX_PATH], locale[LOCALE_NAME_MAX_LENGTH];
    const WCHAR *languages[2] = {locale, L"en-US"}, *name;
    HMODULE module;
    int i;

    if (!(name = wcsrchr(file, '\\'))) return NULL;
    if (!LCIDToLocaleName(MAKELCID(GetUserDefaultUILanguage(), SORT_DEFAULT), locale, ARRAY_SIZE(locale), 0))
        lstrcpyW(locale, L"en-US");
    for (i = 0; i < ARRAY_SIZE(languages); i++)
    {
        if (swprintf(path, ARRAY_SIZE(path), L"%.*s\\%s%s.mui", (int)(name - file), file, languages[i], name) < 0)
            continue;
        if ((module = LoadLibraryExW(path, NULL, LOAD_LIBRARY_AS_DATAFILE))) return module;
    }
    return NULL;
}

static HRESULT open_theme_v4(HMODULE module, LPCWSTR file, LPCWSTR color, LPCWSTR size, PTHEME_FILE *ret)
{
    const BYTE *vmap, *p, *end;
    WCHAR *colors, *sizes, *c, *s;
    const WCHAR *names[3];
    WCHAR variant[MAX_THEME_CLASS_NAME] = {0};
    PTHEME_FILE tf;
    DWORD len;
    int i;

    if (!(vmap = find_v4_resource(module, L"VMAP", L"VMAP", &len))) return HRESULT_FROM_WIN32(ERROR_BAD_FORMAT);
    end = vmap + len;
    colors = calloc(len + 2, sizeof(WCHAR));
    sizes = calloc(len + 2, sizeof(WCHAR));
    if (!colors || !sizes)
    {
        free(colors);
        free(sizes);
        return E_OUTOFMEMORY;
    }
    c = colors;
    s = sizes;
    for (p = vmap; p + 4 <= end;)
    {
        /* Each string: a count of characters with the terminator, the
         * characters, aligned to four bytes. */
        for (i = 0; i < 3 && p + 4 <= end; i++)
        {
            DWORD count = *(const DWORD *)p;
            names[i] = (const WCHAR *)(p + 4);
            if (!count || p + 4 + count * sizeof(WCHAR) > end) break;
            p += (4 + count * sizeof(WCHAR) + 3) & ~3;
        }
        if (i < 3) break;
        if ((!color || !lstrcmpiW(color, names[2])) && (!size || !lstrcmpiW(size, names[1])) && !variant[0])
            lstrcpynW(variant, names[0], ARRAY_SIZE(variant));
        lstrcpyW(c, names[2]);
        c += lstrlenW(c) + 1;
        lstrcpyW(s, names[1]);
        s += lstrlenW(s) + 1;
    }
    if (!variant[0])
    {
        TRACE("Requested color/size (%s/%s) not found in theme\n", debugstr_w(color), debugstr_w(size));
        free(colors);
        free(sizes);
        return E_PROP_ID_UNSUPPORTED;
    }
    tf = calloc(1, sizeof(*tf));
    tf->hTheme = module;
    GetFullPathNameW(file, MAX_PATH, tf->szThemeFile, NULL);
    tf->version = MSSTYLES_VERSION_V4;
    tf->pszAvailColors = colors;
    tf->pszAvailSizes = sizes;
    tf->pszSelectedColor = colors;
    tf->pszSelectedSize = sizes;
    for (c = colors, s = sizes; *c; c += lstrlenW(c) + 1, s += lstrlenW(s) + 1)
        if ((!color || !lstrcmpiW(color, c)) && (!size || !lstrcmpiW(size, s)))
        {
            tf->pszSelectedColor = c;
            tf->pszSelectedSize = s;
            break;
        }
    lstrcpyW(tf->variant, variant);
    tf->strings = load_v4_strings(tf->szThemeFile);
    tf->refcount = 1;
    TRACE("format 4 theme %s, variant %s, strings %p\n", debugstr_w(file), debugstr_w(variant), tf->strings);
    *ret = tf;
    return S_OK;
}

static const WCHAR *add_v4_text(PTHEME_FILE tf, const WCHAR *text)
{
    DWORD len = lstrlenW(text);
    struct v4_text *entry = malloc(offsetof(struct v4_text, text[len + 1]));

    if (!entry) return NULL;
    memcpy(entry->text, text, (len + 1) * sizeof(WCHAR));
    entry->next = tf->texts;
    tf->texts = entry;
    return entry->text;
}

/* The ini text of a record's value; FALSE for values this reader skips. */
static BOOL format_v4_value(PTHEME_FILE tf, const struct v4_record *rec, const BYTE *data, WCHAR *buffer, DWORD count)
{
    const int *v = (const int *)data;
    const WCHAR *name;
    int i, n;

    if (rec->resource)
    {
        if (rec->type == TMT_FILENAME)
        {
            swprintf(buffer, count, L"IMAGE#%d", rec->resource);
            return TRUE;
        }
        if (rec->type == TMT_DISKSTREAM) return FALSE;
        if (tf->strings && LoadStringW(tf->strings, rec->resource, buffer, count) > 0) return TRUE;
        return LoadStringW(tf->hTheme, rec->resource, buffer, count) > 0;
    }
    switch (rec->type)
    {
    case TMT_ENUM:
        if (rec->size < 4) return FALSE;
        if ((name = MSSTYLES_LookupEnumName(rec->id, v[0]))) lstrcpynW(buffer, name, count);
        else swprintf(buffer, count, L"%d", v[0]);
        return TRUE;
    case TMT_INT:
    case TMT_SIZE:
        if (rec->size < 4) return FALSE;
        swprintf(buffer, count, L"%d", v[0]);
        return TRUE;
    case TMT_BOOL:
        if (rec->size < 4) return FALSE;
        lstrcpynW(buffer, v[0] ? L"TRUE" : L"FALSE", count);
        return TRUE;
    case TMT_COLOR:
        if (rec->size < 4) return FALSE;
        swprintf(buffer, count, L"%d %d %d", data[0], data[1], data[2]);
        return TRUE;
    case TMT_MARGINS:
    case TMT_RECT:
        if (rec->size < 16) return FALSE;
        swprintf(buffer, count, L"%d, %d, %d, %d", v[0], v[1], v[2], v[3]);
        return TRUE;
    case TMT_POSITION:
        if (rec->size < 8) return FALSE;
        swprintf(buffer, count, L"%d, %d", v[0], v[1]);
        return TRUE;
    case TMT_STRING:
        lstrcpynW(buffer, (const WCHAR *)data, min(count, rec->size / sizeof(WCHAR) + 1));
        return TRUE;
    case TMT_INTLIST:
        if (rec->size < 4) return FALSE;
        n = min(v[0], (rec->size - 4) / 4);
        buffer[0] = 0;
        for (i = 0; i < n && lstrlenW(buffer) + 13 < count; i++)
            swprintf(buffer + lstrlenW(buffer), count - lstrlenW(buffer), i ? L", %d" : L"%d", v[i + 1]);
        return TRUE;
    }
    return FALSE;
}

static void MSSTYLES_ParseThemeV4(PTHEME_FILE tf, BOOL setMetrics)
{
    const BYTE *cmap, *variant, *bcmap, *p, *end;
    const WCHAR **names;
    struct PARSECOLORSTATE colorState;
    struct PARSENONCLIENTSTATE nonClientState;
    WCHAR app[MAX_THEME_APP_NAME], name[MAX_THEME_CLASS_NAME], text[512];
    DWORD len, size, count = 0, first, i;
    PTHEME_CLASS cls, globals;
    PTHEME_PARTSTATE ps;
    const WCHAR *value;

    if (!(cmap = find_v4_resource(tf->hTheme, L"CMAP", L"CMAP", &len)) ||
        !(variant = find_v4_resource(tf->hTheme, L"VARIANT", tf->variant, &size)))
    {
        ERR("Missing class map or variant %s\n", debugstr_w(tf->variant));
        return;
    }
    end = variant + size;
    /* Class names: strings padded with zeros; a class index counts the strings. */
    if (!(names = calloc(len / sizeof(WCHAR) + 1, sizeof(*names)))) return;
    for (i = 0; i < len / sizeof(WCHAR);)
    {
        const WCHAR *str = (const WCHAR *)cmap + i;
        if (!*str)
        {
            i++;
            continue;
        }
        names[count++] = str;
        i += wcsnlen(str, len / sizeof(WCHAR) - i) + 1;
    }

    parse_init_color(&colorState);
    parse_init_nonclient(&nonClientState);
    for (p = variant; p + sizeof(struct v4_record) <= end;)
    {
        const struct v4_record *rec = (const struct v4_record *)p;
        const BYTE *data = p + sizeof(*rec);

        p += sizeof(*rec);
        if (!rec->resource) p += (rec->size + 7) & ~7;
        if (p > end) break;
        if (rec->class < 0 || rec->class >= count) continue;
        if (!format_v4_value(tf, rec, data, text, ARRAY_SIZE(text))) continue;
        if (!(value = add_v4_text(tf, text))) break;

        if (!lstrcmpiW(names[rec->class], L"sysmetrics"))
        {
            if (rec->id >= TMT_FIRSTCOLOR && rec->id <= TMT_LASTCOLOR)
                parse_handle_color_property(&colorState, rec->id, value, lstrlenW(value));
            else if (setMetrics && rec->id == TMT_FLATMENUS)
                SystemParametersInfoW(SPI_SETFLATMENU, 0, (PVOID)(INT_PTR)(*value == 'T'), 0);
            else if (rec->id >= TMT_FIRSTFONT && rec->id <= TMT_LASTFONT)
                parse_handle_nonclient_font(&nonClientState, rec->id, value, lstrlenW(value));
            else if ((rec->id >= TMT_FIRSTSIZE && rec->id <= TMT_LASTSIZE) || rec->id == TMT_PADDEDBORDERWIDTH)
                parse_handle_nonclient_size(&nonClientState, rec->id, value, lstrlenW(value));
            MSSTYLES_AddMetric(tf, rec->type, rec->id, value, lstrlenW(value));
            continue;
        }
        if (!wcsncmp(names[rec->class], L"sizevariant.", 12) || !wcsncmp(names[rec->class], L"colorvariant.", 13) ||
            !lstrcmpiW(names[rec->class], L"documentation"))
            continue;
        parse_app_class_name(names[rec->class], app, name);
        cls = MSSTYLES_AddClass(tf, app, name);
        ps = MSSTYLES_AddPartState(cls, rec->part, rec->state);
        MSSTYLES_AddProperty(ps, rec->type, rec->id, value, lstrlenW(value), !lstrcmpiW(name, L"globals"));
    }
    if (setMetrics) parse_apply_color(&colorState);

    /* An application's class takes what it lacks from the class of the same
     * name, and every class from globals. */
    globals = MSSTYLES_FindClass(tf, NULL, L"globals");
    for (cls = tf->classes; cls; cls = cls->next)
    {
        if (cls == globals) continue;
        cls->overrides = *cls->szAppName ? MSSTYLES_FindClass(tf, NULL, cls->szClassName) : NULL;
        if (!cls->overrides) cls->overrides = globals;
    }

    /* A class takes what it lacks from its base class: BCMAP holds the base
     * of each class, as indexes counted from globals, or -1. */
    for (first = 0; first < count && lstrcmpiW(names[first], L"globals"); first++);
    if ((bcmap = find_v4_resource(tf->hTheme, L"BCMAP", L"BCMAP", &len)) && len >= sizeof(DWORD))
    {
        const INT *bases = (const INT *)bcmap + 1;
        DWORD total = min(*(const DWORD *)bcmap, len / sizeof(DWORD) - 1);

        for (i = 0; i < total && first + i < count; i++)
        {
            PTHEME_CLASS base, c;

            if (bases[i] < 0 || bases[i] == i || first + bases[i] >= count) continue;
            parse_app_class_name(names[first + i], app, name);
            cls = MSSTYLES_AddClass(tf, app, name);
            parse_app_class_name(names[first + bases[i]], app, name);
            base = MSSTYLES_AddClass(tf, app, name);
            if (!base->overrides && base != globals) base->overrides = globals;
            for (c = base; c && c != cls; c = c->overrides);
            if (!c) cls->overrides = base;
        }
    }
    free(names);
    if (!tf->classes) ERR("Failed to parse format 4 theme\n");
    if (setMetrics)
    {
        caption_button_widths(&nonClientState);
        parse_apply_nonclient(&nonClientState);
    }
}

extern HRESULT WINAPI WICCreateImagingFactory_Proxy(UINT version, IWICImagingFactory **factory);

/* A PNG image of a format 4 theme ("IMAGE#<id>") as a 32 bpp DIB section. */
static HBITMAP load_png_image(HMODULE module, LPCWSTR name)
{
    IWICImagingFactory *factory = NULL;
    IWICStream *stream = NULL;
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICBitmapSource *source = NULL;
    BITMAPINFO info = {{sizeof(info.bmiHeader)}};
    HBITMAP bitmap = NULL;
    const void *data;
    void *bits;
    UINT width, height;
    DWORD size;
    int id;

    if (wcsncmp(name, L"IMAGE#", 6) || !(id = wcstol(name + 6, NULL, 10))) return NULL;
    if (!(data = find_v4_resource(module, L"IMAGE", MAKEINTRESOURCEW(id), &size))) return NULL;
    if (FAILED(WICCreateImagingFactory_Proxy(WINCODEC_SDK_VERSION, &factory))) return NULL;
    if (SUCCEEDED(IWICImagingFactory_CreateStream(factory, &stream)) &&
        SUCCEEDED(IWICStream_InitializeFromMemory(stream, (BYTE *)data, size)) &&
        SUCCEEDED(IWICImagingFactory_CreateDecoderFromStream(factory, (IStream *)stream, NULL,
                                                             WICDecodeMetadataCacheOnDemand, &decoder)) &&
        SUCCEEDED(IWICBitmapDecoder_GetFrame(decoder, 0, &frame)) &&
        SUCCEEDED(WICConvertBitmapSource(&GUID_WICPixelFormat32bppBGRA, (IWICBitmapSource *)frame, &source)) &&
        SUCCEEDED(IWICBitmapSource_GetSize(source, &width, &height)))
    {
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -(int)height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        if ((bitmap = CreateDIBSection(NULL, &info, DIB_RGB_COLORS, &bits, NULL, 0)) &&
            FAILED(IWICBitmapSource_CopyPixels(source, NULL, width * 4, width * height * 4, bits)))
        {
            DeleteObject(bitmap);
            bitmap = NULL;
        }
    }
    if (source) IWICBitmapSource_Release(source);
    if (frame) IWICBitmapFrameDecode_Release(frame);
    if (decoder) IWICBitmapDecoder_Release(decoder);
    if (stream) IWICStream_Release(stream);
    IWICImagingFactory_Release(factory);
    if (!bitmap) WARN("Failed to load image %s\n", debugstr_w(name));
    return bitmap;
}
