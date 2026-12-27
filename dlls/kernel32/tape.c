/*
 * Tape handling functions
 *
 * Copyright 1999 Chris Morgan <cmorgan@wpi.edu>
 *                James Abbatiello <abbeyj@wpi.edu>
 * Copyright 2006 Hans Leidekker 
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
#include <stddef.h>

#include "ntstatus.h"
#include "windef.h"
#include "winternl.h"
#include "winbase.h"
#include "winerror.h"
#include "winioctl.h"
#include "ddk/ntddtape.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(tape);

static DWORD set_error_from_status( NTSTATUS status )
{
    DWORD error = RtlNtStatusToDosError( status );

    SetLastError( error );
    return error;
}

/* the header of a stream without its name */
#define STREAM_HEADER_SIZE offsetof( WIN32_STREAM_ID, cStreamName )

#define BACKUP_SECURITY_INFO (OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION)

enum backup_phase { PHASE_SECURITY, PHASE_DATA, PHASE_DONE };

/* what BackupRead or BackupWrite keep between calls */
struct backup_context
{
    BOOL                 writing;
    enum backup_phase    phase;        /* reading: the stream that comes next */
    WIN32_STREAM_ID      header;
    DWORD                header_pos;   /* bytes of the header done; the name follows it */
    ULONGLONG            pos;          /* bytes of the stream's data done */
    ULONGLONG            offset;       /* where the stream's data starts in the file */
    SECURITY_DESCRIPTOR *sd;
    BYTE                 sparse[sizeof(LARGE_INTEGER)];
};

static void free_backup_context( void **context )
{
    struct backup_context *ctx = *context;

    if (!ctx) return;
    HeapFree( GetProcessHeap(), 0, ctx->sd );
    HeapFree( GetProcessHeap(), 0, ctx );
    *context = NULL;
}

static struct backup_context *get_backup_context( void **context, BOOL writing )
{
    struct backup_context *ctx = *context;

    if (!ctx)
    {
        if (!(ctx = HeapAlloc( GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*ctx) )))
        {
            SetLastError( ERROR_NOT_ENOUGH_MEMORY );
            return NULL;
        }
        ctx->writing = writing;
        /* a reader starts behind an empty stream, a writer with a header */
        if (!writing) ctx->header_pos = STREAM_HEADER_SIZE;
        *context = ctx;
    }
    if (ctx->writing != writing)
    {
        SetLastError( ERROR_INVALID_PARAMETER );
        return NULL;
    }
    return ctx;
}

/* one transfer at an offset, for a handle of either kind */
static BOOL transfer_at( HANDLE file, ULONGLONG offset, void *buffer, DWORD size, DWORD *done, BOOL write )
{
    OVERLAPPED ov = {0};
    BOOL ret;

    *done = 0;
    ov.Offset = offset;
    ov.OffsetHigh = offset >> 32;
    if (!(ov.hEvent = CreateEventW( NULL, TRUE, FALSE, NULL ))) return FALSE;
    if (write) ret = WriteFile( file, buffer, size, done, &ov );
    else ret = ReadFile( file, buffer, size, done, &ov );
    if (!ret && GetLastError() == ERROR_IO_PENDING) ret = GetOverlappedResult( file, &ov, done, TRUE );
    if (!ret && !write && GetLastError() == ERROR_HANDLE_EOF) ret = TRUE;
    CloseHandle( ov.hEvent );
    return ret;
}

