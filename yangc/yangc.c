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
#include "yangc.h"
#include "yc_valid.h"
#include "yc_data.h"
#include <libxml/parser.h>
#include <libxml/tree.h>
#include <libslax/slax.h>

static void
yangc_usage (void)
{
    fprintf(stderr,
            "usage: yangc [-p path] [-i module[@rev]] [-F module:feat,...] [-o file.ydb] "
            "[--dump-db file.ydb] [-W [no-]id|error] [--max-errors n] [--msg-ids] [--dump-stmts] [--dump-modules] [--dump-defs] [--dump-types] [--tree] [--tree-detail] [--dump-finish] [--dump-xpath] [--strict-xpath] [--check-values file] [--yang|--yin] [--ietf-order] [--parse-only] file.yang ...\n"
            "       yangc validate -s file.ydb [--input xml|nus] [--show-types] [options] file.xml ...\n"
            "       yangc edit -s file.ydb --running run.xml [--default-operation op] [--test-option opt] [--error-option opt] [--format fmt] request.xml\n");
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

    yc_db_dump(dbp, stdout);
    yc_db_close(dbp);
    return 0;
}

/* Options for "edit": the options of "validate" and the edit options */
static const char *yangc_defop;
static const char *yangc_testopt;
static const char *yangc_erropt;
static int yangc_strict;
static int yangc_anydata;

/*
 * Apply an edit-config request to a copy of the running datastore and
 * print the new datastore, or the errors.
 */
static int
yangc_edit_file (yc_valid_t *vh, xmlDocPtr running, const char *name,
                 const char *format)
{
    xmlDocPtr rdoc = xmlReadFile(name, NULL, XML_PARSE_NONET | XML_PARSE_NOBLANKS);
    xmlDocPtr tdoc = xmlCopyDoc(running, 1);
    yc_edit_opts_t eo;
    yc_eformat_t fmt = YC_EF_TEXT;
    int commit = 0, count;

    if (rdoc == NULL) {
        fprintf(stderr, "yangc: cannot parse '%s'\n", name);
        xmlFreeDoc(tdoc);
        return -1;
    }

    yc_edit_opts_init(&eo);
    if (yangc_anydata)
        eo.yeo_flags |= YC_VF_CHECK_ANYDATA;
    if (yangc_strict)
        eo.yeo_flags |= YC_VF_STRICT_ORDER;
    if (yangc_defop)
        eo.yeo_defop = strcmp(yangc_defop, "replace") == 0 ? YC_DO_REPLACE
            : strcmp(yangc_defop, "none") == 0 ? YC_DO_NONE : YC_DO_MERGE;
    if (yangc_testopt)
        eo.yeo_test = strcmp(yangc_testopt, "set") == 0 ? YC_TO_SET
            : strcmp(yangc_testopt, "test-only") == 0 ? YC_TO_TEST_ONLY
            : YC_TO_TEST_THEN_SET;
    if (yangc_erropt)
        eo.yeo_error = strcmp(yangc_erropt, "continue-on-error") == 0
            ? YC_EO_CONTINUE : strcmp(yangc_erropt, "rollback-on-error") == 0
            ? YC_EO_ROLLBACK : YC_EO_STOP;

    if (format && strcmp(format, "xml") == 0)
        fmt = YC_EF_XML;
    else if (format && strcmp(format, "json") == 0)
        fmt = YC_EF_JSON;

    yc_validate_set_reference(vh, xmlDocGetRootElement(running));
    count = yc_edit_request(vh, xmlDocGetRootElement(tdoc),
                            xmlDocGetRootElement(rdoc), &eo, &commit);
    yc_validate_set_reference(vh, NULL);

    yc_valid_print_errors(vh, stdout, fmt, name);
    if (count == 0) {
        if (commit)
            xmlDocFormatDump(stdout, tdoc, 1);
        else
            printf("ok (not applied)\n");
    } else if (commit)
        xmlDocFormatDump(stdout, tdoc, 1);

    xmlFreeDoc(rdoc);
    xmlFreeDoc(tdoc);
    return count ? -1 : 0;
}

/* Options for "validate" */
typedef struct yangc_vopts_s {
    const char *yvo_schema;
    const char *yvo_class;
    const char *yvo_rules;
    const char *yvo_running;
    const char *yvo_request;
    const char *yvo_format;
    int yvo_defaults;
    int yvo_strict;
    int yvo_anydata;            /* --check-anydata */
    int yvo_sfilter;            /* --strict-filter */
    int yvo_show_types;         /* --show-types */
    int yvo_nus_input;          /* --input nus */
    yc_nus_t *yvo_nus;          /* Set when the input is read into libnus */
} yangc_vopts_t;

