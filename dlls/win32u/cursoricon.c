/*
 * Cursor and icon support
 *
 * Copyright 1995 Alexandre Julliard
 * Copyright 1996 Martin Von Loewis
 * Copyright 1997 Alex Korobka
 * Copyright 1998 Turchanov Sergey
 * Copyright 2007 Henri Verbeet
 * Copyright 2009 Vincent Povirk for CodeWeavers
 * Copyright 2016 Dmitry Timoshkov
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

#include <assert.h>
#include "ntgdi_private.h"
#include "ntuser_private.h"
#include "wine/server.h"
#include "wine/debug.h"
#include "wine/win4wine.h"

WINE_DEFAULT_DEBUG_CHANNEL(cursor);
WINE_DECLARE_DEBUG_CHANNEL(icon);

struct cursoricon_object
{
    HICON                   handle;     /* cursor full handle */
    struct list             entry;      /* entry in shared icons list */
    struct free_icon_params params;     /* opaque params used by 16-bit code */
    UNICODE_STRING          module;     /* module for icons loaded from resources */
    WCHAR                  *resname;    /* resource name for icons loaded from resources */
    HRSRC                   rsrc;       /* resource for shared icons */
    BOOL                    is_shared;  /* whether this object is shared */
    BOOL                    is_icon;    /* whether icon or cursor */
    BOOL                    is_foreign; /* read-only imported frame, never a local USER object */
    BOOL                    retired;
    unsigned int            refs;
    struct list             foreign_entry;
    BOOL                    is_ani;     /* whether this object is a static cursor or an animated cursor */
    UINT                    delay;      /* delay between this frame and the next (in jiffies) */
    union
    {
        struct cursoricon_frame  frame; /* frame-specific icon data */
        struct
        {
            UINT  num_frames;           /* number of frames in the icon/cursor */
            UINT  num_steps;            /* number of sequence steps in the icon/cursor */
            HICON *frames;              /* list of animated cursor frames */
        } ani;
    };
};

static struct list icon_cache = LIST_INIT( icon_cache );
static struct list foreign_icons = LIST_INIT( foreign_icons );
static unsigned int foreign_count;

static LONG has_set_cursor = 0;

static struct cursoricon_object *get_icon_ptr( HICON handle )
{
    struct cursoricon_object *obj = get_user_handle_ptr( handle, NTUSER_OBJ_ICON );
    if (obj == OBJ_OTHER_PROCESS)
    {
        WARN( "icon handle %p from other process\n", handle );
        obj = NULL;
    }
    return obj;
}

/* Runtime snapshots contain client pixels/metadata, no shared GDI handles.
 * The server verifies owner, generation, dimensions and memory budgets. */
static size_t shared_icon_size( const struct shared_icon_data *data )
{
    size_t size;
    if (!data->width || !data->height || data->width > SHARED_ICON_MAX_DIM ||
        data->height > SHARED_ICON_MAX_DIM ||
        (data->flags & ~(SHARED_ICON_COLOR | SHARED_ICON_ALPHA | SHARED_ICON_RESOURCE)) ||
        ((data->flags & SHARED_ICON_ALPHA) && !(data->flags & SHARED_ICON_COLOR)) ||
        data->module_bytes > SHARED_ICON_MAX_STRING || data->name_bytes > SHARED_ICON_MAX_STRING ||
        ((data->module_bytes | data->name_bytes) & 1) || data->name_id > 0xffff ||
        (data->name_id && data->name_bytes)) return 0;
    size = sizeof(*data) + ((data->width + 31) / 32 * 4) * data->height *
           (data->flags & SHARED_ICON_COLOR ? 1 : 2);
    if (data->flags & SHARED_ICON_COLOR) size += data->width * data->height * 4;
    if (data->flags & SHARED_ICON_ALPHA) size += data->width * data->height * 4;
    return size + data->module_bytes + data->name_bytes;
}

static void init_icon_bitmap_info( BITMAPINFO *info, UINT width, UINT height, UINT bpp )
{
    memset( info, 0, sizeof(BITMAPINFOHEADER) + 2 * sizeof(RGBQUAD) );
    info->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info->bmiHeader.biWidth = width;
    info->bmiHeader.biHeight = -(LONG)height;
    info->bmiHeader.biPlanes = 1;
    info->bmiHeader.biBitCount = bpp;
    info->bmiHeader.biCompression = BI_RGB;
    if (bpp == 1)
        info->bmiColors[1].rgbRed = info->bmiColors[1].rgbGreen = info->bmiColors[1].rgbBlue = 255;
}

static BOOL export_icon_bitmap( HDC dc, HBITMAP bitmap, UINT width, UINT height, UINT bpp, void *bits )
{
    char buffer[sizeof(BITMAPINFOHEADER) + 2 * sizeof(RGBQUAD)];
    BITMAPINFO *info = (BITMAPINFO *)buffer;
    UINT size = ((width * bpp + 31) / 32 * 4) * height;
    init_icon_bitmap_info( info, width, height, bpp );
    return NtGdiGetDIBitsInternal( dc, bitmap, 0, height, bits, info,
                                 DIB_RGB_COLORS, size, sizeof(buffer) ) == height;
}

static HBITMAP import_icon_bitmap( UINT width, UINT height, UINT bpp, const void *pixels )
{
    char buffer[sizeof(BITMAPINFOHEADER) + 2 * sizeof(RGBQUAD)];
    BITMAPINFO *info = (BITMAPINFO *)buffer;
    HBITMAP bitmap;
    void *bits;
    init_icon_bitmap_info( info, width, height, bpp );
    bitmap = NtGdiCreateDIBSection( NULL, NULL, 0, info, DIB_RGB_COLORS, 0, 0, 0, &bits );
    if (bitmap) memcpy( bits, pixels, ((width * bpp + 31) / 32 * 4) * height );
    return bitmap;
}