/* prepares the header of the next stream that the file has; FALSE with ERROR_SUCCESS after the last */
static BOOL next_backup_stream( HANDLE file, struct backup_context *ctx, BOOL security )
{
    BY_HANDLE_FILE_INFORMATION info;
    NTSTATUS status;
    ULONG size = 0;

    memset( &ctx->header, 0, sizeof(ctx->header) );
    if (ctx->phase == PHASE_SECURITY)
    {
        ctx->phase = PHASE_DATA;
        if (security)
        {
            HeapFree( GetProcessHeap(), 0, ctx->sd );
            ctx->sd = NULL;
            while ((status = NtQuerySecurityObject( file, BACKUP_SECURITY_INFO, ctx->sd, size, &size ))
                   == STATUS_BUFFER_TOO_SMALL)
            {
                HeapFree( GetProcessHeap(), 0, ctx->sd );
                if (!(ctx->sd = HeapAlloc( GetProcessHeap(), 0, size )))
                {
                    status = STATUS_NO_MEMORY;
                    break;
                }
            }
            if (status)
            {
                ctx->phase = PHASE_SECURITY;
                set_error_from_status( status );
                return FALSE;
            }
            ctx->header.dwStreamId = BACKUP_SECURITY_DATA;
            ctx->header.dwStreamAttributes = STREAM_CONTAINS_SECURITY;
            ctx->header.Size.QuadPart = RtlLengthSecurityDescriptor( ctx->sd );
            ctx->header_pos = 0;
            ctx->pos = 0;
            return TRUE;
        }
    }
    if (ctx->phase == PHASE_DATA)
    {
        if (!GetFileInformationByHandle( file, &info )) return FALSE;
        ctx->phase = PHASE_DONE;
        if (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && (info.nFileSizeHigh || info.nFileSizeLow))
        {
            ctx->header.dwStreamId = BACKUP_DATA;
            ctx->header.Size.u.LowPart = info.nFileSizeLow;
            ctx->header.Size.u.HighPart = info.nFileSizeHigh;
            ctx->header_pos = 0;
            ctx->pos = 0;
            return TRUE;
        }
    }
    SetLastError( ERROR_SUCCESS );
    return FALSE;
}

/************************************************************************
 *		BackupRead  (KERNEL32.@)
 *
 * Backup a file or directory.
 */
BOOL WINAPI BackupRead( HANDLE file, LPBYTE buffer, DWORD to_read,
    LPDWORD read, BOOL abort, BOOL security, LPVOID *context )
{
    struct backup_context *ctx;
    ULONGLONG left;
    DWORD size;

    TRACE( "(%p, %p, %ld, %p, %d, %d, %p)\n", file, buffer,
           to_read, read, abort, security, context );

    if (!context)
    {
        SetLastError( ERROR_INVALID_PARAMETER );
        return FALSE;
    }
    if (abort)
    {
        free_backup_context( context );
        return TRUE;
    }
    if (!read || (!buffer && to_read))
    {
        SetLastError( ERROR_INVALID_PARAMETER );
        return FALSE;
    }
    *read = 0;
    if (!(ctx = get_backup_context( context, FALSE ))) return FALSE;

    while (*read < to_read)
    {
        if (ctx->header_pos < STREAM_HEADER_SIZE)
        {
            size = min( to_read - *read, STREAM_HEADER_SIZE - ctx->header_pos );
            memcpy( buffer + *read, (BYTE *)&ctx->header + ctx->header_pos, size );
            ctx->header_pos += size;
            *read += size;
            continue;
        }
        if (!(left = ctx->header.Size.QuadPart - ctx->pos))
        {
            if (next_backup_stream( file, ctx, security )) continue;
            return GetLastError() == ERROR_SUCCESS;
        }
        size = min( left, to_read - *read );
        if (ctx->header.dwStreamId == BACKUP_SECURITY_DATA)
            memcpy( buffer + *read, (BYTE *)ctx->sd + ctx->pos, size );
        else
        {
            if (!transfer_at( file, ctx->pos, buffer + *read, size, &size, FALSE )) return FALSE;
            if (!size)
            {
                /* shorter than its header says: somebody cut it meanwhile */
                SetLastError( ERROR_HANDLE_EOF );
                return FALSE;
            }
        }
        ctx->pos += size;
        *read += size;
    }
    return TRUE;
}


/************************************************************************
 *		BackupSeek  (KERNEL32.@)
 *
 * Seek forward in a backup stream.
 */
