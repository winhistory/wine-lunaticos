/*
 * CUPS functions
 *
 * Copyright 2021 Huw Davies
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
#if 0
#pragma makedep unix
#endif

#include "config.h"

#include <stdarg.h>
#include <ctype.h>
#include <limits.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>
#include <unistd.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#ifdef HAVE_CUPS_CUPS_H
#include <cups/cups.h>
#endif
#ifdef HAVE_CUPS_PPD_H
#include <cups/ppd.h>
#endif

#ifdef __APPLE__
#define GetCurrentProcess GetCurrentProcess_Mac
#define GetCurrentThread GetCurrentThread_Mac
#define GetProcessInformation GetProcessInformation_Mac
#define LoadResource LoadResource_Mac
#define Polygon Polygon_Mac
#include <ApplicationServices/ApplicationServices.h>
#undef GetCurrentProcess
#undef GetCurrentThread
#undef GetProcessInformation
#undef LoadResource
#undef Polygon
#endif

#include "ntstatus.h"
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "winuser.h"
#include "winerror.h"
#include "winreg.h"
#include "wingdi.h"
#include "winspool.h"
#include "ddk/winsplp.h"
#include "wine/debug.h"
#include "wine/unixlib.h"

#include "wspool.h"

WINE_DEFAULT_DEBUG_CHANNEL(winspool);

#ifdef SONAME_LIBCUPS

static void *libcups_handle;

#define CUPS_FUNCS \
    DO_FUNC(cupsCancelJob2); \
    DO_FUNC(cupsDoRequest); \
    DO_FUNC(cupsEncryption); \
    DO_FUNC(cupsFreeDests); \
    DO_FUNC(cupsFreeJobs); \
    DO_FUNC(cupsGetDests2); \
    DO_FUNC(cupsGetJobs2); \
    DO_FUNC(cupsGetOption); \
    DO_FUNC(cupsLastError); \
    DO_FUNC(cupsServer); \
    DO_FUNC(cupsSetPasswordCB2); \
    DO_FUNC(cupsUser); \
    DO_FUNC(httpAssembleURIf); \
    DO_FUNC(httpClose); \
    DO_FUNC(httpClearFields); \
    DO_FUNC(httpConnect2); \
    DO_FUNC(httpGet); \
    DO_FUNC(httpGetFd); \
    DO_FUNC(httpGetLength2); \
    DO_FUNC(httpRead2); \
    DO_FUNC(httpSetTimeout); \
    DO_FUNC(httpUpdate); \
    DO_FUNC(httpWait); \
    DO_FUNC(ippAddInteger); \
    DO_FUNC(ippAddString); \
    DO_FUNC(ippAddStrings); \
    DO_FUNC(ippDelete); \
    DO_FUNC(ippFirstAttribute); \
    DO_FUNC(ippGetCount); \
    DO_FUNC(ippGetInteger); \
    DO_FUNC(ippGetName); \
    DO_FUNC(ippGetString); \
    DO_FUNC(ippNewRequest); \
    DO_FUNC(ippNextAttribute); \
    DO_FUNC(ippPort);
#define CUPS_OPT_FUNCS \
    DO_FUNC(cupsGetPPD); \
    DO_FUNC(cupsGetPPD3);

#define DO_FUNC(f) static typeof(f) *p##f
CUPS_FUNCS;
#undef DO_FUNC
static const char *  (*pcupsGetPPD)(const char *);
static http_status_t (*pcupsGetPPD3)(http_t *, const char *, time_t *, char *, size_t);

#endif /* SONAME_LIBCUPS */

