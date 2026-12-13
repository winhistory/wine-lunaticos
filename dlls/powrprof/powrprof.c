/*
 * Copyright (C) 2005 Benjamin Cutler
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

#include "ntstatus.h"
#include "windef.h"
#include "winbase.h"
#include "winnt.h"
#include "winreg.h"
#include "winternl.h"
#include "powersetting.h"
#include "powrprof.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(powrprof);

/* Notes to implementors:
 * #1: The native implementation of these functions attempted to read in
 * registry entries that I was unable to locate on any of the Windows
 * machines I checked, but I only had desktops available, so maybe
 * laptop users will have better luck. They return FNF errors because
 * that's what the native DLL was returning during my tests.
 * #2: These functions call NtPowerInformation but I don't know what they
 * do with the results, and NtPowerInformation doesn't do much in WINE yet
 * anyway.
 * #3: Since I can't get several other functions working (see note #1),
 * implementing these functions is going to have to wait until somebody can
 * cobble together some sane test input. */

static const WCHAR szPowerCfgSubKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Controls Folder\\PowerCfg";
static HANDLE PPRegSemaphore = NULL;

/* win4wine: Windows XP's power schemes, kept in the registry as XP keeps them:
 * the user's part of each scheme (USER_POWER_POLICY, with its Name and
 * Description) in HKCU\Control Panel\PowerCfg\PowerPolicies\N, the machine's
 * (MACHINE_POWER_POLICY) in HKLM\...\Controls Folder\PowerCfg\PowerPolicies\N,
 * the global policies likewise under GlobalPowerPolicy, the active scheme in
 * HKCU's CurrentPowerPolicy and the last scheme number in HKLM's LastID. A
 * prefix without them gets FALSE and ERROR_FILE_NOT_FOUND, as before. */
static const WCHAR user_key[] = L"Control Panel\\PowerCfg";

static HKEY open_key( HKEY root, const WCHAR *base, const WCHAR *sub, BOOL create )
{
    WCHAR path[MAX_PATH];
    HKEY key;

    swprintf( path, ARRAY_SIZE(path), sub ? L"%s\\%s" : L"%s", base, sub );
    if (create ? RegCreateKeyExW( root, path, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &key, NULL )
               : RegOpenKeyExW( root, path, 0, KEY_READ, &key ))
        return NULL;
    return key;
}

static BOOL read_binary( HKEY root, const WCHAR *base, const WCHAR *sub, void *data, DWORD size )
{
    HKEY key = open_key( root, base, sub, FALSE );
    DWORD got = size, type;
    LONG r;

    if (!key) return FALSE;
    r = RegQueryValueExW( key, L"Policies", NULL, &type, data, &got );
    RegCloseKey( key );
    return !r && type == REG_BINARY && got == size;
}

static BOOL write_binary( HKEY root, const WCHAR *base, const WCHAR *sub, const void *data, DWORD size )
{
    HKEY key = open_key( root, base, sub, TRUE );
    LONG r;

    if (!key) return FALSE;
    r = RegSetValueExW( key, L"Policies", 0, REG_BINARY, data, size );
    RegCloseKey( key );
    return !r;
}

static BOOL read_scheme( UINT id, POWER_POLICY *policy )
{
    WCHAR sub[32];

    swprintf( sub, ARRAY_SIZE(sub), L"PowerPolicies\\%u", id );
    return read_binary( HKEY_CURRENT_USER, user_key, sub, &policy->user, sizeof(policy->user) ) &&
           read_binary( HKEY_LOCAL_MACHINE, szPowerCfgSubKey, sub, &policy->mach, sizeof(policy->mach) );
}