BOOL WINAPI BackupSeek( HANDLE file, DWORD seek_low, DWORD seek_high,
    LPDWORD seeked_low, LPDWORD seeked_high, LPVOID *context )
{
    ULONGLONG left = 0, seek = ((ULONGLONG)seek_high << 32) | seek_low, seeked;
    struct backup_context *ctx;

    TRACE( "(%p, %ld, %ld, %p, %p, %p)\n", file, seek_low,
           seek_high, seeked_low, seeked_high, context );

    if (!context || !(ctx = *context) || !seeked_low || !seeked_high || ctx->writing)
    {
        SetLastError( ERROR_INVALID_PARAMETER );
        return FALSE;
    }
    /* only within the data of a stream, never over a header */
    if (ctx->header_pos == STREAM_HEADER_SIZE) left = ctx->header.Size.QuadPart - ctx->pos;
    seeked = min( seek, left );
    ctx->pos += seeked;
    *seeked_low = seeked;
    *seeked_high = seeked >> 32;
    if (seeked == seek) return TRUE;
    SetLastError( ERROR_SEEK );
    return FALSE;
}


static BOOL valid_sid_at( const BYTE *base, ULONG size, ULONG offset )
{
    const SID *sid = (const SID *)(base + offset);

    if (!offset) return TRUE;
    if (offset > size || size - offset < offsetof( SID, SubAuthority )) return FALSE;
    return sid->Revision == SID_REVISION && sid->SubAuthorityCount <= SID_MAX_SUB_AUTHORITIES &&
           size - offset >= offsetof( SID, SubAuthority[sid->SubAuthorityCount] );
}

static BOOL valid_acl_at( const BYTE *base, ULONG size, ULONG offset )
{
    ACL *acl = (ACL *)(base + offset);

    if (!offset) return TRUE;
    if (offset > size || size - offset < sizeof(*acl) || acl->AclSize > size - offset) return FALSE;
    return RtlValidAcl( acl );
}

/* a backup may be damaged: nothing in the descriptor may lead out of it */
static BOOL valid_relative_sd( const void *data, ULONG size )
{
    const SECURITY_DESCRIPTOR_RELATIVE *sd = data;

    return size >= sizeof(*sd) && sd->Revision == SECURITY_DESCRIPTOR_REVISION &&
           (sd->Control & SE_SELF_RELATIVE) &&
           valid_sid_at( data, size, sd->Owner ) && valid_sid_at( data, size, sd->Group ) &&
           valid_acl_at( data, size, sd->Sacl ) && valid_acl_at( data, size, sd->Dacl );
}

static BOOL restore_security( HANDLE file, SECURITY_DESCRIPTOR *sd, ULONG size )
{
    BOOLEAN present, defaulted;
    NTSTATUS status;
    ACL *dacl;
    PSID sid;

    if (!valid_relative_sd( sd, size ))
    {
        SetLastError( ERROR_INVALID_SECURITY_DESCR );
        return FALSE;
    }
    /* the owner and the group first: the list may take away the right to change them. Without the
     * privilege to give a file away they stay as they are. */
    if (!RtlGetOwnerSecurityDescriptor( sd, &sid, &defaulted ) && sid &&
        (status = NtSetSecurityObject( file, OWNER_SECURITY_INFORMATION, sd )))
        WARN( "owner not restored: %#lx\n", status );
    if (!RtlGetGroupSecurityDescriptor( sd, &sid, &defaulted ) && sid &&
        (status = NtSetSecurityObject( file, GROUP_SECURITY_INFORMATION, sd )))
        WARN( "group not restored: %#lx\n", status );

    if (RtlGetDaclSecurityDescriptor( sd, &present, &dacl, &defaulted ) || !present) return TRUE;
    if (!(status = NtSetSecurityObject( file, DACL_SECURITY_INFORMATION, sd ))) return TRUE;
    set_error_from_status( status );
    return FALSE;
}

/************************************************************************
 *		BackupWrite  (KERNEL32.@)
 *
 * Restore a file or directory.
 */
