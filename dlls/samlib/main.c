/*
 * Security Accounts Manager client
 *
 * There is no SAM here: connecting fails, so callers take their error path
 * instead of hitting unimplemented functions (Windows 7's shacct.dll).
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
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(samlib);

/***********************************************************************
 *           SamConnect   (SAMLIB.@)
 */
NTSTATUS WINAPI SamConnect( UNICODE_STRING *server, HANDLE *handle, ACCESS_MASK access, OBJECT_ATTRIBUTES *attr )
{
    FIXME( "%s %p %#lx %p: no SAM\n", server ? debugstr_wn(server->Buffer, server->Length / sizeof(WCHAR)) : "(null)", handle, access, attr );
    if (handle) *handle = NULL;
    return STATUS_ACCESS_DENIED;
}

/***********************************************************************
 *           SamCloseHandle   (SAMLIB.@)
 */
NTSTATUS WINAPI SamCloseHandle( HANDLE handle )
{
    TRACE( "%p\n", handle );
    return handle ? STATUS_INVALID_HANDLE : STATUS_SUCCESS;
}

/***********************************************************************
 *           SamFreeMemory   (SAMLIB.@)
 */
NTSTATUS WINAPI SamFreeMemory( void *buffer )
{
    TRACE( "%p\n", buffer );
    return STATUS_SUCCESS;
}