static NTSTATUS process_attach( void *args )
{
#ifdef SONAME_LIBCUPS
    libcups_handle = dlopen( SONAME_LIBCUPS, RTLD_NOW );
    TRACE( "%p: %s loaded\n", libcups_handle, SONAME_LIBCUPS );
    if (!libcups_handle) return STATUS_DLL_NOT_FOUND;

#define DO_FUNC(x) \
    p##x = dlsym( libcups_handle, #x ); \
    if (!p##x) \
    { \
        ERR( "failed to load symbol %s\n", #x ); \
        libcups_handle = NULL; \
        return STATUS_ENTRYPOINT_NOT_FOUND; \
    }
    CUPS_FUNCS;
#undef DO_FUNC
#define DO_FUNC(x) p##x = dlsym( libcups_handle, #x )
    CUPS_OPT_FUNCS;
#undef DO_FUNC
    return STATUS_SUCCESS;
#else /* SONAME_LIBCUPS */
    return STATUS_NOT_SUPPORTED;
#endif /* SONAME_LIBCUPS */
}


#ifdef SONAME_LIBCUPS
static WCHAR *cups_get_optionW( const char *opt_name, int num_options, cups_option_t *options )
{
    const char *value;
    WCHAR *ret;
    int len;

    value = pcupsGetOption( opt_name, num_options, options );
    if (!value) return NULL;

    len = strlen( value ) + 1;
    ret = malloc( len * sizeof(WCHAR) );
    if (ret) ntdll_umbstowcs( value, len, ret, len );

    return ret;
}

static cups_ptype_t cups_get_printer_type( const cups_dest_t *dest )
{
    const char *value;
    cups_ptype_t ret;
    char *end;

    value = pcupsGetOption( "printer-type", dest->num_options, dest->options );
    if (!value) return 0;
    ret = (cups_ptype_t)strtoul( value, &end, 10 );
    if (*end) ret = 0;
    return ret;
}

static BOOL cups_is_scanner( cups_dest_t *dest )
{
    return cups_get_printer_type( dest ) & 0x2000000 /* CUPS_PRINTER_SCANNER */;
}

static int cups_timed_out( http_t *http, void *data )
{
    return 0; /* give up */
}

/* A connection of the caller's own, which gives up after 2 seconds: on libcups' default connection
 * a server that does not answer is waited for without end.  Close it with httpClose.
 * When the server's backlog is full, connect() gives EAGAIN, which libcups takes for success; a
 * request then loops without end in cupsSendRequest, never waiting.  Such a socket has no peer. */
static http_t *cups_connect( void )
{
    http_t *http = phttpConnect2( pcupsServer(), pippPort(), NULL, AF_UNSPEC, pcupsEncryption(),
                                  1, 2000, NULL );
    struct sockaddr_storage peer;
    socklen_t len = sizeof(peer);

    if (!http) return NULL;
    if (getpeername( phttpGetFd( http ), (struct sockaddr *)&peer, &len ))
    {
        TRACE( "not connected, errno %d\n", errno );
        phttpClose( http );
        return NULL;
    }
    phttpSetTimeout( http, 2.0, cups_timed_out, NULL );
    return http;
}

static BOOL copy_file( const char *src, const char *dst )
{
    int fds[2] = { -1, -1 }, num;
    char buf[1024];
    BOOL ret = FALSE;

    fds[0] = open( src, O_RDONLY );
    fds[1] = open( dst, O_CREAT | O_TRUNC | O_WRONLY, 0666 );
    if (fds[0] == -1 || fds[1] == -1) goto fail;

    while ((num = read( fds[0], buf, sizeof(buf) )) != 0)
    {
        if (num == -1) goto fail;
        if (write( fds[1], buf, num ) != num) goto fail;
    }
    ret = TRUE;

fail:
    if (fds[1] != -1) close( fds[1] );
    if (fds[0] != -1) close( fds[0] );
    return ret;
}

/* cupsGetPPD3 does not call the timeout callback and waits for a server that never answers.  So
 * the download is done here, with a wait of at most 2 seconds before each read. */
static http_status_t get_ppd_limited( http_t *http, const char *name, const char *file )
{
    char resource[512], buf[4096], *p = resource;
    http_status_t status = HTTP_CONTINUE;
    BOOL ok = TRUE;
    int fd, n;
    off_t remaining;

    p += snprintf( p, sizeof(resource), "/printers/" );
    for (; *name && p < resource + sizeof(resource) - 8; name++)
    {
        if (isalnum( (unsigned char)*name ) || *name == '-' || *name == '_' || *name == '.') *p++ = *name;
        else p += sprintf( p, "%%%02X", (unsigned char)*name );
    }
    strcpy( p, ".ppd" );

    phttpClearFields( http );
    if (phttpGet( http, resource )) return HTTP_SERVICE_UNAVAILABLE;
    while (status == HTTP_CONTINUE)
    {
        if (!phttpWait( http, 2000 )) return HTTP_SERVICE_UNAVAILABLE;
        status = phttpUpdate( http );
    }
    if (status != HTTP_OK) return status;

    if ((fd = open( file, O_CREAT | O_TRUNC | O_WRONLY, 0666 )) == -1) return HTTP_SERVICE_UNAVAILABLE;
    remaining = phttpGetLength2( http ); /* -1 when chunked: then the end is read as data */
    while (remaining != 0)
    {
        if (!phttpWait( http, 2000 )) { ok = FALSE; break; }
        if ((n = phttpRead2( http, buf, sizeof(buf) )) < 0) { ok = FALSE; break; }
        if (!n) break; /* the end of the file */
        if (write( fd, buf, n ) != n) { ok = FALSE; break; }
        if (remaining > 0) remaining -= n;
    }
    close( fd );
    return ok ? status : HTTP_SERVICE_UNAVAILABLE;
}

static http_status_t cupsGetPPD3_wrapper( http_t *http, const char *name, time_t *modtime,
                                          char *buffer, size_t bufsize )
{
    const char *ppd;

    if (pcupsGetPPD3) return pcupsGetPPD3( http, name, modtime, buffer, bufsize );
    if (!pcupsGetPPD) return HTTP_NOT_FOUND;

    TRACE( "No cupsGetPPD3 implementation, so calling cupsGetPPD\n" );

    *modtime = 0;
    ppd = pcupsGetPPD( name );

    TRACE( "cupsGetPPD returns %s\n", debugstr_a(ppd) );

    if (!ppd) return HTTP_NOT_FOUND;

    if (rename( ppd, buffer ) == -1)
    {
        BOOL res = copy_file( ppd, buffer );
        unlink( ppd );
        if (!res) return HTTP_NOT_FOUND;
    }
    return HTTP_OK;
}
#endif /* SONAME_LIBCUPS */

static NTSTATUS enum_printers( void *args )
{
    const struct enum_printers_params *params = args;
#ifdef SONAME_LIBCUPS
    unsigned int num, i, name_len, comment_len, location_len, needed;
    WCHAR *comment, *location, *ptr;
    struct printer_info *info;
    cups_dest_t *dests = NULL;
    cups_job_t *jobs = NULL;
    const char *state;
    ipp_status_t error;
    http_t *http;
    int count;

    *params->num = 0;
    if (!libcups_handle) return STATUS_NOT_SUPPORTED;

    if (!(http = cups_connect()))
    {
        TRACE( "CUPS cannot be reached, error %#x\n", pcupsLastError() );
        return STATUS_CONNECTION_REFUSED;
    }
    /* cupsGetDests2 makes two requests.  When the first gets no answer, it reconnects for the second,
     * which cups_connect's check does not cover.  So ask for the jobs first: that is one request.  A
     * server error (0x05xx) is no answer; any other, such as a refusal, is one */
    count = pcupsGetJobs2( http, &jobs, NULL, 0, CUPS_WHICHJOBS_ACTIVE );
    error = pcupsLastError();
    if (count > 0) pcupsFreeJobs( count, jobs );
    if (count < 0 && (error & 0xff00) == IPP_STATUS_ERROR_INTERNAL)
    {
        TRACE( "CUPS did not answer, error %#x\n", error );
        phttpClose( http );
        return STATUS_CONNECTION_REFUSED;
    }
    count = pcupsGetDests2( http, &dests );
    error = pcupsLastError();
    phttpClose( http );

    /* No printers is a real answer, which CUPS may give as "not found"; any other error is none */
    if (count <= 0 && error != IPP_STATUS_ERROR_NOT_FOUND && error > IPP_STATUS_OK_CONFLICTING)
    {
        TRACE( "CUPS did not answer, error %#x\n", error );
        pcupsFreeDests( 0, dests );
        return STATUS_CONNECTION_REFUSED;
    }
    num = count > 0 ? count : 0;

    for (i = 0; i < num; i++)
    {
        if (cups_is_scanner( dests + i ))
        {
            TRACE( "Printer %d: %s - skipping scanner\n", i, debugstr_a( dests[i].name ) );
            continue;
        }
        TRACE( "Printer %d: %s\n", i, debugstr_a( dests[i].name ) );
        (*params->num)++;
    }

    needed = sizeof( *info ) * *params->num;
    info = params->printers;
    ptr = (WCHAR *)(info + *params->num);

    for (i = 0; i < num; i++)
    {
        if (cups_is_scanner( dests + i )) continue;

        comment = cups_get_optionW( "printer-info", dests[i].num_options, dests[i].options );
        location = cups_get_optionW( "printer-location", dests[i].num_options, dests[i].options );

        name_len = strlen( dests[i].name ) + 1;
        comment_len = comment ? wcslen( comment ) + 1 : 0;
        location_len = location ? wcslen( location ) + 1 : 0;
        needed += (name_len + comment_len + location_len) * sizeof(WCHAR);

        if (needed <= *params->size)
        {
            info->name = ptr;
            ntdll_umbstowcs( dests[i].name, name_len, info->name, name_len );
            info->comment = comment ? ptr + name_len : NULL;
            if (comment) memcpy( info->comment, comment, comment_len * sizeof(WCHAR) );
            info->location = location ? ptr + name_len + comment_len : NULL;
            if (location) memcpy( info->location, location, location_len * sizeof(WCHAR) );
            info->is_default = dests[i].is_default;
            state = pcupsGetOption( "printer-state", dests[i].num_options, dests[i].options );
            info->state = state ? strtoul( state, NULL, 10 ) : 0;
            info++;
            ptr += name_len + comment_len + location_len;
        }
        free( comment );
        free( location );
    }
    pcupsFreeDests( num, dests );

    if (needed > *params->size)
    {
        *params->size = needed;
        return STATUS_BUFFER_OVERFLOW;
    }
    return STATUS_SUCCESS;
#else
    *params->num = 0;
    return STATUS_NOT_SUPPORTED;
#endif /* SONAME_LIBCUPS */
}

static WCHAR *utf8_to_wstr( const char *str )
{
    int len;
    WCHAR *ret;

    if (!str) str = "";
    len = strlen( str ) + 1;
    if ((ret = malloc( len * sizeof(WCHAR) ))) ntdll_umbstowcs( str, len, ret, len );
    return ret;
}

/* CUPS's active jobs, of one queue or of all.  Only jobs that XP can number are listed: a CUPS
 * number below 1, or with the bit that task 5 adds (0x40000000), is left out. */
static NTSTATUS enum_jobs( void *args )
{
    const struct enum_jobs_params *params = args;
#ifdef SONAME_LIBCUPS
    unsigned int num = 0, i, needed, total = 0;
    WCHAR **strings = NULL, *ptr;
    struct job_info *info;
    cups_job_t *jobs = NULL;
    NTSTATUS status = STATUS_SUCCESS;
    char *queue = NULL;
    ipp_status_t error;
    http_t *http;
    int count;

    *params->num = 0;
    if (!libcups_handle) return STATUS_NOT_SUPPORTED;

    if (params->queue)
    {
        int len = wcslen( params->queue );
        if (!(queue = malloc( len * 3 + 1 ))) return STATUS_NO_MEMORY;
        ntdll_wcstoumbs( params->queue, len + 1, queue, len * 3 + 1, FALSE );
    }
    if (!(http = cups_connect()))
    {
        free( queue );
        return STATUS_CONNECTION_REFUSED;
    }
    count = pcupsGetJobs2( http, &jobs, queue, 0, CUPS_WHICHJOBS_ACTIVE );
    error = pcupsLastError();
    phttpClose( http );
    free( queue );

    /* a queue that is gone, or none: an empty list.  Any other error is no answer */
    if (count < 0)
    {
        if (error == IPP_STATUS_ERROR_NOT_FOUND) return STATUS_SUCCESS;
        TRACE( "CUPS did not answer, error %#x\n", error );
        return STATUS_CONNECTION_REFUSED;
    }
    if (!count) return STATUS_SUCCESS;

    /* the numbered jobs, and their strings as wide ones: strings[] is in the order of jobs[],
     * and has none for a job that is left out */
    if (!(strings = calloc( count * 3, sizeof(*strings) ))) status = STATUS_NO_MEMORY;
    for (i = 0; !status && i < count; i++)
    {
        if (jobs[i].id < 1 || (jobs[i].id & 0x40000000)) continue;
        if (!(strings[i * 3] = utf8_to_wstr( jobs[i].dest )) ||
            !(strings[i * 3 + 1] = utf8_to_wstr( jobs[i].title )) ||
            !(strings[i * 3 + 2] = utf8_to_wstr( jobs[i].user )))
        {
            status = STATUS_NO_MEMORY;
            break;
        }
        total += wcslen( strings[i * 3] ) + wcslen( strings[i * 3 + 1] ) + wcslen( strings[i * 3 + 2] ) + 3;
        num++;
    }
    needed = num * sizeof(*info) + total * sizeof(WCHAR);

    if (!status && needed > *params->size)
    {
        *params->size = needed;
        status = STATUS_BUFFER_OVERFLOW;
    }
    else if (!status)
    {
        info = params->jobs;
        ptr = (WCHAR *)(info + num);
        for (i = 0; i < count; i++)
        {
            WCHAR **dst[3];
            unsigned int j, len;

            if (!strings[i * 3]) continue;
            info->id = jobs[i].id;
            info->state = jobs[i].state;
            info->size = jobs[i].size < 0 ? 0 : jobs[i].size;
            info->priority = jobs[i].priority;
            info->created_low = (unsigned int)jobs[i].creation_time;
            info->created_high = (unsigned long long)jobs[i].creation_time >> 32;
            dst[0] = &info->queue;
            dst[1] = &info->title;
            dst[2] = &info->user;
            for (j = 0; j < 3; j++)
            {
                len = wcslen( strings[i * 3 + j] ) + 1;
                memcpy( ptr, strings[i * 3 + j], len * sizeof(WCHAR) );
                *dst[j] = ptr;
                ptr += len;
            }
            info++;
        }
        *params->num = num;
    }
    for (i = 0; strings && i < count * 3; i++) free( strings[i] );
    free( strings );
    pcupsFreeJobs( count, jobs );
    return status;
#else
    *params->num = 0;
    return STATUS_NOT_SUPPORTED;
#endif /* SONAME_LIBCUPS */
}

static NTSTATUS get_ppd( void *args )
{
    const struct get_ppd_params *params = args;
    char *unix_ppd;
    NTSTATUS status = ntdll_get_unix_file_name( params->ppd, &unix_ppd, FILE_OPEN_IF );

    TRACE( "(%s, %s)\n", debugstr_w( params->printer ), debugstr_w( params->ppd ) );

    if (status == STATUS_NO_SUCH_FILE) status = STATUS_SUCCESS;
    if (status) return status;

    if (!params->printer) /* unlink */
    {
        unlink( unix_ppd );
    }
    else
    {
#ifdef SONAME_LIBCUPS
        http_status_t http_status;
        http_t *http = NULL;
        time_t modtime = 0;
        char *printer_name;
        int len;

        len = wcslen( params->printer );
        printer_name = malloc( len * 3 + 1 );
        ntdll_wcstoumbs( params->printer, len + 1, printer_name, len * 3 + 1, FALSE );

        /* A connection with a limit: this runs under init_mutex, which OpenPrinterW waits for.
         * Without cupsGetPPD3 the fallback takes no connection and stays as it is. */
        if (!pcupsGetPPD3)
            http_status = cupsGetPPD3_wrapper( NULL, printer_name, &modtime, unix_ppd, strlen( unix_ppd ) + 1 );
        else if ((http = cups_connect()))
            http_status = get_ppd_limited( http, printer_name, unix_ppd );
        else
            http_status = HTTP_SERVICE_UNAVAILABLE;
        if (http) phttpClose( http );
        if (http_status != HTTP_OK)
        {
            unlink( unix_ppd );
            status = STATUS_DEVICE_UNREACHABLE;
        }
        free( printer_name );
#else
        status = STATUS_NOT_SUPPORTED;
#endif
    }
    free( unix_ppd );
    return status;
}

static NTSTATUS get_default_page_size( void *args )
{
#ifdef __APPLE__
    const struct get_default_page_size_params *params = args;
    NTSTATUS status = STATUS_UNSUCCESSFUL;
    PMPrintSession session = NULL;
    PMPageFormat format = NULL;
    CFStringRef paper_name;
    PMPaper paper;
    CFRange range;
    int size;

    if (PMCreateSession( &session )) goto end;
    if (PMCreatePageFormat( &format )) goto end;
    if (PMSessionDefaultPageFormat( session, format )) goto end;
    if (PMGetPageFormatPaper( format, &paper )) goto end;
    if (PMPaperGetPPDPaperName( paper, &paper_name )) goto end;

    range.location = 0;
    range.length = CFStringGetLength( paper_name );
    size = (range.length + 1) * sizeof(WCHAR);

    if (*params->name_size >= size)
    {
        CFStringGetCharacters( paper_name, range, (UniChar*)params->name );
        params->name[range.length] = 0;
        status = STATUS_SUCCESS;
    }
    else
        status = STATUS_BUFFER_OVERFLOW;
    *params->name_size = size;

end:
    if (format) PMRelease( format );
    if (session) PMRelease( session );
    return status;
#else
    return STATUS_NOT_IMPLEMENTED;
#endif
}

#ifdef SONAME_LIBCUPS
/* Never wait for a password: the user is in lpadmin, or the request fails */
static const char *cups_no_password( const char *prompt, http_t *http, const char *method,
                                     const char *resource, void *data )
{
    return NULL;
}
#endif

/* One change in CUPS, over a connection of its own that is closed afterwards.  The operation is
 * one of ours, never a number from the caller, and a job number is at least 1 (to CUPS, job 0 is
 * the current job). */
static NTSTATUS cups_request( void *args )
{
    const struct cups_request_params *params = args;
#ifdef SONAME_LIBCUPS
    char *queue, uri[1024];
    ipp_status_t error;
    BOOL job_op, ok;
    ipp_op_t op = 0;
    http_t *http;
    int len;

    switch (params->op)
    {
    case CUPS_OP_PAUSE:       op = IPP_OP_PAUSE_PRINTER; job_op = FALSE; break;
    case CUPS_OP_RESUME:      op = IPP_OP_RESUME_PRINTER; job_op = FALSE; break;
    case CUPS_OP_PURGE:       op = IPP_OP_CANCEL_JOBS; job_op = FALSE; break;
    case CUPS_OP_SET_DEFAULT: op = IPP_OP_CUPS_SET_DEFAULT; job_op = FALSE; break;
    case CUPS_OP_DELETE:      op = IPP_OP_CUPS_DELETE_PRINTER; job_op = FALSE; break;
    case CUPS_OP_HOLD_JOB:    op = IPP_OP_HOLD_JOB; job_op = TRUE; break;
    case CUPS_OP_RELEASE_JOB: op = IPP_OP_RELEASE_JOB; job_op = TRUE; break;
    case CUPS_OP_CANCEL_JOB:  job_op = TRUE; break;
    default: return STATUS_NOT_SUPPORTED;
    }
    if (!libcups_handle) return STATUS_NOT_SUPPORTED;
    if (!params->queue || !params->queue[0]) return STATUS_INVALID_PARAMETER;
    if (job_op && (params->job < 1 || params->job >= 0x40000000)) return STATUS_INVALID_PARAMETER;

    len = wcslen( params->queue );
    if (!(queue = malloc( len * 3 + 1 ))) return STATUS_NO_MEMORY;
    ntdll_wcstoumbs( params->queue, len + 1, queue, len * 3 + 1, FALSE );

    pcupsSetPasswordCB2( cups_no_password, NULL );
    if (!(http = cups_connect()))
    {
        free( queue );
        return STATUS_CONNECTION_REFUSED;
    }
    if (params->op == CUPS_OP_CANCEL_JOB)
    {
        pcupsCancelJob2( http, queue, params->job, 0 ); /* gives the status, which cupsLastError has too */
        error = pcupsLastError();
        ok = error <= IPP_STATUS_OK_CONFLICTING;
    }
    else
    {
        ipp_t *request = pippNewRequest( op ), *response;

        phttpAssembleURIf( HTTP_URI_CODING_ALL, uri, sizeof(uri), "ipp", NULL, "localhost", 0,
                           "/printers/%s", queue );
        pippAddString( request, IPP_TAG_OPERATION, IPP_TAG_URI, "printer-uri", NULL, uri );
        if (job_op) pippAddInteger( request, IPP_TAG_OPERATION, IPP_TAG_INTEGER, "job-id", params->job );
        pippAddString( request, IPP_TAG_OPERATION, IPP_TAG_NAME, "requesting-user-name", NULL, pcupsUser() );
        response = pcupsDoRequest( http, request, job_op ? "/jobs" : "/admin/" );
        error = pcupsLastError();
        if (response) pippDelete( response );
        ok = error <= IPP_STATUS_OK_CONFLICTING;
    }
    phttpClose( http );
    free( queue );
    TRACE( "op %u queue %s job %u: error %#x\n", params->op, debugstr_w( params->queue ), params->job, error );

    if (ok && error <= IPP_STATUS_OK_CONFLICTING) return STATUS_SUCCESS;
    switch (error)
    {
    case IPP_STATUS_ERROR_FORBIDDEN:
    case IPP_STATUS_ERROR_NOT_AUTHENTICATED:
    case IPP_STATUS_ERROR_NOT_AUTHORIZED: return STATUS_ACCESS_DENIED;
    case IPP_STATUS_ERROR_NOT_POSSIBLE: return STATUS_NOT_SUPPORTED;
    case IPP_STATUS_ERROR_NOT_FOUND: return STATUS_OBJECT_NAME_NOT_FOUND;
    default: return STATUS_CONNECTION_REFUSED;
    }
#else
    return STATUS_NOT_IMPLEMENTED;
#endif
}

#ifdef SONAME_LIBCUPS
static ULONGLONG hash_data( ULONGLONG hash, const void *data, size_t size )
{
    const unsigned char *p = data;

    while (size--) hash = (hash ^ *p++) * 0x100000001b3;
    return hash;
}

static ULONGLONG hash_str( ULONGLONG hash, const char *str )
{
    return hash_data( hash, str ? str : "", str ? strlen( str ) + 1 : 1 );
}

/* The answer to a question that CUPS answers from memory */
static BOOL hash_answer( http_t *http, ipp_op_t op, const char * const *attrs, int num_attrs, ULONGLONG *hash )
{
    ipp_t *request = pippNewRequest( op ), *response;
    ipp_attribute_t *attr;
    ipp_status_t error;
    int i, value;

    pippAddStrings( request, IPP_TAG_OPERATION, IPP_TAG_KEYWORD, "requested-attributes", num_attrs, NULL, attrs );
    pippAddString( request, IPP_TAG_OPERATION, IPP_TAG_NAME, "requesting-user-name", NULL, pcupsUser() );
    response = pcupsDoRequest( http, request, "/" );
    error = pcupsLastError();
    if (response)
    {
        for (attr = pippFirstAttribute( response ); attr; attr = pippNextAttribute( response ))
        {
            *hash = hash_str( *hash, pippGetName( attr ));
            for (i = 0; i < pippGetCount( attr ); i++)
            {
                *hash = hash_str( *hash, pippGetString( attr, i, NULL ));
                value = pippGetInteger( attr, i );
                *hash = hash_data( *hash, &value, sizeof(value) );
            }
        }
        pippDelete( response );
    }
    /* no printers and no default are answers too, "not found" */
    return error <= IPP_STATUS_OK_CONFLICTING || error == IPP_STATUS_ERROR_NOT_FOUND;
}

/* Where the user's or the system's lpoptions sets another default than the server's */
static ULONGLONG hash_file_time( ULONGLONG hash, const char *dir, const char *name )
{
    char path[PATH_MAX];
    struct stat st;

    if (!dir || snprintf( path, sizeof(path), "%s/%s", dir, name ) >= sizeof(path) || stat( path, &st ))
        return hash_data( hash, "", 1 );
    hash = hash_data( hash, &st.st_mtime, sizeof(st.st_mtime) );
    hash = hash_data( hash, &st.st_size, sizeof(st.st_size) );
    return hash_data( hash, &st.st_ino, sizeof(st.st_ino) );
}
#endif

static NTSTATUS get_local_hash( void *args )
{
#ifdef SONAME_LIBCUPS
    static const char * const printer_attrs[] =
    {
        "printer-name", "printer-info", "printer-location", "printer-type", "printer-state",
        "queued-job-count", "printer-config-change-time",
    };
    static const char * const default_attrs[] = { "printer-name" };
    const struct get_local_hash_params *params = args;
    ULONGLONG hash = 0xcbf29ce484222325;
    http_t *http;
    BOOL ok;

    if (!libcups_handle) return STATUS_NOT_SUPPORTED;
    if (!(http = cups_connect())) return STATUS_CONNECTION_REFUSED;
    ok = hash_answer( http, IPP_OP_CUPS_GET_PRINTERS, printer_attrs, ARRAY_SIZE(printer_attrs), &hash ) &&
         hash_answer( http, IPP_OP_CUPS_GET_DEFAULT, default_attrs, ARRAY_SIZE(default_attrs), &hash );
    phttpClose( http );
    if (!ok) return STATUS_CONNECTION_REFUSED;

    hash = hash_str( hash, pcupsServer() );
    hash = hash_str( hash, getenv( "LPDEST" ));
    hash = hash_str( hash, getenv( "PRINTER" ));
    hash = hash_file_time( hash, getenv( "HOME" ), ".cups/lpoptions" );
    hash = hash_file_time( hash, "/etc/cups", "lpoptions" );
    params->hash[0] = hash;
    params->hash[1] = hash >> 32;
    return STATUS_SUCCESS;
#else
    return STATUS_NOT_SUPPORTED;
#endif
}

const unixlib_entry_t __wine_unix_call_funcs[] =
{
    process_attach,
    enum_printers,
    get_default_page_size,
    get_ppd,
    enum_jobs,
    cups_request,
    get_local_hash,
};

C_ASSERT( ARRAYSIZE(__wine_unix_call_funcs) == unix_funcs_count );

#ifdef _WIN64

typedef ULONG PTR32;

struct printer_info32
{
    PTR32 name;
    PTR32 comment;
    PTR32 location;
    BOOL  is_default;
    unsigned int state;
};

static NTSTATUS wow64_enum_printers( void *args )
{
    struct
    {
        PTR32 printers;
        PTR32 size;
        PTR32 num;
    } const *params32 = args;

    NTSTATUS status;
    unsigned int i;
    struct enum_printers_params params =
    {
        ULongToPtr( params32->printers ),
        ULongToPtr( params32->size ),
        ULongToPtr( params32->num )
    };

    if (!(status = enum_printers( &params )))
    {
        /* convert structures in place */
        struct printer_info *info = ULongToPtr( params32->printers );
        struct printer_info32 *info32 = (struct printer_info32 *)info;
        unsigned int num = *(unsigned int *)ULongToPtr( params32->num );

        for (i = 0; i < num; i++)
        {
            info32[i].name = PtrToUlong(info[i].name);
            info32[i].comment = PtrToUlong(info[i].comment);
            info32[i].location = PtrToUlong(info[i].location);
            info32[i].is_default = info[i].is_default;
            info32[i].state = info[i].state;
        }
    }
    return status;
}

static NTSTATUS wow64_get_default_page_size( void *args )
{
    struct
    {
        PTR32 name;
        PTR32 name_size;
    } const *params32 = args;

    struct get_default_page_size_params params =
    {
        ULongToPtr( params32->name ),
        ULongToPtr( params32->name_size )
    };

    return get_default_page_size( &params );
}

static NTSTATUS wow64_get_ppd( void *args )
{
    struct
    {
        PTR32 printer;
        PTR32 ppd;
    } const *params32 = args;

    struct get_ppd_params params =
    {
        ULongToPtr( params32->printer ),
        ULongToPtr( params32->ppd )
    };

    return get_ppd( &params );
}

struct job_info32
{
    unsigned int id;
    unsigned int state;
    unsigned int size;
    int priority;
    unsigned int created_low;
    unsigned int created_high;
    PTR32 queue;
    PTR32 title;
    PTR32 user;
};

static NTSTATUS wow64_enum_jobs( void *args )
{
    struct
    {
        PTR32 queue;
        PTR32 jobs;
        PTR32 size;
        PTR32 num;
    } const *params32 = args;

    NTSTATUS status;
    unsigned int i;
    struct enum_jobs_params params =
    {
        ULongToPtr( params32->queue ),
        ULongToPtr( params32->jobs ),
        ULongToPtr( params32->size ),
        ULongToPtr( params32->num )
    };

    if (!(status = enum_jobs( &params )))
    {
        /* convert structures in place: the smaller ones never overtake the others */
        struct job_info *info = ULongToPtr( params32->jobs );
        struct job_info32 *info32 = (struct job_info32 *)info;
        unsigned int num = *(unsigned int *)ULongToPtr( params32->num );

        for (i = 0; i < num; i++)
        {
            info32[i].id = info[i].id;
            info32[i].state = info[i].state;
            info32[i].size = info[i].size;
            info32[i].priority = info[i].priority;
            info32[i].created_low = info[i].created_low;
            info32[i].created_high = info[i].created_high;
            info32[i].queue = PtrToUlong(info[i].queue);
            info32[i].title = PtrToUlong(info[i].title);
            info32[i].user = PtrToUlong(info[i].user);
        }
    }
    return status;
}

static NTSTATUS wow64_cups_request( void *args )
{
    struct
    {
        PTR32 queue;
        unsigned int op;
        unsigned int job;
    } const *params32 = args;
    struct cups_request_params params = { ULongToPtr( params32->queue ), params32->op, params32->job };

    return cups_request( &params );
}

static NTSTATUS wow64_get_local_hash( void *args )
{
    struct
    {
        PTR32 hash;
    } const *params32 = args;
    struct get_local_hash_params params = { ULongToPtr( params32->hash ) };

    return get_local_hash( &params );
}

const unixlib_entry_t __wine_unix_call_wow64_funcs[] =
{
    process_attach,
    wow64_enum_printers,
    wow64_get_default_page_size,
    wow64_get_ppd,
    wow64_enum_jobs,
    wow64_cups_request,
    wow64_get_local_hash,
};

C_ASSERT( ARRAYSIZE(__wine_unix_call_wow64_funcs) == unix_funcs_count );

#endif  /* _WIN64 */
