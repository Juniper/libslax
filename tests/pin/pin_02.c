/*
 * $Id$
 *
 * Copyright (c) 2016, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer (phil@) June 2016
 */

#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include <err.h>
#include <sys/types.h>
#include <assert.h>
#include <ctype.h>
#include <limits.h>

#include <libpsu/psulog.h>
#include <parrotdb/pacommon.h>
#include <parrotdb/paconfig.h>
#include <parrotdb/pammap.h>
#include <parrotdb/pafixed.h>
#include <parrotdb/paarb.h>
#include <parrotdb/paistr.h>
#include <parrotdb/papat.h>
#include <parrotdb/pabitmap.h>
#include <libnus/nus_common.h>
#include <libnus/nus_source.h>
#include <libpin/pin_rules.h>
#include <libnus/nus_tree.h>
#include <libnus/nus_workspace.h>
#include <libpin/pin_parse.h>
#include <libnus/nus_nodeset.h>
#include "pin_test.h"

typedef struct test_data_s {
    nus_workspace_t *td_workp;
    nus_nodeset_t *td_nsp;
} test_data_t;

static int
test_node_set (pin_parse_t *parsep UNUSED, nus_node_type_t type,
	       nus_node_id_t node_atom, nus_node_t *nodep UNUSED,
	       const char *data UNUSED, void *opaque)
{
    test_data_t *tdp = opaque;

    if (type == NUS_TYPE_OPEN) {
	nus_nodeset_add(tdp->td_nsp,
		       pa_fixed_atom_of(nus_node_id_atom_of(node_atom)));
	nus_nodeset_dump(tdp->td_nsp);
    }

    return 0;
}

int
main (int argc, char **argv)
{
    const char *opt_filename = NULL;
    const char *opt_database = NULL;
    const char *opt_config = NULL;
    int opt_quiet = 0;
    int opt_dump = 0;
    int opt_unescape UNUSED = 0;
    int opt_clean = 1;
    nus_source_flags_t flags = 0;

    for (argc = 1; argv[argc]; argc++) {
	if (strcmp(argv[argc], "file") == 0
	    || strcmp(argv[argc], "input") == 0) {
	    if (argv[argc + 1])
		opt_filename = argv[++argc];
	} else if (strcmp(argv[argc], "config") == 0) {
	    if (argv[argc + 1])
		opt_config = argv[++argc];
	} else if (strcmp(argv[argc], "database") == 0) {
	    if (argv[argc + 1])
		opt_database = argv[++argc];
	} else if (strcmp(argv[argc], "dump") == 0) {
	    opt_dump = 1;
	} else if (strcmp(argv[argc], "quiet") == 0) {
	    opt_quiet = 1;
	} else if (strcmp(argv[argc], "clean") == 0) {
	    opt_clean = 1;
	} else if (strcmp(argv[argc], "no-clean") == 0) {
	    opt_clean = 0;
	} else if (strcmp(argv[argc], "unescape") == 0) {
	    opt_unescape = 1;
	} else if (strcmp(argv[argc], "line") == 0) {
	    flags |= NPSF_LINE_NO;
	} else if (strcmp(argv[argc], "trim") == 0) {
	    flags |= NPSF_TRIM_WS;
	} else if (strcmp(argv[argc], "ignore") == 0) {
	    flags |= NPSF_IGNORE_WS;
	} else if (strcmp(argv[argc], "ignore-comments") == 0) {
	    flags |= NPSF_IGNORE_COMMENTS;
	} else if (strcmp(argv[argc], "ignore-dtd") == 0) {
	    flags |= NPSF_IGNORE_DTD;
	}
    }

    if (!opt_quiet)
	psu_log_enable(TRUE);

    if (opt_database == NULL)
        opt_database = pin_test_tmp_file("pin02", "db");

    if (opt_clean)
	unlink(opt_database);

    assert (opt_database != NULL && opt_filename != NULL);

    if (opt_config)
	pa_config_read(opt_config);

    pa_mmap_t *pmp = pa_mmap_open(opt_database, "xi02", 0, 0644);
    assert(pmp);

    nus_workspace_t *workp = nus_workspace_open(pmp, "test");
    assert(workp);

    pin_parse_t *parsep = pin_parse_open(pmp, workp, "test",
				       opt_filename, flags);
    assert(parsep);

    pin_parse(parsep);

    if (opt_dump) {
	if (!opt_quiet)
	    slaxLogEnable(1);
	pin_parse_dump(parsep);
	pin_parse_emit_xml(parsep, stdout);
    }

    /* Test nodesets */
    nus_nodeset_t *nsp = nus_nodeset_alloc(workp, NUS_NSTYPE_NORMAL, 0);
    if (nsp) {
	test_data_t test_data = { workp, nsp };
	pin_parse_emit(parsep, test_node_set, &test_data);
	nus_nodeset_dump(nsp);
	nus_nodeset_free(nsp);
    }

    pin_parse_destroy(parsep);

    return 0;
}
