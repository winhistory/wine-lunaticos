/*
 * Copyright 2011 André Hentschel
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
#include "windef.h"
#include "winbase.h"
#include "winreg.h"
#include <appcompatapi.h>

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(apphelp);

/* FIXME: don't know where to place that enum */
typedef enum _PATH_TYPE {
    DOS_PATH,
    NT_PATH
} PATH_TYPE;

/* FIXME: don't know where to place that typedef */
typedef HANDLE PDB;
typedef HANDLE HSDB;
typedef DWORD TAGID;

/* FIXME: don't know where to place that define */
#define TAGID_NULL 0x0

BOOL WINAPI ApphelpCheckInstallShieldPackage( void* ptr, LPCWSTR path )
{
    FIXME("stub: %p %s\n", ptr, debugstr_w(path));
    return TRUE;
}

/* XP's shell32 asks this before it runs a program from Explorer; there is no
 * application compatibility database here, so every program may run. */
BOOL WINAPI ApphelpCheckExe( LPCWSTR path, BOOL apphelp, BOOL shim, BOOL use_module )
{
    TRACE("(%s, %d, %d, %d)\n", debugstr_w(path), apphelp, shim, use_module);
    return TRUE;
}

BOOL WINAPI ApphelpCheckMsiPackage( void* ptr, LPCWSTR path )
{
    FIXME("stub: %p %s\n", ptr, debugstr_w(path));
    return TRUE;
}

PDB WINAPI SdbCreateDatabase( LPCWSTR path, PATH_TYPE type )
{
    FIXME("stub: %s %u\n", debugstr_w(path), type);
    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return NULL;
}

BOOL WINAPI ApphelpCheckShellObject( REFCLSID clsid, BOOL shim, ULONGLONG *flags )
{
    TRACE("(%s, %d, %p)\n", debugstr_guid(clsid), shim, flags);
    if (flags) *flags = 0;
    return TRUE;
}

BOOL WINAPI ShimFlushCache( HWND hwnd, HINSTANCE instance, LPCSTR cmdline, int cmd )
{
    FIXME("stub: %p %p %s %u\n", hwnd, instance, debugstr_a(cmdline), cmd);
    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return TRUE;
}

HSDB WINAPI SdbInitDatabase(DWORD flags, LPCWSTR path)
{
    FIXME("stub: %08lx %s\n", flags, debugstr_w(path));
    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return NULL;
}

PDB WINAPI SdbOpenDatabase(LPCWSTR path, PATH_TYPE type)
{
    FIXME("stub: %s %08x\n", debugstr_w(path), type);
    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return NULL;
}

TAGID WINAPI SdbGetFirstChild(PDB pdb, TAGID parent)
{
    FIXME("stub: %p %ld\n", pdb, parent);
    return TAGID_NULL;
}

void WINAPI SdbCloseDatabase(PDB pdb)
{
    FIXME("stub: %p\n", pdb);
}

void WINAPI SdbGetAppPatchDir(HSDB hsdb, WCHAR *path, DWORD size)
{
    FIXME("stub: %p %p %ld\n", hsdb, path, size);
    if (size && path) *path = 0;
}

BOOL WINAPI SetPermLayerState( PCWSTR path, PCWSTR layers, DWORD flags, BOOL machine, BOOL state)
{
    FIXME("stub: %s %s %ld %d %d\n", debugstr_w(path), debugstr_w(layers), flags, machine, state);
    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return TRUE;
}

#define LAYER_USER     1
#define LAYER_MACHINE  2

static const WCHAR layers_key[] = L"Software\\Microsoft\\Windows NT\\CurrentVersion\\AppCompatFlags\\Layers";

/* The value that holds a program's layers is named by its full, long path. The
 * file must exist, except on the network, where the path is taken as it is. */
static WCHAR *get_layers_path( const WCHAR *path )
{
    BOOL unc = path[0] == '\\' && path[1] == '\\';
    DWORD len = unc ? lstrlenW( path ) + 1 : GetLongPathNameW( path, NULL, 0 );
    WCHAR *ret;

    if (!len || !(ret = HeapAlloc( GetProcessHeap(), 0, len * sizeof(WCHAR) ))) return NULL;
    if (unc) lstrcpyW( ret, path );
    else GetLongPathNameW( path, ret, len );
    return ret;
}

