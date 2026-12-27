/*
 * Copyright 2010 Maarten Lankhorst for CodeWeavers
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
#include <math.h>

#include "windef.h"
#include "winbase.h"
#include "winnls.h"
#include "winreg.h"
#include "wine/debug.h"

#include "ole2.h"
#include "mmdeviceapi.h"
#include "mmsystem.h"
#include "dsound.h"
#include "audioclient.h"
#include "endpointvolume.h"
#include "audiopolicy.h"
#include "spatialaudioclient.h"

#include "mmdevapi_private.h"

WINE_DEFAULT_DEBUG_CHANNEL(mmdevapi);

#define MAX_NOTIFY 16

typedef struct AEVImpl {
    IAudioEndpointVolumeEx IAudioEndpointVolumeEx_iface;
    LONG ref;
    float master_vol;
    BOOL mute;
    /* win4wine: the device, for the system's volume (endpoint_volume) */
    char *device;
    EDataFlow flow;
    /* the callbacks, while there are any in the watched list */
    struct list entry;
    IAudioEndpointVolumeCallback *notify[MAX_NOTIFY];
    UINT notify_count;
    float seen_level;
    BOOL seen_mute;
} AEVImpl;

/* win4wine: the endpoints with callbacks, and the thread that tells them of
 * the system's changes. */
static struct list watched = LIST_INIT(watched);
static CRITICAL_SECTION watch_lock;
static CRITICAL_SECTION_DEBUG watch_lock_debug =
{
    0, 0, &watch_lock,
    { &watch_lock_debug.ProcessLocksList, &watch_lock_debug.ProcessLocksList },
      0, 0, { (DWORD_PTR)(__FILE__ ": watch_lock") }
};
static CRITICAL_SECTION watch_lock = { &watch_lock_debug, -1, 0, 0, 0, 0 };
static HANDLE watch_thread;

static inline AEVImpl *impl_from_IAudioEndpointVolumeEx(IAudioEndpointVolumeEx *iface)
{
    return CONTAINING_RECORD(iface, AEVImpl, IAudioEndpointVolumeEx_iface);
}

/* The device's volume in the system's mixer, after changing what SET says;
 * E_NOTIMPL where the driver has none (then Wine keeps its own values). */
static HRESULT system_volume(AEVImpl *This, UINT set, float *level, BOOL *mute)
{
    struct endpoint_volume_params params;
    NTSTATUS status;
    WCHAR *name;

    if (!This->device)
        return E_NOTIMPL;
    sessions_lock();
    status = __wine_unix_call(drvs.module_unixlib, main_loop_start, NULL);
    sessions_unlock();
    if (status)
        return E_NOTIMPL;
    memset(&params, 0, sizeof(params));
    if ((name = get_application_name()))
    {
        lstrcpynW(params.name, name, ARRAY_SIZE(params.name));
        free(name);
    }
    lstrcpynA(params.device, This->device, sizeof(params.device));
    params.flow = This->flow;
    params.set = set;
    params.level = level ? *level : 0.0f;
    params.mute = mute ? *mute : FALSE;
    params.result = E_NOTIMPL;
    if ((status = __wine_unix_call(drvs.module_unixlib, endpoint_volume, &params)))
    {
        ERR("endpoint_volume: %#lx\n", status);
        return E_NOTIMPL;
    }
    if (SUCCEEDED(params.result))
    {
        if (level) *level = params.level;
        if (mute) *mute = params.mute;
    }
    return params.result;
}

/* Tell the callbacks of a new volume or mute, from CONTEXT (GUID_NULL: from
 * elsewhere), outside the lock: a callback may call the endpoint again. */
static void notify_change(AEVImpl *This, float level, BOOL mute, const GUID *context)
{
    IAudioEndpointVolumeCallback *notify[MAX_NOTIFY];
    AUDIO_VOLUME_NOTIFICATION_DATA data;
    UINT i, count;

    EnterCriticalSection(&watch_lock);
    This->seen_level = level;
    This->seen_mute = mute;
    count = This->notify_count;
    for (i = 0; i < count; i++)
    {
        notify[i] = This->notify[i];
        IAudioEndpointVolumeCallback_AddRef(notify[i]);
    }
    LeaveCriticalSection(&watch_lock);

    data.guidEventContext = context ? *context : GUID_NULL;
    data.bMuted = mute;
    data.fMasterVolume = level;
    data.nChannels = 1;
    data.afChannelVolumes[0] = level;
    for (i = 0; i < count; i++)
    {
        IAudioEndpointVolumeCallback_OnNotify(notify[i], &data);
        IAudioEndpointVolumeCallback_Release(notify[i]);
    }
}

