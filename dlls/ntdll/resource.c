/*
 * PE file resources
 *
 * Copyright 1995 Thomas Sandford
 * Copyright 1996 Martin von Loewis
 * Copyright 2003 Alexandre Julliard
 *
 * Based on the Win16 resource handling code in loader/resource.c
 * Copyright 1993 Robert J. Amstadt
 * Copyright 1995 Alexandre Julliard
 * Copyright 1997 Marcus Meissner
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
#include <sys/types.h>

#include "ntstatus.h"
#include "windef.h"
#include "winbase.h"
#include "winnt.h"
#include "winternl.h"
#include "ntdll_misc.h"
#include "wine/asm.h"
#include "wine/exception.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(resource);

#define IS_INTRESOURCE(x)       (((ULONG_PTR)(x) >> 16) == 0)

/**********************************************************************
 *  is_data_file_module
 *
 * Check if a module handle is for a LOAD_LIBRARY_AS_DATAFILE module.
 */
static inline BOOL is_data_file_module( HMODULE hmod )
{
    return (ULONG_PTR)hmod & 1;
}


/**********************************************************************
 *  find_first_entry
 *
 * Find the first suitable entry in a resource directory
 */
static const IMAGE_RESOURCE_DIRECTORY *find_first_entry( const IMAGE_RESOURCE_DIRECTORY *dir,
                                                         const void *root, int want_dir )
{
    const IMAGE_RESOURCE_DIRECTORY_ENTRY *entry = (const IMAGE_RESOURCE_DIRECTORY_ENTRY *)(dir + 1);
    int pos;

    for (pos = 0; pos < dir->NumberOfNamedEntries + dir->NumberOfIdEntries; pos++)
    {
        if (!entry[pos].DataIsDirectory == !want_dir)
            return (const IMAGE_RESOURCE_DIRECTORY *)((const char *)root + entry[pos].OffsetToDirectory);
    }
    return NULL;
}


/**********************************************************************
 *  find_entry_by_id
 *
 * Find an entry by id in a resource directory
 */
static const IMAGE_RESOURCE_DIRECTORY *find_entry_by_id( const IMAGE_RESOURCE_DIRECTORY *dir,
                                                         WORD id, const void *root, int want_dir )
{
    const IMAGE_RESOURCE_DIRECTORY_ENTRY *entry;
    int min, max, pos;

    entry = (const IMAGE_RESOURCE_DIRECTORY_ENTRY *)(dir + 1);
    min = dir->NumberOfNamedEntries;
    max = min + dir->NumberOfIdEntries - 1;
    while (min <= max)
    {
        pos = (min + max) / 2;
        if (entry[pos].Id == id)
        {
            if (!entry[pos].DataIsDirectory == !want_dir)
            {
                TRACE("root %p dir %p id %04x ret %p\n",
                      root, dir, id, (const char*)root + entry[pos].OffsetToDirectory);
                return (const IMAGE_RESOURCE_DIRECTORY *)((const char *)root + entry[pos].OffsetToDirectory);
            }
            break;
        }
        if (entry[pos].Id > id) max = pos - 1;
        else min = pos + 1;
    }
    TRACE("root %p dir %p id %04x not found\n", root, dir, id );
    return NULL;
}


/**********************************************************************
 *  find_entry_by_name
 *
 * Find an entry by name in a resource directory
 */
static const IMAGE_RESOURCE_DIRECTORY *find_entry_by_name( const IMAGE_RESOURCE_DIRECTORY *dir,
                                                           LPCWSTR name, const void *root,
                                                           int want_dir )
{
    const IMAGE_RESOURCE_DIRECTORY_ENTRY *entry;
    const IMAGE_RESOURCE_DIR_STRING_U *str;
    int min, max, res, pos, namelen;

    if (IS_INTRESOURCE(name)) return find_entry_by_id( dir, LOWORD(name), root, want_dir );
    entry = (const IMAGE_RESOURCE_DIRECTORY_ENTRY *)(dir + 1);
    namelen = wcslen(name);
    min = 0;
    max = dir->NumberOfNamedEntries - 1;
    while (min <= max)
    {
        pos = (min + max) / 2;
        str = (const IMAGE_RESOURCE_DIR_STRING_U *)((const char *)root + entry[pos].NameOffset);
        res = wcsncmp( name, str->NameString, str->Length );
        if (!res && namelen == str->Length)
        {
            if (!entry[pos].DataIsDirectory == !want_dir)
            {
                TRACE("root %p dir %p name %s ret %p\n",
                      root, dir, debugstr_w(name), (const char*)root + entry[pos].OffsetToDirectory);
                return (const IMAGE_RESOURCE_DIRECTORY *)((const char *)root + entry[pos].OffsetToDirectory);
            }
            break;
        }
        if (res < 0) max = pos - 1;
        else min = pos + 1;
    }
    TRACE("root %p dir %p name %s not found\n", root, dir, debugstr_w(name) );
    return NULL;
}