static WCHAR *read_layers( const WCHAR *path, BOOL machine )
{
    WCHAR *ret = NULL;
    DWORD size;
    HKEY key;

    if (RegOpenKeyExW( machine ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER, layers_key, 0,
                       KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key )) return NULL;
    if (!RegGetValueW( key, NULL, path, RRF_RT_REG_SZ, NULL, NULL, &size ) &&
        (ret = HeapAlloc( GetProcessHeap(), 0, size )) &&
        RegGetValueW( key, NULL, path, RRF_RT_REG_SZ, NULL, ret, &size ))
    {
        HeapFree( GetProcessHeap(), 0, ret );
        ret = NULL;
    }
    RegCloseKey( key );
    return ret;
}

/***********************************************************************
 *              GetPermLayers (APPHELP.@)
 *
 * The compatibility layers kept for a program, with spaces between them: the
 * machine's, then the user's. SIZE is in bytes, with the terminating null.
 */
BOOL WINAPI GetPermLayers( const WCHAR *path, WCHAR *layers, DWORD *size, DWORD flags )
{
    WCHAR *name, *machine = NULL, *user = NULL;
    DWORD needed = 0, room;
    BOOL ret = FALSE;

    TRACE( "%s %p %p %#lx\n", debugstr_w(path), layers, size, flags );

    if (!path || !size) return FALSE;
    room = *size;
    *size = 0;
    if (!(name = get_layers_path( path ))) return FALSE;
    if (flags & LAYER_MACHINE) machine = read_layers( name, TRUE );
    if (flags & LAYER_USER) user = read_layers( name, FALSE );
    HeapFree( GetProcessHeap(), 0, name );

    if (machine) needed += (lstrlenW( machine ) + 1) * sizeof(WCHAR);
    if (user) needed += (lstrlenW( user ) + 1) * sizeof(WCHAR);
    *size = needed;
    if (needed && needed <= room && layers)
    {
        layers[0] = 0;
        if (machine) lstrcpyW( layers, machine );
        if (machine && user) lstrcatW( layers, L" " );
        if (user) lstrcatW( layers, user );
        ret = TRUE;
    }
    HeapFree( GetProcessHeap(), 0, machine );
    HeapFree( GetProcessHeap(), 0, user );
    return ret;
}

/***********************************************************************
 *              SetPermLayers (APPHELP.@)
 *
 * Keep LAYERS for a program, as they are; an empty string removes them.
 */
BOOL WINAPI SetPermLayers( const WCHAR *path, const WCHAR *layers, BOOL machine )
{
    HKEY key, root = machine ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
    LSTATUS status;
    WCHAR *name;

    TRACE( "%s %s %d\n", debugstr_w(path), debugstr_w(layers), machine );

    if (!path || !layers) return FALSE;
    if (!(name = get_layers_path( path ))) return FALSE;

    if (layers[0])
    {
        if (!(status = RegCreateKeyExW( root, layers_key, 0, NULL, 0, KEY_SET_VALUE | KEY_WOW64_64KEY,
                                        NULL, &key, NULL )))
        {
            status = RegSetValueExW( key, name, 0, REG_SZ, (const BYTE *)layers,
                                     (lstrlenW( layers ) + 1) * sizeof(WCHAR) );
            RegCloseKey( key );
        }
    }
    else if (!(status = RegOpenKeyExW( root, layers_key, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, &key )))
    {
        status = RegDeleteValueW( key, name );
        RegCloseKey( key );
    }
    if (!layers[0] && status == ERROR_FILE_NOT_FOUND) status = ERROR_SUCCESS;
    HeapFree( GetProcessHeap(), 0, name );
    if (status) SetLastError( status );
    return !status;
}

/***********************************************************************
 *              SdbGetPermLayerKeys (APPHELP.@)
 */
BOOL WINAPI SdbGetPermLayerKeys( const WCHAR *path, WCHAR *layers, DWORD *size, DWORD flags )
{
    return GetPermLayers( path, layers, size, flags );
}

/***********************************************************************
 *              SdbSetPermLayerKeys (APPHELP.@)
 *
 * As SetPermLayers, but NULL removes the layers too.
 */
BOOL WINAPI SdbSetPermLayerKeys( const WCHAR *path, const WCHAR *layers, BOOL machine )
{
    return SetPermLayers( path, layers ? layers : L"", machine );
}

/***********************************************************************
 *              AllowPermLayer (APPHELP.@)
 *
 * Whether compatibility layers may apply to the file PATH: not on a network
 * path or a remote drive (as ReactOS's apphelp decides).
 */
BOOL WINAPI AllowPermLayer( const WCHAR *path )
{
    WCHAR root[] = L"A:\\";

    TRACE( "%s\n", debugstr_w(path) );

    if (!path) return FALSE;
    if (path[0] && path[1] == '\\') return FALSE;
    if (!path[0] || path[1] != ':') return FALSE;
    root[0] = path[0];
    return GetDriveTypeW( root ) != DRIVE_REMOTE;
}
