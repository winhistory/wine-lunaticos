/*
 * Server-side file management
 *
 * Copyright (C) 1998 Alexandre Julliard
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

#include "config.h"

#include <assert.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#ifdef HAVE_UTIME_H
#include <utime.h>
#endif
#include <poll.h>
#include <pwd.h>

#include "ntstatus.h"
#include "windef.h"
#include "winternl.h"

#include "file.h"
#include "handle.h"
#include "thread.h"
#include "request.h"
#include "process.h"
#include "security.h"
#include "wine/win4wine.h"

static const WCHAR file_name[] = {'F','i','l','e'};

struct type_descr file_type =
{
    { file_name, sizeof(file_name) },   /* name */
    FILE_ALL_ACCESS,                    /* valid_access */
    {                                   /* mapping */
        FILE_GENERIC_READ,
        FILE_GENERIC_WRITE,
        FILE_GENERIC_EXECUTE,
        FILE_ALL_ACCESS
    },
};

struct file
{
    struct object       obj;            /* object header */
    struct fd          *fd;             /* file descriptor for this file */
    unsigned int        access;         /* file access (FILE_READ_DATA etc.) */
    mode_t              mode;           /* file stat.st_mode */
    uid_t               uid;            /* file stat.st_uid */
    struct list         kernel_object;  /* list of kernel object pointers */
};

static void file_dump( struct object *obj, int verbose );
static struct fd *file_get_fd( struct object *obj );
static struct security_descriptor *file_get_sd( struct object *obj );

/* the SecurityInfo flags of the protection (not in Wine's headers; the Windows SDK values) */
static int apply_unix_sd( int unix_fd, const struct stat *st, const struct security_descriptor *sd, int protect,
                          const struct unix_acl *access, const struct unix_acl *def );

#ifndef PROTECTED_DACL_SECURITY_INFORMATION
#define PROTECTED_DACL_SECURITY_INFORMATION   0x80000000
#endif
#ifndef UNPROTECTED_DACL_SECURITY_INFORMATION
#define UNPROTECTED_DACL_SECURITY_INFORMATION 0x20000000
#endif

/* A copy of SD in which no entry that applies to the object has generic rights: they become the file rights they
 * stand for, as on NTFS.  XP's Sharing tab writes GENERIC_ALL and takes a folder for private only when it reads
 * the file rights back.  An entry that is only passed on keeps them. */
static struct security_descriptor *map_generic_rights( const struct security_descriptor *sd )
{
    struct security_descriptor *copy;
    const struct acl *dacl;
    struct ace *ace;
    unsigned int i;
    int present;

    if (!(copy = memdup( sd, sizeof(*sd) + sd->owner_len + sd->group_len + sd->sacl_len + sd->dacl_len )))
        return NULL;
    if (!(dacl = sd_get_dacl( copy, &present )) || !present) return copy;
    for (i = 0, ace = ace_first( dacl ); i < dacl->count; i++, ace = ace_next( ace ))
        if (!(ace->flags & INHERIT_ONLY_ACE)) ace->mask = map_access( ace->mask, &file_type.mapping );
    return copy;
}

static int file_set_sd( struct object *obj, const struct security_descriptor *sd, unsigned int set_info );
static struct object *file_lookup_name( struct object *obj, struct unicode_str *name,
                                      unsigned int attr, struct object *root );
static struct object *file_open_file( struct object *obj, unsigned int access,
                                      unsigned int sharing, unsigned int options );
static struct list *file_get_kernel_obj_list( struct object *obj );
static void file_destroy( struct object *obj );

static enum server_fd_type file_get_fd_type( struct fd *fd );

static const struct object_ops file_ops =
{
    .size                = sizeof(struct file),
    .type                = &file_type,
    .dump                = file_dump,
    .get_fd              = file_get_fd,
    .get_sync            = default_fd_get_sync,
    .get_sd              = file_get_sd,
    .set_sd              = file_set_sd,
    .get_full_name       = default_fd_get_full_name,
    .lookup_name         = file_lookup_name,
    .open_file           = file_open_file,
    .get_kernel_obj_list = file_get_kernel_obj_list,
    .destroy             = file_destroy,
};

static const struct fd_ops file_fd_ops =
{
    .get_fd_type   = file_get_fd_type,
    .get_file_info = default_fd_get_file_info,
    .set_file_info = default_fd_set_file_info,
    .ioctl         = default_fd_ioctl,
    .queue_async   = default_fd_queue_async,
};

/* create a file from a file descriptor */
/* if the function fails the fd is closed */
struct file *create_file_for_fd( int fd, unsigned int access, unsigned int sharing )
{
    struct file *file;
    struct stat st;

    if (fstat( fd, &st ) == -1)
    {
        file_set_error();
        close( fd );
        return NULL;
    }

    if (!(file = alloc_object( &file_ops )))
    {
        close( fd );
        return NULL;
    }

    file->mode = st.st_mode;
    file->access = default_map_access( &file->obj, access );
    list_init( &file->kernel_object );
    if (!(file->fd = create_anonymous_fd( &file_fd_ops, fd, &file->obj,
                                          FILE_SYNCHRONOUS_IO_NONALERT )))
    {
        release_object( file );
        return NULL;
    }
    allow_fd_caching( file->fd );
    return file;
}

/* create a file by duplicating an fd object */
struct file *create_file_for_fd_obj( struct fd *fd, unsigned int access, unsigned int sharing )
{
    struct file *file;
    struct stat st;

    if (fstat( get_unix_fd(fd), &st ) == -1)
    {
        file_set_error();
        return NULL;
    }

    if ((file = alloc_object( &file_ops )))
    {
        file->mode = st.st_mode;
        file->access = default_map_access( &file->obj, access );
        list_init( &file->kernel_object );
        if (!(file->fd = dup_fd_object( fd, access, sharing, FILE_SYNCHRONOUS_IO_NONALERT )))
        {
            release_object( file );
            return NULL;
        }
        set_fd_user( file->fd, &file_fd_ops, &file->obj );
    }
    return file;
}

static struct object *create_file_obj( struct fd *fd, unsigned int access, mode_t mode )
{
    struct file *file = alloc_object( &file_ops );

    if (!file) return NULL;
    file->access  = access;
    file->mode    = mode;
    file->uid     = ~(uid_t)0;
    file->fd      = fd;
    list_init( &file->kernel_object );
    grab_object( fd );
    set_fd_user( fd, &file_fd_ops, &file->obj );
    return &file->obj;
}

int is_file_executable( const char *name )
{
    int len = strlen( name );
    return len >= 4 && (!strcasecmp( name + len - 4, ".exe") || !strcasecmp( name + len - 4, ".com" ));
}

