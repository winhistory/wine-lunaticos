/*
 * win4wine: the Linux mice and keyboards as Windows' mouse and keyboard devices
 *
 * XP's Mouse and Keyboard dialogs' Hardware tabs (devmgr.dll's hardware page)
 * list the devices of the Mouse and Keyboard classes, which Windows' Plug and
 * Play sets up with the drivers that msmouse.inf and keyboard.inf name for
 * their hardware IDs: measured on Windows 7 by upstream win4wine, a PS/2 mouse is
 * ACPI\PNP0F13 (*PNP0F13), "PS/2 Compatible Mouse", whose driver key has
 * LocationInformationOverride; a USB mouse is HID\VID_v&PID_p, with
 * HID_DEVICE_SYSTEM_MOUSE, "HID-compliant mouse", under input.inf's "USB
 * Input Device"; a PS/2 keyboard is ACPI\PNP0303 (*PNP0303), a USB one
 * HID_DEVICE_SYSTEM_KEYBOARD.
 *
 * Wine has no such devices. In the XP shell's session, enumerating the classes
 * writes them for the Linux system's input devices (/proc/bus/input/devices:
 * those with a mouse handler, and keyboards with key repeat; a PS/2 port's
 * several Linux devices are one; virtual ones such as uinput's are left out,
 * a hypervisor's HID devices are not), with the
 * hardware IDs that Windows gives them, matched against XP's own msmouse.inf,
 * keyboard.inf and input.inf, which `w4w extras` keeps in
 * %windir%\inf\win4wine (out of Wine's own driver search). Their strings are
 * those of the INF's [Strings]. A device whose Linux device is gone is
 * removed.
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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "windef.h"
#include "winbase.h"
#include "winreg.h"
#include "wingdi.h"
#include "winuser.h"
#include "winnls.h"
#include "setupapi.h"
#include "wine/debug.h"
#include "wine/win4wine.h"

#include "setupapi_private.h"

WINE_DEFAULT_DEBUG_CHANNEL(setupapi);

#define MOUSE_CLASS    L"{4D36E96F-E325-11CE-BFC1-08002BE10318}"
#define KEYBOARD_CLASS L"{4D36E96B-E325-11CE-BFC1-08002BE10318}"
#define ENUM_KEY       L"System\\CurrentControlSet\\Enum"
#define CLASS_KEY      L"System\\CurrentControlSet\\Control\\Class"
/* the device keys' mark: written by this file, with what they were made from */
#define MARK           L"Win4WineInput" /* also in cfgmgr32's CM_Get_DevNode_Status_Ex */

#define MAX_DEVICES 32

#define BUS_USB       0x03
#define BUS_BLUETOOTH 0x05
#define BUS_VIRTUAL   0x06
#define BUS_I8042     0x11
#define BUS_I2C       0x18
#define EV_REP        0x100000

struct input_device
{
    BOOL  keyboard;
    BOOL  ps2;
    BOOL  usb;
    WCHAR instance[128];     /* under Enum */
    WCHAR ids[512];          /* hardware IDs, a multi-string */
    DWORD ids_size;          /* in bytes */
    WCHAR mark[160];
    char  port[96];          /* a PS/2 device's port */
};

struct match
{
    WCHAR description[256];
    WCHAR manufacturer[256];
    WCHAR section[128];
    WCHAR id[128];
    int   rank;
};

static CRITICAL_SECTION section;
static CRITICAL_SECTION_DEBUG section_debug =
{
    0, 0, &section,
    { &section_debug.ProcessLocksList, &section_debug.ProcessLocksList },
      0, 0, { (DWORD_PTR)(__FILE__ ": section") }
};
static CRITICAL_SECTION section = { &section_debug, -1, 0, 0, 0, 0 };

static void add_id( struct input_device *device, const WCHAR *id )
{
    DWORD used = device->ids_size / sizeof(WCHAR), len = wcslen( id ) + 1;

    if (used) used--;  /* the list's terminator */
    if (used + len + 1 > ARRAY_SIZE(device->ids)) return;
    memcpy( device->ids + used, id, len * sizeof(WCHAR) );
    device->ids[used + len] = 0;
    device->ids_size = (used + len + 1) * sizeof(WCHAR);
}

