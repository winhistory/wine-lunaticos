/*
 * SASec RPC API: the accounts tasks run under
 *
 * Copyright 2026 Claude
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

/* Every task runs as the user the service runs as: Wine cannot start a process
 * as another one. So there is nothing to keep, a password least of all: that
 * user (and the local system, which is the same one here) is accepted, others
 * are refused, and asked for the account of a task, the answer is that user. */

#include <stdarg.h>

#include "windef.h"
#include "winbase.h"
#include "winerror.h"
#include "sasec.h"
#include "wine/debug.h"

#include "schedsvc_private.h"

WINE_DEFAULT_DEBUG_CHANNEL(schedsvc);

static HRESULT check_job_name(const WCHAR *name, HRESULT missing)
{
    WCHAR path[MAX_PATH];
    DWORD attrs;

    if (!name || !name[0] || wcspbrk(name, L"\\/:")) return missing;
    if (GetWindowsDirectoryW(path, MAX_PATH) + lstrlenW(name) + ARRAY_SIZE(L"\\Tasks\\") > MAX_PATH) return missing;
    lstrcatW(path, L"\\Tasks\\");
    lstrcatW(path, name);
    attrs = GetFileAttributesW(path);
    return attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) ? missing : S_OK;
}

static HRESULT get_current_user(TOKEN_USER *user, DWORD size)
{
    HANDLE token;
    BOOL ret;

    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return HRESULT_FROM_WIN32(GetLastError());
    ret = GetTokenInformation(token, TokenUser, user, size, &size);
    CloseHandle(token);
    return ret ? S_OK : HRESULT_FROM_WIN32(GetLastError());
}

static HRESULT check_account(const WCHAR *account)
{
    BYTE user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE], sid[SECURITY_MAX_SID_SIZE];
    DWORD sid_size = sizeof(sid), domain_size = MAX_BUFFER_SIZE;
    WCHAR domain[MAX_BUFFER_SIZE];
    SID_NAME_USE use;
    HRESULT hr;

    if (!account[0]) return S_OK; /* the local system */
    if (!LookupAccountNameW(NULL, account, sid, &sid_size, domain, &domain_size, &use))
    {
        WARN("no account %s\n", debugstr_w(account));
        return SCHED_E_ACCOUNT_NAME_NOT_FOUND;
    }
    if ((hr = get_current_user((TOKEN_USER *)user, sizeof(user))) != S_OK) return hr;
    if (EqualSid(((TOKEN_USER *)user)->User.Sid, sid) || IsWellKnownSid(sid, WinLocalSystemSid)) return S_OK;
    WARN("tasks do not run as %s\n", debugstr_w(account));
    return E_ACCESSDENIED;
}

HRESULT __cdecl SASetAccountInformation(SASEC_HANDLE handle, const WCHAR *job_name, const WCHAR *account,
                                        const WCHAR *password, DWORD flags)
{
    HRESULT hr;

    TRACE("%s, %s, %#lx\n", debugstr_w(job_name), debugstr_w(account), flags);

    if (!account) return E_INVALIDARG;
    if ((hr = check_job_name(job_name, HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND))) != S_OK) return hr;
    return check_account(account);
}

HRESULT __cdecl SASetNSAccountInformation(SASEC_HANDLE handle, const WCHAR *account, const WCHAR *password)
{
    TRACE("%s\n", debugstr_w(account));

    return account ? check_account(account) : S_OK;
}

HRESULT __cdecl SAGetNSAccountInformation(SASEC_HANDLE handle, DWORD size, WCHAR buffer[])
{
    TRACE("%lu\n", size);

    if (!size || !buffer) return E_INVALIDARG;
    buffer[0] = 0; /* the local system */
    return S_FALSE;
}

HRESULT __cdecl SAGetAccountInformation(SASEC_HANDLE handle, const WCHAR *job_name, DWORD size, WCHAR buffer[])
{
    WCHAR name[MAX_BUFFER_SIZE], domain[MAX_BUFFER_SIZE];
    DWORD name_size = ARRAY_SIZE(name), domain_size = ARRAY_SIZE(domain);
    BYTE user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    SID_NAME_USE use;
    HRESULT hr;

    TRACE("%s, %lu\n", debugstr_w(job_name), size);

    if (!buffer) return E_INVALIDARG;
    if ((hr = check_job_name(job_name, SCHED_E_CANNOT_OPEN_TASK)) != S_OK) return hr;
    if ((hr = get_current_user((TOKEN_USER *)user, sizeof(user))) != S_OK) return hr;
    if (!LookupAccountSidW(NULL, ((TOKEN_USER *)user)->User.Sid, name, &name_size, domain, &domain_size, &use))
        return HRESULT_FROM_WIN32(GetLastError());
    if (lstrlenW(domain) + 1 + lstrlenW(name) + 1 > size) return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    lstrcpyW(buffer, domain);
    if (domain[0]) lstrcatW(buffer, L"\\");
    lstrcatW(buffer, name);
    return S_OK;
}
