/*
 * Copyright (c) 2026, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer, December 2026
 */

/**
 * A stamp recording a file's identity and modification state, so a
 * caller can tell whether a file has changed since it was last read.
 */

#ifndef LIBPSU_PSUFILE_H
#define LIBPSU_PSUFILE_H

#include <stdint.h>

#include <libpsu/psucommon.h>

/*
 * A stamp's kind.  _NONE is the zero value, so a zeroed stamp means
 * "never checked" without any initialization.
 */
#define PSU_FILE_STAMP_NONE  0	/* Never checked */
#define PSU_FILE_STAMP_FILE  1	/* A file, as stat'd */
#define PSU_FILE_STAMP_ERROR 2	/* Couldn't be stat'd or opened */

typedef struct psu_file_stamp_s {
    uint8_t pfs_kind;		/* PSU_FILE_STAMP_* */
    int pfs_errno;		/* Why it couldn't be stat'd (_ERROR) */
    uint64_t pfs_dev;		/* st_dev */
    uint64_t pfs_ino;		/* st_ino; a rename-over is a new file */
    int64_t pfs_size;		/* st_size */
    int64_t pfs_sec;		/* st_mtime */
    long pfs_nsec;		/* Its nanoseconds, when known */
} psu_file_stamp_t;

/**
 * Fill '*stampp' by stat'ing 'path'.  A failure fills an _ERROR
 * stamp with the errno, rather than returning one.
 *
 * @param[in] path Path to stat
 * @param[out] stampp Stamp to fill
 */
void psu_file_stamp_path (const char *path, psu_file_stamp_t *stampp);

/**
 * Fill '*stampp' by fstat'ing 'fd'.  A failure fills an _ERROR stamp
 * with the errno, rather than returning one.
 *
 * @param[in] fd Open file descriptor to fstat
 * @param[out] stampp Stamp to fill
 */
void psu_file_stamp_fd (int fd, psu_file_stamp_t *stampp);

/**
 * Return TRUE if two stamps describe the same file state.
 *
 * @param[in] ap First stamp
 * @param[in] bp Second stamp
 * @return TRUE if the stamps are equal
 */
int psu_file_stamp_equal (const psu_file_stamp_t *ap,
			   const psu_file_stamp_t *bp);

#endif /* LIBPSU_PSUFILE_H */