static void publish_icon( struct cursoricon_object *obj )
{
    struct shared_icon_data header, *data;
    size_t size, mask_size, color_size;
    BYTE *pixels;
    HDC dc;
    BOOL ok;
    if (!win4wine_external_shell() || !obj->is_icon || obj->is_ani) return;
    memset( &header, 0, sizeof(header) );
    header.width = obj->frame.width;
    header.height = obj->frame.height;
    header.hotspot_x = obj->frame.hotspot.x;
    header.hotspot_y = obj->frame.hotspot.y;
    header.flags = (obj->frame.color ? SHARED_ICON_COLOR : 0) |
                   (obj->frame.alpha ? SHARED_ICON_ALPHA : 0) |
                   (obj->is_shared ? SHARED_ICON_RESOURCE : 0);
    header.module_bytes = obj->module.Length;
    if (IS_INTRESOURCE( obj->resname )) header.name_id = LOWORD(obj->resname);
    else header.name_bytes = lstrlenW( obj->resname ) * sizeof(WCHAR);
    if (!(size = shared_icon_size( &header )) || size > SHARED_ICON_MAX_BYTES ||
        !(data = malloc( size ))) return;
    *data = header;
    mask_size = ((header.width + 31) / 32 * 4) * header.height * (obj->frame.color ? 1 : 2);
    color_size = header.width * header.height * 4;
    pixels = (BYTE *)(data + 1);
    dc = NtGdiCreateCompatibleDC( 0 );
    ok = dc && export_icon_bitmap( dc, obj->frame.mask, header.width,
                                  header.height * (obj->frame.color ? 1 : 2), 1, pixels );
    pixels += mask_size;
    if (ok && obj->frame.color)
    {
        ok = export_icon_bitmap( dc, obj->frame.color, header.width, header.height, 32, pixels );
        pixels += color_size;
    }
    if (ok && obj->frame.alpha)
    {
        ok = export_icon_bitmap( dc, obj->frame.alpha, header.width, header.height, 32, pixels );
        pixels += color_size;
    }
    if (dc) NtGdiDeleteObjectApp( dc );
    if (ok)
    {
        if (header.module_bytes) memcpy( pixels, obj->module.Buffer, header.module_bytes );
        pixels += header.module_bytes;
        if (header.name_bytes) memcpy( pixels, obj->resname, header.name_bytes );
        SERVER_START_REQ( set_shared_icon )
        {
            req->handle = wine_server_user_handle( obj->handle );
            wine_server_add_data( req, data, size );
            wine_server_call( req );
        }
        SERVER_END_REQ;
    }
    free( data );
}

/* Owner USER objects stay untouched. Cache/list/ref operations hold USER lock;
 * unpublished bitmap imports and cleanup can run outside it. */
static void destroy_foreign_icon( struct cursoricon_object *obj )
{
    assert( obj->is_foreign && !obj->refs );
    if (obj->frame.color) NtGdiDeleteObjectApp( obj->frame.color );
    if (obj->frame.alpha) NtGdiDeleteObjectApp( obj->frame.alpha );
    if (obj->frame.mask) NtGdiDeleteObjectApp( obj->frame.mask );
    free( obj->module.Buffer );
    if (!IS_INTRESOURCE( obj->resname )) free( obj->resname );
    free( obj );
}

static void free_foreign_icon( struct cursoricon_object *obj )
{
    list_remove( &obj->foreign_entry );
    --foreign_count;
    destroy_foreign_icon( obj );
}

/* Called with USER lock for every released handle pointer; local objects
 * are never in the foreign list. */
void release_foreign_icon( void *ptr )
{
    struct cursoricon_object *obj;
    if (!foreign_count) return;
    LIST_FOR_EACH_ENTRY( obj, &foreign_icons, struct cursoricon_object, foreign_entry )
        if (obj == ptr) break;
    if (&obj->foreign_entry == &foreign_icons) return;
    assert( obj->refs );
    if (!--obj->refs && obj->retired) free_foreign_icon( obj );
}

static struct cursoricon_object *get_foreign_icon( HICON handle )
{
    struct cursoricon_object *obj, *next, *cached;
    struct shared_icon_data *data;
    HICON full = NULL;
    unsigned int size = 0, received = 0;
    BYTE *pixels;
    size_t mask_size, color_size;
    BOOL ok;
    HDC dc;