static BOOL write_scheme( UINT id, const WCHAR *name, const WCHAR *description, const POWER_POLICY *policy )
{
    WCHAR sub[32];
    HKEY key;

    swprintf( sub, ARRAY_SIZE(sub), L"PowerPolicies\\%u", id );
    if (!write_binary( HKEY_CURRENT_USER, user_key, sub, &policy->user, sizeof(policy->user) ) ||
        !write_binary( HKEY_LOCAL_MACHINE, szPowerCfgSubKey, sub, &policy->mach, sizeof(policy->mach) ))
        return FALSE;
    if (!(key = open_key( HKEY_CURRENT_USER, user_key, sub, TRUE ))) return FALSE;
    if (name) RegSetValueExW( key, L"Name", 0, REG_SZ, (const BYTE *)name, (wcslen( name ) + 1) * sizeof(WCHAR) );
    if (description)
        RegSetValueExW( key, L"Description", 0, REG_SZ, (const BYTE *)description,
                        (wcslen( description ) + 1) * sizeof(WCHAR) );
    RegCloseKey( key );
    return TRUE;
}

/* A string value of the scheme's HKCU key; the size in bytes (with the null). */
static DWORD scheme_string( HKEY key, const WCHAR *name, WCHAR *text, DWORD size )
{
    DWORD type;

    text[0] = 0;
    if (RegQueryValueExW( key, name, NULL, &type, (BYTE *)text, &size ) || (type != REG_SZ && type != REG_EXPAND_SZ))
    {
        text[0] = 0;
        return sizeof(WCHAR);
    }
    text[size / sizeof(WCHAR)] = 0;  /* the caller left room for it */
    return (wcslen( text ) + 1) * sizeof(WCHAR);
}

static BOOL read_number( HKEY root, const WCHAR *base, const WCHAR *name, UINT *value )
{
    HKEY key = open_key( root, base, NULL, FALSE );
    WCHAR text[16];
    DWORD size = sizeof(text) - sizeof(WCHAR), type;
    LONG r;

    if (!key) return FALSE;
    r = RegQueryValueExW( key, name, NULL, &type, (BYTE *)text, &size );
    RegCloseKey( key );
    if (r || type != REG_SZ) return FALSE;
    text[size / sizeof(WCHAR)] = 0;
    *value = wcstoul( text, NULL, 10 );
    return TRUE;
}

static BOOL write_number( HKEY root, const WCHAR *base, const WCHAR *name, UINT value )
{
    HKEY key = open_key( root, base, NULL, TRUE );
    WCHAR text[16];
    LONG r;

    if (!key) return FALSE;
    swprintf( text, ARRAY_SIZE(text), L"%u", value );
    r = RegSetValueExW( key, name, 0, REG_SZ, (const BYTE *)text, (wcslen( text ) + 1) * sizeof(WCHAR) );
    RegCloseKey( key );
    return !r;
}

static BOOLEAN failed( DWORD error )
{
    SetLastError( error );
    return FALSE;
}

NTSTATUS WINAPI CallNtPowerInformation(
	POWER_INFORMATION_LEVEL InformationLevel,
	PVOID lpInputBuffer, ULONG nInputBufferSize,
	PVOID lpOutputBuffer, ULONG nOutputBufferSize)
{
   return NtPowerInformation(InformationLevel, lpInputBuffer,
      nInputBufferSize, lpOutputBuffer, nOutputBufferSize);
}

BOOLEAN WINAPI CanUserWritePwrScheme(VOID)
{
   HKEY hKey = NULL;
   LONG r;
   BOOLEAN bSuccess = TRUE;

   TRACE("()\n");

   r = RegOpenKeyExW(HKEY_LOCAL_MACHINE, szPowerCfgSubKey, 0, KEY_READ | KEY_WRITE, &hKey);

   if (r != ERROR_SUCCESS) {
      TRACE("RegOpenKeyEx failed: %ld\n", r);
      bSuccess = FALSE;
   }

   SetLastError(r);
   RegCloseKey(hKey);
   return bSuccess;
}

BOOLEAN WINAPI DeletePwrScheme(UINT uiIndex)
{
   WCHAR sub[32], path[MAX_PATH];
   UINT active;

   TRACE("(%d)\n", uiIndex);
   if (GetActivePwrScheme(&active) && active == uiIndex) return failed(ERROR_ACCESS_DENIED);
   swprintf(sub, ARRAY_SIZE(sub), L"PowerPolicies\\%u", uiIndex);
   swprintf(path, ARRAY_SIZE(path), L"%s\\%s", user_key, sub);
   if (RegDeleteTreeW(HKEY_CURRENT_USER, path)) return failed(ERROR_FILE_NOT_FOUND);
   RegDeleteKeyW(HKEY_CURRENT_USER, path);
   swprintf(path, ARRAY_SIZE(path), L"%s\\%s", szPowerCfgSubKey, sub);
   RegDeleteTreeW(HKEY_LOCAL_MACHINE, path);
   RegDeleteKeyW(HKEY_LOCAL_MACHINE, path);
   return TRUE;
}