#define MAX_WATCHED 32

static DWORD CALLBACK watch_proc(void *arg)
{
    struct wait_endpoint_change_params params = { 0 };
    AEVImpl *aev, *list[MAX_WATCHED];
    UINT i, count;

    SetThreadDescription(GetCurrentThread(), L"wine_endpoint_volume");
    for (;;)
    {
        NTSTATUS status;

        params.result = E_NOTIMPL;
        if ((status = __wine_unix_call(drvs.module_unixlib, wait_endpoint_change, &params)))
            ERR("wait_endpoint_change: %#lx\n", status);
        if (status || params.result == E_NOTIMPL)
            break;
        if (FAILED(params.result))
        {
            Sleep(1000);
            continue;
        }
        /* Held while the driver is asked, outside the lock. */
        count = 0;
        EnterCriticalSection(&watch_lock);
        LIST_FOR_EACH_ENTRY(aev, &watched, AEVImpl, entry)
        {
            LONG ref = aev->ref;

            if (count == MAX_WATCHED) break;
            /* Not one being released: its Destroy waits for the lock. */
            while (ref && InterlockedCompareExchange(&aev->ref, ref + 1, ref) != ref)
                ref = aev->ref;
            if (ref)
                list[count++] = aev;
        }
        LeaveCriticalSection(&watch_lock);
        for (i = 0; i < count; i++)
        {
            float level, seen_level;
            BOOL mute, seen_mute;

            if (SUCCEEDED(system_volume(list[i], 0, &level, &mute)))
            {
                EnterCriticalSection(&watch_lock);
                seen_level = list[i]->seen_level;
                seen_mute = list[i]->seen_mute;
                LeaveCriticalSection(&watch_lock);
                if (fabsf(level - seen_level) > 0.001f || mute != seen_mute)
                    notify_change(list[i], level, mute, NULL);
            }
            IAudioEndpointVolumeEx_Release(&list[i]->IAudioEndpointVolumeEx_iface);
        }
    }
    EnterCriticalSection(&watch_lock);
    CloseHandle(watch_thread);
    watch_thread = NULL;
    LeaveCriticalSection(&watch_lock);
    return 0;
}

static void AudioEndpointVolume_Destroy(AEVImpl *This)
{
    UINT i;

    EnterCriticalSection(&watch_lock);
    if (This->notify_count)
        list_remove(&This->entry);
    for (i = 0; i < This->notify_count; i++)
        IAudioEndpointVolumeCallback_Release(This->notify[i]);
    LeaveCriticalSection(&watch_lock);
    free(This->device);
    free(This);
}

static HRESULT WINAPI AEV_QueryInterface(IAudioEndpointVolumeEx *iface, REFIID riid, void **ppv)
{
    AEVImpl *This = impl_from_IAudioEndpointVolumeEx(iface);
    TRACE("(%p)->(%s,%p)\n", This, debugstr_guid(riid), ppv);
    if (!ppv)
        return E_POINTER;
    *ppv = NULL;
    if (IsEqualIID(riid, &IID_IUnknown) ||
        IsEqualIID(riid, &IID_IAudioEndpointVolume) ||
        IsEqualIID(riid, &IID_IAudioEndpointVolumeEx)) {
        *ppv = &This->IAudioEndpointVolumeEx_iface;
    }
    else
        return E_NOINTERFACE;
    IUnknown_AddRef((IUnknown *)*ppv);
    return S_OK;
}

static ULONG WINAPI AEV_AddRef(IAudioEndpointVolumeEx *iface)
{
    AEVImpl *This = impl_from_IAudioEndpointVolumeEx(iface);
    ULONG ref = InterlockedIncrement(&This->ref);
    TRACE("(%p) new ref %lu\n", This, ref);
    return ref;
}

