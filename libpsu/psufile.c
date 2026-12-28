/*
 * Copyright (c) 2026, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer, December 2026
 *
 * File stamps, used to tell whether a file has changed since it was
 * last read.
 */

#include <sys/types.h>
#include <sys/stat.h>
#include <errno.h>
#include <string.h>

#include "slaxconfig.h"
#include <libpsu/psucommon.h>
#include <libpsu/psufile.h>

/* Fill '*stampp' from 'stp' */
static void
psu_file_stamp_fill (psu_file_stamp_t *stampp, const struct stat *stp)
{
    memset(stampp, 0, sizeof(*stampp));
    stampp->pfs_kind = PSU_FILE_STAMP_FILE;
    stampp->pfs_dev = (uint64_t) stp->st_dev;
    stampp->pfs_ino = (uint64_t) stp->st_ino;
    stampp->pfs_size = (int64_t) stp->st_size;
#if defined(HAVE_STRUCT_STAT_ST_MTIM)
    stampp->pfs_sec = (int64_t) stp->st_mtim.tv_sec;
    stampp->pfs_nsec = stp->st_mtim.tv_nsec;
#elif defined(HAVE_STRUCT_STAT_ST_MTIMESPEC)
    stampp->pfs_sec = (int64_t) stp->st_mtimespec.tv_sec;
    stampp->pfs_nsec = stp->st_mtimespec.tv_nsec;
#else /* HAVE_STRUCT_STAT_ST_MTIMESPEC */
    stampp->pfs_sec = (int64_t) stp->st_mtime;
#endif /* HAVE_STRUCT_STAT_ST_MTIM */
}

/* Make '*stampp' an error stamp for 'err' */
static void
psu_file_stamp_error (psu_file_stamp_t *stampp, int err)
{
    memset(stampp, 0, sizeof(*stampp));
    stampp->pfs_kind = PSU_FILE_STAMP_ERROR;
    stampp->pfs_errno = err;
}

void
psu_file_stamp_path (const char *path, psu_file_stamp_t *stampp)
{
    struct stat st;

    if (stat(path, &st) < 0)
	psu_file_stamp_error(stampp, errno);
    else
	psu_file_stamp_fill(stampp, &st);
}

void
psu_file_stamp_fd (int fd, psu_file_stamp_t *stampp)
{
    struct stat st;

    if (fstat(fd, &st) < 0)
	psu_file_stamp_error(stampp, errno);
    else
	psu_file_stamp_fill(stampp, &st);
}

int
psu_file_stamp_equal (const psu_file_stamp_t *ap, const psu_file_stamp_t *bp)
{
    if (ap->pfs_kind != bp->pfs_kind)
	return FALSE;
    if (ap->pfs_kind == PSU_FILE_STAMP_ERROR)
	return ap->pfs_errno == bp->pfs_errno;
    if (ap->pfs_kind == PSU_FILE_STAMP_NONE)
	return TRUE;

    return ap->pfs_dev == bp->pfs_dev && ap->pfs_ino == bp->pfs_ino
	&& ap->pfs_size == bp->pfs_size && ap->pfs_sec == bp->pfs_sec
	&& ap->pfs_nsec == bp->pfs_nsec;
}