static void
yangc_verror (void *ctx, const yc_error_t *ep)
{
    (void) ctx;
    (void) ep;
}

/* Print the path and data type tag of each leaf, for tests */
static void
yangc_show_types (const yc_data_ops_t *ops, void *ctx, yc_dnode_t node,
                  const char *path)
{
    static const char *names[] = { "none", "string", "int64", "uint64",
                                   "double", "boolean" };
    yc_dnode_t kid = ops->ydo_first_child(ctx, node);

    if (kid == NULL) {
        unsigned type = ops->ydo_data_type(ctx, node);

        printf("%s: %s\n", path, type < sizeof(names) / sizeof(names[0])
               ? names[type] : "?");
        return;
    }

    for ( ; kid; kid = ops->ydo_next_sibling(ctx, kid)) {
        char buf[512];

        snprintf(buf, sizeof(buf), "%s/%s", path, ops->ydo_name(ctx, kid));
        yangc_show_types(ops, ctx, kid, buf);
    }
}

/* Validate one file; return -1 if the data is invalid */
static int
yangc_validate_file (yc_valid_t *vh, const yangc_vopts_t *vop,
                     const char *name, yc_dnode_t running)
{
    yc_nus_t *ynp = vop->yvo_nus;
    xmlDocPtr docp = ynp ? NULL : xmlReadFile(name, NULL, XML_PARSE_NONET);
    yc_dnode_t top;
    yc_eformat_t fmt = YC_EF_TEXT;
    yc_vflags_t flags = 0;
    const char *cls = vop->yvo_class ? vop->yvo_class : "config";
    int count = 0;

    if (ynp)
        top = yc_nus_load_file(ynp, name, 0);
    else
        top = docp ? xmlDocGetRootElement(docp) : NULL;
    if (top == NULL) {
        fprintf(stderr, "yangc: cannot parse '%s'\n", name);
        xmlFreeDoc(docp);
        return -1;
    }

    if (vop->yvo_format && strcmp(vop->yvo_format, "xml") == 0)
        fmt = YC_EF_XML;
    else if (vop->yvo_format && strcmp(vop->yvo_format, "json") == 0)
        fmt = YC_EF_JSON;
    if (ynp || vop->yvo_show_types)
        flags |= YC_VF_SET_DATA_TYPE;
    if (vop->yvo_defaults)
        flags |= YC_VF_ADD_DEFAULTS;
    if (vop->yvo_sfilter)
        flags |= YC_VF_STRICT_FILTER;
    if (vop->yvo_anydata)
        flags |= YC_VF_CHECK_ANYDATA;
    if (vop->yvo_strict)
        flags |= YC_VF_STRICT_ORDER;

    yc_validate_set_reference(vh, running);

    if (strcmp(cls, "rpc") == 0 || strcmp(cls, "request") == 0) {
        count = yc_validate_request(vh, top, flags);
    } else if (strcmp(cls, "reply") == 0) {
        {
        xmlDocPtr rdoc = NULL;
        yc_dnode_t rtop = NULL;

        if (vop->yvo_request && ynp)
            rtop = yc_nus_load_file(ynp, vop->yvo_request, 0);
        else if (vop->yvo_request) {
            rdoc = xmlReadFile(vop->yvo_request, NULL, XML_PARSE_NONET);
            rtop = rdoc ? xmlDocGetRootElement(rdoc) : NULL;
        }

        count = yc_validate_reply(vh, top, rtop, flags);
        if (rdoc)
            xmlFreeDoc(rdoc);
    }
    } else if (strcmp(cls, "notification") == 0) {
        count = yc_validate_notification(vh, top, flags);
    } else {
        yc_vclass_t vc = YC_VC_CONFIG;
        yc_vrules_t vr = YC_VR_FULL;

        if (strcmp(cls, "data") == 0)
            vc = YC_VC_DATA;
        else if (strcmp(cls, "yang-data") == 0)
            vc = YC_VC_YANGDATA;
        else if (strcmp(cls, "structure") == 0)
            vc = YC_VC_STRUCTURE;
        else if (strcmp(cls, "edit") == 0)
            vr = YC_VR_EDIT;
        else if (strcmp(cls, "config") != 0) {
            fprintf(stderr, "yangc: unknown class '%s'\n", cls);
            xmlFreeDoc(docp);
            return -1;
        }

        if (vop->yvo_rules) {
            if (strcmp(vop->yvo_rules, "partial") == 0)
                vr = YC_VR_PARTIAL;
            else if (strcmp(vop->yvo_rules, "full") == 0)
                vr = YC_VR_FULL;
            else if (strcmp(vop->yvo_rules, "edit") == 0)
                vr = YC_VR_EDIT;
        }
        count = yc_validate(vh, top, vc, vr, flags);
    }

    yc_valid_print_errors(vh, stdout, fmt, name);

    if (vop->yvo_show_types && count == 0)
        yangc_show_types(ynp ? &yc_data_nus_ops : &yc_data_xml_ops, ynp,
                         top, "");

    if (vop->yvo_defaults && count == 0) {
        yc_data_add_defaults(vh);
        if (ynp) {
            xmlDocPtr ndoc = yc_nus_to_xml(ynp, top);

            xmlDocDump(stdout, ndoc);
            xmlFreeDoc(ndoc);
        } else
            xmlDocDump(stdout, docp);
    }

    xmlFreeDoc(docp);
    return count ? -1 : 0;
}

