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
 * The yangc command line.  Phase 0 only checks the options and that
 * each input file can be read; the compiler and validator come in
 * later phases.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "yangc.h"

static void
yangc_usage (void)
{
    fprintf(stderr,
	    "usage: yangc [-p path] [-F module:feat,...] [-o file.ydb] "
	    "file.yang ...\n"
	    "       yangc validate -s file.ydb [options] file.xml ...\n");
}

/* Check that a file can be read */
static int
yangc_check_file (const char *name)
{
    FILE *fp = fopen(name, "r");
    if (fp == NULL) {
	fprintf(stderr, "yangc: cannot open '%s'\n", name);
	return -1;
    }

    fclose(fp);
    return 0;
}

int
main (int argc, char **argv)
{
    int opt;
    int rc = 0;
    int validate = 0;

    if (argc > 1 && strcmp(argv[1], "validate") == 0) {
	validate = 1;
	argc -= 1;
	argv += 1;
    }

    while ((opt = getopt(argc, argv, "F:o:p:s:V")) != -1) {
	switch (opt) {
	case 'F':		/* Feature selection (later phase) */
	case 'o':		/* Output db (later phase) */
	case 'p':		/* Module search path (later phase) */
	case 's':		/* Schema db for validate (later phase) */
	    break;

	case 'V':
	    printf("yangc %s\n", yc_version());
	    return 0;

	default:
	    yangc_usage();
	    return 1;
	}
    }

    if (optind >= argc) {
	yangc_usage();
	return 1;
    }

    for ( ; optind < argc; optind++)
	if (yangc_check_file(argv[optind]) < 0)
	    rc = 1;

    (void) validate;
    return rc;
}