BOOL WINAPI BackupWrite( HANDLE file, LPBYTE buffer, DWORD to_write,
    LPDWORD written, BOOL abort, BOOL security, LPVOID *context )
{
    struct backup_context *ctx;
    ULONGLONG left;
    DWORD size, id;

    TRACE( "(%p, %p, %ld, %p, %d, %d, %p)\n", file, buffer,
           to_write, written, abort, security, context );

    if (!context)
    {
        SetLastError( ERROR_INVALID_PARAMETER );
        return FALSE;
    }
    if (abort)
    {
        free_backup_context( context );
        return TRUE;
    }
    if (!written || (!buffer && to_write))
    {
        SetLastError( ERROR_INVALID_PARAMETER );
        return FALSE;
    }
    *written = 0;
    if (!(ctx = get_backup_context( context, TRUE ))) return FALSE;

    while (*written < to_write)
    {
        if (ctx->header_pos < STREAM_HEADER_SIZE)
        {
            size = min( to_write - *written, STREAM_HEADER_SIZE - ctx->header_pos );
            memcpy( (BYTE *)&ctx->header + ctx->header_pos, buffer + *written, size );
            ctx->header_pos += size;
            *written += size;
            if (ctx->header_pos < STREAM_HEADER_SIZE) break;

            id = ctx->header.dwStreamId;
            ctx->pos = 0;
            ctx->offset = 0;
            if (id < BACKUP_DATA || id > BACKUP_SPARSE_BLOCK || ctx->header.Size.QuadPart < 0 ||
                (id == BACKUP_SECURITY_DATA && ctx->header.Size.QuadPart > 0x100000))
            {
                SetLastError( ERROR_INVALID_DATA );
                return FALSE;
            }
            if (id == BACKUP_SECURITY_DATA)
            {
                HeapFree( GetProcessHeap(), 0, ctx->sd );
                if (!(ctx->sd = HeapAlloc( GetProcessHeap(), 0, ctx->header.Size.QuadPart + 1 )))
                {
                    SetLastError( ERROR_NOT_ENOUGH_MEMORY );
                    return FALSE;
                }
            }
            else if (id != BACKUP_DATA && id != BACKUP_SPARSE_BLOCK)
                FIXME( "stream type %lu of %s bytes is not restored\n", id,
                       wine_dbgstr_longlong( ctx->header.Size.QuadPart ));
        }

        /* the name of an alternate stream */
        else if (ctx->header_pos < STREAM_HEADER_SIZE + ctx->header.dwStreamNameSize)
        {
            size = min( to_write - *written, STREAM_HEADER_SIZE + ctx->header.dwStreamNameSize - ctx->header_pos );
            ctx->header_pos += size;
            *written += size;
        }

        else if ((left = ctx->header.Size.QuadPart - ctx->pos))
        {
            size = min( left, to_write - *written );
            switch (ctx->header.dwStreamId)
            {
            case BACKUP_SECURITY_DATA:
                memcpy( (BYTE *)ctx->sd + ctx->pos, buffer + *written, size );
                if (size == left && security && !restore_security( file, ctx->sd, ctx->header.Size.QuadPart ))
                    return FALSE;
                break;
            case BACKUP_SPARSE_BLOCK:
                /* the place of the block comes before its data */
                if (ctx->pos < sizeof(ctx->sparse))
                {
                    size = min( size, sizeof(ctx->sparse) - ctx->pos );
                    memcpy( ctx->sparse + ctx->pos, buffer + *written, size );
                    if (ctx->pos + size == sizeof(ctx->sparse))
                        ctx->offset = ((LARGE_INTEGER *)ctx->sparse)->QuadPart - sizeof(ctx->sparse);
                    break;
                }
                /* fall through */
            case BACKUP_DATA:
                if (!transfer_at( file, ctx->offset + ctx->pos, buffer + *written, size, &size, TRUE )) return FALSE;
                break;
            }
            ctx->pos += size;
            *written += size;
        }

        if (ctx->header_pos >= STREAM_HEADER_SIZE &&
            ctx->header_pos == STREAM_HEADER_SIZE + ctx->header.dwStreamNameSize &&
            ctx->pos == ctx->header.Size.QuadPart)
            ctx->header_pos = 0;  /* the next header */
    }
    return TRUE;
}