static struct object *create_file( struct fd *root, const char *nameptr, data_size_t len,
                                   struct unicode_str nt_name, unsigned int access,
                                   unsigned int sharing, unsigned int disposition,
                                   unsigned int options, unsigned int attrs,
                                   const struct security_descriptor *sd )
{
    struct object *obj = NULL;
    struct fd *fd;
    char *name;
    mode_t mode;
    struct unix_acl new_access, new_def;
    struct security_descriptor *mapped = NULL;
    int xp_list = 0, protect = 0;

    if (!len || ((nameptr[0] == '/') ^ !root) || (nt_name.len && ((nt_name.str[0] == '\\') ^ !root)))
    {
        set_error( STATUS_OBJECT_PATH_SYNTAX_BAD );
        return NULL;
    }
    if (!(name = mem_alloc( len + 1 ))) return NULL;
    memcpy( name, nameptr, len );
    name[len] = 0;

    if (sd && win4wine_shell() == WIN4WINE_SHELL_XP)
    {
        /* the mode the list gives owner, group and other; its POSIX ACL is set once the file is open */
        struct stat fake;

        memset( &fake, 0, sizeof(fake) );
        fake.st_mode = (options & FILE_DIRECTORY_FILE) ? S_IFDIR : S_IFREG;
        if (!(options & FILE_DIRECTORY_FILE) && is_file_executable( name )) fake.st_mode |= S_IXUSR|S_IXGRP|S_IXOTH;
        fake.st_uid = getuid();
        fake.st_gid = getegid();
        if (!(mapped = map_generic_rights( sd ))) goto done;
        sd = mapped;
        if (sd_to_unix_acl( sd, &fake, &new_access, (options & FILE_DIRECTORY_FILE) ? &new_def : NULL ) == -1)
        {
            set_error( STATUS_NOT_SUPPORTED );
            goto done;
        }
        mode = new_access.entry[0].perm << 6 | new_access.entry[1].perm << 3 | new_access.entry[2].perm;
        protect = !!(sd->control & SE_DACL_PROTECTED);
        xp_list = 1;
    }
    else if (sd)
    {
        const struct sid *owner = sd_get_owner( sd );
        if (!owner)
            owner = token_get_owner( current->process->token );
        mode = sd_to_mode( sd, owner );
    }
    else if (options & FILE_DIRECTORY_FILE)
        mode = (attrs & FILE_ATTRIBUTE_READONLY) ? 0555 : 0777;
    else
        mode = (attrs & FILE_ATTRIBUTE_READONLY) ? 0444 : 0666;

    if (is_file_executable( name ))
    {
        if (mode & S_IRUSR)
            mode |= S_IXUSR;
        if (mode & S_IRGRP)
            mode |= S_IXGRP;
        if (mode & S_IROTH)
            mode |= S_IXOTH;
    }

    access = map_access( access, &file_type.mapping );

    fd = open_fd( root, name, nt_name, &mode, access, sharing, disposition, options );
    if (!fd) goto done;

    if (sd && (disposition == FILE_CREATE || disposition == FILE_SUPERSEDE || disposition == FILE_OVERWRITE_IF))
    {
        if (xp_list)
        {
            struct stat st;
            int unix_fd = get_unix_fd( fd );

            if (fstat( unix_fd, &st ) == -1 ||
                !apply_unix_sd( unix_fd, &st, sd, protect, &new_access, &new_def ))
            {
                release_object( fd );
                goto done;
            }
        }
        else
            store_dacl( get_unix_fd( fd ), sd );
    }

    if (S_ISDIR(mode))
        obj = create_dir_obj( fd, access, mode );
    else if (S_ISCHR(mode) && is_serial_fd( fd ))
        obj = create_serial( fd );
    else
        obj = create_file_obj( fd, access, mode );

    release_object( fd );

done:
    free( mapped );
    free( name );
    return obj;
}

static void file_dump( struct object *obj, int verbose )
{
    struct file *file = (struct file *)obj;
    assert( obj->ops == &file_ops );
    fprintf( stderr, "File fd=%p\n", file->fd );
}

static enum server_fd_type file_get_fd_type( struct fd *fd )
{
    struct file *file = get_fd_user( fd );

    if (S_ISREG(file->mode) || S_ISBLK(file->mode)) return FD_TYPE_FILE;
    if (S_ISDIR(file->mode)) return FD_TYPE_DIR;
    return FD_TYPE_CHAR;
}

static struct fd *file_get_fd( struct object *obj )
{
    struct file *file = (struct file *)obj;
    assert( obj->ops == &file_ops );
    return (struct fd *)grab_object( file->fd );
}

/* In the XP shell session a folder of one's own also gives Administrators what
 * its owner has, as XP's folders do: XP's Sharing tab takes a folder that only
 * the owner and SYSTEM may use for a private one, which cannot be shared. */
static int gives_admins( mode_t mode, const struct sid *user )
{
    return win4wine_shell() == WIN4WINE_SHELL_XP && S_ISDIR(mode) && (mode & S_IRWXU) &&
           equal_sid( user, security_unix_uid_to_sid( getuid() ) );
}

struct security_descriptor *mode_to_sd( mode_t mode, const struct sid *user, const struct sid *group )
{
    struct security_descriptor *sd;
    unsigned char flags;
    size_t dacl_size;
    struct ace *ace;
    struct acl *dacl;
    char *ptr;

    dacl_size = sizeof(*dacl) + sizeof(*ace) + sid_len( &local_system_sid );
    if (mode & S_IRWXU) dacl_size += sizeof(*ace) + sid_len( user );
    if ((!(mode & S_IRUSR) && (mode & (S_IRGRP|S_IROTH))) ||
        (!(mode & S_IWUSR) && (mode & (S_IWGRP|S_IWOTH))) ||
        (!(mode & S_IXUSR) && (mode & (S_IXGRP|S_IXOTH))))
        dacl_size += sizeof(*ace) + sid_len( user );
    if (mode & S_IRWXO) dacl_size += sizeof(*ace) + sid_len( &world_sid );
    if (gives_admins( mode, user )) dacl_size += sizeof(*ace) + sid_len( &builtin_admins_sid );

    sd = mem_alloc( sizeof(*sd) + sid_len( user ) + sid_len( group ) + dacl_size );
    if (!sd) return sd;

    sd->control = SE_DACL_PRESENT;
    sd->owner_len = sid_len( user );
    sd->group_len = sid_len( group );
    sd->sacl_len = 0;
    sd->dacl_len = dacl_size;

    ptr = mem_append( sd + 1, user, sd->owner_len );
    ptr = mem_append( ptr, group, sd->group_len );

    dacl = (struct acl *)ptr;
    dacl->revision = ACL_REVISION;
    dacl->pad1     = 0;
    dacl->size     = dacl_size;
    dacl->count    = 1;
    dacl->pad2     = 0;
    if (mode & S_IRWXU) dacl->count++;
    if ((!(mode & S_IRUSR) && (mode & (S_IRGRP|S_IROTH))) ||
        (!(mode & S_IWUSR) && (mode & (S_IWGRP|S_IWOTH))) ||
        (!(mode & S_IXUSR) && (mode & (S_IXGRP|S_IXOTH))))
        dacl->count++;
    if (mode & S_IRWXO) dacl->count++;
    if (gives_admins( mode, user )) dacl->count++;

    flags = (mode & S_IFDIR) ? OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE : 0;

    /* always give FILE_ALL_ACCESS for Local System */
    ace = set_ace( (struct ace *)(dacl + 1), &local_system_sid,
                   ACCESS_ALLOWED_ACE_TYPE, flags, FILE_ALL_ACCESS );