    SERVER_START_REQ( get_shared_icon )
    {
        req->handle = wine_server_user_handle( handle );
        if (!wine_server_call( req ))
        { full = wine_server_ptr_handle( reply->handle ); size = reply->size; }
    }
    SERVER_END_REQ;
    user_lock();
    if (!full || size < sizeof(*data) || size > SHARED_ICON_MAX_BYTES)
    {
        LIST_FOR_EACH_ENTRY_SAFE( obj, next, &foreign_icons, struct cursoricon_object, foreign_entry )
            if (obj->handle == handle || (!HIWORD(handle) && LOWORD(obj->handle) == LOWORD(handle)))
            {
                obj->retired = TRUE;
                if (!obj->refs) free_foreign_icon( obj );
            }
        user_unlock();
        return NULL;
    }
    LIST_FOR_EACH_ENTRY( obj, &foreign_icons, struct cursoricon_object, foreign_entry )
        if (obj->handle == full && !obj->retired)
        {
            ++obj->refs;
            list_remove( &obj->foreign_entry );
            list_add_head( &foreign_icons, &obj->foreign_entry );
            return obj;
        }
    /* GDI imports can initialize the graphics driver and dispatch messages.
     * Keep the unpublished temporary object outside USER lock, then validate
     * owner liveness and generation again before publishing it to the cache. */
    user_unlock();
    /* GetIconInfo's copy_bitmap creates a DC under its borrowed object lock.
     * Initialize the display driver here, before that lock can be held. */
    if (!(dc = NtGdiCreateCompatibleDC( 0 ))) return NULL;
    NtGdiDeleteObjectApp( dc );
    if (!(data = malloc( size ))) return NULL;
    SERVER_START_REQ( get_shared_icon )
    {
        req->handle = wine_server_user_handle( full );
        wine_server_set_reply( req, data, size );
        ok = !wine_server_call( req );
        if (ok) received = wine_server_reply_size( reply );
    }
    SERVER_END_REQ;
    if (!ok || received != size || shared_icon_size( data ) != size ||
        !(obj = calloc( 1, sizeof(*obj) )))
    { free( data ); return NULL; }
    obj->handle = full;
    obj->is_foreign = obj->is_icon = TRUE;
    obj->is_shared = !!(data->flags & SHARED_ICON_RESOURCE);
    obj->frame.width = data->width;
    obj->frame.height = data->height;
    obj->frame.hotspot.x = data->hotspot_x;
    obj->frame.hotspot.y = data->hotspot_y;
    pixels = (BYTE *)(data + 1);
    mask_size = ((data->width + 31) / 32 * 4) * data->height * (data->flags & SHARED_ICON_COLOR ? 1 : 2);
    color_size = data->width * data->height * 4;
    obj->frame.mask = import_icon_bitmap( data->width, data->height * (data->flags & SHARED_ICON_COLOR ? 1 : 2), 1, pixels );
    ok = !!obj->frame.mask;
    pixels += mask_size;
    if (data->flags & SHARED_ICON_COLOR)
    {
        obj->frame.color = import_icon_bitmap( data->width, data->height, 32, pixels );
        ok = ok && !!obj->frame.color;
        pixels += color_size;
    }
    if (data->flags & SHARED_ICON_ALPHA)
    {
        obj->frame.alpha = import_icon_bitmap( data->width, data->height, 32, pixels );
        ok = ok && !!obj->frame.alpha;
        pixels += color_size;
    }
    if (data->module_bytes)
    {
        obj->module.Buffer = malloc( data->module_bytes );
        if (obj->module.Buffer) { memcpy( obj->module.Buffer, pixels, data->module_bytes ); obj->module.Length = data->module_bytes; }
        else ok = FALSE;
        pixels += data->module_bytes;
    }
    if (data->name_bytes)
    {
        obj->resname = malloc( data->name_bytes + sizeof(WCHAR) );
        if (obj->resname) { memcpy( obj->resname, pixels, data->name_bytes ); obj->resname[data->name_bytes / sizeof(WCHAR)] = 0; }
        else ok = FALSE;
    }
    else obj->resname = MAKEINTRESOURCEW(data->name_id);
    free( data );
    if (!ok) { destroy_foreign_icon( obj ); return NULL; }
    user_lock();
    SERVER_START_REQ( get_shared_icon )
    {
        req->handle = wine_server_user_handle( full );
        ok = !wine_server_call( req ) && wine_server_ptr_handle( reply->handle ) == full &&
             reply->size == size;
    }
    SERVER_END_REQ;
    if (!ok) { user_unlock(); destroy_foreign_icon( obj ); return NULL; }
    /* Another thread or a callback may have populated this handle meanwhile. */
    LIST_FOR_EACH_ENTRY( cached, &foreign_icons, struct cursoricon_object, foreign_entry )
        if (cached->handle == full && !cached->retired)
        {
            ++cached->refs;
            list_remove( &cached->foreign_entry );
            list_add_head( &foreign_icons, &cached->foreign_entry );
            destroy_foreign_icon( obj );
            return cached;
        }
    /* Evict only unpinned copies, preserving the bound after unlocked import. */
    if (foreign_count >= 64)
    {
        LIST_FOR_EACH_ENTRY_REV( cached, &foreign_icons, struct cursoricon_object, foreign_entry )
            if (!cached->refs) { free_foreign_icon( cached ); break; }
        if (foreign_count >= 64) { user_unlock(); destroy_foreign_icon( obj ); return NULL; }
    }
    list_add_head( &foreign_icons, &obj->foreign_entry );
    ++foreign_count;
    obj->refs = 1;
    return obj;
}

static struct cursoricon_object *get_icon_read_ptr( HICON handle )
{
    struct cursoricon_object *obj = get_user_handle_ptr( handle, NTUSER_OBJ_ICON );
    if (obj != OBJ_OTHER_PROCESS) return obj;
    if (!win4wine_external_shell()) return NULL;
    return get_foreign_icon( handle );
}

BOOL process_wine_setcursor( HWND hwnd, HWND window, HCURSOR handle )
{
    TRACE( "hwnd %p, window %p, hcursor %p\n", hwnd, window, handle );
    user_driver->pSetCursor( window, handle );
    return TRUE;
}

/***********************************************************************
 *	     NtUserShowCursor    (win32u.@)
 */
INT WINAPI NtUserShowCursor( BOOL show )
{
    int increment = show ? 1 : -1;
    int count;

    SERVER_START_REQ( set_cursor )
    {
        req->flags = SET_CURSOR_COUNT;
        req->show_count = increment;
        wine_server_call( req );
        count = reply->prev_count + increment;
    }
    SERVER_END_REQ;

    TRACE("%d, count=%d\n", show, count );
    return count;
}