static ULONG WINAPI AEV_Release(IAudioEndpointVolumeEx *iface)
{
    AEVImpl *This = impl_from_IAudioEndpointVolumeEx(iface);
    ULONG ref = InterlockedDecrement(&This->ref);
    TRACE("(%p) new ref %lu\n", This, ref);
    if (!ref)
        AudioEndpointVolume_Destroy(This);
    return ref;
}

static HRESULT WINAPI AEV_RegisterControlChangeNotify(IAudioEndpointVolumeEx *iface, IAudioEndpointVolumeCallback *notify)
{
    AEVImpl *This = impl_from_IAudioEndpointVolumeEx(iface);
    float level;
    BOOL mute;

    TRACE("(%p)->(%p)\n", iface, notify);
    if (!notify)
        return E_POINTER;
    /* Only the system's volume changes by itself. */
    if (FAILED(system_volume(This, 0, &level, &mute)))
    {
        FIXME("stub\n");
        return S_OK;
    }
    EnterCriticalSection(&watch_lock);
    if (This->notify_count == MAX_NOTIFY)
    {
        LeaveCriticalSection(&watch_lock);
        return E_OUTOFMEMORY;
    }
    if (!This->notify_count)
    {
        list_add_tail(&watched, &This->entry);
        This->seen_level = level;
        This->seen_mute = mute;
    }
    IAudioEndpointVolumeCallback_AddRef(notify);
    This->notify[This->notify_count++] = notify;
    if (!watch_thread)
        watch_thread = CreateThread(NULL, 0, watch_proc, NULL, 0, NULL);
    LeaveCriticalSection(&watch_lock);
    return S_OK;
}

static HRESULT WINAPI AEV_UnregisterControlChangeNotify(IAudioEndpointVolumeEx *iface, IAudioEndpointVolumeCallback *notify)
{
    AEVImpl *This = impl_from_IAudioEndpointVolumeEx(iface);
    UINT i;

    TRACE("(%p)->(%p)\n", iface, notify);
    if (!notify)
        return E_POINTER;
    EnterCriticalSection(&watch_lock);
    for (i = 0; i < This->notify_count; i++)
        if (This->notify[i] == notify)
        {
            IAudioEndpointVolumeCallback_Release(notify);
            This->notify[i] = This->notify[--This->notify_count];
            if (!This->notify_count)
                list_remove(&This->entry);
            break;
        }
    LeaveCriticalSection(&watch_lock);
    return S_OK;
}

static HRESULT WINAPI AEV_GetChannelCount(IAudioEndpointVolumeEx *iface, UINT *count)
{
    TRACE("(%p)->(%p)\n", iface, count);
    if (!count)
        return E_POINTER;
    FIXME("stub\n");
    return E_NOTIMPL;
}

static HRESULT WINAPI AEV_SetMasterVolumeLevel(IAudioEndpointVolumeEx *iface, float leveldb, const GUID *ctx)
{
    AEVImpl *This = impl_from_IAudioEndpointVolumeEx(iface);
    float level;

    TRACE("(%p)->(%f,%s)\n", iface, leveldb, debugstr_guid(ctx));

    if(leveldb < -100.f || leveldb > 0.f)
        return E_INVALIDARG;

    /* The system's slider is cubic in amplitude: 60 dB a decade. */
    level = leveldb <= -100.f ? 0.f : powf(10.f, leveldb / 60.f);
    if (SUCCEEDED(IAudioEndpointVolumeEx_SetMasterVolumeLevelScalar(iface, level, ctx)))
        return S_OK;

    This->master_vol = leveldb;

    return S_OK;
}

static HRESULT WINAPI AEV_SetMasterVolumeLevelScalar(IAudioEndpointVolumeEx *iface, float level, const GUID *ctx)
{
    AEVImpl *This = impl_from_IAudioEndpointVolumeEx(iface);
    BOOL mute;
    HRESULT hr;

    TRACE("(%p)->(%f,%s)\n", iface, level, debugstr_guid(ctx));
    if (level < 0.f || level > 1.f)
        return E_INVALIDARG;
    if ((hr = system_volume(This, ENDPOINT_VOLUME_LEVEL, &level, &mute)) == E_NOTIMPL)
    {
        FIXME("stub\n");
        return E_NOTIMPL;
    }
    if (SUCCEEDED(hr))
        notify_change(This, level, mute, ctx);
    return hr;
}

