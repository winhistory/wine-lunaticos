/*
 *    Copyright (c) 2000 Lionel Ulmer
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
#ifndef __WINE_OPENGL32_PRIVATE_H
#define __WINE_OPENGL32_PRIVATE_H

#include <stdarg.h>
#include <stddef.h>

#include "ntstatus.h"
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "wingdi.h"
#include "wine/opengl_driver.h"
#include "thunks.h"

#include "unixlib.h"

struct registry_entry
{
    const char *name;      /* name of the extension */
    void *func;
    UINT16 major;
    UINT16 minor;
    enum opengl_extension extensions[4];
};

/* glReserved1 slot holding the thread's batch while it has calls waiting to be sent */
#define WINE_GL_RESERVED_BATCH_PENDING 6

extern BOOL opengl_batch_enabled;
extern NTSTATUS opengl_batch_record( enum unix_funcs code, const void *params );
extern void opengl_batch_flush(void);

/* Calls that take no pointer the Unix side would read later, return nothing and only set the
 * current vertex attributes or build a primitive. They are collected and sent across in one
 * unix call: in a WoW64 process every unix call is a 32-bit to 64-bit switch and, on CPUs
 * without FSGSBASE, an arch_prctl system call, and immediate mode makes one per vertex. */
static inline BOOL opengl_batch_func( enum unix_funcs code )
{
    switch (code)
    {
    case unix_glBegin:
    case unix_glEnd:
    case unix_glColor3f:
    case unix_glColor3fv:
    case unix_glColor3ub:
    case unix_glColor3ubv:
    case unix_glColor4f:
    case unix_glColor4fv:
    case unix_glColor4ub:
    case unix_glColor4ubv:
    case unix_glMultiTexCoord2fARB:
    case unix_glNormal3f:
    case unix_glNormal3fv:
    case unix_glTexCoord2f:
    case unix_glTexCoord2fv:
    case unix_glVertex2f:
    case unix_glVertex2fv:
    case unix_glVertex3f:
    case unix_glVertex3fv:
        return TRUE;
    default:
        return FALSE;
    }
}

/* Every unix call goes through here (UNIX_CALL). Any call that is not collected first sends the
 * calls waiting before it, so the GL sees them all in the order they were made. */
static inline NTSTATUS opengl_unix_call( enum unix_funcs code, void *params )
{
    if (opengl_batch_func( code ) && opengl_batch_enabled) return opengl_batch_record( code, params );
    if (NtCurrentTeb()->glReserved1[WINE_GL_RESERVED_BATCH_PENDING]) opengl_batch_flush();
    return WINE_UNIX_CALL( code, params );
}

extern int WINAPI wglDescribePixelFormat( HDC hdc, int ipfd, UINT cjpfd, PIXELFORMATDESCRIPTOR *ppfd );
extern BOOL get_pbuffer_from_handle( HPBUFFERARB handle, HPBUFFERARB *obj );
extern BOOL get_context_from_handle( HGLRC handle, HGLRC *obj );
extern BOOL get_sync_from_handle( GLsync handle, GLsync *obj );
extern void set_gl_error( GLenum error );
extern struct registry_entry *get_function_entry( const char *name );
extern BOOL get_integer( GLenum pname, GLuint index, GLint value, GLint *data );
extern void set_context_attribute( GLenum name, const void *value, size_t size );

enum object_type
{
    OBJ_TYPE_BUFFER,
    OBJ_TYPE_DISPLAY_LIST,
    OBJ_TYPE_FRAMEBUFFER,
    OBJ_TYPE_MEMORY,
    OBJ_TYPE_PATH,
    OBJ_TYPE_PROGRAM,
    OBJ_TYPE_RENDERBUFFER,
    OBJ_TYPE_SAMPLER,
    OBJ_TYPE_SEMAPHORE,
    OBJ_TYPE_SHADER,
    OBJ_TYPE_SHADER_ATI,
    OBJ_TYPE_SHADER_EXT,
    OBJ_TYPE_TEXTURE,
    OBJ_TYPE_COUNT,
};

static inline GLuint *memdup_objects( UINT n, const GLuint *handles, GLuint *buf, UINT max )
{
    GLuint *tmp = buf;
    if (!handles || (n > max && !(tmp = malloc( n * sizeof(*handles) )))) return NULL;
    memcpy( tmp, handles, n * sizeof(*handles) );
    return tmp;
}

extern void put_context_objects( enum object_type type, UINT n, GLuint *handles );
extern GLuint put_context_object_range( enum object_type type, UINT n, GLuint base );
extern BOOL alloc_context_objects( enum object_type type, UINT n, const GLuint *handles, BOOL extension );
extern GLuint *del_context_objects( enum object_type type, UINT n, GLuint *handles );
extern GLuint *map_context_objects( enum object_type type, UINT n, GLuint *handles );

#endif /* __WINE_OPENGL32_PRIVATE_H */