    if (mode & S_IRWXU)
    {
        /* appropriate access rights for the user */
        ace = set_ace( ace_next( ace ), user, ACCESS_ALLOWED_ACE_TYPE, flags, WRITE_DAC | WRITE_OWNER );
        if (mode & S_IRUSR) ace->mask |= FILE_GENERIC_READ | FILE_GENERIC_EXECUTE;
        if (mode & S_IWUSR) ace->mask |= FILE_GENERIC_WRITE | DELETE | FILE_DELETE_CHILD;
    }
    if ((!(mode & S_IRUSR) && (mode & (S_IRGRP|S_IROTH))) ||
        (!(mode & S_IWUSR) && (mode & (S_IWGRP|S_IWOTH))) ||
        (!(mode & S_IXUSR) && (mode & (S_IXGRP|S_IXOTH))))
    {
        /* deny just in case the user is a member of the group */
        ace = set_ace( ace_next( ace ), user, ACCESS_DENIED_ACE_TYPE, flags, 0 );
        if (!(mode & S_IRUSR) && (mode & (S_IRGRP|S_IROTH)))
            ace->mask |= FILE_GENERIC_READ | FILE_GENERIC_EXECUTE;
        if (!(mode & S_IWUSR) && (mode & (S_IWGRP|S_IWOTH)))
            ace->mask |= FILE_GENERIC_WRITE | DELETE | FILE_DELETE_CHILD;
        ace->mask &= ~STANDARD_RIGHTS_ALL; /* never deny standard rights */
    }
    if (gives_admins( mode, user ))
    {
        /* exactly the owner's rights: written back, the list gives the same mode
         * as without this entry */
        ace = set_ace( ace_next( ace ), &builtin_admins_sid, ACCESS_ALLOWED_ACE_TYPE, flags, WRITE_DAC | WRITE_OWNER );
        if (mode & S_IRUSR) ace->mask |= FILE_GENERIC_READ | FILE_GENERIC_EXECUTE;
        if (mode & S_IWUSR) ace->mask |= FILE_GENERIC_WRITE | DELETE | FILE_DELETE_CHILD;
    }
    if (mode & S_IRWXO)
    {
        /* appropriate access rights for Everyone */
        ace = set_ace( ace_next( ace ), &world_sid, ACCESS_ALLOWED_ACE_TYPE, flags, 0 );
        if (mode & S_IROTH) ace->mask |= FILE_GENERIC_READ | FILE_GENERIC_EXECUTE;
        if (mode & S_IWOTH) ace->mask |= FILE_GENERIC_WRITE | DELETE | FILE_DELETE_CHILD;
    }

    return sd;
}

/* In the XP session the list of a file or folder is made from its POSIX ACL (task 6 of plans/acl-overhaul.md):
 * what Linux programs see and what XP's dialogs show are then the same. */
static int opens_home( const struct stat *st );
static mode_t file_access_to_mode( unsigned int access );

static const struct sid creator_owner_sid = { 1, 1, { 0, 0, 0, 0, 0, 3 }, { 0 } };

/* the SID of a Unix user (kind 1) or group (kind 2): S-1-22-kind-id, built as local_user_sid is in token.c */
static struct sid *unix_id_sid( struct sid *sid, unsigned int kind, unsigned int id )
{
    sid->revision = 1;
    sid->sub_count = 2;
    memset( sid->id_auth, 0, sizeof(sid->id_auth) );
    sid->id_auth[5] = 22;
    sid->sub_auth[0] = kind;
    sid->sub_auth[1] = id;
    return sid;
}

/* whether SID is the Unix user or group KIND, and its id */
static int is_unix_id_sid( const struct sid *sid, unsigned int kind, unsigned int *id )
{
    unsigned int i;

    if (sid->revision != 1 || sid->sub_count != 2 || sid->id_auth[5] != 22) return 0;
    for (i = 0; i < 5; i++) if (sid->id_auth[i]) return 0;
    if (sid->sub_auth[0] != kind) return 0;
    *id = sid->sub_auth[1];
    return 1;
}

/* the classes of a walk over a list: the owner, the file's group, other, then the named users and groups */
struct unix_class { unsigned short tag; unsigned int id; unsigned int allowed, decided; };
struct unix_classes { unsigned int count; struct unix_class c[UNIX_ACL_MAX_ENTRIES]; };

struct unix_walk
{
    const struct sid *owner;
    const struct stat *st;
    int is_default;
    int found;  /* default: some entry is inherited */
};

static void unix_classes_init( struct unix_classes *cl )
{
    cl->count = 3;
    cl->c[0].tag = UNIX_ACL_USER_OBJ;  cl->c[0].id = 0;
    cl->c[1].tag = UNIX_ACL_GROUP_OBJ; cl->c[1].id = 0;
    cl->c[2].tag = UNIX_ACL_OTHER;     cl->c[2].id = 0;
    cl->c[0].allowed = cl->c[1].allowed = cl->c[2].allowed = 0;
    cl->c[0].decided = cl->c[1].decided = cl->c[2].decided = 0;
}

static struct unix_class *unix_class_find( struct unix_classes *cl, unsigned short tag, unsigned int id )
{
    unsigned int i;

    for (i = 0; i < cl->count; i++)
    {
        if (cl->c[i].tag != tag) continue;
        if (tag != UNIX_ACL_USER && tag != UNIX_ACL_GROUP) return &cl->c[i];
        if (cl->c[i].id == id) return &cl->c[i];
    }
    /* the mask takes one entry of the 64: at most 60 named entries */
    if (cl->count >= UNIX_ACL_MAX_ENTRIES - 1) return NULL;
    cl->c[cl->count].tag = tag;
    cl->c[cl->count].id = id;
    cl->c[cl->count].allowed = cl->c[cl->count].decided = 0;
    return &cl->c[cl->count++];
}

static void unix_class_apply( struct unix_class *c, int deny, unsigned int bits )
{
    if (!deny) c->allowed |= bits & ~c->decided;  /* the first entry that mentions a bit decides it */
    c->decided |= bits;
}

/* one entry of a walk: the classes its SID reaches, and the read and write bits of its mask */
static int unix_walk_ace( struct unix_classes *cl, const struct unix_walk *w, const struct ace *ace )
{
    const struct sid *sid = (const struct sid *)(ace + 1);
    unsigned int bits = file_access_to_mode( ace->mask ) & 6;
    int deny = ace->type == ACCESS_DENIED_ACE_TYPE;
    unsigned int id;
    struct unix_class *c;

    if (ace->type != ACCESS_ALLOWED_ACE_TYPE && !deny) return 1;
    if (equal_sid( sid, &world_sid ))
    {
        /* Everyone reaches the owner, the group and other */
        unix_class_apply( &cl->c[0], deny, bits );
        unix_class_apply( &cl->c[1], deny, bits );
        unix_class_apply( &cl->c[2], deny, bits );
        return 1;
    }
    if (equal_sid( sid, w->owner ) || equal_sid( sid, security_unix_uid_to_sid( w->st->st_uid )) ||
        (w->is_default && equal_sid( sid, &creator_owner_sid )) ||
        (deny && token_sid_present( current->process->token, sid, TRUE )))
        c = &cl->c[0];
    else if (is_unix_id_sid( sid, 2, &id ) && id == w->st->st_gid)
        c = &cl->c[1];
    else if (is_unix_id_sid( sid, 1, &id ) && id != w->st->st_uid)
        c = unix_class_find( cl, UNIX_ACL_USER, id );
    else if (is_unix_id_sid( sid, 2, &id ) && id != w->st->st_gid)
        c = unix_class_find( cl, UNIX_ACL_GROUP, id );
    else
        return 1;  /* SYSTEM, Administrators, Users and the like: none */
    if (!c) return 0;
    unix_class_apply( c, deny, bits );
    return 1;
}

/* A list that does not mention the owner gives it what it gives to the groups the owner is in, as every
 * access check does: XP's Backup makes its folder for Administrators and Backup Operators alone. Only for
 * the user's own files, as the groups are those of its token. */