static HRESULT WINAPI AEV_GetMasterVolumeLevel(IAudioEndpointVolumeEx *iface, float *leveldb)
{
    AEVImpl *This = impl_from_IAudioEndpointVolumeEx(iface);
    float level;

    TRACE("(%p)->(%p)\n", iface, leveldb);

    if (!leveldb)
        return E_POINTER;

    if (SUCCEEDED(system_volume(This, 0, &level, NULL)))
    {
        *leveldb = level <= 0.f ? -100.f : max(-100.f, 60.f * log10f(level));
        return S_OK;
    }

    *leveldb = This->master_vol;

    return S_OK;
}

static HRESULT WINAPI AEV_GetMasterVolumeLevelScalar(IAudioEndpointVolumeEx *iface, float *level)
{
    AEVImpl *This = impl_from_IAudioEndpointVolumeEx(iface);

    TRACE("(%p)->(%p)\n", iface, level);
    if (!level)
        return E_POINTER;
    if (SUCCEEDED(system_volume(This, 0, level, NULL)))
        return S_OK;
    FIXME("stub\n");
    *level = 1.0;
    return S_OK;
}

static HRESULT WINAPI AEV_SetChannelVolumeLevel(IAudioEndpointVolumeEx *iface, UINT chan, float leveldb, const GUID *ctx)
{
    TRACE("(%p)->(%f,%s)\n", iface, leveldb, debugstr_guid(ctx));
    FIXME("stub\n");
    return E_NOTIMPL;
}

static HRESULT WINAPI AEV_SetChannelVolumeLevelScalar(IAudioEndpointVolumeEx *iface, UINT chan, float level, const GUID *ctx)
{
    TRACE("(%p)->(%u,%f,%s)\n", iface, chan, level, debugstr_guid(ctx));
    FIXME("stub\n");
    return E_NOTIMPL;
}

static HRESULT WINAPI AEV_GetChannelVolumeLevel(IAudioEndpointVolumeEx *iface, UINT chan, float *leveldb)
{
    TRACE("(%p)->(%u,%p)\n", iface, chan, leveldb);
    if (!leveldb)
        return E_POINTER;
    FIXME("stub\n");
    return E_NOTIMPL;
}

static HRESULT WINAPI AEV_GetChannelVolumeLevelScalar(IAudioEndpointVolumeEx *iface, UINT chan, float *level)
{
    TRACE("(%p)->(%u,%p)\n", iface, chan, level);
    if (!level)
        return E_POINTER;
    FIXME("stub\n");
    return E_NOTIMPL;
}

static HRESULT WINAPI AEV_SetMute(IAudioEndpointVolumeEx *iface, BOOL mute, const GUID *ctx)
{
    AEVImpl *This = impl_from_IAudioEndpointVolumeEx(iface);
    HRESULT ret;
    float level;
    BOOL old;

    TRACE("(%p)->(%u,%s)\n", iface, mute, debugstr_guid(ctx));

    if (SUCCEEDED(system_volume(This, 0, &level, &old)))
    {
        if (old == !!mute)
            return S_FALSE;
        mute = !!mute;
        if (FAILED(ret = system_volume(This, ENDPOINT_VOLUME_MUTE, &level, &mute)))
            return ret;
        notify_change(This, level, mute, ctx);
        return S_OK;
    }

    ret = This->mute == mute ? S_FALSE : S_OK;

    This->mute = mute;

    return ret;
}

static HRESULT WINAPI AEV_GetMute(IAudioEndpointVolumeEx *iface, BOOL *mute)
{
    AEVImpl *This = impl_from_IAudioEndpointVolumeEx(iface);

    TRACE("(%p)->(%p)\n", iface, mute);

    if (!mute)
        return E_POINTER;

    if (SUCCEEDED(system_volume(This, 0, NULL, mute)))
        return S_OK;

    *mute = This->mute;

    return S_OK;
}

