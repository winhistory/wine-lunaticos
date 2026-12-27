/*
 * LanmanServer and LanmanWorkstation Services
 *
 * Copyright 2022 Dmitry Timoshkov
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
#include "winsvc.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(lanman);

/* win4wine: the Workstation service (LanmanWorkstation) too, which does
 * nothing more either; each its own state, in case they share a process. */
struct service
{
    const WCHAR *name;
    SERVICE_STATUS_HANDLE handle;
    HANDLE done_event;
};

static struct service services[] = {{L"LanmanServer"}, {L"LanmanWorkstation"}};

static void svc_update_status(struct service *service, DWORD state)
{
    SERVICE_STATUS status;

    status.dwServiceType = SERVICE_WIN32;
    status.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    status.dwWin32ExitCode = 0;
    status.dwServiceSpecificExitCode = 0;
    status.dwCheckPoint = 0;
    status.dwWaitHint = 0;
    status.dwCurrentState = state;

    SetServiceStatus(service->handle, &status);
}

static DWORD WINAPI svc_handler(DWORD control, DWORD type, void *data, void *context)
{
    struct service *service = context;

    TRACE("%s %#lx\n", debugstr_w(service->name), control);

    switch (control)
    {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN:
        svc_update_status(service, SERVICE_STOP_PENDING);
        SetEvent(service->done_event);
        break;

    default:
        svc_update_status(service, SERVICE_RUNNING);
        break;
    }
    return NO_ERROR;
}

void WINAPI ServiceMain(DWORD argc, LPWSTR *argv)
{
    struct service *service = &services[0];
    unsigned int i;

    for (i = 0; argc && i < ARRAY_SIZE(services); i++)
        if (!wcsicmp(argv[0], services[i].name)) service = &services[i];

    TRACE("Starting %s\n", debugstr_w(service->name));

    service->handle = RegisterServiceCtrlHandlerExW(service->name, svc_handler, service);
    if (!service->handle)
    {
        ERR("RegisterServiceCtrlHandler error %ld\n", GetLastError());
        return;
    }

    svc_update_status(service, SERVICE_START_PENDING);
    service->done_event = CreateEventW(NULL, TRUE, FALSE, NULL);

    svc_update_status(service, SERVICE_RUNNING);
    WaitForSingleObject(service->done_event, INFINITE);
    CloseHandle(service->done_event);

    svc_update_status(service, SERVICE_STOPPED);

    TRACE("Exiting %s\n", debugstr_w(service->name));
}
