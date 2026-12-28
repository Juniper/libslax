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
 * The yangc command line.  For now it parses each YANG file and
 * reports syntax problems; --dump-stmts prints the statement tree.
 * The compiler and validator come later.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <getopt.h>

#include "slaxconfig.h"
#include "yc_int.h"

static void
yangc_usage (void)
{
    fprintf(stderr,
            "usage: yangc [-p path] [-F module:feat,...] [-o file.ydb] "
            "[--dump-stmts] [--ietf-order] [--parse-only] file.yang ...\n"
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

/* Parse each file into the db; return the number of files with errors */
static int
yangc_compile (const char *outfile, int dump_stmts, unsigned gflags,
               int parse_only, int argc, char **argv)
{
    int failures = 0;
    int i;

    yc_db_t *dbp = yc_db_open(outfile);
    if (dbp == NULL) {
        fprintf(stderr, "yangc: cannot open schema db '%s'\n",
                outfile ?: "(anonymous)");
        return 1;
    }

    for (i = 0; i < argc; i++) {
        yc_diag_t diag;

        yc_diag_init(&diag, argv[i]);
        yc_stmt_id_t root = yc_parse_file(dbp, argv[i], &diag);

        if (!parse_only && diag.ydg_errors == 0)
            yc_grammar_check(dbp, root, gflags, &diag);

        yc_diag_flush(&diag, stderr);
        if (diag.ydg_errors)
            failures += 1;
        else if (dump_stmts && !yc_stmt_id_is_null(root))
            yc_stmt_dump(dbp, root, stdout);

        yc_diag_clean(&diag);
    }

    yc_db_close(dbp);
    return failures;
}

int
main (int argc, char **argv)
{
    static struct option long_opts[] = {
        { "dump-stmts", no_argument, NULL, 'D' },
        { "ietf-order", no_argument, NULL, 'O' },
        { "parse-only", no_argument, NULL, 'P' },
        { NULL, 0, NULL, 0 }
    };
    const char *outfile = NULL;
    int dump_stmts = 0;
    int parse_only = 0;
    unsigned gflags = 0;
    int opt;
    int rc = 0;
    int validate = 0;

    if (argc > 1 && strcmp(argv[1], "validate") == 0) {
        validate = 1;
        argc -= 1;
        argv += 1;
    }

    while ((opt = getopt_long(argc, argv, "F:o:p:s:V", long_opts,
                              NULL)) != -1) {
        switch (opt) {
        case 'D':               /* --dump-stmts */
            dump_stmts = 1;
            break;

        case 'O':               /* --ietf-order */
            gflags |= YC_GF_IETF_ORDER;
            break;

        case 'P':               /* --parse-only */
            parse_only = 1;
            break;

        case 'o':               /* Output db */
            outfile = optarg;
            break;

        case 'F':               /* Feature selection (later phase) */
        case 'p':               /* Module search path (later phase) */
        case 's':               /* Schema db for validate (later phase) */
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

    if (validate) {
        for ( ; optind < argc; optind++)
            if (yangc_check_file(argv[optind]) < 0)
                rc = 1;
        return rc;
    }

    return yangc_compile(outfile, dump_stmts, gflags, parse_only,
                         argc - optind, argv + optind) ? 1 : 0;
}
