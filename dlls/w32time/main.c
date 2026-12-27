/*
 * Windows Time service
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

/* Windows' time service (W32Time) keeps the clock in step with network time
 * servers, and Date and Time's Internet Time asks it how it does, through
 * w32time.dll. On Linux the system does that (systemd-timesyncd or another
 * NTP client that systemd-timedated drives): this service only stands for
 * it. In a win4wine session (WIN4WINE_SETTINGS names the session's settings
 * helper, session/settings.c), the service's settings are the Linux
 * system's: whether it synchronizes (Parameters\Type, NTP or NoSync) and the
 * server it uses (Parameters\NtpServer, and the one selected in
 * DateTime\Servers). A change to Type changes Linux's, however Date and Time
 * makes it: XP's and Windows 7's tell the service (PARAMCHANGE, or a stop to
 * turn it off, a start to turn it on), ReactOS's only writes the registry.
 * Another server is not taken: the registry goes back to Linux's. Update Now
 * asks Linux to synchronize. Elsewhere the status comes from
 * systemd-timesyncd's files and nothing changes on Linux. */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#define WIN32_LEAN_AND_MEAN
#include "windef.h"
#include "winbase.h"
#include "winnls.h"
#include "winternl.h"
#include "winreg.h"
#include "winsvc.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(w32time);

#define PARAMETERS L"System\\CurrentControlSet\\Services\\W32Time\\Parameters"
#define NTP_CLIENT L"System\\CurrentControlSet\\Services\\W32Time\\TimeProviders\\NtpClient"
#define SERVERS    L"Software\\Microsoft\\Windows\\CurrentVersion\\DateTime\\Servers"
/* what the service last took from the Linux system */
#define MIRROR     L"Software\\Wine\\W32Time"

/* What Windows 7's w32time.dll gives (measured with a probe). */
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
    BYTE ulMode;
    BYTE ulStratum;
    BYTE ulReachability;
    BYTE ulPeerPollInterval;
    BYTE ulHostPollInterval;
} W32TIME_NTP_PEER_INFO;

typedef struct
{
    UINT32 ulSize;
    UINT32 ulError;
    UINT32 ulErrorMsgId;
    UINT32 cPeerInfo;
    W32TIME_NTP_PEER_INFO *pPeerInfo;
} W32TIME_NTP_PROVIDER_DATA;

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

enum { RESYNC_SUCCESS, RESYNC_NO_DATA };

#define TICKS_PER_SECOND 10000000
#define TICKS_1601_TO_1970 ((ULONGLONG)11644473600 * TICKS_PER_SECOND)

/* The Linux system's time synchronization. */
struct linux_ntp
{
    BOOL can;           /* it has an NTP client */
    BOOL enabled;       /* that runs */
    BOOL synchronized;  /* the clock is synchronized */
    char server[256];   /* the server in use, or "" */
    ULONGLONG last;     /* the last synchronization (seconds since 1970), or 0 */
    ULONGLONG poll;     /* seconds between synchronizations, or 0 */
};

static BOOL settings_helper( char *helper, DWORD size )
{
    DWORD len = GetEnvironmentVariableA( "WIN4WINE_SETTINGS", helper, size );
    return len && len < size;
}

/* Whether this runs in a win4wine session. */
static BOOL in_session(void)
{
    return GetEnvironmentVariableA( "WIN4WINE_SETTINGS", NULL, 0 ) > 1;
}

/* Run the settings helper with ARG1 and ARG2 (or none); its exit status, or -1. */
static int run_helper( const char *arg1, const char *arg2, BOOL wait )
{
    char helper[1024], *argv[4];

    if (!settings_helper( helper, sizeof(helper) )) return -1;
    argv[0] = helper;
    argv[1] = (char *)arg1;
    argv[2] = (char *)arg2;
    argv[3] = NULL;
    return __wine_unix_spawnvp( argv, wait );
}

static ULONGLONG file_mtime( const WCHAR *path, BOOL *exists )
{
    WIN32_FILE_ATTRIBUTE_DATA data;
    ULARGE_INTEGER time;

    if (!(*exists = GetFileAttributesExW( path, GetFileExInfoStandard, &data ))) return 0;
    time.LowPart = data.ftLastWriteTime.dwLowDateTime;
    time.HighPart = data.ftLastWriteTime.dwHighDateTime;
    return time.QuadPart > TICKS_1601_TO_1970 ? (time.QuadPart - TICKS_1601_TO_1970) / TICKS_PER_SECOND : 0;
}