/************************************************************************
 *		CreateTapePartition  (KERNEL32.@)
 *
 * Format a tape.
 */
DWORD WINAPI CreateTapePartition( HANDLE device, DWORD method,
    DWORD count, DWORD size )
{
    NTSTATUS status;
    TAPE_CREATE_PARTITION part;
    IO_STATUS_BLOCK io;

    TRACE( "(%p, %ld, %ld, %ld)\n", device, method, count, size );

    part.Method = method;
    part.Count = count;
    part.Size = size;

    status = NtDeviceIoControlFile( device, NULL, NULL, NULL, &io,
        IOCTL_TAPE_CREATE_PARTITION, &part, sizeof(TAPE_CREATE_PARTITION), NULL, 0 );

    return set_error_from_status( status );
}


/************************************************************************
 *		EraseTape  (KERNEL32.@)
 *
 * Erase a tape.
 */
DWORD WINAPI EraseTape( HANDLE device, DWORD type, BOOL immediate )
{
    NTSTATUS status;
    TAPE_ERASE erase;
    IO_STATUS_BLOCK io;

    TRACE( "(%p, %ld, %d)\n", device, type, immediate );

    erase.Type = type;
    erase.Immediate = immediate;
            
    status = NtDeviceIoControlFile( device, NULL, NULL, NULL, &io,
        IOCTL_TAPE_ERASE, &erase, sizeof(TAPE_ERASE), NULL, 0 );

    return set_error_from_status( status );
}


/************************************************************************
 *		GetTapeParameters  (KERNEL32.@)
 *
 * Retrieve information about a tape or tape drive.
 */
DWORD WINAPI GetTapeParameters( HANDLE device, DWORD operation,
    LPDWORD size, LPVOID info )
{
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    IO_STATUS_BLOCK io;

    TRACE( "(%p, %ld, %p, %p)\n", device, operation, size, info );

    switch (operation)
    {
    case GET_TAPE_DRIVE_INFORMATION:
        status = NtDeviceIoControlFile( device, NULL, NULL, NULL, &io,
            IOCTL_TAPE_GET_DRIVE_PARAMS, NULL, 0, info, *size );
        break;
    case GET_TAPE_MEDIA_INFORMATION:
        status = NtDeviceIoControlFile( device, NULL, NULL, NULL, &io,
            IOCTL_TAPE_GET_MEDIA_PARAMS, NULL, 0, info, *size ); 
        break;
    default:
        ERR( "Unhandled operation: 0x%08lx\n", operation );
    }

    return set_error_from_status( status );
}


/************************************************************************
 *		GetTapePosition  (KERNEL32.@)
 *
 *	Retrieve the current tape position.
 */
DWORD WINAPI GetTapePosition( HANDLE device, DWORD type, LPDWORD partition,
    LPDWORD offset_low, LPDWORD offset_high )
{
    NTSTATUS status;
    TAPE_GET_POSITION in, out;
    IO_STATUS_BLOCK io;

    TRACE( "(%p, %ld, %p, %p, %p)\n", device, type, partition, offset_low,
           offset_high );

    memset( &in, 0, sizeof(TAPE_GET_POSITION) );
    in.Type = type;

    status = NtDeviceIoControlFile( device, NULL, NULL, NULL, &io,
        IOCTL_TAPE_GET_POSITION, &in, sizeof(TAPE_GET_POSITION),
        &out, sizeof(TAPE_GET_POSITION) );

    if (status != STATUS_SUCCESS)
        return set_error_from_status( status );

    *partition = out.Partition;
    *offset_low = out.OffsetLow;
    *offset_high = out.OffsetHigh;

    return set_error_from_status( status );
}


/************************************************************************
 *		GetTapeStatus  (KERNEL32.@)
 *
 * Determine if the tape device is ready for operation.
 */