BOOLEAN WINAPI EnumPwrSchemes(PWRSCHEMESENUMPROC lpfnPwrSchemesEnumProc,
			LPARAM lParam)
{
   HKEY schemes, scheme;
   WCHAR sub[32], name[256], description[512];
   DWORD index, size, name_size, description_size;
   POWER_POLICY policy;
   BOOL any = FALSE;

   TRACE("(%p, %Id)\n", lpfnPwrSchemesEnumProc, lParam);
   if (!lpfnPwrSchemesEnumProc) return failed(ERROR_INVALID_PARAMETER);
   if (!(schemes = open_key(HKEY_CURRENT_USER, user_key, L"PowerPolicies", FALSE)))
      return failed(ERROR_FILE_NOT_FOUND);
   for (index = 0;; index++)
   {
      UINT id;
      WCHAR *end;

      size = ARRAY_SIZE(sub);
      if (RegEnumKeyExW(schemes, index, sub, &size, NULL, NULL, NULL, NULL)) break;
      id = wcstoul(sub, &end, 10);
      if (*end || !read_scheme(id, &policy) || RegOpenKeyExW(schemes, sub, 0, KEY_READ, &scheme)) continue;
      name_size = scheme_string(scheme, L"Name", name, sizeof(name) - sizeof(WCHAR));
      description_size = scheme_string(scheme, L"Description", description, sizeof(description) - sizeof(WCHAR));
      RegCloseKey(scheme);
      any = TRUE;
      if (!lpfnPwrSchemesEnumProc(id, name_size, name, description_size, description, &policy, lParam)) break;
   }
   RegCloseKey(schemes);
   if (!any) return failed(ERROR_FILE_NOT_FOUND);
   return TRUE;
}

BOOLEAN WINAPI GetActivePwrScheme(PUINT puiID)
{
   TRACE("(%p)\n", puiID);
   if (!puiID) return failed(ERROR_INVALID_PARAMETER);
   if (!read_number(HKEY_CURRENT_USER, user_key, L"CurrentPowerPolicy", puiID)) return failed(ERROR_FILE_NOT_FOUND);
   return TRUE;
}

BOOLEAN WINAPI GetCurrentPowerPolicies(
	PGLOBAL_POWER_POLICY pGlobalPowerPolicy,
	PPOWER_POLICY pPowerPolicy)
{
   UINT active;

   TRACE("(%p, %p)\n", pGlobalPowerPolicy, pPowerPolicy);
   if (pGlobalPowerPolicy && !ReadGlobalPwrPolicy(pGlobalPowerPolicy)) return FALSE;
   if (pPowerPolicy && !(GetActivePwrScheme(&active) && ReadPwrScheme(active, pPowerPolicy))) return FALSE;
   return TRUE;
}

BOOLEAN WINAPI GetPwrCapabilities(
	PSYSTEM_POWER_CAPABILITIES lpSystemPowerCapabilities)
{
   NTSTATUS r;

   TRACE("(%p)\n", lpSystemPowerCapabilities);

   r = NtPowerInformation(SystemPowerCapabilities, 0, 0, lpSystemPowerCapabilities, sizeof(SYSTEM_POWER_CAPABILITIES));

   SetLastError(RtlNtStatusToDosError(r));

   return r == STATUS_SUCCESS;
}

