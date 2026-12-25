/*
 * Copyright 2014 Hans Leidekker for CodeWeavers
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
#include "vss.h"
#include "vswriter.h"
#include "vsbackup.h"
#include "wine/asm.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL( vssapi );

struct CVssWriter
{
    void **vtable;
};

/******************************************************************
 *  ??0CVssWriter@@QAE@XZ (VSSAPI.@)
 */
DEFINE_THISCALL_WRAPPER( VSSAPI_CVssWriter_default_ctor, 4 )
struct CVssWriter * __thiscall VSSAPI_CVssWriter_default_ctor( struct CVssWriter *writer )
{
    FIXME( "%p\n", writer );
    writer->vtable = NULL;
    return writer;
}

/******************************************************************
 *  ??1CVssWriter@@UAE@XZ (VSSAPI.@)
 */
DEFINE_THISCALL_WRAPPER( VSSAPI_CVssWriter_dtor, 4 )
void __thiscall VSSAPI_CVssWriter_dtor( struct CVssWriter *writer )
{
    FIXME( "%p\n", writer );
}

/******************************************************************
 *  ?Initialize@CVssWriter@@QAGJU_GUID@@PBGW4VSS_USAGE_TYPE@@W4VSS_SOURCE_TYPE@@W4_VSS_APPLICATION_LEVEL@@KW4VSS_ALTERNATE_WRITER_STATE@@_N@Z
 */
DEFINE_THISCALL_WRAPPER( VSSAPI_CVssWriter_Initialize, 52 )
HRESULT __thiscall VSSAPI_CVssWriter_Initialize( struct CVssWriter *writer, VSS_ID id,
    LPCWSTR name, VSS_USAGE_TYPE usage_type, VSS_SOURCE_TYPE source_type,
    VSS_APPLICATION_LEVEL level, DWORD timeout, VSS_ALTERNATE_WRITER_STATE alt_writer_state,
    BOOL throttle, LPCWSTR instance )
{
    FIXME( "%p, %s, %s, %u, %u, %u, %lu, %u, %d, %s\n", writer, debugstr_guid(&id),
           debugstr_w(name), usage_type, source_type, level, timeout, alt_writer_state,
           throttle, debugstr_w(instance) );
    return S_OK;
}

/******************************************************************
 *  ?Subscribe@CVssWriter@@QAGJK@Z
 */
DEFINE_THISCALL_WRAPPER( VSSAPI_CVssWriter_Subscribe, 8 )
HRESULT __thiscall VSSAPI_CVssWriter_Subscribe( struct CVssWriter *writer, DWORD flags )
{
    FIXME( "%p, %lx\n", writer, flags );
    return S_OK;
}

/******************************************************************
 *  ?Unsubscribe@CVssWriter@@QAGJXZ
 */
DEFINE_THISCALL_WRAPPER( VSSAPI_CVssWriter_Unsubscribe, 4 )
HRESULT __thiscall VSSAPI_CVssWriter_Unsubscribe( struct CVssWriter *writer )
{
    FIXME( "%p\n", writer );
    return S_OK;
}

HRESULT WINAPI CreateVssBackupComponentsInternal(IVssBackupComponents **backup)
{
    FIXME("%p\n", backup);
    return E_NOTIMPL;
}

/******************************************************************
 *  ?CreateVssBackupComponents@@YGJPAPAVIVssBackupComponents@@@Z
 */
HRESULT WINAPI VSSAPI_CreateVssBackupComponents( IVssBackupComponents **backup )
{
    FIXME( "%p\n", backup );

    return CreateVssBackupComponentsInternal(backup);
}

/* an IVssAsync whose operation is over */
struct finished_async
{
    const struct finished_async_vtbl *vtbl;
    LONG ref;
};