static void unix_owner_from_groups( struct unix_classes *cl, const struct unix_walk *w, const struct acl *dacl )
{
    struct token *token = current->process->token;
    const struct ace *ace;
    unsigned int i, pass;

    if (w->st->st_uid != getuid()) return;
    for (pass = 0; pass < 2; pass++)
    {
        ace = (const struct ace *)(dacl + 1);
        for (i = 0; i < dacl->count; i++, ace = ace_next( ace ))
        {
            const struct sid *sid = (const struct sid *)(ace + 1);
            int deny = ace->type == ACCESS_DENIED_ACE_TYPE;

            if (ace->type != ACCESS_ALLOWED_ACE_TYPE && !deny) continue;
            if (w->is_default ? !(ace->flags & (OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE))
                              : ace->flags & INHERIT_ONLY_ACE) continue;
            if (!pass)
            {
                if (equal_sid( sid, &world_sid ) || equal_sid( sid, w->owner ) ||
                    equal_sid( sid, security_unix_uid_to_sid( w->st->st_uid )) ||
                    (w->is_default && equal_sid( sid, &creator_owner_sid ))) return;
            }
            else if (token_sid_present( token, sid, deny ))
                unix_class_apply( &cl->c[0], deny, file_access_to_mode( ace->mask ) & 6 );
        }
        if (!pass) cl->c[0].allowed = cl->c[0].decided = 0;
    }
}

/* walks the list of SD for the access ACL (is_default 0) or the entries that objects and folders inherit */
static int unix_walk_dacl( const struct security_descriptor *sd, struct unix_classes *cl, struct unix_walk *w )
{
    int present;
    const struct acl *dacl = sd_get_dacl( sd, &present );
    const struct ace *ace;
    unsigned int i;

    if (!present || !dacl) return 1;  /* no list gives full access: see sd_to_unix_acl */
    ace = (const struct ace *)(dacl + 1);
    for (i = 0; i < dacl->count; i++, ace = ace_next( ace ))
    {
        if (w->is_default)
        {
            if (!(ace->flags & (OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE))) continue;
            w->found = 1;
        }
        else if (ace->flags & INHERIT_ONLY_ACE) continue;
        if (!unix_walk_ace( cl, w, ace )) return 0;
    }
    unix_owner_from_groups( cl, w, dacl );
    return 1;
}

/* the entries of a walk as an ACL: the three base entries, then the named ones */
static void unix_classes_to_acl( const struct unix_classes *cl, const struct stat *st, struct unix_acl *acl )
{
    unsigned int i;
    int is_dir = S_ISDIR( st->st_mode );

    acl->count = cl->count;
    for (i = 0; i < cl->count; i++)
    {
        const struct unix_class *c = &cl->c[i];
        unsigned int perm = c->allowed;
        mode_t exec = i == 0 ? S_IXUSR : i == 1 ? S_IXGRP : i == 2 ? S_IXOTH : S_IXGRP;

        /* a folder's x comes with its r; a file keeps the x that its mode has, and a list never adds one */
        if (perm & 4)
            if (is_dir || (st->st_mode & exec)) perm |= 1;
        acl->entry[i].tag = c->tag;
        acl->entry[i].perm = perm;
        acl->entry[i].id = (c->tag == UNIX_ACL_USER || c->tag == UNIX_ACL_GROUP) ? c->id : UNIX_ACL_NO_ID;
    }
}

int sd_to_unix_acl( const struct security_descriptor *sd, const struct stat *st,
                    struct unix_acl *access, struct unix_acl *def )
{
    struct unix_walk w;
    struct unix_classes cl;
    int present;
    const struct acl *dacl;

    w.owner = sd_get_owner( sd ) ? sd_get_owner( sd ) : token_get_owner( current->process->token );
    w.st = st;
    w.is_default = 0;
    w.found = 0;

    unix_classes_init( &cl );
    dacl = sd_get_dacl( sd, &present );
    if (!present || !dacl)
    {
        /* no list gives full access, as sd_to_mode says */
        cl.c[0].allowed = cl.c[1].allowed = cl.c[2].allowed = 6;
    }
    else if (!unix_walk_dacl( sd, &cl, &w )) return -1;
    unix_classes_to_acl( &cl, st, access );

    if (def)
    {
        if (!S_ISDIR( st->st_mode ))
        {
            def->count = 0;
            return 0;
        }
        w.is_default = 1;
        unix_classes_init( &cl );
        if (!unix_walk_dacl( sd, &cl, &w )) return -1;
        if (w.found) unix_classes_to_acl( &cl, st, def );
        else def->count = 0;
    }
    return 0;
}

static unsigned int perm_rights( unsigned int perm )
{
    unsigned int rights = 0;

    if (perm & 4) rights |= FILE_GENERIC_READ | FILE_GENERIC_EXECUTE;
    if (perm & 2) rights |= FILE_GENERIC_WRITE | DELETE | FILE_DELETE_CHILD;
    return rights;
}

static struct ace *put_ace( struct ace **next, const struct sid *sid, unsigned char type, unsigned char flags,
                            unsigned int mask, unsigned int *count )
{
    struct ace *ace = set_ace( *next, sid, type, flags, mask );

    *next = ace_next( ace );
    (*count)++;
    return ace;
}

/* the list of a file or folder from its POSIX ACL (6.3): the owner as mode_to_sd makes it, the Administrators
 * as 0184 does, the group and each named user or group (each with a deny for what Everyone gives them beyond
 * their own bits), then Everyone with other's bits. A Linux mode does not follow its parent: the control is
 * protected. */