/* whether CURSOR is the thread's cursor already, and still exists */
static BOOL is_current_cursor( HCURSOR cursor )
{
    struct object_lock lock = OBJECT_LOCK_INIT;
    const input_shm_t *input_shm;
    struct cursoricon_object *obj;
    user_handle_t current = 0;
    UINT status;

    while ((status = get_shared_input( GetCurrentThreadId(), &lock, &input_shm )) == STATUS_PENDING)
        current = input_shm->cursor;
    if (status || current != wine_server_user_handle( cursor )) return FALSE;
    if (!(obj = get_icon_ptr( cursor ))) return FALSE;
    release_user_handle_ptr( obj );
    return TRUE;
}

/***********************************************************************
 *	     NtUserSetCursor (win32u.@)
 */
HCURSOR WINAPI NtUserSetCursor( HCURSOR cursor )
{
    struct cursoricon_object *obj;
    HCURSOR old_cursor;
    BOOL ret;

    TRACE( "%p\n", cursor );

    /* win4wine: the same cursor again, as windows set at each WM_SETCURSOR,
     * needs no request to the server */
    if (win4wine_external_shell() && cursor && is_current_cursor( cursor ))
    {
        check_for_events( QS_INPUT );
        return cursor;
    }

    SERVER_START_REQ( set_cursor )
    {
        req->flags = SET_CURSOR_HANDLE;
        req->handle = wine_server_user_handle( cursor );
        if ((ret = !wine_server_call_err( req )))
            old_cursor = wine_server_ptr_handle( reply->prev_handle );
    }
    SERVER_END_REQ;
    InterlockedExchange( &has_set_cursor, 1 );
    if (!ret) return 0;

    check_for_events( QS_INPUT );

    if (!(obj = get_icon_ptr( old_cursor ))) return 0;
    release_user_handle_ptr( obj );
    return old_cursor;
}

/***********************************************************************
 *	     NtUserGetCursor (win32u.@)
 */
HCURSOR WINAPI NtUserGetCursor(void)
{
    HCURSOR ret;

    if (!ReadNoFence( &has_set_cursor ))
        return LoadImageW( NULL, (LPCWSTR)IDC_WAIT, IMAGE_CURSOR, 0, 0, LR_SHARED | LR_DEFAULTSIZE );

    SERVER_START_REQ( set_cursor )
    {
        req->flags = 0;
        wine_server_call( req );
        ret = wine_server_ptr_handle( reply->prev_handle );
    }
    SERVER_END_REQ;
    return ret;
}

HICON alloc_cursoricon_handle( BOOL is_icon )
{
    struct cursoricon_object *obj;
    HICON handle;

    if (!(obj = calloc( 1, sizeof(*obj) ))) return NULL;
    obj->is_icon = is_icon;
    if (!(handle = alloc_user_handle( obj, NTUSER_OBJ_ICON ))) free( obj );
    else obj->handle = handle;
    return handle;
}

static struct cursoricon_object *get_icon_frame_ptr( HICON handle, UINT step )
{
    struct cursoricon_object *obj, *ret;

    if (!(obj = get_icon_read_ptr( handle ))) return NULL;
    if (!obj->is_ani) return obj;
    if (step >= obj->ani.num_steps)
    {
        release_user_handle_ptr( obj );
        return NULL;
    }
    ret = get_icon_ptr( obj->ani.frames[step] );
    release_user_handle_ptr( obj );
    return ret;
}

static BOOL free_icon_handle( HICON handle )
{
    struct cursoricon_object *obj = free_user_handle( handle, NTUSER_OBJ_ICON );

    if (obj == OBJ_OTHER_PROCESS) WARN( "icon handle %p from other process\n", handle );
    else if (obj)
    {
        struct free_icon_params params = obj->params;
        void *ret_ptr;
        ULONG ret_len;
        UINT i;

        assert( !obj->rsrc );  /* shared icons can't be freed */

        if (!obj->is_ani)
        {
            if (obj->frame.alpha) NtGdiDeleteObjectApp( obj->frame.alpha );
            if (obj->frame.color) NtGdiDeleteObjectApp( obj->frame.color );
            if (obj->frame.mask)  NtGdiDeleteObjectApp( obj->frame.mask );
        }
        else
        {
            for (i = 0; i < obj->ani.num_steps; i++)
            {
                HICON hFrame = obj->ani.frames[i];

                if (hFrame)
                {
                    UINT j;

                    free_icon_handle( obj->ani.frames[i] );
                    for (j = 0; j < obj->ani.num_steps; j++)
                    {
                        if (obj->ani.frames[j] == hFrame) obj->ani.frames[j] = 0;
                    }
                }
            }
            free( obj->ani.frames );
        }
        if (!IS_INTRESOURCE( obj->resname )) free( obj->resname );
        if (obj->module.Length) free(obj->module.Buffer);
        free( obj );
        KeUserDispatchCallback( &params.dispatch, sizeof(params), &ret_ptr, &ret_len );
        user_driver->pDestroyCursorIcon( handle );
        return TRUE;
    }
    return FALSE;
}

/***********************************************************************
 *	     NtUserDestroyCursor (win32u.@)
 */
BOOL WINAPI NtUserDestroyCursor( HCURSOR cursor, ULONG arg )
{
    struct cursoricon_object *obj;
    BOOL shared, ret;

    TRACE( "%p\n", cursor );

    if (!(obj = get_icon_ptr( cursor ))) return FALSE;
    shared = obj->is_shared;
    release_user_handle_ptr( obj );
    ret = NtUserGetCursor() != cursor;
    if (!shared) free_icon_handle( cursor );
    return ret;
}

