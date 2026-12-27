/*
 * Server-side USER handles
 *
 * Copyright (C) 2001 Alexandre Julliard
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

#include "ntstatus.h"
#include "windef.h"
#include "winternl.h"

#include "thread.h"
#include "file.h"
#include "user.h"
#include "file.h"
#include "process.h"
#include "request.h"

typedef volatile struct user_entry user_entry_t;

static void *server_objects[MAX_USER_HANDLES];
static mem_size_t freelist = -1;
static int nb_handles;

/* Immutable icon snapshots, freed with the handle (also at owner exit). */
struct shared_icon
{
    void       *data;
    data_size_t size;
};
static struct shared_icon shared_icons[MAX_USER_HANDLES];
static size_t icon_bytes;

static void *get_server_object( const user_entry_t *entry )
{
    const user_entry_t *handles = shared_session->user_entries;
    return server_objects[entry - handles];
}

static void *set_server_object( const user_entry_t *entry, void *ptr )
{
    const user_entry_t *handles = shared_session->user_entries;
    void *prev = server_objects[entry - handles];
    server_objects[entry - handles] = ptr;
    return prev;
}

static user_entry_t *handle_to_entry( user_handle_t handle )
{
    user_entry_t *entry, *handles = shared_session->user_entries;
    unsigned short generation = handle >> 16;
    int index;

    index = ((handle & 0xffff) - FIRST_USER_HANDLE) >> 1;
    if (index < 0 || index >= nb_handles) return NULL;
    entry = handles + index;

    if (!entry->type) return NULL;
    if (!generation || generation == 0xffff) return entry;
    if (generation == entry->generation) return entry;
    return NULL;
}

static user_handle_t entry_to_handle( const user_entry_t *entry )
{
    const user_entry_t *handles = shared_session->user_entries;
    unsigned int index = entry - handles;
    return (index << 1) + FIRST_USER_HANDLE + (entry->generation << 16);
}

static const user_entry_t *alloc_user_entry( struct obj_locator locator, unsigned short type )
{
    user_entry_t *entry, *handles = shared_session->user_entries;
    unsigned short generation;

    if (freelist != -1)
    {
        entry = handles + freelist;
        generation = entry->generation + 1;
        freelist = entry->offset;
    }
    else
    {
        entry = handles + nb_handles;
        generation = 1;
        nb_handles++;
    }

    if (generation == 0 || generation == 0xffff) generation = 1;

    entry->offset = locator.offset;
    entry->tid = get_thread_id( current );
    entry->pid = get_process_id( current->process );
    entry->id = locator.id;
    WriteRelease64( &entry->uniq, MAKELONG(type, generation) );
    return entry;
}

static void free_user_entry( user_entry_t *entry )
{
    user_entry_t *handles = shared_session->user_entries;
    size_t index = entry - handles;

    icon_bytes -= shared_icons[index].size;
    free( shared_icons[index].data );
    shared_icons[index].data = NULL;
    shared_icons[index].size = 0;
    WriteRelease64( &entry->uniq, MAKELONG(0, entry->generation) );
    entry->offset = freelist;
    freelist = index;
}

/* allocate a user handle for a given object */
user_handle_t alloc_user_handle( void *ptr, volatile void *shared, unsigned short type )
{
    struct obj_locator locator = {0};
    const user_entry_t *entry;

    if (shared) locator = get_shared_object_locator( shared );
    if (!(entry = alloc_user_entry( locator, type ))) return 0;
    set_server_object( entry, ptr );
    return entry_to_handle( entry );
}

/* return a pointer to a user object from its handle */
void *get_user_object( user_handle_t handle, unsigned short type )
{
    const user_entry_t *entry;

    if (!(entry = handle_to_entry( handle )) || entry->type != type) return NULL;
    return get_server_object( entry );
}

/* get the full handle for a possibly truncated handle */
user_handle_t get_user_full_handle( user_handle_t handle )
{
    const user_entry_t *entry;

    if (handle >> 16) return handle;
    if (!(entry = handle_to_entry( handle ))) return handle;
    return entry_to_handle( entry );
}

/* same as get_user_object plus set the handle to the full 32-bit value */
void *get_user_object_handle( user_handle_t *handle, unsigned short type )
{
    const user_entry_t *entry;

    if (!(entry = handle_to_entry( *handle )) || entry->type != type) return NULL;
    *handle = entry_to_handle( entry );
    return get_server_object( entry );
}

/* free a user handle and return a pointer to the object */
void *free_user_handle( user_handle_t handle )
{
    user_entry_t *entry;
    void *ret;

    if (!(entry = handle_to_entry( handle )))
    {
        set_error( STATUS_INVALID_HANDLE );
        return NULL;
    }

    ret = set_server_object( entry, NULL );
    free_user_entry( entry );
    return ret;
}

/* return the next user handle after 'handle' that is of a given type */
void *next_user_handle( user_handle_t *handle, unsigned short type )
{
    const user_entry_t *entry, *handles = shared_session->user_entries;

    if (!*handle) entry = handles;
    else
    {
        int index = ((*handle & 0xffff) - FIRST_USER_HANDLE) >> 1;
        if (index < 0 || index >= nb_handles) return NULL;
        entry = handles + index + 1;  /* start from the next one */
    }
    while (entry < handles + nb_handles)
    {
        if (!type || entry->type == type)
        {
            *handle = entry_to_handle( entry );
            return get_server_object( entry );
        }
        entry++;
    }
    return NULL;
}

