/*
 * Copyright 2026 Alistair Leslie-Hughes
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

#include "ntstatus.h"
#include "windef.h"
#include "winbase.h"
#include "ntsecapi.h"

#include "lm.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(wkscli);

static BOOL is_local_computer( const WCHAR *name )
{
    WCHAR computer[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD size = ARRAY_SIZE(computer);

    if (!name || !name[0]) return TRUE;
    if (name[0] == '\\' && name[1] == '\\') name += 2;
    return GetComputerNameW( computer, &size ) && !wcsicmp( name, computer );
}

/* win4wine: the workgroup this computer is in (the LSA's primary domain, kept
 * as Windows 9x did, HKLM\System\CurrentControlSet\Services\VxD\VNETSUP),
 * in a buffer from NetApiBufferAllocate. */
static NET_API_STATUS get_workgroup( WCHAR **name )
{
    LSA_OBJECT_ATTRIBUTES attributes = {0};
    POLICY_PRIMARY_DOMAIN_INFO *info;
    LSA_HANDLE policy;
    NET_API_STATUS ret;
    NTSTATUS status;

    if ((status = LsaOpenPolicy( NULL, &attributes, POLICY_VIEW_LOCAL_INFORMATION, &policy )))
        return LsaNtStatusToWinError( status );
    status = LsaQueryInformationPolicy( policy, PolicyPrimaryDomainInformation, (void **)&info );
    LsaClose( policy );
    if (status) return LsaNtStatusToWinError( status );
    if (!(ret = NetApiBufferAllocate( info->Name.Length + sizeof(WCHAR), (void **)name )))
    {
        memcpy( *name, info->Name.Buffer, info->Name.Length );
        (*name)[info->Name.Length / sizeof(WCHAR)] = 0;
    }
    LsaFreeMemory( info );
    return ret;
}

/************************************************************
 *                NetGetJoinInformation (wkscli.@)
 *
 * win4wine: the workgroup that System Properties' Computer Name set, not a
 * fixed "Workgroup"; never a domain.
 */
NET_API_STATUS NET_API_FUNCTION NetGetJoinInformation(
    LPCWSTR Server,
    LPWSTR *Name,
    PNETSETUP_JOIN_STATUS type)
{
    NET_API_STATUS ret;

    TRACE("%s %p %p\n", wine_dbgstr_w(Server), Name, type);

    if (!Name || !type)
        return ERROR_INVALID_PARAMETER;
    if (!is_local_computer(Server))
    {
        FIXME("remote computers not supported\n");
        return ERROR_NOT_SUPPORTED;
    }
    if ((ret = get_workgroup(Name))) return ret;
    *type = NetSetupWorkgroupName;
    return NERR_Success;
}

/************************************************************
 *                NetUseAdd (wkscli.@)
 */
NET_API_STATUS WINAPI NetUseAdd(LMSTR servername, DWORD level, LPBYTE bufptr, LPDWORD parm_err)
{
    FIXME("%s %ld %p %p stub\n", debugstr_w(servername), level, bufptr, parm_err);
    return NERR_Success;
}

/************************************************************
 *                NetUseDel (wkscli.@)
 */
NET_API_STATUS WINAPI NetUseDel(LMSTR servername, LMSTR usename, DWORD forcecond)
{
    FIXME("%s %s %ld stub\n", debugstr_w(servername), debugstr_w(usename), forcecond);
    return NERR_Success;
}

/************************************************************
 *                NetUseEnum (wkscli.@)
 */
NET_API_STATUS WINAPI NetUseEnum(LMSTR server, DWORD level, LPBYTE* bufptr, DWORD prefmaxsize,
                                  LPDWORD entriesread, LPDWORD totalentries, LPDWORD resumehandle)
{
    FIXME("stub (%p, %ld, %p, %ld, %p, %p, %p)\n", server, level, bufptr, prefmaxsize,
           entriesread, totalentries, resumehandle);
    return ERROR_NOT_SUPPORTED;
}

/************************************************************
 *                NetUseGetInfo (wkscli.@)
 */
NET_API_STATUS WINAPI NetUseGetInfo(LMSTR server, LMSTR name, DWORD level, LPBYTE *bufptr)
{
    FIXME("stub (%p, %p, %ld, %p)\n", server, name, level, bufptr);
    return ERROR_NOT_SUPPORTED;
}

/************************************************************
 *                NetWkstaTransportEnum (wkscli.@)
 */
NET_API_STATUS WINAPI NetWkstaTransportEnum(LMSTR ServerName, DWORD level, PBYTE* pbuf,
      DWORD prefmaxlen, LPDWORD read_entries,
      PDWORD total_entries, PDWORD hresume)
{
    FIXME(":%s, 0x%08lx, %p, 0x%08lx, %p, %p, %p\n", debugstr_w(ServerName),
            level, pbuf, prefmaxlen, read_entries, total_entries,hresume);
    return ERROR_NOT_SUPPORTED;
}