/**********************************************************************
 *  find_entry
 *
 * Find a resource entry
 */
static NTSTATUS find_entry( HMODULE hmod, const LDR_RESOURCE_INFO *info,
                            ULONG level, const void **ret, int want_dir )
{
    ULONG size;
    const void *root;
    const IMAGE_RESOURCE_DIRECTORY *resdirptr;
    LANGID list[128];  /* list of languages to try */
    ULONG i, count;

    root = RtlImageDirectoryEntryToData( hmod, TRUE, IMAGE_DIRECTORY_ENTRY_RESOURCE, &size );
    if (!root) return STATUS_RESOURCE_DATA_NOT_FOUND;
    if (size < sizeof(*resdirptr)) return STATUS_RESOURCE_DATA_NOT_FOUND;
    resdirptr = root;

    if (!level--) goto done;
    if (!(*ret = find_entry_by_name( resdirptr, (LPCWSTR)info->Type, root, want_dir || level )))
        return STATUS_RESOURCE_TYPE_NOT_FOUND;
    if (!level--) return STATUS_SUCCESS;

    resdirptr = *ret;
    if (!(*ret = find_entry_by_name( resdirptr, (LPCWSTR)info->Name, root, want_dir || level )))
        return STATUS_RESOURCE_NAME_NOT_FOUND;
    if (!level--) return STATUS_SUCCESS;
    if (level) return STATUS_INVALID_PARAMETER;  /* level > 3 */

    resdirptr = *ret;
    count = get_resource_lcids( list, ARRAY_SIZE(list), info->Language );
    for (i = 0; i < count; i++)
        if ((*ret = find_entry_by_id( resdirptr, list[i], root, want_dir ))) return STATUS_SUCCESS;

    /* if no explicitly specified language, return the first entry */
    if (PRIMARYLANGID(info->Language) == LANG_NEUTRAL)
    {
        if ((*ret = find_first_entry( resdirptr, root, want_dir ))) return STATUS_SUCCESS;
    }
    return STATUS_RESOURCE_LANG_NOT_FOUND;

done:
    *ret = resdirptr;
    return STATUS_SUCCESS;
}


/**********************************************************************
 *  MUI files
 *
 * A language neutral module (one with an RT_MUI resource, "MUI") keeps the
 * resources of each language in <dir>\<language>\<file name>.mui. Those
 * not found in the module are looked up there, in the user's UI language,
 * then in English (United States).
 */
struct mui_file
{
    const void *module;  /* module base (without the data file bits) */
    HMODULE     handle;  /* the MUI file mapped as data, or 0 */
    SIZE_T      size;
    WCHAR      *name;    /* the module's NT file name, or NULL */
};

static struct mui_file *mui_files;
static unsigned int mui_count, mui_capacity;
static RTL_CRITICAL_SECTION mui_section;
static RTL_CRITICAL_SECTION_DEBUG mui_section_debug =
{
    0, 0, &mui_section,
    { &mui_section_debug.ProcessLocksList, &mui_section_debug.ProcessLocksList },
      0, 0, { (DWORD_PTR)(__FILE__ ": mui_section") }
};
static RTL_CRITICAL_SECTION mui_section = { &mui_section_debug, -1, 0, 0, 0, 0 };

static BOOL is_language_neutral( HMODULE hmod )
{
    LDR_RESOURCE_INFO info = { .Type = (ULONG_PTR)L"MUI", .Name = 1 };
    const void *res;

    return !find_entry( hmod, &info, 2, &res, TRUE );
}

