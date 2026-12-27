/*
 * SetupAPI stubs
 *
 * Copyright 2000 James Hatheway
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
#include <stdlib.h>

#include "wine/debug.h"
#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winuser.h"
#include "winreg.h"
#include "cfgmgr32.h"
#include "setupapi.h"
#include "winnls.h"
#include "winternl.h"
#include "commctrl.h"

WINE_DEFAULT_DEBUG_CHANNEL(setupapi);

/***********************************************************************
 *		SetupInitializeFileLogW(SETUPAPI.@)
 */
HSPFILELOG WINAPI SetupInitializeFileLogW(LPCWSTR LogFileName, DWORD Flags)
{
    FIXME("Stub %s, 0x%lx\n",debugstr_w(LogFileName),Flags);
    return INVALID_HANDLE_VALUE;
}

/***********************************************************************
 *		SetupInitializeFileLogA(SETUPAPI.@)
 */
HSPFILELOG WINAPI SetupInitializeFileLogA(LPCSTR LogFileName, DWORD Flags)
{
    FIXME("Stub %s, 0x%lx\n",debugstr_a(LogFileName),Flags);
    return INVALID_HANDLE_VALUE;
}

/***********************************************************************
 *		SetupTerminateFileLog(SETUPAPI.@)
 */
BOOL WINAPI SetupTerminateFileLog(HANDLE FileLogHandle)
{
    FIXME ("Stub %p\n",FileLogHandle);
    return TRUE;
}

/***********************************************************************
 *		RegistryDelnode(SETUPAPI.@)
 */
BOOL WINAPI RegistryDelnode(DWORD x, DWORD y)
{
    FIXME("%08lx %08lx: stub\n", x, y);
    return FALSE;
}

/***********************************************************************
 *      SetupPromptReboot(SETUPAPI.@)
 */
INT WINAPI SetupPromptReboot( HSPFILEQ file_queue, HWND owner, BOOL scan_only )
{
    FIXME("%p, %p, %d: stub\n", file_queue, owner, scan_only);
    return 0;
}

/***********************************************************************
 *      SetupQueryDrivesInDiskSpaceListA (SETUPAPI.@)
 */
BOOL WINAPI SetupQueryDrivesInDiskSpaceListA(HDSKSPC disk_space, PSTR return_buffer, DWORD return_buffer_size, PDWORD required_size)
{
    FIXME("%p, %p, %ld, %p: stub\n", disk_space, return_buffer, return_buffer_size, required_size);
    return FALSE;
}

/***********************************************************************
 *      SetupQueryDrivesInDiskSpaceListW (SETUPAPI.@)
 */
BOOL WINAPI SetupQueryDrivesInDiskSpaceListW(HDSKSPC disk_space, PWSTR return_buffer, DWORD return_buffer_size, PDWORD required_size)
{
    FIXME("%p, %p, %ld, %p: stub\n", disk_space, return_buffer, return_buffer_size, required_size);
    return FALSE;
}

/***********************************************************************
 *      SetupAddToSourceListA (SETUPAPI.@)
 */
BOOL WINAPI SetupAddToSourceListA(DWORD flags, PCSTR source)
{
    FIXME("0x%08lx %s: stub\n", flags, debugstr_a(source));
    return TRUE;
}

/***********************************************************************
 *      SetupAddToSourceListW (SETUPAPI.@)
 */
BOOL WINAPI SetupAddToSourceListW(DWORD flags, PCWSTR source)
{
    FIXME("0x%08lx %s: stub\n", flags, debugstr_w(source));
    return TRUE;
}

/***********************************************************************
 *      SetupSetSourceListA (SETUPAPI.@)
 */
BOOL WINAPI SetupSetSourceListA(DWORD flags, PCSTR *list, UINT count)
{
    FIXME("0x%08lx %p %d: stub\n", flags, list, count);
    return FALSE;
}

/***********************************************************************
 *      SetupSetSourceListW (SETUPAPI.@)
 */
BOOL WINAPI SetupSetSourceListW(DWORD flags, PCWSTR *list, UINT count)
{
    FIXME("0x%08lx %p %d: stub\n", flags, list, count);
    return FALSE;
}

/* win4wine: the device classes' icons, from their class keys' IconPath,
 * "file,-id", or their Icon, an icon of XP's setupapi.dll; XP's device
 * manager pages (the Mouse and Keyboard dialogs' Hardware tabs) show them. */
#define CLASS_KEY L"System\\CurrentControlSet\\Control\\Class"

struct class_images
{
    unsigned int count;
    GUID         classes[1];
};