BOOLEAN WINAPI GetPwrDiskSpindownRange(PUINT RangeMax, PUINT RangeMin)
{
   HKEY hKey;
   BYTE lpValue[40];
   LONG r;
   DWORD cbValue = sizeof(lpValue);

   TRACE("(%p, %p)\n", RangeMax, RangeMin);

   if (RangeMax == NULL || RangeMin == NULL) {
      SetLastError(ERROR_INVALID_PARAMETER);
      return FALSE;
   }

   SetLastError(ERROR_SUCCESS);

   WaitForSingleObject(PPRegSemaphore, INFINITE);

   r = RegOpenKeyExW(HKEY_LOCAL_MACHINE, szPowerCfgSubKey, 0, KEY_READ, &hKey);
   if (r != ERROR_SUCCESS) {
      TRACE("RegOpenKeyEx failed: %ld\n", r);
      TRACE("Using defaults: 3600, 3\n");
      *RangeMax = 3600;
      *RangeMin = 3;
      ReleaseSemaphore(PPRegSemaphore, 1, NULL);
      return TRUE;
   }

   r = RegQueryValueExW(hKey, L"DiskSpindownMax", 0, 0, lpValue, &cbValue);
   if (r != ERROR_SUCCESS) {
      TRACE("Couldn't open DiskSpinDownMax: %ld\n", r);
      TRACE("Using default: 3600\n");
      *RangeMax = 3600;
   } else {
      *RangeMax = wcstol((LPCWSTR)lpValue, NULL, 10);
   }

   cbValue = sizeof(lpValue);

   r = RegQueryValueExW(hKey, L"DiskSpindownMin", 0, 0, lpValue, &cbValue);
   if (r != ERROR_SUCCESS) {
      TRACE("Couldn't open DiskSpinDownMin: %ld\n", r);
      TRACE("Using default: 3\n");
      *RangeMin = 3;
   } else {
      *RangeMin = wcstol((LPCWSTR)lpValue, NULL, 10);
   }

   RegCloseKey(hKey);

   ReleaseSemaphore(PPRegSemaphore, 1, NULL);

   return TRUE;
}

/* win4wine: what XP's Power Options asks before it writes a scheme; the values
 * the user chose stay as they are. */
BOOLEAN WINAPI ValidatePowerPolicies(PGLOBAL_POWER_POLICY pGlobalPowerPolicy, PPOWER_POLICY pPowerPolicy)
{
   GLOBAL_POWER_POLICY global;
   POWER_POLICY policy;

   TRACE("(%p, %p)\n", pGlobalPowerPolicy, pPowerPolicy);
   if (!pGlobalPowerPolicy && !pPowerPolicy) return TRUE;
   if (pGlobalPowerPolicy && pGlobalPowerPolicy->user.Revision == 0 && !ReadGlobalPwrPolicy(&global)) return FALSE;
   if (pPowerPolicy && pPowerPolicy->user.Revision == 0 && !GetCurrentPowerPolicies(NULL, &policy)) return FALSE;
   return TRUE;
}

BOOLEAN WINAPI IsAdminOverrideActive(PADMINISTRATOR_POWER_POLICY p)
{
   FIXME("( %p) stub!\n", p);
   return FALSE;
}

BOOLEAN WINAPI IsPwrHibernateAllowed(VOID)
{
   SYSTEM_POWER_CAPABILITIES PowerCaps;
   NtPowerInformation(SystemPowerCapabilities, NULL, 0, &PowerCaps, sizeof(PowerCaps));
   return PowerCaps.SystemS4 && PowerCaps.HiberFilePresent;
}

BOOLEAN WINAPI IsPwrShutdownAllowed(VOID)
{
   SYSTEM_POWER_CAPABILITIES PowerCaps;
   NtPowerInformation(SystemPowerCapabilities, NULL, 0, &PowerCaps, sizeof(PowerCaps));
   return PowerCaps.SystemS5;
}

BOOLEAN WINAPI IsPwrSuspendAllowed(VOID)
{
   SYSTEM_POWER_CAPABILITIES PowerCaps;
   NtPowerInformation(SystemPowerCapabilities, NULL, 0, &PowerCaps, sizeof(PowerCaps));
   /* Any of the sleeping states (win4wine: Wine wanted all three). */
   return PowerCaps.SystemS1 || PowerCaps.SystemS2 || PowerCaps.SystemS3;
}

