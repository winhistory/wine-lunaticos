/*
 * Desktop window class.
 *
 * Copyright 1994 Alexandre Julliard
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

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winnls.h"
#include "controls.h"
#include "wine/win4wine.h"

static HBRUSH hbrushPattern;
static HBITMAP hbitmapWallPaper;
static SIZE bitmapSize;
static BOOL fTileWallPaper;
static int scaled_wallpaper;
static WCHAR loaded_wallpaper[MAX_PATH];
static LONG loaded_wallpaper_serial;


/***********************************************************************
 *           DESKTOP_LoadBitmap
 */
static HBITMAP DESKTOP_LoadBitmap( const WCHAR *filename )
{
    HBITMAP hbitmap;

    if (!filename[0]) return 0;
    hbitmap = LoadImageW( 0, filename, IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION | LR_LOADFROMFILE );
    if (!hbitmap)
    {
        WCHAR buffer[MAX_PATH];
        UINT len = GetWindowsDirectoryW( buffer, MAX_PATH - 2 );
        if (buffer[len - 1] != '\\') buffer[len++] = '\\';
        lstrcpynW( buffer + len, filename, MAX_PATH - len );
        hbitmap = LoadImageW( 0, buffer, IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION | LR_LOADFROMFILE );
    }
    return hbitmap;
}

/***********************************************************************
 *           init_wallpaper
 */
static void init_wallpaper( const WCHAR *wallpaper )
{
    HBITMAP hbitmap = DESKTOP_LoadBitmap( wallpaper );

    if (hbitmapWallPaper) DeleteObject( hbitmapWallPaper );
    hbitmapWallPaper = hbitmap;
    if (hbitmap)
    {
	BITMAP bmp;
	GetObjectA( hbitmap, sizeof(bmp), &bmp );
	bitmapSize.cx = (bmp.bmWidth != 0) ? bmp.bmWidth : 1;
	bitmapSize.cy = (bmp.bmHeight != 0) ? bmp.bmHeight : 1;
        fTileWallPaper = GetProfileIntA( "desktop", "TileWallPaper", 0 );
        /* WallpaperStyle 2 stretches the picture over the whole desktop,
         * XP's setting for its default wallpaper; 6 fits it in and 10 fills
         * the desktop with it, cropped (ReactOS's default). */
        scaled_wallpaper = 0;
        if (win4wine_external_shell() && !fTileWallPaper)
        {
            int style = GetProfileIntA( "desktop", "WallpaperStyle", 0 );
            if (style == 2 || style == 6 || style == 10) scaled_wallpaper = style;
        }
    }
    lstrcpynW( loaded_wallpaper, wallpaper, MAX_PATH );
}

/***********************************************************************
 *           DesktopWndProcA
 */
LRESULT WINAPI DesktopWndProcA( HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam )
{
    switch (message)
    {
    case WM_NCCREATE:
    case WM_NCCALCSIZE:
    case WM_PARENTNOTIFY:
    case WM_DISPLAYCHANGE:
        return NtUserMessageCall( hwnd, message, wParam, lParam, 0, NtUserDesktopWindowProc, TRUE );

    default:
        if (message < WM_USER)
            return DefWindowProcA( hwnd, message, wParam, lParam );
        return NtUserMessageCall( hwnd, message, wParam, lParam, 0, NtUserDesktopWindowProc, TRUE );
    }
}

/***********************************************************************
 *           DesktopWndProcW
 */
LRESULT WINAPI DesktopWndProcW( HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam )
{
    switch (message)
    {
    case WM_NCCREATE:
    case WM_NCCALCSIZE:
    case WM_PARENTNOTIFY:
    case WM_DISPLAYCHANGE:
        return NtUserMessageCall( hwnd, message, wParam, lParam, 0, NtUserDesktopWindowProc, FALSE );

    default:
        if (message < WM_USER)
            return DefWindowProcW( hwnd, message, wParam, lParam );
        return NtUserMessageCall( hwnd, message, wParam, lParam, 0, NtUserDesktopWindowProc, FALSE );
    }
}

/* The XP shell paints its desktop in its own process, where the desktop
 * thread's wallpaper bitmap is not loaded. */