static struct security_descriptor *unix_acl_to_sd( const struct stat *st, const struct unix_acl *acl,
                                                   const struct sid *user, const struct sid *group )
{
    unsigned int buffer[3072];  /* 12 KB: 127 entries of at most 36 bytes */
    struct security_descriptor *sd;
    unsigned int owner = 0, group_bits = 0, other = 0, mask = 7, has_mask = 0, i, count = 0;
    unsigned int named_count = 0;
    struct unix_acl_entry named[UNIX_ACL_MAX_ENTRIES];
    struct sid group_sid, named_sid;
    struct acl *dacl = (struct acl *)buffer;
    struct ace *next, *ace;
    char *end;
    unsigned char flags;
    mode_t eff;
    size_t dacl_size;

    for (i = 0; i < acl->count; i++)
    {
        switch (acl->entry[i].tag)
        {
        case UNIX_ACL_USER_OBJ:  owner = acl->entry[i].perm; break;
        case UNIX_ACL_GROUP_OBJ: group_bits = acl->entry[i].perm; break;
        case UNIX_ACL_OTHER:     other = acl->entry[i].perm; break;
        case UNIX_ACL_MASK:      mask = acl->entry[i].perm; has_mask = 1; break;
        }
    }
    for (i = 0; i < acl->count; i++)
    {
        if (acl->entry[i].tag != UNIX_ACL_USER && acl->entry[i].tag != UNIX_ACL_GROUP) continue;
        named[named_count] = acl->entry[i];
        if (has_mask) named[named_count].perm &= mask;
        named_count++;
    }

    eff = (st->st_mode & S_IFMT) | owner << 6 | group_bits << 3 | other;  /* gives_admins needs the folder type */
    flags = S_ISDIR( st->st_mode ) ? OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE : 0;

    next = (struct ace *)(dacl + 1);
    /* always give FILE_ALL_ACCESS for Local System */
    put_ace( &next, &local_system_sid, ACCESS_ALLOWED_ACE_TYPE, flags, FILE_ALL_ACCESS, &count );
    if (eff & S_IRWXU)
    {
        ace = put_ace( &next, user, ACCESS_ALLOWED_ACE_TYPE, flags, WRITE_DAC | WRITE_OWNER, &count );
        if (eff & S_IRUSR) ace->mask |= FILE_GENERIC_READ | FILE_GENERIC_EXECUTE;
        if (eff & S_IWUSR) ace->mask |= FILE_GENERIC_WRITE | DELETE | FILE_DELETE_CHILD;
    }
    if ((!(eff & S_IRUSR) && (eff & (S_IRGRP|S_IROTH))) ||
        (!(eff & S_IWUSR) && (eff & (S_IWGRP|S_IWOTH))) ||
        (!(eff & S_IXUSR) && (eff & (S_IXGRP|S_IXOTH))))
    {
        /* deny just in case the user is a member of the group */
        ace = put_ace( &next, user, ACCESS_DENIED_ACE_TYPE, flags, 0, &count );
        if (!(eff & S_IRUSR) && (eff & (S_IRGRP|S_IROTH)))
            ace->mask |= FILE_GENERIC_READ | FILE_GENERIC_EXECUTE;
        if (!(eff & S_IWUSR) && (eff & (S_IWGRP|S_IWOTH)))
            ace->mask |= FILE_GENERIC_WRITE | DELETE | FILE_DELETE_CHILD;
        ace->mask &= ~STANDARD_RIGHTS_ALL; /* never deny standard rights */
    }
    if (gives_admins( eff, user ))
    {
        /* exactly the owner's rights: written back, the list gives the same mode as without this entry */
        ace = put_ace( &next, &builtin_admins_sid, ACCESS_ALLOWED_ACE_TYPE, flags, WRITE_DAC | WRITE_OWNER, &count );
        if (eff & S_IRUSR) ace->mask |= FILE_GENERIC_READ | FILE_GENERIC_EXECUTE;
        if (eff & S_IWUSR) ace->mask |= FILE_GENERIC_WRITE | DELETE | FILE_DELETE_CHILD;
    }
    if (group_bits != other)
    {
        unix_id_sid( &group_sid, 2, st->st_gid );
        if (group_bits)
            put_ace( &next, &group_sid, ACCESS_ALLOWED_ACE_TYPE, flags, perm_rights( group_bits ), &count );
        if (other & ~group_bits)
            put_ace( &next, &group_sid, ACCESS_DENIED_ACE_TYPE, flags,
                     perm_rights( other & ~group_bits ) & ~STANDARD_RIGHTS_ALL, &count );
    }
    for (i = 0; i < named_count; i++)
    {
        unix_id_sid( &named_sid, named[i].tag == UNIX_ACL_USER ? 1 : 2, named[i].id );
        if (named[i].perm)
            put_ace( &next, &named_sid, ACCESS_ALLOWED_ACE_TYPE, 0, perm_rights( named[i].perm ), &count );
        if (other & ~named[i].perm)
            put_ace( &next, &named_sid, ACCESS_DENIED_ACE_TYPE, 0,
                     perm_rights( other & ~named[i].perm ) & ~STANDARD_RIGHTS_ALL, &count );
    }
    if (other)
        put_ace( &next, &world_sid, ACCESS_ALLOWED_ACE_TYPE, flags, perm_rights( other ), &count );

    dacl->revision = ACL_REVISION;
    dacl->pad1 = 0;
    dacl->count = count;
    dacl->pad2 = 0;
    end = (char *)next;
    dacl_size = end - (char *)buffer;
    dacl->size = dacl_size;

    sd = mem_alloc( sizeof(*sd) + sid_len( user ) + sid_len( group ) + dacl_size );
    if (!sd) return sd;
    sd->control = SE_DACL_PRESENT | SE_DACL_PROTECTED;
    sd->owner_len = sid_len( user );
    sd->group_len = sid_len( group );
    sd->sacl_len = 0;
    sd->dacl_len = dacl_size;
    {
        char *ptr = mem_append( sd + 1, user, sd->owner_len );
        ptr = mem_append( ptr, group, sd->group_len );
        memcpy( ptr, buffer, dacl_size );
    }
    return sd;
}

static struct security_descriptor *unix_sd( int unix_fd, const struct stat *st )
{
    struct unix_acl acl;
    const struct sid *user = security_unix_uid_to_sid( st->st_uid );
    const struct sid *group = token_get_primary_group( current->process->token );

    if (win4wine_shell() != WIN4WINE_SHELL_XP || read_unix_acl( unix_fd, st, 0, &acl ) == -1)
        return mode_to_sd( st->st_mode, user, group );
    return unix_acl_to_sd( st, &acl, user, group );
}

/* whether an entry of an ACL only lets a user or group pass through: smb-share gives the visitors such an entry on
 * the folders above a share.  Windows lets everyone pass, so XP's lists have nothing to say about it. */
static int only_passes( const struct unix_acl_entry *e )
{
    return (e->tag == UNIX_ACL_USER || e->tag == UNIX_ACL_GROUP) && !(e->perm & 6);
}

/* the entry of ACL for E, or NULL; the rights it gives are in PERM: the mask limits the group's and the named ones */
static const struct unix_acl_entry *find_entry( const struct unix_acl *acl, const struct unix_acl_entry *e,
                                                unsigned int *perm )
{
    const struct unix_acl_entry *found = NULL;
    unsigned int i, mask = 7;
    int named = e->tag == UNIX_ACL_USER || e->tag == UNIX_ACL_GROUP;

    for (i = 0; i < acl->count; i++)
    {
        if (acl->entry[i].tag == UNIX_ACL_MASK) mask = acl->entry[i].perm;
        if (acl->entry[i].tag == e->tag && (!named || acl->entry[i].id == e->id)) found = &acl->entry[i];
    }
    if (found) *perm = (named || e->tag == UNIX_ACL_GROUP_OBJ) ? found->perm & mask : found->perm;
    return found;
}

/* whether every entry of A, other than the mask and those that only let someone pass, is in B with the same rights */
static int acl_within( const struct unix_acl *a, const struct unix_acl *b )
{
    unsigned int i, have, want;

    for (i = 0; i < a->count; i++)
    {
        if (a->entry[i].tag == UNIX_ACL_MASK || only_passes( &a->entry[i] )) continue;
        find_entry( a, &a->entry[i], &want );
        if (!find_entry( b, &a->entry[i], &have ) || have != want) return 0;
    }
    return 1;
}

static int same_unix_acl( const struct unix_acl *a, const struct unix_acl *b )
{
    return acl_within( a, b ) && acl_within( b, a );
}

/* whether the list SD still gives the rights the file has (rule 2 of plans/acl-overhaul.md); with WITH_DEFAULT also
 * what the folder, if it has a default ACL, passes on */
static int list_fits( int unix_fd, const struct stat *st, const struct security_descriptor *sd, int with_default )
{
    struct unix_acl cur, want, cur_def, want_def;
    int is_dir = S_ISDIR( st->st_mode ), has_def = 0;

    if (read_unix_acl( unix_fd, st, 0, &cur ) == -1) return 0;
    if (with_default && is_dir && (has_def = read_unix_acl( unix_fd, st, 1, &cur_def )) == -1) return 0;
    if (sd_to_unix_acl( sd, st, &want, has_def ? &want_def : NULL ) == -1) return 0;
    return same_unix_acl( &cur, &want ) && (!has_def || same_unix_acl( &cur_def, &want_def ));
}

/* what a file or folder inherits from the list of the folder it is in, as advapi32's SetSecurityInfo works it out
 * (0186), so that this list written back is the same list; the owner and group are MODE_SD's. NULL if nothing is
 * passed on. */
