/*
 * Tests for w32time.dll
 *
 * Copyright 2026 win4wine contributors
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
#include "winsvc.h"
#include "wine/test.h"

/* MS-W32T 2.2.17 */
typedef struct
{
    UINT32 ulSize;
    UINT32 eLeapIndicator;
    UINT32 nStratum;
    INT32 nPollInterval;
    UINT32 refidSource;
    UINT64 qwLastSyncTicks;
    INT64 toRootDelay;
    UINT64 tpRootDispersion;
    INT32 nClockPrecision;
    WCHAR *wszSource;
    INT64 toSysPhaseOffset;
    UINT32 ulLcState;
    UINT32 ulTSFlags;
    UINT32 ulClockRate;
    UINT32 ulNetlogonServiceBits;
    UINT32 eLastSyncResult;
    UINT64 tpTimeLastGoodSync;
    UINT32 cEntries;
    void *pEntries;
} W32TIME_STATUS_INFO;

typedef struct
{
    UINT32 ulSize;
    UINT32 ulResolveAttempts;
    UINT64 u64TimeRemaining;
    UINT64 u64LastSuccessfulSync;
    UINT32 ulLastSyncError;
    UINT32 ulLastSyncErrorMsgId;
    UINT32 ulValidDataCounter;
    UINT32 ulAuthTypeMsgId;
    WCHAR *wszUniqueName;
    BYTE ulMode, ulStratum, ulReachability, ulPeerPollInterval, ulHostPollInterval;
} W32TIME_NTP_PEER_INFO;

typedef struct
{
    UINT32 ulSize;
    UINT32 ulError;
    UINT32 ulErrorMsgId;
    UINT32 cPeerInfo;
    W32TIME_NTP_PEER_INFO *pPeerInfo;
} W32TIME_NTP_PROVIDER_DATA;

static HRESULT (WINAPI *pW32TimeQueryConfig)(DWORD, DWORD *, BYTE *, DWORD *);
static HRESULT (WINAPI *pW32TimeSetConfig)(DWORD, DWORD, const BYTE *, DWORD);
static DWORD (WINAPI *pW32TimeQueryStatus)(const WCHAR *, W32TIME_STATUS_INFO **);
static DWORD (WINAPI *pW32TimeQueryNTPProviderStatus)(const WCHAR *, DWORD, const WCHAR *, W32TIME_NTP_PROVIDER_DATA **);
static void (WINAPI *pW32TimeBufferFree)(void *);

static BOOL service_running(void)
{
    SC_HANDLE manager, service;
    SERVICE_STATUS status;
    BOOL ret = FALSE;

    if (!(manager = OpenSCManagerW( NULL, NULL, SC_MANAGER_CONNECT ))) return FALSE;
    if ((service = OpenServiceW( manager, L"W32Time", SERVICE_QUERY_STATUS )))
    {
        ret = QueryServiceStatus( service, &status ) && status.dwCurrentState == SERVICE_RUNNING;
        CloseServiceHandle( service );
    }
    CloseServiceHandle( manager );
    return ret;
}

static void test_config(void)
{
    BYTE buf[0x1048], saved[0x1048];
    DWORD type, size, saved_size;
    HRESULT hr;

    /* Windows 7 answers an administrator, with the service running or not */
    type = 0xdead;
    size = sizeof(buf);
    hr = pW32TimeQueryConfig( 0, &type, buf, &size );
    if (hr == E_ACCESSDENIED)
    {
        skip( "not an administrator\n" );
        return;
    }
    ok( hr == S_OK, "got %#lx\n", hr );
    ok( type == REG_DWORD, "got type %lu\n", type );
    ok( size == sizeof(DWORD), "got size %lu\n", size );

    type = 0xdead;
    saved_size = sizeof(saved);
    hr = pW32TimeQueryConfig( 1, &type, saved, &saved_size );
    ok( hr == S_OK, "got %#lx\n", hr );
    ok( type == REG_SZ, "got type %lu\n", type );
    ok( saved_size == (lstrlenW( (WCHAR *)saved ) + 1) * sizeof(WCHAR), "got size %lu\n", saved_size );

    /* too small: the size needed */
    size = 2;
    hr = pW32TimeQueryConfig( 1, &type, buf, &size );
    ok( hr == HRESULT_FROM_WIN32( ERROR_MORE_DATA ), "got %#lx\n", hr );
    ok( size == saved_size, "got size %lu, expected %lu\n", size, saved_size );

    /* 2 to 5: values that Windows 7 does not set */
    type = 0xdead;
    size = sizeof(buf);
    hr = pW32TimeQueryConfig( 2, &type, buf, &size );
    ok( hr == HRESULT_FROM_WIN32( ERROR_FILE_NOT_FOUND ), "got %#lx\n", hr );
    ok( type == REG_NONE, "got type %lu\n", type );

    size = sizeof(buf);
    hr = pW32TimeQueryConfig( 6, &type, buf, &size );
    ok( hr == HRESULT_FROM_WIN32( ERROR_NOT_FOUND ), "got %#lx\n", hr );
    hr = pW32TimeSetConfig( 7, REG_SZ, saved, saved_size );
    ok( hr == HRESULT_FROM_WIN32( ERROR_NOT_FOUND ), "got %#lx\n", hr );

    hr = pW32TimeSetConfig( 1, REG_SZ, saved, saved_size );
    ok( hr == S_OK, "got %#lx\n", hr );
    size = sizeof(buf);
    hr = pW32TimeQueryConfig( 1, &type, buf, &size );
    ok( hr == S_OK, "got %#lx\n", hr );
    ok( !lstrcmpW( (WCHAR *)buf, (WCHAR *)saved ), "got %s\n", wine_dbgstr_w( (WCHAR *)buf ) );
}