/* free client-side user handles managed by the process */
void free_process_user_handles( struct process *process )
{
    user_entry_t *handles = shared_session->user_entries;
    unsigned int i, pid = get_process_id( process );

    for (i = 0; i < nb_handles; i++)
    {
        user_entry_t *entry = handles + i;
        switch (entry->type)
        {
        case NTUSER_OBJ_MENU:
        case NTUSER_OBJ_ICON:
        case NTUSER_OBJ_WINPOS:
        case NTUSER_OBJ_ACCEL:
        case NTUSER_OBJ_IMC:
            if (entry->pid == pid) free_user_entry( entry );
            break;
        case NTUSER_OBJ_HOOK:
        case NTUSER_OBJ_WINDOW:
        default:
            continue;
        }
    }
}

/* allocate an arbitrary user handle */
DECL_HANDLER(alloc_user_handle)
{
    reply->handle = alloc_user_handle( (void *)-1 /* never used */, NULL, req->type );
}


/* free an arbitrary user handle */
DECL_HANDLER(free_user_handle)
{
    user_entry_t *entry;

    if ((entry = handle_to_entry( req->handle )) && entry->type == req->type)
    {
        if (entry->type == NTUSER_OBJ_ICON && entry->pid != get_process_id( current->process ))
            set_error( STATUS_ACCESS_DENIED );
        else free_user_entry( entry );
    }
    else
        set_error( STATUS_INVALID_HANDLE );
}

/* No window message, process memory pointer, or GDI handle crosses the server.
 * Dimensions and all inferred bitmap sizes are checked before allocation. */
static BOOL valid_icon_data( const struct shared_icon_data *data, data_size_t size )
{
    size_t expected;
    if (size < sizeof(*data) || !data->width || !data->height ||
        data->width > SHARED_ICON_MAX_DIM || data->height > SHARED_ICON_MAX_DIM ||
        (data->flags & ~(SHARED_ICON_COLOR | SHARED_ICON_ALPHA | SHARED_ICON_RESOURCE)) ||
        ((data->flags & SHARED_ICON_ALPHA) && !(data->flags & SHARED_ICON_COLOR)) ||
        data->module_bytes > SHARED_ICON_MAX_STRING || data->name_bytes > SHARED_ICON_MAX_STRING ||
        ((data->module_bytes | data->name_bytes) & 1) || data->name_id > 0xffff ||
        (data->name_id && data->name_bytes)) return FALSE;
    expected = sizeof(*data) + ((data->width + 31) / 32 * 4) * data->height *
               (data->flags & SHARED_ICON_COLOR ? 1 : 2);
    if (data->flags & SHARED_ICON_COLOR) expected += data->width * data->height * 4;
    if (data->flags & SHARED_ICON_ALPHA) expected += data->width * data->height * 4;
    expected += data->module_bytes + data->name_bytes;
    return expected == size && expected <= SHARED_ICON_MAX_BYTES;
}

DECL_HANDLER(set_shared_icon)
{
    const user_entry_t *handles = shared_session->user_entries;
    user_entry_t *entry = handle_to_entry( req->handle );
    const struct shared_icon_data *data = get_req_data();
    data_size_t size = get_req_data_size();
    unsigned int i, pid = get_process_id( current->process );
    struct shared_icon *icon;
    size_t owner_bytes = 0;

    if (!entry || entry->type != NTUSER_OBJ_ICON)
    { set_error( STATUS_INVALID_HANDLE ); return; }
    if (entry->pid != pid)
    { set_error( STATUS_ACCESS_DENIED ); return; }
    icon = shared_icons + (entry - handles);
    if (icon->data || !valid_icon_data( data, size ))
    { set_error( STATUS_INVALID_PARAMETER ); return; }
    for (i = 0; i < nb_handles; ++i)
        if (handles[i].type == NTUSER_OBJ_ICON && handles[i].pid == pid)
            owner_bytes += shared_icons[i].size;
    if (owner_bytes + size > 16 * 1024 * 1024 || icon_bytes + size > 64 * 1024 * 1024)
    { set_error( STATUS_NO_MEMORY ); return; }
    if (!(icon->data = memdup( data, size ))) return;
    icon->size = size;
    icon_bytes += size;
}

DECL_HANDLER(get_shared_icon)
{
    const user_entry_t *handles = shared_session->user_entries;
    user_entry_t *entry = handle_to_entry( req->handle );
    const struct shared_icon *icon;

    if (!entry || entry->type != NTUSER_OBJ_ICON || !(icon = shared_icons + (entry - handles))->data)
    { set_error( STATUS_INVALID_HANDLE ); return; }
    reply->handle = entry_to_handle( entry );
    reply->size = icon->size;
    if (get_reply_max_size())
    {
        if (get_reply_max_size() < icon->size) set_error( STATUS_BUFFER_TOO_SMALL );
        else set_reply_data( icon->data, icon->size );
    }
}
