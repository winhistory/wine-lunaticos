/*
 * Opt-in check for the external XP shell (win4wine)
 *
 * The changes made for the external XP shell apply only to processes that
 * have WIN4WINE_EXTERNAL_SHELL in their environment (with any value), so
 * that ordinary Wine applications keep Wine's behaviour. Unix libraries
 * read the Unix environment, PE modules (ntdll through Rtl) the process
 * environment. Each source file looks once and keeps the answer: painting a
 * window's frame asks thousands of times, and a lookup walks the whole
 * environment.
 *
 * WIN4WINE_SHELL names the session's shell when it is not XP's: win7 or
 * reactos (in any case). win4wine_shell() gives it, or WIN4WINE_SHELL_NONE
 * without the opt-in.
 */

#ifndef __WINE_WINE_WIN4WINE_H
#define __WINE_WINE_WIN4WINE_H

enum win4wine_shell
{
    WIN4WINE_SHELL_NONE,     /* not an external shell session */
    WIN4WINE_SHELL_XP,       /* no WIN4WINE_SHELL */
    WIN4WINE_SHELL_WIN7,
    WIN4WINE_SHELL_REACTOS,
    WIN4WINE_SHELL_OTHER,
};

/* NAME is WIN4WINE_SHELL's value, LEN characters */
#define WIN4WINE_SHELL_KIND(name, len) \
    (win4wine_shell_name_is( (name), (len), "win7" ) ? WIN4WINE_SHELL_WIN7 : \
     win4wine_shell_name_is( (name), (len), "reactos" ) ? WIN4WINE_SHELL_REACTOS : WIN4WINE_SHELL_OTHER)

#ifdef WINE_UNIX_LIB

#include <stdlib.h>
#include <string.h>

static inline BOOL win4wine_external_shell(void)
{
    static int external = -1;

    if (external < 0) external = getenv( "WIN4WINE_EXTERNAL_SHELL" ) != NULL;
    return external;
}

static inline BOOL win4wine_shell_name_is( const char *name, size_t len, const char *expected )
{
    return len == strlen( expected ) && !strncasecmp( name, expected, len );
}

static inline enum win4wine_shell win4wine_shell(void)
{
    static int kind = -1;

    if (!win4wine_external_shell()) return WIN4WINE_SHELL_NONE;
    if (kind < 0)
    {
        const char *name = getenv( "WIN4WINE_SHELL" );
        kind = name ? WIN4WINE_SHELL_KIND( name, strlen( name ) ) : WIN4WINE_SHELL_XP;
    }
    return kind;
}

#else

static inline BOOL win4wine_shell_name_is( const WCHAR *name, unsigned int len, const char *expected )
{
    unsigned int i;

    for (i = 0; i < len && expected[i]; i++)
        if ((name[i] >= 'A' && name[i] <= 'Z' ? name[i] + 'a' - 'A' : name[i]) != (unsigned char)expected[i])
            return FALSE;
    return i == len && !expected[i];
}

#ifdef _NTSYSTEM_

static inline BOOL win4wine_external_shell(void)
{
    static int external = -1;

    if (external < 0)
    {
        UNICODE_STRING name = RTL_CONSTANT_STRING( L"WIN4WINE_EXTERNAL_SHELL" ), value = { 0 };
        external = RtlQueryEnvironmentVariable_U( NULL, &name, &value ) != STATUS_VARIABLE_NOT_FOUND;
    }
    return external;
}

static inline enum win4wine_shell win4wine_shell(void)
{
    static int kind = -1;

    if (!win4wine_external_shell()) return WIN4WINE_SHELL_NONE;
    if (kind < 0)
    {
        UNICODE_STRING name = RTL_CONSTANT_STRING( L"WIN4WINE_SHELL" ), value;
        WCHAR buffer[16];
        NTSTATUS status;

        value.Buffer = buffer;
        value.Length = 0;
        value.MaximumLength = sizeof(buffer);
        status = RtlQueryEnvironmentVariable_U( NULL, &name, &value );
        if (status == STATUS_VARIABLE_NOT_FOUND) kind = WIN4WINE_SHELL_XP;
        else if (status) kind = WIN4WINE_SHELL_OTHER;
        else kind = WIN4WINE_SHELL_KIND( buffer, value.Length / sizeof(WCHAR) );
    }
    return kind;
}

#else

static inline BOOL win4wine_external_shell(void)
{
    static int external = -1;

    if (external < 0)
    {
        DWORD error = GetLastError();
        external = GetEnvironmentVariableW( L"WIN4WINE_EXTERNAL_SHELL", NULL, 0 ) != 0;
        SetLastError( error );
    }
    return external;
}

static inline enum win4wine_shell win4wine_shell(void)
{
    static int kind = -1;

    if (!win4wine_external_shell()) return WIN4WINE_SHELL_NONE;
    if (kind < 0)
    {
        DWORD error = GetLastError(), len;
        WCHAR buffer[16];

        if (!(len = GetEnvironmentVariableW( L"WIN4WINE_SHELL", buffer, ARRAY_SIZE(buffer) )))
            kind = GetLastError() == ERROR_ENVVAR_NOT_FOUND ? WIN4WINE_SHELL_XP : WIN4WINE_SHELL_OTHER;
        else kind = len < ARRAY_SIZE(buffer) ? WIN4WINE_SHELL_KIND( buffer, len ) : WIN4WINE_SHELL_OTHER;
        SetLastError( error );
    }
    return kind;
}

/* Whether NAME, in lower case, is among the program's compatibility layers, which
 * ntdll puts into __COMPAT_LAYER. */
static inline BOOL win4wine_has_layer(const char *name)
{
    DWORD error = GetLastError(), len;
    WCHAR layers[768], *p = layers;
    BOOL found = FALSE;

    len = GetEnvironmentVariableW( L"__COMPAT_LAYER", layers, ARRAY_SIZE(layers) );
    if (!len || len >= ARRAY_SIZE(layers)) layers[0] = 0;
    while (*p && !found)
    {
        /* separators, and marks of later Windows */
        while (*p == ' ' || *p == '\t' || *p == '!' || *p == '#' || *p == '~' || *p == '$') p++;
        for (len = 0; p[len] && p[len] != ' ' && p[len] != '\t'; len++) ;
        found = win4wine_shell_name_is( p, len, name );
        p += len;
    }
    SetLastError( error );
    return found;
}

/* Whether the program runs without visual styles. Needs no opt-in. */
static inline BOOL win4wine_themes_disabled(void)
{
    static int disabled = -1;

    if (disabled < 0) disabled = win4wine_has_layer( "disablethemes" );
    return disabled;
}

#endif

#endif

#endif  /* __WINE_WINE_WIN4WINE_H */
