/******************************************************************************
 * winspool internal include file
 *
 *
 * Copyright 2005  Huw Davies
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

#include <windef.h>
#include <winuser.h>
#include <winternl.h>

extern HINSTANCE WINSPOOL_hInstance;

extern PRINTPROVIDOR * backend;
extern BOOL load_backend(void);

extern void WINSPOOL_LoadSystemPrinters(void);
extern void WINSPOOL_InitSystemPrinters(void);

#define IDS_CAPTION       10
#define IDS_FILE_EXISTS   11
#define IDS_CANNOT_OPEN   12

#define FILENAME_DIALOG  100
#define EDITBOX 201

#define DEVICE_SETTINGS_DIALOG 101

struct printer_info
{
    WCHAR *name;
    WCHAR *comment;
    WCHAR *location;
    BOOL is_default;
    unsigned int state; /* IPP's printer-state: 3 idle, 4 printing, 5 stopped; 0 if unknown */
};

struct enum_printers_params
{
    struct printer_info *printers;
    unsigned int *size;
    unsigned int *num;
};

/* One of CUPS's active jobs.  The sizes are the same in both versions of the Unix call: the time is
 * two halves, the strings are behind the array of jobs. */
struct job_info
{
    unsigned int id;
    unsigned int state;    /* IPP's job-state: 3 pending, 4 held, 5 processing */
    unsigned int size;     /* in KB */
    int priority;
    unsigned int created_low;  /* seconds since 1970 */
    unsigned int created_high;
    WCHAR *queue;
    WCHAR *title;
    WCHAR *user;
};

struct enum_jobs_params
{
    const WCHAR *queue; /* NULL for the jobs of all queues */
    struct job_info *jobs;
    unsigned int *size;
    unsigned int *num;
};

struct get_default_page_size_params
{
    WCHAR *name;
    unsigned int *name_size;
};

struct get_ppd_params
{
    const WCHAR *printer; /* set to NULL to unlink */
    const WCHAR *ppd;
};

/* A hash of the queues of the CUPS server and of the user's default, without a look for others in
 * the network, which takes libcups a second */
struct get_local_hash_params
{
    unsigned int *hash; /* two halves */
};

/* The changes that XP may make in CUPS (cups_request) */
enum cups_op
{
    CUPS_OP_PAUSE = 1,
    CUPS_OP_RESUME,
    CUPS_OP_PURGE,
    CUPS_OP_SET_DEFAULT,
    CUPS_OP_DELETE,
    CUPS_OP_HOLD_JOB,
    CUPS_OP_RELEASE_JOB,
    CUPS_OP_CANCEL_JOB,
};

struct cups_request_params
{
    const WCHAR *queue;
    unsigned int op;   /* enum cups_op */
    unsigned int job;  /* CUPS's number, for the job operations */
};

#define UNIX_CALL( func, params ) WINE_UNIX_CALL( unix_ ## func, params )

enum cups_funcs
{
    unix_process_attach,
    unix_enum_printers,
    unix_get_default_page_size,
    unix_get_ppd,
    unix_enum_jobs,
    unix_cups_request,
    unix_get_local_hash,
    unix_funcs_count,
};