/* /proc/bus/input/devices, through Wine's Unix path prefix */
static char *read_devices(void)
{
    HANDLE file = CreateFileW( L"\\\\?\\unix\\proc\\bus\\input\\devices", GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL );
    DWORD size = 0, got;
    char *text = NULL, *bigger;

    if (file == INVALID_HANDLE_VALUE) return NULL;
    for (;;)
    {
        if (!(bigger = realloc( text, size + 4097 ))) break;
        text = bigger;
        if (!ReadFile( file, text + size, 4096, &got, NULL ) || !got) break;
        size += got;
    }
    CloseHandle( file );
    if (text) text[size] = 0;
    return text;
}

static BOOL has_word( const char *list, const char *prefix )
{
    size_t len = strlen( prefix );
    const char *p;

    for (p = list; (p = strstr( p, prefix )); p += len)
        if ((p == list || p[-1] == ' ' || p[-1] == '=') && (p[len] == ' ' || p[len] == '\n' || isdigit( p[len] )))
            return TRUE;
    return FALSE;
}

/* The devices of one block of /proc/bus/input/devices. */
static unsigned int parse_block( const char *block, struct input_device *out, unsigned int room,
                                 const struct input_device *seen, unsigned int seen_count, unsigned int *counts )
{
    unsigned int bus = 0, vendor = 0, product = 0, version = 0, count = 0, i;
    unsigned long events = 0;
    char handlers[256] = "", phys[96] = "", name[128] = "", sysfs[256] = "", *end;
    const char *line, *p;

    for (line = block; line && *line && *line != '\n'; line = (p = strchr( line, '\n' )) ? p + 1 : NULL)
    {
        if (!strncmp( line, "I: ", 3 ))
            sscanf( line, "I: Bus=%x Vendor=%x Product=%x Version=%x", &bus, &vendor, &product, &version );
        else if (!strncmp( line, "N: Name=\"", 9 ))
            sscanf( line + 9, "%127[^\"\n]", name );
        else if (!strncmp( line, "P: Phys=", 8 ))
            sscanf( line + 8, "%95[^\n]", phys );
        else if (!strncmp( line, "S: Sysfs=", 9 ))
            sscanf( line + 9, "%255[^\n]", sysfs );
        else if (!strncmp( line, "H: Handlers=", 12 ))
            sscanf( line + 12, "%255[^\n]", handlers );
        else if (!strncmp( line, "B: EV=", 6 ))
            events = strtoul( line + 6, NULL, 16 );
    }
    if (bus == BUS_VIRTUAL && !strncmp( sysfs, "/devices/virtual/", 17 )) return 0;
    if (bus != BUS_I8042 && bus != BUS_USB && bus != BUS_BLUETOOTH && bus != BUS_I2C && bus != BUS_VIRTUAL) return 0;
    /* isa0060/serio1/input0 and /input1: the same PS/2 port */
    if (bus == BUS_I8042 && (end = strstr( phys, "/input" ))) *end = 0;

    for (i = 0; i < 2 && count < room; i++)
    {
        struct input_device *device = &out[count];
        BOOL keyboard = i == 1;
        WCHAR id[128];

        if (!keyboard && !has_word( handlers, "mouse" )) continue;
        if (keyboard && (!has_word( handlers, "kbd" ) || !(events & EV_REP))) continue;
        if (bus == BUS_I8042)
        {
            unsigned int j;
            BOOL known = FALSE;

            for (j = 0; j < seen_count; j++)
                if (seen[j].ps2 && seen[j].keyboard == keyboard && !strcmp( seen[j].port, phys )) known = TRUE;
            for (j = 0; j < count; j++)
                if (out[j].ps2 && out[j].keyboard == keyboard && !strcmp( out[j].port, phys )) known = TRUE;
            if (known) continue;
        }

        memset( device, 0, sizeof(*device) );
        device->keyboard = keyboard;
        device->ps2 = bus == BUS_I8042;
        device->usb = bus == BUS_USB;
        lstrcpynA( device->port, phys, sizeof(device->port) );
        if (device->ps2)
        {
            const WCHAR *pnp = keyboard ? L"PNP0303" : L"PNP0F13";

            swprintf( device->instance, ARRAY_SIZE(device->instance), L"ACPI\\%s\\4&0&%u", pnp,
                      counts[keyboard * 2]++ );
            swprintf( id, ARRAY_SIZE(id), L"ACPI\\%s", pnp );
            add_id( device, id );
            swprintf( id, ARRAY_SIZE(id), L"*%s", pnp );
            add_id( device, id );
        }
        else
        {
            swprintf( device->instance, ARRAY_SIZE(device->instance), L"HID\\VID_%04X&PID_%04X\\7&0&0&%04u",
                      vendor, product, counts[keyboard * 2 + 1]++ );
            swprintf( id, ARRAY_SIZE(id), L"HID\\VID_%04X&PID_%04X&REV_%04X", vendor, product, version );
            add_id( device, id );
            swprintf( id, ARRAY_SIZE(id), L"HID\\VID_%04X&PID_%04X", vendor, product );
            add_id( device, id );
            add_id( device, keyboard ? L"HID_DEVICE_SYSTEM_KEYBOARD" : L"HID_DEVICE_SYSTEM_MOUSE" );
            add_id( device, keyboard ? L"HID_DEVICE_UP:0001_U:0006" : L"HID_DEVICE_UP:0001_U:0002" );
            add_id( device, L"HID_DEVICE" );
        }
        swprintf( device->mark, ARRAY_SIZE(device->mark), L"%04x:%04x:%04x %S", bus, vendor, product, phys );
        TRACE( "%s %s (%s)\n", debugstr_w(device->instance), debugstr_a(name), debugstr_w(device->mark) );
        count++;
    }
    return count;
}