/***********************************************************************
 *	     NtUserSetCursorIconData (win32u.@)
 */
BOOL WINAPI NtUserSetCursorIconData( HCURSOR cursor, UNICODE_STRING *module, UNICODE_STRING *res_name,
                                     struct cursoricon_desc *desc )
{
    struct cursoricon_object *obj;
    UINT i, j;

    if (!(obj = get_icon_ptr( cursor ))) return FALSE;

    if (obj->is_ani || obj->frame.width)
    {
        /* already initialized */
        release_user_handle_ptr( obj );
        RtlSetLastWin32Error( ERROR_INVALID_CURSOR_HANDLE );
        return FALSE;
    }

    obj->delay = desc->delay;

    if (desc->num_steps)
    {
        if (!(obj->ani.frames = calloc( desc->num_steps, sizeof(*obj->ani.frames) )))
        {
            release_user_handle_ptr( obj );
            return FALSE;
        }
        obj->is_ani = TRUE;
        obj->ani.num_steps  = desc->num_steps;
        obj->ani.num_frames = desc->num_frames;
    }
    else obj->frame = desc->frames[0];

    if (!res_name)
        obj->resname = NULL;
    else if (res_name->Length)
    {
        obj->resname = malloc( res_name->Length + sizeof(WCHAR) );
        if (obj->resname)
        {
            memcpy( obj->resname, res_name->Buffer, res_name->Length );
            obj->resname[res_name->Length / sizeof(WCHAR)] = 0;
        }
    }
    else
        obj->resname = MAKEINTRESOURCEW( LOWORD(res_name->Buffer) );

    if (module && module->Length && (obj->module.Buffer = malloc( module->Length )))
    {
        memcpy( obj->module.Buffer, module->Buffer, module->Length );
        obj->module.Length = module->Length;
    }

    if (obj->is_ani)
    {
        /* Setup the animated frames in the correct sequence */
        for (i = 0; i < desc->num_steps; i++)
        {
            struct cursoricon_desc frame_desc;
            DWORD frame_id;

            if (obj->ani.frames[i]) continue; /* already set */

            frame_id = desc->frame_seq ? desc->frame_seq[i] : i;
            if (frame_id >= obj->ani.num_frames)
            {
                frame_id = obj->ani.num_frames - 1;
                ERR_(cursor)( "Sequence indicates frame past end of list, corrupt?\n" );
            }
            memset( &frame_desc, 0, sizeof(frame_desc) );
            frame_desc.delay  = desc->frame_rates ? desc->frame_rates[i] : desc->delay;
            frame_desc.frames = &desc->frames[frame_id];
            if (!(obj->ani.frames[i] = alloc_cursoricon_handle( obj->is_icon )) ||
                !NtUserSetCursorIconData( obj->ani.frames[i], NULL, NULL, &frame_desc ))
            {
                release_user_handle_ptr( obj );
                return 0;
            }

            if (desc->frame_seq)
            {
                for (j = i + 1; j < obj->ani.num_steps; j++)
                {
                    if (desc->frame_seq[j] == frame_id) obj->ani.frames[j] = obj->ani.frames[i];
                }
            }
        }
    }

    if (desc->flags & LR_SHARED)
    {
        obj->is_shared = TRUE;
        if (obj->module.Length)
        {
            obj->rsrc = desc->rsrc;
            list_add_head( &icon_cache, &obj->entry );
        }
    }

    publish_icon( obj );
    release_user_handle_ptr( obj );
    return TRUE;
}

/* win4wine: Windows 7's session gives a system cursor the picture of a new
 * pointer scheme in place, as the handle stays in window classes; the old
 * picture goes to the source, which user32 then destroys */
BOOL replace_cursor( HCURSOR target, HCURSOR source )
{
    struct cursoricon_object *dst, *src, tmp;

    if (win4wine_shell() == WIN4WINE_SHELL_NONE || win4wine_shell() == WIN4WINE_SHELL_OTHER ||
        target == source) return FALSE;
    if (!(dst = get_icon_ptr( target ))) return FALSE;
    if (!(src = get_icon_ptr( source )))
    {
        release_user_handle_ptr( dst );
        return FALSE;
    }
    if (dst->is_icon != src->is_icon)
    {
        release_user_handle_ptr( src );
        release_user_handle_ptr( dst );
        return FALSE;
    }
    tmp = *dst;
    dst->is_ani = src->is_ani;
    dst->delay = src->delay;
    dst->module = src->module;
    dst->resname = src->resname;
    if (src->is_ani) dst->ani = src->ani;
    else dst->frame = src->frame;
    src->is_ani = tmp.is_ani;
    src->delay = tmp.delay;
    src->module = tmp.module;
    src->resname = tmp.resname;
    if (tmp.is_ani) src->ani = tmp.ani;
    else src->frame = tmp.frame;
    release_user_handle_ptr( src );
    release_user_handle_ptr( dst );
    /* the driver makes its cursors again from the new pictures */
    user_driver->pDestroyCursorIcon( target );
    user_driver->pDestroyCursorIcon( source );
    return TRUE;
}

/***********************************************************************
 *	     NtUserFindExistingCursorIcon (win32u.@)
 */