DWORD WINAPI GetTapeStatus( HANDLE device )
{
    NTSTATUS status;
    IO_STATUS_BLOCK io;

    TRACE( "(%p)\n", device );

    status = NtDeviceIoControlFile( device, NULL, NULL, NULL, &io,
        IOCTL_TAPE_GET_STATUS, NULL, 0, NULL, 0 );

    return set_error_from_status( status );
}


/************************************************************************
 *		PrepareTape  (KERNEL32.@)
 *
 * Prepare a tape for operation.
 */
DWORD WINAPI PrepareTape( HANDLE device, DWORD operation, BOOL immediate )
{
    NTSTATUS status;
    TAPE_PREPARE prep;
    IO_STATUS_BLOCK io;

    TRACE( "(%p, %ld, %d)\n", device, operation, immediate );

    prep.Operation = operation;
    prep.Immediate = immediate;

    status = NtDeviceIoControlFile( device, NULL, NULL, NULL, &io,
        IOCTL_TAPE_PREPARE, &prep, sizeof(TAPE_PREPARE), NULL, 0 );

    return set_error_from_status( status );
}


/************************************************************************
 *		SetTapeParameters  (KERNEL32.@)
 *
 * Configure a tape or tape device.
 */
DWORD WINAPI SetTapeParameters( HANDLE device, DWORD operation, LPVOID info )
{
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    IO_STATUS_BLOCK io;

    TRACE( "(%p, %ld, %p)\n", device, operation, info );

    switch (operation)
    {
    case SET_TAPE_DRIVE_INFORMATION:
        status = NtDeviceIoControlFile( device, NULL, NULL, NULL, &io,
            IOCTL_TAPE_SET_DRIVE_PARAMS, info, sizeof(TAPE_SET_DRIVE_PARAMETERS),
            NULL, 0 );
        break;
    case SET_TAPE_MEDIA_INFORMATION:
        status = NtDeviceIoControlFile( device, NULL, NULL, NULL, &io,
            IOCTL_TAPE_SET_MEDIA_PARAMS, info, sizeof(TAPE_SET_MEDIA_PARAMETERS),
            NULL, 0 );
        break;
    default:
        ERR( "Unhandled operation: 0x%08lx\n", operation );
    }

    return set_error_from_status( status );
}


/************************************************************************
 *		SetTapePosition  (KERNEL32.@)
 *
 * Set the tape position on a given device.
 */
DWORD WINAPI SetTapePosition( HANDLE device, DWORD method, DWORD partition,
    DWORD offset_low, DWORD offset_high, BOOL immediate )
{
    NTSTATUS status;
    TAPE_SET_POSITION pos;
    IO_STATUS_BLOCK io;

    TRACE( "(%p, %ld, %ld, %ld, %ld, %d)\n", device, method, partition,
           offset_low, offset_high, immediate );

    pos.Method = method;
    pos.Partition = partition;
    pos.Offset.u.LowPart = offset_low;
    pos.Offset.u.HighPart = offset_high;
    pos.Immediate = immediate;

    status = NtDeviceIoControlFile( device, NULL, NULL, NULL, &io,
        IOCTL_TAPE_SET_POSITION, &pos, sizeof(TAPE_SET_POSITION), NULL, 0 );

    return set_error_from_status( status );
}


/************************************************************************
 *		WriteTapemark  (KERNEL32.@)
 *
 * Write tapemarks on a tape.
 */
DWORD WINAPI WriteTapemark( HANDLE device, DWORD type, DWORD count,
    BOOL immediate )
{
    NTSTATUS status;
    TAPE_WRITE_MARKS marks;
    IO_STATUS_BLOCK io;

    TRACE( "(%p, %ld, %ld, %d)\n", device, type, count, immediate );

    marks.Type = type;
    marks.Count = count;
    marks.Immediate = immediate;

    status = NtDeviceIoControlFile( device, NULL, NULL, NULL, &io,
        IOCTL_TAPE_WRITE_MARKS, &marks, sizeof(TAPE_WRITE_MARKS), NULL, 0 );

    return set_error_from_status( status );
}