static int
yangc_validate (yangc_vopts_t *vop, int is_edit, int argc, char **argv)
{
    yc_dnode_t nrunning = NULL;
    const char *why = NULL;
    yc_db_t *dbp;
    yc_valid_t *vh;
    xmlDocPtr running = NULL;
    int rc = 0;

    if (vop->yvo_schema == NULL) {
        fprintf(stderr, "yangc: validate needs -s schema.ydb\n");
        return 1;
    }

    dbp = yc_db_open_ro(vop->yvo_schema, &why);
    if (dbp == NULL) {
        fprintf(stderr, "yangc: %s: %s\n", vop->yvo_schema,
                why ?: "cannot open");
        return 1;
    }

    if (vop->yvo_nus_input && is_edit) {
        fprintf(stderr, "yangc: edit supports only --input xml\n");
        yc_db_close(dbp);
        return 1;
    }

    if (vop->yvo_nus_input) {
        vop->yvo_nus = yc_nus_open();
        if (vop->yvo_nus == NULL) {
            fprintf(stderr, "yangc: cannot open libnus workspace\n");
            yc_db_close(dbp);
            return 1;
        }
    }

    vh = yc_valid_open(dbp, vop->yvo_nus ? &yc_data_nus_ops
                       : &yc_data_xml_ops, vop->yvo_nus);
    if (vh == NULL) {
        fprintf(stderr, "yangc: cannot open validator\n");
        yc_db_close(dbp);
        return 1;
    }
    yc_valid_set_error_func(vh, yangc_verror, NULL);

    if (vop->yvo_running && vop->yvo_nus) {
        nrunning = yc_nus_load_file(vop->yvo_nus, vop->yvo_running, 1);
        if (nrunning == NULL) {
            fprintf(stderr, "yangc: cannot parse '%s'\n", vop->yvo_running);
            rc = 1;
        }
    } else if (vop->yvo_running) {
        running = xmlReadFile(vop->yvo_running, NULL,
                              XML_PARSE_NONET | XML_PARSE_NOBLANKS);
        if (running == NULL) {
            fprintf(stderr, "yangc: cannot parse '%s'\n", vop->yvo_running);
            rc = 1;
        }
    }

    if (is_edit && running == NULL && rc == 0) {
        fprintf(stderr, "yangc: edit needs --running file\n");
        rc = 1;
    }

    for (int i = 0; rc == 0 && i < argc; i++)
        if (is_edit) {
            if (yangc_edit_file(vh, running, argv[i], vop->yvo_format) < 0)
                rc = 1;
        } else if (yangc_validate_file(vh, vop, argv[i],
                    nrunning ? nrunning
                    : running ? xmlDocGetRootElement(running) : NULL) < 0)
            rc = 1;

    if (running)
        xmlFreeDoc(running);
    yc_valid_close(vh);
    yc_nus_close(vop->yvo_nus);
    yc_db_close(dbp);
    return rc;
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
        for (i = 0; i < argc; i++)
            if (yc_parse_check(dbp, argv[i], dump_stmts ? stdout : NULL))
                failures += 1;

        yc_db_close(dbp);
        return failures;
    }

    yc_modset_t *msp = yc_modset_open(dbp, gflags);
    yc_modinfo_t **named = calloc(argc, sizeof(*named));
    unsigned dump = 0;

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
        if (named[i] == NULL || yc_modinfo_errors(named[i]) != 0)
            continue;

        if (dump_stmts)
            yc_modinfo_show(msp, named[i], YC_SHOW_STMTS, stdout);
        if (out_form == 'y')
            yc_modinfo_show(msp, named[i], YC_SHOW_YANG, stdout);
        if (out_form == 'x')
            yc_modinfo_show(msp, named[i], YC_SHOW_YIN, stdout);
    }

    if (dump_modules)
        dump |= YC_DUMP_MODULES;
    if (dump_defs)
        dump |= YC_DUMP_DEFS;
    if (dump_types)
        dump |= YC_DUMP_TYPES;
    if (tree)
        dump |= tree == 2 ? YC_DUMP_TREE_DETAIL : YC_DUMP_TREE;
    if (dump_finish)
        dump |= YC_DUMP_FINISH;
    if (dump_xpath)
        dump |= YC_DUMP_XPATH;
    yc_modset_dump_parts(msp, dump, stdout);

    if (values_file) {
        FILE *vfp = fopen(values_file, "r");

        if (vfp == NULL) {
            fprintf(stderr, "yangc: cannot open '%s'\n", values_file);
            failures += 1;
        } else {
            yc_modset_check_values(msp, vfp, stdout);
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
        { "class", required_argument, NULL, 1001 },
        { "rules", required_argument, NULL, 1002 },
        { "running", required_argument, NULL, 1003 },
        { "format", required_argument, NULL, 1004 },
        { "defaults", no_argument, NULL, 1005 },
        { "strict-order", no_argument, NULL, 1006 },
        { "request", required_argument, NULL, 1007 },
        { "default-operation", required_argument, NULL, 1008 },
        { "test-option", required_argument, NULL, 1009 },
        { "error-option", required_argument, NULL, 1010 },
        { "input", required_argument, NULL, 1011 },
        { "show-types", no_argument, NULL, 1012 },
        { "check-anydata", no_argument, NULL, 1013 },
        { "strict-filter", no_argument, NULL, 1014 },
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
    int validate = 0;
    int is_edit = 0;
    yangc_vopts_t vopts;

    memset(&vopts, 0, sizeof(vopts));
    if (argc > 1 && strcmp(argv[1], "validate") == 0) {
        validate = 1;
        argc -= 1;
        argv += 1;
    }

    if (argc > 1 && strcmp(argv[1], "edit") == 0) {
        validate = 1;
        is_edit = 1;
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
            yc_diag_set_show_ids(1);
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

        case 's':               /* Schema db for validate */
            vopts.yvo_schema = optarg;
            break;

        case 1001:
            vopts.yvo_class = optarg;
            break;

        case 1002:
            vopts.yvo_rules = optarg;
            break;

        case 1003:
            vopts.yvo_running = optarg;
            break;

        case 1004:
            vopts.yvo_format = optarg;
            break;

        case 1005:
            vopts.yvo_defaults = 1;
            break;

        case 1006:
            vopts.yvo_strict = 1;
            yangc_strict = 1;
            break;

        case 1014:
            vopts.yvo_sfilter = 1;
            break;

        case 1013:
            vopts.yvo_anydata = 1;
            yangc_anydata = 1;
            break;

        case 1007:
            vopts.yvo_request = optarg;
            break;

        case 1008:
            yangc_defop = optarg;
            break;

        case 1009:
            yangc_testopt = optarg;
            break;

        case 1010:
            yangc_erropt = optarg;
            break;

        case 1011:
            if (strcmp(optarg, "nus") == 0)
                vopts.yvo_nus_input = 1;
            else if (strcmp(optarg, "xml") != 0) {
                fprintf(stderr, "yangc: bad --input '%s'\n", optarg);
                return 1;
            }
            break;

        case 1012:
            vopts.yvo_show_types = 1;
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

    int rc;

    if (validate) {
        slaxEnable(SLAX_ENABLE);
        rc = yangc_validate(&vopts, is_edit, argc - optind, argv + optind);
    } else {
        rc = yangc_compile(outfile, dump_stmts, dump_modules, dump_defs,
                           dump_types, tree, dump_finish, dump_xpath,
                           values_file, &features,
                           out_form, gflags, parse_only, &paths, &implemented,
                           argc - optind, argv + optind) ? 1 : 0;
    }

    free(features.ys_items);
    free(implemented.ys_items);
    free(paths.ys_items);
    return rc;
}