HICON WINAPI NtUserFindExistingCursorIcon( UNICODE_STRING *module, UNICODE_STRING *res_name, void *desc )
{
    struct cursoricon_object *ptr;
    HICON ret = 0;

    user_lock();
    LIST_FOR_EACH_ENTRY( ptr, &icon_cache, struct cursoricon_object, entry )
    {
        if (ptr->module.Length != module->Length) continue;
        if (memcmp( ptr->module.Buffer, module->Buffer, module->Length )) continue;
        /* We pass rsrc as desc argument, this is not compatible with Windows */
        if (ptr->rsrc != desc) continue;
        ret = ptr->handle;
        break;
    }
    user_unlock();
    return ret;
}

/***********************************************************************
 *	     NtUserGetIconSize (win32u.@)
 */
BOOL WINAPI NtUserGetIconSize( HICON handle, UINT step, LONG *width, LONG *height )
{
    struct cursoricon_object *obj;

    if (!(obj = get_icon_frame_ptr( handle, step )))
    {
        RtlSetLastWin32Error( ERROR_INVALID_CURSOR_HANDLE );
        return FALSE;
    }

    *width  = obj->frame.width;
    *height = obj->frame.height * 2;
    release_user_handle_ptr( obj );
    return TRUE;
}

/**********************************************************************
 *           NtUserGetCursorFrameInfo (win32u.@)
 */
HCURSOR WINAPI NtUserGetCursorFrameInfo( HCURSOR cursor, DWORD istep, DWORD *rate_jiffies,
                                         DWORD *num_steps )
{
    struct cursoricon_object *obj;
    HCURSOR ret = 0;
    UINT icon_steps;

    if (!rate_jiffies || !num_steps) return 0;

    if (!(obj = get_icon_ptr( cursor ))) return 0;

    TRACE( "%p => %d %p %p\n", cursor, istep, rate_jiffies, num_steps );

    icon_steps = obj->is_ani ? obj->ani.num_steps : 1;
    if (istep < icon_steps || !obj->is_ani)
    {
        UINT icon_frames = 1;

        if (obj->is_ani)
            icon_frames = obj->ani.num_frames;
        if (obj->is_ani && icon_frames > 1)
            ret = obj->ani.frames[istep];
        else
            ret = cursor;
        if (icon_frames == 1)
        {
            *rate_jiffies = 0;
            *num_steps = 1;
        }
        else if (icon_steps == 1)
        {
            *num_steps = ~0;
            *rate_jiffies = obj->delay;
        }
        else if (istep < icon_steps)
        {
            struct cursoricon_object *frame;

            *num_steps = icon_steps;
            frame = get_icon_ptr( obj->ani.frames[istep] );
            if (obj->ani.num_steps == 1)
                *num_steps = ~0;
            else
                *num_steps = obj->ani.num_steps;
            *rate_jiffies = frame->delay;
            release_user_handle_ptr( frame );
        }
    }

    release_user_handle_ptr( obj );
    return ret;
}

/***********************************************************************
 *             copy_bitmap
 *
 * Helper function to duplicate a bitmap.
 */
static HBITMAP copy_bitmap( HBITMAP bitmap, const SIZE *size )
{
    HDC src, dst = 0;
    HBITMAP new_bitmap = 0;
    BITMAP bmp;

    if (!bitmap) return 0;
    if (!NtGdiExtGetObjectW( bitmap, sizeof(bmp), &bmp )) return 0;

    if ((src = NtGdiCreateCompatibleDC( 0 )) && (dst = NtGdiCreateCompatibleDC( 0 )))
    {
        NtGdiSelectBitmap( src, bitmap );
        if ((new_bitmap = NtGdiCreateCompatibleBitmap( src, size ? size->cx : bmp.bmWidth, size ? size->cy : bmp.bmHeight )))
        {
            NtGdiSelectBitmap( dst, new_bitmap );
            if (size) NtGdiStretchBlt( dst, 0, 0, size->cx, size->cy, src, 0, 0, bmp.bmWidth, bmp.bmHeight, SRCCOPY, 0 );
            else NtGdiBitBlt( dst, 0, 0, bmp.bmWidth, bmp.bmHeight, src, 0, 0, SRCCOPY, 0, 0 );
        }
    }
    NtGdiDeleteObjectApp( dst );
    NtGdiDeleteObjectApp( src );
    return new_bitmap;
}

/**********************************************************************
 *           NtUserGetIconInfo (win32u.@)
 */
BOOL WINAPI NtUserGetIconInfo( HICON icon, ICONINFO *info, UNICODE_STRING *module,
                               UNICODE_STRING *res_name, DWORD *bpp, LONG unk )
{
    struct cursoricon_object *obj, *frame_obj;
    BOOL ret = TRUE;

    if (!(obj = get_icon_read_ptr( icon )))
    {
        RtlSetLastWin32Error( ERROR_INVALID_CURSOR_HANDLE );
        return FALSE;
    }
    if (!(frame_obj = get_icon_frame_ptr( icon, 0 )))
    {
        release_user_handle_ptr( obj );
        return FALSE;
    }

    TRACE( "%p => %dx%d\n", icon, frame_obj->frame.width, frame_obj->frame.height );

    info->fIcon        = obj->is_icon;
    info->xHotspot     = frame_obj->frame.hotspot.x;
    info->yHotspot     = frame_obj->frame.hotspot.y;
    info->hbmColor     = copy_bitmap( frame_obj->frame.color, NULL );
    info->hbmMask      = copy_bitmap( frame_obj->frame.mask, NULL );
    if (!info->hbmMask || (!info->hbmColor && frame_obj->frame.color))
    {
        NtGdiDeleteObjectApp( info->hbmMask );
        NtGdiDeleteObjectApp( info->hbmColor );
        ret = FALSE;
    }
    else if (obj->module.Length)
    {
        if (module)
        {
            size_t size = min( module->MaximumLength, obj->module.Length );
            if (size) memcpy( module->Buffer, obj->module.Buffer, size );
            module->Length = size / sizeof(WCHAR); /* length in chars, not bytes */
        }
        if (res_name)
        {
            if (IS_INTRESOURCE( obj->resname ))
            {
                res_name->Buffer = obj->resname;
                res_name->Length = 0;
            }
            else
            {
                size_t size = min( res_name->MaximumLength, lstrlenW( obj->resname) * sizeof(WCHAR) );
                if (size) memcpy( res_name->Buffer, obj->resname, size );
                res_name->Length = size / sizeof(WCHAR); /* length in chars, not bytes */
            }
        }
    }
    else
    {
        if (module) module->Length = 0;
        if (res_name)
        {
            res_name->Length = 0;
            res_name->Buffer = NULL;
        }
    }
    release_user_handle_ptr( frame_obj );
    release_user_handle_ptr( obj );
    return ret;
}