BOOLEAN WINAPI ReadGlobalPwrPolicy(PGLOBAL_POWER_POLICY pGlobalPowerPolicy)
{
   TRACE("(%p)\n", pGlobalPowerPolicy);
   if (!pGlobalPowerPolicy) return failed(ERROR_INVALID_PARAMETER);
   if (!read_binary(HKEY_CURRENT_USER, user_key, L"GlobalPowerPolicy", &pGlobalPowerPolicy->user,
                    sizeof(pGlobalPowerPolicy->user)) ||
       !read_binary(HKEY_LOCAL_MACHINE, szPowerCfgSubKey, L"GlobalPowerPolicy", &pGlobalPowerPolicy->mach,
                    sizeof(pGlobalPowerPolicy->mach)))
      return failed(ERROR_FILE_NOT_FOUND);
   return TRUE;
}

BOOLEAN WINAPI ReadProcessorPwrScheme(UINT uiID,
			PMACHINE_PROCESSOR_POWER_POLICY pMachineProcessorPowerPolicy)
{
   /* FIXME: See note #1 */
   FIXME("(%d, %p) stub!\n", uiID, pMachineProcessorPowerPolicy);
   SetLastError(ERROR_FILE_NOT_FOUND);
   return FALSE;
}

BOOLEAN WINAPI ReadPwrScheme(UINT uiID,
	PPOWER_POLICY pPowerPolicy)
{
   TRACE("(%d, %p)\n", uiID, pPowerPolicy);
   if (!pPowerPolicy) return failed(ERROR_INVALID_PARAMETER);
   if (!read_scheme(uiID, pPowerPolicy)) return failed(ERROR_FILE_NOT_FOUND);
   return TRUE;
}

BOOLEAN WINAPI SetActivePwrScheme(UINT uiID,
	PGLOBAL_POWER_POLICY lpGlobalPowerPolicy,
	PPOWER_POLICY lpPowerPolicy)
{
   POWER_POLICY policy;

   TRACE("(%d, %p, %p)\n", uiID, lpGlobalPowerPolicy, lpPowerPolicy);
   if (!read_scheme(uiID, &policy)) return failed(ERROR_FILE_NOT_FOUND);
   if (lpGlobalPowerPolicy && !WriteGlobalPwrPolicy(lpGlobalPowerPolicy)) return FALSE;
   if (lpPowerPolicy && !write_scheme(uiID, NULL, NULL, lpPowerPolicy)) return failed(ERROR_ACCESS_DENIED);
   if (!write_number(HKEY_CURRENT_USER, user_key, L"CurrentPowerPolicy", uiID)) return failed(ERROR_ACCESS_DENIED);
   return TRUE;
}

BOOLEAN WINAPI SetSuspendState(BOOLEAN Hibernate, BOOLEAN ForceCritical,
	BOOLEAN DisableWakeEvent)
{
   char helper[1024], sleep[] = "sleep", suspend[] = "suspend", hibernate[] = "hibernate";
   char *argv[] = { helper, sleep, Hibernate ? hibernate : suspend, NULL };

   /* win4wine: the system goes to standby or hibernates (XP's Turn Off
    * Computer, its shell asks here): session/settings.c asks logind, which
    * locks the screen first. */
   if (GetEnvironmentVariableA("WIN4WINE_SETTINGS", helper, sizeof(helper)) && helper[0])
   {
      TRACE("(%d, %d, %d)\n", Hibernate, ForceCritical, DisableWakeEvent);
      if (__wine_unix_spawnvp(argv, TRUE)) return failed(ERROR_ACCESS_DENIED);
      return TRUE;
   }
   /* FIXME: I have NO idea how you're supposed to call NtInitiatePowerAction
    * here, because it's not a documented function that I can find */
   FIXME("(%d, %d, %d) stub!\n", Hibernate, ForceCritical, DisableWakeEvent);
   return TRUE;
}