static void test_status(void)
{
    W32TIME_NTP_PROVIDER_DATA *provider = (void *)0xdeadbeef;
    W32TIME_STATUS_INFO *status = (void *)0xdeadbeef;
    DWORD ret;

    if (!service_running())
    {
        ret = pW32TimeQueryStatus( NULL, &status );
        ok( ret == RPC_S_UNKNOWN_IF, "got %lu\n", ret );
        ret = pW32TimeQueryNTPProviderStatus( NULL, 0, L"NtpClient", &provider );
        ok( ret == RPC_S_UNKNOWN_IF, "got %lu\n", ret );
        skip( "the Windows Time service does not run\n" );
        return;
    }

    ret = pW32TimeQueryStatus( NULL, &status );
    ok( !ret, "got %lu\n", ret );
    if (ret) return;
    ok( status->ulSize == sizeof(*status), "got size %u\n", status->ulSize );
    ok( status->eLeapIndicator <= 3, "got leap indicator %u\n", status->eLeapIndicator );
    ok( status->eLastSyncResult <= 4, "got result %u\n", status->eLastSyncResult );
    ok( status->wszSource && status->wszSource[0], "no source\n" );
    ok( status->ulClockRate, "no clock rate\n" );
    ok( !status->cEntries && !status->pEntries, "got %u entries %p\n", status->cEntries, status->pEntries );
    if (!status->eLastSyncResult)
        ok( status->qwLastSyncTicks, "no time of the last synchronization\n" );
    pW32TimeBufferFree( status );

    ret = pW32TimeQueryNTPProviderStatus( NULL, 0, L"Unknown", &provider );
    ok( ret == HRESULT_FROM_WIN32( ERROR_NOT_FOUND ), "got %#lx\n", ret );

    ret = pW32TimeQueryNTPProviderStatus( NULL, 0, L"NtpClient", &provider );
    if (ret == HRESULT_FROM_WIN32( ERROR_NOT_FOUND ))
    {
        /* Windows 7: the provider has not started (no network yet) */
        skip( "the NTP client does not run\n" );
        return;
    }
    ok( !ret, "got %#lx\n", ret );
    if (ret) return;
    ok( provider->ulSize == sizeof(*provider), "got size %u\n", provider->ulSize );
    if (provider->cPeerInfo)
    {
        ok( provider->pPeerInfo->ulSize == sizeof(*provider->pPeerInfo), "got size %u\n",
            provider->pPeerInfo->ulSize );
        ok( provider->pPeerInfo->wszUniqueName != NULL, "no name\n" );
    }
    pW32TimeBufferFree( provider );
}

START_TEST(w32time)
{
    HMODULE module = LoadLibraryW( L"w32time.dll" );

    if (!module)
    {
        win_skip( "no w32time.dll\n" );
        return;
    }
    pW32TimeQueryConfig = (void *)GetProcAddress( module, "W32TimeQueryConfig" );
    pW32TimeSetConfig = (void *)GetProcAddress( module, "W32TimeSetConfig" );
    pW32TimeQueryStatus = (void *)GetProcAddress( module, "W32TimeQueryStatus" );
    pW32TimeQueryNTPProviderStatus = (void *)GetProcAddress( module, "W32TimeQueryNTPProviderStatus" );
    pW32TimeBufferFree = (void *)GetProcAddress( module, "W32TimeBufferFree" );
    if (!pW32TimeQueryConfig || !pW32TimeQueryStatus)
    {
        win_skip( "W32TimeQueryConfig or W32TimeQueryStatus is missing\n" );
        return;
    }
    test_config();
    test_status();
}