static HICON load_class_icon( const GUID *class, int size )
{
    WCHAR name[40], path[MAX_PATH], expanded[MAX_PATH], *comma;
    HMODULE module;
    HICON icon = NULL;
    DWORD len = sizeof(path) - sizeof(WCHAR);
    HKEY key;
    int id;

    swprintf( name, ARRAY_SIZE(name), L"{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", class->Data1, class->Data2,
              class->Data3, class->Data4[0], class->Data4[1], class->Data4[2], class->Data4[3], class->Data4[4],
              class->Data4[5], class->Data4[6], class->Data4[7] );
    if (RegOpenKeyExW( HKEY_LOCAL_MACHINE, CLASS_KEY, 0, KEY_READ, &key )) return NULL;
    memset( path, 0, sizeof(path) );
    if (RegGetValueW( key, name, L"IconPath", RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_RT_REG_MULTI_SZ | RRF_NOEXPAND,
                      NULL, path, &len ))
    {
        WCHAR id[16];
        DWORD id_len = sizeof(id);

        /* "Icon", -id, is one of setupapi.dll's icons, which Wine's doesn't
         * have: the file that has them (HKLM\Software\Wine\Setupapi
         * ClassIcons, in either view: XP's own setupapi.dll) */
        path[0] = 0;
        len = sizeof(path) - sizeof(id);
        if (!RegGetValueW( key, name, L"Icon", RRF_RT_REG_SZ, NULL, id, &id_len ) && id[0] == '-' &&
            (!RegGetValueW( HKEY_LOCAL_MACHINE, L"Software\\Wine\\Setupapi", L"ClassIcons",
                            RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, NULL, path, &len ) ||
             (len = sizeof(path) - sizeof(id),
              !RegGetValueW( HKEY_LOCAL_MACHINE, L"Software\\Wine\\Setupapi", L"ClassIcons",
                             RRF_RT_REG_SZ | RRF_SUBKEY_WOW6432KEY, NULL, path, &len ))))
        {
            wcscat( path, L"," );
            wcscat( path, id );
        }
    }
    RegCloseKey( key );
    if (!(comma = wcsrchr( path, ',' ))) return NULL;
    *comma = 0;
    id = abs( wcstol( comma + 1, NULL, 10 ) );
    if (!ExpandEnvironmentStringsW( path, expanded, ARRAY_SIZE(expanded) )) return NULL;
    if ((module = LoadLibraryExW( expanded, NULL, LOAD_LIBRARY_AS_DATAFILE )))
    {
        icon = LoadImageW( module, MAKEINTRESOURCEW(id), IMAGE_ICON, size, size, 0 );
        FreeLibrary( module );
    }
    return icon;
}

/***********************************************************************
 *      SetupDiDestroyClassImageList (SETUPAPI.@)
 */
BOOL WINAPI SetupDiDestroyClassImageList(PSP_CLASSIMAGELIST_DATA ClassListImageData)
{
    TRACE("(%p)\n", ClassListImageData);
    if (ClassListImageData && ClassListImageData->Reserved)
    {
        ImageList_Destroy( ClassListImageData->ImageList );
        free( (void *)ClassListImageData->Reserved );
        ClassListImageData->Reserved = 0;
    }
    return TRUE;
}

/***********************************************************************
 *      SetupDiGetClassImageList (SETUPAPI.@)
 *
 * The image list's first image is that of an unknown class.
 */
BOOL WINAPI SetupDiGetClassImageList(PSP_CLASSIMAGELIST_DATA ClassImageListData)
{
    struct class_images *images;
    WCHAR name[40];
    DWORD i, subkeys = 0;
    HICON icon;
    HKEY key;
    GUID guid;

    TRACE("(%p)\n", ClassImageListData);
    if (!ClassImageListData || ClassImageListData->cbSize != sizeof(*ClassImageListData))
    {
        SetLastError( ERROR_INVALID_USER_BUFFER );
        return FALSE;
    }
    if (RegOpenKeyExW( HKEY_LOCAL_MACHINE, CLASS_KEY, 0, KEY_READ, &key )) return FALSE;
    RegQueryInfoKeyW( key, NULL, NULL, NULL, &subkeys, NULL, NULL, NULL, NULL, NULL, NULL, NULL );
    if (!(images = calloc( 1, offsetof(struct class_images, classes[subkeys + 1]) )))
    {
        RegCloseKey( key );
        SetLastError( ERROR_NOT_ENOUGH_MEMORY );
        return FALSE;
    }
    ClassImageListData->ImageList = ImageList_Create( GetSystemMetrics( SM_CXSMICON ), GetSystemMetrics( SM_CYSMICON ),
                                                      ILC_COLOR32 | ILC_MASK, subkeys + 1, 8 );
    icon = LoadImageW( NULL, (const WCHAR *)IDI_APPLICATION, IMAGE_ICON, GetSystemMetrics( SM_CXSMICON ),
                       GetSystemMetrics( SM_CYSMICON ), LR_SHARED );
    ImageList_AddIcon( ClassImageListData->ImageList, icon );
    for (i = 0; i < subkeys && !RegEnumKeyW( key, i, name, ARRAY_SIZE(name) ); i++)
    {
        UNICODE_STRING str;

        RtlInitUnicodeString( &str, name );
        if (RtlGUIDFromString( &str, &guid )) continue;
        if (!(icon = load_class_icon( &guid, GetSystemMetrics( SM_CXSMICON ) ))) continue;
        if (ImageList_AddIcon( ClassImageListData->ImageList, icon ) != -1) images->classes[images->count++] = guid;
        DestroyIcon( icon );
    }
    RegCloseKey( key );
    ClassImageListData->Reserved = (ULONG_PTR)images;
    return TRUE;
}