static unsigned int read_input_devices( struct input_device *devices, unsigned int room )
{
    unsigned int count = 0, counts[4] = {0};
    char *text = read_devices(), *block;

    if (!text) return 0;
    for (block = text; block && *block && count < room; )
    {
        count += parse_block( block, devices + count, room - count, devices, count, counts );
        if ((block = strstr( block, "\n\n" ))) block += 2;
    }
    free( text );
    return count;
}

static BOOL section_exists( HINF hinf, const WCHAR *name )
{
    return SetupGetLineCountW( hinf, name ) >= 0;
}

/* A section with the decoration that a 64-bit or 32-bit Windows would use. */
static BOOL decorated( HINF hinf, const WCHAR *base, WCHAR *name, DWORD size )
{
    static const WCHAR *decorations[] = {L".NTamd64", L".NTx86", L".NT", L""};
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(decorations); i++)
    {
        swprintf( name, size, L"%s%s", base, decorations[i] );
        if (section_exists( hinf, name )) return TRUE;
    }
    return FALSE;
}

/* A "%key%" that is still a key: its string from [Strings]. */
static void localize( HINF hinf, const WCHAR *inf, WCHAR *text, DWORD size )
{
    WCHAR key[128];
    INFCONTEXT context;
    size_t len = wcslen( text );

    if (len > 2 && text[0] == '%' && text[len - 1] == '%' && len - 2 < ARRAY_SIZE(key))
    {
        lstrcpynW( key, text + 1, len - 1 );
        if (SetupFindFirstLineW( hinf, L"Strings", key, &context ))
            SetupGetStringFieldW( &context, 1, text, size, NULL );
    }
}

/* The best model line of the INF for the device's hardware IDs (the earliest
 * of them), as Windows' driver search ranks them. */