static struct security_descriptor *inherited_sd( const struct security_descriptor *parent,
                                                 const struct security_descriptor *mode_sd, int is_dir )
{
    unsigned int buffer[16384];  /* 64 KB: the largest list there is */
    struct acl *list = (struct acl *)buffer;
    struct ace *next = (struct ace *)(list + 1);
    struct security_descriptor *sd;
    const struct acl *dacl;
    const struct ace *ace;
    unsigned int i, count = 0;
    size_t size;
    char *ptr;
    int present;

    if (!(dacl = sd_get_dacl( parent, &present )) || !present) return NULL;
    for (i = 0, ace = ace_first( dacl ); i < dacl->count; i++, ace = ace_next( ace ))
    {
        unsigned char flags = ace->flags;

        if (!is_dir)
        {
            if (!(flags & OBJECT_INHERIT_ACE)) continue;
            flags &= ~(OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE | NO_PROPAGATE_INHERIT_ACE | INHERIT_ONLY_ACE);
        }
        else if (flags & CONTAINER_INHERIT_ACE)
        {
            if (flags & NO_PROPAGATE_INHERIT_ACE)
                flags &= ~(OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE | NO_PROPAGATE_INHERIT_ACE | INHERIT_ONLY_ACE);
            else
                flags &= ~INHERIT_ONLY_ACE;
        }
        else if ((flags & OBJECT_INHERIT_ACE) && !(flags & NO_PROPAGATE_INHERIT_ACE))
            flags |= INHERIT_ONLY_ACE;
        else continue;

        if ((char *)next + ace->size > (char *)buffer + 65535) return NULL;
        memcpy( next, ace, ace->size );
        next->flags = flags | INHERITED_ACE;
        next = (struct ace *)ace_next( next );
        count++;
    }
    if (!count) return NULL;

    size = (char *)next - (char *)buffer;
    list->revision = dacl->revision;
    list->pad1 = 0;
    list->size = size;
    list->count = count;
    list->pad2 = 0;

    if (!(sd = mem_alloc( sizeof(*sd) + mode_sd->owner_len + mode_sd->group_len + size ))) return NULL;
    sd->control = SE_DACL_PRESENT | SE_DACL_AUTO_INHERITED;
    sd->owner_len = mode_sd->owner_len;
    sd->group_len = mode_sd->group_len;
    sd->sacl_len = 0;
    sd->dacl_len = size;
    ptr = mem_append( sd + 1, sd_get_owner( mode_sd ), sd->owner_len );
    ptr = mem_append( ptr, sd_get_group( mode_sd ), sd->group_len );
    memcpy( ptr, buffer, size );
    return sd;
}

/* the folder that a file or folder is in, if its list can pass rights on: one of the same owner on the same file
 * system. NAME is the file's path (a folder needs none). Returns a descriptor to close, or -1. */
static int open_parent( int unix_fd, const struct stat *st, const char *name, struct stat *parent )
{
    int fd = -1, flags = O_RDONLY | O_NONBLOCK;

    if (S_ISDIR( st->st_mode )) fd = openat( unix_fd, "..", flags );
    else if (name)
    {
        const char *slash = strrchr( name, '/' );
        struct stat entry;
        char *path;

        if (!slash || !(path = mem_alloc( slash - name + 2 ))) return -1;
        memcpy( path, name, slash - name + 1 );
        path[slash - name + 1] = 0;
        fd = open( path, flags );
        free( path );
        /* the name may be stale: the folder must hold this very file */
        if (fd != -1 && (fstatat( fd, slash + 1, &entry, AT_SYMLINK_NOFOLLOW ) == -1 ||
                         entry.st_dev != st->st_dev || entry.st_ino != st->st_ino))
        {
            close( fd );
            return -1;
        }
    }
    if (fd == -1) return -1;
    if (fstat( fd, parent ) == -1 || !S_ISDIR( parent->st_mode ) || parent->st_uid != st->st_uid ||
        parent->st_dev != st->st_dev || parent->st_ino == st->st_ino)
    {
        close( fd );
        return -1;
    }
    return fd;
}

#define MAX_INHERIT_DEPTH 32

/* The list a file or folder shows.  In the XP session (rule 2): the stored list if it still gives the rights the
 * file has; else what it inherits from the list its folder shows, if that gives exactly those rights; else the list
 * made from the Linux permissions.  Elsewhere: the stored list, else the list made from the mode. */
static struct security_descriptor *shown_sd_at( int unix_fd, const struct stat *st, const char *name,
                                                unsigned int depth )
{
    struct security_descriptor *mode_sd = unix_sd( unix_fd, st ), *sd, *above;
    struct stat parent_st;
    int new_rules, fd;

    if (!mode_sd) return NULL;
    if ((sd = get_stored_dacl_sd( unix_fd, mode_sd, &new_rules )))
    {
        /* a list stored before the mark was made into a mode by sd_to_mode */
        if (win4wine_shell() != WIN4WINE_SHELL_XP ||
            (new_rules ? list_fits( unix_fd, st, sd, 0 )
                       : (sd_to_mode( sd, sd_get_owner( sd ) ) & 0777) == (st->st_mode & 0777)))
        {
            free( mode_sd );
            return sd;
        }
        free( sd );
    }
    if (win4wine_shell() != WIN4WINE_SHELL_XP || depth >= MAX_INHERIT_DEPTH) return mode_sd;
    if ((fd = open_parent( unix_fd, st, name, &parent_st )) == -1) return mode_sd;
    above = shown_sd_at( fd, &parent_st, NULL, depth + 1 );
    close( fd );
    if (!above) return mode_sd;
    sd = inherited_sd( above, mode_sd, S_ISDIR( st->st_mode ) );
    free( above );
    if (sd && list_fits( unix_fd, st, sd, 1 ))
    {
        free( mode_sd );
        return sd;
    }
    free( sd );
    return mode_sd;
}

struct security_descriptor *shown_sd( int unix_fd, const struct stat *st, const char *name )
{
    return shown_sd_at( unix_fd, st, name, 0 );
}

/* the rights in the list of the home folder (0185) may not exceed the current entries' (never more) */
static int gives_more( const struct unix_acl *cur, const struct unix_acl *new )
{
    unsigned int i, j;

    for (i = 0; i < new->count; i++)
    {
        const struct unix_acl_entry *e = &new->entry[i];
        unsigned int have = 0;

        if (e->tag == UNIX_ACL_USER_OBJ || e->tag == UNIX_ACL_MASK) continue;
        for (j = 0; j < cur->count; j++)
        {
            int named = e->tag == UNIX_ACL_USER || e->tag == UNIX_ACL_GROUP;

            if (cur->entry[j].tag == e->tag && (!named || cur->entry[j].id == e->id))
                have = cur->entry[j].perm;
        }
        if (e->perm & ~have & 7) return 1;
    }
    return 0;
}

/* the list is stored, then the POSIX ACLs are written (6.5 steps 5 to 7) */
static int apply_unix_sd( int unix_fd, const struct stat *st, const struct security_descriptor *sd, int protect,
                          const struct unix_acl *access, const struct unix_acl *def )
{
    int is_dir = S_ISDIR( st->st_mode );
    unsigned int control = (sd->control & SE_DACL_AUTO_INHERITED) | (protect ? SE_DACL_PROTECTED : 0);

    /* the stored list is written by the owner, so the mode gets S_IWUSR for the moment */
    if (!(st->st_mode & S_IWUSR) && fchmod( unix_fd, st->st_mode | S_IWUSR ) == -1)
    {
        file_set_error();
        return 0;
    }
    /* a list too big for the attribute must not stay as the one that is shown */
    if (!store_dacl_control( unix_fd, sd, control )) remove_stored_dacl( unix_fd );

    if (write_unix_acl( unix_fd, st, 0, access ) == -1 ||
        (is_dir && write_unix_acl( unix_fd, st, 1, def ) == -1))
    {
        fchmod( unix_fd, st->st_mode );
        file_set_error();
        return 0;
    }
    return 1;
}