/* The state as "settings ntp-status" writes it, or else as
 * systemd-timesyncd leaves it in its files. */
static void get_linux_ntp( struct linux_ntp *ntp )
{
    WCHAR dir[MAX_PATH], name[MAX_PATH];
    char line[512], *unix_name;
    BOOL exists;
    FILE *file;

    memset( ntp, 0, sizeof(*ntp) );
    /* in Windows' Temp: a service's TEMP names the profile with a variable
     * that is not expanded */
    if (in_session() && GetSystemWindowsDirectoryW( dir, MAX_PATH - 6 ))
    {
        lstrcatW( dir, L"\\Temp" );
        CreateDirectoryW( dir, NULL );
        if (!GetTempFileNameW( dir, L"ntp", 0, name ))
            WARN( "no temporary file in %s: %lu\n", debugstr_w(dir), GetLastError() );
        else if ((unix_name = wine_get_unix_file_name( name )))
        {
            int status = run_helper( "ntp-status", unix_name, TRUE );

            HeapFree( GetProcessHeap(), 0, unix_name );
            if (status) WARN( "settings helper failed: %d\n", status );
            else if (!(file = _wfopen( name, L"r" ))) WARN( "cannot read %s\n", debugstr_w(name) );
            else
            {
                while (fgets( line, sizeof(line), file ))
                {
                    line[strcspn( line, "\r\n" )] = 0;
                    if (!strncmp( line, "can=", 4 )) ntp->can = atoi( line + 4 );
                    else if (!strncmp( line, "enabled=", 8 )) ntp->enabled = atoi( line + 8 );
                    else if (!strncmp( line, "synchronized=", 13 )) ntp->synchronized = atoi( line + 13 );
                    else if (!strncmp( line, "last=", 5 )) ntp->last = _strtoui64( line + 5, NULL, 10 );
                    else if (!strncmp( line, "poll=", 5 )) ntp->poll = _strtoui64( line + 5, NULL, 10 );
                    else if (!strncmp( line, "server=", 7 )) lstrcpynA( ntp->server, line + 7, sizeof(ntp->server) );
                }
                fclose( file );
                DeleteFileW( name );
                TRACE( "can %d enabled %d synchronized %d server %s last %I64u\n", ntp->can, ntp->enabled,
                       ntp->synchronized, debugstr_a(ntp->server), ntp->last );
                return;
            }
            DeleteFileW( name );
        }
    }
    /* no session: systemd-timesyncd's files */
    file_mtime( L"\\\\?\\unix\\run\\systemd\\timesync", &exists );
    ntp->can = ntp->enabled = exists;
    file_mtime( L"\\\\?\\unix\\run\\systemd\\timesync\\synchronized", &ntp->synchronized );
    ntp->last = file_mtime( L"\\\\?\\unix\\var\\lib\\systemd\\timesync\\clock", &exists );
}

/* VIEW: 0, or the registry of 32-bit or 64-bit programs (KEY_WOW64_32KEY, KEY_WOW64_64KEY) */
static WCHAR *get_view_string( const WCHAR *key, const WCHAR *value, REGSAM view )
{
    DWORD size = 0;
    WCHAR *ret = NULL;
    HKEY hkey;

    if (RegOpenKeyExW( HKEY_LOCAL_MACHINE, key, 0, KEY_QUERY_VALUE | view, &hkey )) return NULL;
    if (!RegGetValueW( hkey, NULL, value, RRF_RT_REG_SZ, NULL, NULL, &size ) && (ret = malloc( size )) &&
        RegGetValueW( hkey, NULL, value, RRF_RT_REG_SZ, NULL, ret, &size ))
    {
        free( ret );
        ret = NULL;
    }
    RegCloseKey( hkey );
    return ret;
}

static WCHAR *get_string( const WCHAR *key, const WCHAR *value )
{
    return get_view_string( key, value, 0 );
}

/* Only a change: the service watches the key it writes. */
static void set_view_string( const WCHAR *key, const WCHAR *value, const WCHAR *data, REGSAM view )
{
    WCHAR *current = get_view_string( key, value, view );
    HKEY hkey;

    if ((!current || wcscmp( current, data )) &&
        !RegCreateKeyExW( HKEY_LOCAL_MACHINE, key, 0, NULL, 0, KEY_SET_VALUE | view, NULL, &hkey, NULL ))
    {
        RegSetValueExW( hkey, value, 0, REG_SZ, (const BYTE *)data, (lstrlenW( data ) + 1) * sizeof(WCHAR) );
        RegCloseKey( hkey );
    }
    free( current );
}