struct finished_async_vtbl
{
    HRESULT (WINAPI *QueryInterface)( struct finished_async *async, REFIID iid, void **out );
    ULONG   (WINAPI *AddRef)( struct finished_async *async );
    ULONG   (WINAPI *Release)( struct finished_async *async );
    HRESULT (WINAPI *Cancel)( struct finished_async *async );
    HRESULT (WINAPI *Wait)( struct finished_async *async, DWORD timeout );
    HRESULT (WINAPI *QueryStatus)( struct finished_async *async, HRESULT *status, INT *reserved );
};

static const GUID iid_IUnknown = {0, 0, 0, {0xc0, 0, 0, 0, 0, 0, 0, 0x46}};
static const GUID iid_IVssAsync = {0x507c37b4, 0xcf5b, 0x4e95, {0xb0, 0xaf, 0x14, 0xeb, 0x97, 0x67, 0x46, 0x7e}};
#define VSS_S_ASYNC_FINISHED 0x0004230a

static HRESULT WINAPI finished_async_QueryInterface( struct finished_async *async, REFIID iid, void **out )
{
    TRACE( "%p, %s, %p\n", async, debugstr_guid(iid), out );
    if (!IsEqualGUID( iid, &iid_IUnknown ) && !IsEqualGUID( iid, &iid_IVssAsync ))
    {
        *out = NULL;
        return E_NOINTERFACE;
    }
    async->vtbl->AddRef( async );
    *out = async;
    return S_OK;
}

static ULONG WINAPI finished_async_AddRef( struct finished_async *async )
{
    return InterlockedIncrement( &async->ref );
}

static ULONG WINAPI finished_async_Release( struct finished_async *async )
{
    ULONG ref = InterlockedDecrement( &async->ref );

    if (!ref) free( async );
    return ref;
}

static HRESULT WINAPI finished_async_Cancel( struct finished_async *async )
{
    return VSS_S_ASYNC_FINISHED;
}

static HRESULT WINAPI finished_async_Wait( struct finished_async *async, DWORD timeout )
{
    TRACE( "%p, %lu\n", async, timeout );
    return S_OK;
}

static HRESULT WINAPI finished_async_QueryStatus( struct finished_async *async, HRESULT *status, INT *reserved )
{
    TRACE( "%p, %p, %p\n", async, status, reserved );
    *status = VSS_S_ASYNC_FINISHED;
    if (reserved) *reserved = 0;
    return S_OK;
}

static const struct finished_async_vtbl finished_async_vtbl =
{
    finished_async_QueryInterface,
    finished_async_AddRef,
    finished_async_Release,
    finished_async_Cancel,
    finished_async_Wait,
    finished_async_QueryStatus
};

/***********************************************************************
 *           SimulateSnapshotFreeze (VSSAPI.3)
 *
 * Asks the writers (programs that keep files open, such as databases) to hold still while the
 * files are copied. As in Windows XP. Wine has no writers, so all of them do.
 */
HRESULT WINAPI SimulateSnapshotFreeze( GUID set, ULONG flags, ULONG count, WCHAR **volumes, void **async )
{
    struct finished_async *object;

    TRACE( "%s, %#lx, %lu, %p, %p\n", debugstr_guid(&set), flags, count, volumes, async );

    if (!count || !volumes || !async) return E_INVALIDARG;
    if (!(object = malloc( sizeof(*object) ))) return E_OUTOFMEMORY;
    object->vtbl = &finished_async_vtbl;
    object->ref = 1;
    *async = object;
    return S_OK;
}

/***********************************************************************
 *           SimulateSnapshotThaw (VSSAPI.4)
 */
HRESULT WINAPI SimulateSnapshotThaw( GUID set )
{
    TRACE( "%s\n", debugstr_guid(&set) );
    return S_OK;
}

/***********************************************************************
 *           VssFreeSnapshotProperties (VSSAPI.6)
 */
void WINAPI VssFreeSnapshotProperties( void *properties )
{
    /* there are no snapshots, so nobody can have the properties of one */
    FIXME( "%p\n", properties );
}