static BOOL match_driver( HINF hinf, const WCHAR *inf, const WCHAR *ids, struct match *best )
{
    WCHAR models[128], actual[160], id[128], manufacturer[256];
    INFCONTEXT mfg, model;
    BOOL ok, more;
    int field, rank;

    best->rank = -1;
    for (ok = SetupFindFirstLineW( hinf, L"Manufacturer", NULL, &mfg ); ok; ok = SetupFindNextLine( &mfg, &mfg ))
    {
        SetupGetStringFieldW( &mfg, 0, manufacturer, ARRAY_SIZE(manufacturer), NULL );
        if (!SetupGetStringFieldW( &mfg, 1, models, ARRAY_SIZE(models), NULL ))
            lstrcpynW( models, manufacturer, ARRAY_SIZE(models) );
        if (!decorated( hinf, models, actual, ARRAY_SIZE(actual) )) continue;
        for (more = SetupFindFirstLineW( hinf, actual, NULL, &model ); more; more = SetupFindNextLine( &model, &model ))
        {
            for (field = 2; SetupGetStringFieldW( &model, field, id, ARRAY_SIZE(id), NULL ); field++)
            {
                const WCHAR *p;

                if (!id[0]) continue;
                for (p = ids, rank = 0; *p; p += wcslen( p ) + 1, rank++)
                {
                    if (wcsicmp( p, id )) continue;
                    if (best->rank < 0 || rank < best->rank)
                    {
                        best->rank = rank;
                        SetupGetStringFieldW( &model, 0, best->description, ARRAY_SIZE(best->description), NULL );
                        SetupGetStringFieldW( &model, 1, best->section, ARRAY_SIZE(best->section), NULL );
                        lstrcpynW( best->manufacturer, manufacturer, ARRAY_SIZE(best->manufacturer) );
                        lstrcpynW( best->id, id, ARRAY_SIZE(best->id) );
                    }
                    break;
                }
            }
        }
    }
    if (best->rank < 0) return FALSE;
    localize( hinf, inf, best->description, ARRAY_SIZE(best->description) );
    localize( hinf, inf, best->manufacturer, ARRAY_SIZE(best->manufacturer) );
    return TRUE;
}

/* HKR,,NAME,,value in the AddReg sections of the install section. */
static BOOL addreg_value( HINF hinf, const WCHAR *inf, const WCHAR *install, const WCHAR *name,
                          WCHAR *value, DWORD size )
{
    WCHAR addreg[128], field[128];
    INFCONTEXT line, entry;
    BOOL ok, more;
    int i;

    for (ok = SetupFindFirstLineW( hinf, install, L"AddReg", &line ); ok; ok = SetupFindNextMatchLineW( &line, L"AddReg", &line ))
    {
        for (i = 1; SetupGetStringFieldW( &line, i, addreg, ARRAY_SIZE(addreg), NULL ); i++)
        {
            for (more = SetupFindFirstLineW( hinf, addreg, NULL, &entry ); more; more = SetupFindNextLine( &entry, &entry ))
            {
                if (!SetupGetStringFieldW( &entry, 1, field, ARRAY_SIZE(field), NULL ) || wcsicmp( field, L"HKR" )) continue;
                if (!SetupGetStringFieldW( &entry, 3, field, ARRAY_SIZE(field), NULL ) || wcsicmp( field, name )) continue;
                if (!SetupGetStringFieldW( &entry, 5, value, size, NULL )) continue;
                localize( hinf, inf, value, size );
                return TRUE;
            }
        }
    }
    return FALSE;
}

static HINF open_inf( const WCHAR *name, WCHAR *path, DWORD size )
{
    WCHAR dir[MAX_PATH];

    GetWindowsDirectoryW( dir, ARRAY_SIZE(dir) );
    swprintf( path, size, L"%s\\inf\\win4wine\\%s", dir, name );
    return SetupOpenInfFileW( path, NULL, INF_STYLE_WIN4, NULL );
}

static void set_string( HKEY key, const WCHAR *name, const WCHAR *value )
{
    RegSetValueExW( key, name, 0, REG_SZ, (const BYTE *)value, (wcslen( value ) + 1) * sizeof(WCHAR) );
}

static void set_dword( HKEY key, const WCHAR *name, DWORD value )
{
    RegSetValueExW( key, name, 0, REG_DWORD, (const BYTE *)&value, sizeof(value) );
}

/* The class key as the class's INF installs it ([ClassInstall32]), when it
 * has no name yet. */
