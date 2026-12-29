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
#include "yc_defs.h"
#include "yc_type.h"
#include "yc_build.h"
#include "yc_store.h"

static void
yangc_usage (void)
{
    fprintf(stderr,
            "usage: yangc [-p path] [-i module[@rev]] [-F module:feat,...] [-o file.ydb] "
            "[--dump-db file.ydb] [-W [no-]id|error] [--max-errors n] [--msg-ids] [--dump-stmts] [--dump-modules] [--dump-defs] [--dump-types] [--tree] [--tree-detail] [--dump-finish] [--dump-xpath] [--strict-xpath] [--check-values file] [--yang|--yin] [--ietf-order] [--parse-only] file.yang ...\n"
            "       yangc validate -s file.ydb [options] file.xml ...\n");
}

/* A growable list of option arguments */
typedef struct yc_strings_s {
    const char **ys_items;
    int ys_count;
    int ys_max;
} yc_strings_t;

static void
yangc_strings_add (yc_strings_t *ysp, const char *str)
{
    if (ysp->ys_count == ysp->ys_max) {
        int max = ysp->ys_max ? ysp->ys_max * 2 : 8;
        const char **items = realloc(ysp->ys_items, max * sizeof(*items));

        if (items == NULL)
            return;
        ysp->ys_items = items;
        ysp->ys_max = max;
    }

    ysp->ys_items[ysp->ys_count++] = str;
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

/* Open a schema db read-only and print it; return 1 if it is refused */
static int
yangc_dump_db (const char *filename)
{
    const char *why = NULL;
    yc_db_t *dbp = yc_db_open_ro(filename, &why);

    if (dbp == NULL) {
        fprintf(stderr, "yangc: %s: %s\n", filename,
                why ?: "cannot open");
        return 1;
    }

    yc_store_dump(dbp, stdout);
    yc_db_close(dbp);
    return 0;
}

/* Load each file and what it needs; return true if there were errors */
static int
yangc_compile (const char *outfile, int dump_stmts, int dump_modules,
               int dump_defs, int dump_types, int tree,
               int dump_finish, int dump_xpath,
               const char *values_file,
               yc_strings_t *featp,
               int out_form, unsigned gflags, int parse_only, yc_strings_t *pathsp,
               yc_strings_t *implp, int argc, char **argv)
{
    int failures = 0;
    int i;

    yc_db_t *dbp = yc_db_open(outfile);
    if (dbp == NULL) {
        fprintf(stderr, "yangc: cannot open schema db '%s'\n",
                outfile ?: "(anonymous)");
        return 1;
    }

    if (parse_only) {
        for (i = 0; i < argc; i++) {
            yc_diag_t diag;

            yc_diag_init(&diag, argv[i]);
            yc_stmt_id_t root = yc_parse_file(dbp, argv[i], &diag);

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

    yc_modset_t *msp = yc_modset_open(dbp, gflags);
    yc_modinfo_t **named = calloc(argc, sizeof(*named));

    for (i = 0; i < pathsp->ys_count; i++)
        yc_modset_add_path(msp, pathsp->ys_items[i]);
    for (i = 0; i < implp->ys_count; i++)
        yc_modset_add_implemented(msp, implp->ys_items[i]);
    for (i = 0; i < featp->ys_count; i++)
        yc_modset_add_features(msp, featp->ys_items[i]);

    for (i = 0; i < argc; i++)
        named[i] = yc_modset_load_file(msp, argv[i]);

    yc_modset_run(msp);
    failures = yc_modset_flush(msp, stderr) ? 1 : 0;

    /* A db with errors is left unfinished, which readers refuse */
    if (outfile && failures == 0 && yc_store_write(msp) < 0) {
        fprintf(stderr, "yangc: cannot write schema db '%s'\n", outfile);
        failures += 1;
    }

    for (i = 0; i < argc; i++) {
        if (dump_stmts && named[i] && yc_modinfo_errors(named[i]) == 0)
            yc_stmt_dump(dbp, yc_modinfo_root(named[i]), stdout);

        if (out_form == 'y' && named[i] && yc_modinfo_errors(named[i]) == 0)
            yc_yang_write(dbp, yc_modinfo_root(named[i]), stdout);

        if (out_form == 'x' && named[i] && yc_modinfo_errors(named[i]) == 0) {
            yc_modset_ops_t ctx;
            yc_yin_ops_t ops;

            yc_modset_yin_ops(msp, named[i], &ctx, &ops);
            yc_yin_write(dbp, yc_modinfo_root(named[i]), stdout, &ops);
        }
    }

    if (dump_modules)
        yc_modset_dump(msp, stdout);
    if (dump_defs)
        yc_defs_dump(msp, stdout);
    if (dump_types)
        yc_types_dump(msp, stdout);
    if (tree)
        yc_build_tree(msp, stdout, tree == 2);
    if (dump_finish)
        yc_finish_dump(msp, stdout);
    if (dump_xpath)
        yc_finish_dump_xpath(msp, stdout);
    if (values_file) {
        FILE *vfp = fopen(values_file, "r");

        if (vfp == NULL) {
            fprintf(stderr, "yangc: cannot open '%s'\n", values_file);
            failures += 1;
        } else {
            yc_types_check_file(msp, vfp, stdout);
            fclose(vfp);
        }
    }

    free(named);
    yc_modset_close(msp);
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
        { "dump-modules", no_argument, NULL, 'M' },
        { "dump-defs", no_argument, NULL, 'E' },
        { "dump-types", no_argument, NULL, 'T' },
        { "tree", no_argument, NULL, 'R' },
        { "tree-detail", no_argument, NULL, 'S' },
        { "dump-finish", no_argument, NULL, 'N' },
        { "dump-xpath", no_argument, NULL, 'A' },
        { "strict-xpath", no_argument, NULL, 'K' },
        { "check-values", required_argument, NULL, 'C' },
        { "yang", no_argument, NULL, 'Y' },
        { "yin", no_argument, NULL, 'X' },
        { "dump-db", required_argument, NULL, 'B' },
        { "max-errors", required_argument, NULL, 'L' },
        { "msg-ids", no_argument, NULL, 'I' },
        { NULL, 0, NULL, 0 }
    };
    const char *outfile = NULL;
    const char *dump_db = NULL;
    int dump_stmts = 0;
    int dump_modules = 0;
    int dump_defs = 0;
    int dump_types = 0;
    int tree = 0;
    int dump_finish = 0;
    int dump_xpath = 0;
    const char *values_file = NULL;
    yc_strings_t features = { NULL, 0, 0 };
    int out_form = 0;
    yc_strings_t paths = { NULL, 0, 0 };
    yc_strings_t implemented = { NULL, 0, 0 };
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

    while ((opt = getopt_long(argc, argv, "F:i:o:p:s:VW:", long_opts,
                              NULL)) != -1) {
        switch (opt) {
        case 'D':               /* --dump-stmts */
            dump_stmts = 1;
            break;

        case 'W':               /* -W [no-]id | error */
            if (yc_diag_option(optarg) < 0) {
                fprintf(stderr, "yangc: bad -W argument '%s'\n", optarg);
                return 1;
            }
            break;

        case 'L':               /* --max-errors */
            yc_diag_set_max_errors(strtoul(optarg, NULL, 10));
            break;

        case 'I':               /* --msg-ids */
            yc_diag_set_show_ids(TRUE);
            break;

        case 'B':               /* --dump-db */
            dump_db = optarg;
            break;

        case 'Y':               /* --yang */
            out_form = 'y';
            break;

        case 'X':               /* --yin */
            out_form = 'x';
            break;

        case 'M':               /* --dump-modules */
            dump_modules = 1;
            break;

        case 'E':               /* --dump-defs */
            dump_defs = 1;
            break;

        case 'T':               /* --dump-types */
            dump_types = 1;
            break;

        case 'R':               /* --tree */
            tree = 1;
            break;

        case 'S':               /* --tree-detail */
            tree = 2;
            break;

        case 'N':               /* --dump-finish */
            dump_finish = 1;
            break;

        case 'A':               /* --dump-xpath */
            dump_xpath = 1;
            break;

        case 'K':               /* --strict-xpath */
            gflags |= YC_GF_STRICT_XPATH;
            break;

        case 'C':               /* --check-values */
            values_file = optarg;
            break;

        case 'F':               /* Feature selection */
            yangc_strings_add(&features, optarg);
            break;

        case 'i':               /* Module to implement */
            yangc_strings_add(&implemented, optarg);
            break;

        case 'p':               /* Module search path */
            yangc_strings_add(&paths, optarg);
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

    if (dump_db)
        return yangc_dump_db(dump_db);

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

    return yangc_compile(outfile, dump_stmts, dump_modules, dump_defs,
                         dump_types, tree, dump_finish, dump_xpath,
                         values_file, &features,
                         out_form, gflags, parse_only, &paths, &implemented,
                         argc - optind, argv + optind) ? 1 : 0;
}