static HMODULE map_mui_file( const UNICODE_STRING *path, SIZE_T *size )
{
    OBJECT_ATTRIBUTES attr;
    IO_STATUS_BLOCK io;
    HANDLE file, section;
    void *base = NULL;
    NTSTATUS status;

    ULONG redirect = 0;

    /* PATH is beside the module's own file, whose name is already the real one:
     * a 32-bit process that maps a 64-bit system32 DLL (through sysnative) must
     * not be sent to syswow64 for its MUI file. */
    InitializeObjectAttributes( &attr, (UNICODE_STRING *)path, OBJ_CASE_INSENSITIVE, 0, NULL );
    RtlWow64EnableFsRedirectionEx( TRUE, &redirect );
    status = NtOpenFile( &file, GENERIC_READ | SYNCHRONIZE, &attr, &io, FILE_SHARE_READ | FILE_SHARE_DELETE,
                         FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE );
    RtlWow64EnableFsRedirectionEx( redirect, &redirect );
    if (status) return 0;
    status = NtCreateSection( &section, SECTION_MAP_READ | SECTION_QUERY, NULL, NULL, PAGE_READONLY, SEC_COMMIT, file );
    NtClose( file );
    if (status) return 0;
    *size = 0;
    status = NtMapViewOfSection( section, NtCurrentProcess(), &base, 0, 0, NULL, size, ViewShare, 0, PAGE_READONLY );
    NtClose( section );
    if (status) return 0;
    if (!RtlImageNtHeader( base ))
    {
        NtUnmapViewOfSection( NtCurrentProcess(), base );
        return 0;
    }
    return (HMODULE)((ULONG_PTR)base | 1);
}

/* the MUI file of the module at BASE, whose file is NAME (an NT path) */
static HMODULE open_mui_file( const UNICODE_STRING *name, SIZE_T *size )
{
    WCHAR *path, *file;
    UNICODE_STRING language, str;
    LANGID lang;
    HMODULE handle = 0;
    unsigned int i, dir;

    for (dir = name->Length / sizeof(WCHAR); dir && name->Buffer[dir - 1] != '\\'; dir--);
    if (!dir) return 0;
    file = name->Buffer + dir;
    if (!(path = RtlAllocateHeap( GetProcessHeap(), 0, name->Length + (LOCALE_NAME_MAX_LENGTH + 8) * sizeof(WCHAR) )))
        return 0;
    for (i = 0; i < 2 && !handle; i++)
    {
        WCHAR buffer[LOCALE_NAME_MAX_LENGTH];

        if (i == 0)
        {
            NtQueryDefaultUILanguage( &lang );
            language.Buffer = buffer;
            language.MaximumLength = sizeof(buffer);
            if (RtlLcidToLocaleName( lang, &language, 0, FALSE )) continue;
        }
        else RtlInitUnicodeString( &language, L"en-US" );
        memcpy( path, name->Buffer, dir * sizeof(WCHAR) );
        memcpy( path + dir, language.Buffer, language.Length );
        swprintf( path + dir + language.Length / sizeof(WCHAR), name->Length / sizeof(WCHAR) - dir + 6,
                  L"\\%.*s.mui", (int)(name->Length / sizeof(WCHAR) - dir), file );
        RtlInitUnicodeString( &str, path );
        if ((handle = map_mui_file( &str, size ))) TRACE( "%s\n", debugstr_us( &str ));
    }
    RtlFreeHeap( GetProcessHeap(), 0, path );
    return handle;
}

/* the module's NT file name */
static BOOL get_module_file_name( HMODULE hmod, UNICODE_STRING *name, BYTE *buffer, SIZE_T len )
{
    MEMORY_SECTION_NAME *info = (MEMORY_SECTION_NAME *)buffer;

    if (NtQueryVirtualMemory( NtCurrentProcess(), (void *)((ULONG_PTR)hmod & ~3), MemoryMappedFilenameInformation,
                              info, len, NULL )) return FALSE;
    *name = info->SectionFileName;
    return TRUE;
}

