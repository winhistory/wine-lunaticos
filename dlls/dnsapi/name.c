/*
 * DNS support
 *
 * Copyright (C) 2006 Matthew Kehrer
 * Copyright (C) 2006 Hans Leidekker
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
#include "winerror.h"
#include "winnls.h"
#include "windns.h"

#include "wine/debug.h"
#include "dnsapi.h"

WINE_DEFAULT_DEBUG_CHANNEL(dnsapi);

/******************************************************************************
 * DnsNameCompare_A               [DNSAPI.@]
 *
 */
BOOL WINAPI DnsNameCompare_A( const char *name1, const char *name2 )
{
    BOOL ret;
    WCHAR *name1W, *name2W;

    TRACE( "(%s,%s)\n", debugstr_a(name1), debugstr_a(name2) );

    name1W = strdup_aw( name1 );
    name2W = strdup_aw( name2 );

    ret = DnsNameCompare_W( name1W, name2W );

    free( name1W );
    free( name2W );

    return ret;
}

/******************************************************************************
 * DnsNameCompare_W               [DNSAPI.@]
 *
 */
BOOL WINAPI DnsNameCompare_W( const WCHAR *name1, const WCHAR *name2 )
{
    const WCHAR *p, *q;

    TRACE( "(%s,%s)\n", debugstr_w(name1), debugstr_w(name2) );

    if (!name1 && !name2) return TRUE;
    if (!name1 || !name2) return FALSE;

    p = name1 + lstrlenW( name1 );
    q = name2 + lstrlenW( name2 );

    while (p > name1 && p[-1] == '.') p--;
    while (q > name2 && q[-1] == '.') q--;

    return CompareStringOrdinal( name1, p - name1, name2, q - name2, TRUE ) == CSTR_EQUAL;
}

/* What DnsNameCompareEx_* answer (DNS_NAME_COMPARE_STATUS). */
enum
{
    DnsNameCompareNotEqual,
    DnsNameCompareEqual,
    DnsNameCompareLeftParent,
    DnsNameCompareRightParent,
    DnsNameCompareInvalid
};

/* Whether PARENT is a domain above NAME: NAME ends with "." and PARENT. */
static BOOL is_parent( const WCHAR *parent, int parent_len, const WCHAR *name, int name_len )
{
    return parent_len && name_len > parent_len && name[name_len - parent_len - 1] == '.' &&
           !wcsnicmp( name + name_len - parent_len, parent, parent_len );
}

/* The length of NAME without one dot at the end. */
static int name_length( const WCHAR *name )
{
    int len = wcslen( name );
    return len && name[len - 1] == '.' ? len - 1 : len;
}

/******************************************************************************
 * DnsNameCompareEx_W             [DNSAPI.@]
 *
 * As Windows XP answers: whether the names are the same, case and a dot at the
 * end aside, or one is a domain above the other; a name that is not a valid
 * domain name is DnsNameCompareInvalid. The root (".") is no one's parent.
 */
DWORD WINAPI DnsNameCompareEx_W( const WCHAR *name1, const WCHAR *name2, DWORD reserved )
{
    DNS_STATUS status1, status2;
    int len1, len2;

    TRACE( "(%s, %s, %#lx)\n", debugstr_w(name1), debugstr_w(name2), reserved );

    if (!name1 || !name2) return DnsNameCompareInvalid;
    status1 = DnsValidateName_W( name1, DnsNameDomain );
    status2 = DnsValidateName_W( name2, DnsNameDomain );
    if ((status1 && status1 != DNS_ERROR_NON_RFC_NAME) || (status2 && status2 != DNS_ERROR_NON_RFC_NAME))
        return DnsNameCompareInvalid;
    len1 = name_length( name1 );
    len2 = name_length( name2 );
    if (len1 == len2 && !wcsnicmp( name1, name2, len1 )) return DnsNameCompareEqual;
    if (is_parent( name1, len1, name2, len2 )) return DnsNameCompareLeftParent;
    if (is_parent( name2, len2, name1, len1 )) return DnsNameCompareRightParent;
    return DnsNameCompareNotEqual;
}

/******************************************************************************
 * DnsNameCompareEx_A             [DNSAPI.@]
 */
DWORD WINAPI DnsNameCompareEx_A( const char *name1, const char *name2, DWORD reserved )
{
    WCHAR *name1W = strdup_aw( name1 ), *name2W = strdup_aw( name2 );
    DWORD ret = DnsNameCompareEx_W( name1W, name2W, reserved );

    free( name1W );
    free( name2W );
    return ret;
}

/******************************************************************************
 * DnsNameCompareEx_UTF8          [DNSAPI.@]
 */
DWORD WINAPI DnsNameCompareEx_UTF8( const char *name1, const char *name2, DWORD reserved )
{
    WCHAR *name1W = strdup_uw( name1 ), *name2W = strdup_uw( name2 );
    DWORD ret = DnsNameCompareEx_W( name1W, name2W, reserved );

    free( name1W );
    free( name2W );
    return ret;
}

/******************************************************************************
 * DnsStatusString                [DNSAPI.@]
 *
 * As Windows XP answers: "UNKNOWN", whatever the status. A cdecl function:
 * Windows XP's leaves its argument on the stack.
 */
const char * CDECL DnsStatusString( DNS_STATUS status )
{
    TRACE( "(%ld)\n", status );
    return "UNKNOWN";
}

/******************************************************************************
 * DnsValidateName_A              [DNSAPI.@]
 *
 */
DNS_STATUS WINAPI DnsValidateName_A( const char *name, DNS_NAME_FORMAT format )
{
    WCHAR *nameW;
    DNS_STATUS ret;

    TRACE( "(%s, %d)\n", debugstr_a(name), format );

    nameW = strdup_aw( name );
    ret = DnsValidateName_W( nameW, format );

    free( nameW );
    return ret;
}