static void load_shell_wallpaper(void)
{
    WCHAR wallpaper[MAX_PATH];
    LONG serial;

    if (!win4wine_external_shell()) return;
    /* A new WallpaperStyle comes with the same picture: win32u's serial
     * says that the wallpaper was set again (0153). */
    serial = NtUserCallNoParam( NtUserCallNoParam_GetDeskWallpaperSerial );
    if (SystemParametersInfoW( SPI_GETDESKWALLPAPER, MAX_PATH, wallpaper, 0 ) &&
        (wcscmp( wallpaper, loaded_wallpaper ) || serial != loaded_wallpaper_serial))
    {
        init_wallpaper( wallpaper );
        loaded_wallpaper_serial = serial;
    }
}

/***********************************************************************
 *           paint_desktop_area
 *
 * Paint the desktop's pattern and wallpaper fitted to AREA (in HDC's
 * coordinates): the desktop, or one monitor of it (PaintMonitor).
 */
BOOL paint_desktop_area( HDC hdc, const RECT *area )
{
    HWND hwnd = GetDesktopWindow();

    /* check for an owning thread; otherwise don't paint anything (non-desktop mode) */
    if (GetWindowThreadProcessId( hwnd, NULL ))
    {
        RECT rect = *area;
        int width = rect.right - rect.left, height = rect.bottom - rect.top;

        load_shell_wallpaper();

        /* Paint desktop pattern (only if wall paper does not cover everything) */

        if (!hbitmapWallPaper || scaled_wallpaper == 6 ||
            (!fTileWallPaper && !scaled_wallpaper &&
             ((bitmapSize.cx < width) || (bitmapSize.cy < height))))
        {
            HBRUSH brush = hbrushPattern;
            /* The desktop window's class brush is its own process's: the XP shell
             * paints with the desktop color of its own. */
            if (!brush && win4wine_external_shell()) brush = GetSysColorBrush( COLOR_BACKGROUND );
            if (!brush) brush = (HBRUSH)GetClassLongPtrW( hwnd, GCLP_HBRBACKGROUND );
            /* Set colors in case pattern is a monochrome bitmap */
            SetBkColor( hdc, RGB(0,0,0) );
            SetTextColor( hdc, GetSysColor(COLOR_BACKGROUND) );
            FillRect( hdc, &rect, brush );
        }

        /* Paint wall paper */

        if (hbitmapWallPaper)
        {
            INT x, y;
            HDC hMemDC = CreateCompatibleDC( hdc );

            SelectObject( hMemDC, hbitmapWallPaper );

            if (scaled_wallpaper)
            {
                int mode = SetStretchBltMode( hdc, HALFTONE );
                int dst_x = 0, dst_y = 0, dst_cx = width, dst_cy = height;
                int src_x = 0, src_y = 0, src_cx = bitmapSize.cx, src_cy = bitmapSize.cy;
                POINT origin;
                if (scaled_wallpaper != 2 && width && height)
                {
                    /* Scale by the width when the desktop is relatively wider,
                     * for fill, or narrower, for fit (as ReactOS does). */
                    BOOL wider = (LONGLONG)width * bitmapSize.cy > (LONGLONG)height * bitmapSize.cx;
                    BOOL by_width = (scaled_wallpaper == 10) == wider;
                    int num = by_width ? width : height, den = by_width ? bitmapSize.cx : bitmapSize.cy;
                    int scaled_cx = MulDiv( bitmapSize.cx, num, den ), scaled_cy = MulDiv( bitmapSize.cy, num, den );
                    if (scaled_wallpaper == 6)
                    {
                        dst_x = (width - scaled_cx) / 2;
                        dst_y = (height - scaled_cy) / 2;
                        dst_cx = scaled_cx;
                        dst_cy = scaled_cy;
                    }
                    else
                    {
                        src_x = (scaled_cx - width) * bitmapSize.cx / (2 * scaled_cx);
                        src_y = (scaled_cy - height) * bitmapSize.cy / (2 * scaled_cy);
                        src_cx = width * bitmapSize.cx / scaled_cx;
                        src_cy = height * bitmapSize.cy / scaled_cy;
                    }
                }
                SetBrushOrgEx( hdc, 0, 0, &origin );
                StretchBlt( hdc, rect.left + dst_x, rect.top + dst_y, dst_cx, dst_cy,
                            hMemDC, src_x, src_y, src_cx, src_cy, SRCCOPY );
                SetBrushOrgEx( hdc, origin.x, origin.y, NULL );
                SetStretchBltMode( hdc, mode );
            }
            else if (fTileWallPaper)
            {
                for (y = 0; y < height; y += bitmapSize.cy)
                    for (x = 0; x < width; x += bitmapSize.cx)
                        BitBlt( hdc, rect.left + x, rect.top + y, bitmapSize.cx, bitmapSize.cy, hMemDC, 0, 0, SRCCOPY );
            }
            else
            {
                x = (width - bitmapSize.cx) / 2;
                y = (height - bitmapSize.cy) / 2;
                if (x < 0) x = 0;
                if (y < 0) y = 0;
                BitBlt( hdc, rect.left + x, rect.top + y, bitmapSize.cx, bitmapSize.cy, hMemDC, 0, 0, SRCCOPY );
            }
            DeleteDC( hMemDC );
        }
    }
    return TRUE;
}