BOOLEAN WINAPI WriteGlobalPwrPolicy(PGLOBAL_POWER_POLICY pGlobalPowerPolicy)
{
   TRACE("(%p)\n", pGlobalPowerPolicy);
   if (!pGlobalPowerPolicy) return failed(ERROR_INVALID_PARAMETER);
   if (!write_binary(HKEY_CURRENT_USER, user_key, L"GlobalPowerPolicy", &pGlobalPowerPolicy->user,
                     sizeof(pGlobalPowerPolicy->user)) ||
       !write_binary(HKEY_LOCAL_MACHINE, szPowerCfgSubKey, L"GlobalPowerPolicy", &pGlobalPowerPolicy->mach,
                     sizeof(pGlobalPowerPolicy->mach)))
      return failed(ERROR_ACCESS_DENIED);
   return TRUE;
}

BOOLEAN WINAPI WriteProcessorPwrScheme(UINT ID,
	PMACHINE_PROCESSOR_POWER_POLICY pMachineProcessorPowerPolicy)
{
   /* FIXME: See note #3 */
   FIXME("(%d, %p) stub!\n", ID, pMachineProcessorPowerPolicy);
   SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
   return FALSE;
}

BOOLEAN WINAPI WritePwrScheme(PUINT puiID, LPWSTR lpszName, LPWSTR lpszDescription,
	PPOWER_POLICY pPowerPolicy)
{
   POWER_POLICY existing;
   UINT last = 0;

   TRACE("(%p, %s, %s, %p)\n", puiID, debugstr_w(lpszName), debugstr_w(lpszDescription), pPowerPolicy);
   if (!puiID || !pPowerPolicy) return failed(ERROR_INVALID_PARAMETER);
   /* An index that has no scheme yet: the next one after LastID. */
   if (!read_scheme(*puiID, &existing))
   {
      read_number(HKEY_LOCAL_MACHINE, szPowerCfgSubKey, L"LastID", &last);
      *puiID = last + 1;
      write_number(HKEY_LOCAL_MACHINE, szPowerCfgSubKey, L"LastID", *puiID);
   }
   if (!write_scheme(*puiID, lpszName, lpszDescription, pPowerPolicy)) return failed(ERROR_ACCESS_DENIED);
   return TRUE;
}

DWORD WINAPI PowerGetActiveScheme(HKEY UserRootPowerKey, GUID **polguid)
{
   FIXME("(%p,%p) stub!\n", UserRootPowerKey, polguid);
   return ERROR_CALL_NOT_IMPLEMENTED;
}

DWORD WINAPI PowerSetActiveScheme(HKEY UserRootPowerKey, GUID *polguid)
{
   FIXME("(%p,%s) stub!\n", UserRootPowerKey, wine_dbgstr_guid(polguid));
   return ERROR_SUCCESS;
}

DWORD WINAPI PowerReadDCValue(HKEY RootPowerKey, const GUID *Scheme, const GUID *SubGroup, const GUID *PowerSettings, PULONG Type, PUCHAR Buffer, DWORD *BufferSize)
{
   FIXME("(%p,%s,%s,%s,%p,%p,%p) stub!\n", RootPowerKey, debugstr_guid(Scheme), debugstr_guid(SubGroup), debugstr_guid(PowerSettings), Type, Buffer, BufferSize);
   return ERROR_CALL_NOT_IMPLEMENTED;
}

DWORD WINAPI PowerReadFriendlyName(HKEY RootPowerKey, const GUID *Scheme,
	const GUID *SubGroup, const GUID *PowerSettings, UCHAR *Buffer,
	DWORD *BufferSize)
{
   FIXME("(%p,%s,%s,%s,%p,%p) stub!\n", RootPowerKey, debugstr_guid(Scheme), debugstr_guid(SubGroup), debugstr_guid(PowerSettings), Buffer, BufferSize);
   return ERROR_CALL_NOT_IMPLEMENTED;
}

POWER_PLATFORM_ROLE WINAPI PowerDeterminePlatformRole(void)
{
   FIXME("stub\n");
   return PlatformRoleDesktop;
}

POWER_PLATFORM_ROLE WINAPI PowerDeterminePlatformRoleEx(ULONG version)
{
    FIXME("%lu stub.\n", version);
    return PlatformRoleDesktop;
}