/******************************************************************************
 * DnsValidateName_UTF8           [DNSAPI.@]
 *
 */
DNS_STATUS WINAPI DnsValidateName_UTF8( const char *name, DNS_NAME_FORMAT format )
{
    WCHAR *nameW;
    DNS_STATUS ret;

    TRACE( "(%s, %d)\n", debugstr_a(name), format );

    nameW = strdup_uw( name );
    ret = DnsValidateName_W( nameW, format );

    free( nameW );
    return ret;
}

#define HAS_EXTENDED        0x0001
#define HAS_NUMERIC         0x0002
#define HAS_NON_NUMERIC     0x0004
#define HAS_DOT             0x0008
#define HAS_DOT_DOT         0x0010
#define HAS_SPACE           0x0020
#define HAS_INVALID         0x0040
#define HAS_ASTERISK        0x0080
#define HAS_UNDERSCORE      0x0100
#define HAS_LONG_LABEL      0x0200

/******************************************************************************
 * DnsValidateName_W              [DNSAPI.@]
 *
 */
DNS_STATUS WINAPI DnsValidateName_W( const WCHAR *name, DNS_NAME_FORMAT format )
{
    const WCHAR *p;
    unsigned int i, j, state = 0;
    static const WCHAR invalid[] = L"{|}~[\\]^':;<=>?@!\"#$%&`()+/,";

    TRACE( "(%s, %d)\n", debugstr_w(name), format );

    if (!name) return ERROR_INVALID_NAME;

    for (p = name, i = 0, j = 0; *p; p++, i++, j++)
    {
        if (*p == '.')
        {
            j = 0;
            state |= HAS_DOT;
            if (p[1] == '.') state |= HAS_DOT_DOT;
        }
        else if (*p < '0' || *p > '9') state |= HAS_NON_NUMERIC;
        else state |= HAS_NUMERIC;

        if (j > 62) state |= HAS_LONG_LABEL;

        /* win4wine: Windows XP also takes control characters as invalid. */
        if (wcschr( invalid, *p ) || *p < 0x20) state |= HAS_INVALID;
        else if ((unsigned)*p > 127) state |= HAS_EXTENDED;
        else if (*p == ' ') state |= HAS_SPACE;
        else if (*p == '_') state |= HAS_UNDERSCORE;
        else if (*p == '*') state |= HAS_ASTERISK;
    }

    if (i == 0 || i > 255 ||
        (state & HAS_LONG_LABEL) ||
        (state & HAS_DOT_DOT) ||
        (name[0] == '.' && name[1])) return ERROR_INVALID_NAME;

    switch (format)
    {
    case DnsNameDomain:
    {
        if ((state & HAS_EXTENDED) || (state & HAS_UNDERSCORE))
            return DNS_ERROR_NON_RFC_NAME;
        if ((state & HAS_SPACE) ||
            (state & HAS_INVALID) ||
            (state & HAS_ASTERISK)) return DNS_ERROR_INVALID_NAME_CHAR;
        break;
    }
    case DnsNameDomainLabel:
    {
        if (state & HAS_DOT) return ERROR_INVALID_NAME;
        if ((state & HAS_EXTENDED) || (state & HAS_UNDERSCORE))
            return DNS_ERROR_NON_RFC_NAME;
        if ((state & HAS_SPACE) ||
            (state & HAS_INVALID) ||
            (state & HAS_ASTERISK)) return DNS_ERROR_INVALID_NAME_CHAR;
        break;
    }
    case DnsNameHostnameFull:
    {
        if ((state & HAS_EXTENDED) || (state & HAS_UNDERSCORE))
            return DNS_ERROR_NON_RFC_NAME;
        if ((state & HAS_SPACE) ||
            (state & HAS_INVALID) ||
            (state & HAS_ASTERISK)) return DNS_ERROR_INVALID_NAME_CHAR;
        break;
    }
    case DnsNameHostnameLabel:
    {
        if (state & HAS_DOT) return ERROR_INVALID_NAME;
        if ((state & HAS_EXTENDED) || (state & HAS_UNDERSCORE))
            return DNS_ERROR_NON_RFC_NAME;
        if ((state & HAS_SPACE) ||
            (state & HAS_INVALID) ||
            (state & HAS_ASTERISK)) return DNS_ERROR_INVALID_NAME_CHAR;
        break;
    }
    case DnsNameWildcard:
    {
        if (!(state & HAS_NON_NUMERIC) && (state & HAS_NUMERIC))
            return ERROR_INVALID_NAME;
        if (name[0] != '*') return ERROR_INVALID_NAME;
        if (name[1] && name[1] != '.')
            return DNS_ERROR_INVALID_NAME_CHAR;
        if ((state & HAS_EXTENDED) ||
            (state & HAS_SPACE) ||
            (state & HAS_INVALID)) return ERROR_INVALID_NAME;
        break;
    }
    case DnsNameSrvRecord:
    {
        if (!(state & HAS_NON_NUMERIC) && (state & HAS_NUMERIC))
            return ERROR_INVALID_NAME;
        if (name[0] != '_') return ERROR_INVALID_NAME;
        if ((state & HAS_UNDERSCORE) && !name[1])
            return DNS_ERROR_NON_RFC_NAME;
        if ((state & HAS_EXTENDED) ||
            (state & HAS_SPACE) ||
            (state & HAS_INVALID)) return ERROR_INVALID_NAME;
        break;
    }
    default:
        WARN( "unknown format: %d\n", format );
        break;
    }
    return ERROR_SUCCESS;
}