static void install_class( HINF hinf, const WCHAR *inf, const WCHAR *guid )
{
    WCHAR path[128], install[160], value[256], name[64];
    INFCONTEXT context;
    HKEY key;
    DWORD size = 0;
    int i;

    swprintf( path, ARRAY_SIZE(path), L"%s\\%s", CLASS_KEY, guid );
    if (RegCreateKeyExW( HKEY_LOCAL_MACHINE, path, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &key, NULL )) return;
    if (RegQueryValueExW( key, NULL, NULL, NULL, NULL, &size ) || size <= sizeof(WCHAR))
    {
        if (SetupFindFirstLineW( hinf, L"Version", L"Class", &context ) &&
            SetupGetStringFieldW( &context, 1, value, ARRAY_SIZE(value), NULL ))
            set_string( key, L"Class", value );
        if (decorated( hinf, L"ClassInstall32", install, ARRAY_SIZE(install) ))
        {
            static const WCHAR *names[] = {L"", L"Icon", L"NoInstallClass", L"NoDisplayClass", L"SilentInstall"};

            for (i = 0; i < ARRAY_SIZE(names); i++)
            {
                if (!addreg_value( hinf, inf, install, names[i], value, ARRAY_SIZE(value) )) continue;
                lstrcpynW( name, names[i], ARRAY_SIZE(name) );
                RegSetValueExW( key, name[0] ? name : NULL, 0, REG_SZ, (const BYTE *)value,
                                (wcslen( value ) + 1) * sizeof(WCHAR) );
            }
        }
    }
    RegCloseKey( key );
}

/* "06/21/2006,6.1.7600.16385" */
static void write_driver_version( HINF hinf, HKEY key )
{
    WCHAR text[64], version[64], date[16];
    INFCONTEXT context;
    SYSTEMTIME time = {0};
    FILETIME filetime;

    if (!SetupFindFirstLineW( hinf, L"Version", L"DriverVer", &context )) return;
    if (SetupGetStringFieldW( &context, 1, text, ARRAY_SIZE(text), NULL ) &&
        swscanf( text, L"%hu/%hu/%hu", &time.wMonth, &time.wDay, &time.wYear ) == 3)
    {
        swprintf( date, ARRAY_SIZE(date), L"%u-%u-%u", time.wMonth, time.wDay, time.wYear );
        set_string( key, L"DriverDate", date );
        if (SystemTimeToFileTime( &time, &filetime ))
            RegSetValueExW( key, L"DriverDateData", 0, REG_BINARY, (const BYTE *)&filetime, sizeof(filetime) );
    }
    if (SetupGetStringFieldW( &context, 2, version, ARRAY_SIZE(version), NULL ))
        set_string( key, L"DriverVersion", version );
}

/* The driver key's number: the device's own, or the first free one. */
static BOOL driver_key( HKEY device, const WCHAR *guid, WCHAR *driver, DWORD size )
{
    WCHAR path[128];
    DWORD len = size * sizeof(WCHAR);
    HKEY key;
    unsigned int i;

    if (!RegQueryValueExW( device, L"Driver", NULL, NULL, (BYTE *)driver, &len ) && !wcsnicmp( driver, guid, wcslen( guid ) ))
        return TRUE;
    for (i = 0; i < 10000; i++)
    {
        swprintf( path, ARRAY_SIZE(path), L"%s\\%s\\%04u", CLASS_KEY, guid, i );
        if (RegOpenKeyExW( HKEY_LOCAL_MACHINE, path, 0, KEY_READ, &key ))
        {
            swprintf( driver, size, L"%s\\%04u", guid, i );
            return TRUE;
        }
        RegCloseKey( key );
    }
    return FALSE;
}

