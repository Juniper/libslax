/*
 * Copyright (c) 2016-2026, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer, August 2026
 *
 * pin_07.c -- test multi-mode dispatch via runtime execution context.
 *
 * Loads an XSLT stylesheet, compiles ALL templates (all modes) into a
 * single filter+rulebook via pin_compile, then sets the execution
 * context mode via pin_parse_set_mode before parsing.  Only templates
 * whose mode matches the context mode will fire; others fall through to
 * the default rule.
 *
 * Command-line args (one set per '#' line in each .in file):
 *   input <xslt_file>    XSLT stylesheet (passed automatically by run-tests.sh)
 *   xml <xml_file>       XML document to parse through the compiled filter
 *   mode <name>          set context mode (default: default/no-mode)
 *   modes                enumerate modes in the stylesheet, then exit
 *   action save|discard  action for matched templates (default: discard)
 *   dump                 emit parsed tree as XML to stdout after parsing
 *   quiet                suppress debug logging
 *   clean                delete the mmap backing file before opening
 *   debug                enable PIN_PF_DEBUG on the parser
 *   db <file>            override mmap backing file (default: one per run)
 */

#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <unistd.h>
#include <string.h>
#include <err.h>
#include <sys/types.h>
#include <assert.h>
#include <limits.h>

#include <libxml/parser.h>
#include <libxml/tree.h>

#include <libpsu/psulog.h>
#include <parrotdb/pacommon.h>
#include <parrotdb/paconfig.h>
#include <parrotdb/pammap.h>
#include <libnus/nus_common.h>
#include <libnus/nus_workspace.h>
#include <libpin/pin_rules.h>
#include <libnus/nus_tree.h>
#include <libpin/pin_parse.h>
#include <libpin/pin_filter.h>
#include <libpin/pin_compile.h>
#include "pin_test.h"


static const char *
check_arg (const char *arg, const char *name)
{
    if (arg == NULL)
	errx(1, "missing argument for '%s'", name);
    return arg;
}

typedef struct {
    int total;
} pin07_modes_ctx_t;

static void
pin07_mode_cb (void *opaque, const char *mode, int count)
{
    pin07_modes_ctx_t *ctx = opaque;
    ctx->total++;
    printf("mode: %s (%d pattern%s)\n",
	   mode ?: "(default)", count, count == 1 ? "" : "s");
}

int
main (int argc, char **argv)
{
    const char *opt_xslt = NULL;
    const char *opt_xml = NULL;
    const char *opt_db = NULL;
    const char *opt_mode = NULL;	/* NULL = default (no-mode) templates */
    nus_action_type_t opt_action = PIA_DISCARD;
    int opt_quiet = 0;
    int opt_dump = 0;
    int opt_clean = 0;
    int opt_debug = 0;
    int opt_modes = 0;
    int opt_passthru = 1;

    argc = xo_parse_args(argc, argv);
    if (argc < 0)
	xo_err(1, "pin_07: argument issue");

    for (int i = 1; argv[i]; i++) {
	const char *cp = argv[i];

	if (strcmp(cp, "input") == 0 || strcmp(cp, "file") == 0) {
	    opt_xslt = check_arg(argv[++i], "xslt filename");
	} else if (strcmp(cp, "xml") == 0) {
	    opt_xml = check_arg(argv[++i], "xml filename");
	} else if (strcmp(cp, "mode") == 0) {
	    opt_mode = check_arg(argv[++i], "mode name");
	} else if (strcmp(cp, "modes") == 0) {
	    opt_modes = 1;
	} else if (strcmp(cp, "action") == 0) {
	    const char *a = check_arg(argv[++i], "action");
	    opt_action = (strcmp(a, "save") == 0) ? PIA_SAVE : PIA_DISCARD;
	} else if (strcmp(cp, "dump") == 0) {
	    opt_dump = 1;
	} else if (strcmp(cp, "quiet") == 0) {
	    opt_quiet = 1;
	} else if (strcmp(cp, "clean") == 0) {
	    opt_clean = 1;
	} else if (strcmp(cp, "debug") == 0) {
	    opt_debug = 1;
	} else if (strcmp(cp, "passthru") == 0) {
	    opt_passthru = 1;
	} else if (strcmp(cp, "nopassthru") == 0) {
	    opt_passthru = 0;
	} else if (strcmp(cp, "db") == 0) {
	    opt_db = check_arg(argv[++i], "db filename");
	}
    }

    if (opt_xslt == NULL)
	errx(1, "missing required 'input' argument");

    if (!opt_quiet)
	psu_log_enable(1);

    if (opt_db == NULL)
        opt_db = pin_test_tmp_file("pin07", "sxb");

    if (opt_clean)
	unlink(opt_db);

    xmlDocPtr docp = xmlReadFile(opt_xslt, NULL, 0);
    if (docp == NULL)
	errx(1, "xmlReadFile failed for '%s'", opt_xslt);

    if (opt_modes) {
	pin07_modes_ctx_t ctx = { 0 };
	int n = pin_for_each_mode(docp, pin07_mode_cb, &ctx);
	printf("total: %d mode%s\n", n, n == 1 ? "" : "s");
	xmlFreeDoc(docp);
	return 0;
    }

    if (opt_xml == NULL)
	errx(1, "missing required 'xml' argument");

    /* Resolve xml path relative to the XSLT file's directory if not absolute */
    char xml_path[PATH_MAX];
    if (opt_xml[0] != '/') {
	const char *slash = strrchr(opt_xslt, '/');
	if (slash) {
	    size_t dirlen = slash - opt_xslt + 1;
	    snprintf(xml_path, sizeof(xml_path), "%.*s%s",
		     (int) dirlen, opt_xslt, opt_xml);
	    opt_xml = xml_path;
	}
    }

    pa_mmap_t *pmp = pa_mmap_open(opt_db, "pin07", 0, 0644);
    assert(pmp);

    nus_workspace_t *workp = nus_workspace_open(pmp, "pin07");
    assert(workp);

    xo_filter_t *xfp = pin_filter_create(NULL, workp);
    pin_rulebook_t *rb = pin_rulebook_setup(workp, NULL, "pin07");

    /* Compile all templates (all modes) into one filter+rulebook */
    int count = pin_compile(docp, xfp, rb, opt_action, 0);
    xmlFreeDoc(docp);

    if (count < 0)
	errx(1, "pin_compile failed");

    printf("compiled %d pattern%s (mode: %s)\n",
	   count, count == 1 ? "" : "s", opt_mode ?: "(default)");

    pin_parse_t *parsep = pin_parse_open(pmp, workp, "pin07", opt_xml, 0);
    assert(parsep);

    if (opt_debug)
	pin_parse_flags_set(parsep, PIN_PF_DEBUG);

    pin_parse_passthru(parsep, opt_passthru);
    pin_parse_set_filter(parsep, xfp);
    pin_parse_set_rulebook(parsep, rb);
    pin_parse_set_mode(parsep, opt_mode);

    /* Output is written as it is made */
    if (opt_dump && pin_parse_add_output_xml(parsep, stdout) < 0)
	errx(1, "pin_parse_add_output_xml failed");

    pin_parse(parsep);

    pin_parse_destroy(parsep);
    pin_filter_destroy(xfp);
    pin_rulebook_close(rb);
    nus_workspace_close(workp);
    pa_mmap_close(pmp);

    return 0;
}
