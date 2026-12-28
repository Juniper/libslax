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
 * libyangc: YANG compiler and NETCONF validator.  See
 * build/plans/yangc.rst.
 */

#ifndef LIBSLAX_YANGC_H
#define LIBSLAX_YANGC_H

struct yc_db_s;
typedef struct yc_db_s yc_db_t;	/* The schema db (opaque) */

/*
 * Return the library's version string.
 */
const char *
yc_version (void);

#endif /* LIBSLAX_YANGC_H */
