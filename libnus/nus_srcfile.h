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
 * Script source locations.  The workspace keeps a table of the
 * script files (main stylesheet, includes, imports) in nw_srcfiles,
 * so a location names its file with a 16-bit index and fits in
 * eight bytes.  Locations are recorded when a script is compiled,
 * for run-time error reports.
 */

#ifndef LIBSLAX_NUS_SRCFILE_H
#define LIBSLAX_NUS_SRCFILE_H

#include <stdint.h>
#include <libnus/nus_node.h>

#include "gen/nus_srcfile_id_gen.h"

/* One script file, in the workspace's nw_srcfiles table */
typedef struct nus_srcfile_s {
    nus_name_id_t nsf_path;	/* Namepool atom of the file's path */
} nus_srcfile_t;

#define NUS_SRCFILE_MAX	0xffff	/* Max atoms, so an id fits nsl_file */

/*
 * A place in a script.  The column is where the attribute value an
 * expression came from starts, or 0 when only the element's line is
 * known.  Zero in any field means unknown.
 */
typedef struct nus_srcloc_s {
    uint16_t nsl_file;		/* nw_srcfiles atom; 0 = unknown */
    uint16_t nsl_col;		/* Column, from 1; 0 = unknown */
    uint32_t nsl_line;		/* Line, from 1; 0 = unknown */
} nus_srcloc_t;

#endif /* LIBSLAX_NUS_SRCFILE_H */