/******************************************************************************
 *	     NtUserDrawIconEx (win32u.@)
 */
BOOL WINAPI NtUserDrawIconEx( HDC hdc, INT x0, INT y0, HICON icon, INT width,
                              INT height, UINT step, HBRUSH brush, UINT flags )
{
    struct cursoricon_object *obj;
    HBITMAP offscreen_bitmap = 0;
    HDC hdc_dest, mem_dc;
    COLORREF old_fg, old_bg;
    INT x, y, nStretchMode;
    BOOL result = FALSE;

    TRACE_(icon)( "(hdc=%p,pos=%d.%d,hicon=%p,extend=%d.%d,step=%d,br=%p,flags=0x%08x)\n",
                  hdc, x0, y0, icon, width, height, step, brush, flags );

    if (!(obj = get_icon_frame_ptr( icon, step )))
    {
        FIXME_(icon)("Error retrieving icon frame %d\n", step);
        return FALSE;
    }
    if (!(mem_dc = NtGdiCreateCompatibleDC( hdc )))
    {
        release_user_handle_ptr( obj );
        return FALSE;
    }

    if (flags & DI_NOMIRROR)
        FIXME_(icon)("Ignoring flag DI_NOMIRROR\n");

    /* Calculate the size of the destination image.  */
    if (width == 0)
    {
        if (flags & DI_DEFAULTSIZE)
            width = get_system_metrics( SM_CXICON );
        else
            width = obj->frame.width;
    }
    if (height == 0)
    {
        if (flags & DI_DEFAULTSIZE)
            height = get_system_metrics( SM_CYICON );
        else
            height = obj->frame.height;
    }

    if (get_gdi_object_type( brush ) == NTGDI_OBJ_BRUSH)
    {
        HBRUSH prev_brush;
        RECT r;

        SetRect(&r, 0, 0, width, width);

        if (!(hdc_dest = NtGdiCreateCompatibleDC(hdc))) goto failed;
        if (!(offscreen_bitmap = NtGdiCreateCompatibleBitmap(hdc, width, height)))
        {
            NtGdiDeleteObjectApp( hdc_dest );
            goto failed;
        }
        NtGdiSelectBitmap( hdc_dest, offscreen_bitmap );

        prev_brush = NtGdiSelectBrush( hdc_dest, brush );
        NtGdiPatBlt( hdc_dest, r.left, r.top, r.right - r.left, r.bottom - r.top, PATCOPY );
        if (prev_brush) NtGdiSelectBrush( hdc_dest, prev_brush );
        x = y = 0;
    }
    else
    {
        hdc_dest = hdc;
        x = x0;
        y = y0;
    }

    nStretchMode = set_stretch_blt_mode( hdc, STRETCH_DELETESCANS );
    NtGdiGetAndSetDCDword( hdc, NtGdiSetTextColor, RGB(0,0,0), &old_fg );
    NtGdiGetAndSetDCDword( hdc, NtGdiSetBkColor, RGB(255,255,255), &old_bg );

    if (obj->frame.alpha && (flags & DI_IMAGE))
    {
        BOOL alpha_blend = TRUE;

        if (get_gdi_object_type( hdc_dest ) == NTGDI_OBJ_MEMDC)
        {
            BITMAP bm;
            HBITMAP bmp = NtGdiGetDCObject( hdc_dest, NTGDI_OBJ_SURF );
            alpha_blend = NtGdiExtGetObjectW( bmp, sizeof(bm), &bm ) && bm.bmBitsPixel > 8;
        }
        if (alpha_blend)
        {
            NtGdiSelectBitmap( mem_dc, obj->frame.alpha );
            if (NtGdiAlphaBlend( hdc_dest, x, y, width, height, mem_dc,
                                 0, 0, obj->frame.width, obj->frame.height,
                                 MAKEFOURCC( AC_SRC_OVER, 0, 255, AC_SRC_ALPHA ), 0 ))
                goto done;
        }
    }

    if (flags & DI_MASK)
    {
        DWORD rop = (flags & DI_IMAGE) ? SRCAND : SRCCOPY;
        NtGdiSelectBitmap( mem_dc, obj->frame.mask );
        NtGdiStretchBlt( hdc_dest, x, y, width, height,
                         mem_dc, 0, 0, obj->frame.width, obj->frame.height, rop, 0 );
    }

    if (flags & DI_IMAGE)
    {
        if (obj->frame.color)
        {
            DWORD rop = (flags & DI_MASK) ? SRCINVERT : SRCCOPY;
            NtGdiSelectBitmap( mem_dc, obj->frame.color );
            NtGdiStretchBlt( hdc_dest, x, y, width, height,
                             mem_dc, 0, 0, obj->frame.width, obj->frame.height, rop, 0 );
        }
        else
        {
            DWORD rop = (flags & DI_MASK) ? SRCINVERT : SRCCOPY;
            NtGdiSelectBitmap( mem_dc, obj->frame.mask );
            NtGdiStretchBlt( hdc_dest, x, y, width, height,
                             mem_dc, 0, obj->frame.height, obj->frame.width,
                             obj->frame.height, rop, 0 );
        }
    }

done:
    if (offscreen_bitmap) NtGdiBitBlt( hdc, x0, y0, width, height, hdc_dest, 0, 0, SRCCOPY, 0, 0 );

    NtGdiGetAndSetDCDword( hdc, NtGdiSetTextColor, old_fg, NULL );
    NtGdiGetAndSetDCDword( hdc, NtGdiSetBkColor, old_bg, NULL );
    nStretchMode = set_stretch_blt_mode( hdc, nStretchMode );

    result = TRUE;
    if (hdc_dest != hdc) NtGdiDeleteObjectApp( hdc_dest );
    if (offscreen_bitmap) NtGdiDeleteObjectApp( offscreen_bitmap );
failed:
    NtGdiDeleteObjectApp( mem_dc );
    release_user_handle_ptr( obj );
    return result;
}