static void write_device( const struct input_device *device, HINF hinf, const WCHAR *name, HINF input )
{
    const WCHAR *guid = device->keyboard ? KEYBOARD_CLASS : MOUSE_CLASS;
    WCHAR path[256], driver[64], install[160], value[256], mark[160];
    struct match match;
    DWORD size = sizeof(mark);
    HKEY key, drv;

    swprintf( path, ARRAY_SIZE(path), L"%s\\%s", ENUM_KEY, device->instance );
    if (RegCreateKeyExW( HKEY_LOCAL_MACHINE, path, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &key, NULL )) return;
    if (!RegQueryValueExW( key, MARK, NULL, NULL, (BYTE *)mark, &size ) && !wcscmp( mark, device->mark ))
    {
        RegCloseKey( key );  /* as it was written */
        return;
    }
    if (!match_driver( hinf, name, device->ids, &match ) || !driver_key( key, guid, driver, ARRAY_SIZE(driver) ))
    {
        RegCloseKey( key );
        return;
    }
    RegSetValueExW( key, L"HardwareID", 0, REG_MULTI_SZ, (const BYTE *)device->ids, device->ids_size );
    /* Windows 7 gives a HID device an empty list and a PS/2 one none */
    if (device->ps2) RegDeleteValueW( key, L"CompatibleIDs" );
    else RegSetValueExW( key, L"CompatibleIDs", 0, REG_MULTI_SZ, (const BYTE *)L"\0", 2 * sizeof(WCHAR) );
    set_string( key, L"ClassGUID", guid );
    set_string( key, L"Class", device->keyboard ? L"Keyboard" : L"Mouse" );
    set_string( key, L"DeviceDesc", match.description );
    set_string( key, L"Mfg", match.manufacturer );
    set_string( key, L"Driver", driver );
    set_dword( key, L"ConfigFlags", 0 );
    set_dword( key, L"Capabilities", device->ps2 ? 0x20 : 0xa0 );
    set_string( key, L"Service", device->ps2 ? L"i8042prt" : device->keyboard ? L"kbdhid" : L"mouhid" );

    swprintf( path, ARRAY_SIZE(path), L"%s\\%s", CLASS_KEY, driver );
    if (!RegCreateKeyExW( HKEY_LOCAL_MACHINE, path, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &drv, NULL ))
    {
        INFCONTEXT context;

        set_string( drv, L"DriverDesc", match.description );
        set_string( drv, L"InfPath", name );
        set_string( drv, L"InfSection", match.section );
        set_string( drv, L"MatchingDeviceId", match.id );
        if (SetupFindFirstLineW( hinf, L"Version", L"Provider", &context ) &&
            SetupGetStringFieldW( &context, 1, value, ARRAY_SIZE(value), NULL ))
        {
            localize( hinf, name, value, ARRAY_SIZE(value) );
            set_string( drv, L"ProviderName", value );
        }
        write_driver_version( hinf, drv );
        RegDeleteValueW( drv, L"LocationInformationOverride" );
        if (decorated( hinf, match.section, install, ARRAY_SIZE(install) ))
        {
            if (wcslen( install ) > wcslen( match.section ))
                set_string( drv, L"InfSectionExt", install + wcslen( match.section ) );
            /* where the device is, as the device manager shows it */
            if (addreg_value( hinf, name, install, L"LocationInformationOverride", value, ARRAY_SIZE(value) ))
            {
                set_string( drv, L"LocationInformationOverride", value );
                set_string( key, L"LocationInformation", value );
            }
        }
        RegCloseKey( drv );
    }
    /* a USB device's parent, input.inf's USB input device */
    if (device->usb && input != INVALID_HANDLE_VALUE)
    {
        static const WCHAR usb[] = L"USB\\Class_03&SubClass_01\0USB\\Class_03\0";
        struct match parent;

        if (match_driver( input, L"input.inf", usb, &parent )) set_string( key, L"LocationInformation", parent.description );
    }
    set_string( key, MARK, device->mark );
    RegCloseKey( key );
}