/***********************************************************************
 *      SetupDiGetClassImageIndex (SETUPAPI.@)
 */
BOOL WINAPI SetupDiGetClassImageIndex(PSP_CLASSIMAGELIST_DATA ClassImageListData, const GUID *class, PINT index)
{
    struct class_images *images;
    unsigned int i;

    TRACE("%p %s %p\n", ClassImageListData, debugstr_guid(class), index);
    if (!ClassImageListData || !(images = (struct class_images *)ClassImageListData->Reserved) || !class || !index)
    {
        SetLastError( ERROR_INVALID_PARAMETER );
        return FALSE;
    }
    *index = 0;
    for (i = 0; i < images->count; i++)
        if (IsEqualGUID( &images->classes[i], class ))
        {
            *index = i + 1;
            return TRUE;
        }
    SetLastError( ERROR_INVALID_CLASS );
    return FALSE;
}

/***********************************************************************
 *              SetupLogFileW  (SETUPAPI.@)
 */
BOOL WINAPI SetupLogFileW(
    HSPFILELOG FileLogHandle,
    PCWSTR LogSectionName,
    PCWSTR SourceFileName,
    PCWSTR TargetFileName,
    DWORD Checksum,
    PCWSTR DiskTagfile,
    PCWSTR DiskDescription,
    PCWSTR OtherInfo,
    DWORD Flags )
{
    FIXME("(%p, %s, '%s', '%s', %ld, %s, %s, %s, %ld): stub\n", FileLogHandle,
        debugstr_w(LogSectionName), debugstr_w(SourceFileName),
        debugstr_w(TargetFileName), Checksum, debugstr_w(DiskTagfile),
        debugstr_w(DiskDescription), debugstr_w(OtherInfo), Flags);

    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE;
}

/***********************************************************************
 *              SetupLogFileA  (SETUPAPI.@)
 */
BOOL WINAPI SetupLogFileA(
    HSPFILELOG FileLogHandle,
    PCSTR LogSectionName,
    PCSTR SourceFileName,
    PCSTR TargetFileName,
    DWORD Checksum,
    PCSTR DiskTagfile,
    PCSTR DiskDescription,
    PCSTR OtherInfo,
    DWORD Flags )
{
    FIXME("(%p, %p, '%s', '%s', %ld, %p, %p, %p, %ld): stub\n", FileLogHandle,
        LogSectionName, SourceFileName, TargetFileName, Checksum, DiskTagfile,
        DiskDescription, OtherInfo, Flags);

    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE;
}

/***********************************************************************
 *              SetupDiDestroyDriverInfoList  (SETUPAPI.@)
 */

BOOL WINAPI SetupDiDestroyDriverInfoList(HDEVINFO DeviceInfoSet, PSP_DEVINFO_DATA DeviceInfoData, DWORD DriverType)
{
    FIXME("%p %p %ld\n", DeviceInfoSet, DeviceInfoData, DriverType);

    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE;
}

/***********************************************************************
 *              SetupDiDrawMiniIcon  (SETUPAPI.@)
 */
INT WINAPI SetupDiDrawMiniIcon(HDC hdc, RECT rc, INT MiniIconIndex, DWORD Flags)
{
    FIXME("(%p, %s, %d, %lx) stub\n", hdc, wine_dbgstr_rect(&rc), MiniIconIndex, Flags);

    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return 0;
}

/***********************************************************************
 *              SetupDiGetClassBitmapIndex  (SETUPAPI.@)
 */
BOOL WINAPI SetupDiGetClassBitmapIndex(const GUID *ClassGuid, PINT MiniIconIndex)
{
    FIXME("(%s, %p) stub\n", debugstr_guid(ClassGuid), MiniIconIndex);

    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE;
}

/***********************************************************************
 *              SetupDiLoadClassIcon  (SETUPAPI.@)
 */
