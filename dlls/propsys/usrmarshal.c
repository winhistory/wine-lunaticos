/*
 * Copyright 2026 the LunaticOS authors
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

#define COBJMACROS
#include "windef.h"
#include "winbase.h"
#include "objbase.h"
#include "propidl.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(propsys);

HRESULT __RPC_STUB IEnumSTATPROPSTG_RemoteNext_Proxy( IEnumSTATPROPSTG *, ULONG, STATPROPSTG *, ULONG * );
HRESULT __RPC_STUB IEnumSTATPROPSETSTG_RemoteNext_Proxy( IEnumSTATPROPSETSTG *, ULONG, STATPROPSETSTG *, ULONG * );

HRESULT CALLBACK IEnumSTATPROPSTG_Next_Proxy( IEnumSTATPROPSTG *This, ULONG celt, STATPROPSTG *rgelt, ULONG *fetched )
{
    ULONG count;

    TRACE("(%p)->(%ld, %p, %p)\n", This, celt, rgelt, fetched);
    return IEnumSTATPROPSTG_RemoteNext_Proxy(This, celt, rgelt, fetched ? fetched : &count);
}

HRESULT __RPC_STUB IEnumSTATPROPSTG_Next_Stub( IEnumSTATPROPSTG *This, ULONG celt, STATPROPSTG *rgelt, ULONG *fetched )
{
    HRESULT hr;

    TRACE("(%p)->(%ld, %p, %p)\n", This, celt, rgelt, fetched);
    *fetched = 0;
    hr = IEnumSTATPROPSTG_Next(This, celt, rgelt, fetched);
    if (hr == S_OK) *fetched = celt;
    return hr;
}

HRESULT CALLBACK IEnumSTATPROPSETSTG_Next_Proxy( IEnumSTATPROPSETSTG *This, ULONG celt, STATPROPSETSTG *rgelt, ULONG *fetched )
{
    ULONG count;

    TRACE("(%p)->(%ld, %p, %p)\n", This, celt, rgelt, fetched);
    return IEnumSTATPROPSETSTG_RemoteNext_Proxy(This, celt, rgelt, fetched ? fetched : &count);
}

HRESULT __RPC_STUB IEnumSTATPROPSETSTG_Next_Stub( IEnumSTATPROPSETSTG *This, ULONG celt, STATPROPSETSTG *rgelt, ULONG *fetched )
{
    HRESULT hr;

    TRACE("(%p)->(%ld, %p, %p)\n", This, celt, rgelt, fetched);
    *fetched = 0;
    hr = IEnumSTATPROPSETSTG_Next(This, celt, rgelt, fetched);
    if (hr == S_OK) *fetched = celt;
    return hr;
}