/* The devices this file wrote whose Linux device is gone. */
static void remove_devices( const struct input_device *devices, unsigned int count )
{
    static const WCHAR *enumerators[] = {L"ACPI", L"HID"};
    WCHAR path[256], name[128], instance[128], mark[160], driver[64];
    unsigned int e, i, j, k;
    DWORD len, size;
    HKEY parent, child, key;

    for (e = 0; e < ARRAY_SIZE(enumerators); e++)
    {
        swprintf( path, ARRAY_SIZE(path), L"%s\\%s", ENUM_KEY, enumerators[e] );
        if (RegOpenKeyExW( HKEY_LOCAL_MACHINE, path, 0, KEY_ALL_ACCESS, &parent )) continue;
        for (i = 0; len = ARRAY_SIZE(name), !RegEnumKeyExW( parent, i, name, &len, NULL, NULL, NULL, NULL ); i++)
        {
            if (RegOpenKeyExW( parent, name, 0, KEY_ALL_ACCESS, &child )) continue;
            for (j = 0; len = ARRAY_SIZE(instance), !RegEnumKeyExW( child, j, instance, &len, NULL, NULL, NULL, NULL ); )
            {
                BOOL keep = TRUE;

                if (!RegOpenKeyExW( child, instance, 0, KEY_READ, &key ))
                {
                    size = sizeof(mark);
                    if (!RegQueryValueExW( key, MARK, NULL, NULL, (BYTE *)mark, &size ))
                    {
                        swprintf( path, ARRAY_SIZE(path), L"%s\\%s\\%s", enumerators[e], name, instance );
                        for (k = 0, keep = FALSE; k < count && !keep; k++)
                            keep = !wcsicmp( devices[k].instance, path ) && !wcscmp( devices[k].mark, mark );
                        size = sizeof(driver);
                        if (!keep && !RegQueryValueExW( key, L"Driver", NULL, NULL, (BYTE *)driver, &size ))
                        {
                            swprintf( path, ARRAY_SIZE(path), L"%s\\%s", CLASS_KEY, driver );
                            RegDeleteTreeW( HKEY_LOCAL_MACHINE, path );
                        }
                    }
                    RegCloseKey( key );
                }
                if (keep || RegDeleteTreeW( child, instance )) j++;
                else
                {
                    TRACE( "removed %s\\%s\\%s\n", debugstr_w(enumerators[e]), debugstr_w(name), debugstr_w(instance) );
                    RegDeleteKeyW( child, instance );
                }
            }
            RegCloseKey( child );
        }
        RegCloseKey( parent );
    }
}

void win4wine_input_devices( const GUID *class_guid )
{
    static const GUID mouse = {0x4d36e96f, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};
    static const GUID keyboard = {0x4d36e96b, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};
    WCHAR mouse_inf[MAX_PATH], keyboard_inf[MAX_PATH], input_inf[MAX_PATH];
    struct input_device *devices;
    HINF hinf[2], input;
    unsigned int count, i;

    if (win4wine_shell() != WIN4WINE_SHELL_XP) return;
    if (class_guid && !IsEqualGUID( class_guid, &mouse ) && !IsEqualGUID( class_guid, &keyboard )) return;

    hinf[0] = open_inf( L"msmouse.inf", mouse_inf, ARRAY_SIZE(mouse_inf) );
    hinf[1] = open_inf( L"keyboard.inf", keyboard_inf, ARRAY_SIZE(keyboard_inf) );
    if (hinf[0] == INVALID_HANDLE_VALUE || hinf[1] == INVALID_HANDLE_VALUE)
    {
        TRACE( "no msmouse.inf or keyboard.inf in inf\\win4wine\n" );
        if (hinf[0] != INVALID_HANDLE_VALUE) SetupCloseInfFile( hinf[0] );
        if (hinf[1] != INVALID_HANDLE_VALUE) SetupCloseInfFile( hinf[1] );
        return;
    }
    input = open_inf( L"input.inf", input_inf, ARRAY_SIZE(input_inf) );
    if (!(devices = calloc( MAX_DEVICES, sizeof(*devices) ))) goto done;
    count = read_input_devices( devices, MAX_DEVICES );

    EnterCriticalSection( &section );
    install_class( hinf[0], L"msmouse.inf", MOUSE_CLASS );
    install_class( hinf[1], L"keyboard.inf", KEYBOARD_CLASS );
    for (i = 0; i < count; i++)
        write_device( &devices[i], hinf[devices[i].keyboard], devices[i].keyboard ? L"keyboard.inf" : L"msmouse.inf",
                      input );
    remove_devices( devices, count );
    LeaveCriticalSection( &section );
    free( devices );

done:
    SetupCloseInfFile( hinf[0] );
    SetupCloseInfFile( hinf[1] );
    if (input != INVALID_HANDLE_VALUE) SetupCloseInfFile( input );
}