static HRESULT WINAPI AEV_GetVolumeStepInfo(IAudioEndpointVolumeEx *iface, UINT *stepsize, UINT *stepcount)
{
    TRACE("(%p)->(%p,%p)\n", iface, stepsize, stepcount);
    if (!stepsize && !stepcount)
        return E_POINTER;
    FIXME("stub\n");
    return E_NOTIMPL;
}

static HRESULT WINAPI AEV_VolumeStepUp(IAudioEndpointVolumeEx *iface, const GUID *ctx)
{
    TRACE("(%p)->(%s)\n", iface, debugstr_guid(ctx));
    FIXME("stub\n");
    return E_NOTIMPL;
}

static HRESULT WINAPI AEV_VolumeStepDown(IAudioEndpointVolumeEx *iface, const GUID *ctx)
{
    TRACE("(%p)->(%s)\n", iface, debugstr_guid(ctx));
    FIXME("stub\n");
    return E_NOTIMPL;
}

static HRESULT WINAPI AEV_QueryHardwareSupport(IAudioEndpointVolumeEx *iface, DWORD *mask)
{
    AEVImpl *This = impl_from_IAudioEndpointVolumeEx(iface);

    TRACE("(%p)->(%p)\n", iface, mask);
    if (!mask)
        return E_POINTER;
    /* win4wine: the system's mixer does the volume and the mute. */
    if (SUCCEEDED(system_volume(This, 0, NULL, NULL)))
    {
        *mask = ENDPOINT_HARDWARE_SUPPORT_VOLUME | ENDPOINT_HARDWARE_SUPPORT_MUTE;
        return S_OK;
    }
    FIXME("stub\n");
    return E_NOTIMPL;
}

static HRESULT WINAPI AEV_GetVolumeRange(IAudioEndpointVolumeEx *iface, float *mindb, float *maxdb, float *inc)
{
    TRACE("(%p)->(%p,%p,%p)\n", iface, mindb, maxdb, inc);

    if (!mindb || !maxdb || !inc)
        return E_POINTER;

    *mindb = -100.f;
    *maxdb = 0.f;
    *inc = 1.f;

    return S_OK;
}

static HRESULT WINAPI AEV_GetVolumeRangeChannel(IAudioEndpointVolumeEx *iface, UINT chan, float *mindb, float *maxdb, float *inc)
{
    TRACE("(%p)->(%p,%p,%p)\n", iface, mindb, maxdb, inc);
    if (!mindb || !maxdb || !inc)
        return E_POINTER;
    FIXME("stub\n");
    return E_NOTIMPL;
}

static const IAudioEndpointVolumeExVtbl AEVImpl_Vtbl = {
    AEV_QueryInterface,
    AEV_AddRef,
    AEV_Release,
    AEV_RegisterControlChangeNotify,
    AEV_UnregisterControlChangeNotify,
    AEV_GetChannelCount,
    AEV_SetMasterVolumeLevel,
    AEV_SetMasterVolumeLevelScalar,
    AEV_GetMasterVolumeLevel,
    AEV_GetMasterVolumeLevelScalar,
    AEV_SetChannelVolumeLevel,
    AEV_SetChannelVolumeLevelScalar,
    AEV_GetChannelVolumeLevel,
    AEV_GetChannelVolumeLevelScalar,
    AEV_SetMute,
    AEV_GetMute,
    AEV_GetVolumeStepInfo,
    AEV_VolumeStepUp,
    AEV_VolumeStepDown,
    AEV_QueryHardwareSupport,
    AEV_GetVolumeRange,
    AEV_GetVolumeRangeChannel
};

HRESULT AudioEndpointVolume_Create(MMDevice *parent, IAudioEndpointVolumeEx **ppv)
{
    AEVImpl *This;

    *ppv = NULL;
    This = calloc(1, sizeof(*This));
    if (!This)
        return E_OUTOFMEMORY;
    This->IAudioEndpointVolumeEx_iface.lpVtbl = &AEVImpl_Vtbl;
    This->ref = 1;
    if (!get_device_name_from_guid(&parent->devguid, &This->device, &This->flow))
        This->device = NULL;

    *ppv = &This->IAudioEndpointVolumeEx_iface;
    return S_OK;
}