BOOL WINAPI SetupDiLoadClassIcon(const GUID *ClassGuid, HICON *LargeIcon, PINT MiniIconIndex)
{
    if (!ClassGuid || !LargeIcon || MiniIconIndex)
    {
        FIXME(": stub %s, %p, %p\n", debugstr_guid(ClassGuid), LargeIcon, MiniIconIndex);
        SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
        return FALSE;
    }
    TRACE("%s, %p\n", debugstr_guid(ClassGuid), LargeIcon);
    if (!(*LargeIcon = load_class_icon( ClassGuid, GetSystemMetrics( SM_CXICON ) )))
        *LargeIcon = LoadImageW( NULL, (const WCHAR *)IDI_APPLICATION, IMAGE_ICON, 0, 0, LR_DEFAULTSIZE | LR_SHARED );
    return *LargeIcon != NULL;
}

/***********************************************************************
 *              SetupDiGetClassImageListExW  (SETUPAPI.@)
 */
BOOL WINAPI SetupDiGetClassImageListExW(PSP_CLASSIMAGELIST_DATA data, const WCHAR *machine, void *reserved)
{
    TRACE("(%p, %s, %p)\n", data, debugstr_w(machine), reserved);
    if (machine && *machine)
    {
        SetLastError( ERROR_INVALID_COMPUTERNAME );
        return FALSE;
    }
    return SetupDiGetClassImageList( data );
}

/***********************************************************************
 *              SetupDiGetClassImageListExA  (SETUPAPI.@)
 */
BOOL WINAPI SetupDiGetClassImageListExA(PSP_CLASSIMAGELIST_DATA data, const char *machine, void *reserved)
{
    TRACE("(%p, %s, %p)\n", data, debugstr_a(machine), reserved);
    if (machine && *machine)
    {
        SetLastError( ERROR_INVALID_COMPUTERNAME );
        return FALSE;
    }
    return SetupDiGetClassImageList( data );
}

/***********************************************************************
 *              SetupDiGetClassDevPropertySheetsW  (SETUPAPI.@)
 *
 * The pages of the device's property providers.  Windows 7 gives none for
 * its mice and keyboards (TRUE, 0 pages, 0 required, measured by upstream
 * win4wine), and Wine has no providers.
 */
BOOL WINAPI SetupDiGetClassDevPropertySheetsW(HDEVINFO devinfo, SP_DEVINFO_DATA *device, PROPSHEETHEADERW *header,
                                              DWORD size, DWORD *required, DWORD type)
{
    TRACE("(%p, %p, %p, %lu, %p, %lu)\n", devinfo, device, header, size, required, type);
    if (!header || (type != DIGCDP_FLAG_BASIC && type != DIGCDP_FLAG_ADVANCED
                    && type != DIGCDP_FLAG_REMOTE_BASIC && type != DIGCDP_FLAG_REMOTE_ADVANCED))
    {
        SetLastError( ERROR_INVALID_PARAMETER );
        return FALSE;
    }
    if (required) *required = 0;
    return TRUE;
}

/***********************************************************************
 *              SetupDiGetClassDevPropertySheetsA  (SETUPAPI.@)
 */
BOOL WINAPI SetupDiGetClassDevPropertySheetsA(HDEVINFO devinfo, SP_DEVINFO_DATA *device, PROPSHEETHEADERA *header,
                                              DWORD size, DWORD *required, DWORD type)
{
    return SetupDiGetClassDevPropertySheetsW( devinfo, device, (PROPSHEETHEADERW *)header, size, required, type );
}

/***********************************************************************
 *              SetupVerifyInfFileW  (SETUPAPI.@)
 */
BOOL WINAPI SetupVerifyInfFileW(const WCHAR *inf, SP_ALTPLATFORM_INFO *platform, SP_INF_SIGNER_INFO_W *signer)
{
    FIXME("%s %p %p: stub\n", debugstr_w(inf), platform, signer);
    SetLastError( ERROR_NO_CATALOG_FOR_OEM_INF );
    return FALSE;
}

/***********************************************************************
 *              SetupDiSetSelectedDevice  (SETUPAPI.@)
 */
BOOL WINAPI SetupDiSetSelectedDevice(HDEVINFO SetupDiSetSelectedDevice, PSP_DEVINFO_DATA DeviceInfoData)
{
    FIXME("(%p, %p) stub\n", SetupDiSetSelectedDevice, DeviceInfoData);

    return TRUE;
}

BOOL WINAPI SetupDiGetClassRegistryPropertyW(const GUID *class, DWORD prop, DWORD *datatype, BYTE *buff, DWORD size,
    DWORD *req_size, const WCHAR *name, VOID *reserved)
{
    FIXME("class %s, prop %ld, datatype %p, buff %p, size %ld, req_size %p, name %s, reserved %p stub!\n",
        debugstr_guid(class), prop, datatype, buff, size, req_size, debugstr_w(name), reserved);
    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE;
}