static void set_string( const WCHAR *key, const WCHAR *value, const WCHAR *data )
{
    set_view_string( key, value, data, 0 );
}

/* SERVER in Internet Time's list, and selected. */
static void select_server( const WCHAR *server, REGSAM view )
{
    WCHAR name[16], *value;
    BOOL found = FALSE;
    DWORD i;

    for (i = 1; i < 100; i++)
    {
        swprintf( name, ARRAY_SIZE(name), L"%lu", i );
        if (!(value = get_view_string( SERVERS, name, view ))) break;
        found = !wcsicmp( value, server );
        free( value );
        if (found) break;
    }
    if (i == 100) return;
    if (!found) set_view_string( SERVERS, name, server, view );
    /* Internet Time names the server that the default value selects */
    set_view_string( SERVERS, NULL, name, view );
}

/* Whether Parameters\Type says to synchronize. */
static BOOL type_synchronizes(void)
{
    WCHAR *type = get_string( PARAMETERS, L"Type" );
    BOOL ret = !type || wcsicmp( type, L"NoSync" );

    free( type );
    return ret;
}

/* The Linux system's settings in the registry, where Date and Time reads them:
 * whether it synchronizes, and its server as the one configured and as one of
 * those that Date and Time offers. */
static void registry_from_linux( const struct linux_ntp *ntp )
{
    WCHAR server[256], entry[300], *value;

    set_string( PARAMETERS, L"Type", ntp->enabled ? L"NTP" : L"NoSync" );
    set_string( MIRROR, L"LinuxType", ntp->enabled ? L"NTP" : L"NoSync" );
    if (ntp->server[0])
    {
        MultiByteToWideChar( CP_UTF8, 0, ntp->server, -1, server, ARRAY_SIZE(server) );
        set_string( MIRROR, L"LinuxServer", server );
    }
    /* a client that is off names none: the one it had */
    else if ((value = get_string( MIRROR, L"LinuxServer" )))
    {
        lstrcpynW( server, value, ARRAY_SIZE(server) );
        free( value );
    }
    else return;
    swprintf( entry, ARRAY_SIZE(entry), L"%s,0x9", server );
    set_string( PARAMETERS, L"NtpServer", entry );

    /* 64-bit and 32-bit Date and Time (XP's and ReactOS's) see their own */
    select_server( server, KEY_WOW64_64KEY );
    select_server( server, KEY_WOW64_32KEY );
}

/* Whether the service runs, as the clients ask through RPC on Windows. */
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

static SERVICE_STATUS_HANDLE service_handle;
static HANDLE stop_event, change_event;
static BOOL stopped;  /* by SERVICE_CONTROL_STOP, not at the end of the session */

static void set_state( DWORD state )
{
    SERVICE_STATUS status = { 0 };

    status.dwServiceType  = SERVICE_WIN32_SHARE_PROCESS;
    status.dwCurrentState = state;
    if (state == SERVICE_RUNNING)
        status.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_PARAMCHANGE;
    SetServiceStatus( service_handle, &status );
}