static HMODULE find_mui_file( HMODULE hmod )
{
    const void *base = (const void *)((ULONG_PTR)hmod & ~3);
    BYTE buffer[sizeof(MEMORY_SECTION_NAME) + MAX_PATH * 2 * sizeof(WCHAR)];
    UNICODE_STRING name;
    HMODULE handle = 0;
    SIZE_T size = 0;
    unsigned int i;

    RtlEnterCriticalSection( &mui_section );
    if (!get_module_file_name( hmod, &name, buffer, sizeof(buffer) )) name.Length = 0;
    for (i = 0; i < mui_count; i++)
        if (mui_files[i].module == base) break;
    /* A module unloaded and another loaded at its base (a DLL loaded as a data
     * file for an icon or a string, then DeviceCenter.dll): the entry is the
     * other module's. Its MUI file stays mapped: its resources may be in use. */
    if (i < mui_count && name.Length && (!mui_files[i].name ||
        wcsnicmp( mui_files[i].name, name.Buffer, name.Length / sizeof(WCHAR) ) ||
        mui_files[i].name[name.Length / sizeof(WCHAR)]))
    {
        TRACE( "%p is now %s\n", base, debugstr_us( &name ));
        RtlFreeHeap( GetProcessHeap(), 0, mui_files[i].name );
        mui_files[i] = mui_files[--mui_count];
        i = mui_count;
    }
    if (i < mui_count) handle = mui_files[i].handle;
    else
    {
        if (name.Length && is_language_neutral( hmod ))
            handle = open_mui_file( &name, &size );
        if (mui_count == mui_capacity)
        {
            unsigned int capacity = max( 16, mui_capacity * 2 );
            struct mui_file *files = RtlReAllocateHeap( GetProcessHeap(), 0, mui_files, capacity * sizeof(*files) );
            if (!mui_files) files = RtlAllocateHeap( GetProcessHeap(), 0, capacity * sizeof(*files) );
            if (files)
            {
                mui_files = files;
                mui_capacity = capacity;
            }
        }
        if (mui_count < mui_capacity)
        {
            mui_files[mui_count].module = base;
            mui_files[mui_count].handle = handle;
            mui_files[mui_count].size = size;
            mui_files[mui_count].name = NULL;
            if (name.Length && (mui_files[mui_count].name = RtlAllocateHeap( GetProcessHeap(), 0, name.Length + sizeof(WCHAR) )))
            {
                memcpy( mui_files[mui_count].name, name.Buffer, name.Length );
                mui_files[mui_count].name[name.Length / sizeof(WCHAR)] = 0;
            }
            mui_count++;
        }
    }
    RtlLeaveCriticalSection( &mui_section );
    return handle;
}

/* the MUI file that holds ENTRY, a resource found for HMOD, or 0 */
static HMODULE mui_file_of_entry( HMODULE hmod, const void *entry )
{
    const void *base = (const void *)((ULONG_PTR)hmod & ~3);
    HMODULE handle = 0;
    unsigned int i;

    RtlEnterCriticalSection( &mui_section );
    for (i = 0; i < mui_count; i++)
    {
        const char *start = (const char *)((ULONG_PTR)mui_files[i].handle & ~3);
        if (mui_files[i].module == base && mui_files[i].handle &&
            (const char *)entry >= start && (const char *)entry < start + mui_files[i].size)
        {
            handle = mui_files[i].handle;
            break;
        }
    }
    RtlLeaveCriticalSection( &mui_section );
    return handle;
}

static NTSTATUS find_entry_mui( HMODULE hmod, const LDR_RESOURCE_INFO *info,
                                ULONG level, const void **ret, int want_dir )
{
    NTSTATUS status = find_entry( hmod, info, level, ret, want_dir );
    HMODULE mui;

    if ((status == STATUS_RESOURCE_TYPE_NOT_FOUND || status == STATUS_RESOURCE_NAME_NOT_FOUND ||
         status == STATUS_RESOURCE_LANG_NOT_FOUND) && (mui = find_mui_file( hmod )))
    {
        NTSTATUS mui_status = find_entry( mui, info, level, ret, want_dir );
        if (!mui_status) status = mui_status;
    }
    return status;
}


/**********************************************************************
 *	LdrFindResourceDirectory_U  (NTDLL.@)
 */
NTSTATUS WINAPI DECLSPEC_HOTPATCH LdrFindResourceDirectory_U( HMODULE hmod, const LDR_RESOURCE_INFO *info,
                                            ULONG level, const IMAGE_RESOURCE_DIRECTORY **dir )
{
    const void *res;
    NTSTATUS status;

    __TRY
    {
	if (info) TRACE( "module %p type %s name %s lang %04lx level %ld\n",
                     hmod, debugstr_w((LPCWSTR)info->Type),
                     level > 1 ? debugstr_w((LPCWSTR)info->Name) : "",
                     level > 2 ? info->Language : 0, level );

        status = find_entry_mui( hmod, info, level, &res, TRUE );
        if (status == STATUS_SUCCESS) *dir = res;
    }
    __EXCEPT_PAGE_FAULT
    {
        return GetExceptionCode();
    }
    __ENDTRY;
    return status;
}


/**********************************************************************
 *	LdrFindResource_U  (NTDLL.@)
 */
NTSTATUS WINAPI DECLSPEC_HOTPATCH LdrFindResource_U( HMODULE hmod, const LDR_RESOURCE_INFO *info,
                                   ULONG level, const IMAGE_RESOURCE_DATA_ENTRY **entry )
{
    const void *res;
    NTSTATUS status;

    __TRY
    {
	if (info) TRACE( "module %p type %s name %s lang %04lx level %ld\n",
                     hmod, debugstr_w((LPCWSTR)info->Type),
                     level > 1 ? debugstr_w((LPCWSTR)info->Name) : "",
                     level > 2 ? info->Language : 0, level );

        status = find_entry_mui( hmod, info, level, &res, FALSE );
        if (status == STATUS_SUCCESS) *entry = res;
    }
    __EXCEPT_PAGE_FAULT
    {
        return GetExceptionCode();
    }
    __ENDTRY;
    return status;
}