/* whether two lists have the same entries; the space a list may have after them does not count */
static int same_entries( const struct acl *a, const struct acl *b )
{
    const struct ace *x, *y;
    unsigned int i;

    if (a->count != b->count) return 0;
    for (i = 0, x = ace_first( a ), y = ace_first( b ); i < a->count; i++, x = ace_next( x ), y = ace_next( y ))
        if (x->size != y->size || memcmp( x, y, x->size )) return 0;
    return 1;
}

static int set_mapped_unix_sd( int unix_fd, const struct stat *st, const char *name,
                               const struct security_descriptor *sd, unsigned int set_info )
{
    struct security_descriptor *now;
    struct unix_acl access, def;
    const struct acl *a, *b;
    int protect, same, present_a, present_b;

    now = shown_sd( unix_fd, st, name );
    if (!now)
    {
        set_error( STATUS_NO_MEMORY );
        return 0;
    }

    if (set_info & PROTECTED_DACL_SECURITY_INFORMATION) protect = 1;
    else if (set_info & UNPROTECTED_DACL_SECURITY_INFORMATION) protect = 0;
    else if (sd->control & SE_DACL_PROTECTED) protect = 1;
    else protect = !!(now->control & SE_DACL_PROTECTED);

    /* the list the object has now, with the same protection: nothing changes */
    a = sd_get_dacl( sd, &present_a );
    b = sd_get_dacl( now, &present_b );
    same = protect == !!(now->control & SE_DACL_PROTECTED) && present_a == present_b && a && b &&
           same_entries( a, b );
    free( now );
    if (same) return 1;

    if (sd_to_unix_acl( sd, st, &access, S_ISDIR( st->st_mode ) ? &def : NULL ) == -1)
    {
        set_error( STATUS_NOT_SUPPORTED );
        return 0;
    }
    if (opens_home( st ))
    {
        struct unix_acl cur;

        if (read_unix_acl( unix_fd, st, 0, &cur ) == -1 || gives_more( &cur, &access ))
        {
            set_error( STATUS_ACCESS_DENIED );
            return 0;
        }
    }
    return apply_unix_sd( unix_fd, st, sd, protect, &access, S_ISDIR( st->st_mode ) ? &def : NULL );
}

/* in the XP session, a list set on a file or folder: its POSIX ACLs and stored list (6.5) */
int set_unix_sd( int unix_fd, const struct stat *st, const char *name, const struct security_descriptor *sd,
                 unsigned int set_info )
{
    struct security_descriptor *mapped = map_generic_rights( sd );
    int ret;

    if (!mapped) return 0;
    ret = set_mapped_unix_sd( unix_fd, st, name, mapped, set_info );
    free( mapped );
    return ret;
}

/* In the XP shell session the user's home folder is never opened to others: XP's Sharing tab gives Everyone rights
 * even when the share is refused, and sshd takes no keys from a home folder that its group may write to. */
static int opens_home( const struct stat *st )
{
    const struct passwd *pwd;
    struct stat home;

    if (win4wine_shell() != WIN4WINE_SHELL_XP) return 0;
    return (pwd = getpwuid( getuid() )) && !stat( pwd->pw_dir, &home ) &&
           home.st_dev == st->st_dev && home.st_ino == st->st_ino;
}

static struct security_descriptor *file_get_sd( struct object *obj )
{
    struct file *file = (struct file *)obj;
    struct stat st;
    int unix_fd;
    struct security_descriptor *sd;

    assert( obj->ops == &file_ops );

    unix_fd = get_file_unix_fd( file );

    if (unix_fd == -1 || fstat( unix_fd, &st ) == -1)
        return obj->sd;

    /* mode and uid the same? if so, no need to re-generate security descriptor (not in the XP session:
     * its POSIX ACL may have changed, W17) */
    if (obj->sd && win4wine_shell() != WIN4WINE_SHELL_XP &&
        (st.st_mode & (S_IRWXU|S_IRWXO)) == (file->mode & (S_IRWXU|S_IRWXO)) &&
        (st.st_uid == file->uid))
        return obj->sd;

    sd = shown_sd( unix_fd, &st, get_fd_unix_name( file->fd ) );
    if (!sd) return obj->sd;

    file->mode = st.st_mode;
    file->uid = st.st_uid;
    free( obj->sd );
    obj->sd = sd;
    return sd;
}

static mode_t file_access_to_mode( unsigned int access )
{
    mode_t mode = 0;

    access = map_access( access, &file_type.mapping );
    if (access & FILE_READ_DATA)  mode |= 4;
    if (access & (FILE_WRITE_DATA|FILE_APPEND_DATA)) mode |= 2;
    if (access & FILE_EXECUTE)    mode |= 1;
    return mode;
}

mode_t sd_to_mode( const struct security_descriptor *sd, const struct sid *owner )
{
    mode_t new_mode = 0;
    mode_t bits_to_set = ~0;
    mode_t mode;
    int present;
    const struct acl *dacl = sd_get_dacl( sd, &present );

    if (present && dacl)
    {
        const struct ace *ace = (const struct ace *)(dacl + 1);
        unsigned int i;

        for (i = 0; i < dacl->count; i++, ace = ace_next( ace ))
        {
            const struct sid *sid = (const struct sid *)(ace + 1);

            if (ace->flags & INHERIT_ONLY_ACE) continue;

            mode = file_access_to_mode( ace->mask );
            switch (ace->type)
            {
                case ACCESS_DENIED_ACE_TYPE:
                    if (equal_sid( sid, &world_sid ))
                    {
                        bits_to_set &= ~((mode << 6) | (mode << 3) | mode); /* all */
                    }
                    else if (token_sid_present( current->process->token, owner, TRUE ) &&
                             token_sid_present( current->process->token, sid, TRUE ))
                    {
                        bits_to_set &= ~((mode << 6) | (mode << 3));  /* user + group */
                    }
                    else if (equal_sid( sid, owner ))
                    {
                        bits_to_set &= ~(mode << 6);  /* user only */
                    }
                    break;
                case ACCESS_ALLOWED_ACE_TYPE:
                    if (equal_sid( sid, &world_sid ))
                    {
                        mode = (mode << 6) | (mode << 3) | mode;  /* all */
                        new_mode |= mode & bits_to_set;
                        bits_to_set &= ~mode;
                    }
                    else if (token_sid_present( current->process->token, owner, FALSE ) &&
                             token_sid_present( current->process->token, sid, FALSE ))
                    {
                        mode = (mode << 6) | (mode << 3);  /* user + group */
                        new_mode |= mode & bits_to_set;
                        bits_to_set &= ~mode;
                    }
                    else if (equal_sid( sid, owner ))
                    {
                        mode = (mode << 6);  /* user only */
                        new_mode |= mode & bits_to_set;
                        bits_to_set &= ~mode;
                    }
                    break;
            }
        }
    }
    else
        /* no ACL means full access rights to anyone */
        new_mode = S_IRWXU | S_IRWXG | S_IRWXO;

    return new_mode;
}