static DWORD WINAPI service_handler( DWORD ctrl, DWORD event_type, void *event_data, void *context )
{
    switch (ctrl)
    {
    case SERVICE_CONTROL_STOP:
        stopped = TRUE;
        /* fall through */
    case SERVICE_CONTROL_SHUTDOWN:
        TRACE( "shutting down\n" );
        set_state( SERVICE_STOP_PENDING );
        SetEvent( stop_event );
        return NO_ERROR;
    case SERVICE_CONTROL_PARAMCHANGE:
        /* the settings changed: in the service's thread, as the helper may
         * wait for a password */
        SetEvent( change_event );
        return NO_ERROR;
    case SERVICE_CONTROL_INTERROGATE:
        set_state( SERVICE_RUNNING );
        return NO_ERROR;
    default:
        return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

/* Parameters\Type changed: the Linux system synchronizes or stops, then the
 * registry has what it does (it may have refused). */
static void apply_settings(void)
{
    struct linux_ntp ntp;
    BOOL want = type_synchronizes();

    get_linux_ntp( &ntp );
    TRACE( "synchronize %d, Linux %d\n", want, ntp.enabled );
    if (want != ntp.enabled && ntp.can)
    {
        run_helper( "ntp", want ? "on" : "off", TRUE );
        get_linux_ntp( &ntp );
    }
    registry_from_linux( &ntp );
}

/* Date and Time makes it start on demand (XP) or disables it (Windows 7)
 * when it turns synchronization off, as Windows 7's starts when the network
 * comes up; this one takes the Linux settings at each logon */
static void start_automatically(void)
{
    SC_HANDLE manager, service;

    if (!(manager = OpenSCManagerW( NULL, NULL, SC_MANAGER_CONNECT ))) return;
    if ((service = OpenServiceW( manager, L"W32Time", SERVICE_CHANGE_CONFIG )))
    {
        ChangeServiceConfigW( service, SERVICE_NO_CHANGE, SERVICE_AUTO_START, SERVICE_NO_CHANGE,
                              NULL, NULL, NULL, NULL, NULL, NULL, NULL );
        CloseServiceHandle( service );
    }
    CloseServiceHandle( manager );
}

/* At the start: the Linux system's settings, if they changed since the
 * service last took them; otherwise the registry's, which Date and Time
 * changes before it starts the service (it stops it to turn
 * synchronization off). */
static void start_settings(void)
{
    struct linux_ntp ntp;
    WCHAR *mirror = get_string( MIRROR, L"LinuxType" );
    BOOL linux_changed;

    start_automatically();
    get_linux_ntp( &ntp );
    linux_changed = !mirror || wcscmp( mirror, ntp.enabled ? L"NTP" : L"NoSync" );
    free( mirror );
    TRACE( "Linux changed %d\n", linux_changed );
    if (linux_changed) registry_from_linux( &ntp );
    else apply_settings();
}

/***********************************************************************
 *		SvchostEntry_W32Time (w32time.@)
 */
void WINAPI SvchostEntry_W32Time( DWORD argc, WCHAR **argv )
{
    HANDLE events[3], registry_event;
    HKEY parameters;

    TRACE( "starting service, in session %d\n", in_session() );

    stop_event = CreateEventW( NULL, TRUE, FALSE, NULL );
    change_event = CreateEventW( NULL, FALSE, FALSE, NULL );
    registry_event = CreateEventW( NULL, FALSE, FALSE, NULL );
    if (!(service_handle = RegisterServiceCtrlHandlerExW( L"W32Time", service_handler, NULL ))) return;

    set_state( SERVICE_RUNNING );
    if (in_session()) start_settings();

    /* ReactOS's Date and Time writes Parameters\Type and does not tell the
     * service, as XP's and Windows 7's do (SERVICE_CONTROL_PARAMCHANGE) */
    if (RegOpenKeyExW( HKEY_LOCAL_MACHINE, PARAMETERS, 0, KEY_NOTIFY, &parameters )) parameters = NULL;
    events[0] = stop_event;
    events[1] = change_event;
    events[2] = registry_event;
    for (;;)
    {
        if (parameters) RegNotifyChangeKeyValue( parameters, FALSE, REG_NOTIFY_CHANGE_LAST_SET, registry_event, TRUE );
        if (WaitForMultipleObjects( parameters ? 3 : 2, events, FALSE, INFINITE ) != WAIT_OBJECT_0)
        {
            if (in_session()) apply_settings();
            continue;
        }
        if (!stopped || !in_session()) break;
        /* Date and Time stops the service to turn synchronization off; when
         * Linux does not (the password was not given), the service goes on,
         * as Date and Time shows synchronization by it running */
        apply_settings();
        if (!type_synchronizes()) break;
        TRACE( "Linux still synchronizes, running again\n" );
        stopped = FALSE;
        ResetEvent( stop_event );
        set_state( SERVICE_RUNNING );
        start_automatically();
    }
    if (parameters) RegCloseKey( parameters );

    set_state( SERVICE_STOPPED );
    CloseHandle( registry_event );
    CloseHandle( change_event );
    CloseHandle( stop_event );
    TRACE( "service stopped\n" );
}

/***********************************************************************
 *		W32TimeBufferFree (w32time.@)
 */
void WINAPI W32TimeBufferFree( void *buffer )
{
    free( buffer );
}

/***********************************************************************
 *		W32TimeQueryNTPProviderStatus (w32time.@)
 *
 * The NTP client's status, with one peer: the server configured, when the
 * Linux system last synchronized, and whether it is synchronized.
 */
DWORD WINAPI W32TimeQueryNTPProviderStatus( const WCHAR *server, DWORD flags, const WCHAR *provider,
                                            W32TIME_NTP_PROVIDER_DATA **data )
{
    W32TIME_NTP_PROVIDER_DATA *ret;
    W32TIME_NTP_PEER_INFO *peer;
    struct linux_ntp ntp;
    WCHAR *name;
    DWORD size;

    TRACE( "%s, %#lx, %s, %p\n", debugstr_w(server), flags, debugstr_w(provider), data );

    if (!service_running()) return RPC_S_UNKNOWN_IF;
    if (!provider || wcsicmp( provider, L"NtpClient" )) return HRESULT_FROM_WIN32( ERROR_NOT_FOUND );

    if (!(name = get_string( PARAMETERS, L"NtpServer" ))) name = wcsdup( L"" );
    size = sizeof(*ret) + sizeof(*peer) + (lstrlenW( name ) + 1) * sizeof(WCHAR);
    if (!(ret = calloc( 1, size )))
    {
        free( name );
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    get_linux_ntp( &ntp );

    peer = (W32TIME_NTP_PEER_INFO *)(ret + 1);
    ret->ulSize = sizeof(*ret);
    ret->cPeerInfo = 1;
    ret->pPeerInfo = peer;
    peer->ulSize = sizeof(*peer);
    peer->ulResolveAttempts = 1;
    if (ntp.last)
    {
        FILETIME now;
        ULONGLONG current, next = (ntp.last + ntp.poll) * TICKS_PER_SECOND + TICKS_1601_TO_1970;

        GetSystemTimeAsFileTime( &now );
        current = (ULONGLONG)now.dwHighDateTime << 32 | now.dwLowDateTime;
        peer->u64LastSuccessfulSync = ntp.last * TICKS_PER_SECOND + TICKS_1601_TO_1970;
        /* Internet Time gives the next synchronization from this */
        if (ntp.enabled && next > current) peer->u64TimeRemaining = next - current;
    }
    if (!ntp.synchronized) peer->ulLastSyncError = HRESULT_FROM_WIN32( ERROR_TIMEOUT );
    peer->wszUniqueName = (WCHAR *)(peer + 1);
    lstrcpyW( peer->wszUniqueName, name );
    free( name );
    *data = ret;
    return ERROR_SUCCESS;
}

/***********************************************************************
 *		W32TimeQueryStatus (w32time.@)
 *
 * The service's status (MS-W32T W32TimeQueryStatus): synchronized with the
 * server configured when the Linux system is, otherwise what Windows 7 gives
 * before its first synchronization (the local clock, no data).
 */
DWORD WINAPI W32TimeQueryStatus( const WCHAR *server, W32TIME_STATUS_INFO **status )
{
    static const WCHAR local_clock[] = L"Local CMOS Clock";
    W32TIME_STATUS_INFO *ret;
    struct linux_ntp ntp;
    WCHAR *source = NULL;
    DWORD size;

    TRACE( "%s, %p\n", debugstr_w(server), status );

    if (!service_running()) return RPC_S_UNKNOWN_IF;
    get_linux_ntp( &ntp );
    /* synchronized: by the client, at a known time */
    if (!ntp.last) ntp.synchronized = FALSE;
    if (ntp.synchronized && !(source = get_string( PARAMETERS, L"NtpServer" ))) source = wcsdup( L"" );
    if (!source) source = wcsdup( local_clock );
    size = sizeof(*ret) + (lstrlenW( source ) + 1) * sizeof(WCHAR);
    if (!(ret = calloc( 1, size )))
    {
        free( source );
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    ret->ulSize = sizeof(*ret);
    ret->eLeapIndicator = ntp.synchronized ? 0 : 3;  /* 3: not synchronized */
    ret->nStratum = ntp.synchronized ? 2 : 0;
    ret->nPollInterval = 10;
    ret->nClockPrecision = -6;
    ret->ulClockRate = 156001;
    ret->eLastSyncResult = ntp.synchronized ? RESYNC_SUCCESS : RESYNC_NO_DATA;
    if (ntp.last)
    {
        FILETIME now;
        ULONGLONG last = ntp.last * TICKS_PER_SECOND + TICKS_1601_TO_1970, current;

        GetSystemTimeAsFileTime( &now );
        current = (ULONGLONG)now.dwHighDateTime << 32 | now.dwLowDateTime;
        ret->qwLastSyncTicks = last;  /* when, as a FILETIME */
        ret->tpTimeLastGoodSync = current > last ? current - last : 0;  /* how long ago */
    }
    /* Windows gives the time since it started when it has not synchronized yet */
    else ret->tpTimeLastGoodSync = GetTickCount64() * 10000;
    ret->wszSource = (WCHAR *)(ret + 1);
    lstrcpyW( ret->wszSource, source );
    free( source );
    *status = ret;
    return ERROR_SUCCESS;
}

/***********************************************************************
 *		W32TimeSyncNow (w32time.@)
 *
 * Has the Linux system synchronize now; with WAIT, whether it did
 * (ResyncResult_Success or ResyncResult_NoData).
 */
DWORD WINAPI W32TimeSyncNow( const WCHAR *computer, ULONG wait, ULONG flags )
{
    TRACE( "%s, %lu, %#lx\n", debugstr_w(computer), wait, flags );

    if (!service_running()) return RPC_S_UNKNOWN_IF;
    if (!wait)
    {
        run_helper( "ntp-sync", NULL, FALSE );
        return RESYNC_SUCCESS;
    }
    return run_helper( "ntp-sync", NULL, TRUE ) ? RESYNC_NO_DATA : RESYNC_SUCCESS;
}

/* The settings that W32TimeQueryConfig and W32TimeSetConfig know (Windows 7:
 * 0 and 1; 2 to 5 are values that it does not set). */
static const struct
{
    const WCHAR *key, *value;
    DWORD type;
} config[] =
{
    { NTP_CLIENT, L"SpecialPollInterval", REG_DWORD },
    { PARAMETERS, L"NtpServer", REG_SZ },
};

/***********************************************************************
 *		W32TimeQueryConfig (w32time.@)
 */
HRESULT WINAPI W32TimeQueryConfig( DWORD property, DWORD *type, BYTE *data, DWORD *size )
{
    DWORD needed, poll = 604800;
    LSTATUS status;

    TRACE( "%lu, %p, %p, %p\n", property, type, data, size );

    /* the registry's, running or not (Date and Time sets them before it
     * starts the service) */
    if (property >= 6) return HRESULT_FROM_WIN32( ERROR_NOT_FOUND );
    if (property >= ARRAY_SIZE(config))
    {
        *type = REG_NONE;
        return HRESULT_FROM_WIN32( ERROR_FILE_NOT_FOUND );
    }

    *type = config[property].type;
    needed = 0;
    status = RegGetValueW( HKEY_LOCAL_MACHINE, config[property].key, config[property].value,
                           RRF_RT_REG_SZ | RRF_RT_REG_DWORD, NULL, NULL, &needed );
    if (status && property == 0)
    {
        /* the interval Windows 7 has */
        if (*size < sizeof(poll))
        {
            *size = sizeof(poll);
            return HRESULT_FROM_WIN32( ERROR_MORE_DATA );
        }
        memcpy( data, &poll, sizeof(poll) );
        *size = sizeof(poll);
        return S_OK;
    }
    if (status) return HRESULT_FROM_WIN32( status );
    if (*size < needed)
    {
        *size = needed;
        return HRESULT_FROM_WIN32( ERROR_MORE_DATA );
    }
    status = RegGetValueW( HKEY_LOCAL_MACHINE, config[property].key, config[property].value,
                           RRF_RT_REG_SZ | RRF_RT_REG_DWORD, NULL, data, size );
    return HRESULT_FROM_WIN32( status );
}

/***********************************************************************
 *		W32TimeSetConfig (w32time.@)
 */
HRESULT WINAPI W32TimeSetConfig( DWORD property, DWORD type, const BYTE *data, DWORD size )
{
    TRACE( "%lu, %lu, %p, %lu\n", property, type, data, size );

    if (property >= ARRAY_SIZE(config)) return HRESULT_FROM_WIN32( ERROR_NOT_FOUND );
    /* as Windows 7, with the type given */
    return HRESULT_FROM_WIN32( RegSetKeyValueW( HKEY_LOCAL_MACHINE, config[property].key, config[property].value,
                                                type, data, size ) );
}