static BOOL CALLBACK paint_monitor_proc( HMONITOR monitor, HDC unused, RECT *rect, LPARAM hdc )
{
    RECT area = *rect;
    int saved = SaveDC( (HDC)hdc );

    /* the desktop's coordinates start at the virtual screen's corner */
    OffsetRect( &area, -GetSystemMetrics( SM_XVIRTUALSCREEN ), -GetSystemMetrics( SM_YVIRTUALSCREEN ) );
    IntersectClipRect( (HDC)hdc, area.left, area.top, area.right, area.bottom );
    paint_desktop_area( (HDC)hdc, &area );
    RestoreDC( (HDC)hdc, saved );
    return TRUE;
}

/***********************************************************************
 *           PaintDesktop   (USER32.@)
 *
 */
BOOL WINAPI PaintDesktop(HDC hdc)
{
    RECT rect;

    GetClientRect( GetDesktopWindow(), &rect );
    /* win4wine: as Windows does with more than one monitor, the shell's
     * desktop has a centered, stretched or fitted wallpaper on each
     * monitor; a tiled one goes on across them. */
    load_shell_wallpaper();
    if (win4wine_external_shell() && !(hbitmapWallPaper && fTileWallPaper && !scaled_wallpaper) &&
        GetSystemMetrics( SM_CMONITORS ) > 1)
        return NtUserEnumDisplayMonitors( NULL, NULL, paint_monitor_proc, (LPARAM)hdc );
    return paint_desktop_area( hdc, &rect );
}

/***********************************************************************
 *           SetDeskWallpaper   (USER32.@)
 */
BOOL WINAPI SetDeskWallpaper( const char *filename )
{
    return SystemParametersInfoA( SPI_SETDESKWALLPAPER, MAX_PATH, (void *)filename, SPIF_UPDATEINIFILE );
}

/***********************************************************************
 *           update_wallpaper
 */
BOOL update_wallpaper( const WCHAR *wallpaper, const WCHAR *pattern )
{
    int pat[8];

    if (hbrushPattern) DeleteObject( hbrushPattern );
    hbrushPattern = 0;
    memset( pat, 0, sizeof(pat) );
    if (pattern)
    {
        char buffer[64];
        WideCharToMultiByte( CP_ACP, 0, pattern, -1, buffer, sizeof(buffer), NULL, NULL );
        if (sscanf( buffer, " %d %d %d %d %d %d %d %d",
                    &pat[0], &pat[1], &pat[2], &pat[3],
                    &pat[4], &pat[5], &pat[6], &pat[7] ))
        {
            WORD ptrn[8];
            HBITMAP hbitmap;
            int i;

            for (i = 0; i < 8; i++) ptrn[i] = pat[i] & 0xffff;
            hbitmap = CreateBitmap( 8, 8, 1, 1, ptrn );
            hbrushPattern = CreatePatternBrush( hbitmap );
            DeleteObject( hbitmap );
        }
    }
    init_wallpaper( wallpaper );
    NtUserRedrawWindow( GetDesktopWindow(), 0, 0, RDW_INVALIDATE | RDW_ERASE | RDW_NOCHILDREN );
    return TRUE;
}
