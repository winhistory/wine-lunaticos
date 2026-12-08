/*
 *   Start a control panel applet or open the control panel window
 *
 *   Copyright (C) 1998 by Marcel Baur <mbaur@g26.ethz.ch>
 *   Copyright 2010 Detlef Riekenberg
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

#define WIN32_LEAN_AND_MEAN

#include <stdio.h>
#include <string.h>
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include "wine/win4wine.h"


extern void WINAPI Control_RunDLLW(HWND hWnd, HINSTANCE hInst, LPCWSTR cmd, DWORD nCmdShow);

/* In the XP shell's session an applet runs as the shell runs it from the
 * desktop and Control Panel: "C:\windows\rundll32.exe
 * C:\windows\system32\shell32.dll,Control_RunDLL APPLET", which is XP's
 * 32-bit shell32 with XP's comctl32 beside it (0149), so that "control
 * desk.cpl" opens XP's Display Properties and not Wine's 64-bit desk.cpl.
 * XP's control.exe hands its applets to rundll32 too. FALSE when there is no
 * such rundll32. */
static BOOL launch_in_shell(LPCWSTR what)
{
    static const WCHAR rundll32[] = L"\\rundll32.exe";
    WCHAR path[MAX_PATH], shell32[MAX_PATH], *cmdline;
    STARTUPINFOW startup = { sizeof(startup) };
    PROCESS_INFORMATION process;
    UINT length;
    BOOL ok;

    if (win4wine_shell() != WIN4WINE_SHELL_XP) return FALSE;
    length = GetWindowsDirectoryW(path, ARRAY_SIZE(path));
    if (!length || length + ARRAY_SIZE(rundll32) > ARRAY_SIZE(path)) return FALSE;
    lstrcatW(path, rundll32);
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return FALSE;
    length = GetSystemDirectoryW(shell32, ARRAY_SIZE(shell32));
    if (!length || length + 12 > ARRAY_SIZE(shell32)) return FALSE;
    lstrcatW(shell32, L"\\shell32.dll");
    if (!(cmdline = HeapAlloc(GetProcessHeap(), 0, (lstrlenW(path) + lstrlenW(shell32) + lstrlenW(what) + 32) * sizeof(WCHAR))))
        return FALSE;
    wsprintfW(cmdline, L"\"%s\" %s,Control_RunDLL %s", path, shell32, what);
    ok = CreateProcessW(path, cmdline, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &process);
    HeapFree(GetProcessHeap(), 0, cmdline);
    if (!ok) return FALSE;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return TRUE;
}

static void launch(LPCWSTR what)
{
  if (*what && launch_in_shell(what)) ExitProcess(0);
  Control_RunDLLW(GetDesktopWindow(), 0, what, SW_SHOW);
  ExitProcess(0);
}

/* XP's "control userpasswords2" runs netplwiz.dll's UsersRunDll in rundll32.
 * XP's netplwiz.dll is 32-bit, so a 64-bit control.exe starts the 32-bit
 * rundll32 too. */
static void launch_user_accounts(void)
{
    static const WCHAR rundll32[] = L"\\rundll32.exe";
    WCHAR path[MAX_PATH], cmdline[MAX_PATH + 40];
    STARTUPINFOW startup = { sizeof(startup) };
    PROCESS_INFORMATION process;
    UINT length = GetSystemWow64DirectoryW(path, ARRAY_SIZE(path));

    if (!length) length = GetSystemDirectoryW(path, ARRAY_SIZE(path));
    if (!length || length + ARRAY_SIZE(rundll32) > ARRAY_SIZE(path)) ExitProcess(1);
    lstrcatW(path, rundll32);
    wsprintfW(cmdline, L"\"%s\" netplwiz.dll,UsersRunDll", path);
    if (!CreateProcessW(path, cmdline, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &process)) ExitProcess(1);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    ExitProcess(0);
}

/* In the XP and ReactOS shells' sessions, "control" alone and "control
 * printers" open Control Panel and its Printers folder (Printers and Faxes)
 * in the shell, as on XP: explorer.exe hands folders to the shell's own
 * explorer (WIN4WINE_FOLDER_SHELL). */
static BOOL shell_folders(void)
{
    return win4wine_shell() == WIN4WINE_SHELL_XP || win4wine_shell() == WIN4WINE_SHELL_REACTOS;
}

static void launch_folder(const WCHAR *folder)
{
    ExitProcess((INT_PTR)ShellExecuteW(NULL, NULL, L"explorer.exe", folder, NULL, SW_SHOWNORMAL) > 32 ? 0 : 1);
}

#define CONTROL_PANEL L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}\\::{21EC2020-3AEA-1069-A2DD-08002B30309D}"

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR lpszCmdLine, INT nCmdShow)
{
    InitCommonControls();

    /* no parameters - pop up whole "Control Panel" by default */
    if (!*lpszCmdLine) {
        if (shell_folders()) launch_folder(CONTROL_PANEL);
        launch(lpszCmdLine);
    }

    if (win4wine_external_shell() && !lstrcmpiW(lpszCmdLine, L"USERPASSWORDS2"))
        launch_user_accounts();

    /* check for optional parameter */
    if (!lstrcmpiW(lpszCmdLine, L"COLOR"))
        launch(L"desk.cpl,,2");
    if (!lstrcmpiW(lpszCmdLine, L"DATE/TIME"))
        launch(L"timedate.cpl");
    if (!lstrcmpiW(lpszCmdLine, L"DESKTOP"))
        launch(L"desk.cpl");
    if (!lstrcmpiW(lpszCmdLine, L"INTERNATIONAL"))
        launch(L"intl.cpl");
    if (!lstrcmpiW(lpszCmdLine, L"KEYBOARD"))
        launch(L"main.cpl @1");
    if (!lstrcmpiW(lpszCmdLine, L"MOUSE"))
        launch(L"main.cpl");
    if (!lstrcmpiW(lpszCmdLine, L"PORTS"))
        launch(L"sysdm.cpl,,1");
    if (!lstrcmpiW(lpszCmdLine, L"PRINTERS"))
    {
        if (shell_folders()) launch_folder(CONTROL_PANEL L"\\::{2227A280-3AEA-1069-A2DE-08002B30309D}");
        launch(L"main.cpl @2");
    }

    /* try to launch if a .cpl file is given directly */
    launch(lpszCmdLine);
    return 0;
}