ULONG_PTR get_icon_param( HICON handle )
{
    ULONG_PTR ret = 0;
    struct cursoricon_object *obj = get_user_handle_ptr( handle, NTUSER_OBJ_ICON );

    if (obj == OBJ_OTHER_PROCESS) WARN( "icon handle %p from other process\n", handle );
    else if (obj)
    {
        ret = obj->params.param;
        release_user_handle_ptr( obj );
    }
    return ret;
}

ULONG_PTR set_icon_param( HICON handle, const struct free_icon_params *params )
{
    ULONG_PTR ret = 0;
    struct cursoricon_object *obj = get_user_handle_ptr( handle, NTUSER_OBJ_ICON );

    if (obj == OBJ_OTHER_PROCESS) WARN( "icon handle %p from other process\n", handle );
    else if (obj)
    {
        ret = obj->params.param;
        obj->params = *params;
        release_user_handle_ptr( obj );
    }
    return ret;
}

/* user32 may be called for the resource: not to be called with the user lock held */
HICON create_small_icon( HICON handle )
{
    struct cursoricon_frame frame = {0};
    struct cursoricon_desc desc = {0};
    struct cursoricon_object *obj;
    HICON icon;
    SIZE size;

    if (!handle) return 0;

    /* the small image that the icon's resource has, as documented for WNDCLASSEX.hIconSm */
    if ((icon = CopyImage( handle, IMAGE_ICON, get_system_metrics( SM_CXSMICON ),
                           get_system_metrics( SM_CYSMICON ), LR_COPYFROMRESOURCE )))
        return icon;

    desc.frames = &frame;
    frame.width = size.cx = get_system_metrics( SM_CXSMICON );
    frame.height = size.cy = get_system_metrics( SM_CYSMICON );
    frame.hotspot.x = frame.width / 2;
    frame.hotspot.y = frame.height / 2;

    if (!(obj = get_user_handle_ptr( handle, NTUSER_OBJ_ICON )) || obj == OBJ_OTHER_PROCESS) return 0;
    frame.color = copy_bitmap( obj->frame.color, &size );
    frame.alpha = copy_bitmap( obj->frame.alpha, &size );
    frame.mask = copy_bitmap( obj->frame.mask, &size );
    release_user_handle_ptr( obj );

    if (!(icon = alloc_cursoricon_handle( TRUE )) || !NtUserSetCursorIconData( icon, NULL, NULL, &desc ))
    {
        NtGdiDeleteObjectApp( frame.color );
        NtGdiDeleteObjectApp( frame.alpha );
        NtGdiDeleteObjectApp( frame.mask );
        NtUserDestroyCursor( icon, 0 );
        return 0;
    }

    return icon;
}

/******************************************************************************
 *	     CopyImage (win32u.so)
 */
HANDLE WINAPI CopyImage( HANDLE hwnd, UINT type, INT dx, INT dy, UINT flags )
{
    void *ret_ptr;
    ULONG ret_len;
    NTSTATUS ret;
    struct copy_image_params params =
        { .hwnd = hwnd, .type = type, .dx = dx, .dy = dy, .flags = flags };

    ret = KeUserModeCallback( NtUserCopyImage, &params, sizeof(params), &ret_ptr, &ret_len );
    if (!ret && ret_len == sizeof(HANDLE)) return *(HANDLE *)ret_ptr;
    return 0;
}

/******************************************************************************
 *           LoadImage (win32u.so)
 */
HANDLE WINAPI LoadImageW( HINSTANCE hinst, const WCHAR *name, UINT type,
                          INT dx, INT dy, UINT flags )
{
    void *ret_ptr;
    ULONG ret_len;
    NTSTATUS ret;
    struct load_image_params params =
        { .hinst = hinst, .name = name, .type = type, .dx = dx, .dy = dy, .flags = flags };

    if (HIWORD(name))
    {
        ERR( "name %s not supported in Unix modules\n", debugstr_w( name ));
        return 0;
    }
    ret = KeUserModeCallback( NtUserLoadImage, &params, sizeof(params), &ret_ptr, &ret_len );
    if (!ret && ret_len == sizeof(HANDLE)) return *(HANDLE *)ret_ptr;
    return 0;
}