DWORD WINAPI PowerEnumerate(HKEY key, const GUID *scheme, const GUID *subgroup, POWER_DATA_ACCESSOR flags,
                        ULONG index, UCHAR *buffer, DWORD *buffer_size)
{
   FIXME("(%p,%s,%s,%d,%ld,%p,%p) stub!\n", key, debugstr_guid(scheme), debugstr_guid(subgroup),
                flags, index, buffer, buffer_size);
   return ERROR_CALL_NOT_IMPLEMENTED;
}

DWORD WINAPI PowerRegisterSuspendResumeNotification(DWORD flags, HANDLE recipient, PHPOWERNOTIFY handle)
{
    FIXME("(0x%08lx,%p,%p) stub!\n", flags, recipient, handle);
    *handle = (HPOWERNOTIFY)0xdeadbeef;
    return ERROR_SUCCESS;
}

DWORD WINAPI PowerUnregisterSuspendResumeNotification(HPOWERNOTIFY handle)
{
    FIXME("(%p) stub!\n", handle);
    return ERROR_SUCCESS;
}

DWORD WINAPI PowerSettingRegisterNotification(const GUID *setting, DWORD flags, HANDLE recipient, PHPOWERNOTIFY handle)
{
    FIXME("(%s,0x%08lx,%p,%p) stub!\n", debugstr_guid(setting), flags, recipient, handle);
    *handle = (PHPOWERNOTIFY)0xdeadbeef;
    return ERROR_SUCCESS;
}

DWORD WINAPI PowerSettingUnregisterNotification(HPOWERNOTIFY handle)
{
    FIXME("(%p) stub!\n", handle);
    return ERROR_SUCCESS;
}

DWORD WINAPI PowerReadACValueIndex(HKEY key, const GUID *scheme, const GUID *subgroup, const GUID *setting, DWORD *index)
{
   FIXME("(%p,%s,%s,%s,%p) stub!\n", key, debugstr_guid(scheme), debugstr_guid(subgroup), debugstr_guid(setting), index);
   return ERROR_SUCCESS;
}

DWORD WINAPI PowerWriteACValueIndex(HKEY key, const GUID *scheme, const GUID *subgroup, const GUID *setting, DWORD index)
{
   FIXME("(%p,%s,%s,%s,0x%08lx) stub!\n", key, debugstr_guid(scheme), debugstr_guid(subgroup), debugstr_guid(setting), index);
   return ERROR_SUCCESS;
}

HRESULT WINAPI PowerRegisterForEffectivePowerModeNotifications(ULONG version, EFFECTIVE_POWER_MODE_CALLBACK *callback, void *context, void **handle)
{
    FIXME("(%lu,%p,%p,%p) stub!\n", version, callback, context, handle);
    return E_NOTIMPL;
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved)
{
   switch(fdwReason) {
      case DLL_PROCESS_ATTACH: {

         HKEY hKey;
         LONG r;

         DisableThreadLibraryCalls(hinstDLL);

         r = RegOpenKeyExW(HKEY_LOCAL_MACHINE, szPowerCfgSubKey, 0, KEY_READ | KEY_WRITE, &hKey);

         if (r != ERROR_SUCCESS) {
            TRACE("Couldn't open registry key HKLM\\%s, using some sane(?) defaults\n", debugstr_w(szPowerCfgSubKey));
         } else {
            BYTE lpValue[40];
            DWORD cbValue = sizeof(lpValue);
            r = RegQueryValueExW(hKey, L"LastID", 0, 0, lpValue, &cbValue);
            if (r != ERROR_SUCCESS) {
               TRACE("Couldn't open registry entry HKLM\\%s\\LastID, using some sane(?) defaults\n", debugstr_w(szPowerCfgSubKey));
            }
            RegCloseKey(hKey);
         }

         PPRegSemaphore = CreateSemaphoreW(NULL, 1, 1, L"PowerProfileRegistrySemaphore");
         if (PPRegSemaphore == NULL) {
            ERR("Couldn't create Semaphore: %ld\n", GetLastError());
            return FALSE;
         }
         break;
      }
      case DLL_PROCESS_DETACH:
         if (lpvReserved) break;
         CloseHandle(PPRegSemaphore);
         break;
    }
    return TRUE;
}