static int file_set_sd( struct object *obj, const struct security_descriptor *sd,
                        unsigned int set_info )
{
    struct file *file = (struct file *)obj;
    const struct sid *owner;
    struct stat st;
    mode_t mode;
    int unix_fd;

    assert( obj->ops == &file_ops );

    unix_fd = get_file_unix_fd( file );

    if (unix_fd == -1 || fstat( unix_fd, &st ) == -1) return 1;

    if (set_info & OWNER_SECURITY_INFORMATION)
    {
        owner = sd_get_owner( sd );
        if (!owner)
        {
            set_error( STATUS_INVALID_SECURITY_DESCR );
            return 0;
        }
        if (!obj->sd || !equal_sid( owner, sd_get_owner( obj->sd ) ))
        {
            /* FIXME: get Unix uid and call fchown */
        }
    }
    else if (obj->sd)
        owner = sd_get_owner( obj->sd );
    else
        owner = token_get_owner( current->process->token );

    /* group and sacl not supported */

    if ((set_info & DACL_SECURITY_INFORMATION) && win4wine_shell() == WIN4WINE_SHELL_XP)
    {
        if (!set_unix_sd( unix_fd, &st, get_fd_unix_name( file->fd ), sd, set_info )) return 0;
        free( obj->sd );
        obj->sd = NULL;
    }
    else if (set_info & DACL_SECURITY_INFORMATION)
    {
        /* keep the bits that we don't map to access rights in the ACL */
        mode = st.st_mode & (S_ISUID|S_ISGID|S_ISVTX);
        mode |= sd_to_mode( sd, owner );

        if (((st.st_mode ^ mode) & (S_IRWXU|S_IRWXG|S_IRWXO)) && fchmod( unix_fd, mode ) == -1)
        {
            file_set_error();
            return 0;
        }
        if (store_dacl( unix_fd, sd ))
        {
            free( obj->sd );
            obj->sd = NULL;
        }
    }
    return 1;
}

static struct object *file_lookup_name( struct object *obj, struct unicode_str *name,
                                        unsigned int attr, struct object *root )
{
    if (!name || !name->len) return NULL;  /* open the file itself */

    set_error( STATUS_OBJECT_PATH_NOT_FOUND );
    return NULL;
}

static struct object *file_open_file( struct object *obj, unsigned int access,
                                      unsigned int sharing, unsigned int options )
{
    struct file *file = (struct file *)obj;
    struct object *new_file = NULL;
    char *unix_name;

    assert( obj->ops == &file_ops );

    if ((unix_name = dup_fd_name( file->fd, "" )))
    {
        new_file = create_file( NULL, unix_name, strlen(unix_name), get_nt_name(file->fd), access,
                                sharing, FILE_OPEN, options, 0, NULL );
        free( unix_name );
    }
    else set_error( STATUS_OBJECT_TYPE_MISMATCH );
    return new_file;
}

static struct list *file_get_kernel_obj_list( struct object *obj )
{
    struct file *file = (struct file *)obj;
    return &file->kernel_object;
}

static void file_destroy( struct object *obj )
{
    struct file *file = (struct file *)obj;
    assert( obj->ops == &file_ops );

    if (file->fd) release_object( file->fd );
}

/* set the last error depending on errno */
void file_set_error(void)
{
    switch (errno)
    {
    case ETXTBSY:
    case EAGAIN:    set_error( STATUS_SHARING_VIOLATION ); break;
    case EBADF:     set_error( STATUS_INVALID_HANDLE ); break;
    case ENOSPC:    set_error( STATUS_DISK_FULL ); break;
    case EACCES:
    case ESRCH:
    case EROFS:
    case EPERM:     set_error( STATUS_ACCESS_DENIED ); break;
    case EBUSY:     set_error( STATUS_FILE_LOCK_CONFLICT ); break;
    case ENOENT:    set_error( STATUS_NO_SUCH_FILE ); break;
    case EISDIR:    set_error( STATUS_FILE_IS_A_DIRECTORY ); break;
    case ENFILE:
    case EMFILE:    set_error( STATUS_TOO_MANY_OPENED_FILES ); break;
    case EEXIST:    set_error( STATUS_OBJECT_NAME_COLLISION ); break;
    case EINVAL:    set_error( STATUS_INVALID_PARAMETER ); break;
    case ESPIPE:    set_error( STATUS_ILLEGAL_FUNCTION ); break;
    case ENOTEMPTY: set_error( STATUS_DIRECTORY_NOT_EMPTY ); break;
    case EIO:       set_error( STATUS_ACCESS_VIOLATION ); break;
    case ENOTDIR:   set_error( STATUS_NOT_A_DIRECTORY ); break;
    case EFBIG:     set_error( STATUS_SECTION_TOO_BIG ); break;
    case ENODEV:    set_error( STATUS_NO_SUCH_DEVICE ); break;
    case ENXIO:     set_error( STATUS_NO_SUCH_DEVICE ); break;
    case EXDEV:     set_error( STATUS_NOT_SAME_DEVICE ); break;
    case ELOOP:     set_error( STATUS_REPARSE_POINT_NOT_RESOLVED ); break;
#ifdef EOVERFLOW
    case EOVERFLOW: set_error( STATUS_INVALID_PARAMETER ); break;
#endif
    default:
        perror("wineserver: file_set_error() can't map error");
        set_error( STATUS_UNSUCCESSFUL );
        break;
    }
}

struct file *get_file_obj( struct process *process, obj_handle_t handle, unsigned int access )
{
    return (struct file *)get_handle_obj( process, handle, access, &file_ops );
}

int get_file_unix_fd( struct file *file )
{
    return get_unix_fd( file->fd );
}

/* create a file */
DECL_HANDLER(create_file)
{
    struct object *file;
    struct fd *root_fd = NULL;
    struct object_params params;
    const char *name;
    data_size_t name_len;

    if (!get_req_object_attributes( &params )) return;
    if (params.root) release_object( params.root );

    if (req->create < 0 || req->create > FILE_MAXIMUM_DISPOSITION)
    {
        set_error( STATUS_INVALID_PARAMETER );
        return;
    }

    if (params.objattr->rootdir)
    {
        struct dir *root;

        if (!(root = get_dir_obj( current->process, params.objattr->rootdir, 0 ))) return;
        root_fd = get_obj_fd( (struct object *)root );
        release_object( root );
        if (!root_fd) return;
    }

    name = get_req_data_after_objattr( &params, &name_len );

    reply->handle = 0;
    if ((file = create_file( root_fd, name, name_len, params.name, req->access, req->sharing,
                             req->create, req->options, req->attrs, params.sd )))
    {
        reply->handle = alloc_handle( current->process, file, req->access, params.attr );
        release_object( file );
    }
    if (root_fd) release_object( root_fd );
}

/* allocate a file handle for a Unix fd */
DECL_HANDLER(alloc_file_handle)
{
    struct file *file;
    int fd;

    reply->handle = 0;
    if ((fd = thread_get_inflight_fd( current, req->fd )) == -1)
    {
        set_error( STATUS_INVALID_HANDLE );
        return;
    }
    if ((file = create_file_for_fd( fd, req->access, FILE_SHARE_READ | FILE_SHARE_WRITE )))
    {
        reply->handle = alloc_handle( current->process, file, req->access, req->attributes );
        release_object( file );
    }
}

/* lock a region of a file */
DECL_HANDLER(lock_file)
{
    struct file *file;

    if ((file = get_file_obj( current->process, req->handle, 0 )))
    {
        reply->handle = lock_fd( file->fd, req->offset, req->count, req->shared, req->wait );
        reply->overlapped = is_fd_overlapped( file->fd );
        release_object( file );
    }
}

/* unlock a region of a file */
DECL_HANDLER(unlock_file)
{
    struct file *file;

    if ((file = get_file_obj( current->process, req->handle, 0 )))
    {
        unlock_fd( file->fd, req->offset, req->count );
        release_object( file );
    }
}