/* don't penalize other platforms with stuff needed on i386 for compatibility */
#ifdef __i386__
NTSTATUS WINAPI access_resource( HMODULE hmod, const IMAGE_RESOURCE_DATA_ENTRY *entry,
                                 void **ptr, ULONG *size )
#else
static inline NTSTATUS access_resource( HMODULE hmod, const IMAGE_RESOURCE_DATA_ENTRY *entry,
                                        void **ptr, ULONG *size )
#endif
{
    NTSTATUS status;
    HMODULE mui = mui_count ? mui_file_of_entry( hmod, entry ) : 0;

    if (mui) hmod = mui;
    __TRY
    {
        ULONG dirsize;

        if (!RtlImageDirectoryEntryToData( hmod, TRUE, IMAGE_DIRECTORY_ENTRY_RESOURCE, &dirsize ))
            status = STATUS_RESOURCE_DATA_NOT_FOUND;
        else
        {
            if (ptr)
            {
                BOOL is_data_file = is_data_file_module(hmod);
                hmod = (HMODULE)((ULONG_PTR)hmod & ~3);
                if (is_data_file)
                    *ptr = RtlImageRvaToVa( RtlImageNtHeader(hmod), hmod, entry->OffsetToData, NULL );
                else
                    *ptr = (char *)hmod + entry->OffsetToData;
            }
            if (size) *size = entry->Size;
            status = STATUS_SUCCESS;
        }
    }
    __EXCEPT_PAGE_FAULT
    {
        return GetExceptionCode();
    }
    __ENDTRY;
    return status;
}

/**********************************************************************
 *	LdrAccessResource  (NTDLL.@)
 *
 * NOTE
 * On x86, Shrinker, an executable compressor, depends on the
 * "call access_resource" instruction being there.
 */
#ifdef __i386__
__ASM_STDCALL_FUNC( LdrAccessResource, 16,
    "pushl %ebp\n\t"
    "movl %esp, %ebp\n\t"
    "subl $4,%esp\n\t"
    "pushl 24(%ebp)\n\t"
    "pushl 20(%ebp)\n\t"
    "pushl 16(%ebp)\n\t"
    "pushl 12(%ebp)\n\t"
    "pushl 8(%ebp)\n\t"
    "call " __ASM_STDCALL("access_resource",16) "\n\t"
    "leave\n\t"
    "ret $16"
)
#else
NTSTATUS WINAPI LdrAccessResource( HMODULE hmod, const IMAGE_RESOURCE_DATA_ENTRY *entry,
                                   void **ptr, ULONG *size )
{
    return access_resource( hmod, entry, ptr, size );
}
#endif

/**********************************************************************
 *	RtlFindMessage  (NTDLL.@)
 */
NTSTATUS WINAPI RtlFindMessage( HMODULE hmod, ULONG type, ULONG lang,
                                ULONG msg_id, const MESSAGE_RESOURCE_ENTRY **ret )
{
    const MESSAGE_RESOURCE_DATA *data;
    const MESSAGE_RESOURCE_BLOCK *block;
    const IMAGE_RESOURCE_DATA_ENTRY *rsrc;
    LDR_RESOURCE_INFO info;
    NTSTATUS status;
    void *ptr;
    unsigned int i;

    info.Type     = type;
    info.Name     = 1;
    info.Language = lang;

    if ((status = LdrFindResource_U( hmod, &info, 3, &rsrc )) != STATUS_SUCCESS)
        return status;
    if ((status = LdrAccessResource( hmod, rsrc, &ptr, NULL )) != STATUS_SUCCESS)
        return status;

    data = ptr;
    block = data->Blocks;
    for (i = 0; i < data->NumberOfBlocks; i++, block++)
    {
        if (msg_id >= block->LowId && msg_id <= block->HighId)
        {
            const MESSAGE_RESOURCE_ENTRY *entry;

            entry = (const MESSAGE_RESOURCE_ENTRY *)((const char *)data + block->OffsetToEntries);
            for (i = msg_id - block->LowId; i > 0; i--)
                entry = (const MESSAGE_RESOURCE_ENTRY *)((const char *)entry + entry->Length);
            *ret = entry;
            return STATUS_SUCCESS;
        }
    }
    return STATUS_MESSAGE_NOT_FOUND;
}
