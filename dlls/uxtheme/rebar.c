/*
 * Native external taskbar ReBar theming using its public band geometry.
 *
 * Copyright 2026 Win4Wine contributors
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <stdarg.h>
#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winuser.h"
#include "commctrl.h"
#include "uxthemedll.h"
#include "vssym32.h"
#include "wine/win4wine.h"

static const WCHAR rebar_property[] = L"Win4WineThemedRebar";
struct external_rebar { WNDPROC original; BOOL enabled; };

/* Only the task band's trailing unused client area is background. Public
 * child geometry preserves its pixels, the native header and chevron bands. */
static void rebar_paint_task_tail(HWND hwnd, HDC dc, BOOL vertical)
{
    REBARBANDINFOW info;
    RECT band, child, tail;
    WCHAR name[64];
    int i, count = SendMessageW(hwnd, RB_GETBANDCOUNT, 0, 0);
    for (i = 0; i < count && i < 256; ++i)
    {
        memset(&info, 0, sizeof(info));
        info.cbSize = REBARBANDINFOW_V6_SIZE;
        info.fMask = RBBIM_STYLE | RBBIM_CHILD | RBBIM_HEADERSIZE;
        if (!SendMessageW(hwnd, RB_GETBANDINFOW, i, (LPARAM)&info) ||
            (info.fStyle & (RBBS_HIDDEN | RBBS_USECHEVRON | RBBS_CHILDEDGE)) ||
            !(info.fStyle & RBBS_HIDETITLE) || GetParent(info.hwndChild) != hwnd ||
            !GetClassNameW(info.hwndChild, name, ARRAY_SIZE(name)) ||
            lstrcmpiW(name, L"MSTaskSwWClass") ||
            !SendMessageW(hwnd, RB_GETRECT, i, (LPARAM)&band) ||
            !GetWindowRect(info.hwndChild, &child)) continue;
        MapWindowPoints(NULL, hwnd, (POINT *)&child, 2);
        if (vertical)
        {
            if (child.left > band.left || child.right < band.right) continue;
            tail = band;
            tail.top = max(child.bottom, band.top + info.cxHeader);
        }
        else
        {
            if (child.top > band.top || child.bottom < band.bottom) continue;
            tail = band;
            tail.left = max(child.right, band.left + info.cxHeader);
        }
        if (!IsRectEmpty(&tail)) DrawThemeParentBackground(hwnd, dc, &tail);
    }
}

static void rebar_paint(HWND hwnd, HDC dc)
{
    HTHEME theme;
    RECT band, header, grip, client;
    REBARBANDINFOW info;
    SIZE size;
    int i, count, saved, part;
    BOOL vertical = GetWindowLongW(hwnd, GWL_STYLE) & CCS_VERT;

    if (!IsThemeActive()) return;
    theme = OpenThemeDataForDpi(NULL, L"Taskbar::Rebar", GetDpiForWindow(hwnd));
    if (!theme) return;
    part = vertical ? RP_GRIPPERVERT : RP_GRIPPER;
    saved = SaveDC(dc);
    if (!saved) { CloseThemeData(theme); return; }
    GetClientRect(hwnd, &client);
    IntersectClipRect(dc, client.left, client.top, client.right, client.bottom);
    rebar_paint_task_tail(hwnd, dc, vertical);
    if (FAILED(GetThemePartSize(theme, dc, part, 0, NULL, TS_TRUE, &size))) goto done;
    count = SendMessageW(hwnd, RB_GETBANDCOUNT, 0, 0);
    for (i = 0; i < count; ++i)
    {
        memset(&info, 0, sizeof(info));
        info.cbSize = REBARBANDINFOW_V6_SIZE;
        info.fMask = RBBIM_STYLE | RBBIM_HEADERSIZE;
        if (!SendMessageW(hwnd, RB_GETBANDINFOW, i, (LPARAM)&info) ||
            (info.fStyle & (RBBS_HIDDEN | RBBS_NOGRIPPER | RBBS_FIXEDSIZE)) ||
            !(info.fStyle & RBBS_HIDETITLE) ||
            (!(info.fStyle & RBBS_GRIPPERALWAYS) && count < 2) || !info.cxHeader ||
            !SendMessageW(hwnd, RB_GETRECT, i, (LPARAM)&band)) continue;
        header = band;
        if (vertical) header.bottom = min(header.bottom, header.top + info.cxHeader);
        else header.right = min(header.right, header.left + info.cxHeader);
        /* Erase only the native gripper header; child/title/chevron rendering
         * and all native hit regions and dragging remain unchanged. */
        DrawThemeParentBackground(hwnd, dc, &header);
        /* Native bands anchor the gripper at the header origin. The theme
         * supplies its cross-axis thickness, spacing and long-axis tiling. */
        grip = header;
        if (vertical) grip.bottom = grip.top + size.cy;
        else grip.right = grip.left + size.cx;
        DrawThemeBackground(theme, dc, part, 0, &grip, &header);
    }
done:
    RestoreDC(dc, saved);
    CloseThemeData(theme);
}

static LRESULT CALLBACK external_rebar_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    struct external_rebar *rebar = (void *)GetPropW(hwnd, rebar_property);
    WNDPROC original = rebar->original;
    LRESULT result;
    if (msg == WM_NCDESTROY)
    {
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)original);
        RemovePropW(hwnd, rebar_property);
        HeapFree(GetProcessHeap(), 0, rebar);
        return CallWindowProcW(original, hwnd, msg, wp, lp);
    }
    result = CallWindowProcW(original, hwnd, msg, wp, lp);
    if (GetPropW(hwnd, rebar_property) == (HANDLE)rebar && rebar->enabled &&
        (msg == WM_PAINT || msg == WM_PRINTCLIENT))
    {
        HDC dc = msg == WM_PAINT ? GetDC(hwnd) : (HDC)wp;
        if (dc) rebar_paint(hwnd, dc);
        if (msg == WM_PAINT && dc) ReleaseDC(hwnd, dc);
    }
    return result;
}

void UXTHEME_InstallExternalRebar(HWND hwnd, const WCHAR *app, const WCHAR *classes)
{
    struct external_rebar *rebar;
    WCHAR name[64];
    DWORD process;
    BOOL enabled = app && !lstrcmpiW(app, L"Taskbar") && !classes;
    GetWindowThreadProcessId(hwnd, &process);
    if (process != GetCurrentProcessId()) return;
    if ((rebar = (void *)GetPropW(hwnd, rebar_property)))
    { rebar->enabled = enabled; return; }
    if (!enabled || !win4wine_external_shell() ||
        !GetClassNameW(hwnd, name, ARRAY_SIZE(name)) || lstrcmpiW(name, L"ReBarWindow32") ||
        !GetClassNameW(GetParent(hwnd), name, ARRAY_SIZE(name)) || lstrcmpiW(name, L"Shell_TrayWnd")) return;
    rebar = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*rebar));
    if (!rebar) return;
    rebar->enabled = TRUE;
    rebar->original = (WNDPROC)GetWindowLongPtrW(hwnd, GWLP_WNDPROC);
    if (!SetPropW(hwnd, rebar_property, (HANDLE)rebar))
    { HeapFree(GetProcessHeap(), 0, rebar); return; }
    SetLastError(0);
    if (!SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)external_rebar_proc) && GetLastError())
    { RemovePropW(hwnd, rebar_property); HeapFree(GetProcessHeap(), 0, rebar); }
}
